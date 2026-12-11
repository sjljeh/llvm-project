//===-- IA64MCInstLower.h - Lower MachineInstr to MCInst --------*- C++ -*-===//
//
// Part of the LLVM Project, under the Apache License v2.0 with LLVM Exceptions.
// See https://llvm.org/LICENSE.txt for license information.
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
//
//===----------------------------------------------------------------------===//
//
// Declares IA64MCInstLower for lowering single IA-64 MachineInstrs and 128-bit
// TargetOpcode::BUNDLE packets to MCInsts, plus a lightweight context-free
// lowering helper used by IA64VLIWBundlerScheduler to query IA64MCChecker.
//
//===----------------------------------------------------------------------===//

#ifndef LLVM_LIB_TARGET_IA64_IA64MCINSTLOWER_H
#define LLVM_LIB_TARGET_IA64_IA64MCINSTLOWER_H

#include "llvm/ADT/StringRef.h"
#include "llvm/MC/MCInst.h"

namespace llvm {

class AsmPrinter;
class MCContext;
class MCOperand;
class MCSymbol;
class MachineInstr;
class MachineOperand;

class IA64MCInstLower {
  MCContext &Ctx;
  AsmPrinter &Printer;

  MCOperand lowerSymbolOperand(const MachineInstr *MI, const MachineOperand &MO,
                               const MCSymbol *Sym) const;

  bool lowerOperand(const MachineInstr *MI, const MachineOperand &MO,
                    MCOperand &MCOp) const;

public:
  IA64MCInstLower(MCContext &Ctx, AsmPrinter &Printer)
      : Ctx(Ctx), Printer(Printer) {}

  /// Lower a single non-bundle IA-64 MachineInstr to an MCInst.
  void lowerInstruction(const MachineInstr *MI, MCInst &OutMI) const;

  /// Lower a TargetOpcode::BUNDLE packet (with 5-bit template immediate in
  /// Operand 0) to an IA64::BUNDLE MCInst containing nested sub-MCInsts.
  void lowerBundle(const MachineInstr *MI, MCInst &OutMCB) const;

  /// Lightweight context-free lowering of a single MachineInstr to a temporary
  /// MCInst (register + immediate operands preserved at exact MCInstrDesc
  /// indices; symbolic operands replaced by 0 placeholders) for DV analysis
  /// via IA64MCChecker in pre-emit passes.
  static void lowerToTempMCInst(const MachineInstr &MI, MCInst &OutMI);

  /// Return true if \p Name is already a dot-prefixed Windows IA-64 runtime
  /// code symbol (such as `.__chkstk`), excluding private internal labels
  /// prefixed with `.L`.
  static bool isCodeOnlyDotSymbol(StringRef Name) {
    return Name.starts_with(".") && !Name.starts_with(".L");
  }
};

} // end namespace llvm

#endif // LLVM_LIB_TARGET_IA64_IA64MCINSTLOWER_H
