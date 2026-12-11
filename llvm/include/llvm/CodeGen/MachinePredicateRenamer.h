//===- MachinePredicateRenamer.h - Local Predicate Renamer ------*- C++ -*-===//
//
// Part of the LLVM Project, under the Apache License v2.0 with LLVM Exceptions.
// See https://llvm.org/LICENSE.txt for license information.
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
//
//===----------------------------------------------------------------------===//
//
/// \file
/// Declares MachinePredicateRenamerPass, a target-agnostic post-RA pass that
/// renames strictly basic-block-local scratch predicate live ranges across the
/// target's scratch predicate pool (TargetInstrInfo::getScratchPredicatePool)
/// to break false WAR/WAW dependencies before post-RA scheduling and bundling.
//
//===----------------------------------------------------------------------===//

#ifndef LLVM_CODEGEN_MACHINEPREDICATERENAMER_H
#define LLVM_CODEGEN_MACHINEPREDICATERENAMER_H

#include "llvm/CodeGen/MachineFunction.h"
#include "llvm/CodeGen/MachineFunctionAnalysisManager.h"
#include "llvm/IR/PassManager.h"
#include "llvm/Support/Compiler.h"

namespace llvm {

class MachinePredicateRenamerPass
    : public OptionalPassInfoMixin<MachinePredicateRenamerPass> {
public:
  LLVM_ABI PreservedAnalyses run(MachineFunction &MF,
                                 MachineFunctionAnalysisManager &MFAM);

  MachineFunctionProperties getRequiredProperties() const {
    return MachineFunctionProperties().setNoVRegs();
  }
};

} // end namespace llvm

#endif // LLVM_CODEGEN_MACHINEPREDICATERENAMER_H
