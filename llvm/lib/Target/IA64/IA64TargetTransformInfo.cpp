//===-- IA64TargetTransformInfo.cpp - IA-64 Specific TTI ------------------===//
//
// Part of the LLVM Project, under the Apache License v2.0 with LLVM Exceptions.
// See https://llvm.org/LICENSE.txt for license information.
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
//
//===----------------------------------------------------------------------===//
//
// Implements Intel Itanium (IA-64) TargetTransformInfo cost model and loop
// optimization preferences.
//
//===----------------------------------------------------------------------===//

#include "IA64TargetTransformInfo.h"
#include "IA64.h"
#include "llvm/Analysis/LoopInfo.h"
#include "llvm/Analysis/ScalarEvolution.h"
#include "llvm/Analysis/ScalarEvolutionExpressions.h"
#include "llvm/IR/Constants.h"
#include "llvm/IR/InstrTypes.h"
#include "llvm/IR/Instructions.h"
#include "llvm/IR/IntrinsicInst.h"
#include "llvm/Support/Casting.h"
#include "llvm/Support/MathExtras.h"
#include <algorithm>
#include <tuple>

#define DEBUG_TYPE "ia64tti"

using namespace llvm;

static bool hasNonTrivialStaticAlloca(const Function &Fn,
                                      const DataLayout &DL) {
  if (Fn.isDeclaration())
    return false;
  for (const Instruction &I : Fn.getEntryBlock()) {
    const auto *AI = dyn_cast<AllocaInst>(&I);
    if (!AI || !AI->isStaticAlloca())
      continue;
    if (std::optional<TypeSize> Sz = AI->getAllocationSize(DL)) {
      if (!Sz->isScalable() && Sz->getFixedValue() > 16)
        return true;
    }
  }
  return false;
}

static bool hasNonConstIntDivRem(const Function &Fn, const CallBase *Call) {
  if (Fn.isDeclaration())
    return false;
  for (const BasicBlock &BB : Fn) {
    for (const Instruction &I : BB) {
      unsigned Opc = I.getOpcode();
      if (Opc != Instruction::SDiv && Opc != Instruction::UDiv &&
          Opc != Instruction::SRem && Opc != Instruction::URem)
        continue;
      Type *Ty = I.getType();
      if (!Ty->isIntegerTy() || Ty->getIntegerBitWidth() > 64)
        continue;
      const Value *Divisor = I.getOperand(1);
      if (isa<ConstantInt>(Divisor))
        continue;
      const Value *BaseDiv = Divisor;
      if (const auto *Cast = dyn_cast<CastInst>(BaseDiv)) {
        if (isa<ZExtInst>(Cast) || isa<SExtInst>(Cast) || isa<TruncInst>(Cast))
          BaseDiv = Cast->getOperand(0);
      }
      if (Call) {
        if (const auto *Arg = dyn_cast<Argument>(BaseDiv)) {
          unsigned ArgNo = Arg->getArgNo();
          if (ArgNo < Call->arg_size() &&
              isa<ConstantInt>(Call->getArgOperand(ArgNo)))
            continue;
        }
      }
      return true;
    }
  }
  return false;
}

/// Bounded instruction count up to \p Cap (avoiding full O(|Fn|) walks on
/// large functions during repeated InlineCost queries).
static unsigned countInstsCapped(const Function &Fn, unsigned Cap) {
  unsigned Count = 0;
  for (const BasicBlock &BB : Fn) {
    for (const Instruction &I : BB) {
      if (isa<DbgInfoIntrinsic>(&I))
        continue;
      if (++Count > Cap)
        return Count;
    }
  }
  return Count;
}

static bool hasFDivOrFSqrt(const Function &Fn) {
  if (Fn.isDeclaration())
    return false;
  for (const BasicBlock &BB : Fn) {
    for (const Instruction &I : BB) {
      Type *ScalarTy = I.getType()->getScalarType();
      if (I.getOpcode() == Instruction::FDiv &&
          (ScalarTy->isFloatTy() || ScalarTy->isDoubleTy()))
        return true;
      if (const auto *II = dyn_cast<IntrinsicInst>(&I)) {
        if (II->getIntrinsicID() == Intrinsic::sqrt &&
            (ScalarTy->isFloatTy() || ScalarTy->isDoubleTy()))
          return true;
      }
    }
  }
  return false;
}

