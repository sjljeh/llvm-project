//===-- AlphaAsmPrinter.cpp - Alpha LLVM assembly writer ------------------===//
//
//                     The LLVM Compiler Infrastructure
//
// This file is distributed under the University of Illinois Open Source
// License. See LICENSE.TXT for details.
//
//===----------------------------------------------------------------------===//
//
// This file contains a printer that converts from our internal representation
// of machine-dependent LLVM code to GAS-format Alpha assembly language.
//
//===----------------------------------------------------------------------===//

#define DEBUG_TYPE "asm-printer"
#include "AlphaAsmPrinter.h"
#include "Alpha.h"
#include "AlphaInstrInfo.h"
#include "AlphaTargetMachine.h"
#include "MCTargetDesc/AlphaInstPrinter.h"
#include "MCTargetDesc/AlphaTargetStreamer.h"
#include "TargetInfo/AlphaTargetInfo.h"
#include "llvm/ADT/SmallString.h"
#include "llvm/BinaryFormat/ELF.h"
#include "llvm/CodeGen/AsmPrinter.h"
#include "llvm/CodeGen/AsmPrinterAnalysis.h"
#include "llvm/CodeGen/MachineFrameInfo.h"
#include "llvm/CodeGen/MachinePassManager.h"
#include "llvm/CodeGen/TargetLoweringObjectFileImpl.h"
#include "llvm/CodeGen/TargetRegisterInfo.h"
#include "llvm/CodeGen/TargetSubtargetInfo.h"
#include "llvm/IR/EHPersonalities.h"
#include "llvm/IR/Mangler.h"
#include "llvm/IR/Module.h"
#include "llvm/IR/Type.h"
#include "llvm/MC/MCAsmInfo.h"
#include "llvm/MC/MCContext.h"
#include "llvm/MC/MCExpr.h"
#include "llvm/MC/MCInst.h"
#include "llvm/MC/MCInstBuilder.h"
#include "llvm/MC/MCStreamer.h"
#include "llvm/MC/MCSymbol.h"
#include "llvm/MC/MCSymbolELF.h"
#include "llvm/MC/TargetRegistry.h"
#include "llvm/Support/raw_ostream.h"
#include "llvm/Target/TargetMachine.h"
using namespace llvm;

namespace {
  struct AlphaAsmPrinter : public AsmPrinter {
    /// Per-function !gpdisp sequence counter for post-call ELF $gp reloads
    /// (sequence 1 is used by the function prologue).
    unsigned GPDispSeq = 2;

    explicit AlphaAsmPrinter(TargetMachine &tm,
                             std::unique_ptr<MCStreamer> Streamer)
      : AsmPrinter(tm, std::move(Streamer), ID) {}

    StringRef getPassName() const override {
      return "Alpha Assembly Printer";
    }

    void emitELFGPReload() {
      const MCExpr *FnSym =
          MCSymbolRefExpr::create(getSymbol(&MF->getFunction()), OutContext);
      unsigned Seq = GPDispSeq++;
      EmitToStreamer(*OutStreamer, MCInstBuilder(Alpha::LDAHg)
                                       .addReg(Alpha::R29)
                                       .addExpr(FnSym)
                                       .addReg(Alpha::R26)
                                       .addImm(Seq));
      EmitToStreamer(*OutStreamer, MCInstBuilder(Alpha::LDAg)
                                       .addReg(Alpha::R29)
                                       .addExpr(FnSym)
                                       .addReg(Alpha::R29)
                                       .addImm(Seq));
    }

    const MCExpr *lowerGlobalOperand(const MachineOperand &MO) {
      const MCSymbol *Sym = getSymbol(MO.getGlobal());
      if (MO.getTargetFlags() == AlphaII::MO_DLLIMPORT)
        Sym = OutContext.getOrCreateSymbol(Twine("__imp_") + Sym->getName());
      const MCExpr *Expr = MCSymbolRefExpr::create(Sym, OutContext);
      if (int64_t Offset = MO.getOffset())
        Expr = MCBinaryExpr::createAdd(
            Expr, MCConstantExpr::create(Offset, OutContext), OutContext);
      return Expr;
    }

