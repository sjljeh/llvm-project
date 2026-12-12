//===-- IA64TargetTransformInfo.h - IA-64 Specific TTI ----------*- C++ -*-===//
//
// Part of the LLVM Project, under the Apache License v2.0 with LLVM Exceptions.
// See https://llvm.org/LICENSE.txt for license information.
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
//
//===----------------------------------------------------------------------===//
//
// RSE-aware TargetTransformInfo for Intel Itanium (IA-64), modeling 64-bit
// native ALU/shladd, post-increment addressing, 128-entry GR/FR register
// files, expensive inline Newton-Raphson div/rem/fdiv/fsqrt, setf/getf
// int<->FP transfers, and RSE-conscious inlining and loop unrolling.
//
//===----------------------------------------------------------------------===//

#ifndef LLVM_LIB_TARGET_IA64_IA64TARGETTRANSFORMINFO_H
#define LLVM_LIB_TARGET_IA64_IA64TARGETTRANSFORMINFO_H

#include "IA64Subtarget.h"
#include "IA64TargetMachine.h"
#include "llvm/Analysis/LoopInfo.h"
#include "llvm/Analysis/ScalarEvolution.h"
#include "llvm/CodeGen/BasicTTIImpl.h"
#include "llvm/IR/Constants.h"
#include "llvm/IR/Instructions.h"
#include "llvm/IR/IntrinsicInst.h"
#include <tuple>

namespace llvm {

class IA64TTIImpl final : public BasicTTIImplBase<IA64TTIImpl> {
  using BaseT = BasicTTIImplBase<IA64TTIImpl>;
  using TTI = TargetTransformInfo;
  friend BaseT;

  const IA64Subtarget *ST;
  const IA64TargetLowering *TLI;
  CodeGenOptLevel OptLevel;

  const IA64Subtarget *getST() const { return ST; }
  const IA64TargetLowering *getTLI() const { return TLI; }

  static unsigned countInstsCapped(const Function &Fn, unsigned Cap) {
    unsigned Count = 0;
    for (const BasicBlock &BB : Fn) {
      for (const Instruction &I : BB) {
        if (!isa<DbgInfoIntrinsic>(&I) && ++Count > Cap)
          return Count;
      }
    }
    return Count;
  }

  static bool hasLargeStaticAlloca(const Function &Fn, const DataLayout &DL) {
    if (Fn.isDeclaration())
      return false;
    for (const Instruction &I : Fn.getEntryBlock()) {
      const auto *AI = dyn_cast<AllocaInst>(&I);
      if (!AI || !AI->isStaticAlloca())
        continue;
      if (auto Sz = AI->getAllocationSize(DL)) {
        if (!Sz->isScalable() && Sz->getFixedValue() > 16)
          return true;
      }
    }
    return false;
  }

  static bool isInlineExpensiveOp(const Instruction &I, const CallBase *Call) {
    unsigned Opc = I.getOpcode();
    Type *Ty = I.getType();
    if (Opc == Instruction::SDiv || Opc == Instruction::UDiv ||
        Opc == Instruction::SRem || Opc == Instruction::URem) {
      if (!Ty->isIntegerTy() || Ty->getIntegerBitWidth() > 64)
        return false;
      const Value *Divisor = I.getOperand(1);
      if (const auto *Cast = dyn_cast<CastInst>(Divisor))
        Divisor = Cast->getOperand(0);
      if (isa<ConstantInt>(Divisor))
        return false;
      if (Call) {
        if (const auto *Arg = dyn_cast<Argument>(Divisor)) {
          if (Arg->getArgNo() < Call->arg_size() &&
              isa<ConstantInt>(Call->getArgOperand(Arg->getArgNo())))
            return false;
        }
      }
      return true;
    }
    if (Opc == Instruction::FDiv)
      return Ty->isFloatTy() || Ty->isDoubleTy();
    if (const auto *II = dyn_cast<IntrinsicInst>(&I))
      return II->getIntrinsicID() == Intrinsic::sqrt &&
             (Ty->isFloatTy() || Ty->isDoubleTy());
    return false;
  }