static bool hasNonIntrinsicCall(const Function &Fn) {
  if (Fn.isDeclaration())
    return false;
  for (const BasicBlock &BB : Fn) {
    for (const Instruction &I : BB) {
      if (const auto *CB = dyn_cast<CallBase>(&I)) {
        if (!isa<IntrinsicInst>(CB))
          return true;
      }
    }
  }
  return false;
}

unsigned IA64TTIImpl::getInlineCallPenalty(const Function *F,
                                           const CallBase &Call,
                                           unsigned DefaultCallPenalty) const {
  if (!F)
    return DefaultCallPenalty;

  unsigned CallerInsts = countInstsCapped(*F, 351U);

  // When pricing a nested call inside a callee being analyzed for inlining
  // into Caller F (F != Call.getCaller()), raise the penalty if Caller F is
  // already large (to avoid inflating IA-64's RSE stacked frame), if the
  // callee brings a non-trivial static stack alloca (> 16 bytes) into a
  // zero-alloca caller (forcing a stack frame & stack-protector overhead), if
  // the callee contains an inline non-constant divide/sqrt expansion, or if
  // a non-trivial call-containing callee would bloat callers despite cheap
  // IA-64 hardware RSE direct calls.
  if (F != Call.getCaller()) {
    unsigned Penalty = DefaultCallPenalty;
    if (CallerInsts > 350)
      Penalty += 75;
    else if (CallerInsts > 200)
      Penalty += 40;
    const Function *Callee = Call.getCaller();
    if (Callee && !Callee->hasFnAttribute(Attribute::AlwaysInline)) {
      if (hasNonTrivialStaticAlloca(*Callee, DL) &&
          !hasNonTrivialStaticAlloca(*F, DL))
        Penalty += 100;
      if (hasNonConstIntDivRem(*Callee, nullptr))
        Penalty += 120;
      if (hasFDivOrFSqrt(*Callee))
        Penalty += 100;
      bool IsSingleCallerStatic =
          Callee->hasLocalLinkage() && Callee->hasOneLiveUse();
      if (!IsSingleCallerStatic && !isa<IntrinsicInst>(&Call) &&
          (Callee->size() > 1 || countInstsCapped(*Callee, 21U) > 20) &&
          (!Callee->hasLocalLinkage() || CallerInsts > 60))
        Penalty += 120;
    }
    return Penalty;
  }

  // When pricing the candidate callsite itself (F == Call.getCaller()), IA-64's
  // hardware RSE makes direct calls cheap; eliminate call-elimination savings
  // when inlining a callee with a >16-byte static stack alloca into a caller
  // with none, a callee containing an inline Newton-Raphson divide/sqrt
  // expansion, or a non-trivial multi-BB/non-leaf callee whose out-of-line
  // copy cannot be eliminated or would inflate a non-trivial caller.
  if (const Function *Callee = Call.getCalledFunction();
      Callee && !Callee->isDeclaration() &&
      !Call.hasFnAttr(Attribute::AlwaysInline) &&
      !Callee->hasFnAttribute(Attribute::AlwaysInline)) {
    if (hasNonTrivialStaticAlloca(*Callee, DL) &&
        !hasNonTrivialStaticAlloca(*F, DL))
      return 0U;
    if (hasNonConstIntDivRem(*Callee, &Call))
      return 0U;
    if (hasFDivOrFSqrt(*Callee))
      return 0U;
    bool IsSingleCallerStatic =
        Callee->hasLocalLinkage() && Callee->hasOneLiveUse();
    if (!IsSingleCallerStatic && hasNonIntrinsicCall(*Callee) &&
        (Callee->size() > 1 || countInstsCapped(*Callee, 21U) > 20) &&
        (!Callee->hasLocalLinkage() || CallerInsts > 60))
      return 0U;
    if (CallerInsts > 180 && countInstsCapped(*Callee, 41U) > 40)
      return std::min(DefaultCallPenalty, 5U);
  }
  return DefaultCallPenalty;
}

