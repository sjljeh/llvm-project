//===-- IA64SIMDOpt.cpp - IA-64 Pre-ISel Packed Integer SIMD Opt ----------===//
//
// Part of the LLVM Project, under the Apache License v2.0 with LLVM Exceptions.
// See https://llvm.org/LICENSE.txt for license information.
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
//
//===----------------------------------------------------------------------===//
//
// Pre-ISel IR optimization pass for IA-64 64-bit packed integer SIMD:
//
// 1. Widening Multiply-Add Reduction Splitting (zero-shuffle pmpy2.r / pmpy2.l):
//    IA-64 pmpy2.r multiplies even 16-bit halfwords (lanes <0, 2>) of two v4i16
//    registers into v2i32, while pmpy2.l multiplies odd halfwords (lanes <1, 3>).
//    In an unordered vector add-reduction of widening 16x16->32 multiplies over
//    <4 x i32> or <8 x i32> (e.g. dot products / GEMM), lane order is invariant.
//    Splitting the <N x i32> reduction PHI into N/2 <2 x i32> PHIs grouped along
//    <0, 2> and <1, 3> eliminates all mix4.r / mix4.l lane re-interleaving inside
//    the hot loop, letting SelectionDAG emit pure:
//      ld8 x2 -> pcmp1.gt -> unpack1.l/h x4 -> pmpy2.r/l x4 -> padd4 x4.
//
// 2. Stride-8 Loop Alignment Versioning:
//    On IA-64, misaligned ld8 causes alignment faults, so align < 8 loads of
//    <8 x i8> / <4 x i16> / <2 x i32> must expand to branchless aligned-pair
//    ld8 + shift + or. When an innermost single-block loop contains stride-8
//    (or stride divisible by 8) packed 64-bit vector loads with align < 8, this
//    pass either proves static 8-byte alignment directly or versions the loop
//    behind a single preheader check `((ptrtoint(p0) | ... | ptrtoint(pk)) & 7)
//    == 0` so aligned callers execute pure post-increment `ld8 r = [p], 8`
//    while unaligned callers safely execute the unaligned fallback loop.
//
//===----------------------------------------------------------------------===//

#include "IA64.h"
#include "llvm/ADT/SmallPtrSet.h"
#include "llvm/ADT/SmallVector.h"
#include "llvm/Analysis/LoopInfo.h"
#include "llvm/Analysis/ScalarEvolution.h"
#include "llvm/Analysis/ScalarEvolutionExpressions.h"
#include "llvm/IR/Constants.h"
#include "llvm/IR/DataLayout.h"
#include "llvm/IR/Dominators.h"
#include "llvm/IR/IRBuilder.h"
#include "llvm/IR/Instructions.h"
#include "llvm/IR/IntrinsicInst.h"
#include "llvm/IR/Intrinsics.h"
#include "llvm/IR/MDBuilder.h"
#include "llvm/InitializePasses.h"
#include "llvm/Pass.h"
#include "llvm/Support/CommandLine.h"
#include "llvm/Support/Debug.h"
#include "llvm/Transforms/Utils/BasicBlockUtils.h"
#include "llvm/Transforms/Utils/Cloning.h"
#include "llvm/Transforms/Utils/Local.h"
#include "llvm/Transforms/Utils/LoopUtils.h"
#include "llvm/Transforms/Utils/ScalarEvolutionExpander.h"

using namespace llvm;

#define DEBUG_TYPE "ia64-simd-opt"

static cl::opt<bool> EnableIA64SIMDOpt(
    "ia64-simd-opt", cl::init(true), cl::Hidden,
    cl::desc("Enable IA-64 pre-ISel packed integer SIMD optimizations"));

static cl::opt<bool> EnableIA64AlignVersioning(
    "ia64-align-versioning", cl::init(true), cl::Hidden,
    cl::desc("Enable IA-64 stride-8 SIMD loop alignment versioning"));

static cl::opt<unsigned> IA64AlignVersionMaxInsts(
    "ia64-align-version-max-insts", cl::init(64), cl::Hidden,
    cl::desc("Maximum non-debug instructions in a loop body to version for "
             "IA-64 8-byte alignment"));

