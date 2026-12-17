//===-- IA64InstPrinter.cpp - Convert IA-64 MCInst to assembly ------------===//
//
// Part of the LLVM Project, under the Apache License v2.0 with LLVM Exceptions.
// See https://llvm.org/LICENSE.txt for license information.
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
//
//===----------------------------------------------------------------------===//
//
// This file implements IA64InstPrinter for single IA-64 instructions and
// 128-bit IA-64 instruction bundles ({ .mmi ... ;; }).
//
//===----------------------------------------------------------------------===//

#include "IA64InstPrinter.h"
#include "IA64BaseInfo.h"
#include "IA64MCTargetDesc.h"
#include "llvm/ADT/SmallString.h"
#include "llvm/MC/MCAsmInfo.h"
#include "llvm/MC/MCExpr.h"
#include "llvm/MC/MCInst.h"
#include "llvm/MC/MCInstrDesc.h"
#include "llvm/MC/MCInstrInfo.h"
#include "llvm/MC/MCSubtargetInfo.h"
#include "llvm/Support/ErrorHandling.h"
#include "llvm/Support/raw_ostream.h"

using namespace llvm;

#define DEBUG_TYPE "asm-printer"

#define PRINT_ALIAS_INSTR
#include "IA64GenAsmWriter.inc"

static StringRef getBundleDirectiveName(uint8_t Template) {
  switch (Template & 0x1E) {
  case 0x00:
  case 0x02:
    return ".mii";
  case 0x04:
    return ".mlx";
  case 0x08:
  case 0x0A:
    return ".mmi";
  case 0x0C:
    return ".mfi";
  case 0x0E:
    return ".mmf";
  case 0x10:
    return ".mib";
  case 0x12:
    return ".mbb";
  case 0x16:
    return ".bbb";
  case 0x18:
    return ".mmb";
  case 0x1C:
    return ".mfb";
  default:
    return ".invalid";
  }
}

void IA64InstPrinter::printRegName(raw_ostream &OS, MCRegister Reg) {
  markup(OS, Markup::Register) << getRegisterName(Reg);
}

void IA64InstPrinter::printAllocInst(const MCInst *MI, raw_ostream &OS) {
  int64_t Sof = MI->getOperand(1).getImm();
  int64_t Sol = MI->getOperand(2).getImm();
  int64_t Sor = MI->getOperand(3).getImm();
  int64_t Out = Sof - Sol;
  int64_t Rot = Sor * 8;
  OS << "\talloc ";
  printRegName(OS, MI->getOperand(0).getReg());
  OS << " = ar.pfs, ";
  markup(OS, Markup::Immediate) << formatImm(0);
  OS << ", ";
  markup(OS, Markup::Immediate) << formatImm(Sol);
  OS << ", ";
  markup(OS, Markup::Immediate) << formatImm(Out);
  OS << ", ";
  markup(OS, Markup::Immediate) << formatImm(Rot);
}

void IA64InstPrinter::printSingleInst(const MCInst *MI, uint64_t Address,
                                      const MCSubtargetInfo &STI,
                                      raw_ostream &OS) {
  // Emit canonical 4-immediate IAS/GAS syntax (`alloc r1 = ar.pfs, i, l, o, r`)
  // from the 3-field hardware encoding `(sof, sol, sor)` with i=0, l=sol,
  // o=sof-sol, r=sor*8.
  if (MI->getOpcode() == IA64::ALLOC && MI->getNumOperands() >= 4 &&
      MI->getOperand(0).isReg() && MI->getOperand(1).isImm() &&
      MI->getOperand(2).isImm() && MI->getOperand(3).isImm() &&
      MI->getOperand(2).getImm() >= 0 && MI->getOperand(3).getImm() >= 0 &&
      MI->getOperand(1).getImm() >= MI->getOperand(2).getImm()) {
    printAllocInst(MI, OS);
    return;
  }

  const MCInstrDesc &Desc = MII.get(MI->getOpcode());
  MCRegister PredReg;
  if (IA64::isPredicated(Desc.TSFlags) && MI->getNumOperands() > 0) {
    const MCOperand &QP = MI->getOperand(MI->getNumOperands() - 1);
    if (QP.isReg() && QP.getReg() != IA64::P0)
      PredReg = QP.getReg();
  }

  if (PredReg) {
    SmallString<128> Buf;
    raw_svector_ostream BufOS(Buf);
    printInstruction(MI, Address, BufOS);
    OS << "\t(";
    printRegName(OS, PredReg);
    OS << ") " << StringRef(Buf).ltrim('\t');
    return;
  }

  if (!PrintAliases || !printAliasInstr(MI, Address, OS))
    printInstruction(MI, Address, OS);
}