bool IA64TTIImpl::isLSRCostLess(const TTI::LSRCost &C1,
                                const TTI::LSRCost &C2) const {
  // IA-64 memory instructions only support register-indirect [r3] with free
  // post-increment (no base+disp or base+scale*idx). Fold ScaleCost into
  // effective per-iteration instruction count and prioritize Insns over
  // NumRegs so each streaming access receives its own post-increment base
  // register across IA-64's 128 GRs.
  unsigned EffInsns1 = C1.Insns + C1.ScaleCost;
  unsigned EffInsns2 = C2.Insns + C2.ScaleCost;

  return std::tie(EffInsns1, C1.NumIVMuls, C1.AddRecCost, C1.NumBaseAdds,
                  C1.ImmCost, C1.SetupCost, C1.NumRegs) <
         std::tie(EffInsns2, C2.NumIVMuls, C2.AddRecCost, C2.NumBaseAdds,
                  C2.ImmCost, C2.SetupCost, C2.NumRegs);
}

void IA64TTIImpl::getUnrollingPreferences(
    Loop *L, ScalarEvolution &SE, TTI::UnrollingPreferences &UP,
    OptimizationRemarkEmitter *ORE) const {
  BaseT::getUnrollingPreferences(L, SE, UP, ORE);

  if (OptLevel == CodeGenOptLevel::None)
    return;

  const Function *F = L->getHeader()->getParent();
  if (F->hasOptSize() || F->hasMinSize())
    return;

  bool HasCall = false;
  bool HasFP = false;
  bool HasIntDiv = false;
  bool HasFDivOrFSqrt = false;
  bool HasVolatileFP = false;
  unsigned InstCount = 0;
  for (const BasicBlock *BB : L->blocks()) {
    for (const Instruction &I : *BB) {
      if (isa<DbgInfoIntrinsic>(&I) || I.isLifetimeStartOrEnd())
        continue;
      ++InstCount;
      if (const auto *CB = dyn_cast<CallBase>(&I)) {
        if (const auto *II = dyn_cast<IntrinsicInst>(CB)) {
          Type *ScalarTy = II->getType()->getScalarType();
          if (II->getIntrinsicID() == Intrinsic::sqrt &&
              (ScalarTy->isFloatTy() || ScalarTy->isDoubleTy())) {
            HasFP = true;
            HasFDivOrFSqrt = true;
          } else if (II->getType()->isFPOrFPVectorTy()) {
            HasFP = true;
          }
        } else {
          HasCall = true;
        }
      } else if (const auto *LI = dyn_cast<LoadInst>(&I)) {
        if (LI->getType()->isFPOrFPVectorTy()) {
          HasFP = true;
          if (LI->isVolatile())
            HasVolatileFP = true;
        }
      } else if (const auto *SI = dyn_cast<StoreInst>(&I)) {
        if (SI->getValueOperand()->getType()->isFPOrFPVectorTy()) {
          HasFP = true;
          if (SI->isVolatile())
            HasVolatileFP = true;
        }
      } else if (I.getType()->isFPOrFPVectorTy()) {
        HasFP = true;
        if (I.getOpcode() == Instruction::FDiv)
          HasFDivOrFSqrt = true;
      } else {
        unsigned Opc = I.getOpcode();
        if ((Opc == Instruction::SDiv || Opc == Instruction::UDiv ||
             Opc == Instruction::SRem || Opc == Instruction::URem) &&
            !isa<ConstantInt>(I.getOperand(1)))
          HasIntDiv = true;
      }
    }
  }

  // Cap full unrolling so byte/word fill and FP loops stay compact kernels
  // instead of exploding stacked GR/FR demand and I-cache footprint.
  UP.Threshold = HasFP ? 80 : 48;
  UP.FullUnrollMaxCount = 8;

  // Never duplicate multi-bundle inline Newton-Raphson divisions/sqrts or
  // ordered volatile FP accesses via partial or runtime unrolling.
  if (HasIntDiv || HasFDivOrFSqrt || HasVolatileFP) {
    UP.Runtime = false;
    UP.Partial = false;
    UP.UnrollRemainder = false;
    UP.MaxCount = 1;
    return;
  }

  // In-order 6/12-wide EPIC cores rely on unrolling + multi-accumulator
  // reduction splitting to hide 4/6-cycle FMAC recurrences and fill 2-4
  // bundles per cycle, while capping unroll counts conservatively so stacked
  // GR usage stays within the RSE sweet spot.
  UP.Partial = true;
  UP.UnrollRemainder = true;
  UP.UnrollAndJam = true;
  UP.UnrollAndJamInnerLoopThreshold = 60;
  UP.AddAdditionalAccumulators = true;
  UP.BEInsns = 2;

  if (HasCall) {
    UP.Runtime = false;
    UP.PartialThreshold = 60;
    UP.MaxCount = 2;
    return;
  }

  bool IsCompactSingleBB = L->isInnermost() && L->getNumBlocks() == 1 &&
                           InstCount <= (HasFP ? 24U : 20U);
  // Coordinate unrolling with Swing Modulo Scheduling (MachinePipeliner):
  // avoid runtime-unrolling compact single-BB counted loops so SWP and
  // br.cloop form tight kernels without remainder bloat.
  bool SwpCandidate =
      isIA64PipelinerEnabled() && OptLevel >= CodeGenOptLevel::Default &&
      IsCompactSingleBB && SE.hasLoopInvariantBackedgeTakenCount(L);

  if (!IsCompactSingleBB) {
    // Avoid runtime unrolling and remainder bloat on multi-BB or large loops
    // where branch-heavy bodies gain little ILP from 4x duplication.
    UP.Runtime = false;
    UP.UnrollRemainder = false;
    UP.PartialThreshold = 60;
    UP.MaxCount = 2;
    return;
  }

  UP.Runtime = true;
  UP.DefaultUnrollRuntimeCount = 4;
  UP.PartialThreshold = ST->isPoulson() ? 160 : 120;
  if (SwpCandidate) {
    UP.Runtime = false;
    UP.UnrollRemainder = false;
    UP.MaxCount = 2;
  } else if (IsCompactSingleBB && !HasFP) {
    UP.DefaultUnrollRuntimeCount = 2;
    UP.MaxCount = 4;
    UP.UnrollRemainder = false;
  } else {
    UP.MaxCount = 4;
  }
}

