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
#include "IA64Subtarget.h"
#include "IA64TargetMachine.h"
#include "MCTargetDesc/IA64BaseInfo.h"
#include "MCTargetDesc/IA64InstPrinter.h"
#include "MCTargetDesc/IA64TargetStreamer.h"
#include "TargetInfo/IA64TargetInfo.h"
#include "llvm/ADT/APInt.h"
#include "llvm/ADT/SmallPtrSet.h"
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
#include "llvm/Support/IA64Unwind.h"
#include "llvm/Support/MathExtras.h"
#include "llvm/Support/raw_ostream.h"
#include <initializer_list>
#include <iterator>
#include <optional>

#define DEBUG_TYPE "asm-printer"

using namespace llvm;

namespace {

class IA64AsmPrinter : public AsmPrinter {
  MCSymbol *CurrentCodeSym = nullptr;
  MCSymbol *CurrentColdSym = nullptr;
  bool InPrologue = false;
  bool InFunclet = false;
  bool ParentProcClosedEarly = false;
  bool InColdSectionProc = false;
  bool EmittedUnwindBody = false;
  bool MultiEpilogue = false;
  bool NeedNewBodyAfterRet = false;
  bool ShrinkWrapped = false;
  bool PrologueEmitted = false;
  unsigned CurrentUnwindState = 1;
  unsigned RemainingFrameSetupBundles = 0;
  unsigned RemainingEpilogueRestores = 0;
  const MachineBasicBlock *CurrentPrologueMBB = nullptr;
  SmallPtrSet<const MachineBasicBlock *, 16> OutsideFrameMBBs;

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
    // Sibling tail calls expand from PSEUDO_TAIL_CALL to BR_COND_SPTK_MANY
    // targeting a GlobalAddress/ExternalSymbol rather than an MBB.
    return MI.isBranch() && MI.getNumOperands() >= 1 &&
           (MI.getOperand(0).isGlobal() || MI.getOperand(0).isSymbol());
  }

  static bool isControlFlowSubInst(const MachineInstr &MI) {
    return MI.isCall() || MI.isBranch() || MI.isReturn() || MI.isTerminator() ||
           MI.getFlag(MachineInstr::FrameDestroy);
  }