    void emitInstruction(const MachineInstr *MI) override {
      if (MI->getOpcode() == Alpha::SEH_PrologEnd) {
        OutStreamer->emitWinCFIEndProlog();
        return;
      }
      if (MI->getOpcode() == Alpha::CATCHRET) {
        if (TM.getTargetTriple().isOSBinFormatCOFF()) {
          MCSymbol *Sym = OutContext.getOrCreateSymbol("__CxxEHGoto");
          EmitToStreamer(*OutStreamer,
                         MCInstBuilder(Alpha::BSR).addExpr(
                             MCSymbolRefExpr::create(Sym, OutContext)));
          return;
        }
        EmitToStreamer(*OutStreamer, MCInstBuilder(Alpha::RETDAGp));
        return;
      }
      if (MI->getOpcode() == Alpha::SEH_LocalRecover) {
        const MCSymbolRefExpr *Sym = MCSymbolRefExpr::create(
            MI->getOperand(1).getMCSymbol(), OutContext);
        Register Dst = MI->getOperand(0).getReg();
        EmitToStreamer(*OutStreamer, MCInstBuilder(Alpha::LDAHr)
                                         .addReg(Dst)
                                         .addExpr(Sym)
                                         .addReg(Alpha::R31));
        EmitToStreamer(
            *OutStreamer,
            MCInstBuilder(Alpha::LDAr).addReg(Dst).addExpr(Sym).addReg(Dst));
        return;
      }
      if (MI->getOpcode() == Alpha::TCRETURNdi) {
        const MachineOperand &MO = MI->getOperand(0);
        const MCSymbol *Sym =
            MO.isGlobal() ? getSymbol(MO.getGlobal())
                          : OutContext.getOrCreateSymbol(MO.getSymbolName());
        EmitToStreamer(*OutStreamer,
                       MCInstBuilder(Alpha::BR).addExpr(
                           MCSymbolRefExpr::create(Sym, OutContext)));
        return;
      }
      if (MI->getOpcode() == Alpha::TCRETURNri) {
        EmitToStreamer(*OutStreamer,
                       MCInstBuilder(Alpha::JMP).addReg(Alpha::R27));
        return;
      }
      if (MI->getOpcode() == Alpha::CLEANUPRET) {
        EmitToStreamer(*OutStreamer, MCInstBuilder(Alpha::RETDAGp));
        return;
      }
      if (MI->getOpcode() == Alpha::CALL_ELF_LIT) {
        const MachineOperand &MO = MI->getOperand(0);
        const MCExpr *CalleeExpr =
            MO.isGlobal()
                ? lowerGlobalOperand(MO)
                : MCSymbolRefExpr::create(
                      OutContext.getOrCreateSymbol(MO.getSymbolName()),
                      OutContext);
        EmitToStreamer(*OutStreamer, MCInstBuilder(Alpha::LDQl)
                                         .addReg(Alpha::R27)
                                         .addExpr(CalleeExpr)
                                         .addReg(Alpha::R29));
        EmitToStreamer(*OutStreamer, MCInstBuilder(Alpha::JSRl));
        emitELFGPReload();
        return;
      }

      MCInst TmpInst;
      TmpInst.setOpcode(MI->getOpcode());
      for (const MachineOperand &MO : MI->operands()) {
        if (MO.isReg()) {
          if (MO.getReg() && !MO.isImplicit())
            TmpInst.addOperand(MCOperand::createReg(MO.getReg()));
        } else if (MO.isImm()) {
          TmpInst.addOperand(MCOperand::createImm(MO.getImm()));
        } else if (MO.isMBB()) {
          // A catchret target is addressed through its EH continuation label.
          const MachineBasicBlock *MBB = MO.getMBB();
          const MCSymbol *Sym =
              MBB->isEHContTarget() ? MBB->getEHContSymbol() : MBB->getSymbol();
          TmpInst.addOperand(
              MCOperand::createExpr(MCSymbolRefExpr::create(Sym, OutContext)));
        } else if (MO.isGlobal()) {
          TmpInst.addOperand(MCOperand::createExpr(lowerGlobalOperand(MO)));
        } else if (MO.isCPI()) {
          const MCExpr *Expr =
              MCSymbolRefExpr::create(GetCPISymbol(MO.getIndex()), OutContext);
          if (int64_t Offset = MO.getOffset())
            Expr = MCBinaryExpr::createAdd(
                Expr, MCConstantExpr::create(Offset, OutContext), OutContext);
          TmpInst.addOperand(MCOperand::createExpr(Expr));
        } else if (MO.isJTI()) {
          TmpInst.addOperand(MCOperand::createExpr(
              MCSymbolRefExpr::create(GetJTISymbol(MO.getIndex()), OutContext)));
        } else if (MO.isBlockAddress()) {
          TmpInst.addOperand(MCOperand::createExpr(MCSymbolRefExpr::create(
              GetBlockAddressSymbol(MO.getBlockAddress()), OutContext)));
        } else if (MO.isSymbol()) {
          TmpInst.addOperand(MCOperand::createExpr(MCSymbolRefExpr::create(
              OutContext.getOrCreateSymbol(MO.getSymbolName()), OutContext)));
        }
      }
      EmitToStreamer(*OutStreamer, TmpInst);
      if (MI->getOpcode() == Alpha::JSR &&
          TM.getTargetTriple().isOSBinFormatELF())
        emitELFGPReload();
    }
    static const char *getRegisterName(MCRegister RegNo);

