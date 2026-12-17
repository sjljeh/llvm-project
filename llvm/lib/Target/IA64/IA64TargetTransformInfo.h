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

#include "IA64.h"
#include "IA64Subtarget.h"
#include "IA64TargetMachine.h"
#include "llvm/Analysis/LoopInfo.h"
#include "llvm/Analysis/ScalarEvolution.h"
#include "llvm/CodeGen/BasicTTIImpl.h"
#include "llvm/IR/Constants.h"
#include "llvm/IR/Instructions.h"
#include "llvm/IR/IntrinsicInst.h"
#include "llvm/IR/IntrinsicsIA64.h"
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
  // Relative lookup tables hold 32-bit symbol differences, which IA-64 COFF
  // cannot relocate (the object writer rejects them).
  bool shouldBuildRelLookupTables() const override {
    if (getTLI()->getTargetMachine().getTargetTriple().isOSBinFormatCOFF())
      return false;
    return BasicTTIImplBase<IA64TTIImpl>::shouldBuildRelLookupTables();
  }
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

  bool isHardwareLoopProfitable(Loop *L, ScalarEvolution &SE,
                                AssumptionCache &AC,
                                TargetLibraryInfo *LibInfo,
                                HardwareLoopInfo &HWLoopInfo) const override {
    if (OptLevel == CodeGenOptLevel::None || !isIA64HardwareLoopsEnabled())
      return false;

    const Function *F = L->getHeader()->getParent();
    if (F->hasOptNone())
      return false;

    // IA-64 has a single architectural loop count register (ar.lc); only
    // convert innermost loops.
    if (!L->isInnermost())
      return false;

    // Skip tiny statically-known loops (<= 2 iterations) where ar.lc setup
    // and callee-saved prologue/epilogue preservation outweigh branch savings.
    unsigned SmallTC = SE.getSmallConstantTripCount(L);
    if (SmallTC != 0 && SmallTC <= 2)
      return false;

    // Require a single loop latch whose conditional backedge is the exiting
    // block selected by HardwareLoopInfo::isHardwareLoopCandidate() so
    // br.cloop always closes the backedge rather than introducing an extra
    // taken branch in the middle of the loop.
    BasicBlock *Latch = L->getLoopLatch();
    if (!Latch)
      return false;
    const auto *LatchBr = dyn_cast<CondBrInst>(Latch->getTerminator());
    if (!LatchBr || (LatchBr->getSuccessor(0) != L->getHeader() &&
                     LatchBr->getSuccessor(1) != L->getHeader()))
      return false;

    SmallVector<BasicBlock *, 4> ExitingBlocks;
    L->getExitingBlocks(ExitingBlocks);
    const SCEV *SelectedEC = nullptr;
    bool LatchSelected = false;
    for (BasicBlock *BB : ExitingBlocks) {
      const SCEV *EC = SE.getExitCount(L, BB);
      if (isa<SCEVCouldNotCompute>(EC))
        continue;
      if (const auto *ConstEC = dyn_cast<SCEVConstant>(EC)) {
        if (ConstEC->getValue()->isZero())
          continue;
      } else if (!SE.isLoopInvariant(EC, L)) {
        continue;
      }
      if (SE.getTypeSizeInBits(EC->getType()) > 64)
        continue;
      if (!isa<CondBrInst>(BB->getTerminator()))
        continue;
      LatchSelected = (BB == Latch);
      SelectedEC = EC;
      break;
    }
    if (!LatchSelected || !SelectedEC)
      return false;

    // Also skip tiny statically-known multi-exit loops (BTC <= 1 -> <= 2
    // iterations), which getSmallConstantTripCount() does not report.
    if (const auto *ConstEC = dyn_cast<SCEVConstant>(SelectedEC)) {
      if (ConstEC->getAPInt().ule(1))
        return false;
    }

    // Bound preheader SCEV expansion cost: IA-64's `mov.i ar.lc` already
    // incurs a 1-cycle RAW latency before `br.cloop` and callee-saved `ar.lc`
    // preservation in prologue/epilogue. Expanding complex trip counts with
    // min/max guards (`umax`/`umin`), non-power-of-two divisions, or deep
    // arithmetic chains (common on strided/unrolled pointer loops that must
    // still update the pointer inside the loop) adds 5-7 serial stop groups
    // to the preheader and regresses both code size and outer-loop latency.
    constexpr unsigned kExpensive = 100;
    auto computeSCEVSetupCost = [&](auto &Self, const SCEV *S,
                                    unsigned Depth) -> unsigned {
      if (!S || Depth > 6)
        return kExpensive;
      switch (S->getSCEVType()) {
      case scConstant:
      case scUnknown:
        return 0;
      case scTruncate:
      case scZeroExtend:
      case scSignExtend:
      case scPtrToAddr:
        return Self(Self, cast<SCEVCastExpr>(S)->getOperand(), Depth + 1);
      case scMulExpr: {
        const auto *Mul = cast<SCEVMulExpr>(S);
        if (Mul->getNumOperands() == 2) {
          if (const auto *C = dyn_cast<SCEVConstant>(Mul->getOperand(0))) {
            if (C->getAPInt().isAllOnes())
              return Self(Self, Mul->getOperand(1), Depth + 1);
          }
        }
        return kExpensive;
      }
      case scAddExpr: {
        const auto *Add = cast<SCEVAddExpr>(S);
        unsigned Cost = 0;
        unsigned NonConst = 0;
        for (const SCEV *Op : Add->operands()) {
          if (isa<SCEVConstant>(Op))
            continue;
          ++NonConst;
          if (NonConst > 2)
            return kExpensive;
          unsigned Sub = Self(Self, Op, Depth + 1);
          if (Sub >= kExpensive)
            return kExpensive;
          Cost += Sub;
        }
        return Cost + (NonConst > 1 ? 1U : 0U);
      }
      case scUDivExpr: {
        const auto *Div = cast<SCEVUDivExpr>(S);
        const auto *C = dyn_cast<SCEVConstant>(Div->getRHS());
        if (!C || !C->getAPInt().isPowerOf2())
          return kExpensive;
        unsigned Sub = Self(Self, Div->getLHS(), Depth + 1);
        return Sub >= kExpensive ? kExpensive : Sub + 1U;
      }
      default:
        // Reject umax/umin/smax/smin, AddRec, vscale, and unknown SCEVs.
        return kExpensive;
      }
    };
    if (computeSCEVSetupCost(computeSCEVSetupCost, SelectedEC, 0) > 1)
      return false;

    // Reject loops containing EH transfers, inline assembly, manual register
    // intrinsics, returns_twice calls (setjmp), or existing hardware-loop
    // intrinsics. Regular CallInsts are safe because ar.lc is callee-saved
    // across calls in both Windows IA-64 and ELF64 IA-64 ABIs.
    for (const BasicBlock *BB : L->blocks()) {
      if (BB->isEHPad())
        return false;
      for (const Instruction &I : *BB) {
        if (isa<InvokeInst>(&I) || isa<CallBrInst>(&I) ||
            isa<CatchSwitchInst>(&I))
          return false;
        if (const auto *CB = dyn_cast<CallBase>(&I)) {
          if (CB->isInlineAsm() || CB->hasFnAttr(Attribute::ReturnsTwice))
            return false;
          if (const auto *II = dyn_cast<IntrinsicInst>(CB)) {
            switch (II->getIntrinsicID()) {
            case Intrinsic::set_loop_iterations:
            case Intrinsic::test_set_loop_iterations:
            case Intrinsic::start_loop_iterations:
            case Intrinsic::test_start_loop_iterations:
            case Intrinsic::loop_decrement:
            case Intrinsic::loop_decrement_reg:
            case Intrinsic::ia64_getreg:
            case Intrinsic::ia64_setreg:
              return false;
            default:
              break;
            }
          }
        }
      }
    }

    LLVMContext &Ctx = L->getHeader()->getContext();
    HWLoopInfo.CountType = Type::getInt64Ty(Ctx);
    HWLoopInfo.LoopDecrement = ConstantInt::get(HWLoopInfo.CountType, 1);
    HWLoopInfo.IsNestingLegal = false;
    HWLoopInfo.CounterInReg = false;
    HWLoopInfo.PerformEntryTest = false;
    return true;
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
