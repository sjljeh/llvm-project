//===-- IA64AsmPrinter.cpp - IA-64 LLVM Assembly Printer ------------------===//
//
// Part of the LLVM Project, under the Apache License v2.0 with LLVM Exceptions.
// See https://llvm.org/LICENSE.txt for license information.
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
//
//===----------------------------------------------------------------------===//
//
// Implements IA64AsmPrinter for both Legacy Pass Manager and LLVM 24 New Pass
// Manager (NPM), handling:
//  - TargetOpcode::BUNDLE -> IA64::BUNDLE MCInst lowering and 128-bit emission
//  - Windows PE/COFF dual-symbol procedures (`.foo` code entry + `.rdata`
//    COMDAT 16-byte Plabel `foo`) and ELF procedures
//  - Shared SCRA unwind directives (.prologue, .save, .fframe/.vframe, .body,
//    .restore sp, .endp) driving Windows .pdata/.xdata (Ver 3) and ELF
//    .IA_64.unwind/.IA_64.unwind_info (Ver 1)
//
//===----------------------------------------------------------------------===//

#include "IA64AsmPrinter.h"
#include "IA64.h"
#include "IA64FrameLowering.h"
#include "IA64InstrInfo.h"
#include "IA64MCInstLower.h"
#include "IA64MachineFunctionInfo.h"
#include "IA64RecoveryEmitter.h"
#include "IA64Subtarget.h"
#include "IA64TargetMachine.h"
#include "MCTargetDesc/IA64BaseInfo.h"
#include "MCTargetDesc/IA64InstPrinter.h"
#include "MCTargetDesc/IA64TargetStreamer.h"
#include "TargetInfo/IA64TargetInfo.h"
#include "llvm/ADT/APInt.h"
#include "llvm/ADT/SmallString.h"
#include "llvm/ADT/Twine.h"
#include "llvm/BinaryFormat/COFF.h"
#include "llvm/CodeGen/AsmPrinter.h"
#include "llvm/CodeGen/AsmPrinterAnalysis.h"
#include "llvm/CodeGen/MachineBasicBlock.h"
#include "llvm/CodeGen/MachineFrameInfo.h"
#include "llvm/CodeGen/MachineFunction.h"
#include "llvm/CodeGen/MachineInstr.h"
#include "llvm/CodeGen/MachineMemOperand.h"
#include "llvm/CodeGen/MachineOperand.h"
#include "llvm/CodeGen/MachinePassManager.h"
#include "llvm/CodeGen/PseudoSourceValue.h"
#include "llvm/IR/Constants.h"
#include "llvm/IR/DataLayout.h"
#include "llvm/IR/Function.h"
#include "llvm/IR/GlobalAlias.h"
#include "llvm/IR/GlobalIFunc.h"
#include "llvm/IR/InlineAsm.h"
#include "llvm/IR/Module.h"
#include "llvm/MC/MCContext.h"
#include "llvm/MC/MCExpr.h"
#include "llvm/MC/MCInst.h"
#include "llvm/MC/MCInstBuilder.h"
#include "llvm/MC/MCSectionCOFF.h"
#include "llvm/MC/MCStreamer.h"
#include "llvm/MC/MCSymbol.h"
#include "llvm/MC/TargetRegistry.h"
#include "llvm/PassRegistry.h"
#include "llvm/Support/Compiler.h"
#include "llvm/Support/raw_ostream.h"
#include <algorithm>
#include <initializer_list>
#include <iterator>
#include <limits>

#define DEBUG_TYPE "asm-printer"

using namespace llvm;

namespace {

class IA64AsmPrinter : public AsmPrinter {
  MCSymbol *CurrentCodeSym = nullptr;
  const MachineBasicBlock *CurrentPrologueMBB = nullptr;
  const MachineBasicBlock *CurrentScopeEntry = nullptr;
  IA64ScopeRSEInfo CurrentScopeRSE;
  IA64RecoveryEmitter RecoveryEmitter;
  int ActiveChkStubIdx = -1;
  bool PrevBundleClosedGroup = true;
  bool InFrontLoadedChkCycle = false;
  bool InPrologue = false;
  bool InFunclet = false;
  bool EmittedUnwindBody = false;
  bool MultiEpilogue = false;
  bool NeedNewBodyAfterRet = false;
  unsigned RemainingFrameSetupBundles = 0;
  unsigned RemainingEpilogueRestores = 0;

  // Pending SCRA prologue unwind directives derived from
  // IA64MachineFunctionInfo.
  bool PendingPfsSave = false;
  bool PendingRpSave = false;
  bool PendingUnatSave = false;
  bool PendingPriUnatSave = false;
  bool PendingPrSave = false;
  bool PendingLcSave = false;
  bool PendingVframe = false;
  bool PendingFframe = false;

  static bool isFunctionExitSubInst(const MachineInstr &MI) {
    if (MI.isReturn())
      return true;
    // Sibling tail calls expand from PSEUDO_TAIL_CALL / PSEUDO_TAIL_CALL_IND
    // to BR_COND_SPTK_MANY targeting a GlobalAddress/ExternalSymbol or
    // BR_COND_IND_SPTK_MANY carrying implicit ar.pfs liveness.
    if (MI.isBranch() && MI.getNumOperands() >= 1) {
      if (MI.getOperand(0).isGlobal() || MI.getOperand(0).isSymbol())
        return true;
      if (MI.getOpcode() == IA64::BR_COND_IND_SPTK_MANY &&
          MI.readsRegister(IA64::AR64, /*TRI=*/nullptr))
        return true;
    }
    return false;
  }

  static bool isBundleControlFlowOrCall(const MachineInstr &MI) {
    auto isCFSub = [](const MachineInstr &Sub) {
      return Sub.isCall() || Sub.isBranch() || Sub.isReturn() ||
             Sub.isTerminator();
    };
    if (isCFSub(MI))
      return true;
    if (!MI.isBundle())
      return false;
    const MachineBasicBlock *MBB = MI.getParent();
    for (auto MII = std::next(MI.getIterator()), MIE = MBB->instr_end();
         MII != MIE && MII->isInsideBundle(); ++MII) {
      if (isCFSub(*MII))
        return true;
    }
    return false;
  }

  static bool isBundleReturn(const MachineInstr &MI) {
    if (isFunctionExitSubInst(MI))
      return true;
    if (!MI.isBundle())
      return false;
    const MachineBasicBlock *MBB = MI.getParent();
    for (auto MII = std::next(MI.getIterator()), MIE = MBB->instr_end();
         MII != MIE && MII->isInsideBundle(); ++MII) {
      if (isFunctionExitSubInst(*MII))
        return true;
    }
    return false;
  }

  struct PendingCSRSpill {
    MCRegister Reg;
    int FrameIdx;
    int64_t PspOffset;
    bool Emitted = false;
  };
  SmallVector<PendingCSRSpill, 8> PendingCSRSpills;

  static std::string formatCSRUnwindRegName(MCRegister Reg) {
    if (Reg >= IA64::R4 && Reg <= IA64::R7)
      return ("r" + Twine(Reg - IA64::R0)).str();
    if ((Reg >= IA64::F2 && Reg <= IA64::F5) ||
        (Reg >= IA64::F16 && Reg <= IA64::F31))
      return ("f" + Twine(Reg - IA64::F0)).str();
    if (Reg >= IA64::B1 && Reg <= IA64::B5)
      return ("b" + Twine(Reg - IA64::B0)).str();
    return {};
  }

  void emitCSRSpillUnwind(PendingCSRSpill &Entry, uint64_t SlotOffset = 0) {
    if (Entry.Emitted)
      return;
    Entry.Emitted = true;
    if (Entry.PspOffset > 16 || ((16 - Entry.PspOffset) & 3) != 0)
      return;
    std::string RegName = formatCSRUnwindRegName(Entry.Reg);
    if (!RegName.empty())
      getTargetStreamer().emitUnwindSavePsp(RegName, Entry.PspOffset,
                                            SlotOffset);
  }