namespace {

static bool isPacked64IntVecTy(Type *Ty) {
  auto *VTy = dyn_cast<FixedVectorType>(Ty);
  if (!VTy || !VTy->getElementType()->isIntegerTy())
    return false;
  unsigned EltBits = VTy->getElementType()->getIntegerBitWidth();
  unsigned NumElts = VTy->getNumElements();
  return (EltBits == 8 && NumElts == 8) || (EltBits == 16 && NumElts == 4) ||
         (EltBits == 32 && NumElts == 2);
}

//===----------------------------------------------------------------------===//
// Transform 1: Zero-shuffle pmpy2.r / pmpy2.l widening multiply-add reductions
//===----------------------------------------------------------------------===//

/// Describes how a <N x i32> operand can be losslessly represented as <N x i16>
/// signed values for IA-64 pmpy2.r / pmpy2.l.
struct NarrowI16Source {
  enum Kind {
    Invalid,
    ZExtI8,     // zext <N x i8> -> <N x i16>
    SExtI8,     // sext <N x i8> -> <N x i16>
    DirectI16,  // already <N x i16> (signed)
    ConstI32,   // constant <N x i32> fitting in int16_t
  } K = Invalid;
  Value *Src = nullptr;
};

static NarrowI16Source matchSigned16Source(Value *V, unsigned NumElts) {
  if (auto *CV = dyn_cast<Constant>(V)) {
    // Check that every non-undef/poison lane fits in int16_t.
    for (unsigned I = 0; I < NumElts; ++I) {
      Constant *Elt = CV->getAggregateElement(I);
      if (!Elt)
        return {};
      if (isa<UndefValue>(Elt))
        continue;
      auto *CI = dyn_cast<ConstantInt>(Elt);
      if (!CI || !isInt<16>(CI->getSExtValue()))
        return {};
    }
    return {NarrowI16Source::ConstI32, CV};
  }
  if (auto *ZE = dyn_cast<ZExtInst>(V)) {
    auto *SrcV = dyn_cast<FixedVectorType>(ZE->getSrcTy());
    if (!SrcV || SrcV->getNumElements() != NumElts)
      return {};
    if (SrcV->getElementType()->isIntegerTy(8))
      return {NarrowI16Source::ZExtI8, ZE->getOperand(0)};
    // zext <N x i16> (zext <N x i8> x to <N x i16>) to <N x i32>
    if (SrcV->getElementType()->isIntegerTy(16)) {
      if (auto *InnerZE = dyn_cast<ZExtInst>(ZE->getOperand(0))) {
        auto *InnerV = dyn_cast<FixedVectorType>(InnerZE->getSrcTy());
        if (InnerV && InnerV->getNumElements() == NumElts &&
            InnerV->getElementType()->isIntegerTy(8))
          return {NarrowI16Source::ZExtI8, InnerZE->getOperand(0)};
      }
    }
    return {};
  }
  if (auto *SE = dyn_cast<SExtInst>(V)) {
    auto *SrcV = dyn_cast<FixedVectorType>(SE->getSrcTy());
    if (!SrcV || SrcV->getNumElements() != NumElts)
      return {};
    if (SrcV->getElementType()->isIntegerTy(8))
      return {NarrowI16Source::SExtI8, SE->getOperand(0)};
    if (SrcV->getElementType()->isIntegerTy(16)) {
      // Unwrap trivial i8 -> i16 -> i32 extensions so DAG combine sees v8i8 -> v8i16.
      if (auto *InnerZE = dyn_cast<ZExtInst>(SE->getOperand(0))) {
        auto *InnerV = dyn_cast<FixedVectorType>(InnerZE->getSrcTy());
        if (InnerV && InnerV->getNumElements() == NumElts &&
            InnerV->getElementType()->isIntegerTy(8))
          return {NarrowI16Source::ZExtI8, InnerZE->getOperand(0)};
      }
      if (auto *InnerSE = dyn_cast<SExtInst>(SE->getOperand(0))) {
        auto *InnerV = dyn_cast<FixedVectorType>(InnerSE->getSrcTy());
        if (InnerV && InnerV->getNumElements() == NumElts &&
            InnerV->getElementType()->isIntegerTy(8))
          return {NarrowI16Source::SExtI8, InnerSE->getOperand(0)};
      }
      return {NarrowI16Source::DirectI16, SE->getOperand(0)};
    }
  }
  return {};
}

/// Emit <N x i16> from a matched NarrowI16Source, splitting into N/4 <4 x i16>
/// groups via canonical subvector slices.
static void materializeV4I16Groups(const NarrowI16Source &S, unsigned NumElts,
                                   IRBuilder<> &Builder,
                                   SmallVectorImpl<Value *> &Groups) {
  LLVMContext &Ctx = Builder.getContext();
  Type *I16Ty = Type::getInt16Ty(Ctx);
  auto *VNI16Ty = FixedVectorType::get(I16Ty, NumElts);
  Value *Full16 = nullptr;
  switch (S.K) {
  case NarrowI16Source::ZExtI8:
    Full16 = Builder.CreateZExt(S.Src, VNI16Ty, "ia64.zext16");
    break;
  case NarrowI16Source::SExtI8:
    Full16 = Builder.CreateSExt(S.Src, VNI16Ty, "ia64.sext16");
    break;
  case NarrowI16Source::DirectI16:
    Full16 = S.Src;
    break;
  case NarrowI16Source::ConstI32:
    Full16 = Builder.CreateTrunc(S.Src, VNI16Ty, "ia64.trunc16");
    break;
  case NarrowI16Source::Invalid:
    llvm_unreachable("invalid source");
  }

  unsigned NumGroups = NumElts / 4;
  if (NumGroups == 1) {
    Groups.push_back(Full16);
    return;
  }
  Value *Poison = PoisonValue::get(VNI16Ty);
  for (unsigned G = 0; G < NumGroups; ++G) {
    int Mask[4] = {int(G * 4), int(G * 4 + 1), int(G * 4 + 2), int(G * 4 + 3)};
    Groups.push_back(Builder.CreateShuffleVector(Full16, Poison, Mask,
                                                 "ia64.grp16"));
  }
}

struct MulAddReductionCandidate {
  PHINode *AccPhi = nullptr;
  BinaryOperator *AddInst = nullptr;
  BinaryOperator *MulInst = nullptr;
  NarrowI16Source LHS;
  NarrowI16Source RHS;
  PHINode *LCSSAPhi = nullptr; // optional
  IntrinsicInst *ReduceCall = nullptr;
  unsigned NumElts = 0;
};

static bool lowerWideningMulAddReductions(Loop *L, ScalarEvolution &SE) {
  BasicBlock *Header = L->getHeader();
  BasicBlock *Latch = L->getLoopLatch();
  BasicBlock *Preheader = L->getLoopPreheader();
  if (!Header || Header != Latch || !Preheader)
    return false;

  SmallVector<MulAddReductionCandidate, 4> Candidates;
  for (PHINode &Phi : Header->phis()) {
    auto *VTy = dyn_cast<FixedVectorType>(Phi.getType());
    if (!VTy || !VTy->getElementType()->isIntegerTy(32))
      continue;
    unsigned NumElts = VTy->getNumElements();
    if (NumElts != 4 && NumElts != 8)
      continue;
    if (Phi.getNumIncomingValues() != 2 || !Phi.hasOneUse())
      continue;

    auto *Add = dyn_cast<BinaryOperator>(*Phi.user_begin());
    if (!Add || Add->getOpcode() != Instruction::Add ||
        Add->getParent() != Header)
      continue;
    if (Phi.getIncomingValueForBlock(Latch) != Add)
      continue;

    Value *Other =
        (Add->getOperand(0) == &Phi) ? Add->getOperand(1) : Add->getOperand(0);
    auto *Mul = dyn_cast<BinaryOperator>(Other);
    if (!Mul || Mul->getOpcode() != Instruction::Mul ||
        Mul->getParent() != Header)
      continue;

    NarrowI16Source LHS = matchSigned16Source(Mul->getOperand(0), NumElts);
    NarrowI16Source RHS = matchSigned16Source(Mul->getOperand(1), NumElts);
    if (LHS.K == NarrowI16Source::Invalid || RHS.K == NarrowI16Source::Invalid)
      continue;

    // Verify all uses of Add are: the backedge Phi + exactly one external
    // vector.reduce.add (directly or via a single-entry LCSSA PHI).
    PHINode *LCSSAPhi = nullptr;
    IntrinsicInst *ReduceCall = nullptr;
    bool ValidUses = true;
    for (User *U : Add->users()) {
      if (U == &Phi)
        continue;
      if (ReduceCall) {
        ValidUses = false;
        break;
      }
      if (auto *ExitPhi = dyn_cast<PHINode>(U)) {
        if (ExitPhi->getParent() == Header ||
            ExitPhi->getNumIncomingValues() != 1 || !ExitPhi->hasOneUse()) {
          ValidUses = false;
          break;
        }
        auto *II = dyn_cast<IntrinsicInst>(*ExitPhi->user_begin());
        if (!II || II->getIntrinsicID() != Intrinsic::vector_reduce_add) {
          ValidUses = false;
          break;
        }
        LCSSAPhi = ExitPhi;
        ReduceCall = II;
      } else if (auto *II = dyn_cast<IntrinsicInst>(U)) {
        if (II->getParent() == Header ||
            II->getIntrinsicID() != Intrinsic::vector_reduce_add) {
          ValidUses = false;
          break;
        }
        ReduceCall = II;
      } else {
        ValidUses = false;
        break;
      }
    }
    if (!ValidUses || !ReduceCall)
      continue;

    Candidates.push_back({&Phi, Add, Mul, LHS, RHS, LCSSAPhi, ReduceCall,
                          NumElts});
  }

  if (Candidates.empty())
    return false;

  LLVMContext &Ctx = Header->getContext();
  Type *I32Ty = Type::getInt32Ty(Ctx);
  auto *V2I32Ty = FixedVectorType::get(I32Ty, 2);
  auto *V4I16Ty = FixedVectorType::get(Type::getInt16Ty(Ctx), 4);
  Constant *ZeroV2I32 = Constant::getNullValue(V2I32Ty);
  Value *PoisonV4I16 = PoisonValue::get(V4I16Ty);

  for (const MulAddReductionCandidate &C : Candidates) {
    unsigned NumGroups = C.NumElts / 4; // 1 for v4i32, 2 for v8i32
    unsigned NumAccs = NumGroups * 2;   // 2 for v4i32, 4 for v8i32

    // 1. Build N/2 <2 x i32> initial values in Preheader along <0,2>/<1,3> lanes.
    Value *OrigInit = C.AccPhi->getIncomingValueForBlock(Preheader);
    IRBuilder<> PreBuilder(Preheader->getTerminator());
    SmallVector<Value *, 4> InitAccs(NumAccs, ZeroV2I32);

    auto isZeroInUpperLanes = [&](Value *V) -> bool {
      if (isa<ConstantAggregateZero>(V))
        return true;
      auto *CV = dyn_cast<Constant>(V);
      if (!CV)
        return false;
      for (unsigned I = 1; I < C.NumElts; ++I) {
        Constant *Elt = CV->getAggregateElement(I);
        if (!Elt)
          return false;
        if (isa<UndefValue>(Elt))
          continue;
        auto *CI = dyn_cast<ConstantInt>(Elt);
        if (!CI || !CI->isZero())
          return false;
      }
      return true;
    };

    if (isa<ConstantAggregateZero>(OrigInit)) {
      // All ZeroV2I32.
    } else if (auto *IE = dyn_cast<InsertElementInst>(OrigInit);
               IE && isZeroInUpperLanes(IE->getOperand(0)) &&
               isa<ConstantInt>(IE->getOperand(2)) &&
               cast<ConstantInt>(IE->getOperand(2))->isZero()) {
      // Common LoopVectorize pattern:
      //   insertelement <N x i32> <i32 poison, i32 0, ...>, i32 %init, i64 0
      // Lane 0 maps directly to lane 0 of Acc[0]; all other accumulators = 0.
      InitAccs[0] = PreBuilder.CreateInsertElement(
          ZeroV2I32, IE->getOperand(1), PreBuilder.getInt32(0),
          "ia64.acc.init");
    } else {
      Value *PoisonOrig = PoisonValue::get(OrigInit->getType());
      for (unsigned G = 0; G < NumGroups; ++G) {
        int EvenMask[2] = {int(G * 4 + 0), int(G * 4 + 2)};
        int OddMask[2] = {int(G * 4 + 1), int(G * 4 + 3)};
        InitAccs[G * 2 + 0] = PreBuilder.CreateShuffleVector(
            OrigInit, PoisonOrig, EvenMask, "ia64.init.even");
        InitAccs[G * 2 + 1] = PreBuilder.CreateShuffleVector(
            OrigInit, PoisonOrig, OddMask, "ia64.init.odd");
      }
    }

    // 2. Create N/2 <2 x i32> accumulator PHIs in Header.
    IRBuilder<> PhiBuilder(C.AccPhi);
    SmallVector<PHINode *, 4> AccPhis;
    for (unsigned K = 0; K < NumAccs; ++K) {
      PHINode *P = PhiBuilder.CreatePHI(V2I32Ty, 2, "ia64.acc");
      P->addIncoming(InitAccs[K], Preheader);
      AccPhis.push_back(P);
    }

    // 3. Emit <4 x i16> unpacked groups and <0,2>/<1,3> widening products + adds.
    IRBuilder<> BodyBuilder(C.AddInst);
    SmallVector<Value *, 2> LHSGroups, RHSGroups;
    materializeV4I16Groups(C.LHS, C.NumElts, BodyBuilder, LHSGroups);
    materializeV4I16Groups(C.RHS, C.NumElts, BodyBuilder, RHSGroups);

    SmallVector<Value *, 4> NextAccs;
    static constexpr int EvenMask2[2] = {0, 2};
    static constexpr int OddMask2[2] = {1, 3};
    for (unsigned G = 0; G < NumGroups; ++G) {
      Value *ALo = BodyBuilder.CreateShuffleVector(LHSGroups[G], PoisonV4I16,
                                                   EvenMask2, "ia64.even.a");
      Value *BLo = BodyBuilder.CreateShuffleVector(RHSGroups[G], PoisonV4I16,
                                                   EvenMask2, "ia64.even.b");
      Value *AHi = BodyBuilder.CreateShuffleVector(LHSGroups[G], PoisonV4I16,
                                                   OddMask2, "ia64.odd.a");
      Value *BHi = BodyBuilder.CreateShuffleVector(RHSGroups[G], PoisonV4I16,
                                                   OddMask2, "ia64.odd.b");

      Value *SE_ALo = BodyBuilder.CreateSExt(ALo, V2I32Ty);
      Value *SE_BLo = BodyBuilder.CreateSExt(BLo, V2I32Ty);
      Value *SE_AHi = BodyBuilder.CreateSExt(AHi, V2I32Ty);
      Value *SE_BHi = BodyBuilder.CreateSExt(BHi, V2I32Ty);

      Value *ProdEven = BodyBuilder.CreateNSWMul(SE_ALo, SE_BLo, "ia64.pmpy.r");
      Value *ProdOdd = BodyBuilder.CreateNSWMul(SE_AHi, SE_BHi, "ia64.pmpy.l");

      Value *NextEven = BodyBuilder.CreateAdd(AccPhis[G * 2 + 0], ProdEven,
                                              "ia64.padd.even");
      Value *NextOdd = BodyBuilder.CreateAdd(AccPhis[G * 2 + 1], ProdOdd,
                                             "ia64.padd.odd");
      AccPhis[G * 2 + 0]->addIncoming(NextEven, Latch);
      AccPhis[G * 2 + 1]->addIncoming(NextOdd, Latch);
      NextAccs.push_back(NextEven);
      NextAccs.push_back(NextOdd);
    }

    // 4. Emit exit LCSSA PHIs (if original used LCSSA) and tree-reduce to i32.
    SmallVector<Value *, 4> ExitVals;
    if (C.LCSSAPhi) {
      BasicBlock *LCSSAIncomingBB = C.LCSSAPhi->getIncomingBlock(0);
      IRBuilder<> ExitPhiBuilder(C.LCSSAPhi);
      for (unsigned K = 0; K < NumAccs; ++K) {
        PHINode *EP = ExitPhiBuilder.CreatePHI(V2I32Ty, 1, "ia64.acc.lcssa");
        EP->addIncoming(NextAccs[K], LCSSAIncomingBB);
        ExitVals.push_back(EP);
      }
    } else {
      ExitVals.assign(NextAccs.begin(), NextAccs.end());
    }

    IRBuilder<> RedBuilder(C.ReduceCall);
    Value *SumV2 = nullptr;
    if (NumAccs == 2) {
      SumV2 = RedBuilder.CreateAdd(ExitVals[0], ExitVals[1], "ia64.red.sum");
    } else {
      Value *S01 =
          RedBuilder.CreateAdd(ExitVals[0], ExitVals[1], "ia64.red.s01");
      Value *S23 =
          RedBuilder.CreateAdd(ExitVals[2], ExitVals[3], "ia64.red.s23");
      SumV2 = RedBuilder.CreateAdd(S01, S23, "ia64.red.sum");
    }
    Value *NewRed = RedBuilder.CreateAddReduce(SumV2);
    C.ReduceCall->replaceAllUsesWith(NewRed);

    // 5. Erase dead old reduction chain safely (OldMulOp0/OldMulOp1 may be the
    //    same Value*, or one may recursively delete the other).
    SmallVector<WeakTrackingVH, 3> DeadRoots = {C.MulInst->getOperand(0),
                                                C.MulInst->getOperand(1),
                                                OrigInit};
    C.ReduceCall->eraseFromParent();
    if (C.LCSSAPhi && C.LCSSAPhi->use_empty())
      C.LCSSAPhi->eraseFromParent();
    C.AccPhi->replaceAllUsesWith(PoisonValue::get(C.AccPhi->getType()));
    C.AddInst->eraseFromParent();
    C.AccPhi->eraseFromParent();
    if (C.MulInst->use_empty())
      C.MulInst->eraseFromParent();
    RecursivelyDeleteTriviallyDeadInstructionsPermissive(DeadRoots);

    LLVM_DEBUG(dbgs() << "IA64SIMDOpt: split <" << C.NumElts
                      << " x i32> widening mul-add reduction in "
                      << Header->getName() << "\n");
  }

  SE.forgetLoop(L);
  return true;
}

//===----------------------------------------------------------------------===//
// Transform 2: Stride-8 Packed SIMD Loop Alignment Versioning
//===----------------------------------------------------------------------===//

/// Try to find an existing loop-invariant base pointer for a stride-8 AddRec
/// load in Header without emitting redundant arithmetic.
static Value *findDirectStartPtr(Value *Ptr, Loop *L, BasicBlock *Header,
                                 BasicBlock *Preheader, DominatorTree &DT) {
  if (auto *PN = dyn_cast<PHINode>(Ptr)) {
    if (PN->getParent() == Header)
      return PN->getIncomingValueForBlock(Preheader);
  }
  if (auto *GEP = dyn_cast<GetElementPtrInst>(Ptr)) {
    Value *Base = GEP->getPointerOperand();
    if (L->isLoopInvariant(Base) &&
        (!isa<Instruction>(Base) ||
         DT.dominates(cast<Instruction>(Base), Preheader->getTerminator()))) {
      bool AllIndicesZeroAtStart = true;
      for (Value *Idx : GEP->indices()) {
        if (auto *CI = dyn_cast<ConstantInt>(Idx)) {
          if (!CI->isZero()) {
            AllIndicesZeroAtStart = false;
            break;
          }
          continue;
        }
        if (auto *IdxPhi = dyn_cast<PHINode>(Idx)) {
          if (IdxPhi->getParent() == Header) {
            if (auto *StartCI = dyn_cast<ConstantInt>(
                    IdxPhi->getIncomingValueForBlock(Preheader));
                StartCI && StartCI->isZero())
              continue;
          }
        }
        AllIndicesZeroAtStart = false;
        break;
      }
      if (AllIndicesZeroAtStart)
        return Base;
    }
  }
  return nullptr;
}

static bool versionAlignedSIMDLoop(Loop *L, Function &F, LoopInfo &LI,
                                   DominatorTree &DT, ScalarEvolution &SE) {
  if (!EnableIA64AlignVersioning || F.hasOptSize() || F.hasMinSize())
    return false;

  BasicBlock *Header = L->getHeader();
  BasicBlock *Latch = L->getLoopLatch();
  BasicBlock *Preheader = L->getLoopPreheader();
  BasicBlock *ExitBB = L->getExitBlock();
  if (!Header || Header != Latch || !Preheader || !ExitBB)
    return false;
  if (!L->isLoopSimplifyForm())
    return false;

  const DataLayout &DL = F.getDataLayout();

  // Check whether cloning Header is legal and within code-size bounds.
  // Static alignment upgrades (no cloning) are still safe even if cloning is
  // disallowed, so track CanClone separately.
  bool CanClone = !Header->hasAddressTaken();
  unsigned NonDbgInsts = 0;
  for (const Instruction &I : *Header) {
    if (isa<DbgInfoIntrinsic, PseudoProbeInst>(I))
      continue;
    ++NonDbgInsts;
    if (NonDbgInsts > IA64AlignVersionMaxInsts)
      CanClone = false;
    if (const auto *CB = dyn_cast<CallBase>(&I)) {
      if (CB->isConvergent() || CB->cannotDuplicate() || CB->isInlineAsm())
        CanClone = false;
    }
  }

  struct CandidateLoad {
    LoadInst *LD;
    const SCEV *StartSCEV;
    Value *DirectStartPtr; // nullable
  };
  SmallVector<CandidateLoad, 4> NeedCheck;
  bool Changed = false;
  SCEVExpander SafetyExp(SE, "ia64.align.chk");

  for (Instruction &I : *Header) {
    auto *LD = dyn_cast<LoadInst>(&I);
    if (!LD || !LD->isSimple() || LD->getAlign() >= Align(8))
      continue;
    if (!isPacked64IntVecTy(LD->getType()))
      continue;
    unsigned AS = LD->getPointerAddressSpace();
    if (AS != 0 || DL.isNonIntegralAddressSpace(AS) ||
        DL.getPointerSizeInBits(AS) != 64)
      continue;

    Value *Ptr = LD->getPointerOperand();
    const SCEV *PtrSCEV = SE.getSCEV(Ptr);
    const auto *AR = dyn_cast<SCEVAddRecExpr>(PtrSCEV);
    if (!AR || AR->getLoop() != L || !AR->isAffine())
      continue;

    const auto *StepC = dyn_cast<SCEVConstant>(AR->getStepRecurrence(SE));
    if (!StepC)
      continue;
    int64_t StepVal = StepC->getAPInt().getSExtValue();
    if (StepVal == 0 || (StepVal % 8) != 0)
      continue;

    const SCEV *StartSCEV = AR->getStart();
    if (!SE.isLoopInvariant(StartSCEV, L))
      continue;

    Value *DirectStart = findDirectStartPtr(Ptr, L, Header, Preheader, DT);

    // If the base pointer is already statically proven 8-byte aligned (and
    // stride is a multiple of 8), upgrade alignment in place without cloning!
    if (DirectStart && DirectStart->getPointerAlignment(DL) >= Align(8)) {
      LD->setAlignment(Align(8));
      Changed = true;
      continue;
    }

    if (!CanClone)
      continue;
    if (DirectStart && DirectStart->getType()->isPointerTy() &&
        (DL.isNonIntegralPointerType(DirectStart->getType()) ||
         DL.getPointerTypeSizeInBits(DirectStart->getType()) != 64))
      continue;
    if (!DirectStart &&
        !SafetyExp.isSafeToExpandAt(StartSCEV, Preheader->getTerminator()))
      continue;

    NeedCheck.push_back({LD, StartSCEV, DirectStart});
  }

  if (!CanClone || NeedCheck.empty())
    return Changed;

  // Deduplicate checked start expressions and bound check complexity.
  SmallVector<std::pair<const SCEV *, Value *>, 4> UniqueStarts;
  for (const CandidateLoad &CL : NeedCheck) {
    bool Seen = false;
    for (const auto &U : UniqueStarts) {
      if (U.first == CL.StartSCEV ||
          (CL.DirectStartPtr && U.second == CL.DirectStartPtr)) {
        Seen = true;
        break;
      }
    }
    if (!Seen)
      UniqueStarts.push_back({CL.StartSCEV, CL.DirectStartPtr});
  }
  if (UniqueStarts.size() > 4)
    return Changed;

  // Ensure the loop has a dedicated single-predecessor exit block so cloning
  // and PHI merging at the exit are trivial and always maintain LCSSA.
  if (ExitBB->getSinglePredecessor() != Header) {
    ExitBB = SplitEdge(Header, ExitBB, &DT, &LI);
    if (!ExitBB)
      return Changed;
  }

  // Record loop-defined values used outside L before modifying the CFG.
  SmallVector<Instruction *, 8> DefsUsedOutside = findDefsUsedOutsideOfLoop(L);

  // Split Preheader into CheckBB -> AlignedPreheader so CheckBB dominates both
  // the aligned loop (original L) and the cloned unaligned fallback loop.
  BasicBlock *CheckBB = Preheader;
  BasicBlock *AlignedPreheader =
      SplitBlock(CheckBB, CheckBB->getTerminator(), &DT, &LI);
  AlignedPreheader->setName(Header->getName() + ".align.ph");

  // Materialize the runtime check `((ptrtoint(p0) | ... | ptrtoint(pk)) & 7) == 0`
  // in CheckBB before cloning.
  IRBuilder<> ChkBuilder(CheckBB->getTerminator());
  SCEVExpander Exp(SE, "ia64.align.base");
  Type *I64Ty = Type::getInt64Ty(F.getContext());
  Value *OrPtrs = nullptr;
  for (const auto &[StartSCEV, DirectPtr] : UniqueStarts) {
    Value *BaseVal = DirectPtr;
    if (!BaseVal) {
      BaseVal = Exp.expandCodeFor(StartSCEV, StartSCEV->getType(),
                                  CheckBB->getTerminator());
    }
    Value *BaseInt =
        BaseVal->getType()->isPointerTy()
            ? ChkBuilder.CreatePtrToInt(BaseVal, I64Ty, "ia64.ptr.int")
            : ChkBuilder.CreateZExtOrTrunc(BaseVal, I64Ty, "ia64.ptr.int");
    OrPtrs = OrPtrs ? ChkBuilder.CreateOr(OrPtrs, BaseInt, "ia64.ptr.or")
                    : BaseInt;
  }
  Value *LowBits =
      ChkBuilder.CreateAnd(OrPtrs, ChkBuilder.getInt64(7), "ia64.align.mask");
  Value *IsAligned = ChkBuilder.CreateICmpEQ(LowBits, ChkBuilder.getInt64(0),
                                             "ia64.is.aligned8");

  // Clone L + AlignedPreheader into the unaligned fallback loop.
  ValueToValueMapTy VMap;
  SmallVector<BasicBlock *, 4> ClonedBlocks;
  Loop *UnalignedLoop = cloneLoopWithPreheader(
      ExitBB, CheckBB, L, VMap, ".unaligned", &LI, &DT, ClonedBlocks);
  remapInstructionsInBlocks(ClonedBlocks, VMap);

  BasicBlock *UnalignedPreheader = UnalignedLoop->getLoopPreheader();
  BasicBlock *UnalignedHeader = UnalignedLoop->getHeader();

  // Wire CheckBB to branch to AlignedPreheader (fast path, 99%) or
  // UnalignedPreheader (safe fallback, 1%).
  Instruction *OldTerm = CheckBB->getTerminator();
  IRBuilder<> BrBuilder(OldTerm);
  auto *ChkBr =
      BrBuilder.CreateCondBr(IsAligned, AlignedPreheader, UnalignedPreheader);
  MDBuilder MDB(F.getContext());
  ChkBr->setMetadata(LLVMContext::MD_prof, MDB.createBranchWeights(99, 1));
  OldTerm->eraseFromParent();

  // ExitBB now has two predecessors: Header (aligned) and UnalignedHeader.
  // Update DominatorTree and wire ExitBB PHIs + any non-LCSSA external uses.
  DT.changeImmediateDominator(ExitBB, CheckBB);

  DenseMap<Value *, PHINode *> ExitPhiForDef;
  for (PHINode &ExitPhi : ExitBB->phis()) {
    int Idx = ExitPhi.getBasicBlockIndex(Header);
    if (Idx < 0)
      continue;
    Value *OrigV = ExitPhi.getIncomingValue(Idx);
    Value *ClonedV = VMap.lookup(OrigV);
    ExitPhi.addIncoming(ClonedV ? ClonedV : OrigV, UnalignedHeader);
    if (ExitPhi.getNumIncomingValues() == 2)
      ExitPhiForDef.try_emplace(OrigV, &ExitPhi);
  }

  IRBuilder<> ExitPhiBuilder(&ExitBB->front());
  for (Instruction *Def : DefsUsedOutside) {
    Value *ClonedDef = VMap.lookup(Def);
    if (!ClonedDef)
      continue;
    SmallVector<Use *, 4> ExternalUses;
    for (Use &U : Def->uses()) {
      auto *UserI = dyn_cast<Instruction>(U.getUser());
      if (!UserI || L->contains(UserI->getParent()))
        continue;
      if (auto *PN = dyn_cast<PHINode>(UserI); PN && PN->getParent() == ExitBB)
        continue;
      ExternalUses.push_back(&U);
    }
    if (ExternalUses.empty())
      continue;
    PHINode *MergePhi = ExitPhiForDef.lookup(Def);
    if (!MergePhi) {
      MergePhi =
          ExitPhiBuilder.CreatePHI(Def->getType(), 2, Def->getName() + ".amrg");
      MergePhi->addIncoming(Def, Header);
      MergePhi->addIncoming(ClonedDef, UnalignedHeader);
      ExitPhiForDef[Def] = MergePhi;
    }
    for (Use *U : ExternalUses)
      U->set(MergePhi);
  }

  // Upgrade the candidate loads in the aligned fast-path loop L to align 8!
  for (const CandidateLoad &CL : NeedCheck)
    CL.LD->setAlignment(Align(8));

  SE.forgetLoop(L);
  SE.forgetLoop(UnalignedLoop);
  SE.forgetBlockAndLoopDispositions();

  LLVM_DEBUG(dbgs() << "IA64SIMDOpt: alignment-versioned stride-8 SIMD loop "
                    << Header->getName() << " (" << NeedCheck.size()
                    << " loads, " << UniqueStarts.size() << " ptr checks)\n");
  return true;
}

static bool runIA64SIMDOpt(Function &F, LoopInfo &LI, DominatorTree &DT,
                           ScalarEvolution &SE) {
  if (!EnableIA64SIMDOpt || F.hasOptNone())
    return false;

  // Collect all innermost loops up front so cloning does not perturb iteration.
  SmallVector<Loop *, 8> InnermostLoops;
  for (Loop *L : LI.getLoopsInPreorder()) {
    if (L->isInnermost())
      InnermostLoops.push_back(L);
  }
  if (InnermostLoops.empty())
    return false;

  bool Changed = false;
  for (Loop *L : InnermostLoops) {
    if (lowerWideningMulAddReductions(L, SE))
      Changed = true;
    if (versionAlignedSIMDLoop(L, F, LI, DT, SE))
      Changed = true;
  }
  return Changed;
}

class IA64SIMDOptLegacyPass : public FunctionPass {
public:
  static char ID;

