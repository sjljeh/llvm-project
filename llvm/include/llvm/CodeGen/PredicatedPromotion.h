//===- llvm/CodeGen/PredicatedPromotion.h -----------------------*- C++ -*-===//
//
// Part of the LLVM Project, under the Apache License v2.0 with LLVM Exceptions.
// See https://llvm.org/LICENSE.txt for license information.
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
//
//===----------------------------------------------------------------------===//
//
// Generic post-IfConversion predicate promotion and mutually-exclusive
// instruction merging pass (Mahlke et al. Type-1 promotion).
// Opt-in via TargetInstrInfo::getHyperblockConfig().EnablePredPromotion.
//
//===----------------------------------------------------------------------===//

#ifndef LLVM_CODEGEN_PREDICATEDPROMOTION_H
#define LLVM_CODEGEN_PREDICATEDPROMOTION_H

#include "llvm/CodeGen/MachineFunctionProperties.h"
#include "llvm/CodeGen/MachinePassManager.h"
#include "llvm/Support/Compiler.h"

namespace llvm {

class PredicatedPromotionPass
    : public OptionalPassInfoMixin<PredicatedPromotionPass> {
public:
  LLVM_ABI PreservedAnalyses run(MachineFunction &MF,
                                 MachineFunctionAnalysisManager &MFAM);

  MachineFunctionProperties getRequiredProperties() const {
    return MachineFunctionProperties().setNoVRegs();
  }
};

} // end namespace llvm

#endif // LLVM_CODEGEN_PREDICATEDPROMOTION_H
