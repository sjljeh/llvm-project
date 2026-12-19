//===- LowerTrappingEH.cpp - Lower Asynchronous-EH Ops to Trapping IR -----===//
//
// Part of the LLVM Project, under the Apache License v2.0 with LLVM Exceptions.
// See https://llvm.org/LICENSE.txt for license information.
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
//
//===----------------------------------------------------------------------===//

#include "llvm/Transforms/Utils/LowerTrappingEH.h"
#include "llvm/ADT/DenseMap.h"
#include "llvm/ADT/SmallPtrSet.h"
#include "llvm/ADT/SmallVector.h"
#include "llvm/IR/Attributes.h"
#include "llvm/IR/CFG.h"
#include "llvm/IR/Constants.h"
#include "llvm/IR/DataLayout.h"
#include "llvm/IR/Dominators.h"
#include "llvm/IR/EHPersonalities.h"
#include "llvm/IR/Function.h"
#include "llvm/IR/IRBuilder.h"
#include "llvm/IR/Instructions.h"
#include "llvm/IR/IntrinsicInst.h"
#include "llvm/IR/Intrinsics.h"
#include "llvm/IR/Module.h"
#include "llvm/IR/Operator.h"
#include "llvm/TargetParser/Triple.h"

using namespace llvm;

namespace {

/// Return true if accessing \p AccessTy with alignment \p AccessAlign at
/// \p Ptr is statically guaranteed to fall in-bounds and properly aligned
/// within a static alloca in the current frame.
bool isSafeStaticAllocaAccess(const Value *Ptr, Type *AccessTy,
                              Align AccessAlign, const DataLayout &DL,
                              const SmallPtrSetImpl<const AllocaInst *> &Pinned) {
  int64_t Offset = 0;
  const Value *Cur = Ptr;
  for (unsigned Depth = 0; Depth < 16; ++Depth) {
    if (const auto *GEP = dyn_cast<GEPOperator>(Cur)) {
      APInt GEPOff(DL.getIndexTypeSizeInBits(GEP->getType()), 0);
      if (!GEP->accumulateConstantOffset(DL, GEPOff) || !GEPOff.isSignedIntN(64))
        return false;
      int64_t Delta = GEPOff.getSExtValue();
      if ((Delta > 0 && Offset > INT64_MAX - Delta) ||
          (Delta < 0 && Offset < INT64_MIN - Delta))
        return false;
      Offset += Delta;
      Cur = GEP->getPointerOperand();
      continue;
    }
    if (const auto *BC = dyn_cast<BitCastOperator>(Cur)) {
      Cur = BC->getOperand(0);
      continue;
    }
    if (const auto *ASC = dyn_cast<AddrSpaceCastOperator>(Cur)) {
      if (ASC->getSrcAddressSpace() != ASC->getDestAddressSpace())
        return false;
      Cur = ASC->getOperand(0);
      continue;
    }
    break;
  }

  // Direct accesses to a parent frame slot recovered via @llvm.localrecover
  // (inside outlined SEH filter/__finally helpers) address the establisher's
  // live stack frame; verify exact bounds and alignment against the parent's
  // escaped static alloca when available.
  const AllocaInst *AI = nullptr;
  if (const auto *II = dyn_cast<IntrinsicInst>(Cur);
      II && II->getIntrinsicID() == Intrinsic::localrecover) {
    const auto *ParentFn =
        dyn_cast<Function>(II->getArgOperand(0)->stripPointerCasts());
    const auto *IdxCI = dyn_cast<ConstantInt>(II->getArgOperand(2));
    if (!ParentFn || ParentFn->isDeclaration() || ParentFn->empty() || !IdxCI)
      return false;
    uint64_t Idx = IdxCI->getZExtValue();
    bool FoundLocalEscape = false;
    for (const Instruction &PI : ParentFn->getEntryBlock()) {
      if (const auto *LE = dyn_cast<IntrinsicInst>(&PI);
          LE && LE->getIntrinsicID() == Intrinsic::localescape) {
        FoundLocalEscape = true;
        if (Idx < LE->arg_size())
          AI = dyn_cast<AllocaInst>(
              LE->getArgOperand(Idx)->stripPointerCasts());
        break;
      }
    }
    if (!FoundLocalEscape)
      return Offset == 0;
    if (!AI || !AI->isStaticAlloca() || AI->getAddressSpace() != 0)
      return false;
  } else {
    AI = dyn_cast<AllocaInst>(Cur);
    if (!AI || !AI->isStaticAlloca() || AI->getAddressSpace() != 0 ||
        Pinned.contains(AI))
      return false;
  }
  if (Offset < 0)
    return false;
  std::optional<TypeSize> AllocSize = AI->getAllocationSize(DL);
  TypeSize AccessSize = DL.getTypeStoreSize(AccessTy);
  if (!AllocSize || AllocSize->isScalable() || AccessSize.isScalable())
    return false;
  uint64_t UOff = static_cast<uint64_t>(Offset);
  uint64_t AccessBytes = AccessSize.getFixedValue();
  uint64_t AllocBytes = AllocSize->getFixedValue();
  return UOff <= AllocBytes && AccessBytes <= AllocBytes - UOff &&
         commonAlignment(AI->getAlign(), UOff) >= AccessAlign;
}

bool isSafeConstantDivisor(const Value *V, bool IsSigned) {
  auto IsSafeElt = [IsSigned](const ConstantInt *CI) {
    if (CI->isZero())
      return false;
    if (IsSigned && CI->isMinusOne())
      return false;
    return true;
  };
  if (const auto *CI = dyn_cast<ConstantInt>(V))
    return IsSafeElt(CI);
  if (const auto *CV = dyn_cast<ConstantDataVector>(V)) {
    for (unsigned I = 0, E = CV->getNumElements(); I != E; ++I) {
      const auto *Elt = dyn_cast<ConstantInt>(CV->getElementAsConstant(I));
      if (!Elt || !IsSafeElt(Elt))
        return false;
    }
    return true;
  }
  if (const auto *CV = dyn_cast<ConstantVector>(V)) {
    for (unsigned I = 0, E = CV->getNumOperands(); I != E; ++I) {
      const auto *Elt = dyn_cast<ConstantInt>(CV->getOperand(I));
      if (!Elt || !IsSafeElt(Elt))
        return false;
    }
    return true;
  }
  return false;
}

/// Collect blocks that fall inside at least one `llvm.seh.try.begin` ..
/// `llvm.seh.try.end` scope (including inner cleanup/catch blocks nested inside
/// an enclosing `__try`).
void collectSEHTryBlocks(Function &F, SmallPtrSetImpl<BasicBlock *> &Out) {
  SmallPtrSet<BasicBlock *, 8> TryHandlers;
  unsigned NumTryBegins = 0;
  for (BasicBlock &BB : F) {
    for (Instruction &I : BB) {
      if (const auto *CB = dyn_cast<CallBase>(&I);
          CB && CB->getIntrinsicID() == Intrinsic::seh_try_begin) {
        ++NumTryBegins;
        if (const auto *II = dyn_cast<InvokeInst>(CB))
          TryHandlers.insert(II->getUnwindDest());
      }
    }
  }
  unsigned MaxDepth = std::max<unsigned>(1, NumTryBegins);

  DenseMap<BasicBlock *, unsigned> InDepth;
  SmallVector<BasicBlock *, 16> Worklist;
  auto Enqueue = [&](BasicBlock *BB, unsigned Depth) {
    Depth = std::min(Depth, MaxDepth);
    auto [It, Inserted] = InDepth.try_emplace(BB, Depth);
    if (Inserted || Depth > It->second) {
      It->second = Depth;
      Worklist.push_back(BB);
    }
  };

  Enqueue(&F.getEntryBlock(), 0);
  for (BasicBlock &BB : F)
    if (BB.isEHPad())
      Enqueue(&BB, 0);

  while (!Worklist.empty()) {
    BasicBlock *BB = Worklist.pop_back_val();
    unsigned Depth = InDepth[BB];
    bool SawInside = Depth > 0;
    for (Instruction &I : *BB) {
      if (const auto *CB = dyn_cast<CallBase>(&I)) {
        Intrinsic::ID ID = CB->getIntrinsicID();
        if (ID == Intrinsic::seh_try_begin) {
          if (const auto *II = dyn_cast<InvokeInst>(CB))
            Enqueue(II->getUnwindDest(), Depth);
          ++Depth;
        } else if (ID == Intrinsic::seh_try_end) {
          if (Depth > 0)
            --Depth;
          if (const auto *II = dyn_cast<InvokeInst>(CB))
            Enqueue(II->getUnwindDest(), Depth);
        }
      }
      if (Depth > 0 && !isa<InvokeInst>(&I))
        SawInside = true;
    }
    if (SawInside)
      Out.insert(BB);

    Instruction *TI = BB->getTerminator();
    if (auto *II = dyn_cast<InvokeInst>(TI)) {
      Enqueue(II->getNormalDest(), Depth);
      Intrinsic::ID ID = II->getIntrinsicID();
      if (ID != Intrinsic::seh_try_begin && ID != Intrinsic::seh_try_end) {
        BasicBlock *UnwindDest = II->getUnwindDest();
        if (!TryHandlers.contains(UnwindDest))
          Enqueue(UnwindDest, Depth);
      }
    } else if (auto *CRI = dyn_cast<CatchReturnInst>(TI)) {
      Enqueue(CRI->getSuccessor(), Depth);
    } else if (auto *CLRI = dyn_cast<CleanupReturnInst>(TI)) {
      if (BasicBlock *UnwindDest = CLRI->getUnwindDest())
        if (!TryHandlers.contains(UnwindDest))
          Enqueue(UnwindDest, Depth);
    } else if (auto *CSI = dyn_cast<CatchSwitchInst>(TI)) {
      for (BasicBlock *H : CSI->handlers())
        Enqueue(H, Depth);
      if (BasicBlock *UnwindDest = CSI->getUnwindDest())
        if (!TryHandlers.contains(UnwindDest))
          Enqueue(UnwindDest, Depth);
    } else {
      for (BasicBlock *Succ : successors(BB)) {
        if (!Succ->isEHPad())
          Enqueue(Succ, Depth);
      }
    }
  }
}

bool isLiveInToHandler(
    const BasicBlock *EntryBB,
    const SmallPtrSetImpl<const Instruction *> &LiveUses,
    const SmallPtrSetImpl<const Instruction *> &DirectFullOverwrites,
    bool IsLocalEscaped, bool IsAddressEscaped) {
  if (LiveUses.empty() && !IsLocalEscaped && !IsAddressEscaped)
    return false;
  SmallVector<const BasicBlock *, 16> Worklist;
  SmallPtrSet<const BasicBlock *, 16> Visited;
  Worklist.push_back(EntryBB);
  Visited.insert(EntryBB);
  while (!Worklist.empty()) {
    const BasicBlock *BB = Worklist.pop_back_val();
    bool Killed = false;
    for (const Instruction &I : *BB) {
      if (LiveUses.contains(&I))
        return true;
      if (IsAddressEscaped && (I.mayReadFromMemory() || isa<CatchPadInst>(&I)))
        return true;
      if (IsLocalEscaped) {
        if (isa<CatchPadInst>(&I))
          return true;
        if (const auto *CB = dyn_cast<CallBase>(&I)) {
          const Function *Callee = CB->getCalledFunction();
          if (!Callee || !Callee->isIntrinsic())
            return true;
        }
      }
      if (DirectFullOverwrites.contains(&I)) {
        Killed = true;
        break;
      }
    }
    if (!Killed) {
      for (const BasicBlock *Succ : successors(BB))
        if (Visited.insert(Succ).second)
          Worklist.push_back(Succ);
    }
  }
  return false;
}

/// Determine whether local alloca \p AI can be observed across a fault—either
/// by a local EH handler (live-in to an EH pad) or by a caller's Phase-1 SEH
/// filter / unwind handler (when \p AI's address escapes). If so, mark direct
/// and derived accesses to \p AI as volatile so Mem2Reg/SROA/DSE, DAGCombiner,
/// and MachineScheduler preserve its in-memory state at every fault.
bool pinIfFaultObservable(
    AllocaInst &AI, const SmallPtrSetImpl<BasicBlock *> &TrappingBlocks,
    ArrayRef<const BasicBlock *> HandlerEntries, const DominatorTree *DT,
    const DataLayout &DL, SmallPtrSetImpl<const AllocaInst *> &Pinned) {
  if (!AI.isStaticAlloca() || AI.isUsedWithInAlloca() || AI.isSwiftError())
    return false;

  std::optional<TypeSize> AllocSize = AI.getAllocationSize(DL);

  SmallVector<Value *, 8> Worklist;
  SmallPtrSet<Value *, 16> Visited;
  Worklist.push_back(&AI);
  Visited.insert(&AI);

  SmallPtrSet<const Instruction *, 16> LiveUses;
  SmallPtrSet<const Instruction *, 16> DirectFullOverwrites;
  SmallPtrSet<const BasicBlock *, 8> TrappingWriteBlocks;
  SmallVector<Instruction *, 16> Accesses;
  bool IsLocalEscaped = false;
  bool IsAddressEscaped = false;

  auto RecordWrite = [&](const Instruction *WI) {
    BasicBlock *WBB = const_cast<BasicBlock *>(WI->getParent());
    if (TrappingBlocks.contains(WBB))
      TrappingWriteBlocks.insert(WBB);
  };

  while (!Worklist.empty()) {
    Value *V = Worklist.pop_back_val();
    for (Use &U : V->uses()) {
      auto *UI = dyn_cast<Instruction>(U.getUser());
      if (!UI)
        continue;
      if (const auto *II = dyn_cast<IntrinsicInst>(UI)) {
        if (II->isLifetimeStartOrEnd() || II->isAssumeLikeIntrinsic() ||
            II->getIntrinsicID() == Intrinsic::fake_use)
          continue;
      }

      if (auto *SI = dyn_cast<StoreInst>(UI)) {
        if (SI->getValueOperand() == V) {
          LiveUses.insert(SI);
          IsAddressEscaped = true;
        } else {
          RecordWrite(SI);
          Accesses.push_back(SI);
          if (V == &AI && AllocSize && !AllocSize->isScalable() &&
              DL.getTypeStoreSize(SI->getValueOperand()->getType()) ==
                  *AllocSize)
            DirectFullOverwrites.insert(SI);
        }
      } else if (auto *LI = dyn_cast<LoadInst>(UI)) {
        LiveUses.insert(LI);
        Accesses.push_back(LI);
      } else if (isa<GetElementPtrInst>(UI) || isa<BitCastInst>(UI) ||
                 isa<AddrSpaceCastInst>(UI) || isa<PHINode>(UI) ||
                 isa<SelectInst>(UI)) {
        if (Visited.insert(UI).second)
          Worklist.push_back(UI);
      } else if (auto *MI = dyn_cast<MemIntrinsic>(UI)) {
        if (MI->getRawDest() == V)
          RecordWrite(MI);
        Accesses.push_back(MI);
        bool FullMemSet = false;
        if (auto *MSI = dyn_cast<MemSetInst>(MI)) {
          if (V == &AI && AllocSize && !AllocSize->isScalable()) {
            if (auto *LenCI = dyn_cast<ConstantInt>(MSI->getLength()))
              if (LenCI->getZExtValue() == AllocSize->getFixedValue())
                FullMemSet = true;
          }
        }
        if (FullMemSet)
          DirectFullOverwrites.insert(MI);
        else
          LiveUses.insert(MI);
      } else if (isa<AtomicRMWInst>(UI) || isa<AtomicCmpXchgInst>(UI)) {
        LiveUses.insert(UI);
        if (U.getOperandNo() == 0) {
          RecordWrite(UI);
          Accesses.push_back(UI);
        }
      } else if (auto *CB = dyn_cast<CallBase>(UI)) {
        if (CB->getIntrinsicID() == Intrinsic::localescape) {
          IsLocalEscaped = true;
        } else {
          if (CB->isDataOperand(&U)) {
            unsigned ArgNo = CB->getDataOperandNo(&U);
            if (!CB->onlyReadsMemory(ArgNo))
              RecordWrite(CB);
            if (!CB->onlyWritesMemory(ArgNo))
              LiveUses.insert(CB);
            if (!CB->doesNotCapture(ArgNo))
              IsAddressEscaped = true;
          } else {
            LiveUses.insert(CB);
            IsAddressEscaped = true;
          }
        }
      } else {
        LiveUses.insert(UI);
        if (isa<PtrToIntInst>(UI))
          IsAddressEscaped = true;
      }
    }
  }

  // Pin AI if:
  // (a) Its address escapes, so a caller's Phase-1 SEH filter or unwind
  //     handler may observe or mutate it across any fault in this function
  //     (even when this function has no local EHPads); OR
  // (b) There is a local handler entry H where AI is live-in and H does not
  //     dominate some trapping write to AI.
  bool NeedsPin = IsAddressEscaped && !Accesses.empty();
  if (!NeedsPin && !HandlerEntries.empty() && !TrappingWriteBlocks.empty()) {
    assert(DT && "DominatorTree required when HandlerEntries is non-empty");
    for (const BasicBlock *EntryBB : HandlerEntries) {
      bool WrittenOutsideH =
          any_of(TrappingWriteBlocks, [&](const BasicBlock *WBB) {
            return !DT->dominates(EntryBB, WBB);
          });
      if (!WrittenOutsideH)
        continue;
      if (isLiveInToHandler(EntryBB, LiveUses, DirectFullOverwrites,
                            IsLocalEscaped, IsAddressEscaped)) {
        NeedsPin = true;
        break;
      }
    }
  }
  if (!NeedsPin)
    return false;

  Pinned.insert(&AI);
  LLVMContext &Ctx = AI.getContext();
  for (Instruction *Acc : Accesses) {
    if (auto *LI = dyn_cast<LoadInst>(Acc)) {
      LI->setVolatile(true);
      LI->setMetadata(LLVMContext::MD_invariant_load, nullptr);
    } else if (auto *SI = dyn_cast<StoreInst>(Acc)) {
      SI->setVolatile(true);
    } else if (auto *MI = dyn_cast<MemIntrinsic>(Acc)) {
      if (!TrappingBlocks.contains(MI->getParent()))
        MI->setVolatile(ConstantInt::getTrue(Ctx));
    } else if (auto *RMW = dyn_cast<AtomicRMWInst>(Acc)) {
      RMW->setVolatile(true);
    } else if (auto *CX = dyn_cast<AtomicCmpXchgInst>(Acc)) {
      CX->setVolatile(true);
    }
  }
  return true;
}

struct ConstrainedFPInfo {
  Intrinsic::ID ConstrainedID = Intrinsic::not_intrinsic;
  SmallVector<Type *, 2> OverloadTys;
};

std::optional<ConstrainedFPInfo>
getConstrainedFPIntrinsicInfo(const IntrinsicInst &II) {
  Intrinsic::ID CID = Intrinsic::not_intrinsic;
  switch (II.getIntrinsicID()) {
  case Intrinsic::sqrt:
    CID = Intrinsic::experimental_constrained_sqrt;
    break;
  case Intrinsic::fma:
    CID = Intrinsic::experimental_constrained_fma;
    break;
  case Intrinsic::fmuladd:
    CID = Intrinsic::experimental_constrained_fmuladd;
    break;
  case Intrinsic::asin:
    CID = Intrinsic::experimental_constrained_asin;
    break;
  case Intrinsic::acos:
    CID = Intrinsic::experimental_constrained_acos;
    break;
  case Intrinsic::atan:
    CID = Intrinsic::experimental_constrained_atan;
    break;
  case Intrinsic::atan2:
    CID = Intrinsic::experimental_constrained_atan2;
    break;
  case Intrinsic::sin:
    CID = Intrinsic::experimental_constrained_sin;
    break;
  case Intrinsic::cos:
    CID = Intrinsic::experimental_constrained_cos;
    break;
  case Intrinsic::tan:
    CID = Intrinsic::experimental_constrained_tan;
    break;
  case Intrinsic::sinh:
    CID = Intrinsic::experimental_constrained_sinh;
    break;
  case Intrinsic::cosh:
    CID = Intrinsic::experimental_constrained_cosh;
    break;
  case Intrinsic::tanh:
    CID = Intrinsic::experimental_constrained_tanh;
    break;
  case Intrinsic::pow:
    CID = Intrinsic::experimental_constrained_pow;
    break;
  case Intrinsic::log:
    CID = Intrinsic::experimental_constrained_log;
    break;
  case Intrinsic::log10:
    CID = Intrinsic::experimental_constrained_log10;
    break;
  case Intrinsic::log2:
    CID = Intrinsic::experimental_constrained_log2;
    break;
  case Intrinsic::exp:
    CID = Intrinsic::experimental_constrained_exp;
    break;
  case Intrinsic::exp2:
    CID = Intrinsic::experimental_constrained_exp2;
    break;
  case Intrinsic::rint:
    CID = Intrinsic::experimental_constrained_rint;
    break;
  case Intrinsic::nearbyint:
    CID = Intrinsic::experimental_constrained_nearbyint;
    break;
  case Intrinsic::maxnum:
    CID = Intrinsic::experimental_constrained_maxnum;
    break;
  case Intrinsic::minnum:
    CID = Intrinsic::experimental_constrained_minnum;
    break;
  case Intrinsic::maximum:
    CID = Intrinsic::experimental_constrained_maximum;
    break;
  case Intrinsic::minimum:
    CID = Intrinsic::experimental_constrained_minimum;
    break;
  case Intrinsic::ceil:
    CID = Intrinsic::experimental_constrained_ceil;
    break;
  case Intrinsic::floor:
    CID = Intrinsic::experimental_constrained_floor;
    break;
  case Intrinsic::round:
    CID = Intrinsic::experimental_constrained_round;
    break;
  case Intrinsic::roundeven:
    CID = Intrinsic::experimental_constrained_roundeven;
    break;
  case Intrinsic::trunc:
    CID = Intrinsic::experimental_constrained_trunc;
    break;
  case Intrinsic::powi:
    if (!II.getArgOperand(1)->getType()->isIntegerTy(32))
      return std::nullopt;
    CID = Intrinsic::experimental_constrained_powi;
    break;
  case Intrinsic::ldexp:
    return ConstrainedFPInfo{
        Intrinsic::experimental_constrained_ldexp,
        {II.getType(), II.getArgOperand(1)->getType()}};
  case Intrinsic::lrint:
  case Intrinsic::llrint:
  case Intrinsic::lround:
  case Intrinsic::llround:
    if (II.getType()->isVectorTy() ||
        II.getArgOperand(0)->getType()->isVectorTy())
      return std::nullopt;
    switch (II.getIntrinsicID()) {
    case Intrinsic::lrint:
      CID = Intrinsic::experimental_constrained_lrint;
      break;
    case Intrinsic::llrint:
      CID = Intrinsic::experimental_constrained_llrint;
      break;
    case Intrinsic::lround:
      CID = Intrinsic::experimental_constrained_lround;
      break;
    case Intrinsic::llround:
      CID = Intrinsic::experimental_constrained_llround;
      break;
    default:
      llvm_unreachable("Unhandled FP-to-int rounding intrinsic");
    }
    return ConstrainedFPInfo{CID, {II.getType(), II.getArgOperand(0)->getType()}};
  default:
    return std::nullopt;
  }
  return ConstrainedFPInfo{CID, {II.getType()}};
}

bool isUnconstrainedFPOp(const Instruction &I) {
  if (const auto *II = dyn_cast<IntrinsicInst>(&I))
    return getConstrainedFPIntrinsicInfo(*II).has_value();
  switch (I.getOpcode()) {
  case Instruction::FAdd:
  case Instruction::FSub:
  case Instruction::FMul:
  case Instruction::FDiv:
  case Instruction::FRem:
  case Instruction::FCmp:
  case Instruction::FPToSI:
  case Instruction::FPToUI:
  case Instruction::SIToFP:
  case Instruction::UIToFP:
  case Instruction::FPTrunc:
  case Instruction::FPExt:
    return true;
  default:
    return false;
  }
}

enum class TrappingBarrierKind { None, PureFP, Memory };

TrappingBarrierKind getTrappingBarrierKind(const Instruction &I,
                                           const DataLayout &DL) {
  if (isa<ConstrainedFPIntrinsic>(&I))
    return TrappingBarrierKind::PureFP;
  if (isa<VAArgInst>(&I))
    return TrappingBarrierKind::Memory;
  if (const auto *LI = dyn_cast<LoadInst>(&I)) {
    if (LI->isVolatile() || LI->isAtomic()) {
      SmallPtrSet<const AllocaInst *, 1> EmptyPinned;
      if (isSafeStaticAllocaAccess(LI->getPointerOperand(), LI->getType(),
                                   LI->getAlign(), DL, EmptyPinned))
        return TrappingBarrierKind::None;
      return TrappingBarrierKind::Memory;
    }
    return TrappingBarrierKind::None;
  }
  if (const auto *SI = dyn_cast<StoreInst>(&I)) {
    if (SI->isVolatile() || SI->isAtomic()) {
      SmallPtrSet<const AllocaInst *, 1> EmptyPinned;
      if (isSafeStaticAllocaAccess(SI->getPointerOperand(),
                                   SI->getValueOperand()->getType(),
                                   SI->getAlign(), DL, EmptyPinned))
        return TrappingBarrierKind::None;
      return TrappingBarrierKind::Memory;
    }
    return TrappingBarrierKind::None;
  }
  if (isa<AtomicRMWInst>(&I) || isa<AtomicCmpXchgInst>(&I))
    return TrappingBarrierKind::Memory;
  if (const auto *MI = dyn_cast<AnyMemIntrinsic>(&I)) {
    if (MI->isVolatile() || MI->isAtomic())
      return TrappingBarrierKind::Memory;
    return TrappingBarrierKind::None;
  }
  if (const auto *II = dyn_cast<IntrinsicInst>(&I)) {
    switch (II->getIntrinsicID()) {
    case Intrinsic::vector_reduce_fadd:
    case Intrinsic::vector_reduce_fmul:
    case Intrinsic::vector_reduce_fmin:
    case Intrinsic::vector_reduce_fmax:
    case Intrinsic::vector_reduce_fminimum:
    case Intrinsic::vector_reduce_fmaximum:
      return TrappingBarrierKind::PureFP;
    default:
      return TrappingBarrierKind::None;
    }
  }
  return TrappingBarrierKind::None;
}

bool isSignalingFCmpPredicate(CmpInst::Predicate P) {
  switch (P) {
  case CmpInst::FCMP_OLT:
  case CmpInst::FCMP_OLE:
  case CmpInst::FCMP_OGT:
  case CmpInst::FCMP_OGE:
  case CmpInst::FCMP_ULT:
  case CmpInst::FCMP_ULE:
  case CmpInst::FCMP_UGT:
  case CmpInst::FCMP_UGE:
    return true;
  default:
    return false;
  }
}

void stripUnsafeCalleeAttrs(Function &F) {
  F.removeFnAttr(Attribute::NoUnwind);
  F.removeFnAttr(Attribute::WillReturn);
  F.removeFnAttr(Attribute::NoFree);
  F.removeFnAttr(Attribute::Speculatable);
  F.removeFnAttr(Attribute::Memory);
  for (Argument &Arg : F.args()) {
    Arg.removeAttr(Attribute::NonNull);
    Arg.removeAttr(Attribute::Dereferenceable);
    Arg.removeAttr(Attribute::DereferenceableOrNull);
    Arg.removeAttr(Attribute::ReadOnly);
    Arg.removeAttr(Attribute::ReadNone);
  }
  for (User *U : F.users()) {
    auto *CB = dyn_cast<CallBase>(U);
    if (!CB || CB->getCalledOperand()->stripPointerCasts() != &F)
      continue;
    CB->removeFnAttr(Attribute::NoUnwind);
    CB->removeFnAttr(Attribute::WillReturn);
    CB->removeFnAttr(Attribute::NoFree);
    CB->removeFnAttr(Attribute::Memory);
    for (unsigned I = 0, E = CB->arg_size(); I != E; ++I) {
      CB->removeParamAttr(I, Attribute::NonNull);
      CB->removeParamAttr(I, Attribute::Dereferenceable);
      CB->removeParamAttr(I, Attribute::DereferenceableOrNull);
    }
  }
}

} // namespace

