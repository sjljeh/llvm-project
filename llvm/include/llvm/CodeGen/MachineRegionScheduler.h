//===- MachineRegionScheduler.h - Pre-RA SSA Region Scheduler ---*- C++ -*-===//
//
// Part of the LLVM Project, under the Apache License v2.0 with LLVM Exceptions.
// See https://llvm.org/LICENSE.txt for license information.
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
//
//===----------------------------------------------------------------------===//
//
/// \file
/// Declares MachineRegionSchedulerPass, a target-agnostic pre-RA pure-SSA
/// global wavefront scheduler that partitions natural loop bodies and top-level
/// acyclic CFG scopes into Single-Entry Multi-Exit (SEME) regions and hoists
/// non-speculative ALU, address arithmetic, compares, and fault-free loads into
/// open issue slots of dominating blocks while enforcing strict SSA dominance,
/// all-path memory aliasing, reserved-physreg invariance, and register-pressure
/// limits.
//
//===----------------------------------------------------------------------===//

#ifndef LLVM_CODEGEN_MACHINEREGIONSCHEDULER_H
#define LLVM_CODEGEN_MACHINEREGIONSCHEDULER_H

#include "llvm/CodeGen/MachineFunction.h"
#include "llvm/CodeGen/MachineFunctionAnalysisManager.h"
#include "llvm/IR/PassManager.h"
#include "llvm/Support/Compiler.h"

namespace llvm {

class MachineRegionSchedulerPass
    : public OptionalPassInfoMixin<MachineRegionSchedulerPass> {
public:
  LLVM_ABI PreservedAnalyses run(MachineFunction &MF,
                                 MachineFunctionAnalysisManager &MFAM);

  MachineFunctionProperties getRequiredProperties() const {
    return MachineFunctionProperties().setIsSSA();
  }
};

} // end namespace llvm

#endif // LLVM_CODEGEN_MACHINEREGIONSCHEDULER_H
