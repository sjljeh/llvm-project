//===- llvm/CodeGen/SuperblockHoist.h ---------------------------*- C++ -*-===//
//
// Part of the LLVM Project, under the Apache License v2.0 with LLVM Exceptions.
// See https://llvm.org/LICENSE.txt for license information.
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
//
//===----------------------------------------------------------------------===//
//
// Generic resource-aware post-RA superblock hoisting pass. Moves safe
// instructions upward across hot single-entry side-exit branches without
// creating compensation copies or new basic blocks.
// Opt-in via TargetInstrInfo::getSuperblockHoistConfig().
//
//===----------------------------------------------------------------------===//

#ifndef LLVM_CODEGEN_SUPERBLOCKHOIST_H
#define LLVM_CODEGEN_SUPERBLOCKHOIST_H

#include "llvm/CodeGen/MachineFunctionProperties.h"
#include "llvm/CodeGen/MachinePassManager.h"
#include "llvm/Support/Compiler.h"

namespace llvm {

class SuperblockHoistPass : public OptionalPassInfoMixin<SuperblockHoistPass> {
public:
  LLVM_ABI PreservedAnalyses run(MachineFunction &MF,
                                 MachineFunctionAnalysisManager &MFAM);

  MachineFunctionProperties getRequiredProperties() const {
    return MachineFunctionProperties().setNoVRegs();
  }
};

} // end namespace llvm

#endif // LLVM_CODEGEN_SUPERBLOCKHOIST_H