  IA64SIMDOptLegacyPass() : FunctionPass(ID) {
    initializeIA64SIMDOptLegacyPassPass(*PassRegistry::getPassRegistry());
  }

  StringRef getPassName() const override {
    return "IA-64 Packed Integer SIMD Pre-ISel Optimizer";
  }

  void getAnalysisUsage(AnalysisUsage &AU) const override {
    AU.addRequired<DominatorTreeWrapperPass>();
    AU.addRequired<LoopInfoWrapperPass>();
    AU.addRequired<ScalarEvolutionWrapperPass>();
    AU.addPreserved<DominatorTreeWrapperPass>();
    AU.addPreserved<LoopInfoWrapperPass>();
    AU.addPreserved<ScalarEvolutionWrapperPass>();
  }

  bool runOnFunction(Function &F) override {
    if (skipFunction(F))
      return false;
    auto &DT = getAnalysis<DominatorTreeWrapperPass>().getDomTree();
    auto &LI = getAnalysis<LoopInfoWrapperPass>().getLoopInfo();
    auto &SE = getAnalysis<ScalarEvolutionWrapperPass>().getSE();
    return runIA64SIMDOpt(F, LI, DT, SE);
  }
};

} // end anonymous namespace

char IA64SIMDOptLegacyPass::ID = 0;