static bool isInlineIA64Intrinsic(const IntrinsicInst &II) {
  switch (II.getIntrinsicID()) {
  case Intrinsic::lifetime_start:
  case Intrinsic::lifetime_end:
  case Intrinsic::dbg_declare:
  case Intrinsic::dbg_value:
  case Intrinsic::dbg_label:
  case Intrinsic::assume:
  case Intrinsic::expect:
  case Intrinsic::expect_with_probability:
  case Intrinsic::prefetch:
  case Intrinsic::bswap:
  case Intrinsic::ctpop:
  case Intrinsic::ctlz:
  case Intrinsic::cttz:
  case Intrinsic::fshl:
  case Intrinsic::fshr:
  case Intrinsic::abs:
  case Intrinsic::smin:
  case Intrinsic::smax:
  case Intrinsic::umin:
  case Intrinsic::umax:
  case Intrinsic::fma:
  case Intrinsic::fmuladd:
  case Intrinsic::fabs:
  case Intrinsic::copysign:
  case Intrinsic::minnum:
  case Intrinsic::maxnum:
  case Intrinsic::minimum:
  case Intrinsic::maximum:
    return true;
  case Intrinsic::sqrt:
    return II.getType()->isFloatTy() || II.getType()->isDoubleTy();
  default:
    return false;
  }
}