void IA64InstPrinter::printBundle(
    const MCInst *MI, uint64_t Address, const MCSubtargetInfo &STI,
    raw_ostream &OS,
    ArrayRef<std::pair<unsigned, std::string>> SlotDirectives) {
  assert(MI->getOpcode() == IA64::BUNDLE && "expected IA64::BUNDLE");
  uint8_t Template = 0x09;
  if (MI->getNumOperands() > 0 && MI->getOperand(0).isImm())
    Template = static_cast<uint8_t>(MI->getOperand(0).getImm() & 0x1F);

  const IA64::TemplateInfo &TI = IA64::getTemplateInfo(Template);
  OS << "\t{ " << getBundleDirectiveName(Template) << '\n';

  unsigned NumSubs = MI->getNumOperands() > 1 ? MI->getNumOperands() - 1 : 0;
  for (unsigned Idx = 0; Idx < NumSubs; ++Idx) {
    const MCOperand &Op = MI->getOperand(1 + Idx);
    if (!Op.isInst() || !Op.getInst())
      continue;

    for (const auto &[Slot, Dir] : SlotDirectives) {
      if (Slot == Idx)
        OS << "\t  " << Dir << '\n';
    }

    SmallString<128> SubBuf;
    raw_svector_ostream SubOS(SubBuf);
    printSingleInst(Op.getInst(), Address, STI, SubOS);
    OS << "\t  " << StringRef(SubBuf).ltrim('\t');

    bool IsLast = (Idx + 1 == NumSubs);
    if (TI.MidStopSlot == static_cast<int8_t>(Idx) || (IsLast && TI.EndStop))
      OS << " ;;";
    OS << '\n';
  }

  for (const auto &[Slot, Dir] : SlotDirectives) {
    if (Slot >= NumSubs)
      OS << "\t  " << Dir << '\n';
  }

  OS << "\t}";
}

void IA64InstPrinter::printInst(const MCInst *MI, uint64_t Address,
                                StringRef Annot, const MCSubtargetInfo &STI,
                                raw_ostream &OS) {
  if (MI->getOpcode() == IA64::BUNDLE) {
    printBundle(MI, Address, STI, OS);
    printAnnotation(OS, Annot);
    return;
  }

  printSingleInst(MI, Address, STI, OS);
  printAnnotation(OS, Annot);
}

void IA64InstPrinter::printOperand(const MCInst *MI, unsigned OpNo,
                                   raw_ostream &OS) {
  const MCOperand &Op = MI->getOperand(OpNo);
  if (Op.isReg()) {
    printRegName(OS, Op.getReg());
    return;
  }
  if (Op.isImm()) {
    markup(OS, Markup::Immediate) << formatImm(Op.getImm());
    return;
  }
  if (Op.isExpr()) {
    MAI.printExpr(OS, *Op.getExpr());
    return;
  }
  llvm_unreachable("unknown IA-64 operand kind");
}

void IA64InstPrinter::printPredicateOperand(const MCInst *MI, unsigned OpNo,
                                            raw_ostream &OS) {
  const MCOperand &Op = MI->getOperand(OpNo);
  if (Op.isReg() && Op.getReg() != IA64::P0) {
    OS << '(';
    printRegName(OS, Op.getReg());
    OS << ')';
  }
}