bool llvm::lowerTrappingAsyncEHOps(Function &F, bool WholeFunction,
                                   bool StripCalleeAttrs) {
  if (F.isDeclaration() || F.empty())
    return false;

  SmallPtrSet<BasicBlock *, 32> TrappingBlocks;
  if (WholeFunction) {
    for (BasicBlock &BB : F)
      TrappingBlocks.insert(&BB);
  } else {
    collectSEHTryBlocks(F, TrappingBlocks);
    if (TrappingBlocks.empty())
      return false;
  }

  Module &M = *F.getParent();
  LLVMContext &Ctx = F.getContext();
  const DataLayout &DL = M.getDataLayout();
  Triple TargetTriple(M.getTargetTriple());
  bool SkipIntDiv = TargetTriple.isAArch64() || TargetTriple.isRISCV();

  // Only mark WholeFunction (/EHa, nested SEH helpers, LTO-upgraded) functions
  // with "trapping-eh" so non-/EHa functions with explicit __try blocks can
  // still inline their outlined __finally helpers into cleanuppad funclets
  // (calls inside __try itself are already marked noinline by Clang).
  if (WholeFunction)
    F.addFnAttr("trapping-eh");
  F.addFnAttr(Attribute::NullPointerIsValid);
  // A function with trapping-EH operations may unwind via asynchronous SEH
  // unless it carries MSVC C++ noexcept metadata (which InstCombine already
  // respects). Dropping nounwind prevents InstCombine from stamping nounwind
  // onto @llvm.trapping.* call sites inside C /EHa or SEH __try functions.
  if (!F.hasFnAttribute("msvc-cxx-eh-noexcept"))
    F.removeFnAttr(Attribute::NoUnwind);
  if (StripCalleeAttrs)
    stripUnsafeCalleeAttrs(F);

  // Step 1: Pin handler-observable and escaped local allocas as volatile so
  // Mem2Reg/SROA/DSE, DAGCombiner, and MachineScheduler preserve in-memory
  // state across faults.
  SmallVector<const BasicBlock *, 4> HandlerEntries;
  for (const BasicBlock &BB : F) {
    if (BB.isEHPad() && !isa<CatchPadInst>(BB.getFirstNonPHIIt()))
      HandlerEntries.push_back(&BB);
  }
  SmallPtrSet<const AllocaInst *, 16> PinnedAllocas;
  std::optional<DominatorTree> DT;
  if (!HandlerEntries.empty())
    DT.emplace(F);
  for (Instruction &I : F.getEntryBlock()) {
    if (auto *AI = dyn_cast<AllocaInst>(&I))
      pinIfFaultObservable(*AI, TrappingBlocks, HandlerEntries,
                           DT ? &*DT : nullptr, DL, PinnedAllocas);
  }

  // Step 2: Determine funclet pad tokens for blocks inside Windows EH funclets
  // so every throwing @llvm.trapping.* call carries its required funclet bundle.
  DenseMap<BasicBlock *, FuncletPadInst *> BlockFuncletPad;
  if (F.hasPersonalityFn() &&
      isScopedEHPersonality(classifyEHPersonality(F.getPersonalityFn()))) {
    DenseMap<BasicBlock *, ColorVector> Colors = colorEHFunclets(F);
    for (auto &[BB, CV] : Colors) {
      if (CV.size() == 1) {
        auto FirstIt = CV[0]->getFirstNonPHIIt();
        if (FirstIt != CV[0]->end())
          if (auto *Pad = dyn_cast<FuncletPadInst>(&*FirstIt))
            BlockFuncletPad[BB] = Pad;
      }
    }
  }

  auto GetFuncletBundles = [&](BasicBlock *BB,
                               SmallVectorImpl<OperandBundleDef> &Out) {
    if (FuncletPadInst *Pad = BlockFuncletPad.lookup(BB))
      Out.emplace_back("funclet", Pad);
  };

  bool Changed = false;
  bool NeedStrictFP = F.hasFnAttribute(Attribute::StrictFP);

  // Step 3: Collect candidate instructions in trapping blocks to avoid
  // iterator invalidation while rewriting.
  SmallVector<Instruction *, 64> Worklist;
  for (BasicBlock &BB : F) {
    if (!TrappingBlocks.contains(&BB))
      continue;
    for (Instruction &I : BB) {
      if (isUnconstrainedFPOp(I))
        NeedStrictFP = true;
      Worklist.push_back(&I);
    }
  }

  for (Instruction *I : Worklist) {
    BasicBlock *BB = I->getParent();
    IRBuilder<> Builder(I);
    Builder.SetCurrentDebugLocation(I->getDebugLoc());

    if (auto *LI = dyn_cast<LoadInst>(I)) {
      if (LI->isVolatile())
        continue;
      if (LI->isAtomic()) {
        LI->setVolatile(true);
        Changed = true;
        continue;
      }
      if (isSafeStaticAllocaAccess(LI->getPointerOperand(), LI->getType(),
                                   LI->getAlign(), DL, PinnedAllocas))
        continue;
      SmallVector<OperandBundleDef, 1> Bundles;
      GetFuncletBundles(BB, Bundles);
      Function *Fn = Intrinsic::getOrInsertDeclaration(
          &M, Intrinsic::trapping_load,
          {LI->getType(), LI->getPointerOperand()->getType()});
      CallInst *CI =
          Builder.CreateCall(Fn, {LI->getPointerOperand()}, Bundles);
      CI->addParamAttr(0, Attribute::getWithAlignment(Ctx, LI->getAlign()));
      CI->takeName(LI);
      LI->replaceAllUsesWith(CI);
      LI->eraseFromParent();
      Changed = true;
      continue;
    }

    if (auto *SI = dyn_cast<StoreInst>(I)) {
      if (SI->isVolatile())
        continue;
      if (SI->isAtomic()) {
        SI->setVolatile(true);
        Changed = true;
        continue;
      }
      if (isSafeStaticAllocaAccess(SI->getPointerOperand(),
                                   SI->getValueOperand()->getType(),
                                   SI->getAlign(), DL, PinnedAllocas))
        continue;
      SmallVector<OperandBundleDef, 1> Bundles;
      GetFuncletBundles(BB, Bundles);
      Function *Fn = Intrinsic::getOrInsertDeclaration(
          &M, Intrinsic::trapping_store,
          {SI->getValueOperand()->getType(),
           SI->getPointerOperand()->getType()});
      CallInst *CI = Builder.CreateCall(
          Fn, {SI->getValueOperand(), SI->getPointerOperand()}, Bundles);
      CI->addParamAttr(1, Attribute::getWithAlignment(Ctx, SI->getAlign()));
      SI->eraseFromParent();
      Changed = true;
      continue;
    }

    if (auto *RMW = dyn_cast<AtomicRMWInst>(I)) {
      if (!RMW->isVolatile()) {
        RMW->setVolatile(true);
        Changed = true;
      }
      continue;
    }

    if (auto *CX = dyn_cast<AtomicCmpXchgInst>(I)) {
      if (!CX->isVolatile()) {
        CX->setVolatile(true);
        Changed = true;
      }
      continue;
    }

    if (auto *MCI = dyn_cast<MemCpyInst>(I)) {
      if (MCI->isVolatile())
        continue;
      SmallVector<OperandBundleDef, 1> Bundles;
      GetFuncletBundles(BB, Bundles);
      Value *Dst = MCI->getRawDest();
      Value *Src = MCI->getRawSource();
      Value *Len = MCI->getLength();
      Function *Fn = Intrinsic::getOrInsertDeclaration(
          &M, Intrinsic::trapping_memcpy,
          {Dst->getType(), Src->getType(), Len->getType()});
      CallInst *CI = Builder.CreateCall(Fn, {Dst, Src, Len}, Bundles);
      if (MaybeAlign DA = MCI->getDestAlign())
        CI->addParamAttr(0, Attribute::getWithAlignment(Ctx, *DA));
      if (MaybeAlign SA = MCI->getSourceAlign())
        CI->addParamAttr(1, Attribute::getWithAlignment(Ctx, *SA));
      MCI->eraseFromParent();
      Changed = true;
      continue;
    }

    if (auto *MMI = dyn_cast<MemMoveInst>(I)) {
      if (MMI->isVolatile())
        continue;
      SmallVector<OperandBundleDef, 1> Bundles;
      GetFuncletBundles(BB, Bundles);
      Value *Dst = MMI->getRawDest();
      Value *Src = MMI->getRawSource();
      Value *Len = MMI->getLength();
      Function *Fn = Intrinsic::getOrInsertDeclaration(
          &M, Intrinsic::trapping_memmove,
          {Dst->getType(), Src->getType(), Len->getType()});
      CallInst *CI = Builder.CreateCall(Fn, {Dst, Src, Len}, Bundles);
      if (MaybeAlign DA = MMI->getDestAlign())
        CI->addParamAttr(0, Attribute::getWithAlignment(Ctx, *DA));
      if (MaybeAlign SA = MMI->getSourceAlign())
        CI->addParamAttr(1, Attribute::getWithAlignment(Ctx, *SA));
      MMI->eraseFromParent();
      Changed = true;
      continue;
    }

    if (auto *MSI = dyn_cast<MemSetInst>(I)) {
      if (MSI->isVolatile())
        continue;
      SmallVector<OperandBundleDef, 1> Bundles;
      GetFuncletBundles(BB, Bundles);
      Value *Dst = MSI->getRawDest();
      Value *Val = MSI->getValue();
      Value *Len = MSI->getLength();
      Function *Fn = Intrinsic::getOrInsertDeclaration(
          &M, Intrinsic::trapping_memset, {Dst->getType(), Len->getType()});
      CallInst *CI = Builder.CreateCall(Fn, {Dst, Val, Len}, Bundles);
      if (MaybeAlign DA = MSI->getDestAlign())
        CI->addParamAttr(0, Attribute::getWithAlignment(Ctx, *DA));
      MSI->eraseFromParent();
      Changed = true;
      continue;
    }

    if (auto *II = dyn_cast<IntrinsicInst>(I)) {
      Intrinsic::ID TrappingID = Intrinsic::not_intrinsic;
      SmallVector<Type *, 2> OverloadTys;
      int AlignArgIdx = -1;
      switch (II->getIntrinsicID()) {
      case Intrinsic::masked_load:
        TrappingID = Intrinsic::trapping_masked_load;
        OverloadTys = {II->getType(), II->getArgOperand(0)->getType()};
        AlignArgIdx = 0;
        break;
      case Intrinsic::masked_store:
        TrappingID = Intrinsic::trapping_masked_store;
        OverloadTys = {II->getArgOperand(0)->getType(),
                       II->getArgOperand(1)->getType()};
        AlignArgIdx = 1;
        break;
      case Intrinsic::masked_gather:
        TrappingID = Intrinsic::trapping_masked_gather;
        OverloadTys = {II->getType(), II->getArgOperand(0)->getType()};
        AlignArgIdx = 0;
        break;
      case Intrinsic::masked_scatter:
        TrappingID = Intrinsic::trapping_masked_scatter;
        OverloadTys = {II->getArgOperand(0)->getType(),
                       II->getArgOperand(1)->getType()};
        AlignArgIdx = 1;
        break;
      case Intrinsic::masked_expandload:
        TrappingID = Intrinsic::trapping_masked_expandload;
        OverloadTys = {II->getType(), II->getArgOperand(0)->getType()};
        AlignArgIdx = 0;
        break;
      case Intrinsic::masked_compressstore:
        TrappingID = Intrinsic::trapping_masked_compressstore;
        OverloadTys = {II->getArgOperand(0)->getType(),
                       II->getArgOperand(1)->getType()};
        AlignArgIdx = 1;
        break;
      default:
        break;
      }
      if (TrappingID != Intrinsic::not_intrinsic) {
        SmallVector<OperandBundleDef, 1> Bundles;
        GetFuncletBundles(BB, Bundles);
        SmallVector<Value *, 4> Args(II->args());
        Function *Fn =
            Intrinsic::getOrInsertDeclaration(&M, TrappingID, OverloadTys);
        CallInst *CI = Builder.CreateCall(Fn, Args, Bundles);
        if (AlignArgIdx >= 0)
          if (MaybeAlign A = II->getParamAlign(AlignArgIdx))
            CI->addParamAttr(AlignArgIdx, Attribute::getWithAlignment(Ctx, *A));
        if (!II->getType()->isVoidTy()) {
          CI->takeName(II);
          II->replaceAllUsesWith(CI);
        }
        II->eraseFromParent();
        Changed = true;
        continue;
      }
    }

    if (auto *BO = dyn_cast<BinaryOperator>(I)) {
      Intrinsic::ID ID = Intrinsic::not_intrinsic;
      bool IsSigned = false;
      switch (BO->getOpcode()) {
      case Instruction::SDiv:
        ID = Intrinsic::trapping_sdiv;
        IsSigned = true;
        break;
      case Instruction::UDiv:
        ID = Intrinsic::trapping_udiv;
        break;
      case Instruction::SRem:
        ID = Intrinsic::trapping_srem;
        IsSigned = true;
        break;
      case Instruction::URem:
        ID = Intrinsic::trapping_urem;
        break;
      default:
        break;
      }
      if (ID != Intrinsic::not_intrinsic) {
        Type *Ty = BO->getType();
        if (SkipIntDiv && Ty->getScalarSizeInBits() <= 64)
          continue;
        if (isSafeConstantDivisor(BO->getOperand(1), IsSigned))
          continue;
        SmallVector<OperandBundleDef, 1> Bundles;
        GetFuncletBundles(BB, Bundles);
        Function *Fn = Intrinsic::getOrInsertDeclaration(&M, ID, {Ty});
        CallInst *CI = Builder.CreateCall(
            Fn, {BO->getOperand(0), BO->getOperand(1)}, Bundles);
        CI->takeName(BO);
        BO->replaceAllUsesWith(CI);
        BO->eraseFromParent();
        Changed = true;
        continue;
      }
    }

    if (auto *AI = dyn_cast<AllocaInst>(I)) {
      if (!AI->isStaticAlloca() && !AI->isUsedWithInAlloca()) {
        bool AlreadyAnchored = any_of(AI->users(), [](const User *U) {
          const auto *II = dyn_cast<IntrinsicInst>(U);
          return II && II->getIntrinsicID() == Intrinsic::trapping_alloca_anchor;
        });
        if (!AlreadyAnchored) {
          Builder.SetInsertPoint(AI->getNextNode());
          SmallVector<OperandBundleDef, 1> Bundles;
          GetFuncletBundles(BB, Bundles);
          Function *Fn = Intrinsic::getOrInsertDeclaration(
              &M, Intrinsic::trapping_alloca_anchor, {AI->getType()});
          Builder.CreateCall(Fn, {AI}, Bundles);
          Changed = true;
        }
      }
      continue;
    }

    if (auto *CFP = dyn_cast<ConstrainedFPIntrinsic>(I)) {
      if (CFP->getExceptionBehavior() != fp::ebStrict && CFP->arg_size() > 0) {
        CFP->setArgOperand(
            CFP->arg_size() - 1,
            MetadataAsValue::get(Ctx, MDString::get(Ctx, "fpexcept.strict")));
        Changed = true;
      }
      continue;
    }

    if (auto *CB = dyn_cast<CallBase>(I)) {
      const Function *Callee = CB->getCalledFunction();
      if ((!Callee || !Callee->isIntrinsic()) &&
          !CB->hasFnAttr(Attribute::NoBuiltin)) {
        CB->addFnAttr(Attribute::NoBuiltin);
        Changed = true;
      }
      continue;
    }
  }

  // Step 4: If any trapping block contains an unconstrained FP operation,
  // convert all unconstrained FP operations in F to constrained strictfp
  // intrinsics so FP exceptions and ordering are preserved everywhere in F.
  if (NeedStrictFP) {
    F.addFnAttr(Attribute::StrictFP);
    SmallVector<Instruction *, 32> FPOps;
    for (BasicBlock &BB : F) {
      for (Instruction &I : BB) {
        if (isUnconstrainedFPOp(I))
          FPOps.push_back(&I);
        else if (auto *CB = dyn_cast<CallBase>(&I)) {
          const Function *Callee = CB->getCalledFunction();
          if (!Callee || !Callee->isIntrinsic())
            CB->addFnAttr(Attribute::StrictFP);
        }
      }
    }
    for (Instruction *I : FPOps) {
      IRBuilder<> Builder(I);
      Builder.SetCurrentDebugLocation(I->getDebugLoc());
      CallInst *CI = nullptr;
      auto RM = RoundingMode::Dynamic;
      auto EB = fp::ebStrict;
      if (auto *II = dyn_cast<IntrinsicInst>(I)) {
        auto Info = getConstrainedFPIntrinsicInfo(*II);
        assert(Info && "Unhandled FP intrinsic");
        SmallVector<Value *, 4> Args(II->args());
        Function *Callee = Intrinsic::getOrInsertDeclaration(
            &M, Info->ConstrainedID, Info->OverloadTys);
        CI = Builder.CreateConstrainedFPCall(Callee, Args, "", RM, EB);
      } else switch (I->getOpcode()) {
      case Instruction::FAdd:
        CI = Builder.CreateConstrainedFPBinOp(
            Intrinsic::experimental_constrained_fadd, I->getOperand(0),
            I->getOperand(1), {}, "", nullptr, RM, EB);
        break;
      case Instruction::FSub:
        CI = Builder.CreateConstrainedFPBinOp(
            Intrinsic::experimental_constrained_fsub, I->getOperand(0),
            I->getOperand(1), {}, "", nullptr, RM, EB);
        break;
      case Instruction::FMul:
        CI = Builder.CreateConstrainedFPBinOp(
            Intrinsic::experimental_constrained_fmul, I->getOperand(0),
            I->getOperand(1), {}, "", nullptr, RM, EB);
        break;
      case Instruction::FDiv:
        CI = Builder.CreateConstrainedFPBinOp(
            Intrinsic::experimental_constrained_fdiv, I->getOperand(0),
            I->getOperand(1), {}, "", nullptr, RM, EB);
        break;
      case Instruction::FRem:
        CI = Builder.CreateConstrainedFPBinOp(
            Intrinsic::experimental_constrained_frem, I->getOperand(0),
            I->getOperand(1), {}, "", nullptr, RM, EB);
        break;
      case Instruction::FCmp: {
        auto *FC = cast<FCmpInst>(I);
        Intrinsic::ID CmpID = isSignalingFCmpPredicate(FC->getPredicate())
                                  ? Intrinsic::experimental_constrained_fcmps
                                  : Intrinsic::experimental_constrained_fcmp;
        CI = Builder.CreateConstrainedFPCmp(CmpID, FC->getPredicate(),
                                            FC->getOperand(0),
                                            FC->getOperand(1), "", EB);
        break;
      }
      case Instruction::FPToSI:
        CI = Builder.CreateConstrainedFPCast(
            Intrinsic::experimental_constrained_fptosi, I->getOperand(0),
            I->getType(), {}, "", nullptr, RM, EB);
        break;
      case Instruction::FPToUI:
        CI = Builder.CreateConstrainedFPCast(
            Intrinsic::experimental_constrained_fptoui, I->getOperand(0),
            I->getType(), {}, "", nullptr, RM, EB);
        break;
      case Instruction::SIToFP:
        CI = Builder.CreateConstrainedFPCast(
            Intrinsic::experimental_constrained_sitofp, I->getOperand(0),
            I->getType(), {}, "", nullptr, RM, EB);
        break;
      case Instruction::UIToFP:
        CI = Builder.CreateConstrainedFPCast(
            Intrinsic::experimental_constrained_uitofp, I->getOperand(0),
            I->getType(), {}, "", nullptr, RM, EB);
        break;
      case Instruction::FPTrunc:
        CI = Builder.CreateConstrainedFPCast(
            Intrinsic::experimental_constrained_fptrunc, I->getOperand(0),
            I->getType(), {}, "", nullptr, RM, EB);
        break;
      case Instruction::FPExt:
        CI = Builder.CreateConstrainedFPCast(
            Intrinsic::experimental_constrained_fpext, I->getOperand(0),
            I->getType(), {}, "", nullptr, RM, EB);
        break;
      default:
        llvm_unreachable("Unhandled FP opcode");
      }
      CI->takeName(I);
      I->replaceAllUsesWith(CI);
      I->eraseFromParent();
      Changed = true;
    }
  }

  // Step 5: Emit zero-codegen @llvm.trapping.barrier() calls after runs of
  // constrained FP intrinsics and after potentially faulting volatile/atomic
  // memory ops and va_arg inside trapping blocks. These instructions are
  // nounwind in IR, so without a throwing full-memory barrier DSE can delete
  // prior escaped-alloca writes, EarlyCSE/GVN can CSE across traps, and
  // PostOrderFunctionAttrs can infer nounwind/inaccessible memory on callees.
  Function *BarrierFn = nullptr;
  for (BasicBlock &BB : F) {
    if (!TrappingBlocks.contains(&BB))
      continue;
    SmallVector<Instruction *, 8> InsertBefore;
    bool PendingBarrier = false;
    for (Instruction &I : BB) {
      if (const auto *II = dyn_cast<IntrinsicInst>(&I);
          II && II->getIntrinsicID() == Intrinsic::trapping_barrier) {
        PendingBarrier = false;
        continue;
      }
      TrappingBarrierKind BK = getTrappingBarrierKind(I, DL);
      if (BK == TrappingBarrierKind::PureFP) {
        PendingBarrier = true;
        continue;
      }
      if (BK == TrappingBarrierKind::Memory) {
        if (PendingBarrier)
          InsertBefore.push_back(&I);
        PendingBarrier = true;
        continue;
      }
      if (PendingBarrier &&
          (I.isTerminator() || I.mayReadOrWriteMemory() || I.mayThrow() ||
           I.mayHaveSideEffects() || !I.willReturn())) {
        InsertBefore.push_back(&I);
        PendingBarrier = false;
      }
    }
    if (InsertBefore.empty())
      continue;
    if (!BarrierFn)
      BarrierFn =
          Intrinsic::getOrInsertDeclaration(&M, Intrinsic::trapping_barrier);
    SmallVector<OperandBundleDef, 1> Bundles;
    GetFuncletBundles(&BB, Bundles);
    for (Instruction *IP : InsertBefore) {
      IRBuilder<> Builder(IP);
      if (Instruction *Prev = IP->getPrevNode())
        Builder.SetCurrentDebugLocation(Prev->getDebugLoc());
      Builder.CreateCall(BarrierFn, {}, Bundles);
      Changed = true;
    }
  }

  return Changed;
}

