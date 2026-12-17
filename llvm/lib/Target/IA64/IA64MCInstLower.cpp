//===-- IA64MCInstLower.cpp - Convert IA-64 MachineInstr to MCInst --------===//
//
// Part of the LLVM Project, under the Apache License v2.0 with LLVM Exceptions.
// See https://llvm.org/LICENSE.txt for license information.
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
//
//===----------------------------------------------------------------------===//
//
// Implements IA64MCInstLower, mapping IA64II::TOF target operand flags to
// MCSpecifierExpr specifiers, enforcing the Windows PE/COFF dual-symbol rule
// (direct calls/branches target `.foo` while function pointers / Plabels target
// `foo`), and lowering TargetOpcode::BUNDLE packets to IA64::BUNDLE MCInsts.
//
//===----------------------------------------------------------------------===//

#include "IA64MCInstLower.h"
#include "IA64.h"
#include "MCTargetDesc/IA64BaseInfo.h"
#include "MCTargetDesc/IA64MCTargetDesc.h"
#include "llvm/ADT/Twine.h"
#include "llvm/CodeGen/AsmPrinter.h"
#include "llvm/CodeGen/MachineBasicBlock.h"
#include "llvm/CodeGen/MachineInstr.h"
#include "llvm/CodeGen/MachineOperand.h"
#include "llvm/MC/MCContext.h"
#include "llvm/MC/MCExpr.h"
#include "llvm/MC/MCInst.h"
#include "llvm/MC/MCInstrDesc.h"
#include "llvm/MC/MCSymbol.h"
#include "llvm/Support/ErrorHandling.h"
#include "llvm/TargetParser/Triple.h"

using namespace llvm;

static bool isDirectCallOrBranchInstr(const MachineInstr *MI) {
  if (!MI)
    return false;
  const MCInstrDesc &Desc = MI->getDesc();
  if (Desc.isIndirectBranch())
    return false;
  return Desc.isCall() || Desc.isBranch();
}

MCOperand IA64MCInstLower::lowerSymbolOperand(const MachineInstr *MI,
                                              const MachineOperand &MO,
                                              const MCSymbol *Sym) const {
  const bool IsCOFF = Ctx.getTargetTriple().isOSBinFormatCOFF();
  const unsigned TF = MO.getTargetFlags();

  // Windows PE/COFF dual-symbol convention: direct calls and branches to a
  // function target its `.foo` code entry symbol in `.text`, while `@fptr`,
  // `@ltoff`, and data references target `foo` (the 16-byte `.rdata` Plabel).
  // Special runtime symbols such as `.__chkstk` already carry a leading dot
  // and must not be double-prefixed.
  bool IsDirectCodeTarget =
      (TF == IA64II::MO_CALL_TARGET) ||
      (TF == IA64II::MO_NO_FLAG && (MO.isGlobal() || MO.isSymbol()) &&
       isDirectCallOrBranchInstr(MI));

  if (IsCOFF && IsDirectCodeTarget) {
    if (!isCodeOnlyDotSymbol(Sym->getName()))
      Sym = Ctx.getOrCreateSymbol(Twine(".") + Sym->getName());
  } else if (TF == IA64II::MO_DLLIMPORT) {
    if (!Sym->getName().starts_with("__imp_"))
      Sym = Ctx.getOrCreateSymbol(Twine("__imp_") + Sym->getName());
  }

  const MCExpr *Expr = MCSymbolRefExpr::create(Sym, Ctx);

  if (!MO.isJTI() && !MO.isMBB() && MO.getOffset() != 0) {
    Expr = MCBinaryExpr::createAdd(
        Expr, MCConstantExpr::create(MO.getOffset(), Ctx), Ctx);
  }

  IA64::Specifier Spec = IA64::S_None;
  switch (TF) {
  case IA64II::MO_NO_FLAG:
  case IA64II::MO_CALL_TARGET:
    Spec = IA64::S_None;
    break;
  case IA64II::MO_GPREL:
  case IA64II::MO_DLLIMPORT:
    Spec = IA64::S_GPREL;
    break;
  case IA64II::MO_LTOFF:
    Spec = IA64::S_LTOFF;
    break;
  case IA64II::MO_LTOFFX:
    Spec = IA64::S_LTOFFX;
    break;
  case IA64II::MO_FPTR:
    // On Windows COFF, the bare function symbol is already the 16-byte Plabel:
    // `addl` uses `@ltoff(fn)` (IMAGE_REL_IA64_LTOFF22), while `movl` uses bare
    // `fn` (IMAGE_REL_IA64_IMM64). On ELF, `@fptr` emits R_IA_64_FPTR64I.
    if (IsCOFF)
      Spec = (MI && MI->getOpcode() == IA64::ADDL) ? IA64::S_LTOFF
                                                   : IA64::S_None;
    else
      Spec = IA64::S_FPTR;
    break;
  case IA64II::MO_LTOFF_FPTR:
    Spec = IA64::S_LTOFF_FPTR;
    break;
  case IA64II::MO_IMGREL:
    Spec = IA64::S_IMGREL;
    break;
  case IA64II::MO_SECREL:
    Spec = IA64::S_SECREL;
    break;
  case IA64II::MO_TPREL:
    Spec = IA64::S_TPREL;
    break;
  case IA64II::MO_LTOFF_TPREL:
    Spec = IA64::S_LTOFF_TPREL;
    break;
  case IA64II::MO_LTOFF_DTPMOD:
    Spec = IA64::S_LTOFF_DTPMOD;
    break;
  case IA64II::MO_LTOFF_DTPREL:
    Spec = IA64::S_LTOFF_DTPREL;
    break;
  case IA64II::MO_DTPREL:
    Spec = IA64::S_DTPREL;
    break;
  default:
    llvm_unreachable("Unknown IA-64 target operand flag");
  }

  if (Spec != IA64::S_None)
    Expr = MCSpecifierExpr::create(Expr, Spec, Ctx);

  return MCOperand::createExpr(Expr);
}

