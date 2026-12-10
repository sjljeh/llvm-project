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
#include "llvm/ADT/Twine.h"
#include "llvm/CodeGen/AsmPrinter.h"
#include "llvm/CodeGen/AsmPrinterAnalysis.h"
#include "llvm/CodeGen/MachineBasicBlock.h"
#include "llvm/CodeGen/MachineFunction.h"
#include "llvm/CodeGen/MachineInstr.h"
#include "llvm/CodeGen/MachineOperand.h"
#include "llvm/CodeGen/MachinePassManager.h"
#include "llvm/IR/Constants.h"
#include "llvm/IR/Function.h"
#include "llvm/IR/GlobalAlias.h"
#include "llvm/IR/GlobalIFunc.h"
#include "llvm/MC/MCContext.h"
#include "llvm/MC/MCExpr.h"
#include "llvm/MC/MCInst.h"
#include "llvm/MC/MCStreamer.h"
#include "llvm/MC/MCSymbol.h"
#include "llvm/MC/TargetRegistry.h"
#include "llvm/PassRegistry.h"
#include "llvm/Support/Compiler.h"
#include "llvm/Support/raw_ostream.h"
#include <iterator>

#define DEBUG_TYPE "asm-printer"

using namespace llvm;

namespace {

class IA64AsmPrinter : public AsmPrinter {
  MCSymbol *CurrentCodeSym = nullptr;
  bool InPrologue = false;
  bool EmittedUnwindBody = false;
  bool HasAnyRealCode = false;
  bool MultiEpilogue = false;
  bool NeedNewBodyAfterRet = false;
  unsigned RemainingFrameSetupBundles = 0;
  unsigned RemainingEpilogueRestores = 0;

  // Pending SCRA prologue unwind directives derived from
  // IA64MachineFunctionInfo.
  bool PendingPfsSave = false;
  bool PendingRpSave = false;
  bool PendingUnatSave = false;
  bool PendingVframe = false;
  bool PendingFframe = false;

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
    if (PendingVframe) {
      TS.emitUnwindVframe(IA64MFI.getSaveSpReg());
      PendingVframe = false;
    }
    if (PendingFframe) {
      TS.emitUnwindFframe(static_cast<int64_t>(IA64MFI.getFixedFrameSize()));
      PendingFframe = false;
    }
  }

  void inspectPrologueSubInst(const MachineInstr &Sub,
                              const IA64MachineFunctionInfo &IA64MFI) {
    IA64TargetStreamer &TS = getTargetStreamer();
    unsigned Opc = Sub.getOpcode();

    if (PendingPfsSave && Opc == IA64::ALLOC) {
      TS.emitUnwindSave("ar.pfs", IA64MFI.getSavePfsReg());
      PendingPfsSave = false;
    } else if (PendingRpSave && Opc == IA64::MOV_FROM_BR &&
               Sub.getNumOperands() >= 2 && Sub.getOperand(0).isReg() &&
               Sub.getOperand(0).getReg() == IA64MFI.getSaveRpReg()) {
      TS.emitUnwindSave("rp", IA64MFI.getSaveRpReg());
      PendingRpSave = false;
    } else if (PendingUnatSave && Opc == IA64::MOV_FROM_AR_M &&
               Sub.getNumOperands() >= 2 && Sub.getOperand(0).isReg() &&
               Sub.getOperand(0).getReg() == IA64MFI.getSaveUnatReg()) {
      TS.emitUnwindSave("ar.unat", IA64MFI.getSaveUnatReg());
      PendingUnatSave = false;
    } else if (PendingVframe && Opc == IA64::ADDS &&
               Sub.getNumOperands() >= 3 && Sub.getOperand(0).isReg() &&
               Sub.getOperand(0).getReg() == IA64MFI.getSaveSpReg()) {
      TS.emitUnwindVframe(IA64MFI.getSaveSpReg());
      PendingVframe = false;
    } else if (PendingFframe && (Opc == IA64::ADDS || Opc == IA64::ADD) &&
               Sub.getNumOperands() >= 1 && Sub.getOperand(0).isReg() &&
               Sub.getOperand(0).getReg() == IA64::R12) {
      TS.emitUnwindFframe(static_cast<int64_t>(IA64MFI.getFixedFrameSize()));
      PendingFframe = false;
    }
  }

