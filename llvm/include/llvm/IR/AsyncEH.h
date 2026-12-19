//===- llvm/IR/AsyncEH.h - Asynchronous EH Scope Helpers --------*- C++ -*-===//
//
// Part of the LLVM Project, under the Apache License v2.0 with LLVM Exceptions.
// See https://llvm.org/LICENSE.txt for license information.
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
//
//===----------------------------------------------------------------------===//
//
// Helpers for identifying functions with asynchronous EH scopes (/EHa or
// explicit Windows SEH __try/__finally scope markers) for WinEH table
// generation and MachineIR scope-state preservation.
//
//===----------------------------------------------------------------------===//

#ifndef LLVM_IR_ASYNCEH_H
#define LLVM_IR_ASYNCEH_H

#include "llvm/Support/Compiler.h"

namespace llvm {
class Function;
class Instruction;

/// Returns true if asynchronous exception scopes (/EHa or explicit SEH
/// __try/__finally scope markers) apply to \p F.
LLVM_ABI bool usesAsynchronousEH(const Function &F);

/// Returns true if \p I is an SEH asynchronous scope boundary intrinsic
/// (llvm.seh.{try,scope}.{begin,end}).
LLVM_ABI bool isSEHScopeBoundary(const Instruction &I);

/// Return true if \p F contains any dynamic alloca not used with `inalloca`.
/// WinEH funclets cannot safely host such allocas because their frame pointer
/// belongs to the parent function and their outgoing call frame is pre-reserved
/// in the funclet prologue.
LLVM_ABI bool hasNonInAllocaDynamicAlloca(const Function &F);

} // namespace llvm

#endif // LLVM_IR_ASYNCEH_H
