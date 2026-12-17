//===-- AlphaTargetTransformInfo.h - Alpha specific TTI ---------*- C++ -*-===//
//
// Part of the LLVM Project, under the Apache License v2.0 with LLVM Exceptions.
// See https://llvm.org/LICENSE.txt for license information.
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
//
//===----------------------------------------------------------------------===//
//
// TargetTransformInfo implementation for the Alpha architecture (21064-21464).
//
//===----------------------------------------------------------------------===//

#ifndef LLVM_LIB_TARGET_ALPHA_ALPHATARGETTRANSFORMINFO_H
#define LLVM_LIB_TARGET_ALPHA_ALPHATARGETTRANSFORMINFO_H

#include "AlphaSubtarget.h"
#include "AlphaTargetMachine.h"
#include "llvm/Analysis/LoopInfo.h"
#include "llvm/Analysis/TargetTransformInfo.h"
#include "llvm/CodeGen/BasicTTIImpl.h"
#include "llvm/IR/Intrinsics.h"
#include "llvm/Support/MathExtras.h"

namespace llvm {

class AlphaTTIImpl final : public BasicTTIImplBase<AlphaTTIImpl> {
  using BaseT = BasicTTIImplBase<AlphaTTIImpl>;
  using TTI = TargetTransformInfo;

  friend BaseT;

  const AlphaSubtarget *ST;
  const AlphaTargetLowering *TLI;

  const AlphaSubtarget *getST() const { return ST; }
  const AlphaTargetLowering *getTLI() const { return TLI; }

public:
  explicit AlphaTTIImpl(const AlphaTargetMachine *TM, const Function &F)
      : BaseT(TM, F.getDataLayout()), ST(TM->getSubtargetImpl(F)),
        TLI(ST->getTargetLowering()) {}

  unsigned getCacheLineSize() const override { return ST->getCacheLineSize(); }

  unsigned getPrefetchDistance() const override {
    return ST->getPrefetchDistance();
  }

  unsigned getNumberOfRegisters(unsigned ClassID) const override {
    if (ClassID == 1)
      return ST->hasMAX() ? 31 : 0;
    // Alpha has 31 allocatable GPRs ($0-$30, minus reserved) and 31 FPRs.
    return 31;
  }

  TypeSize getRegisterBitWidth(
      TargetTransformInfo::RegisterKind K) const override {
    switch (K) {
    case TargetTransformInfo::RGK_Scalar:
      return TypeSize::getFixed(64);
    case TargetTransformInfo::RGK_FixedWidthVector:
      return TypeSize::getFixed(ST->hasMAX() ? 64 : 0);
    case TargetTransformInfo::RGK_ScalableVector:
      return TypeSize::getScalable(0);
    }
    llvm_unreachable("Unhandled RegisterKind");
  }

  unsigned getMaxInterleaveFactor(ElementCount VF,
                                  bool HasUnorderedReductions) const override {
    unsigned Width = ST->getSchedModel().IssueWidth;
    if (Width >= 8)
      return 8;
    if (Width >= 4)
      return 4;
    return 2;
  }

  void getUnrollingPreferences(Loop *L, ScalarEvolution &SE,
                               TTI::UnrollingPreferences &UP,
                               OptimizationRemarkEmitter *ORE) const override {
    BaseT::getUnrollingPreferences(L, SE, UP, ORE);

    // Do not force partial/runtime unrolling on loops containing calls.
    for (const BasicBlock *BB : L->blocks()) {
      for (const Instruction &I : *BB) {
        if (const auto *CB = dyn_cast<CallBase>(&I)) {
          if (const Function *F = CB->getCalledFunction()) {
            if (!isLoweredToCall(F))
              continue;
          }
          return;
        }
      }
    }

    // Compaq 21264/21364 CWG Section 3.5 & Appendix B: unroll loops to target
    // >=20 instructions between taken branches and split reduction chains into
    // multiple accumulators to hide 4-6 cycle FP / load latencies.
    UP.Partial = true;
    UP.Runtime = true;
    UP.UpperBound = true;
    UP.AddAdditionalAccumulators = true;
    UP.BEInsns = 2;
    UP.DefaultUnrollRuntimeCount = ST->getSchedModel().IssueWidth >= 4 ? 4 : 2;
    if (!ST->getSchedModel().isOutOfOrder())
      UP.UnrollRemainder = true;
    if (L->getLoopDepth() > 1)
      UP.PartialThreshold = std::max(UP.PartialThreshold, 300u);
  }

  using BaseT::getIntImmCost;
  InstructionCost getIntImmCost(const APInt &Imm, Type *Ty,
                                TTI::TargetCostKind CostKind) const override {
    assert(Ty->isIntegerTy() && "Expected integer type");
    if (Imm.getBitWidth() > 64)
      return BaseT::getIntImmCost(Imm, Ty, CostKind);
    int64_t Val = Imm.getSExtValue();
    if (Val == 0)
      return TTI::TCC_Free;
    if (isInt<16>(Val) || isUInt<8>(static_cast<uint64_t>(Val)))
      return TTI::TCC_Basic;
    if (isInt<32>(Val))
      return 2 * TTI::TCC_Basic;
    uint64_t UVal = static_cast<uint64_t>(Val);
    // Leading-zero mask (1ULL << N) - 1 synthesizes as lda -1 + srl (2 insns).
    if (isMask_64(UVal))
      return 2 * TTI::TCC_Basic;
    // Shifted 16-bit immediate (lda + sll) is 2 instructions.
    unsigned TZ = llvm::countr_zero(UVal);
    if (isInt<16>(Val >> TZ) || (UVal >> TZ) <= 32767)
      return 2 * TTI::TCC_Basic;
    return 4 * TTI::TCC_Basic;
  }

