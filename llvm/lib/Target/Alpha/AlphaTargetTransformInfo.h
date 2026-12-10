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
    // Shifted 16-bit immediate (lda + sll) is 2 instructions.
    uint64_t UVal = static_cast<uint64_t>(Val);
    unsigned TZ = llvm::countr_zero(UVal);
    if (isInt<16>(Val >> TZ) || (UVal >> TZ) <= 32767)
      return 2 * TTI::TCC_Basic;
    return 4 * TTI::TCC_Basic;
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
      if (ST->hasPreciseTrap()) // EV6 / EV7 / EV8: pipelined 7-cycle U1 mul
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
        (Src->isIntegerTy(8) || Src->isIntegerTy(16)) && ST->hasBWX())
      return TTI::TCC_Basic;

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