    void printOp(const MachineOperand &MO, raw_ostream &O);
    void printOperand(const MachineInstr *MI, int opNum, raw_ostream &O);
    void emitFunctionBodyStart() override;
    void emitFunctionBodyEnd() override;
    void emitStartOfAsmFile(Module &M) override;

    bool PrintAsmOperand(const MachineInstr *MI, unsigned OpNo,
                         const char *ExtraCode, raw_ostream &O) override;
    bool PrintAsmMemoryOperand(const MachineInstr *MI,
                               unsigned OpNo, const char *ExtraCode,
                               raw_ostream &O) override;

    static char ID;
  };
} // end of anonymous namespace

char AlphaAsmPrinter::ID = 0;

INITIALIZE_PASS(AlphaAsmPrinter, "alpha-asm-printer", "Alpha Assembly Printer",
                false, false)

const char *AlphaAsmPrinter::getRegisterName(MCRegister RegNo) {
  return AlphaInstPrinter::getRegisterName(RegNo);
}

void AlphaAsmPrinter::printOperand(const MachineInstr *MI, int opNum,
                                   raw_ostream &O) {
  const MachineOperand &MO = MI->getOperand(opNum);
  if (MO.isReg()) {
    assert(Register::isPhysicalRegister(MO.getReg()) &&
           "Not physreg??");
    O << getRegisterName(MO.getReg());
  } else if (MO.isImm()) {
    O << MO.getImm();
  } else {
    printOp(MO, O);
  }
}


void AlphaAsmPrinter::printOp(const MachineOperand &MO, raw_ostream &O) {
  switch (MO.getType()) {
  case MachineOperand::MO_Register:
    O << getRegisterName(MO.getReg());
    return;

  case MachineOperand::MO_Immediate:
    assert(0 && "printOp() does not handle immediate values");
    return;

  case MachineOperand::MO_MachineBasicBlock:
    O << *MO.getMBB()->getSymbol();
    return;

  case MachineOperand::MO_ConstantPoolIndex:
    O << *GetCPISymbol(MO.getIndex());
    return;

  case MachineOperand::MO_ExternalSymbol:
    O << MO.getSymbolName();
    return;

  case MachineOperand::MO_GlobalAddress:
    O << *getSymbol(MO.getGlobal());
    if (int64_t Offset = MO.getOffset())
      O << (Offset > 0 ? "+" : "") << Offset;
    return;

  case MachineOperand::MO_BlockAddress:
    O << *GetBlockAddressSymbol(MO.getBlockAddress());
    return;

  case MachineOperand::MO_JumpTableIndex:
    O << *GetJTISymbol(MO.getIndex());
    return;

  default:
    O << "<unknown operand type: " << MO.getType() << ">";
    return;
  }
}

/// EmitFunctionBodyStart - Targets can override this to emit stuff before
/// the first basic block in the function.
void AlphaAsmPrinter::emitFunctionBodyStart() {
  GPDispSeq = 2;
  if (TM.getTargetTriple().isOSBinFormatELF()) {
    MCSymbol *Sym = getSymbol(&MF->getFunction());
    static_cast<AlphaTargetStreamer *>(OutStreamer->getTargetStreamer())
        ->emitDirectiveUsePV(Sym, "std");
  }
  for (MachineBasicBlock &MBB : *MF)
    if (!MBB.isEntryBlock())
      MBB.setLabelMustBeEmitted();
}