  bool isEpilogueSpRestoreSubInst(const MachineInstr &Sub,
                                  const IA64MachineFunctionInfo &IA64MFI,
                                  bool HasFP) const {
    if (!Sub.getFlag(MachineInstr::FrameDestroy))
      return false;
    unsigned Opc = Sub.getOpcode();
    if (Opc != IA64::ADDS && Opc != IA64::ADD)
      return false;
    if (Sub.getNumOperands() < 3 || !Sub.getOperand(0).isReg() ||
        Sub.getOperand(0).getReg() != IA64::R12)
      return false;

    if (HasFP && IA64MFI.getSaveSpReg().isValid()) {
      // With a frame pointer, emitEpilogue first restores sp from r7 and then
      // restores sp from SaveSpReg (psp); record .restore sp on the final psp
      // restoration.
      return Opc == IA64::ADDS && Sub.getOperand(2).isReg() &&
             Sub.getOperand(2).getReg() == IA64MFI.getSaveSpReg();
    }
    return IA64MFI.getFixedFrameSize() > 0;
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
    const IA64MachineFunctionInfo &IA64MFI =
        *MF->getInfo<IA64MachineFunctionInfo>();
    const bool HasFP = MF->getSubtarget().getFrameLowering()->hasFP(*MF);

    InPrologue = true;
    EmittedUnwindBody = false;
    HasAnyRealCode = false;
    NeedNewBodyAfterRet = false;
    RemainingFrameSetupBundles = 0;
    RemainingEpilogueRestores = 0;

    PendingPfsSave =
        IA64MFI.getUsesAlloc() && IA64MFI.getSavePfsReg().isValid();
    PendingRpSave = IA64MFI.getSaveRpReg().isValid();
    PendingUnatSave = IA64MFI.getSaveUnatReg().isValid();
    PendingVframe = HasFP && IA64MFI.getSaveSpReg().isValid();
    PendingFframe = !PendingVframe && IA64MFI.getFixedFrameSize() > 0;

    // Pre-scan the finalized MachineFunction to count FrameSetup bundles,
    // epilogue SP restorations (for multi-epilogue .label_state/.copy_state),
    // and whether any real code/inline asm exists (matching AsmPrinter's
    // empty-function NOP check).
    for (const MachineBasicBlock &MBB : *MF) {
      for (const MachineInstr &MI : MBB) {
        if (!MI.isPosition() && !MI.isImplicitDef() && !MI.isKill() &&
            !MI.isDebugInstr() && !MI.isMetaInstruction()) {
          HasAnyRealCode = true;
        }
        if (MI.getOpcode() == IA64::STOP || MI.isMetaInstruction() ||
            MI.isDebugInstr() || MI.isInlineAsm())
          continue;

        if (MI.getFlag(MachineInstr::FrameSetup))
          ++RemainingFrameSetupBundles;

        if (MI.getFlag(MachineInstr::FrameDestroy)) {
          bool HasSpRestore = false;
          if (MI.isBundle()) {
            for (auto MII = std::next(MI.getIterator()), MIE = MBB.instr_end();
                 MII != MIE && MII->isInsideBundle(); ++MII) {
              if (isEpilogueSpRestoreSubInst(*MII, IA64MFI, HasFP)) {
                HasSpRestore = true;
                break;
              }
            }
          } else {
            HasSpRestore = isEpilogueSpRestoreSubInst(MI, IA64MFI, HasFP);
          }
          if (HasSpRestore)
            ++RemainingEpilogueRestores;
        }
      }
    }

    bool HasMidFuncEpilogue = false;
    if (RemainingEpilogueRestores > 0) {
      for (auto MBBI = MF->begin(), MBBE = MF->end(); MBBI != MBBE; ++MBBI) {
        if (std::next(MBBI) == MBBE)
          break;
        for (const MachineInstr &MI : *MBBI) {
          if (MI.isReturn()) {
            HasMidFuncEpilogue = true;
            break;
          }
        }
        if (HasMidFuncEpilogue)
          break;
      }
    }
    MultiEpilogue = (RemainingEpilogueRestores > 1) || HasMidFuncEpilogue;

    // Open the SCRA prologue unwind region at slot 0 so every compiled function
    // emits valid unwind tables (.pdata/.xdata on Windows, .IA_64.unwind on
    // ELF).
    getTargetStreamer().emitUnwindPrologue(0, -1);

    // Pure leaf functions (no FrameSetup bundles) transition immediately to
    // `.body` at slot 0 so leading instructions / inline asm are in the body.
    if (RemainingFrameSetupBundles == 0)
      closePrologueAndOpenBody(IA64MFI);
  }

