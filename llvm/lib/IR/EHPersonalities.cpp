//===- EHPersonalities.cpp - Compute EH-related information ---------------===//
//
// Part of the LLVM Project, under the Apache License v2.0 with LLVM Exceptions.
// See https://llvm.org/LICENSE.txt for license information.
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
//
//===----------------------------------------------------------------------===//

#include "llvm/IR/EHPersonalities.h"
#include "llvm/ADT/SmallPtrSet.h"
#include "llvm/ADT/StringSwitch.h"
#include "llvm/IR/CFG.h"
#include "llvm/IR/Constants.h"
#include "llvm/IR/Function.h"
#include "llvm/IR/Instructions.h"
#include "llvm/IR/IntrinsicInst.h"
#include "llvm/IR/Intrinsics.h"
#include "llvm/IR/Module.h"
#include "llvm/Support/Debug.h"
#include "llvm/Support/raw_ostream.h"
#include "llvm/TargetParser/Triple.h"
using namespace llvm;

/// See if the given exception handling personality function is one that we
/// understand.  If so, return a description of it; otherwise return Unknown.
EHPersonality llvm::classifyEHPersonality(const Value *Pers) {
  const GlobalValue *F =
      Pers ? dyn_cast<GlobalValue>(Pers->stripPointerCasts()) : nullptr;
  if (!F || !F->getValueType() || !F->getValueType()->isFunctionTy())
    return EHPersonality::Unknown;

  StringRef Name = F->getName();
  if (F->getParent()->getTargetTriple().isWindowsArm64EC()) {
    // ARM64EC function symbols are mangled by prefixing them with "#".
    // Demangle them by skipping this prefix.
    Name.consume_front("#");
  }

  return StringSwitch<EHPersonality>(Name)
      .Case("__gnat_eh_personality", EHPersonality::GNU_Ada)
      .Case("__gxx_personality_v0", EHPersonality::GNU_CXX)
      .Case("__gxx_personality_seh0", EHPersonality::GNU_CXX)
      .Case("__gxx_personality_sj0", EHPersonality::GNU_CXX_SjLj)
      .Case("__gcc_personality_v0", EHPersonality::GNU_C)
      .Case("__gcc_personality_seh0", EHPersonality::GNU_C)
      .Case("__gcc_personality_sj0", EHPersonality::GNU_C_SjLj)
      .Case("__objc_personality_v0", EHPersonality::GNU_ObjC)
      .Case("_except_handler3", EHPersonality::MSVC_X86SEH)
      .Case("_except_handler3_noexcept", EHPersonality::MSVC_X86SEH)
      .Case("_except_handler4", EHPersonality::MSVC_X86SEH)
      .Case("_except_handler4_noexcept", EHPersonality::MSVC_X86SEH)
      .Case("__C_specific_handler", EHPersonality::MSVC_TableSEH)
      .Case("__C_specific_handler_noexcept", EHPersonality::MSVC_TableSEH)
      .Case("_CxxFrameHandler", EHPersonality::MSVC_CXX)
      .Case("__CxxFrameHandler", EHPersonality::MSVC_CXX)
      .Case("__CxxFrameHandler3", EHPersonality::MSVC_CXX)
      .Case("__CxxFrameHandler4", EHPersonality::MSVC_CXX)
      .Case("ProcessCLRException", EHPersonality::CoreCLR)
      // Rust mangles its personality function, so we can't test exact equality.
      .EndsWith("rust_eh_personality", EHPersonality::Rust)
      .Case("__gxx_wasm_personality_v0", EHPersonality::Wasm_CXX)
      .Case("__xlcxx_personality_v1", EHPersonality::XL_CXX)
      .Case("__zos_cxx_personality_v2", EHPersonality::ZOS_CXX)
      .Case("_d_eh_personality_wasm", EHPersonality::Wasm_D)
      .Default(EHPersonality::Unknown);
}

bool llvm::isMSVCXXFrameHandler4(const Value *Pers) {
  const GlobalValue *F =
      Pers ? dyn_cast<GlobalValue>(Pers->stripPointerCasts()) : nullptr;
  if (!F || !F->getValueType() || !F->getValueType()->isFunctionTy())
    return false;

  StringRef Name = F->getName();
  if (F->getParent()->getTargetTriple().isWindowsArm64EC())
    Name.consume_front("#");
  return Name == "__CxxFrameHandler4";
}

bool llvm::isNoexceptSEHPersonality(const Value *Pers) {
  const GlobalValue *F =
      Pers ? dyn_cast<GlobalValue>(Pers->stripPointerCasts()) : nullptr;
  if (!F || !F->getValueType() || !F->getValueType()->isFunctionTy())
    return false;

  StringRef Name = F->getName();
  if (F->getParent()->getTargetTriple().isWindowsArm64EC())
    Name.consume_front("#");
  return Name == "__C_specific_handler_noexcept" ||
         Name == "_except_handler3_noexcept" ||
         Name == "_except_handler4_noexcept";
}