  static bool isAlphaByteMask(uint64_t UVal) {
    if (UVal == 0)
      return false;
    for (unsigned I = 0; I < 8; ++I) {
      unsigned Byte = (UVal >> (8 * I)) & 0xFF;
      if (Byte != 0 && Byte != 0xFF)
        return false;
    }
    return true;
  }

  InstructionCost getIntImmCostInst(unsigned Opcode, unsigned Idx,
                                    const APInt &Imm, Type *Ty,
                                    TTI::TargetCostKind CostKind,
                                    Instruction *Inst = nullptr) const override {
    assert(Ty->isIntegerTy() && "Expected integer type");
    if (Imm.getBitWidth() > 64)
      return BaseT::getIntImmCostInst(Opcode, Idx, Imm, Ty, CostKind, Inst);
    int64_t Val = Imm.getSExtValue();
    uint64_t UVal = static_cast<uint64_t>(Val);
    if (Val == 0)
      return TTI::TCC_Free;

    switch (Opcode) {
    case Instruction::Add:
    case Instruction::Sub:
      if (Idx == 1) {
        if (isInt<16>(Val) || ((Val & 0xFFFF) == 0 && isInt<16>(Val >> 16)))
          return TTI::TCC_Free; // lda / ldah
        if (isInt<32>(Val))
          return TTI::TCC_Basic; // ldah + lda
      }
      break;
    case Instruction::And:
      if (Idx == 1 && (isUInt<8>(UVal) || isUInt<8>(~UVal) ||
                       isAlphaByteMask(UVal)))
        return TTI::TCC_Free; // and / bic / zapnot
      break;
    case Instruction::Or:
    case Instruction::Xor:
      if (Idx == 1 && (isUInt<8>(UVal) || isUInt<8>(~UVal)))
        return TTI::TCC_Free; // bis / ornot / xor / eqv
      break;
    case Instruction::Shl:
    case Instruction::LShr:
    case Instruction::AShr:
      if (Idx == 1 && UVal < 64)
        return TTI::TCC_Free; // sll / srl / sra literal
      break;
    case Instruction::ICmp:
      if (Idx == 1 && isUInt<8>(UVal))
        return TTI::TCC_Free; // cmp* literal
      break;
    case Instruction::Mul:
      if (Idx == 1 && (Val == 3 || Val == 5 || Val == 7 || Val == 9 ||
                       isPowerOf2_64(UVal)))
        return TTI::TCC_Free; // single s4/s8/sll
      break;
    default:
      break;
    }
    return getIntImmCost(Imm, Ty, CostKind);
  }

  InstructionCost getMemoryOpCost(
      unsigned Opcode, Type *Src, Align Alignment, unsigned AddressSpace,
      TTI::TargetCostKind CostKind,
      TTI::OperandValueInfo OpInfo = {TTI::OK_AnyValue, TTI::OP_None},
      const Instruction *I = nullptr) const override {
    if (!Src->isVectorTy() && !ST->hasBWX() && Src->isIntegerTy()) {
      unsigned Bits = Src->getIntegerBitWidth();
      if (Bits == 8 || Bits == 16) {
        // Non-BWX (EV4/EV45/EV5) sub-word accesses require ldq_u+ext* (loads)
        // or ldq_u+ins*+msk*+bis+stq_u (stores).
        return (Opcode == Instruction::Store ? 6 : 3) * TTI::TCC_Basic;
      }
    }
    return BaseT::getMemoryOpCost(Opcode, Src, Alignment, AddressSpace,
                                  CostKind, OpInfo, I);
  }

  InstructionCost getCmpSelInstrCost(
      unsigned Opcode, Type *ValTy, Type *CondTy, CmpInst::Predicate VecPred,
      TTI::TargetCostKind CostKind,
      TTI::OperandValueInfo Op1Info = {TTI::OK_AnyValue, TTI::OP_None},
      TTI::OperandValueInfo Op2Info = {TTI::OK_AnyValue, TTI::OP_None},
      const Instruction *I = nullptr) const override {
    if (Opcode == Instruction::Select && !ValTy->isVectorTy()) {
      if (ValTy->isFloatingPointTy()) {
        // EV6/EV7/EV8 crack fcmov into 2 uops (8-cycle latency); pre-EV6
        // without FIX lowers integer-conditioned FP selects to a branch.
        if (ST->getSchedModel().isOutOfOrder())
          return 4 * TTI::TCC_Basic;
        return ST->hasFIX() ? 2 * TTI::TCC_Basic : 4 * TTI::TCC_Basic;
      }
      // Integer cmov is 2 cycles on all Alpha CPUs (2 uops on EV6+).
      return 2 * TTI::TCC_Basic;
    }
    return BaseT::getCmpSelInstrCost(Opcode, ValTy, CondTy, VecPred, CostKind,
                                     Op1Info, Op2Info, I);
  }