INITIALIZE_PASS_BEGIN(IA64SIMDOptLegacyPass, DEBUG_TYPE,
                      "IA-64 Packed Integer SIMD Pre-ISel Optimizer", false,
                      false)
INITIALIZE_PASS_DEPENDENCY(DominatorTreeWrapperPass)
INITIALIZE_PASS_DEPENDENCY(LoopInfoWrapperPass)
INITIALIZE_PASS_DEPENDENCY(ScalarEvolutionWrapperPass)
INITIALIZE_PASS_END(IA64SIMDOptLegacyPass, DEBUG_TYPE,
                    "IA-64 Packed Integer SIMD Pre-ISel Optimizer", false, false)

FunctionPass *llvm::createIA64SIMDOptPass() {
  return new IA64SIMDOptLegacyPass();
}

PreservedAnalyses IA64SIMDOptPass::run(Function &F,
                                       FunctionAnalysisManager &FAM) {
  auto &DT = FAM.getResult<DominatorTreeAnalysis>(F);
  auto &LI = FAM.getResult<LoopAnalysis>(F);
  auto &SE = FAM.getResult<ScalarEvolutionAnalysis>(F);
  if (!runIA64SIMDOpt(F, LI, DT, SE))
    return PreservedAnalyses::all();
  PreservedAnalyses PA;
  PA.preserve<DominatorTreeAnalysis>();
  PA.preserve<LoopAnalysis>();
  PA.preserve<ScalarEvolutionAnalysis>();
  return PA;
}