bool llvm::lowerTrappingSEHCallGraph(Module &M) {
  if (!M.getFunction("llvm.seh.try.begin"))
    return false;

  SmallVector<Function *, 16> Worklist;
  SmallPtrSet<Function *, 16> Seen;
  SmallPtrSet<const Constant *, 32> VisitedConsts;
  bool SawIndirectCall = false;
  bool EnqueuedAddrTaken = false;

  auto EnqueueFn = [&](Function *Fn) {
    if (!Fn || Fn->isDeclaration() || Fn->empty() || Fn->isIntrinsic())
      return;
    if (Seen.insert(Fn).second)
      Worklist.push_back(Fn);
  };

  auto CollectConstantFunctions = [&](const Constant *Root) {
    SmallVector<const Constant *, 16> CWork;
    if (VisitedConsts.insert(Root).second)
      CWork.push_back(Root);
    while (!CWork.empty()) {
      const Constant *C = CWork.pop_back_val();
      if (auto *Fn = dyn_cast<Function>(C)) {
        EnqueueFn(const_cast<Function *>(Fn));
        continue;
      }
      if (auto *GV = dyn_cast<GlobalVariable>(C)) {
        if (GV->hasInitializer() &&
            VisitedConsts.insert(GV->getInitializer()).second)
          CWork.push_back(GV->getInitializer());
        continue;
      }
      for (const Use &U : C->operands()) {
        if (auto *SubC = dyn_cast<Constant>(U.get()))
          if (VisitedConsts.insert(SubC).second)
            CWork.push_back(SubC);
      }
    }
  };

  auto ScanInstruction = [&](Instruction &I) {
    if (auto *CB = dyn_cast<CallBase>(&I)) {
      if (auto *Callee =
              dyn_cast<Function>(CB->getCalledOperand()->stripPointerCasts())) {
        EnqueueFn(Callee);
        // Intrinsics such as @llvm.localrecover and @llvm.eh.recoverfp take
        // the parent Function as a frame-layout symbol, not a callable target.
        if (Callee->isIntrinsic())
          return;
      } else if (!CB->isInlineAsm()) {
        SawIndirectCall = true;
      }
      for (Value *Arg : CB->args()) {
        if (auto *C = dyn_cast<Constant>(Arg))
          CollectConstantFunctions(C);
      }
      return;
    }
    for (Value *Op : I.operands()) {
      if (auto *C = dyn_cast<Constant>(Op))
        CollectConstantFunctions(C);
    }
  };

  auto EnqueueAddressTakenIfNeeded = [&]() {
    if (!SawIndirectCall || EnqueuedAddrTaken)
      return;
    EnqueuedAddrTaken = true;
    for (Function &F : M) {
      if (F.isDeclaration() || F.empty() || F.isIntrinsic())
        continue;
      if (F.hasAddressTaken(/*PutOffender=*/nullptr,
                            /*IgnoreCallbackUses=*/false,
                            /*IgnoreAssumeLikeCalls=*/true,
                            /*IgnoreLLVMUsed=*/false))
        EnqueueFn(&F);
    }
  };

  for (Function &F : M) {
    if (F.isDeclaration() || F.empty())
      continue;
    SmallPtrSet<BasicBlock *, 32> TrappingBlocks;
    collectSEHTryBlocks(F, TrappingBlocks);
    for (BasicBlock *BB : TrappingBlocks)
      for (Instruction &I : *BB)
        ScanInstruction(I);
  }
  EnqueueAddressTakenIfNeeded();

  bool Changed = false;
  while (!Worklist.empty()) {
    Function *Callee = Worklist.pop_back_val();
    for (BasicBlock &BB : *Callee)
      for (Instruction &I : BB)
        ScanInstruction(I);
    EnqueueAddressTakenIfNeeded();
    if (!Callee->hasFnAttribute("trapping-eh"))
      Changed |= lowerTrappingAsyncEHOps(*Callee, /*WholeFunction=*/true,
                                         /*StripCalleeAttrs=*/true);
  }
  return Changed;
}