  void emitFunctionBodyEnd() override {
    const IA64MachineFunctionInfo &IA64MFI =
        *MF->getInfo<IA64MachineFunctionInfo>();
    IA64TargetStreamer &TS = getTargetStreamer();

    // If AsmPrinter inserted a single padding NOP bundle for an empty Windows
    // COFF function right before emitFunctionBodyEnd(), account for its 3 slots.
    if (!HasAnyRealCode && TM.getTargetTriple().isOSWindows() &&
        TM.getTargetTriple().isOSBinFormatCOFF()) {
      TS.noteBundleEmitted();
    }

    if (!EmittedUnwindBody)
      closePrologueAndOpenBody(IA64MFI);

    TS.emitEndp({CurrentCodeSym ? CurrentCodeSym : CurrentFnSym});
    CurrentCodeSym = nullptr;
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

    if (InPrologue) {
      if (!IsFrameSetup) {
        closePrologueAndOpenBody(IA64MFI);
      } else if (MI->isBundle()) {
        const MachineBasicBlock *MBB = MI->getParent();
        for (auto MII = std::next(MI->getIterator()), MIE = MBB->instr_end();
             MII != MIE && MII->isInsideBundle(); ++MII) {
          if (MII->getFlag(MachineInstr::FrameSetup))
            inspectPrologueSubInst(*MII, IA64MFI);
        }
      } else {
        inspectPrologueSubInst(*MI, IA64MFI);
      }
    }

    // Detect epilogue stack-pointer restoration in body regions and emit
    // `.restore sp` so SCRA B2/B3 epilogue descriptors record exact unwind time.
    if (EmittedUnwindBody && MI->getFlag(MachineInstr::FrameDestroy)) {
      bool EmittedRestore = false;
      if (MI->isBundle()) {
        const MachineBasicBlock *MBB = MI->getParent();
        for (auto MII = std::next(MI->getIterator()), MIE = MBB->instr_end();
             MII != MIE && MII->isInsideBundle(); ++MII) {
          if (isEpilogueSpRestoreSubInst(*MII, IA64MFI, HasFP)) {
            EmittedRestore = true;
            break;
          }
        }
      } else {
        EmittedRestore = isEpilogueSpRestoreSubInst(*MI, IA64MFI, HasFP);
      }
      if (EmittedRestore) {
        TS.emitUnwindRestoreSp();
        if (RemainingEpilogueRestores > 0)
          --RemainingEpilogueRestores;
        if (MultiEpilogue)
          NeedNewBodyAfterRet = true;
      }
    }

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
    TS.noteBundleEmitted();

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
    if (NeedNewBodyAfterRet && MI->isReturn()) {
      NeedNewBodyAfterRet = false;
      const MachineBasicBlock *CurMBB = MI->getParent();
      bool HasFollowingCode =
          (std::next(CurMBB->getIterator()) != MF->end()) ||
          (RemainingEpilogueRestores > 0);
      if (HasFollowingCode) {
        TS.emitUnwindBody();
        TS.emitUnwindCopyState(1);
      }
    }
  }

  bool PrintAsmOperand(const MachineInstr *MI, unsigned OpNo,
                       const char *ExtraCode, raw_ostream &O) override {
    if (ExtraCode && ExtraCode[0])
      return AsmPrinter::PrintAsmOperand(MI, OpNo, ExtraCode, O);
    printOperand(MI, OpNo, O);
    return false;
  }

  bool PrintAsmMemoryOperand(const MachineInstr *MI, unsigned OpNo,
                             const char *ExtraCode, raw_ostream &O) override {
    if (ExtraCode && ExtraCode[0])
      return true;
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