bool IA64TTIImpl::isHardwareLoopProfitable(
    Loop *L, ScalarEvolution &SE, AssumptionCache &AC,
    TargetLibraryInfo *LibInfo, HardwareLoopInfo &HWLoopInfo) const {
  if (OptLevel == CodeGenOptLevel::None)
    return false;

  // IA-64 has a single hardware loop count register (ar.lc); only convert
  // innermost loops without nesting.
  if (!L->isInnermost())
    return false;

  if (!SE.hasLoopInvariantBackedgeTakenCount(L))
    return false;

  const SCEV *BackedgeTakenCount = SE.getBackedgeTakenCount(L);
  if (isa<SCEVCouldNotCompute>(BackedgeTakenCount))
    return false;

  // Trip count = BackedgeTakenCount + 1 must fit in 64 bits without wrapping
  // constant UINT64_MAX -> 0 (HardwareLoopsPass checks runtime entry guards).
  unsigned BETCBits = SE.getTypeSizeInBits(BackedgeTakenCount->getType());
  if (BETCBits > 64)
    return false;
  if (const auto *C = dyn_cast<SCEVConstant>(BackedgeTakenCount)) {
    if (BETCBits == 64 && C->getAPInt().isAllOnes())
      return false;
  }

  // Skip degenerate 1-iteration loops where ar.lc callee-save overhead outweighs
  // br.cloop savings.
  unsigned ConstTC = SE.getSmallConstantTripCount(L);
  if (ConstTC == 1)
    return false;

  unsigned InstCount = 0;
  for (const BasicBlock *BB : L->getBlocks()) {
    for (const Instruction &I : *BB) {
      if (I.isLifetimeStartOrEnd())
        continue;
      if (++InstCount > 2048)
        return false;

      if (isa<InvokeInst>(&I) || isa<CatchSwitchInst>(&I) ||
          isa<CatchPadInst>(&I) || isa<CleanupPadInst>(&I) ||
          isa<ResumeInst>(&I) || isa<LandingPadInst>(&I) ||
          isa<IndirectBrInst>(&I) || isa<CallBrInst>(&I))
        return false;

      if (const auto *AI = dyn_cast<AllocaInst>(&I)) {
        if (!AI->isStaticAlloca())
          return false;
        continue;
      }

      if (const auto *CB = dyn_cast<CallBase>(&I)) {
        if (CB->isInlineAsm())
          return false;
        const auto *II = dyn_cast<IntrinsicInst>(CB);
        if (!II)
          return false;
        switch (II->getIntrinsicID()) {
        case Intrinsic::set_loop_iterations:
        case Intrinsic::test_set_loop_iterations:
        case Intrinsic::start_loop_iterations:
        case Intrinsic::test_start_loop_iterations:
        case Intrinsic::loop_decrement:
        case Intrinsic::loop_decrement_reg:
          return false;
        default:
          if (!isInlineIA64Intrinsic(*II))
            return false;
          break;
        }
        continue;
      }

      // Reject operations lowered to runtime libcalls (frem, f80 fdiv,
      // >64-bit integer div/rem). Note i64 sdiv/udiv and f32/f64 fdiv are
      // inlined via frcpa Newton-Raphson on IA-64, but avoid converting
      // division-heavy loops where ar.lc offers negligible benefit over NR.
      unsigned Opc = I.getOpcode();
      if (Opc == Instruction::FRem)
        return false;
      if (Opc == Instruction::FDiv &&
          (!I.getType()->isFloatTy() && !I.getType()->isDoubleTy()))
        return false;
      if ((Opc == Instruction::SDiv || Opc == Instruction::UDiv ||
           Opc == Instruction::SRem || Opc == Instruction::URem) &&
          I.getType()->getScalarSizeInBits() > 64)
        return false;
    }
  }

  LLVMContext &C = L->getHeader()->getContext();
  HWLoopInfo.CounterInReg = false;
  HWLoopInfo.IsNestingLegal = false;
  // Keep entry guards outside the preheader so `mov ar.lc = N - 1` executes
  // only when the loop actually runs (>= 1 iteration) and never underflows.
  HWLoopInfo.PerformEntryTest = false;
  HWLoopInfo.CountType = Type::getInt64Ty(C);
  HWLoopInfo.LoopDecrement = ConstantInt::get(HWLoopInfo.CountType, 1);
  return true;
}

InstructionCost IA64TTIImpl::getIntImmCost(const APInt &Imm, Type *Ty,
                                           TTI::TargetCostKind CostKind) const {
  assert(Ty->isIntegerTy() && "Expected integer type in getIntImmCost");
  if (Imm.isZero())
    return TTI::TCC_Free; // Hardwired r0.
  if (Imm.getBitWidth() <= 64) {
    if (Imm.isSignedIntN(14))
      return 1; // adds r = imm14, r0 (1 A-slot).
    if (Imm.isSignedIntN(22))
      return 1; // addl r = imm22, r0 (1 A-slot).
    // Check if the constant fits in a single-slot dep.z imm8, pos6, len6.
    uint64_t U = Imm.getZExtValue();
    unsigned Pos = llvm::countr_zero(U);
    uint64_t Shifted = U >> Pos;
    if (Shifted <= 127 || isMask_64(Shifted) ||
        isInt<8>(static_cast<int64_t>(SignExtend64(Shifted, 64 - Pos))))
      return 1;
    return 2; // movl occupies 2 slots (L+X) in an MLX bundle.
  }
  return BaseT::getIntImmCost(Imm, Ty, CostKind);
}