  static std::pair<bool, bool> scanFunctionFeatures(const Function &Fn,
                                                    const CallBase *Call) {
    bool HasExpensive = false;
    bool HasCall = false;
    for (const BasicBlock &BB : Fn) {
      for (const Instruction &I : BB) {
        if (isInlineExpensiveOp(I, Call))
          HasExpensive = true;
        if (isa<CallBase>(&I) && !isa<IntrinsicInst>(&I))
          HasCall = true;
        if (HasExpensive && HasCall)
          return {true, true};
      }
    }
    return {HasExpensive, HasCall};
  }

public:
  explicit IA64TTIImpl(const IA64TargetMachine *TM, const Function &F)
      : BaseT(TM, F.getDataLayout()), ST(TM->getSubtargetImpl(F)),
        TLI(ST->getTargetLowering()), OptLevel(TM->getOptLevel()) {}

  TTI::AddressingModeKind
  getPreferredAddressingMode(const Loop *L,
                             ScalarEvolution *SE) const override {
    return TTI::AMK_PostIndexed;
  }

  bool LSRWithInstrQueries() const override { return true; }
  bool isNumRegsMajorCostOfLSR() const override { return false; }
  bool shouldDropLSRSolutionIfLessProfitable() const override { return true; }

  bool isLSRCostLess(const TTI::LSRCost &C1,
                     const TTI::LSRCost &C2) const override {
    unsigned EffInsns1 = C1.Insns + C1.ScaleCost;
    unsigned EffInsns2 = C2.Insns + C2.ScaleCost;
    return std::tie(EffInsns1, C1.NumIVMuls, C1.AddRecCost, C1.NumBaseAdds,
                    C1.ImmCost, C1.SetupCost, C1.NumRegs) <
           std::tie(EffInsns2, C2.NumIVMuls, C2.AddRecCost, C2.NumBaseAdds,
                    C2.ImmCost, C2.SetupCost, C2.NumRegs);
  }

  InstructionCost getBranchMispredictPenalty() const override {
    return ST->getSchedModel().MispredictPenalty;
  }

  unsigned getCacheLineSize() const override { return 64; }
  int getInlinerVectorBonusPercent() const override { return 0; }
  int getInliningLastCallToStaticBonus() const override { return 150; }

  unsigned getNumberOfRegisters(unsigned ClassID) const override {
    // Expose 0 vector registers and a conservative 48-register scalar sweet
    // spot inside IA-64's 128-entry GR/FR files to preserve RSE compactness.
    return ClassID == 1 ? 0 : 48;
  }

  TypeSize getRegisterBitWidth(TTI::RegisterKind K) const override {
    return TypeSize::getFixed(K == TTI::RGK_Scalar ? 64 : 0);
  }