bool llvm::mayThrowInMSVCXXNoexcept(const CallBase &CB) {
  if (!CB.doesNotThrow())
    return true;
  if (CB.isInlineAsm())
    return false;
  const Function *Callee = CB.getCalledFunction();
  return !Callee || (!Callee->isIntrinsic() && !Callee->doesNotThrow());
}

StringRef llvm::getEHPersonalityName(EHPersonality Pers) {
  switch (Pers) {
  case EHPersonality::GNU_Ada:
    return "__gnat_eh_personality";
  case EHPersonality::GNU_CXX:
    return "__gxx_personality_v0";
  case EHPersonality::GNU_CXX_SjLj:
    return "__gxx_personality_sj0";
  case EHPersonality::GNU_C:
    return "__gcc_personality_v0";
  case EHPersonality::GNU_C_SjLj:
    return "__gcc_personality_sj0";
  case EHPersonality::GNU_ObjC:
    return "__objc_personality_v0";
  case EHPersonality::MSVC_X86SEH:
    return "_except_handler3";
  case EHPersonality::MSVC_TableSEH:
    return "__C_specific_handler";
  case EHPersonality::MSVC_CXX:
    return "__CxxFrameHandler3";
  case EHPersonality::CoreCLR:
    return "ProcessCLRException";
  case EHPersonality::Rust:
    llvm_unreachable(
        "Cannot get personality name of Rust personality, since it is mangled");
  case EHPersonality::Wasm_CXX:
    return "__gxx_wasm_personality_v0";
  case EHPersonality::XL_CXX:
    return "__xlcxx_personality_v1";
  case EHPersonality::ZOS_CXX:
    return "__zos_cxx_personality_v2";
  case EHPersonality::Wasm_D:
    return "_d_eh_personality_wasm";
  case EHPersonality::Unknown:
    llvm_unreachable("Unknown EHPersonality!");
  }

  llvm_unreachable("Invalid EHPersonality!");
}

EHPersonality llvm::getDefaultEHPersonality(const Triple &T) {
  if (T.isPS5())
    return EHPersonality::GNU_CXX;
  else
    return EHPersonality::GNU_C;
}