  void emitWindowsCSRSpills(IA64TargetStreamer &TS) {
    unsigned GRMask = 0;
    unsigned FRMask = 0;
    unsigned BRMask = 0;
    int64_t TopPspOffset = std::numeric_limits<int64_t>::min();

    for (PendingCSRSpill &Entry : PendingCSRSpills) {
      if (Entry.Emitted)
        continue;
      Entry.Emitted = true;
      MCRegister Reg = Entry.Reg;
      int64_t SpillSize = 8;
      if (Reg >= IA64::R4 && Reg <= IA64::R7) {
        GRMask |= 1U << (Reg - IA64::R4);
      } else if (Reg >= IA64::F2 && Reg <= IA64::F5) {
        FRMask |= 1U << (Reg - IA64::F2);
        SpillSize = 16;
      } else if (Reg >= IA64::F16 && Reg <= IA64::F31) {
        FRMask |= 1U << (4U + (Reg - IA64::F16));
        SpillSize = 16;
      } else if (Reg >= IA64::B1 && Reg <= IA64::B5) {
        BRMask |= 1U << (Reg - IA64::B1);
      } else {
        continue;
      }
      TopPspOffset = std::max(TopPspOffset, Entry.PspOffset + SpillSize);
    }

    if ((GRMask | FRMask | BRMask) == 0)
      return;

    assert((TopPspOffset & 15) == 0 &&
           "Windows IA-64 CSR spill_base must be 16-byte aligned");
    assert(TopPspOffset <= 16 &&
           "Windows IA-64 CSR spill_base must be <= psp + 16");

#ifndef NDEBUG
    auto verifySlot = [&](MCRegister Reg, int64_t ExpectedOff) {
      for (const PendingCSRSpill &E : PendingCSRSpills) {
        if (E.Reg == Reg) {
          assert(E.PspOffset == ExpectedOff &&
                 "Windows IA-64 CSR spill slot mismatch vs spill_base layout");
          return;
        }
      }
      llvm_unreachable("Missing expected CSR spill entry");
    };
    int64_t CurOff = TopPspOffset;
    for (int Bit = 19; Bit >= 0; --Bit) {
      if (FRMask & (1U << Bit)) {
        CurOff -= 16;
        MCRegister Reg = Bit >= 4 ? MCRegister(IA64::F16 + (Bit - 4))
                                  : MCRegister(IA64::F2 + Bit);
        verifySlot(Reg, CurOff);
      }
    }
    for (int Bit = 4; Bit >= 0; --Bit) {
      if (BRMask & (1U << Bit)) {
        CurOff -= 8;
        verifySlot(MCRegister(IA64::B1 + Bit), CurOff);
      }
    }
    for (int Bit = 3; Bit >= 0; --Bit) {
      if (GRMask & (1U << Bit)) {
        CurOff -= 8;
        verifySlot(MCRegister(IA64::R4 + Bit), CurOff);
      }
    }
#endif

    // Windows IA-64 RtlVirtualUnwind does not implement SCRA X1-X4
    // descriptors; emit P7:spill_base + P1/P5/P6 prologue masks instead.
    TS.emitUnwindSpill(-TopPspOffset);
    if (BRMask != 0)
      TS.emitUnwindSaveB(BRMask, /*GrSave=*/0);
    if ((FRMask & ~0x0FU) != 0 || (GRMask != 0 && FRMask != 0))
      TS.emitUnwindSaveGF(GRMask, FRMask);
    else if (FRMask != 0)
      TS.emitUnwindSaveF(FRMask);
    else if (GRMask != 0)
      TS.emitUnwindSaveG(GRMask, /*GrSave=*/0);
  }

  IA64TargetStreamer &getTargetStreamer() const {
    return static_cast<IA64TargetStreamer &>(
        *OutStreamer->getTargetStreamer());
  }

  void closePrologueAndOpenBody(const IA64MachineFunctionInfo &IA64MFI) {
    if (EmittedUnwindBody)
      return;
    flushPendingPrologueUnwind(IA64MFI);
    IA64TargetStreamer &TS = getTargetStreamer();
    TS.emitUnwindBody();
    if (MultiEpilogue)
      TS.emitUnwindLabelState(1);
    InPrologue = false;
    EmittedUnwindBody = true;
  }

  void flushPendingPrologueUnwind(const IA64MachineFunctionInfo &IA64MFI) {
    IA64TargetStreamer &TS = getTargetStreamer();
    if (PendingPfsSave) {
      TS.emitUnwindSave("ar.pfs", CurrentScopeRSE.SavePfsReg);
      PendingPfsSave = false;
    }
    if (PendingRpSave) {
      TS.emitUnwindSave("rp", CurrentScopeRSE.SaveRpReg);
      PendingRpSave = false;
    }
    if (PendingUnatSave) {
      TS.emitUnwindSave("ar.unat", CurrentScopeRSE.SaveUnatReg);
      PendingUnatSave = false;
    }
    if (PendingPriUnatSave) {
      TS.emitUnwindSave("@priunat", CurrentScopeRSE.SavePriUnatReg);
      PendingPriUnatSave = false;
    }
    if (PendingPrSave) {
      TS.emitUnwindSave("pr", CurrentScopeRSE.SavePrReg);
      PendingPrSave = false;
    }
    if (PendingLcSave) {
      TS.emitUnwindSave("ar.lc", CurrentScopeRSE.SaveLcReg);
      PendingLcSave = false;
    }
    if (PendingVframe) {
      TS.emitUnwindVframe(CurrentScopeRSE.SaveSpReg);
      PendingVframe = false;
    }
    if (PendingFframe) {
      TS.emitUnwindFframe(static_cast<int64_t>(IA64MFI.getFixedFrameSize()));
      PendingFframe = false;
    }
    if (TM.getTargetTriple().isOSBinFormatCOFF()) {
      emitWindowsCSRSpills(TS);
    } else {
      for (PendingCSRSpill &Entry : PendingCSRSpills)
        emitCSRSpillUnwind(Entry);
    }
  }

  void inspectPrologueSubInst(const MachineInstr &Sub,
                              const IA64MachineFunctionInfo &IA64MFI,
                              unsigned SubIdx) {
    IA64TargetStreamer &TS = getTargetStreamer();
    unsigned Opc = Sub.getOpcode();

    if (PendingPfsSave && Opc == IA64::ALLOC) {
      TS.emitUnwindSave("ar.pfs", CurrentScopeRSE.SavePfsReg, SubIdx);
      PendingPfsSave = false;
    } else if (PendingRpSave && Opc == IA64::MOV_FROM_BR &&
               Sub.getNumOperands() >= 2 && Sub.getOperand(0).isReg() &&
               Sub.getOperand(0).getReg() == CurrentScopeRSE.SaveRpReg) {
      TS.emitUnwindSave("rp", CurrentScopeRSE.SaveRpReg, SubIdx);
      PendingRpSave = false;
    } else if (PendingUnatSave && Opc == IA64::MOV_FROM_AR_M &&
               Sub.getNumOperands() >= 2 && Sub.getOperand(0).isReg() &&
               Sub.getOperand(0).getReg() == CurrentScopeRSE.SaveUnatReg) {
      TS.emitUnwindSave("ar.unat", CurrentScopeRSE.SaveUnatReg, SubIdx);
      PendingUnatSave = false;
    } else if (PendingPriUnatSave && Opc == IA64::MOV_FROM_AR_M &&
               Sub.getNumOperands() >= 2 && Sub.getOperand(0).isReg() &&
               Sub.getOperand(0).getReg() == CurrentScopeRSE.SavePriUnatReg) {
      TS.emitUnwindSave("@priunat", CurrentScopeRSE.SavePriUnatReg, SubIdx);
      PendingPriUnatSave = false;
    } else if (PendingPrSave && Opc == IA64::MOV_FROM_PR &&
               Sub.getNumOperands() >= 1 && Sub.getOperand(0).isReg() &&
               Sub.getOperand(0).getReg() == CurrentScopeRSE.SavePrReg) {
      TS.emitUnwindSave("pr", CurrentScopeRSE.SavePrReg, SubIdx);
      PendingPrSave = false;
    } else if (PendingLcSave && Opc == IA64::MOV_FROM_AR_I &&
               Sub.getNumOperands() >= 2 && Sub.getOperand(0).isReg() &&
               Sub.getOperand(0).getReg() == CurrentScopeRSE.SaveLcReg) {
      TS.emitUnwindSave("ar.lc", CurrentScopeRSE.SaveLcReg, SubIdx);
      PendingLcSave = false;
    } else if (PendingVframe && Opc == IA64::ADDS &&
               Sub.getNumOperands() >= 3 && Sub.getOperand(0).isReg() &&
               Sub.getOperand(0).getReg() == CurrentScopeRSE.SaveSpReg) {
      TS.emitUnwindVframe(CurrentScopeRSE.SaveSpReg, SubIdx);
      PendingVframe = false;
    } else if (PendingFframe && (Opc == IA64::ADDS || Opc == IA64::ADD) &&
               Sub.getNumOperands() >= 1 && Sub.getOperand(0).isReg() &&
               Sub.getOperand(0).getReg() == IA64::R12) {
      TS.emitUnwindFframe(static_cast<int64_t>(IA64MFI.getFixedFrameSize()),
                          SubIdx);
      PendingFframe = false;
    } else if (!TM.getTargetTriple().isOSBinFormatCOFF() &&
               (Opc == IA64::ST8_SPILL || Opc == IA64::STF_SPILL) &&
               Sub.getNumOperands() >= 2 && Sub.getOperand(1).isReg()) {
      MCRegister SpilledReg = Sub.getOperand(1).getReg().asMCReg();
      for (PendingCSRSpill &Entry : PendingCSRSpills) {
        if (!Entry.Emitted && Entry.Reg == SpilledReg) {
          emitCSRSpillUnwind(Entry, SubIdx);
          break;
        }
      }
    } else if (!TM.getTargetTriple().isOSBinFormatCOFF() &&
               Opc == IA64::ST8 && Sub.hasOneMemOperand()) {
      // PSEUDO_STBR_FI lowers to `mov tmp = bN ;; st8 [addr] = tmp` with a
      // FixedStackPseudoSourceValue pointing to the branch CSR's spill slot.
      const MachineMemOperand *MMO = *Sub.memoperands_begin();
      if (const auto *PSV =
              dyn_cast_or_null<FixedStackPseudoSourceValue>(
                  MMO->getPseudoValue())) {
        int FI = PSV->getFrameIndex();
        for (PendingCSRSpill &Entry : PendingCSRSpills) {
          if (!Entry.Emitted && Entry.FrameIdx == FI &&
              Entry.Reg >= IA64::B1 && Entry.Reg <= IA64::B5) {
            emitCSRSpillUnwind(Entry, SubIdx);
            break;
          }
        }
      }
    }
  }

