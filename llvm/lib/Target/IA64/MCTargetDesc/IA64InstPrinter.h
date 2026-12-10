//===-- IA64InstPrinter.h - Convert IA-64 MCInst to assembly ----*- C++ -*-===//
//
// Part of the LLVM Project, under the Apache License v2.0 with LLVM Exceptions.
// See https://llvm.org/LICENSE.txt for license information.
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
//
//===----------------------------------------------------------------------===//
//
// This class prints an IA-64 (Intel Itanium) MCInst (single instruction or
// 128-bit BUNDLE) to an assembly stream in IAS/GAS syntax.
//
//===----------------------------------------------------------------------===//

#ifndef LLVM_LIB_TARGET_IA64_MCTARGETDESC_IA64INSTPRINTER_H
#define LLVM_LIB_TARGET_IA64_MCTARGETDESC_IA64INSTPRINTER_H

#include "IA64MCTargetDesc.h"
#include "llvm/ADT/ArrayRef.h"
#include "llvm/MC/MCInstPrinter.h"
#include <string>
#include <utility>

namespace llvm {

class IA64InstPrinter final : public MCInstPrinter {
public:
  IA64InstPrinter(const MCAsmInfo &MAI, const MCInstrInfo &MII,
                  const MCRegisterInfo &MRI)
      : MCInstPrinter(MAI, MII, MRI) {}

  std::pair<const char *, uint64_t>
  getMnemonic(const MCInst &MI) const override;
  void printInstruction(const MCInst *MI, uint64_t Address, raw_ostream &OS);
  bool printAliasInstr(const MCInst *MI, uint64_t Address, raw_ostream &OS);
  void printCustomAliasOperand(const MCInst *MI, uint64_t Address,
                               unsigned OpIdx, unsigned PrintMethodIdx,
                               raw_ostream &OS);
  static const char *getRegisterName(MCRegister Reg,
                                     unsigned AltIdx = IA64::NoRegAltName);

  void printRegName(raw_ostream &OS, MCRegister Reg) override;
  void printInst(const MCInst *MI, uint64_t Address, StringRef Annot,
                 const MCSubtargetInfo &STI, raw_ostream &OS) override;

  void printBundle(
      const MCInst *MI, uint64_t Address, const MCSubtargetInfo &STI,
      raw_ostream &OS,
      ArrayRef<std::pair<unsigned, std::string>> SlotDirectives = {});

private:
  void printSingleInst(const MCInst *MI, uint64_t Address,
                       const MCSubtargetInfo &STI, raw_ostream &OS);
  void printAllocInst(const MCInst *MI, raw_ostream &OS);
  void printOperand(const MCInst *MI, unsigned OpNo, raw_ostream &OS);
  void printPredicateOperand(const MCInst *MI, unsigned OpNo, raw_ostream &OS);
};

} // end namespace llvm

#endif // LLVM_LIB_TARGET_IA64_MCTARGETDESC_IA64INSTPRINTER_H
