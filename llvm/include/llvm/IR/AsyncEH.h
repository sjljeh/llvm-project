//===- llvm/IR/AsyncEH.h - Asynchronous EH Analysis Helpers -----*- C++ -*-===//
//
// Part of the LLVM Project, under the Apache License v2.0 with LLVM Exceptions.
// See https://llvm.org/LICENSE.txt for license information.
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
//
//===----------------------------------------------------------------------===//
//
// Helpers for analyzing asynchronous exception semantics (/EHa and explicit
// Windows SEH __try scopes) at the LLVM IR level.
//
//===----------------------------------------------------------------------===//

#ifndef LLVM_IR_ASYNCEH_H
#define LLVM_IR_ASYNCEH_H

#include "llvm/ADT/SmallPtrSet.h"
#include "llvm/Support/Compiler.h"

namespace llvm {
class AllocaInst;
class BasicBlock;
class Function;
class Instruction;

/// Returns true if asynchronous exception semantics (/EHa or explicit SEH
/// __try/__finally scope markers) apply to \p F.
LLVM_ABI bool usesAsynchronousEH(const Function &F);

/// Returns true if \p I is an SEH asynchronous scope boundary intrinsic
/// (llvm.seh.{try,scope}.{begin,end}).
LLVM_ABI bool isSEHScopeBoundary(const Instruction &I);

/// Returns true if \p I may raise a hardware/asynchronous exception under
/// /EHa / SEH (non-stack memory accesses, atomics, non-constant-safe integer
/// division/remainder, trapping floating-point operations, dynamic allocas,
/// va_arg, or calls other than non-faulting intrinsics).
LLVM_ABI bool mayFaultUnderAsyncEH(const Instruction &I);

/// Collect all basic blocks in \p F that are EHPads or reachable from an
/// EHPad (catch handlers, cleanup handlers, and post-catch continuations).
LLVM_ABI void
collectAsyncEHObservableBlocks(const Function &F,
                               SmallPtrSetImpl<const BasicBlock *> &Out);

/// Returns true if \p AI is modified in its parent function and has any use
/// (direct or through derived pointers) in a block in \p EHReachable (or,
/// when \p EHReachable is nullptr, any block reachable from an EHPad in the
/// parent function). Such allocas must stay in memory under asynchronous EH
/// so handlers observe up-to-date values at any faulting instruction.
/// When \p AllowSingleEntryStore is true (valid for Mem2Reg/SROA promotion),
/// a non-escaping alloca written once by a simple store in the entry block is
/// exempt; callers querying unwind observability (e.g. isNotVisibleOnUnwind)
/// must pass false so that store is not eliminated or reordered before a fault.
LLVM_ABI bool isAllocaObservableInAsyncEH(
    const AllocaInst &AI,
    const SmallPtrSetImpl<const BasicBlock *> *EHReachable = nullptr,
    bool AllowSingleEntryStore = true);
inline bool isAllocaObservableInAsyncEH(
    const AllocaInst &AI,
    const SmallPtrSetImpl<const BasicBlock *> &EHReachable,
    bool AllowSingleEntryStore = true) {
  return isAllocaObservableInAsyncEH(AI, &EHReachable, AllowSingleEntryStore);
}

/// Return true if \p F contains any dynamic alloca not used with `inalloca`.
/// WinEH funclets cannot safely host such allocas because their frame pointer
/// belongs to the parent function and their outgoing call frame is pre-reserved
/// in the funclet prologue.
LLVM_ABI bool hasNonInAllocaDynamicAlloca(const Function &F);

} // namespace llvm

#endif // LLVM_IR_ASYNCEH_H