PreservedAnalyses LowerTrappingEHPass::run(Module &M,
                                           ModuleAnalysisManager &AM) {
  bool Changed = false;
  if (M.hasAsyncEHFlag()) {
    for (Function &F : M) {
      if (F.isDeclaration() || F.hasFnAttribute("trapping-eh"))
        continue;
      Changed |= lowerTrappingAsyncEHOps(F, /*WholeFunction=*/true,
                                         /*StripCalleeAttrs=*/true);
    }
    return Changed ? PreservedAnalyses::none() : PreservedAnalyses::all();
  }

  for (Function &F : M) {
    if (F.isDeclaration() || F.empty())
      continue;
    if (F.hasFnAttribute("async-exceptions") &&
        !F.hasFnAttribute("trapping-eh")) {
      Changed |= lowerTrappingAsyncEHOps(F, /*WholeFunction=*/true,
                                         /*StripCalleeAttrs=*/true);
    } else if (M.getFunction("llvm.seh.try.begin")) {
      Changed |= lowerTrappingAsyncEHOps(F, /*WholeFunction=*/false,
                                         /*StripCalleeAttrs=*/false);
    }
  }
  Changed |= lowerTrappingSEHCallGraph(M);
  return Changed ? PreservedAnalyses::none() : PreservedAnalyses::all();
}