bool IA64MCInstLower::lowerOperand(const MachineInstr *MI,
                                   const MachineOperand &MO,
                                   MCOperand &MCOp) const {
  switch (MO.getType()) {
  case MachineOperand::MO_Register:
    // Ignore implicit register operands.
    if (MO.isImplicit())
      return false;
    MCOp = MCOperand::createReg(MO.getReg());
    return true;
  case MachineOperand::MO_Immediate:
    MCOp = MCOperand::createImm(MO.getImm());
    return true;
  case MachineOperand::MO_MachineBasicBlock:
    MCOp = MCOperand::createExpr(
        MCSymbolRefExpr::create(MO.getMBB()->getSymbol(), Ctx));
    return true;
  case MachineOperand::MO_GlobalAddress:
    MCOp = lowerSymbolOperand(MI, MO, Printer.getSymbol(MO.getGlobal()));
    return true;
  case MachineOperand::MO_ExternalSymbol:
    MCOp = lowerSymbolOperand(
        MI, MO, Printer.GetExternalSymbolSymbol(MO.getSymbolName()));
    return true;
  case MachineOperand::MO_ConstantPoolIndex:
    MCOp = lowerSymbolOperand(MI, MO, Printer.GetCPISymbol(MO.getIndex()));
    return true;
  case MachineOperand::MO_JumpTableIndex:
    MCOp = lowerSymbolOperand(MI, MO, Printer.GetJTISymbol(MO.getIndex()));
    return true;
  case MachineOperand::MO_BlockAddress:
    MCOp = lowerSymbolOperand(
        MI, MO, Printer.GetBlockAddressSymbol(MO.getBlockAddress()));
    return true;
  case MachineOperand::MO_MCSymbol:
    MCOp = lowerSymbolOperand(MI, MO, MO.getMCSymbol());
    return true;
  case MachineOperand::MO_RegisterMask:
  case MachineOperand::MO_Metadata:
  case MachineOperand::MO_RegisterLiveOut:
  case MachineOperand::MO_CFIIndex:
    return false;
  default:
    llvm_unreachable("Unsupported IA-64 MachineOperand type");
  }
}

void IA64MCInstLower::lowerInstruction(const MachineInstr *MI,
                                       MCInst &OutMI) const {
  OutMI.clear();
  OutMI.setOpcode(MI->getOpcode());

  for (const MachineOperand &MO : MI->operands()) {
    MCOperand MCOp;
    if (lowerOperand(MI, MO, MCOp))
      OutMI.addOperand(MCOp);
  }
}