  bool isEpilogueSpRestoreSubInst(const MachineInstr &Sub,
                                  const IA64MachineFunctionInfo &IA64MFI,
                                  bool HasFP, bool IsFunclet) const {
    if (!Sub.getFlag(MachineInstr::FrameDestroy))
      return false;
    unsigned Opc = Sub.getOpcode();
    if (Opc != IA64::ADDS && Opc != IA64::ADD)
      return false;
    if (Sub.getNumOperands() < 3 || !Sub.getOperand(0).isReg() ||
        Sub.getOperand(0).getReg() != IA64::R12)
      return false;

    if (!IsFunclet && HasFP && IA64MFI.getSaveSpReg().isValid()) {
      // With a variable-size frame pointer, emitEpilogue first restores sp from
      // r7 and then restores sp from SaveSpReg (psp); record .restore sp on the
      // final psp restoration.
      return Opc == IA64::ADDS && Sub.getOperand(2).isReg() &&
             Sub.getOperand(2).getReg() == IA64MFI.getSaveSpReg();
    }
    return IA64MFI.getFixedFrameSize() > 0;
  }

  void beginUnwindRegion(MachineFunction::const_iterator StartMBB,
                         MachineFunction::const_iterator EndMBB,
                         bool IsFunclet) {
    const IA64MachineFunctionInfo &IA64MFI =
        *MF->getInfo<IA64MachineFunctionInfo>();
    const bool HasFP = MF->getSubtarget().getFrameLowering()->hasFP(*MF);

    InFunclet = IsFunclet;
    InPrologue = true;
    EmittedUnwindBody = false;
    NeedNewBodyAfterRet = false;
    CurrentPrologueMBB = nullptr;
    RemainingFrameSetupBundles = 0;
    RemainingEpilogueRestores = 0;

    const MachineFrameInfo &MFI = MF->getFrameInfo();

    CurrentScopeRSE = IA64MFI.getScopeRSEInfo(
        StartMBB != EndMBB ? &*StartMBB : nullptr);
    PendingPfsSave =
        CurrentScopeRSE.UsesAlloc && CurrentScopeRSE.SavePfsReg.isValid();
    PendingRpSave = CurrentScopeRSE.SaveRpReg.isValid();
    PendingUnatSave = CurrentScopeRSE.SaveUnatReg.isValid();
    PendingPriUnatSave = CurrentScopeRSE.SavePriUnatReg.isValid();
    PendingPrSave = CurrentScopeRSE.SavePrReg.isValid();
    PendingLcSave = CurrentScopeRSE.SaveLcReg.isValid();
    PendingVframe = !IsFunclet && HasFP && CurrentScopeRSE.SaveSpReg.isValid();
    PendingFframe = !PendingVframe && IA64MFI.getFixedFrameSize() > 0;

    PendingCSRSpills.clear();
    for (const CalleeSavedInfo &CS : MFI.getCalleeSavedInfo()) {
      if (CS.isSpilledToReg())
        continue;
      MCRegister Reg = CS.getReg();
      if (!formatCSRUnwindRegName(Reg).empty()) {
        int FI = CS.getFrameIdx();
        int64_t PspOff = MFI.getObjectOffset(FI);
        PendingCSRSpills.push_back({Reg, FI, PspOff, false});
      }
    }

    for (auto MBBI = StartMBB; MBBI != EndMBB; ++MBBI) {
      const MachineBasicBlock &MBB = *MBBI;
      bool ClosedPrologueScan = false;
      for (const MachineInstr &MI : MBB) {
        if (MI.getOpcode() == IA64::STOP || MI.getOpcode() == IA64::STOP_TERM ||
            MI.isMetaInstruction() || MI.isDebugInstr())
          continue;

        if (MI.isInlineAsm()) {
          if (&MBB == CurrentPrologueMBB)
            ClosedPrologueScan = true;
          continue;
        }

        if (MI.getFlag(MachineInstr::FrameSetup)) {
          if (!CurrentPrologueMBB)
            CurrentPrologueMBB = &MBB;
          if (&MBB == CurrentPrologueMBB && !ClosedPrologueScan)
            ++RemainingFrameSetupBundles;
        } else if (&MBB == CurrentPrologueMBB &&
                   isBundleControlFlowOrCall(MI)) {
          ClosedPrologueScan = true;
        }

        if (MI.getFlag(MachineInstr::FrameDestroy)) {
          bool HasSpRestore = false;
          if (MI.isBundle()) {
            for (auto MII = std::next(MI.getIterator()), MIE = MBB.instr_end();
                 MII != MIE && MII->isInsideBundle(); ++MII) {
              if (isEpilogueSpRestoreSubInst(*MII, IA64MFI, HasFP, IsFunclet)) {
                HasSpRestore = true;
                break;
              }
            }
          } else {
            HasSpRestore =
                isEpilogueSpRestoreSubInst(MI, IA64MFI, HasFP, IsFunclet);
          }
          if (HasSpRestore)
            ++RemainingEpilogueRestores;
        }
      }
    }

    bool HasMidFuncEpilogue = false;
    if (RemainingEpilogueRestores > 0) {
      for (auto MBBI = StartMBB; MBBI != EndMBB; ++MBBI) {
        if (std::next(MBBI) == EndMBB)
          break;
        for (const MachineInstr &MI : *MBBI) {
          if (isBundleReturn(MI)) {
            HasMidFuncEpilogue = true;
            break;
          }
        }
        if (HasMidFuncEpilogue)
          break;
      }
    }
    MultiEpilogue = (RemainingEpilogueRestores > 1) || HasMidFuncEpilogue;

    getTargetStreamer().emitUnwindPrologue(0, -1);

    if (RemainingFrameSetupBundles == 0)
      closePrologueAndOpenBody(IA64MFI);
  }

