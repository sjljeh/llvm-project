//===- AsyncEH.cpp - Asynchronous EH Analysis Helpers ---------------------===//
//
// Part of the LLVM Project, under the Apache License v2.0 with LLVM Exceptions.
// See https://llvm.org/LICENSE.txt for license information.
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
//
//===----------------------------------------------------------------------===//

#include "llvm/IR/AsyncEH.h"
#include "llvm/ADT/SmallVector.h"
#include "llvm/IR/CFG.h"
#include "llvm/IR/Constants.h"
#include "llvm/IR/DataLayout.h"
#include "llvm/IR/Function.h"
#include "llvm/IR/Instructions.h"
#include "llvm/IR/IntrinsicInst.h"
#include "llvm/IR/Intrinsics.h"
#include "llvm/IR/Module.h"
#include "llvm/IR/Operator.h"

using namespace llvm;

static bool containsFPType(Type *Ty) {
  SmallVector<Type *, 4> Worklist = {Ty};
  while (!Worklist.empty()) {
    Type *T = Worklist.pop_back_val();
    if (T->isFPOrFPVectorTy())
      return true;
    if (auto *ST = dyn_cast<StructType>(T))
      append_range(Worklist, ST->elements());
    else if (auto *AT = dyn_cast<ArrayType>(T))
      Worklist.push_back(AT->getElementType());
  }
  return false;
}