  unsigned getInlineCallPenalty(const Function *F, const CallBase &Call,
                                unsigned DefaultCallPenalty) const override {
    if (!F)
      return DefaultCallPenalty;

    unsigned CallerInsts = countInstsCapped(*F, 351U);
    bool IsNested = (F != Call.getCaller());
    const Function *Callee =
        IsNested ? Call.getCaller() : Call.getCalledFunction();
    unsigned SizePenalty =
        CallerInsts > 350 ? 75U : (CallerInsts > 200 ? 40U : 0U);

    if (!Callee || Callee->isDeclaration() ||
        (!IsNested && (Callee == F || Call.hasFnAttr(Attribute::AlwaysInline))) ||
        Callee->hasFnAttribute(Attribute::AlwaysInline))
      return IsNested ? DefaultCallPenalty + SizePenalty : DefaultCallPenalty;

    auto [HasExpensive, HasCall] =
        scanFunctionFeatures(*Callee, IsNested ? nullptr : &Call);
    bool BringsLargeAlloca =
        hasLargeStaticAlloca(*Callee, DL) && !hasLargeStaticAlloca(*F, DL);
    bool IsSingleCallerStatic =
        Callee->hasLocalLinkage() && Callee->hasOneLiveUse();
    bool IsNonTrivial =
        (Callee->size() > 1 || countInstsCapped(*Callee, 21U) > 20) &&
        (!Callee->hasLocalLinkage() || CallerInsts > 60);

    if (IsNested) {
      unsigned Penalty = DefaultCallPenalty + SizePenalty;
      if (HasExpensive || BringsLargeAlloca)
        Penalty += 100;
      if (!IsSingleCallerStatic && !isa<IntrinsicInst>(&Call) && IsNonTrivial)
        Penalty += 120;
      return Penalty;
    }

    if (HasExpensive || BringsLargeAlloca ||
        (!IsSingleCallerStatic && HasCall && IsNonTrivial))
      return 0U;
    if (CallerInsts > 180 && countInstsCapped(*Callee, 41U) > 40)
      return std::min(DefaultCallPenalty, 5U);
    return DefaultCallPenalty;
  }

  void getUnrollingPreferences(Loop *L, ScalarEvolution &SE,
                               TTI::UnrollingPreferences &UP,
                               OptimizationRemarkEmitter *ORE) const override {
    BaseT::getUnrollingPreferences(L, SE, UP, ORE);
    const Function *F = L->getHeader()->getParent();
    if (OptLevel == CodeGenOptLevel::None || F->hasOptSize() || F->hasMinSize())
      return;

    bool HasCall = false;
    bool HasFP = false;
    bool HasExpensive = false;
    unsigned InstCount = 0;
    for (const BasicBlock *BB : L->blocks()) {
      for (const Instruction &I : *BB) {
        if (isa<DbgInfoIntrinsic>(&I) || I.isLifetimeStartOrEnd())
          continue;
        ++InstCount;
        if (I.getType()->isFPOrFPVectorTy())
          HasFP = true;
        if (I.isVolatile() || isInlineExpensiveOp(I, nullptr))
          HasExpensive = true;
        else if (isa<CallBase>(&I) && !isa<IntrinsicInst>(&I))
          HasCall = true;
      }
    }

    UP.Threshold = HasFP ? 80 : 48;
    UP.FullUnrollMaxCount = 8;
    if (HasExpensive) {
      UP.Runtime = false;
      UP.Partial = false;
      UP.UnrollRemainder = false;
      UP.MaxCount = 1;
      return;
    }

    UP.Partial = true;
    UP.AddAdditionalAccumulators = true;
    UP.BEInsns = 2;
    bool IsTightSingleBB = L->isInnermost() && L->getNumBlocks() == 1 &&
                           !HasCall && InstCount <= (HasFP ? 24U : 20U);
    UP.Runtime = IsTightSingleBB;
    UP.UnrollRemainder = IsTightSingleBB && HasFP;
    UP.DefaultUnrollRuntimeCount = HasFP ? 4 : 2;
    UP.PartialThreshold =
        IsTightSingleBB ? (ST->isPoulson() ? 140 : 110) : 60;
    UP.MaxCount = IsTightSingleBB ? 4 : 2;
  }

  bool hasDivRemOp(Type *DataType, bool IsSigned) const override {
    if (!DataType->isIntegerTy())
      return false;
    unsigned Bits = DataType->getIntegerBitWidth();
    return Bits >= 8 && Bits <= 64;
  }

  using BaseT::getIntImmCost;
  InstructionCost getIntImmCost(const APInt &Imm, Type *Ty,
                                TTI::TargetCostKind CostKind) const override {
    if (Imm.isZero())
      return TTI::TCC_Free;
    if (Imm.getBitWidth() <= 64 && isInt<22>(Imm.getSExtValue()))
      return TTI::TCC_Basic;
    return 2 * TTI::TCC_Basic;
  }