InstructionCost
IA64TTIImpl::getIntImmCostInst(unsigned Opcode, unsigned Idx, const APInt &Imm,
                               Type *Ty, TTI::TargetCostKind CostKind,
                               Instruction *Inst) const {
  if (!Ty->isIntegerTy() || Imm.getBitWidth() > 64)
    return BaseT::getIntImmCostInst(Opcode, Idx, Imm, Ty, CostKind, Inst);

  if (Imm.isZero())
    return TTI::TCC_Free;

  switch (Opcode) {
  case Instruction::Add:
    if (Imm.isSignedIntN(14))
      return TTI::TCC_Free; // adds r = imm14, r3
    break;
  case Instruction::Sub:
    if (Idx == 0 && Imm.isSignedIntN(8))
      return TTI::TCC_Free; // sub r = imm8, r3
    if (Idx == 1 && !Imm.isMinSignedValue() && (-Imm).isSignedIntN(14))
      return TTI::TCC_Free; // adds r = -imm14, r3
    break;
  case Instruction::And:
    if (Imm.isSignedIntN(8) || Imm.isMask())
      return TTI::TCC_Free; // and imm8 / zxt / extr.u
    break;
  case Instruction::Or:
  case Instruction::Xor:
    if (Imm.isSignedIntN(8))
      return TTI::TCC_Free; // or/xor imm8
    break;
  case Instruction::ICmp:
    if (Imm.isSignedIntN(8))
      return TTI::TCC_Free; // cmp/cmp4 imm8, r3
    break;
  case Instruction::Shl:
  case Instruction::LShr:
  case Instruction::AShr:
    if (Idx == 1)
      return TTI::TCC_Free; // dep.z / extr.u / extr
    break;
  case Instruction::GetElementPtr:
    if (Imm.isSignedIntN(14))
      return TTI::TCC_Free; // post-inc simm9 or adds imm14
    break;
  default:
    break;
  }

  return getIntImmCost(Imm, Ty, CostKind);
}

InstructionCost IA64TTIImpl::getArithmeticInstrCost(
    unsigned Opcode, Type *Ty, TTI::TargetCostKind CostKind,
    TTI::OperandValueInfo Opd1Info, TTI::OperandValueInfo Opd2Info,
    ArrayRef<const Value *> Args, const Instruction *CtxI,
    const TargetLibraryInfo *TLibInfo, ArrayRef<const Value *> Scalars) const {
  if (Ty->isVectorTy())
    return BaseT::getArithmeticInstrCost(Opcode, Ty, CostKind, Opd1Info,
                                         Opd2Info, Args, CtxI, TLibInfo,
                                         Scalars);

  const bool IsLatency = (CostKind == TTI::TCK_Latency);
  const unsigned FmaLat = ST->isPoulson() ? 6 : 4;

  switch (Opcode) {
  case Instruction::FMul: {
    // FMul feeding FAdd/FSub contracts into a single hardware fma/fms/fnma at
    // zero extra cost when contraction is permitted.
    if (CtxI && CtxI->getOpcode() == Instruction::FMul && CtxI->hasOneUse()) {
      if (const auto *UserBO = dyn_cast<BinaryOperator>(CtxI->user_back())) {
        unsigned UserOpc = UserBO->getOpcode();
        if ((UserOpc == Instruction::FAdd || UserOpc == Instruction::FSub) &&
            (CtxI->hasAllowContract() || UserBO->hasAllowContract()))
          return TTI::TCC_Free;
      }
    }
    return IsLatency ? FmaLat : 1;
  }
  case Instruction::FAdd:
  case Instruction::FSub:
    return IsLatency ? FmaLat : 1;
  case Instruction::FDiv:
    if (Ty->isFloatTy())
      return (CostKind == TTI::TCK_CodeSize ||
              CostKind == TTI::TCK_SizeAndLatency)
                 ? 32
                 : 24;
    if (Ty->isDoubleTy())
      return (CostKind == TTI::TCK_CodeSize ||
              CostKind == TTI::TCK_SizeAndLatency)
                 ? 44
                 : 32;
    break;
  case Instruction::Shl:
    // Shl by 1..4 feeding Add folds directly into 1-cycle shladd.
    if (CtxI && CtxI->getOpcode() == Instruction::Shl && CtxI->hasOneUse()) {
      if (const auto *CI = dyn_cast<ConstantInt>(CtxI->getOperand(1))) {
        if (CI->getValue().uge(1) && CI->getValue().ule(4)) {
          if (const auto *UserBO = dyn_cast<BinaryOperator>(CtxI->user_back());
              UserBO && UserBO->getOpcode() == Instruction::Add)
            return TTI::TCC_Free;
        }
      }
    }
    return 1;
  case Instruction::Add:
  case Instruction::Sub:
  case Instruction::And:
  case Instruction::Or:
  case Instruction::Xor:
  case Instruction::LShr:
  case Instruction::AShr:
    if (Ty->isIntegerTy() && Ty->getIntegerBitWidth() <= 64)
      return 1;
    break;
  case Instruction::Mul:
    if (Ty->isIntegerTy() && Ty->getIntegerBitWidth() <= 64) {
      if (Opd2Info.isConstant())
        return 2; // Constant multiplies typically synthesize to 1-3 shladd ops.
      if (ST->hasPoulson() && Ty->getIntegerBitWidth() <= 32)
        return IsLatency ? 4 : 2; // Poulson 4-cycle integer mpy4.
      return IsLatency ? 15 : 6;  // setf.sig + xma.l + getf.sig round-trip.
    }
    break;
  case Instruction::SDiv:
  case Instruction::UDiv:
    if (Ty->isIntegerTy() && Ty->getIntegerBitWidth() <= 64) {
      if (Opcode == Instruction::UDiv && Opd2Info.isConstant() &&
          Opd2Info.isPowerOf2())
        return 1;
      bool IsConstRHS = Opd2Info.isConstant() ||
                        (CtxI && CtxI->getNumOperands() >= 2 &&
                         isa<ConstantInt>(CtxI->getOperand(1)));
      if (!IsConstRHS && (CostKind == TTI::TCK_CodeSize ||
                          CostKind == TTI::TCK_SizeAndLatency))
        return Ty->getIntegerBitWidth() <= 32 ? 48 : 72;
      // High cost reflects inline frcpa.s1 Newton-Raphson sequence (~35 cyc)
      // so middle-end aggressively strength-reduces divides.
      return 35;
    }
    break;
  case Instruction::SRem:
  case Instruction::URem:
    if (Ty->isIntegerTy() && Ty->getIntegerBitWidth() <= 64) {
      if (Opcode == Instruction::URem && Opd2Info.isConstant() &&
          Opd2Info.isPowerOf2())
        return 1;
      bool IsConstRHS = Opd2Info.isConstant() ||
                        (CtxI && CtxI->getNumOperands() >= 2 &&
                         isa<ConstantInt>(CtxI->getOperand(1)));
      if (!IsConstRHS && (CostKind == TTI::TCK_CodeSize ||
                          CostKind == TTI::TCK_SizeAndLatency))
        return Ty->getIntegerBitWidth() <= 32 ? 54 : 80;
      return 38;
    }
    break;
  default:
    break;
  }

  return BaseT::getArithmeticInstrCost(Opcode, Ty, CostKind, Opd1Info, Opd2Info,
                                       Args, CtxI, TLibInfo, Scalars);
}