  void printOperand(const MachineInstr *MI, unsigned OpNo, raw_ostream &O) {
    const MachineOperand &MO = MI->getOperand(OpNo);
    switch (MO.getType()) {
    case MachineOperand::MO_Register:
      O << IA64InstPrinter::getRegisterName(MO.getReg());
      return;
    case MachineOperand::MO_Immediate:
      O << MO.getImm();
      return;
    case MachineOperand::MO_FPImmediate: {
      const APFloat &APF = MO.getFPImm()->getValueAPF();
      if (APF.isPosZero()) {
        O << "f0";
      } else if (APF.isExactlyValue(1.0)) {
        O << "f1";
      } else {
        SmallString<32> Str;
        APF.toString(Str);
        O << Str;
      }
      return;
    }
    case MachineOperand::MO_MachineBasicBlock:
      MO.getMBB()->getSymbol()->print(O, MAI);
      return;
    case MachineOperand::MO_GlobalAddress:
      PrintSymbolOperand(MO, O);
      return;
    case MachineOperand::MO_ExternalSymbol:
      O << MO.getSymbolName();
      return;
    case MachineOperand::MO_ConstantPoolIndex:
      GetCPISymbol(MO.getIndex())->print(O, MAI);
      return;
    case MachineOperand::MO_JumpTableIndex:
      GetJTISymbol(MO.getIndex())->print(O, MAI);
      return;
    case MachineOperand::MO_BlockAddress:
      GetBlockAddressSymbol(MO.getBlockAddress())->print(O, MAI);
      return;
    default:
      O << "<unknown operand type: " << MO.getType() << ">";
      return;
    }
  }

public:
  static char ID;

  explicit IA64AsmPrinter(TargetMachine &TM,
                          std::unique_ptr<MCStreamer> Streamer)
      : AsmPrinter(TM, std::move(Streamer), ID) {}

  StringRef getPassName() const override { return "IA-64 Assembly Printer"; }

  bool runOnMachineFunction(MachineFunction &MF) override {
    RecoveryEmitter.clear();
    ActiveChkStubIdx = -1;
    PrevBundleClosedGroup = true;
    InFrontLoadedChkCycle = false;
    CurrentScopeEntry = nullptr;
    bool Ret = AsmPrinter::runOnMachineFunction(MF);
    if (!RecoveryEmitter.empty()) {
      RecoveryEmitter.emitRecoveryStubs(MF, OutContext, getSubtargetInfo(),
                                        *OutStreamer, getTargetStreamer());
      RecoveryEmitter.clear();
    }
    return Ret;
  }

  void emitStartOfAsmFile(Module &M) override {
    if (M.getTargetTriple().isOSBinFormatCOFF()) {
      emitCOFFFeatureSymbol(M);
      emitCOFFReplaceableFunctionData(M);
    }
  }

  void emitGlobalAlias(const Module &M, const GlobalAlias &GA) override {
    const GlobalObject *BaseObject = GA.getAliaseeObject();
    bool IsFunction = GA.getValueType()->isFunctionTy() ||
                      isa_and_nonnull<Function>(BaseObject);
    if (!M.getTargetTriple().isOSBinFormatCOFF() || !IsFunction) {
      AsmPrinter::emitGlobalAlias(M, GA);
      return;
    }

    // Windows IA-64 PE/COFF dual-symbol convention for function aliases:
    //  - Bare `alias` aliases the `.rdata` Plabel (IMAGE_SYM_DTYPE_NULL,
    //    matching IA64TargetWinCOFFStreamer::emitPlabel).
    //  - Dot-prefixed `.alias` aliases the `.text` code entry
    //    (IMAGE_SYM_DTYPE_FUNCTION) so direct calls (`br.call .alias`) resolve.
    auto emitCOFFAliasLinkage = [&](MCSymbol *Sym, uint16_t SymType) {
      if (GA.hasExternalLinkage())
        OutStreamer->emitSymbolAttribute(Sym, MCSA_Global);
      else if (GA.hasWeakLinkage() || GA.hasLinkOnceLinkage())
        OutStreamer->emitSymbolAttribute(
            Sym, MAI.getWeakRefDirective() ? MCSA_WeakReference : MCSA_Global);
      OutStreamer->beginCOFFSymbolDef(Sym);
      OutStreamer->emitCOFFSymbolStorageClass(
          GA.hasLocalLinkage() ? COFF::IMAGE_SYM_CLASS_STATIC
                               : COFF::IMAGE_SYM_CLASS_EXTERNAL);
      OutStreamer->emitCOFFSymbolType(SymType);
      OutStreamer->endCOFFSymbolDef();
    };

    MCSymbol *AliasSym = getSymbol(&GA);
    StringRef AliasName = AliasSym->getName();
    bool IsCodeOnlyDot = IA64MCInstLower::isCodeOnlyDotSymbol(AliasName);
    emitCOFFAliasLinkage(
        AliasSym, IsCodeOnlyDot
                      ? (COFF::IMAGE_SYM_DTYPE_FUNCTION
                         << COFF::SCT_COMPLEX_TYPE_SHIFT)
                      : COFF::IMAGE_SYM_DTYPE_NULL);
    emitVisibility(AliasSym, GA.getVisibility());

    const MCExpr *PlabelExpr = lowerConstant(GA.getAliasee());
    OutStreamer->emitAssignment(AliasSym, PlabelExpr);
    MCSymbol *LocalAlias = getSymbolPreferLocal(GA);
    if (LocalAlias != AliasSym)
      OutStreamer->emitAssignment(LocalAlias, PlabelExpr);

    if (IsCodeOnlyDot)
      return;

    // Resolve the immediate aliasee symbol (preserving intermediate weak or
    // interposable aliases) along with any constant byte offset.
    APInt Offset(M.getDataLayout().getIndexSizeInBits(0), 0);
    const Value *Stripped = GA.getAliasee()->stripAndAccumulateConstantOffsets(
        M.getDataLayout(), Offset, /*AllowNonInbounds=*/true);
    const auto *TargetGV = dyn_cast<GlobalValue>(Stripped);
    if (!TargetGV)
      TargetGV = BaseObject;
    if (!TargetGV)
      return;

    MCSymbol *TargetSym = getSymbol(TargetGV);
    StringRef TargetName = TargetSym->getName();
    MCSymbol *DotTargetSym =
        IA64MCInstLower::isCodeOnlyDotSymbol(TargetName)
            ? TargetSym
            : OutContext.getOrCreateSymbol(Twine(".") + TargetName);
    MCSymbol *DotAliasSym =
        OutContext.getOrCreateSymbol(Twine(".") + AliasName);

    emitCOFFAliasLinkage(DotAliasSym, COFF::IMAGE_SYM_DTYPE_FUNCTION
                                          << COFF::SCT_COMPLEX_TYPE_SHIFT);
    emitVisibility(DotAliasSym, GA.getVisibility());

    const MCExpr *DotTargetExpr =
        MCSymbolRefExpr::create(DotTargetSym, OutContext);
    if (!Offset.isZero()) {
      DotTargetExpr = MCBinaryExpr::createAdd(
          DotTargetExpr,
          MCConstantExpr::create(Offset.getSExtValue(), OutContext),
          OutContext);
    }
    OutStreamer->emitAssignment(DotAliasSym, DotTargetExpr);
  }

  MCSymbol *getFunctionSymbolForDebug(const GlobalValue *GV) const override {
    MCSymbol *Sym = getSymbol(GV);
    if (TM.getTargetTriple().isOSBinFormatCOFF()) {
      StringRef Name = Sym->getName();
      if (!IA64MCInstLower::isCodeOnlyDotSymbol(Name))
        return OutContext.getOrCreateSymbol(Twine(".") + Name);
    }
    return Sym;
  }

  const MCExpr *lowerConstant(const Constant *CV,
                              const Constant *BaseCV = nullptr,
                              uint64_t Offset = 0) override {
    // On ELF64 IA-64, function pointers (including function aliases and IFuncs)
    // in data sections must emit @fptr(fn) (R_IA_64_FPTR64LSB) so the linker
    // synthesizes a canonical .opd entry. On Windows COFF, the bare symbol `fn`
    // is already the 16-byte .rdata Plabel, so plain DIR64 `fn` is correct.
    if (TM.getTargetTriple().isOSBinFormatELF()) {
      const GlobalValue *GV = nullptr;
      if (const auto *F = dyn_cast<Function>(CV)) {
        GV = F;
      } else if (const auto *IF = dyn_cast<GlobalIFunc>(CV)) {
        GV = IF;
      } else if (const auto *GA = dyn_cast<GlobalAlias>(CV)) {
        if (isa_and_nonnull<Function>(GA->getAliaseeObject()) ||
            isa_and_nonnull<GlobalIFunc>(GA->getAliaseeObject()))
          GV = GA;
      }
      if (GV) {
        const MCExpr *SymRef =
            MCSymbolRefExpr::create(getSymbol(GV), OutContext);
        return MCSpecifierExpr::create(SymRef, IA64::S_FPTR, OutContext);
      }
    }
    return AsmPrinter::lowerConstant(CV, BaseCV, Offset);
  }