/// EmitFunctionBodyEnd - Targets can override this to emit stuff after
/// the last basic block in the function.
void AlphaAsmPrinter::emitFunctionBodyEnd() {
  // Publish the mask that SEH filters apply to this function's establisher
  // frame in llvm.eh.recoverfp (AlphaTargetLowering::lowerWinEHIntrinsic).
  const Function &F = MF->getFunction();
  if (!TM.getTargetTriple().isOSWindows() || !F.hasPersonalityFn() ||
      classifyEHPersonality(F.getPersonalityFn()) !=
          EHPersonality::MSVC_TableSEH)
    return;
  int64_t Mask = -1;
  if (MF->getSubtarget().getRegisterInfo()->hasStackRealignment(*MF))
    Mask = -static_cast<int64_t>(MF->getFrameInfo().getMaxAlign().value());
  OutStreamer->emitAssignment(
      getAlphaParentFrameMaskSymbol(
          OutContext, GlobalValue::dropLLVMManglingEscape(F.getName())),
      MCConstantExpr::create(Mask, OutContext));
}

void AlphaAsmPrinter::emitStartOfAsmFile(Module &M) {}

/// PrintAsmOperand - Print out an operand for an inline asm expression.
///
bool AlphaAsmPrinter::PrintAsmOperand(const MachineInstr *MI, unsigned OpNo,
                                      const char *ExtraCode, raw_ostream &O) {
  if (ExtraCode && ExtraCode[0])
    return true; // Unknown modifier.
  printOperand(MI, OpNo, O);
  return false;
}

bool AlphaAsmPrinter::PrintAsmMemoryOperand(const MachineInstr *MI,
                                            unsigned OpNo, const char *ExtraCode,
                                            raw_ostream &O) {
  if (ExtraCode && ExtraCode[0])
    return true; // Unknown modifier.
  O << "0(";
  printOperand(MI, OpNo, O);
  O << ")";
  return false;
}

// Force static initialization.
extern "C" LLVM_ABI LLVM_EXTERNAL_VISIBILITY void
LLVMInitializeAlphaAsmPrinter() {
  RegisterAsmPrinter<AlphaAsmPrinter> X(getTheAlphaTarget());
  RegisterAsmPrinter<AlphaAsmPrinter> Y(getTheAlpha32Target());
}

PreservedAnalyses AlphaAsmPrinterBeginPass::run(Module &M,
                                                ModuleAnalysisManager &MAM) {
  AlphaAsmPrinter &AsmPrinter = static_cast<AlphaAsmPrinter &>(
      MAM.getResult<AsmPrinterAnalysis>(M).getPrinter());
  setupModuleAsmPrinter(M, MAM, AsmPrinter);
  AsmPrinter.doInitialization(M);
  return PreservedAnalyses::all();
}

PreservedAnalyses
AlphaAsmPrinterPass::run(MachineFunction &MF,
                         MachineFunctionAnalysisManager &MFAM) {
  AlphaAsmPrinter &AsmPrinter = static_cast<AlphaAsmPrinter &>(
      MFAM.getResult<ModuleAnalysisManagerMachineFunctionProxy>(MF)
          .getCachedResult<AsmPrinterAnalysis>(*MF.getFunction().getParent())
          ->getPrinter());
  setupMachineFunctionAsmPrinter(MFAM, MF, AsmPrinter);
  AsmPrinter.runOnMachineFunction(MF);
  return PreservedAnalyses::all();
}

PreservedAnalyses AlphaAsmPrinterEndPass::run(Module &M,
                                              ModuleAnalysisManager &MAM) {
  AlphaAsmPrinter &AsmPrinter = static_cast<AlphaAsmPrinter &>(
      MAM.getResult<AsmPrinterAnalysis>(M).getPrinter());
  setupModuleAsmPrinter(M, MAM, AsmPrinter);
  AsmPrinter.doFinalization(M);
  return PreservedAnalyses::all();
}
