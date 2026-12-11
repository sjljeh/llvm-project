//===- llvm/CodeGen/HyperblockTailDup.h -------------------------*- C++ -*-===//
//
// Part of the LLVM Project, under the Apache License v2.0 with LLVM Exceptions.
// See https://llvm.org/LICENSE.txt for license information.
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
//
//===----------------------------------------------------------------------===//
//
// Generic post-RA BFI/MBPI-guided side-entrance tail duplication and selective
// node splitting to form single-entry hyperblocks before IfConversion.
// Opt-in via TargetInstrInfo::getHyperblockConfig().
//
//===----------------------------------------------------------------------===//

#ifndef LLVM_CODEGEN_HYPERBLOCKTAILDUP_H
#define LLVM_CODEGEN_HYPERBLOCKTAILDUP_H

#include "llvm/CodeGen/MachineFunctionProperties.h"
#include "llvm/CodeGen/MachinePassManager.h"
#include "llvm/Support/Compiler.h"

namespace llvm {

class HyperblockTailDupPass
    : public OptionalPassInfoMixin<HyperblockTailDupPass> {
public:
  LLVM_ABI PreservedAnalyses run(MachineFunction &MF,
                                 MachineFunctionAnalysisManager &MFAM);

  MachineFunctionProperties getRequiredProperties() const {
    return MachineFunctionProperties().setNoVRegs();
  }
};

} // end namespace llvm

#endif // LLVM_CODEGEN_HYPERBLOCKTAILDUP_H