  void emitFunctionEntryLabel() override {
    const bool IsCOFF = TM.getTargetTriple().isOSBinFormatCOFF();
    IA64TargetStreamer &TS = getTargetStreamer();

    if (IsCOFF) {
      // Windows IA-64 PE/COFF dual-symbol convention:
      //  - `.foo` in `.text` (IMAGE_SYM_DTYPE_FUNCTION) is the code entry point
      //  - `foo` in `.rdata` (16-byte COMDAT Plabel {DIR64 .foo, DIR64 _gp})
      //    is synthesized by IA64TargetWinCOFFStreamer on `.endp .foo`.
      // Note: private functions carry `.Lfoo`, which is NOT a dot-prefixed
      // runtime code symbol like `.__chkstk`; prepending `.` gives `..Lfoo` so
      // `onEndProc` drops one leading `.` and emits the local `.Lfoo` Plabel.
      StringRef Name = CurrentFnSym->getName();
      if (IA64MCInstLower::isCodeOnlyDotSymbol(Name))
        CurrentCodeSym = CurrentFnSym;
      else
        CurrentCodeSym = OutContext.getOrCreateSymbol(Twine(".") + Name);

      if (CurrentCodeSym != CurrentFnSym)
        emitLinkage(&MF->getFunction(), CurrentCodeSym);

      // When Windows WinEH is active, WinException::beginFunction() opens the
      // procedure via emitWinCFIStartProc(CurrentCodeSym), which emits `.proc`
      // on both COFF object output (IA64WinCOFFStreamer) and textual assembly
      // output (MCAsmStreamer). Only emit `.proc` directly when WinEH is off.
      if (!MF->usesWindowsUnwindInfo())
        TS.emitProc({CurrentCodeSym});
      CurrentCodeSym->redefineIfPossible();
      OutStreamer->emitLabel(CurrentCodeSym);
      return;
    }

    // ELF64 IA-64: single `.text` procedure symbol.
    CurrentCodeSym = CurrentFnSym;
    TS.emitProc({CurrentFnSym});
    AsmPrinter::emitFunctionEntryLabel();
  }

  void emitFunctionBodyStart() override {
    CurrentScopeEntry = nullptr;
    MachineFunction::const_iterator ParentEnd = MF->end();
    if (MF->usesWindowsUnwindInfo()) {
      for (MachineFunction::const_iterator MBBI = std::next(MF->begin());
           MBBI != MF->end(); ++MBBI) {
        if (MBBI->isEHFuncletEntry()) {
          ParentEnd = MBBI;
          break;
        }
      }
    }
    beginUnwindRegion(MF->begin(), ParentEnd, /*IsFunclet=*/false);
  }

  void emitBasicBlockStart(const MachineBasicBlock &MBB) override {
    assert(ActiveChkStubIdx == -1 && !InFrontLoadedChkCycle &&
           "Two-bundle chk.s cycle cannot cross basic block boundary");
    PrevBundleClosedGroup = true;
    if (MBB.isEHFuncletEntry() && !EmittedUnwindBody) {
      const IA64MachineFunctionInfo &IA64MFI =
          *MF->getInfo<IA64MachineFunctionInfo>();
      closePrologueAndOpenBody(IA64MFI);
    }
    AsmPrinter::emitBasicBlockStart(MBB);
    if (MBB.isEHFuncletEntry() && MF->usesWindowsUnwindInfo()) {
      CurrentScopeEntry = &MBB;
      // WinException::beginFunclet() has opened a new funclet procedure;
      // initialize SCRA unwind tracking for this funclet's prologue/epilogue.
      MachineFunction::const_iterator FuncletEnd = std::next(MBB.getIterator());
      while (FuncletEnd != MF->end() && !FuncletEnd->isEHFuncletEntry())
        ++FuncletEnd;
      beginUnwindRegion(MBB.getIterator(), FuncletEnd, /*IsFunclet=*/true);
    }
  }

  void emitFunctionBodyEnd() override {
    assert(ActiveChkStubIdx == -1 && !InFrontLoadedChkCycle &&
           "Unclosed two-bundle chk.s cycle at function end");
    PrevBundleClosedGroup = true;
    const IA64MachineFunctionInfo &IA64MFI =
        *MF->getInfo<IA64MachineFunctionInfo>();
    IA64TargetStreamer &TS = getTargetStreamer();

    if (!EmittedUnwindBody)
      closePrologueAndOpenBody(IA64MFI);

    // When Windows WinEH is active, WinException::endFunction() emits any
    // `.handlerdata` and closes the procedure via emitWinCFIEndProc() on both
    // COFF object output and textual assembly (-S). Only emit `.endp` directly
    // when WinEH is inactive (ELF or -exception-model=none).
    if (!MF->usesWindowsUnwindInfo())
      TS.emitEndp({CurrentCodeSym ? CurrentCodeSym : CurrentFnSym});
    CurrentCodeSym = nullptr;
    CurrentPrologueMBB = nullptr;
    InFunclet = false;
  }

  void emitInlineAsmStart() const override {
    if (InPrologue && MF) {
      const IA64MachineFunctionInfo &IA64MFI =
          *MF->getInfo<IA64MachineFunctionInfo>();
      const_cast<IA64AsmPrinter *>(this)->closePrologueAndOpenBody(IA64MFI);
    }
  }