/// Return true if accessing \p AccessTy with alignment \p AccessAlign at
/// \p Ptr is statically guaranteed to fall in-bounds and properly aligned
/// within a static alloca in the current frame (so it cannot raise a hardware
/// access violation or alignment fault).
static bool isGuaranteedSafeStaticAllocaAccess(const Value *Ptr, Type *AccessTy,
                                               Align AccessAlign,
                                               const DataLayout &DL) {
  int64_t Offset = 0;
  const Value *Cur = Ptr;
  // Walk a bounded chain of constant-offset pointer adjustments.
  for (unsigned Depth = 0; Depth < 16; ++Depth) {
    if (const auto *GEP = dyn_cast<GEPOperator>(Cur)) {
      APInt GEPOff(DL.getIndexTypeSizeInBits(GEP->getType()), 0);
      if (!GEP->accumulateConstantOffset(DL, GEPOff))
        return false;
      if (!GEPOff.isSignedIntN(64))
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

  const auto *AI = dyn_cast<AllocaInst>(Cur);
  if (!AI || !AI->isStaticAlloca() || AI->getAddressSpace() != 0)
    return false;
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

/// Return true if integer divisor \p V is a constant that cannot trap
/// (non-zero for unsigned, and neither 0 nor -1 for signed).
static bool isGuaranteedNonTrappingDivisor(const Value *V, bool IsSigned) {
  auto IsSafeElement = [IsSigned](const ConstantInt *CI) {
    if (CI->isZero())
      return false;
    if (IsSigned && CI->isMinusOne())
      return false;
    return true;
  };
  if (const auto *CI = dyn_cast<ConstantInt>(V))
    return IsSafeElement(CI);
  if (const auto *CV = dyn_cast<ConstantDataVector>(V)) {
    for (unsigned I = 0, E = CV->getNumElements(); I != E; ++I) {
      const auto *Elt = dyn_cast<ConstantInt>(CV->getElementAsConstant(I));
      if (!Elt || !IsSafeElement(Elt))
        return false;
    }
    return true;
  }
  if (const auto *CV = dyn_cast<ConstantVector>(V)) {
    for (unsigned I = 0, E = CV->getNumOperands(); I != E; ++I) {
      const auto *Elt = dyn_cast<ConstantInt>(CV->getOperand(I));
      if (!Elt || !IsSafeElement(Elt))
        return false;
    }
    return true;
  }
  return false;
}

bool llvm::usesAsynchronousEH(const Function &F) {
  if (F.hasAsyncExceptionsAttr())
    return true;
  const Module *M = F.getParent();
  if (!M)
    return false;
  if (M->hasAsyncEHFlag())
    return true;

  // Explicit SEH scopes (llvm.seh.{try,scope}.{begin,end}) only appear in
  // functions with an EH personality inside modules that declare them.
  if (!F.hasPersonalityFn() || !M->hasSEHScopeIntrinsics())
    return false;

  const Function *TryBegin = M->getFunction("llvm.seh.try.begin");
  const Function *TryEnd = M->getFunction("llvm.seh.try.end");
  const Function *ScopeBegin = M->getFunction("llvm.seh.scope.begin");
  const Function *ScopeEnd = M->getFunction("llvm.seh.scope.end");
  if (!TryBegin && !TryEnd && !ScopeBegin && !ScopeEnd)
    return false;

  // Fast path: when the module has a bounded number of SEH intrinsic uses,
  // inspect their users directly in O(1) instead of scanning F.
  constexpr unsigned MaxDirectUserChecks = 64;
  unsigned Checked = 0;
  auto CheckUsers = [&](const Function *Fn) -> std::optional<bool> {
    if (!Fn)
      return false;
    for (const User *U : Fn->users()) {
      if (++Checked > MaxDirectUserChecks)
        return std::nullopt;
      if (const auto *I = dyn_cast<Instruction>(U))
        if (I->getFunction() == &F)
          return true;
    }
    return false;
  };

  bool AllChecked = true;
  for (const Function *Fn : {TryBegin, TryEnd, ScopeBegin, ScopeEnd}) {
    auto Res = CheckUsers(Fn);
    if (Res && *Res)
      return true;
    if (!Res)
      AllChecked = false;
  }
  if (AllChecked)
    return false;

  for (const BasicBlock &BB : F) {
    for (const Instruction &I : BB) {
      const auto *CB = dyn_cast<CallBase>(&I);
      const Function *Callee = CB ? CB->getCalledFunction() : nullptr;
      if (Callee && (Callee == TryBegin || Callee == TryEnd ||
                     Callee == ScopeBegin || Callee == ScopeEnd))
        return true;
    }
  }
  return false;
}

bool llvm::isSEHScopeBoundary(const Instruction &I) {
  if (const auto *CB = dyn_cast<CallBase>(&I)) {
    Intrinsic::ID ID = CB->getIntrinsicID();
    return ID == Intrinsic::seh_scope_begin || ID == Intrinsic::seh_scope_end ||
           ID == Intrinsic::seh_try_begin || ID == Intrinsic::seh_try_end;
  }
  return false;
}

bool llvm::mayFaultUnderAsyncEH(const Instruction &I) {
  if (const auto *LI = dyn_cast<LoadInst>(&I)) {
    if (LI->isVolatile() || LI->isAtomic())
      return true;
    if (const Module *M = LI->getModule())
      if (isGuaranteedSafeStaticAllocaAccess(LI->getPointerOperand(),
                                             LI->getType(), LI->getAlign(),
                                             M->getDataLayout()))
        return false;
    return true;
  }

  if (const auto *SI = dyn_cast<StoreInst>(&I)) {
    if (SI->isVolatile() || SI->isAtomic())
      return true;
    if (const Module *M = SI->getModule())
      if (isGuaranteedSafeStaticAllocaAccess(
              SI->getPointerOperand(), SI->getValueOperand()->getType(),
              SI->getAlign(), M->getDataLayout()))
        return false;
    return true;
  }

  if (isa<AtomicRMWInst>(I) || isa<AtomicCmpXchgInst>(I))
    return true;

  if (const auto *AI = dyn_cast<AllocaInst>(&I))
    return !AI->isStaticAlloca();

  switch (I.getOpcode()) {
  case Instruction::SDiv:
  case Instruction::SRem:
    return !isGuaranteedNonTrappingDivisor(I.getOperand(1), /*IsSigned=*/true);
  case Instruction::UDiv:
  case Instruction::URem:
    return !isGuaranteedNonTrappingDivisor(I.getOperand(1), /*IsSigned=*/false);
  case Instruction::VAArg:
  case Instruction::FDiv:
  case Instruction::FRem:
  case Instruction::FAdd:
  case Instruction::FSub:
  case Instruction::FMul:
  case Instruction::FCmp:
  case Instruction::FPToSI:
  case Instruction::FPToUI:
  case Instruction::SIToFP:
  case Instruction::UIToFP:
  case Instruction::FPTrunc:
  case Instruction::FPExt:
    return true;
  default:
    break;
  }

  if (const auto *CB = dyn_cast<CallBase>(&I)) {
    if (const auto *II = dyn_cast<IntrinsicInst>(CB)) {
      if (II->isAssumeLikeIntrinsic() || II->isLifetimeStartOrEnd())
        return false;
      switch (II->getIntrinsicID()) {
      case Intrinsic::seh_try_begin:
      case Intrinsic::seh_try_end:
      case Intrinsic::seh_scope_begin:
      case Intrinsic::seh_scope_end:
      case Intrinsic::eh_typeid_for:
      case Intrinsic::eh_recoverfp:
      case Intrinsic::localaddress:
      case Intrinsic::localrecover:
      case Intrinsic::localescape:
      case Intrinsic::invariant_start:
      case Intrinsic::invariant_end:
      case Intrinsic::annotation:
      case Intrinsic::ptr_annotation:
      case Intrinsic::var_annotation:
      case Intrinsic::fake_use:
      case Intrinsic::experimental_noalias_scope_decl:
      case Intrinsic::donothing:
        return false;
      default:
        break;
      }
      // Pure, speculatable, non-target, non-FP intrinsics (e.g. ctpop, ctlz,
      // cttz, bswap, bitreverse, abs, smax/smin/umax/umin, fshl/fshr,
      // overflow/saturating integer arithmetic) cannot hardware-fault under
      // asynchronous EH. Use doesNotThrow() (attribute query) rather than
      // Instruction::mayThrow() to avoid recursion.
      if (!Intrinsic::isTargetIntrinsic(II->getIntrinsicID()) &&
          II->hasFnAttr(Attribute::Speculatable) &&
          II->doesNotAccessMemory() && II->doesNotThrow() && II->willReturn()) {
        bool UsesFP = containsFPType(II->getType());
        for (const Value *Arg : II->args()) {
          if (UsesFP)
            break;
          UsesFP = containsFPType(Arg->getType());
        }
        if (!UsesFP)
          return false;
      }
    }
    return true;
  }
  return false;
}

void llvm::collectAsyncEHObservableBlocks(
    const Function &F, SmallPtrSetImpl<const BasicBlock *> &Out) {
  SmallVector<const BasicBlock *, 16> Worklist;
  for (const BasicBlock &BB : F) {
    if (BB.isEHPad() && Out.insert(&BB).second)
      Worklist.push_back(&BB);
  }
  while (!Worklist.empty()) {
    const BasicBlock *Cur = Worklist.pop_back_val();
    for (const BasicBlock *Succ : successors(Cur)) {
      if (Out.insert(Succ).second)
        Worklist.push_back(Succ);
    }
  }
}

bool llvm::isAllocaObservableInAsyncEH(
    const AllocaInst &AI,
    const SmallPtrSetImpl<const BasicBlock *> *EHReachable,
    bool AllowSingleEntryStore) {
  if (EHReachable && EHReachable->empty())
    return false;

  const Function *F = AI.getFunction();
  auto HasAnyEHPad = [&]() {
    if (EHReachable)
      return !EHReachable->empty();
    return llvm::any_of(*F, [](const BasicBlock &BB) { return BB.isEHPad(); });
  };

  SmallVector<const Value *, 8> Worklist;
  SmallPtrSet<const Value *, 16> Visited;
  Worklist.push_back(&AI);
  Visited.insert(&AI);

  bool UsedInEHReachable = false;
  SmallPtrSet<const BasicBlock *, 8> UseBlocks;
  unsigned NumWrites = 0;
  const Instruction *OnlyWrite = nullptr;

  while (!Worklist.empty()) {
    const Value *V = Worklist.pop_back_val();
    for (const Use &U : V->uses()) {
      const auto *UI = dyn_cast<Instruction>(U.getUser());
      if (!UI)
        continue;
      if (const auto *II = dyn_cast<IntrinsicInst>(UI)) {
        if (II->isLifetimeStartOrEnd() || II->isAssumeLikeIntrinsic() ||
            II->getIntrinsicID() == Intrinsic::fake_use)
          continue;
      }

      if (EHReachable) {
        if (EHReachable->contains(UI->getParent()))
          UsedInEHReachable = true;
      } else {
        UseBlocks.insert(UI->getParent());
      }

      if (const auto *SI = dyn_cast<StoreInst>(UI)) {
        if (SI->getValueOperand() == V)
          return HasAnyEHPad();
        ++NumWrites;
        OnlyWrite = SI;
      } else if (isa<LoadInst>(UI)) {
        // Pure read; does not modify or escape.
      } else if (isa<GetElementPtrInst>(UI) || isa<BitCastInst>(UI) ||
                 isa<AddrSpaceCastInst>(UI) || isa<PHINode>(UI) ||
                 isa<SelectInst>(UI)) {
        if (Visited.insert(UI).second)
          Worklist.push_back(UI);
      } else if (const auto *MI = dyn_cast<MemIntrinsic>(UI)) {
        if (MI->getRawDest() == V) {
          ++NumWrites;
          OnlyWrite = MI;
        }
      } else if (isa<AtomicRMWInst>(UI) || isa<AtomicCmpXchgInst>(UI)) {
        if (U.getOperandNo() == 0) {
          ++NumWrites;
          OnlyWrite = UI;
        } else {
          return HasAnyEHPad();
        }
      } else if (const auto *CB = dyn_cast<CallBase>(UI)) {
        if (!CB->isDataOperand(&U) ||
            !CB->doesNotCapture(CB->getDataOperandNo(&U)))
          return HasAnyEHPad();
        if (!CB->onlyReadsMemory(CB->getDataOperandNo(&U))) {
          ++NumWrites;
          OnlyWrite = CB;
        }
      } else {
        return HasAnyEHPad();
      }
    }
  }

  if (NumWrites == 0)
    return false;

  // A non-escaping alloca written only once by a simple store in the entry
  // block (e.g. an unpromoted parameter spill) has a single invariant value
  // before any in-function EH scope can begin, so it can safely be promoted.
  // This exemption applies only to promotion, not to unwind observability
  // queries (where DSE/MemCpyOpt would otherwise delete or reorder the store).
  if (AllowSingleEntryStore && NumWrites == 1 && OnlyWrite &&
      isa<StoreInst>(OnlyWrite) &&
      OnlyWrite->getParent() == &F->getEntryBlock() &&
      (EHReachable ? !EHReachable->contains(OnlyWrite->getParent())
                   : (!OnlyWrite->getParent()->isEHPad() &&
                      pred_empty(OnlyWrite->getParent()))))
    return false;

  if (EHReachable)
    return UsedInEHReachable;

  // On-demand reverse BFS from use blocks stopping at the first EHPad.
  SmallVector<const BasicBlock *, 16> RevWorklist;
  SmallPtrSet<const BasicBlock *, 16> RevVisited;
  for (const BasicBlock *BB : UseBlocks) {
    if (BB->isEHPad())
      return true;
    if (RevVisited.insert(BB).second)
      RevWorklist.push_back(BB);
  }
  while (!RevWorklist.empty()) {
    const BasicBlock *Cur = RevWorklist.pop_back_val();
    for (const BasicBlock *Pred : predecessors(Cur)) {
      if (Pred->isEHPad())
        return true;
      if (RevVisited.insert(Pred).second)
        RevWorklist.push_back(Pred);
    }
  }
  return false;
}

bool llvm::hasNonInAllocaDynamicAlloca(const Function &F) {
  for (const BasicBlock &BB : F)
    for (const Instruction &I : BB)
      if (const auto *AI = dyn_cast<AllocaInst>(&I))
        if (!AI->isStaticAlloca() && !AI->isUsedWithInAlloca())
          return true;
  return false;
}