bool llvm::usesAsynchronousEH(const Function &F) {
  if (F.hasFnAttribute("async-exceptions"))
    return true;
  const Module *M = F.getParent();
  if (!M)
    return false;
  if (M->getModuleFlag("eh-asynch"))
    return true;
  // Explicit SEH scopes (llvm.seh.try.begin/end) only appear in functions
  // with an EH personality.
  if (!F.hasPersonalityFn())
    return false;

  const Function *TryBegin = M->getFunction("llvm.seh.try.begin");
  const Function *TryEnd = M->getFunction("llvm.seh.try.end");
  if (!TryBegin && !TryEnd)
    return false;

  // Fast path: when the module has a bounded number of seh.try.{begin,end}
  // uses, inspect their users directly in O(1) instead of scanning F.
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
  auto BeginRes = CheckUsers(TryBegin);
  if (BeginRes && *BeginRes)
    return true;
  auto EndRes = CheckUsers(TryEnd);
  if (EndRes && *EndRes)
    return true;
  if (BeginRes && EndRes)
    return false;

  for (const BasicBlock &BB : F) {
    for (const Instruction &I : BB) {
      const auto *CB = dyn_cast<CallBase>(&I);
      const Function *Callee = CB ? CB->getCalledFunction() : nullptr;
      if (Callee && (Callee == TryBegin || Callee == TryEnd))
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

bool llvm::mayFaultUnderAsyncEH(const Instruction &I) {
  if (isa<LoadInst>(I) || isa<StoreInst>(I) || isa<AtomicRMWInst>(I) ||
      isa<AtomicCmpXchgInst>(I))
    return true;

  switch (I.getOpcode()) {
  case Instruction::SDiv:
  case Instruction::UDiv:
  case Instruction::SRem:
  case Instruction::URem:
  case Instruction::FDiv:
  case Instruction::FRem:
  case Instruction::FAdd:
  case Instruction::FSub:
  case Instruction::FMul:
  case Instruction::FPToSI:
  case Instruction::FPToUI:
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
      // asynchronous EH. Floating-point intrinsics (which may trap on unmasked
      // FP exceptions), non-speculatable intrinsics (e.g. sdiv.fix,
      // frameaddress), and target intrinsics remain conservatively faulting.
      if (!Intrinsic::isTargetIntrinsic(II->getIntrinsicID()) &&
          II->hasFnAttr(Attribute::Speculatable) &&
          II->doesNotAccessMemory() && !II->mayThrow() && II->willReturn()) {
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
    const SmallPtrSetImpl<const BasicBlock *> *EHReachable) {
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
        if (SI->getPointerOperand() == V) {
          ++NumWrites;
          OnlyWrite = SI;
        } else {
          // Address stored into memory (escaped): an indirect load in
          // EHReachable can observe modifications to this alloca.
          return HasAnyEHPad();
        }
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
        // If the call can capture the address, EHReachable may observe it
        // indirectly. Even if nocapture, a non-readonly call can modify it.
        if (!CB->isDataOperand(&U) ||
            !CB->doesNotCapture(CB->getDataOperandNo(&U)))
          return HasAnyEHPad();
        if (!CB->onlyReadsMemory(CB->getDataOperandNo(&U))) {
          ++NumWrites;
          OnlyWrite = CB;
        }
      } else {
        // ptrtoint, etc.: conservatively treat as escaping into EHReachable.
        return HasAnyEHPad();
      }
    }
  }

  if (NumWrites == 0)
    return false;

  // A non-escaping alloca written only once by a simple store in the entry
  // block (e.g. an unpromoted parameter spill) has a single invariant value
  // before any in-function EH scope can begin, so it can safely be promoted.
  if (NumWrites == 1 && OnlyWrite && isa<StoreInst>(OnlyWrite) &&
      OnlyWrite->getParent() == &F->getEntryBlock() &&
      (EHReachable ? !EHReachable->contains(OnlyWrite->getParent())
                   : (!OnlyWrite->getParent()->isEHPad() &&
                      pred_empty(OnlyWrite->getParent()))))
    return false;

  if (EHReachable)
    return UsedInEHReachable;

  // On-demand query without a precomputed EHReachable set: walk backwards from
  // the alloca's use blocks over predecessors and stop as soon as any EHPad is
  // encountered.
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

bool llvm::canSimplifyInvokeNoUnwind(const Function *F) {
  EHPersonality Personality = classifyEHPersonality(F->getPersonalityFn());
  // We can't simplify any invokes to nounwind functions if the personality
  // function wants to catch asynch exceptions.  The nounwind attribute only
  // implies that the function does not throw synchronous exceptions.

  // Cannot simplify CXX Personality under AsynchEH
  return !usesAsynchronousEH(*F) && !isAsynchronousEHPersonality(Personality);
}

DenseMap<BasicBlock *, ColorVector> llvm::colorEHFunclets(Function &F) {
  SmallVector<std::pair<BasicBlock *, BasicBlock *>, 16> Worklist;
  BasicBlock *EntryBlock = &F.getEntryBlock();
  DenseMap<BasicBlock *, ColorVector> BlockColors;

  // Build up the color map, which maps each block to its set of 'colors'.
  // For any block B the "colors" of B are the set of funclets F (possibly
  // including a root "funclet" representing the main function) such that
  // F will need to directly contain B or a copy of B (where the term "directly
  // contain" is used to distinguish from being "transitively contained" in
  // a nested funclet).
  //
  // Note: Despite not being a funclet in the truest sense, a catchswitch is
  // considered to belong to its own funclet for the purposes of coloring.

  DEBUG_WITH_TYPE("win-eh-prepare-coloring",
                  dbgs() << "\nColoring funclets for " << F.getName() << "\n");

  Worklist.push_back({EntryBlock, EntryBlock});

  while (!Worklist.empty()) {
    BasicBlock *Visiting;
    BasicBlock *Color;
    std::tie(Visiting, Color) = Worklist.pop_back_val();
    DEBUG_WITH_TYPE("win-eh-prepare-coloring",
                    dbgs() << "Visiting " << Visiting->getName() << ", "
                           << Color->getName() << "\n");
    BasicBlock::iterator VisitingHead = Visiting->getFirstNonPHIIt();
    if (VisitingHead->isEHPad()) {
      // Mark this funclet head as a member of itself.
      Color = Visiting;
    }
    // Note that this is a member of the given color.
    ColorVector &Colors = BlockColors[Visiting];
    if (!is_contained(Colors, Color))
      Colors.push_back(Color);
    else
      continue;

    DEBUG_WITH_TYPE("win-eh-prepare-coloring",
                    dbgs() << "  Assigned color \'" << Color->getName()
                           << "\' to block \'" << Visiting->getName()
                           << "\'.\n");

    BasicBlock *SuccColor = Color;
    Instruction *Terminator = Visiting->getTerminator();
    if (auto *CatchRet = dyn_cast<CatchReturnInst>(Terminator)) {
      Value *ParentPad = CatchRet->getCatchSwitchParentPad();
      if (isa<ConstantTokenNone>(ParentPad))
        SuccColor = EntryBlock;
      else
        SuccColor = cast<Instruction>(ParentPad)->getParent();
    }

    for (BasicBlock *Succ : successors(Visiting))
      Worklist.push_back({Succ, SuccColor});
  }
  return BlockColors;
}