  void emitInstruction(const MachineInstr *MI) override {
    if (MI->getOpcode() == IA64::STOP || MI->getOpcode() == IA64::STOP_TERM ||
        MI->isMetaInstruction() || MI->isDebugInstr())
      return;

    const IA64MachineFunctionInfo &IA64MFI =
        *MF->getInfo<IA64MachineFunctionInfo>();
    const bool HasFP = MF->getSubtarget().getFrameLowering()->hasFP(*MF);
    IA64TargetStreamer &TS = getTargetStreamer();
    const bool IsFrameSetup = MI->getFlag(MachineInstr::FrameSetup);

    if (InPrologue) {
      if (MI->getParent() != CurrentPrologueMBB ||
          (!IsFrameSetup && (RemainingFrameSetupBundles == 0 ||
                             isBundleControlFlowOrCall(*MI)))) {
        closePrologueAndOpenBody(IA64MFI);
      } else if (IsFrameSetup) {
        if (MI->isBundle()) {
          const MachineBasicBlock *MBB = MI->getParent();
          unsigned SubIdx = 0;
          for (auto MII = std::next(MI->getIterator()), MIE = MBB->instr_end();
               MII != MIE && MII->isInsideBundle(); ++MII) {
            if (MII->isDebugInstr() || MII->isMetaInstruction() ||
                MII->getOpcode() == IA64::STOP ||
                MII->getOpcode() == IA64::STOP_TERM)
              continue;
            if (MII->getFlag(MachineInstr::FrameSetup))
              inspectPrologueSubInst(*MII, IA64MFI, SubIdx);
            ++SubIdx;
          }
        } else {
          inspectPrologueSubInst(*MI, IA64MFI, /*SubIdx=*/0);
        }
      }
    }

    // Detect epilogue stack-pointer restoration in body regions and emit
    // `.restore sp` so SCRA B2/B3 epilogue descriptors record exact unwind time.
    if (EmittedUnwindBody && MI->getFlag(MachineInstr::FrameDestroy)) {
      bool EmittedRestore = false;
      unsigned RestoreSlotIdx = 0;
      if (MI->isBundle()) {
        const MachineBasicBlock *MBB = MI->getParent();
        unsigned SubIdx = 0;
        for (auto MII = std::next(MI->getIterator()), MIE = MBB->instr_end();
             MII != MIE && MII->isInsideBundle(); ++MII) {
          if (MII->isDebugInstr() || MII->isMetaInstruction() ||
              MII->getOpcode() == IA64::STOP ||
              MII->getOpcode() == IA64::STOP_TERM)
            continue;
          if (isEpilogueSpRestoreSubInst(*MII, IA64MFI, HasFP, InFunclet)) {
            EmittedRestore = true;
            RestoreSlotIdx = SubIdx;
            break;
          }
          ++SubIdx;
        }
      } else {
        EmittedRestore =
            isEpilogueSpRestoreSubInst(*MI, IA64MFI, HasFP, InFunclet);
      }
      if (EmittedRestore) {
        TS.emitUnwindRestoreSp(RestoreSlotIdx);
        if (RemainingEpilogueRestores > 0)
          --RemainingEpilogueRestores;
        if (MultiEpilogue)
          NeedNewBodyAfterRet = true;
      }
    }

    auto emitPackedBundle = [&](uint8_t Template,
                                std::initializer_list<MCInst> SubInsts) {
      MCInst Bundle;
      Bundle.setOpcode(IA64::BUNDLE);
      Bundle.addOperand(MCOperand::createImm(Template));
      for (const MCInst &Sub : SubInsts) {
        MCInst *HeapSub = OutContext.createMCInst();
        *HeapSub = Sub;
        Bundle.addOperand(MCOperand::createInst(HeapSub));
      }
      EmitToStreamer(*OutStreamer, Bundle);
    };

    auto emitCOFFImgRelSlot = [&](const MCSymbol *TargetSym,
                                  const Twine &Prefix) -> MCSymbol * {
      MCSymbol *RvaSym = OutContext.createTempSymbol(Prefix);
      const auto *CodeSec = static_cast<const MCSectionCOFF *>(
          OutStreamer->getCurrentSectionOnly());
      OutStreamer->pushSection();
      MCSectionCOFF *RDataSec = OutContext.getCOFFSection(
          ".rdata",
          COFF::IMAGE_SCN_CNT_INITIALIZED_DATA | COFF::IMAGE_SCN_MEM_READ);
      if (CodeSec) {
        if (const MCSymbol *KeySym = CodeSec->getCOMDATSymbol())
          RDataSec = OutContext.getAssociativeCOFFSection(RDataSec, KeySym);
      }
      OutStreamer->switchSection(RDataSec);
      OutStreamer->emitValueToAlignment(Align(4));
      OutStreamer->emitLabel(RvaSym);
      OutStreamer->emitCOFFImgRel32(TargetSym, 0);
      OutStreamer->popSection();
      return RvaSym;
    };

    if (MI->getOpcode() == IA64::CLEANUPRET) {
      assert(ActiveChkStubIdx == -1 && !InFrontLoadedChkCycle &&
             "CLEANUPRET cannot follow unclosed two-bundle chk.s cycle");
      PrevBundleClosedGroup = true;
      // { .mib ; nop.m 0 ; nop.i 0 ; br.ret.sptk.many b0 ;; }
      emitPackedBundle(
          0x11, {MCInstBuilder(IA64::NOP_M).addImm(0).addReg(IA64::P0),
                 MCInstBuilder(IA64::NOP_I).addImm(0).addReg(IA64::P0),
                 MCInstBuilder(IA64::BR_RET_SPTK_MANY)
                     .addReg(IA64::B0)
                     .addReg(IA64::P0)});
    } else if (MI->getOpcode() == IA64::PSEUDO_LOAD_BB_IMGREL) {
      assert(ActiveChkStubIdx == -1 && !InFrontLoadedChkCycle &&
             "PSEUDO_LOAD_BB_IMGREL cannot follow unclosed two-bundle chk.s "
             "cycle");
      PrevBundleClosedGroup = true;
      Register DstReg = MI->getOperand(0).getReg();
      const MCSymbol *TargetSym =
          GetBlockAddressSymbol(MI->getOperand(1).getBlockAddress());
      MCSymbol *RvaSym = emitCOFFImgRelSlot(TargetSym, "seh_lu_rva");
      const MCExpr *LtoffExpr = MCSpecifierExpr::create(
          MCSymbolRefExpr::create(RvaSym, OutContext), IA64::S_LTOFF,
          OutContext);
      // Bundle 1 (.m;mi;; = 0x0B): addl dst = @ltoff(RvaSym), r1 ;; ld8 dst = [dst] ; nop.i 0 ;;
      emitPackedBundle(
          0x0B, {MCInstBuilder(IA64::ADDL)
                     .addReg(DstReg)
                     .addExpr(LtoffExpr)
                     .addReg(IA64::R1)
                     .addReg(IA64::P0),
                 MCInstBuilder(IA64::LD8)
                     .addReg(DstReg)
                     .addReg(DstReg)
                     .addReg(IA64::P0),
                 MCInstBuilder(IA64::NOP_I).addImm(0).addReg(IA64::P0)});
      // Bundle 2 (.mmi;; = 0x09): ld4 dst = [dst] ; nop.m 0 ; nop.i 0 ;;
      emitPackedBundle(
          0x09, {MCInstBuilder(IA64::LD4)
                     .addReg(DstReg)
                     .addReg(DstReg)
                     .addReg(IA64::P0),
                 MCInstBuilder(IA64::NOP_M).addImm(0).addReg(IA64::P0),
                 MCInstBuilder(IA64::NOP_I).addImm(0).addReg(IA64::P0)});
    } else if (MI->getOpcode() == IA64::CATCHRET) {
      assert(ActiveChkStubIdx == -1 && !InFrontLoadedChkCycle &&
             "CATCHRET cannot follow unclosed two-bundle chk.s cycle");
      PrevBundleClosedGroup = true;
      const MachineBasicBlock *TargetMBB = MI->getOperand(0).getMBB();
      const MCSymbol *TargetSym = TargetMBB->isEHContTarget()
                                      ? TargetMBB->getEHContSymbol()
                                      : TargetMBB->getSymbol();
      if (TM.getTargetTriple().isOSBinFormatCOFF()) {
        // Windows IA-64 __CxxFrameHandler3 expects the 32-bit image-relative
        // RVA (@imagerel(TargetBB)) of the continuation target in r8.
        MCSymbol *RvaSym = emitCOFFImgRelSlot(TargetSym, "catchret_rva");

        const MCExpr *LtoffExpr = MCSpecifierExpr::create(
            MCSymbolRefExpr::create(RvaSym, OutContext), IA64::S_LTOFF,
            OutContext);
        // Bundle 1 (.m;mi;; = 0x0B): addl r8 = @ltoff(RvaSym), r1 ;; ld8 r8 = [r8] ; nop.i 0 ;;
        emitPackedBundle(
            0x0B, {MCInstBuilder(IA64::ADDL)
                       .addReg(IA64::R8)
                       .addExpr(LtoffExpr)
                       .addReg(IA64::R1)
                       .addReg(IA64::P0),
                   MCInstBuilder(IA64::LD8)
                       .addReg(IA64::R8)
                       .addReg(IA64::R8)
                       .addReg(IA64::P0),
                   MCInstBuilder(IA64::NOP_I).addImm(0).addReg(IA64::P0)});
        // Bundle 2 (.mib;; = 0x11): ld4 r8 = [r8] ; nop.i 0 ; br.ret.sptk.many b0 ;;
        emitPackedBundle(
            0x11, {MCInstBuilder(IA64::LD4)
                       .addReg(IA64::R8)
                       .addReg(IA64::R8)
                       .addReg(IA64::P0),
                   MCInstBuilder(IA64::NOP_I).addImm(0).addReg(IA64::P0),
                   MCInstBuilder(IA64::BR_RET_SPTK_MANY)
                       .addReg(IA64::B0)
                       .addReg(IA64::P0)});
      } else {
        const MCExpr *TargetExpr =
            MCSymbolRefExpr::create(TargetSym, OutContext);
        // Bundle 1 (.mlx;; = 0x05): nop.m 0 ; movl r8 = TargetSym ;;
        emitPackedBundle(
            0x05, {MCInstBuilder(IA64::NOP_M).addImm(0).addReg(IA64::P0),
                   MCInstBuilder(IA64::MOVL)
                       .addReg(IA64::R8)
                       .addExpr(TargetExpr)
                       .addReg(IA64::P0)});
        // Bundle 2 (.mib;; = 0x11): nop.m 0 ; nop.i 0 ; br.ret.sptk.many b0 ;;
        emitPackedBundle(
            0x11, {MCInstBuilder(IA64::NOP_M).addImm(0).addReg(IA64::P0),
                   MCInstBuilder(IA64::NOP_I).addImm(0).addReg(IA64::P0),
                   MCInstBuilder(IA64::BR_RET_SPTK_MANY)
                       .addReg(IA64::B0)
                       .addReg(IA64::P0)});
      }
    } else {
      IA64MCInstLower Lower(OutContext, *this);
      MCInst OutMI;
      MCSymbol *ChkBundleSym = nullptr;
      MCSymbol *ChkResumeSym = nullptr;
      auto isUncondBranchOrRet = [](const MachineInstr &SubMI) -> bool {
        if (!SubMI.isBranch() && !SubMI.isReturn())
          return false;
        const uint64_t TS = SubMI.getDesc().TSFlags;
        if (IA64::isModSchedBranch(TS) || IA64::isCountedBranch(TS))
          return false;
        if (!IA64::isPredicated(TS))
          return true;
        for (int I = static_cast<int>(SubMI.getNumOperands()) - 1; I >= 0;
             --I) {
          const MachineOperand &MO = SubMI.getOperand(I);
          if (MO.isReg() && !MO.isImplicit() && MO.isUse() &&
              IA64::PRRegClass.contains(MO.getReg()))
            return MO.getReg() == IA64::P0;
        }
        return false;
      };
      auto makeCanonicalNop = [](IA64::UnitKind U) -> MCInst {
        unsigned NopOpc = IA64::NOP_M;
        if (U == IA64::UnitI)
          NopOpc = IA64::NOP_I;
        else if (U == IA64::UnitF)
          NopOpc = IA64::NOP_F;
        else if (U == IA64::UnitB)
          NopOpc = IA64::NOP_B;
        return MCInstBuilder(NopOpc).addImm(0).addReg(IA64::P0);
      };

      if (MI->isBundle()) {
        uint8_t Template = 0x09;
        if (MI->getNumOperands() > 0 && MI->getOperand(0).isImm())
          Template = static_cast<uint8_t>(MI->getOperand(0).getImm() & 0x1F);
        const IA64::TemplateInfo &TI = IA64::getTemplateInfo(Template);
        const bool HasEndStop = (Template & 1U) != 0;
        OutMI.setOpcode(IA64::BUNDLE);
        OutMI.addOperand(MCOperand::createImm(Template));

        const MachineBasicBlock *MBB = MI->getParent();
        auto MII = MI->getIterator();
        auto MIE = MBB->instr_end();
        if (ActiveChkStubIdx >= 0) {
          assert(HasEndStop &&
                 "Second bundle of a chk.s cycle must end with a stop bit");
          IA64RecoveryEmitter::TailBundle TB;
          TB.Template = static_cast<uint8_t>(Template | 1U);
          bool HasRealTailOp = false;
          for (++MII; MII != MIE && MII->isInsideBundle(); ++MII) {
            if (MII->isDebugInstr() || MII->isMetaInstruction() ||
                MII->getOpcode() == IA64::STOP)
              continue;
            assert(!IA64RecoveryEmitter::isChkSPseudoOpc(MII->getOpcode()) &&
                   "At most one chk.s per cycle");
            MCInst *Sub = OutContext.createMCInst();
            Lower.lowerInstruction(&*MII, *Sub);
            OutMI.addOperand(MCOperand::createInst(Sub));
            TB.Slots.push_back(*Sub);
            const uint64_t SubTS = MII->getDesc().TSFlags;
            if (IA64::isNopOrHint(SubTS)) {
              TB.Units.push_back(IA64::UnitNone);
            } else {
              TB.Units.push_back(IA64::getUnitKind(SubTS));
              HasRealTailOp = true;
            }
            if (isUncondBranchOrRet(*MII))
              TB.EndsWithUncondBranch = true;
          }
          if (HasRealTailOp)
            RecoveryEmitter.addTailBundle(
                static_cast<unsigned>(ActiveChkStubIdx), std::move(TB));
          else
            RecoveryEmitter.ensureLastTailHasStop(
                static_cast<unsigned>(ActiveChkStubIdx));
          ChkResumeSym = RecoveryEmitter.getResumeSym(
              static_cast<unsigned>(ActiveChkStubIdx));
          ActiveChkStubIdx = -1;
        } else if (InFrontLoadedChkCycle) {
          assert(HasEndStop &&
                 "Second bundle of a front-loaded chk.s cycle must end with a "
                 "stop bit");
          for (++MII; MII != MIE && MII->isInsideBundle(); ++MII) {
            if (MII->isDebugInstr() || MII->isMetaInstruction() ||
                MII->getOpcode() == IA64::STOP)
              continue;
            assert(!IA64RecoveryEmitter::isChkSPseudoOpc(MII->getOpcode()) &&
                   "All chk.s ops in a front-loaded cycle must reside in "
                   "Bundle 0");
            MCInst *Sub = OutContext.createMCInst();
            Lower.lowerInstruction(&*MII, *Sub);
            OutMI.addOperand(MCOperand::createInst(Sub));
          }
          InFrontLoadedChkCycle = false;
        } else {
          unsigned ChkCount = 0;
          bool SawNonChkReal = false;
          bool AnyChkAfterNonChk = false;
          bool HasPostChkRealOp = false;
          for (auto Scan = std::next(MI->getIterator());
               Scan != MIE && Scan->isInsideBundle(); ++Scan) {
            if (Scan->isDebugInstr() || Scan->isMetaInstruction() ||
                Scan->getOpcode() == IA64::STOP)
              continue;
            if (IA64RecoveryEmitter::isChkSPseudoOpc(Scan->getOpcode())) {
              ++ChkCount;
              if (SawNonChkReal)
                AnyChkAfterNonChk = true;
            } else if (!IA64::isNopOrHint(Scan->getDesc().TSFlags)) {
              SawNonChkReal = true;
              if (ChkCount > 0)
                HasPostChkRealOp = true;
            }
          }

          // Front-Loaded Resume-at-Bundle-0: when Bundle 0 starts a fresh
          // 16-byte aligned instruction group with all chk.s ops leading
          // (zero real non-chk.s ops before any chk.s), emit a shared resume
          // label right before Bundle 0 so cold recovery stubs reload DstReg
          // with zero tail-op replay and re-enter Bundle 0 directly.
          const bool UseResumeAtBundle0 =
              ChkCount > 0 && PrevBundleClosedGroup && TI.MidStopSlot < 0 &&
              !AnyChkAfterNonChk &&
              (ChkCount > 1 || HasPostChkRealOp || !HasEndStop);

          if (UseResumeAtBundle0) {
            ChkBundleSym = OutContext.createTempSymbol("chk_res");
            for (++MII; MII != MIE && MII->isInsideBundle(); ++MII) {
              if (MII->isDebugInstr() || MII->isMetaInstruction() ||
                  MII->getOpcode() == IA64::STOP)
                continue;
              MCInst *Sub = OutContext.createMCInst();
              if (IA64RecoveryEmitter::isChkSPseudoOpc(MII->getOpcode()))
                RecoveryEmitter.lowerChkSPseudo(*MII, OutContext,
                                                CurrentScopeEntry, *Sub,
                                                ChkBundleSym);
              else
                Lower.lowerInstruction(&*MII, *Sub);
              OutMI.addOperand(MCOperand::createInst(Sub));
            }
            InFrontLoadedChkCycle = !HasEndStop;
          } else {
            int FoundChkStubIdx = -1;
            IA64RecoveryEmitter::TailBundle TB;
            TB.Template = HasEndStop ? static_cast<uint8_t>(Template | 1U)
                                     : static_cast<uint8_t>(Template & 0xFE);
            bool HasRealTailOp = false;
            unsigned SlotIdx = 0;
            for (++MII; MII != MIE && MII->isInsideBundle(); ++MII) {
              if (MII->isDebugInstr() || MII->isMetaInstruction() ||
                  MII->getOpcode() == IA64::STOP)
                continue;
              MCInst *Sub = OutContext.createMCInst();
              if (IA64RecoveryEmitter::isChkSPseudoOpc(MII->getOpcode())) {
                assert(FoundChkStubIdx < 0 &&
                       "At most one chk.s per non-front-loaded bundle");
                FoundChkStubIdx = static_cast<int>(
                    RecoveryEmitter.lowerChkSPseudo(*MII, OutContext,
                                                    CurrentScopeEntry, *Sub));
                for (unsigned K = 0; K <= SlotIdx; ++K) {
                  TB.Slots.push_back(makeCanonicalNop(TI.SlotUnits[K]));
                  TB.Units.push_back(IA64::UnitNone);
                }
              } else {
                Lower.lowerInstruction(&*MII, *Sub);
                if (FoundChkStubIdx >= 0) {
                  TB.Slots.push_back(*Sub);
                  const uint64_t SubTS = MII->getDesc().TSFlags;
                  if (IA64::isNopOrHint(SubTS)) {
                    TB.Units.push_back(IA64::UnitNone);
                  } else {
                    TB.Units.push_back(IA64::getUnitKind(SubTS));
                    HasRealTailOp = true;
                  }
                  if (isUncondBranchOrRet(*MII))
                    TB.EndsWithUncondBranch = true;
                }
              }
              OutMI.addOperand(MCOperand::createInst(Sub));
              ++SlotIdx;
            }
            if (FoundChkStubIdx >= 0) {
              if (HasRealTailOp)
                RecoveryEmitter.addTailBundle(
                    static_cast<unsigned>(FoundChkStubIdx), std::move(TB));
              if (HasEndStop)
                ChkResumeSym = RecoveryEmitter.getResumeSym(
                    static_cast<unsigned>(FoundChkStubIdx));
              else
                ActiveChkStubIdx = FoundChkStubIdx;
            }
          }
        }
        PrevBundleClosedGroup = HasEndStop;
        if (OutMI.getNumOperands() <= 1)
          return;
      } else if (IA64RecoveryEmitter::isChkSPseudoOpc(MI->getOpcode())) {
        assert(ActiveChkStubIdx == -1 && !InFrontLoadedChkCycle &&
               "Standalone chk.s cannot follow unclosed two-bundle cycle");
        PrevBundleClosedGroup = true;
        unsigned StubIdx = RecoveryEmitter.lowerChkSPseudo(
            *MI, OutContext, CurrentScopeEntry, OutMI);
        ChkResumeSym = RecoveryEmitter.getResumeSym(StubIdx);
      } else {
        assert(ActiveChkStubIdx == -1 && !InFrontLoadedChkCycle &&
               "Unbundled instruction cannot follow unclosed two-bundle cycle");
        PrevBundleClosedGroup = true;
        Lower.lowerInstruction(MI, OutMI);
      }

      if (ChkBundleSym)
        OutStreamer->emitLabel(ChkBundleSym);
      EmitToStreamer(*OutStreamer, OutMI);
      if (ChkResumeSym)
        OutStreamer->emitLabel(ChkResumeSym);
    }

    // Close the SCRA prologue region immediately after emitting the last
    // FrameSetup bundle so subsequent body bundles or inline asm land in
    // `.body` cleanly.
    if (InPrologue && IsFrameSetup) {
      if (RemainingFrameSetupBundles > 0)
        --RemainingFrameSetupBundles;
      if (RemainingFrameSetupBundles == 0)
        closePrologueAndOpenBody(IA64MFI);
    }

    // In functions with mid-function epilogues, split the body unwind region
    // right after a non-final return bundle and restore the saved prologue
    // state via `.copy_state 1` for subsequent basic blocks.
    if (NeedNewBodyAfterRet && isBundleReturn(*MI)) {
      NeedNewBodyAfterRet = false;
      const MachineBasicBlock *CurMBB = MI->getParent();
      auto NextMBBI = std::next(CurMBB->getIterator());
      bool HasFollowingCode =
          (NextMBBI != MF->end() && !NextMBBI->isEHFuncletEntry()) ||
          (RemainingEpilogueRestores > 0);
      if (HasFollowingCode) {
        TS.emitUnwindBody();
        TS.emitUnwindCopyState(1);
      }
    }
  }