  InstructionCost getArithmeticInstrCost(
      unsigned Opcode, Type *Ty, TTI::TargetCostKind CostKind,
      TTI::OperandValueInfo Opd1Info = {TTI::OK_AnyValue, TTI::OP_None},
      TTI::OperandValueInfo Opd2Info = {TTI::OK_AnyValue, TTI::OP_None},
      ArrayRef<const Value *> Args = {}, const Instruction *CtxI = nullptr,
      const TargetLibraryInfo *TLibInfo = nullptr,
      ArrayRef<const Value *> Scalars = {}) const override {
    // Alpha has no integer divide/remainder hardware instructions; non-constant
    // divisors invoke library calls.
    if ((Opcode == Instruction::SDiv || Opcode == Instruction::UDiv ||
         Opcode == Instruction::SRem || Opcode == Instruction::URem) &&
        !Opd2Info.isConstant())
      return 20 * TTI::TCC_Basic;

    if (Opcode == Instruction::Mul && Ty->isIntegerTy() &&
        !Ty->isVectorTy()) {
      // Reflect hardware multiplier latencies across Alpha generations.
      if (ST->getSchedModel().isOutOfOrder()) // EV6/EV7/EV8: pipelined 7-cycle U1
        return 3 * TTI::TCC_Basic;
      if (ST->hasEV5LASTrap()) // EV5 / EV56 / PCA56: 8-12 cycle mul
        return 5 * TTI::TCC_Basic;
      return 10 * TTI::TCC_Basic; // EV4 / EV45: 21-23 cycle unpipelined mul
    }

    return BaseT::getArithmeticInstrCost(Opcode, Ty, CostKind, Opd1Info,
                                         Opd2Info, Args, CtxI, TLibInfo,
                                         Scalars);
  }

  InstructionCost getCastInstrCost(unsigned Opcode, Type *Dst, Type *Src,
                                   TTI::CastContextHint CCH,
                                   TTI::TargetCostKind CostKind,
                                   const Instruction *I = nullptr) const override {
    if (Opcode == Instruction::BitCast) {
      bool IntFloatPair =
          (Dst->isFloatTy() && Src->isIntegerTy(32)) ||
          (Src->isFloatTy() && Dst->isIntegerTy(32)) ||
          (Dst->isDoubleTy() && Src->isIntegerTy(64)) ||
          (Src->isDoubleTy() && Dst->isIntegerTy(64));
      if (IntFloatPair)
        return ST->hasFIX() ? TTI::TCC_Basic : 6 * TTI::TCC_Basic;
    }
    if (Opcode == Instruction::SExt &&
        (Src->isIntegerTy(8) || Src->isIntegerTy(16)))
      return ST->hasBWX() ? TTI::TCC_Basic : 2 * TTI::TCC_Basic;

    return BaseT::getCastInstrCost(Opcode, Dst, Src, CCH, CostKind, I);
  }

  InstructionCost
  getIntrinsicInstrCost(const IntrinsicCostAttributes &ICA,
                        TTI::TargetCostKind CostKind) const override {
    switch (ICA.getID()) {
    case Intrinsic::ctlz:
    case Intrinsic::cttz:
    case Intrinsic::ctpop:
      if (ST->hasCT() && !ICA.getReturnType()->isVectorTy())
        return TTI::TCC_Basic;
      break;
    case Intrinsic::sqrt:
      if (!ICA.getReturnType()->isVectorTy())
        return ST->hasFIX() ? 12 * TTI::TCC_Basic : 24 * TTI::TCC_Basic;
      break;
    case Intrinsic::smin:
    case Intrinsic::smax:
    case Intrinsic::umin:
    case Intrinsic::umax:
      if (ST->hasMAX()) {
        if (auto *VTy = dyn_cast<FixedVectorType>(ICA.getReturnType())) {
          if ((VTy->getNumElements() == 8 && VTy->getScalarSizeInBits() == 8) ||
              (VTy->getNumElements() == 4 && VTy->getScalarSizeInBits() == 16))
            return TTI::TCC_Basic;
        }
      }
      break;
    default:
      break;
    }
    return BaseT::getIntrinsicInstrCost(ICA, CostKind);
  }

  InstructionCost getPartialReductionCost(
      unsigned Opcode, Type *InputTypeA, Type *InputTypeB, Type *AccumType,
      ElementCount VF, TTI::PartialReductionExtendKind OpAExtend,
      TTI::PartialReductionExtendKind OpBExtend, std::optional<unsigned> BinOp,
      TTI::TargetCostKind CostKind,
      std::optional<FastMathFlags> FMF) const override {
    return InstructionCost::getInvalid();
  }
};

} // end namespace llvm

#endif // LLVM_LIB_TARGET_ALPHA_ALPHATARGETTRANSFORMINFO_H
