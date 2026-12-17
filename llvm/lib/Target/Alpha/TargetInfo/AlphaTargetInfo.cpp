//===-- AlphaTargetInfo.cpp - Alpha Target Implementation -----------------===//
//
//                     The LLVM Compiler Infrastructure
//
// This file is distributed under the University of Illinois Open Source
// License. See LICENSE.TXT for details.
//
//===----------------------------------------------------------------------===//

#include "AlphaTargetInfo.h"
#include "llvm/MC/TargetRegistry.h"
using namespace llvm;

Target &llvm::getTheAlphaTarget() {
  static Target TheAlphaTarget;
  return TheAlphaTarget;
}

Target &llvm::getTheAlpha32Target() {
  static Target TheAlpha32Target;
  return TheAlpha32Target;
}

extern "C" LLVM_ABI LLVM_EXTERNAL_VISIBILITY void LLVMInitializeAlphaTargetInfo() {
  RegisterTarget<Triple::alpha, /*HasJIT=*/false> X(
      getTheAlphaTarget(), "alpha", "Alpha (64-bit) [experimental]", "Alpha");
  RegisterTarget<Triple::alpha32, /*HasJIT=*/false> Y(
      getTheAlpha32Target(), "alpha32", "Alpha (32-bit Windows) [experimental]",
      "Alpha");
}
