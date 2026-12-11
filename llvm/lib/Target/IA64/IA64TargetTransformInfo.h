//===-- IA64TargetTransformInfo.h - IA-64 Specific TTI ----------*- C++ -*-===//
//
// Part of the LLVM Project, under the Apache License v2.0 with LLVM Exceptions.
// See https://llvm.org/LICENSE.txt for license information.
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
//
//===----------------------------------------------------------------------===//
//
// Declares the Intel Itanium (IA-64) TargetTransformInfo implementation,
// propagating IA-64's in-order 6/12-wide EPIC width, post-increment memory
// addressing, 128-entry GR/FR register files, zero-extra-cost FMA multiply,
// shladd addressing, and branch misprediction penalties to middle-end IR
// optimization passes.
//
//===----------------------------------------------------------------------===//

#ifndef LLVM_LIB_TARGET_IA64_IA64TARGETTRANSFORMINFO_H
#define LLVM_LIB_TARGET_IA64_IA64TARGETTRANSFORMINFO_H

#include "IA64Subtarget.h"
#include "IA64TargetMachine.h"
#include "llvm/Analysis/TargetTransformInfo.h"
#include "llvm/CodeGen/BasicTTIImpl.h"
#include "llvm/IR/Function.h"
#include "llvm/Support/CodeGen.h"
#include "llvm/Support/InstructionCost.h"

namespace llvm {

class APInt;
class AssumptionCache;
class CallBase;
struct HardwareLoopInfo;
class Instruction;
class Loop;
class OptimizationRemarkEmitter;
class ScalarEvolution;
class TargetLibraryInfo;
class Type;
class Value;

class IA64TTIImpl final : public BasicTTIImplBase<IA64TTIImpl> {
  using BaseT = BasicTTIImplBase<IA64TTIImpl>;
  using TTI = TargetTransformInfo;

  friend BaseT;

  const IA64Subtarget *ST;
  const IA64TargetLowering *TLI;
  CodeGenOptLevel OptLevel;

  const IA64Subtarget *getST() const { return ST; }
  const IA64TargetLowering *getTLI() const { return TLI; }

public:
  explicit IA64TTIImpl(const IA64TargetMachine *TM, const Function &F)
      : BaseT(TM, F.getDataLayout()), ST(TM->getSubtargetImpl(F)),
        TLI(ST->getTargetLowering()), OptLevel(TM->getOptLevel()) {}

  /// \name Scalar & Loop TTI Implementations
  /// @{

  TTI::AddressingModeKind
  getPreferredAddressingMode(const Loop *L,
                             ScalarEvolution *SE) const override {
    return TTI::AMK_PostIndexed;
  }

  bool LSRWithInstrQueries() const override { return true; }

  bool isLSRCostLess(const TTI::LSRCost &C1,
                     const TTI::LSRCost &C2) const override;

  bool isNumRegsMajorCostOfLSR() const override { return false; }

  bool shouldDropLSRSolutionIfLessProfitable() const override { return true; }

  void getUnrollingPreferences(Loop *L, ScalarEvolution &SE,
                               TTI::UnrollingPreferences &UP,
                               OptimizationRemarkEmitter *ORE) const override;

  bool isHardwareLoopProfitable(Loop *L, ScalarEvolution &SE,
                                AssumptionCache &AC,
                                TargetLibraryInfo *LibInfo,
                                HardwareLoopInfo &HWLoopInfo) const override;

  InstructionCost getBranchMispredictPenalty() const override {
    return ST->getSchedModel().MispredictPenalty;
  }

  unsigned getCacheLineSize() const override { return 64; }

  /// Cap single-call static inlining bonus to avoid fusing large static
  /// helpers past IA-64's RSE stacked-register window while still inlining
  /// small helpers cheaply (IA-64 hardware RSE keeps direct calls inexpensive).
  int getInliningLastCallToStaticBonus() const override { return 150; }

  /// IA-64 exposes zero vector registers to IR vectorizers.
  int getInlinerVectorBonusPercent() const override { return 0; }

  unsigned getInlineCallPenalty(const Function *F, const CallBase &Call,
                                unsigned DefaultCallPenalty) const override;

  unsigned getNumberOfRegisters(unsigned ClassID) const override {
    // Do not expose IA-64 multimedia instructions as general vector registers
    // to IR vectorizers (cross-domain MM->MADDR penalties and FPSWA traps).
    bool Vector = (ClassID == 1);
    if (Vector)
      return 0;
    // Conservative sweet spot inside IA-64's 128-entry GR/FR register files
    // that exposes ILP without inflating RSE stacked frame size.
    return 48;
  }

  TypeSize
  getRegisterBitWidth(TargetTransformInfo::RegisterKind K) const override {
    switch (K) {
    case TargetTransformInfo::RGK_Scalar:
      return TypeSize::getFixed(64);
    case TargetTransformInfo::RGK_FixedWidthVector:
      return TypeSize::getFixed(0);
    case TargetTransformInfo::RGK_ScalableVector:
      return TypeSize::getScalable(0);
    }
    llvm_unreachable("Unsupported RegisterKind");
  }

  using BaseT::getIntImmCost;
  InstructionCost getIntImmCost(const APInt &Imm, Type *Ty,
                                TTI::TargetCostKind CostKind) const override;
  InstructionCost
  getIntImmCostInst(unsigned Opcode, unsigned Idx, const APInt &Imm, Type *Ty,
                    TTI::TargetCostKind CostKind,
                    Instruction *Inst = nullptr) const override;

  InstructionCost getArithmeticInstrCost(
      unsigned Opcode, Type *Ty, TTI::TargetCostKind CostKind,
      TTI::OperandValueInfo Opd1Info = {TTI::OK_AnyValue, TTI::OP_None},
      TTI::OperandValueInfo Opd2Info = {TTI::OK_AnyValue, TTI::OP_None},
      ArrayRef<const Value *> Args = {}, const Instruction *CtxI = nullptr,
      const TargetLibraryInfo *TLibInfo = nullptr,
      ArrayRef<const Value *> Scalars = {}) const override;

  InstructionCost getIntrinsicInstrCost(
      const IntrinsicCostAttributes &ICA,
      TTI::TargetCostKind CostKind) const override;

  InstructionCost getCmpSelInstrCost(
      unsigned Opcode, Type *ValTy, Type *CondTy, CmpInst::Predicate VecPred,
      TTI::TargetCostKind CostKind,
      TTI::OperandValueInfo Op1Info = {TTI::OK_AnyValue, TTI::OP_None},
      TTI::OperandValueInfo Op2Info = {TTI::OK_AnyValue, TTI::OP_None},
      const Instruction *I = nullptr) const override;

  /// @}
};

} // end namespace llvm

#endif // LLVM_LIB_TARGET_IA64_IA64TARGETTRANSFORMINFO_H