  InstructionCost getArithmeticInstrCost(
      unsigned Opcode, Type *Ty, TTI::TargetCostKind CostKind,
      TTI::OperandValueInfo Op1Info = {TTI::OK_AnyValue, TTI::OP_None},
      TTI::OperandValueInfo Op2Info = {TTI::OK_AnyValue, TTI::OP_None},
      ArrayRef<const Value *> Args = {}, const Instruction *CtxI = nullptr,
      const TargetLibraryInfo *TLibInfo = nullptr,
      ArrayRef<const Value *> Scalars = {}) const override {
    if (!Ty->isVectorTy()) {
      switch (Opcode) {
      case Instruction::SDiv:
      case Instruction::UDiv:
      case Instruction::SRem:
      case Instruction::URem:
        if (!Op2Info.isConstant() && Ty->isIntegerTy() &&
            Ty->getIntegerBitWidth() <= 64)
          return 20;
        break;
      case Instruction::FDiv:
        if (Ty->isFloatTy() || Ty->isDoubleTy())
          return 16;
        break;
      case Instruction::Mul:
        if (!Op2Info.isConstant() && Ty->isIntegerTy() &&
            Ty->getIntegerBitWidth() <= 64)
          return 6;
        break;
      default:
        break;
      }
    }
    return BaseT::getArithmeticInstrCost(Opcode, Ty, CostKind, Op1Info, Op2Info,
                                         Args, CtxI, TLibInfo, Scalars);
  }

  InstructionCost
  getCastInstrCost(unsigned Opcode, Type *Dst, Type *Src,
                   TTI::CastContextHint CCH, TTI::TargetCostKind CostKind,
                   const Instruction *I = nullptr) const override {
    if (!Dst->isVectorTy() && !Src->isVectorTy() &&
        Dst->isFloatingPointTy() != Src->isFloatingPointTy()) {
      Type *FPTy = Dst->isFloatingPointTy() ? Dst : Src;
      Type *IntTy = Dst->isIntegerTy() ? Dst : Src;
      bool NativeFP = FPTy->isFloatTy() || FPTy->isDoubleTy() ||
                      (ST->isTargetELF() && FPTy->isX86_FP80Ty());
      if (NativeFP && IntTy->isIntegerTy() &&
          IntTy->getIntegerBitWidth() <= 64) {
        if (Opcode == Instruction::BitCast)
          return 2; // Single setf/getf cross-unit transfer (5-cycle latency).
        return 4;   // setf/getf + fcvt + fnorm sequence.
      }
    }
    return BaseT::getCastInstrCost(Opcode, Dst, Src, CCH, CostKind, I);
  }

  InstructionCost
  getIntrinsicInstrCost(const IntrinsicCostAttributes &ICA,
                        TTI::TargetCostKind CostKind) const override {
    Type *RetTy = ICA.getReturnType();
    if (!RetTy->isVectorTy()) {
      switch (ICA.getID()) {
      case Intrinsic::sqrt:
        if (RetTy->isFloatTy() || RetTy->isDoubleTy())
          return 16;
        break;
      case Intrinsic::fma:
      case Intrinsic::fmuladd:
        if (RetTy->isFloatTy() || RetTy->isDoubleTy())
          return 1;
        break;
      case Intrinsic::bswap:
      case Intrinsic::ctpop:
        if (RetTy->isIntegerTy(64))
          return 1;
        break;
      case Intrinsic::fshl:
      case Intrinsic::fshr:
        // Hardware shrp only supports a 6-bit immediate shift count on i64.
        if (RetTy->isIntegerTy(64) && ICA.getArgs().size() >= 3 &&
            isa<ConstantInt>(ICA.getArgs()[2]))
          return 1;
        break;
      default:
        break;
      }
    }
    return BaseT::getIntrinsicInstrCost(ICA, CostKind);
  }
};

} // end namespace llvm

#endif // LLVM_LIB_TARGET_IA64_IA64TARGETTRANSFORMINFO_H