  static bool isVolatileInlineAsmMem(const MachineInstr *MI, unsigned OpNo) {
    if (MI->isInlineAsm() && OpNo > InlineAsm::MIOp_FirstOperand &&
        MI->getOperand(OpNo - 1).isImm()) {
      const InlineAsm::Flag F(
          static_cast<unsigned>(MI->getOperand(OpNo - 1).getImm()));
      if (F.isMemKind() &&
          F.getMemoryConstraintID() == InlineAsm::ConstraintCode::Q)
        return false; // GCC IA-64 'Q' explicitly denotes non-volatile memory.
    }
    for (const MachineMemOperand *MMO : MI->memoperands())
      if (MMO->isVolatile())
        return true;
    if (MI->isInlineAsm() &&
        MI->getNumOperands() > InlineAsm::MIOp_ExtraInfo &&
        MI->getOperand(InlineAsm::MIOp_ExtraInfo).isImm()) {
      return (MI->getOperand(InlineAsm::MIOp_ExtraInfo).getImm() &
              InlineAsm::Extra_HasSideEffects) != 0;
    }
    return false;
  }

  bool PrintAsmOperand(const MachineInstr *MI, unsigned OpNo,
                       const char *ExtraCode, raw_ostream &O) override {
    if (ExtraCode && ExtraCode[0]) {
      if (ExtraCode[1] == '\0') {
        const MachineOperand &MO = MI->getOperand(OpNo);
        switch (ExtraCode[0]) {
        case 'r':
          // Print r0 for constant 0, otherwise the register name.
          if (MO.isImm()) {
            if (MO.getImm() == 0) {
              O << "r0";
              return false;
            }
            return true;
          }
          if (MO.isReg()) {
            printOperand(MI, OpNo, O);
            return false;
          }
          return true;
        case 'F':
          // Print f0 / f1 for +0.0 / +1.0 immediates, otherwise the FP reg.
          if (MO.isFPImm()) {
            const APFloat &APF = MO.getFPImm()->getValueAPF();
            if (APF.isPosZero()) {
              O << "f0";
              return false;
            }
            if (APF.isExactlyValue(1.0)) {
              O << "f1";
              return false;
            }
            return true;
          }
          if (MO.isImm()) {
            if (MO.getImm() == 0) {
              O << "f0";
              return false;
            }
            if (MO.getImm() == 1) {
              O << "f1";
              return false;
            }
            return true;
          }
          if (MO.isReg()) {
            printOperand(MI, OpNo, O);
            return false;
          }
          return true;
        case 'O':
          if (isVolatileInlineAsmMem(MI, OpNo))
            O << ".acq";
          return false;
        case 'Q':
          if (isVolatileInlineAsmMem(MI, OpNo))
            O << ".rel";
          return false;
        default:
          break;
        }
      }
      return AsmPrinter::PrintAsmOperand(MI, OpNo, ExtraCode, O);
    }
    printOperand(MI, OpNo, O);
    return false;
  }

