//===- llvm/Transforms/Utils/LowerTrappingEH.h ------------------*- C++ -*-===//
//
// Part of the LLVM Project, under the Apache License v2.0 with LLVM Exceptions.
// See https://llvm.org/LICENSE.txt for license information.
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
//
//===----------------------------------------------------------------------===//
//
// Lowers potentially trapping memory, integer division/remainder, dynamic
// alloca, and floating-point operations into explicit trapping / strictfp
// intrinsics and pins handler-observable local allocas for asynchronous EH
// models (Windows /EHa and SEH __try).
//
//===----------------------------------------------------------------------===//

#ifndef LLVM_TRANSFORMS_UTILS_LOWERTRAPPINGEH_H
#define LLVM_TRANSFORMS_UTILS_LOWERTRAPPINGEH_H

#include "llvm/IR/PassManager.h"
#include "llvm/Support/Compiler.h"

namespace llvm {

class Function;
class Module;

/// Rewrite potentially trapping operations in \p F into explicit
/// `@llvm.trapping.*` / `@llvm.experimental.constrained.*` intrinsics and pin
/// handler-observable local allocas as volatile.
///
/// When \p WholeFunction is true (e.g. `/EHa` or LTO mixed-TU upgrade), every
/// block in \p F is treated as trapping. When false (non-`/EHa` functions with
/// explicit SEH `__try` scopes), only blocks inside `llvm.seh.try.{begin,end}`
/// regions are rewritten (while handler-observable locals are pinned across
/// \p F).
///
/// When \p StripCalleeAttrs is true (used when upgrading a pre-optimized non-
/// `/EHa` function during Full LTO), unsafe function/parameter/callsite
/// attributes such as `nounwind`, `willreturn`, `nonnull`, `dereferenceable`,
/// and restrictive `memory(...)` attributes are stripped from \p F.
LLVM_ABI bool lowerTrappingAsyncEHOps(Function &F, bool WholeFunction,
                                      bool StripCalleeAttrs = false);

/// Upgrade any defined functions in \p M reachable via calls from inside
/// `llvm.seh.try.{begin,end}` blocks (e.g. non-`/EHa` static helper functions
/// invoked inside a `__try` block) so IPO passes such as IPSCCP and
/// ArgumentPromotion cannot fold faults in callees into UB/poison.
LLVM_ABI bool lowerTrappingSEHCallGraph(Module &M);

/// Module pass used during Full LTO when a merged module carries the
/// `"eh-asynch"` module flag: upgrades any non-`"trapping-eh"` functions in
/// the module before interprocedural optimizations run.
class LowerTrappingEHPass : public RequiredPassInfoMixin<LowerTrappingEHPass> {
public:
  LLVM_ABI PreservedAnalyses run(Module &M, ModuleAnalysisManager &AM);
};

} // namespace llvm

#endif // LLVM_TRANSFORMS_UTILS_LOWERTRAPPINGEH_H