void IA64MCInstLower::lowerBundle(const MachineInstr *MI,
                                  MCInst &OutMCB) const {
  assert(MI->isBundle() && "Expected TargetOpcode::BUNDLE");

  uint8_t Template = 0x09; // Default: .mmi + ;;
  if (MI->getNumOperands() > 0 && MI->getOperand(0).isImm())
    Template = static_cast<uint8_t>(MI->getOperand(0).getImm() & 0x1F);

  OutMCB.clear();
  OutMCB.setOpcode(IA64::BUNDLE);
  OutMCB.addOperand(MCOperand::createImm(Template));

  const MachineBasicBlock *MBB = MI->getParent();
  MachineBasicBlock::const_instr_iterator MII = MI->getIterator();
  MachineBasicBlock::const_instr_iterator MIE = MBB->instr_end();

  for (++MII; MII != MIE && MII->isInsideBundle(); ++MII) {
    if (MII->isDebugInstr() || MII->isMetaInstruction() ||
        MII->getOpcode() == IA64::STOP)
      continue;

    MCInst *Sub = Ctx.createMCInst();
    lowerInstruction(&*MII, *Sub);
    OutMCB.addOperand(MCOperand::createInst(Sub));
  }
}

void IA64MCInstLower::lowerToTempMCInst(const MachineInstr &MI, MCInst &OutMI) {
  OutMI.clear();
  unsigned Opc = MI.getOpcode();
  // Map control-speculation check pseudos to their hardware CHK_S_* forms for
  // architectural DV checking in IA64MCChecker (rBase safety is enforced by the
  // bundler DAG via explicit MachineInstr operands).
  if (Opc == IA64::PSEUDO_CHK_S_GR || Opc == IA64::PSEUDO_CHK_S_M ||
      Opc == IA64::PSEUDO_CHK_S_I || Opc == IA64::PSEUDO_CHK_S_FR ||
      Opc == IA64::PSEUDO_CHK_S_CHAIN_IMM_GR ||
      Opc == IA64::PSEUDO_CHK_S_CHAIN_IMM_M ||
      Opc == IA64::PSEUDO_CHK_S_CHAIN_IMM_I ||
      Opc == IA64::PSEUDO_CHK_S_CHAIN_REG_GR ||
      Opc == IA64::PSEUDO_CHK_S_CHAIN_REG_M ||
      Opc == IA64::PSEUDO_CHK_S_CHAIN_REG_I) {
    unsigned HwOpc = IA64::CHK_S_M;
    if (Opc == IA64::PSEUDO_CHK_S_FR)
      HwOpc = IA64::CHK_S_FP;
    else if (Opc == IA64::PSEUDO_CHK_S_I ||
             Opc == IA64::PSEUDO_CHK_S_CHAIN_IMM_I ||
             Opc == IA64::PSEUDO_CHK_S_CHAIN_REG_I)
      HwOpc = IA64::CHK_S_I;
    int PIdx = MI.findFirstPredOperandIdx();
    Register QPReg =
        (PIdx != -1 && MI.getOperand(PIdx).isReg()) ? MI.getOperand(PIdx).getReg()
                                                    : Register(IA64::P0);
    OutMI.setOpcode(HwOpc);
    OutMI.addOperand(MCOperand::createReg(MI.getOperand(0).getReg()));
    OutMI.addOperand(MCOperand::createImm(0));
    OutMI.addOperand(MCOperand::createReg(QPReg));
    return;
  }

  OutMI.setOpcode(Opc);

  for (const MachineOperand &MO : MI.operands()) {
    switch (MO.getType()) {
    case MachineOperand::MO_Register:
      if (MO.isImplicit())
        continue;
      OutMI.addOperand(MCOperand::createReg(MO.getReg()));
      break;
    case MachineOperand::MO_Immediate:
      OutMI.addOperand(MCOperand::createImm(MO.getImm()));
      break;
    case MachineOperand::MO_MachineBasicBlock:
    case MachineOperand::MO_GlobalAddress:
    case MachineOperand::MO_ExternalSymbol:
    case MachineOperand::MO_ConstantPoolIndex:
    case MachineOperand::MO_JumpTableIndex:
    case MachineOperand::MO_BlockAddress:
    case MachineOperand::MO_MCSymbol:
      // Preserve exact MCInstrDesc operand indices (e.g., trailing QP operand)
      // without requiring an MCContext or AsmPrinter.
      OutMI.addOperand(MCOperand::createImm(0));
      break;
    case MachineOperand::MO_RegisterMask:
    case MachineOperand::MO_Metadata:
    case MachineOperand::MO_RegisterLiveOut:
    case MachineOperand::MO_CFIIndex:
      break;
    default:
      OutMI.addOperand(MCOperand::createImm(0));
      break;
    }
  }
}
