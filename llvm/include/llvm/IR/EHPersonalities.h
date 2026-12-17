//===- EHPersonalities.h - Compute EH-related information -----------------===//
//
// Part of the LLVM Project, under the Apache License v2.0 with LLVM Exceptions.
// See https://llvm.org/LICENSE.txt for license information.
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
//
//===----------------------------------------------------------------------===//

#ifndef LLVM_IR_EHPERSONALITIES_H
#define LLVM_IR_EHPERSONALITIES_H

#include "llvm/ADT/DenseMap.h"
#include "llvm/ADT/SmallPtrSet.h"
#include "llvm/ADT/StringRef.h"
#include "llvm/ADT/TinyPtrVector.h"
#include "llvm/Support/Compiler.h"

namespace llvm {
class AllocaInst;
class BasicBlock;
class CallBase;
class Function;
class Instruction;
class Triple;
class Value;

/// Marks a function whose noexcept contract is enforced by MSVC C++ EH
/// metadata (__CxxFrameHandler3 / __CxxFrameHandler4). This is distinct from
/// generic nounwind, which optimizations can infer.
inline constexpr StringLiteral MSVCXXNoexceptAttr = "msvc-cxx-eh-noexcept";

enum class EHPersonality {
  Unknown,
  GNU_Ada,
  GNU_C,
  GNU_C_SjLj,
  GNU_CXX,
  GNU_CXX_SjLj,
  GNU_ObjC,
  MSVC_X86SEH,
  MSVC_TableSEH,
  MSVC_CXX,
  CoreCLR,
  Rust,
  Wasm_CXX,
  XL_CXX,
  ZOS_CXX,
  Wasm_D
};

/// See if the given exception handling personality function is one
/// that we understand.  If so, return a description of it; otherwise return
/// Unknown.
LLVM_ABI EHPersonality classifyEHPersonality(const Value *Pers);

/// Returns true if \p Pers is the compact x64 Microsoft C++ personality.
LLVM_ABI bool isMSVCXXFrameHandler4(const Value *Pers);

/// Returns true if \p Pers is an MSVC noexcept SEH personality
/// (__C_specific_handler_noexcept, _except_handler3_noexcept, or
/// _except_handler4_noexcept).
LLVM_ABI bool isNoexceptSEHPersonality(const Value *Pers);

LLVM_ABI StringRef getEHPersonalityName(EHPersonality Pers);

LLVM_ABI EHPersonality getDefaultEHPersonality(const Triple &T);

/// Returns true if asynchronous exception ranges must be emitted for \p F.
LLVM_ABI bool usesAsynchronousEH(const Function &F);

/// Returns true if \p I is an SEH asynchronous scope boundary intrinsic
/// (llvm.seh.{try,scope}.{begin,end}).
LLVM_ABI bool isSEHScopeBoundary(const Instruction &I);

/// Returns true if \p I may raise a hardware/asynchronous exception under
/// /EHa / SEH (memory accesses, atomics, integer division/remainder, trapping
/// floating-point operations, or calls other than non-faulting intrinsics).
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
LLVM_ABI bool isAllocaObservableInAsyncEH(
    const AllocaInst &AI,
    const SmallPtrSetImpl<const BasicBlock *> *EHReachable = nullptr);
inline bool isAllocaObservableInAsyncEH(
    const AllocaInst &AI,
    const SmallPtrSetImpl<const BasicBlock *> &EHReachable) {
  return isAllocaObservableInAsyncEH(AI, &EHReachable);
}

/// Returns true if this personality function catches asynchronous
/// exceptions.
inline bool isAsynchronousEHPersonality(EHPersonality Pers) {
  // The two SEH personality functions can catch asynch exceptions. We assume
  // unknown personalities don't catch asynch exceptions.
  switch (Pers) {
  case EHPersonality::MSVC_X86SEH:
  case EHPersonality::MSVC_TableSEH:
    return true;
  default:
    return false;
  }
  llvm_unreachable("invalid enum");
}

/// Returns true if this is a personality function that invokes
/// handler funclets (which must return to it).
inline bool isFuncletEHPersonality(EHPersonality Pers) {
  switch (Pers) {
  case EHPersonality::MSVC_CXX:
  case EHPersonality::MSVC_X86SEH:
  case EHPersonality::MSVC_TableSEH:
  case EHPersonality::CoreCLR:
    return true;
  default:
    return false;
  }
  llvm_unreachable("invalid enum");
}

/// Returns true if this personality uses scope-style EH IR instructions:
/// catchswitch, catchpad/ret, and cleanuppad/ret.
inline bool isScopedEHPersonality(EHPersonality Pers) {
  switch (Pers) {
  case EHPersonality::MSVC_CXX:
  case EHPersonality::MSVC_X86SEH:
  case EHPersonality::MSVC_TableSEH:
  case EHPersonality::CoreCLR:
  case EHPersonality::Wasm_CXX:
  case EHPersonality::Wasm_D:
    return true;
  default:
    return false;
  }
  llvm_unreachable("invalid enum");
}

/// Return true if this personality may be safely removed if there
/// are no invoke instructions remaining in the current function.
inline bool isNoOpWithoutInvoke(EHPersonality Pers) {
  switch (Pers) {
  case EHPersonality::Unknown:
    return false;
  // All known personalities currently have this behavior
  default:
    return true;
  }
  llvm_unreachable("invalid enum");
}

/// Return true if \p CB may throw a C++ exception that must be intercepted by
/// an enclosing function's MSVC C++ EH noexcept metadata. Call sites inside a
/// noexcept (nounwind) function may carry a call-site nounwind attribute even
/// when the callee can throw, so this inspects the callee as well.
LLVM_ABI bool mayThrowInMSVCXXNoexcept(const CallBase &CB);

/// Return true if \p Name is the original MSVC C++ personality used by
/// Windows NT 4.0 on Alpha, MIPS, and PowerPC (__CxxFrameHandler on MIPS and
/// PowerPC, _CxxFrameHandler on Alpha).
inline bool isLegacyMSVCCXXPersonalityName(StringRef Name) {
  return Name == "__CxxFrameHandler" || Name == "_CxxFrameHandler";
}

/// Return true if \p F contains any dynamic alloca not used with `inalloca`.
/// WinEH funclets cannot safely host such allocas because their frame pointer
/// belongs to the parent function and their outgoing call frame is pre-reserved
/// in the funclet prologue.
LLVM_ABI bool hasNonInAllocaDynamicAlloca(const Function &F);

LLVM_ABI bool canSimplifyInvokeNoUnwind(const Function *F);

typedef TinyPtrVector<BasicBlock *> ColorVector;

/// If an EH funclet personality is in use (see isFuncletEHPersonality),
/// this will recompute which blocks are in which funclet. It is possible that
/// some blocks are in multiple funclets. Consider this analysis to be
/// expensive.
LLVM_ABI DenseMap<BasicBlock *, ColorVector> colorEHFunclets(Function &F);

} // end namespace llvm

#endif // LLVM_IR_EHPERSONALITIES_H