  bool PrintAsmMemoryOperand(const MachineInstr *MI, unsigned OpNo,
                             const char *ExtraCode, raw_ostream &O) override {
    if (ExtraCode && ExtraCode[0]) {
      if (ExtraCode[1] == '\0') {
        if (ExtraCode[0] == 'O') {
          if (isVolatileInlineAsmMem(MI, OpNo))
            O << ".acq";
          return false;
        }
        if (ExtraCode[0] == 'Q') {
          if (isVolatileInlineAsmMem(MI, OpNo))
            O << ".rel";
          return false;
        }
      }
      return true;
    }
    O << '[';
    printOperand(MI, OpNo, O);
    O << ']';
    return false;
  }
};

} // end anonymous namespace

char IA64AsmPrinter::ID = 0;

INITIALIZE_PASS(IA64AsmPrinter, "ia64-asm-printer", "IA-64 Assembly Printer",
                false, false)

extern "C" LLVM_ABI LLVM_EXTERNAL_VISIBILITY void
LLVMInitializeIA64AsmPrinter() {
  RegisterAsmPrinter<IA64AsmPrinter> X(getTheIA64Target());
}

PreservedAnalyses IA64AsmPrinterBeginPass::run(Module &M,
                                               ModuleAnalysisManager &MAM) {
  IA64AsmPrinter &AsmPrinter = static_cast<IA64AsmPrinter &>(
      MAM.getResult<AsmPrinterAnalysis>(M).getPrinter());
  setupModuleAsmPrinter(M, MAM, AsmPrinter);
  AsmPrinter.doInitialization(M);
  return PreservedAnalyses::all();
}

PreservedAnalyses
IA64AsmPrinterPass::run(MachineFunction &MF,
                        MachineFunctionAnalysisManager &MFAM) {
  IA64AsmPrinter &AsmPrinter = static_cast<IA64AsmPrinter &>(
      MFAM.getResult<ModuleAnalysisManagerMachineFunctionProxy>(MF)
          .getCachedResult<AsmPrinterAnalysis>(*MF.getFunction().getParent())
          ->getPrinter());
  setupMachineFunctionAsmPrinter(MFAM, MF, AsmPrinter);
  AsmPrinter.runOnMachineFunction(MF);
  return PreservedAnalyses::all();
}

PreservedAnalyses IA64AsmPrinterEndPass::run(Module &M,
                                             ModuleAnalysisManager &MAM) {
  IA64AsmPrinter &AsmPrinter = static_cast<IA64AsmPrinter &>(
      MAM.getResult<AsmPrinterAnalysis>(M).getPrinter());
  setupModuleAsmPrinter(M, MAM, AsmPrinter);
  AsmPrinter.doFinalization(M);
  return PreservedAnalyses::all();
}