InstructionCost IA64TTIImpl::getIntrinsicInstrCost(
    const IntrinsicCostAttributes &ICA, TTI::TargetCostKind CostKind) const {
  if (ICA.getID() == Intrinsic::sqrt && !ICA.getReturnType()->isVectorTy()) {
    // Inline frsqrta + Newton-Raphson sqrt expansion (~14 ops f32, ~17 ops f64).
    if (ICA.getReturnType()->isFloatTy())
      return (CostKind == TTI::TCK_Latency) ? 28 : 14;
    if (ICA.getReturnType()->isDoubleTy())
      return (CostKind == TTI::TCK_Latency) ? 36 : 17;
  }
  return BaseT::getIntrinsicInstrCost(ICA, CostKind);
}

InstructionCost IA64TTIImpl::getCmpSelInstrCost(
    unsigned Opcode, Type *ValTy, Type *CondTy, CmpInst::Predicate VecPred,
    TTI::TargetCostKind CostKind, TTI::OperandValueInfo Op1Info,
    TTI::OperandValueInfo Op2Info, const Instruction *I) const {
  // Encourage SimplifyCFG speculation / if-conversion: IA-64 compares and
  // mutex predicated selects execute in 1 cycle with zero branch penalty.
  if (!ValTy->isVectorTy() && (!CondTy || !CondTy->isVectorTy())) {
    if (Opcode == Instruction::ICmp || Opcode == Instruction::Select)
      return 1;
    if (Opcode == Instruction::FCmp)
      return (CostKind == TTI::TCK_Latency) ? (ST->isPoulson() ? 3 : 2) : 1;
  }
  return BaseT::getCmpSelInstrCost(Opcode, ValTy, CondTy, VecPred, CostKind,
                                   Op1Info, Op2Info, I);
}
