//===- AsyncEH.cpp - Asynchronous EH Scope Helpers ------------------------===//
//
// Part of the LLVM Project, under the Apache License v2.0 with LLVM Exceptions.
// See https://llvm.org/LICENSE.txt for license information.
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
//
//===----------------------------------------------------------------------===//

#include "llvm/IR/AsyncEH.h"
#include "llvm/IR/Function.h"
#include "llvm/IR/Instructions.h"
#include "llvm/IR/IntrinsicInst.h"
#include "llvm/IR/Intrinsics.h"
#include "llvm/IR/Module.h"

using namespace llvm;

bool llvm::usesAsynchronousEH(const Function &F) {
  if (F.hasAsyncExceptionsAttr() || F.hasFnAttribute("trapping-eh"))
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

bool llvm::hasNonInAllocaDynamicAlloca(const Function &F) {
  for (const BasicBlock &BB : F)
    for (const Instruction &I : BB)
      if (const auto *AI = dyn_cast<AllocaInst>(&I))
        if (!AI->isStaticAlloca() && !AI->isUsedWithInAlloca())
          return true;
  return false;
}