  static bool isBundleControlFlowOrCall(const MachineInstr &MI) {
    if (isControlFlowSubInst(MI))
      return true;
    if (!MI.isBundle())
      return false;
    const MachineBasicBlock *MBB = MI.getParent();
    for (auto MII = std::next(MI.getIterator()), MIE = MBB->instr_end();
         MII != MIE && MII->isInsideBundle(); ++MII) {
      if (isControlFlowSubInst(*MII))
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

  // Snapshot of the parent function's prologue unwind descriptors captured
  // before hot prologue emission clears Pending*, so split cold `.proc`
  // regions in `.text$zy` / `.text.split.<fn>` can emit SCRA §11.4
  // zero-length cloned-prologue descriptors (RLen = 0, t = 0).
  struct SavedParentPrologue {
    bool PfsSave = false;
    bool RpSave = false;
    bool UnatSave = false;
    bool PriUnatSave = false;
    bool PrSave = false;
    bool LcSave = false;
    bool Vframe = false;
    bool Fframe = false;
    SmallVector<PendingCSRSpill, 8> CSRSpills;
  };
  SavedParentPrologue ParentPrologueSnapshot;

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

  IA64TargetStreamer &getTargetStreamer() const {
    return static_cast<IA64TargetStreamer &>(
        *OutStreamer->getTargetStreamer());
  }

  /// Return the signed 32-bit psp-relative /GS cookie offset when the current
  /// Windows COFF procedure uses __GSHandlerCheck without a separate EH
  /// personality (matching WinException::getNTUWGSCookieOffset).
  std::optional<int32_t> getSplitGSCookieOffset() const {
    if (!TM.getTargetTriple().isOSBinFormatCOFF() ||
        !TM.getTargetTriple().isOSMSVCRT() || !MF->usesWindowsUnwindInfo() ||
        MF->getFunction().hasPersonalityFn())
      return std::nullopt;
    const MachineFrameInfo &MFI = MF->getFrameInfo();
    if (!MFI.hasStackProtectorIndex())
      return std::nullopt;
    if (MF->getSubtarget().getRegisterInfo()->hasStackRealignment(*MF))
      return std::nullopt;
    int64_t Off = MFI.getObjectOffset(MFI.getStackProtectorIndex());
    if (!isInt<32>(Off) || (Off & 7) != 0)
      return std::nullopt;
    return static_cast<int32_t>(Off);
  }

  void attachSplitGSHandlerIfNeeded(IA64TargetStreamer &TS) {
    if (!getSplitGSCookieOffset())
      return;
    TS.setUnwindFlags(IA64Unwind::UNW_FLAG_EHANDLER |
                      IA64Unwind::UNW_FLAG_UHANDLER);
    TS.emitUnwindPersonality(OutContext.getOrCreateSymbol("__GSHandlerCheck"));
  }

  void emitSplitGSHandlerDataIfNeeded() {
    auto Off = getSplitGSCookieOffset();
    if (!Off)
      return;
    auto SavedSec = OutStreamer->getCurrentSection();
    getTargetStreamer().emitUnwindHandlerData();
    if (OutStreamer->isVerboseAsm())
      OutStreamer->AddComment("GS handler data (cookie offset | flags)");
    OutStreamer->emitInt32(static_cast<uint32_t>(*Off));
    if (SavedSec.first && OutStreamer->getCurrentSection() != SavedSec)
      OutStreamer->switchSection(SavedSec.first, SavedSec.second);
  }

  void closePrologueAndOpenBody(const IA64MachineFunctionInfo &IA64MFI) {
    if (EmittedUnwindBody)
      return;
    flushPendingPrologueUnwind(IA64MFI);
    IA64TargetStreamer &TS = getTargetStreamer();
    TS.emitUnwindBody();
    if (MultiEpilogue || ShrinkWrapped)
      TS.emitUnwindLabelState(1);
    InPrologue = false;
    EmittedUnwindBody = true;
    CurrentUnwindState = 1;
  }

  void flushPendingPrologueUnwind(const IA64MachineFunctionInfo &IA64MFI) {
    IA64TargetStreamer &TS = getTargetStreamer();
    if (PendingPfsSave) {
      TS.emitUnwindSave("ar.pfs", IA64MFI.getSavePfsReg());
      PendingPfsSave = false;
    }
    if (PendingRpSave) {
      TS.emitUnwindSave("rp", IA64MFI.getSaveRpReg());
      PendingRpSave = false;
    }
    if (PendingUnatSave) {
      TS.emitUnwindSave("ar.unat", IA64MFI.getSaveUnatReg());
      PendingUnatSave = false;
    }
    if (PendingPriUnatSave) {
      TS.emitUnwindSave("@priunat", IA64MFI.getSavePriUnatReg());
      PendingPriUnatSave = false;
    }
    if (PendingPrSave) {
      TS.emitUnwindSave("pr", IA64MFI.getSavePrReg());
      PendingPrSave = false;
    }
    if (PendingLcSave) {
      TS.emitUnwindSave("ar.lc", IA64MFI.getSaveLcReg());
      PendingLcSave = false;
    }
    if (PendingVframe) {
      TS.emitUnwindVframe(IA64MFI.getSaveSpReg());
      PendingVframe = false;
    }
    if (PendingFframe) {
      TS.emitUnwindFframe(static_cast<int64_t>(IA64MFI.getFixedFrameSize()));
      PendingFframe = false;
    }
    for (PendingCSRSpill &Entry : PendingCSRSpills)
      emitCSRSpillUnwind(Entry);
  }

  void emitClonedParentPrologueUnwind(const IA64MachineFunctionInfo &IA64MFI) {
    IA64TargetStreamer &TS = getTargetStreamer();
    if (ParentPrologueSnapshot.PfsSave)
      TS.emitUnwindSave("ar.pfs", IA64MFI.getSavePfsReg());
    if (ParentPrologueSnapshot.RpSave)
      TS.emitUnwindSave("rp", IA64MFI.getSaveRpReg());
    if (ParentPrologueSnapshot.UnatSave)
      TS.emitUnwindSave("ar.unat", IA64MFI.getSaveUnatReg());
    if (ParentPrologueSnapshot.PriUnatSave)
      TS.emitUnwindSave("@priunat", IA64MFI.getSavePriUnatReg());
    if (ParentPrologueSnapshot.PrSave)
      TS.emitUnwindSave("pr", IA64MFI.getSavePrReg());
    if (ParentPrologueSnapshot.LcSave)
      TS.emitUnwindSave("ar.lc", IA64MFI.getSaveLcReg());
    if (ParentPrologueSnapshot.Vframe)
      TS.emitUnwindVframe(IA64MFI.getSaveSpReg());
    if (ParentPrologueSnapshot.Fframe)
      TS.emitUnwindFframe(static_cast<int64_t>(IA64MFI.getFixedFrameSize()));
    for (PendingCSRSpill Entry : ParentPrologueSnapshot.CSRSpills) {
      Entry.Emitted = false;
      emitCSRSpillUnwind(Entry);
    }
  }

  void inspectPrologueSubInst(const MachineInstr &Sub,
                              const IA64MachineFunctionInfo &IA64MFI,
                              unsigned SubIdx) {
    IA64TargetStreamer &TS = getTargetStreamer();
    unsigned Opc = Sub.getOpcode();

    if (PendingPfsSave && Opc == IA64::ALLOC) {
      TS.emitUnwindSave("ar.pfs", IA64MFI.getSavePfsReg(), SubIdx);
      PendingPfsSave = false;
    } else if (PendingRpSave && Opc == IA64::MOV_FROM_BR &&
               Sub.getNumOperands() >= 2 && Sub.getOperand(0).isReg() &&
               Sub.getOperand(0).getReg() == IA64MFI.getSaveRpReg()) {
      TS.emitUnwindSave("rp", IA64MFI.getSaveRpReg(), SubIdx);
      PendingRpSave = false;
    } else if (PendingUnatSave && Opc == IA64::MOV_FROM_AR_M &&
               Sub.getNumOperands() >= 2 && Sub.getOperand(0).isReg() &&
               Sub.getOperand(0).getReg() == IA64MFI.getSaveUnatReg()) {
      TS.emitUnwindSave("ar.unat", IA64MFI.getSaveUnatReg(), SubIdx);
      PendingUnatSave = false;
    } else if (PendingPriUnatSave && Opc == IA64::MOV_FROM_AR_M &&
               Sub.getNumOperands() >= 2 && Sub.getOperand(0).isReg() &&
               Sub.getOperand(0).getReg() == IA64MFI.getSavePriUnatReg()) {
      TS.emitUnwindSave("@priunat", IA64MFI.getSavePriUnatReg(), SubIdx);
      PendingPriUnatSave = false;
    } else if (PendingPrSave && Opc == IA64::MOV_FROM_PR &&
               Sub.getNumOperands() >= 1 && Sub.getOperand(0).isReg() &&
               Sub.getOperand(0).getReg() == IA64MFI.getSavePrReg()) {
      TS.emitUnwindSave("pr", IA64MFI.getSavePrReg(), SubIdx);
      PendingPrSave = false;
    } else if (PendingLcSave && Opc == IA64::MOV_FROM_AR_I &&
               Sub.getNumOperands() >= 2 && Sub.getOperand(0).isReg() &&
               Sub.getOperand(0).getReg() == IA64MFI.getSaveLcReg()) {
      TS.emitUnwindSave("ar.lc", IA64MFI.getSaveLcReg(), SubIdx);
      PendingLcSave = false;
    } else if (PendingVframe && Opc == IA64::ADDS &&
               Sub.getNumOperands() >= 3 && Sub.getOperand(0).isReg() &&
               Sub.getOperand(0).getReg() == IA64MFI.getSaveSpReg()) {
      TS.emitUnwindVframe(IA64MFI.getSaveSpReg(), SubIdx);
      PendingVframe = false;
    } else if (PendingFframe && (Opc == IA64::ADDS || Opc == IA64::ADD) &&
               Sub.getNumOperands() >= 1 && Sub.getOperand(0).isReg() &&
               Sub.getOperand(0).getReg() == IA64::R12) {
      TS.emitUnwindFframe(static_cast<int64_t>(IA64MFI.getFixedFrameSize()),
                          SubIdx);
      PendingFframe = false;
    } else if ((Opc == IA64::ST8_SPILL || Opc == IA64::ST8_SPILL_NTA ||
                Opc == IA64::STF_SPILL || Opc == IA64::STF_SPILL_NTA) &&
               Sub.getNumOperands() >= 2 && Sub.getOperand(1).isReg()) {
      MCRegister SpilledReg = Sub.getOperand(1).getReg().asMCReg();
      for (PendingCSRSpill &Entry : PendingCSRSpills) {
        if (!Entry.Emitted && Entry.Reg == SpilledReg) {
          emitCSRSpillUnwind(Entry, SubIdx);
          break;
        }
      }
    } else if ((Opc == IA64::ST8_SPILL_IMM || Opc == IA64::ST8_SPILL_NTA_IMM ||
                Opc == IA64::STF_SPILL_IMM || Opc == IA64::STF_SPILL_NTA_IMM) &&
               Sub.getNumOperands() >= 3 && Sub.getOperand(2).isReg()) {
      // Post-increment spill chains place the spilled CSR register at Op2
      // (`st8.spill [rBase] = rCSR, imm9` -> Op0=rBase_wb, Op1=rBase, Op2=rCSR).
      MCRegister SpilledReg = Sub.getOperand(2).getReg().asMCReg();
      for (PendingCSRSpill &Entry : PendingCSRSpills) {
        if (!Entry.Emitted && Entry.Reg == SpilledReg) {
          emitCSRSpillUnwind(Entry, SubIdx);
          break;
        }
      }
    } else if (Opc == IA64::ST8 && Sub.hasOneMemOperand()) {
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
    ShrinkWrapped = false;
    PrologueEmitted = false;
    CurrentUnwindState = 1;
    RemainingFrameSetupBundles = 0;
    RemainingEpilogueRestores = 0;
    CurrentPrologueMBB = nullptr;
    OutsideFrameMBBs.clear();

    const MachineFrameInfo &MFI = MF->getFrameInfo();
    bool HasGRSpill = llvm::any_of(
        MFI.getCalleeSavedInfo(), [](const CalleeSavedInfo &CS) {
          return !CS.isSpilledToReg() &&
                 IA64::GRRegClass.contains(CS.getReg());
        });

    PendingPfsSave =
        IA64MFI.getUsesAlloc() && IA64MFI.getSavePfsReg().isValid();
    PendingRpSave = IA64MFI.getSaveRpReg().isValid();
    PendingUnatSave =
        IA64MFI.getSaveUnatReg().isValid() && (!IsFunclet || HasGRSpill);
    PendingPriUnatSave = !IsFunclet && IA64MFI.getSavePriUnatReg().isValid();
    PendingPrSave = IA64MFI.getSavePrReg().isValid();
    PendingLcSave = !IsFunclet && IA64MFI.getSaveLcReg().isValid();
    PendingVframe = !IsFunclet && HasFP && IA64MFI.getSaveSpReg().isValid();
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

    if (!IsFunclet) {
      ParentPrologueSnapshot.PfsSave = PendingPfsSave;
      ParentPrologueSnapshot.RpSave = PendingRpSave;
      ParentPrologueSnapshot.UnatSave = PendingUnatSave;
      ParentPrologueSnapshot.PriUnatSave = PendingPriUnatSave;
      ParentPrologueSnapshot.PrSave = PendingPrSave;
      ParentPrologueSnapshot.LcSave = PendingLcSave;
      ParentPrologueSnapshot.Vframe = PendingVframe;
      ParentPrologueSnapshot.Fframe = PendingFframe;
      ParentPrologueSnapshot.CSRSpills = PendingCSRSpills;
    }

    const MachineInstr *FirstRealMI = nullptr;
    const MachineBasicBlock *PrologueMBB = nullptr;
    SmallVector<const MachineBasicBlock *, 4> RestoreMBBs;

    for (auto MBBI = StartMBB; MBBI != EndMBB; ++MBBI) {
      const MachineBasicBlock &MBB = *MBBI;
      for (const MachineInstr &MI : MBB) {
        if (MI.getOpcode() == IA64::STOP || MI.isMetaInstruction() ||
            MI.isDebugInstr() || MI.isInlineAsm())
          continue;

        if (!FirstRealMI)
          FirstRealMI = &MI;

        if (MI.getFlag(MachineInstr::FrameSetup)) {
          if (!PrologueMBB)
            PrologueMBB = &MBB;
          if (&MBB == PrologueMBB)
            ++RemainingFrameSetupBundles;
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
          RestoreMBBs.push_back(&MBB);
        }
      }
    }

    CurrentPrologueMBB = PrologueMBB;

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

    if (!IsFunclet && RemainingFrameSetupBundles > 0 && FirstRealMI &&
        !FirstRealMI->getFlag(MachineInstr::FrameSetup) && PrologueMBB) {
      // Shrink-wrapped procedure (including when IfConverter merged a
      // pre-prologue diamond or early-exit branch before SavePoint into
      // StartMBB): emit a 0-length leaf prologue + body labeled state 2 for
      // pre-prologue / early-exit regions, then open the real `.prologue` when
      // PrologueMBB's FrameSetup bundles begin.
      ShrinkWrapped = true;
      SmallVector<const MachineBasicBlock *, 16> Worklist;
      if (PrologueMBB != &*StartMBB) {
        Worklist.push_back(&*StartMBB);
        OutsideFrameMBBs.insert(&*StartMBB);
      } else {
        // PrologueMBB == StartMBB: StartMBB itself executes pre-prologue
        // bundles in state 2 and transitions to state 1 at FrameSetup. Only
        // targets of branches appearing strictly before the first FrameSetup
        // bundle (and not targeted post-prologue) are pre-prologue
        // OutsideFrameMBBs.
        SmallPtrSet<const MachineBasicBlock *, 8> PostPrologueTargets;
        SmallVector<const MachineBasicBlock *, 8> PrePrologueTargets;
        bool SeenSetup = false;
        auto collectMBBTargets =
            [](const MachineInstr &Inst,
               SmallVectorImpl<const MachineBasicBlock *> &Out) {
              auto addOps = [&](const MachineInstr &OpMI) {
                for (const MachineOperand &MO : OpMI.operands())
                  if (MO.isMBB() && MO.getMBB())
                    Out.push_back(MO.getMBB());
              };
              if (Inst.isBundle()) {
                for (auto MII = std::next(Inst.getIterator()),
                          MIE = Inst.getParent()->instr_end();
                     MII != MIE && MII->isInsideBundle(); ++MII)
                  addOps(*MII);
              } else {
                addOps(Inst);
              }
            };
        for (const MachineInstr &MI : *StartMBB) {
          if (MI.getOpcode() == IA64::STOP || MI.isMetaInstruction() ||
              MI.isDebugInstr())
            continue;
          if (MI.getFlag(MachineInstr::FrameSetup))
            SeenSetup = true;
          SmallVector<const MachineBasicBlock *, 4> Tgts;
          collectMBBTargets(MI, Tgts);
          for (const MachineBasicBlock *T : Tgts) {
            if (SeenSetup)
              PostPrologueTargets.insert(T);
            else
              PrePrologueTargets.push_back(T);
          }
        }
        if (SeenSetup && !llvm::is_contained(RestoreMBBs, &*StartMBB)) {
          auto NextMBB = std::next(StartMBB);
          if (NextMBB != EndMBB && StartMBB->isSuccessor(&*NextMBB))
            PostPrologueTargets.insert(&*NextMBB);
        }
        for (const MachineBasicBlock *T : PrePrologueTargets) {
          if (T != PrologueMBB && !PostPrologueTargets.count(T) &&
              OutsideFrameMBBs.insert(T).second)
            Worklist.push_back(T);
        }
      }
      while (!Worklist.empty()) {
        const MachineBasicBlock *Cur = Worklist.pop_back_val();
        for (const MachineBasicBlock *Succ : Cur->successors()) {
          if (Succ == PrologueMBB)
            continue;
          if (OutsideFrameMBBs.insert(Succ).second)
            Worklist.push_back(Succ);
        }
      }
      for (const MachineBasicBlock *RMBB : RestoreMBBs) {
        for (const MachineBasicBlock *Succ : RMBB->successors()) {
          if (Succ != PrologueMBB && OutsideFrameMBBs.insert(Succ).second)
            Worklist.push_back(Succ);
        }
      }
      while (!Worklist.empty()) {
        const MachineBasicBlock *Cur = Worklist.pop_back_val();
        for (const MachineBasicBlock *Succ : Cur->successors()) {
          if (Succ != PrologueMBB && OutsideFrameMBBs.insert(Succ).second)
            Worklist.push_back(Succ);
        }
      }
      for (const MachineBasicBlock *RecMBB : IA64MFI.getOutsideFrameRecMBBs())
        OutsideFrameMBBs.insert(RecMBB);

      IA64TargetStreamer &TS = getTargetStreamer();
      TS.emitUnwindPrologue(0, -1);
      TS.emitUnwindBody();
      TS.emitUnwindLabelState(2);
      InPrologue = false;
      EmittedUnwindBody = true;
      PrologueEmitted = false;
      CurrentUnwindState = 2;
      return;
    }

    getTargetStreamer().emitUnwindPrologue(0, -1);
    PrologueEmitted = true;
    CurrentUnwindState = 1;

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

  bool hasExplicitWinCFIRanges() const override {
    return MF && MF->hasBBSections() && !MF->hasEHFunclets() &&
           !MF->getFunction().hasPersonalityFn();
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

      // When Windows WinEH is active without split cold sections,
      // WinException::beginFunction() opens the procedure via
      // emitWinCFIStartProc(CurrentCodeSym). When WinEH is off or when
      // IA64AsmPrinter manages explicit split hot/cold `.proc` ranges, open
      // `.proc` directly here.
      if (!MF->usesWindowsUnwindInfo() || hasExplicitWinCFIRanges())
        TS.emitProc({CurrentCodeSym});
      CurrentCodeSym->redefineIfPossible();
      OutStreamer->emitLabel(CurrentCodeSym);
      if (hasExplicitWinCFIRanges())
        attachSplitGSHandlerIfNeeded(TS);
      return;
    }

    // ELF64 IA-64: single `.text` procedure symbol.
    CurrentCodeSym = CurrentFnSym;
    TS.emitProc({CurrentFnSym});
    AsmPrinter::emitFunctionEntryLabel();
  }

  void emitFunctionBodyStart() override {
    ParentProcClosedEarly = false;
    InColdSectionProc = false;
    CurrentColdSym = nullptr;
    MachineFunction::const_iterator ParentEnd = MF->end();
    for (MachineFunction::const_iterator MBBI = std::next(MF->begin());
         MBBI != MF->end(); ++MBBI) {
      if (MBBI->isEHFuncletEntry() || MBBI->isBeginSection()) {
        ParentEnd = MBBI;
        break;
      }
    }
    beginUnwindRegion(MF->begin(), ParentEnd, /*IsFunclet=*/false);
  }

  void emitBasicBlockStart(const MachineBasicBlock &MBB) override {
    if (MBB.isEHFuncletEntry() && !EmittedUnwindBody) {
      const IA64MachineFunctionInfo &IA64MFI =
          *MF->getInfo<IA64MachineFunctionInfo>();
      closePrologueAndOpenBody(IA64MFI);
    }
    AsmPrinter::emitBasicBlockStart(MBB);
    // AsmPrinter::shouldEmitLabelForBasicBlock skips labels for pred_empty()
    // non-section-start blocks even when hasLabelMustBeEmitted() is set (e.g.
    // non-first chk.s recovery blocks in .text$zy or non-split recovery blocks).
    if (MBB.pred_empty() && MBB.hasLabelMustBeEmitted() &&
        !MBB.isEntryBlock() && !MBB.isBeginSection() &&
        !MF->getTarget().Options.BBAddrMap)
      OutStreamer->emitLabel(MBB.getSymbol());
    if (MBB.isEHFuncletEntry() && MF->usesWindowsUnwindInfo()) {
      // WinException::beginFunclet() has opened a new funclet procedure;
      // initialize SCRA unwind tracking for this funclet's prologue/epilogue.
      MachineFunction::const_iterator FuncletEnd = std::next(MBB.getIterator());
      while (FuncletEnd != MF->end() && !FuncletEnd->isEHFuncletEntry())
        ++FuncletEnd;
      beginUnwindRegion(MBB.getIterator(), FuncletEnd, /*IsFunclet=*/true);
      return;
    }
    if (MBB.isBeginSection() && !MBB.isEntryBlock() &&
        !MBB.isEHFuncletEntry()) {
      // Base AsmPrinter::emitBasicBlockStart() has switched to `.text$zy`
      // (WinCOFF) or `.text.split.<fn>` (ELF) and emitted MBB.getSymbol().
      // Open a split cold `.proc` with a SCRA §11.4 zero-length cloned-prologue
      // descriptor (RLen = 0) replicating the parent frame state at slot t = 0.
      const IA64MachineFunctionInfo &IA64MFI =
          *MF->getInfo<IA64MachineFunctionInfo>();
      IA64TargetStreamer &TS = getTargetStreamer();
      CurrentColdSym = MBB.getSymbol();
      TS.emitSplitColdProc(CurrentColdSym);
      InColdSectionProc = true;
      attachSplitGSHandlerIfNeeded(TS);
      TS.emitUnwindPrologue(0, -1);
      if (!(ShrinkWrapped && OutsideFrameMBBs.count(&MBB)))
        emitClonedParentPrologueUnwind(IA64MFI);
      TS.emitUnwindBody();
      InPrologue = false;
      EmittedUnwindBody = true;
      return;
    }
    if (InColdSectionProc)
      return;
    if (!MBB.isEHFuncletEntry() && InPrologue && &MBB != CurrentPrologueMBB) {
      const IA64MachineFunctionInfo &IA64MFI =
          *MF->getInfo<IA64MachineFunctionInfo>();
      closePrologueAndOpenBody(IA64MFI);
    }
    if (!MBB.isEHFuncletEntry() && ShrinkWrapped && PrologueEmitted) {
      if (InPrologue) {
        const IA64MachineFunctionInfo &IA64MFI =
            *MF->getInfo<IA64MachineFunctionInfo>();
        closePrologueAndOpenBody(IA64MFI);
      }
      unsigned WantState = OutsideFrameMBBs.count(&MBB) ? 2 : 1;
      if (WantState != CurrentUnwindState || NeedNewBodyAfterRet) {
        IA64TargetStreamer &TS = getTargetStreamer();
        TS.emitUnwindBody();
        TS.emitUnwindCopyState(WantState);
        CurrentUnwindState = WantState;
        NeedNewBodyAfterRet = false;
      }
    }
  }

  void emitBasicBlockEnd(const MachineBasicBlock &MBB) override {
    AsmPrinter::emitBasicBlockEnd(MBB);
    if (!MBB.isEndSection())
      return;

    const IA64MachineFunctionInfo &IA64MFI =
        *MF->getInfo<IA64MachineFunctionInfo>();
    IA64TargetStreamer &TS = getTargetStreamer();

    if (InColdSectionProc) {
      emitSplitGSHandlerDataIfNeeded();
      TS.emitEndp({CurrentColdSym});
      InColdSectionProc = false;
      CurrentColdSym = nullptr;
      return;
    }

    auto NextMBBI = std::next(MBB.getIterator());
    if (NextMBBI != MF->end() && NextMBBI->isBeginSection() &&
        !NextMBBI->isEHFuncletEntry() && !ParentProcClosedEarly) {
      if (!EmittedUnwindBody)
        closePrologueAndOpenBody(IA64MFI);
      emitSplitGSHandlerDataIfNeeded();
      TS.emitEndp({CurrentCodeSym ? CurrentCodeSym : CurrentFnSym});
      ParentProcClosedEarly = true;
    }
  }

  void emitFunctionBodyEnd() override {
    const IA64MachineFunctionInfo &IA64MFI =
        *MF->getInfo<IA64MachineFunctionInfo>();
    IA64TargetStreamer &TS = getTargetStreamer();

    if (!EmittedUnwindBody && !ParentProcClosedEarly)
      closePrologueAndOpenBody(IA64MFI);

    if (InColdSectionProc) {
      emitSplitGSHandlerDataIfNeeded();
      TS.emitEndp({CurrentColdSym});
      InColdSectionProc = false;
      CurrentColdSym = nullptr;
    }

    // When Windows WinEH is active without split cold sections,
    // WinException::endFunction() emits any `.handlerdata` and closes the
    // procedure via emitWinCFIEndProc(). Otherwise emit `.endp` directly unless
    // the hot parent `.proc` was already closed before entering `.text$zy` /
    // `.text.split.<fn>`.
    if (!ParentProcClosedEarly &&
        (!MF->usesWindowsUnwindInfo() || hasExplicitWinCFIRanges())) {
      if (hasExplicitWinCFIRanges())
        emitSplitGSHandlerDataIfNeeded();
      TS.emitEndp({CurrentCodeSym ? CurrentCodeSym : CurrentFnSym});
    }
    CurrentCodeSym = nullptr;
    CurrentColdSym = nullptr;
    InFunclet = false;
    ParentProcClosedEarly = false;
    InColdSectionProc = false;
    ShrinkWrapped = false;
    PrologueEmitted = false;
    CurrentPrologueMBB = nullptr;
    OutsideFrameMBBs.clear();
  }

  void emitInstruction(const MachineInstr *MI) override {
    if (MI->getOpcode() == IA64::STOP || MI->isMetaInstruction() ||
        MI->isDebugInstr())
      return;

    const IA64MachineFunctionInfo &IA64MFI =
        *MF->getInfo<IA64MachineFunctionInfo>();
    const bool HasFP = MF->getSubtarget().getFrameLowering()->hasFP(*MF);
    IA64TargetStreamer &TS = getTargetStreamer();
    const bool IsFrameSetup = MI->getFlag(MachineInstr::FrameSetup);

    if (!InColdSectionProc && ShrinkWrapped && !PrologueEmitted &&
        IsFrameSetup) {
      TS.emitUnwindPrologue(0, -1);
      InPrologue = true;
      EmittedUnwindBody = false;
      PrologueEmitted = true;
    }

    if (InPrologue) {
      if (MI->getParent() != CurrentPrologueMBB ||
          isBundleControlFlowOrCall(*MI) ||
          (!IsFrameSetup && RemainingFrameSetupBundles == 0)) {
        closePrologueAndOpenBody(IA64MFI);
      } else if (IsFrameSetup) {
        if (MI->isBundle()) {
          const MachineBasicBlock *MBB = MI->getParent();
          unsigned SubIdx = 0;
          for (auto MII = std::next(MI->getIterator()), MIE = MBB->instr_end();
               MII != MIE && MII->isInsideBundle(); ++MII) {
            if (MII->isDebugInstr() || MII->isMetaInstruction() ||
                MII->getOpcode() == IA64::STOP)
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
              MII->getOpcode() == IA64::STOP)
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
        if (MultiEpilogue || ShrinkWrapped)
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

    if (MI->getOpcode() == IA64::CLEANUPRET) {
      // { .mib ; nop.m 0 ; nop.i 0 ; br.ret.sptk.many b0 ;; }
      emitPackedBundle(
          0x11, {MCInstBuilder(IA64::NOP_M).addImm(0).addReg(IA64::P0),
                 MCInstBuilder(IA64::NOP_I).addImm(0).addReg(IA64::P0),
                 MCInstBuilder(IA64::BR_RET_SPTK_MANY)
                     .addReg(IA64::B0)
                     .addReg(IA64::P0)});
    } else if (MI->getOpcode() == IA64::CATCHRET) {
      const MachineBasicBlock *TargetMBB = MI->getOperand(0).getMBB();
      const MCSymbol *TargetSym = TargetMBB->isEHContTarget()
                                      ? TargetMBB->getEHContSymbol()
                                      : TargetMBB->getSymbol();
      if (TM.getTargetTriple().isOSBinFormatCOFF()) {
        // Windows IA-64 __CxxFrameHandler3 expects the 32-bit image-relative
        // RVA (@imagerel(TargetBB)) of the continuation target in r8.
        MCSymbol *RvaSym = OutContext.createTempSymbol("catchret_rva");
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
      if (MI->isBundle()) {
        Lower.lowerBundle(MI, OutMI);
        if (OutMI.getNumOperands() <= 1)
          return;
      } else {
        Lower.lowerInstruction(MI, OutMI);
      }

      EmitToStreamer(*OutStreamer, OutMI);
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
    if (!InColdSectionProc && !ShrinkWrapped && NeedNewBodyAfterRet &&
        isBundleReturn(*MI)) {
      NeedNewBodyAfterRet = false;
      const MachineBasicBlock *CurMBB = MI->getParent();
      auto NextMBBI = std::next(CurMBB->getIterator());
      bool HasFollowingCode =
          (NextMBBI != MF->end() && !NextMBBI->isEHFuncletEntry() &&
           !NextMBBI->isBeginSection()) ||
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
