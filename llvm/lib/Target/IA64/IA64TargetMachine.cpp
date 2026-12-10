//===-- IA64TargetMachine.cpp - Define TargetMachine for IA-64 ------------===//
//
// Part of the LLVM Project, under the Apache License v2.0 with LLVM Exceptions.
// See https://llvm.org/LICENSE.txt for license information.
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
//
//===----------------------------------------------------------------------===//
//
// Implements the IA-64 (Intel Itanium) TargetMachine skeleton.
//
//===----------------------------------------------------------------------===//

#include "IA64TargetMachine.h"
#include "TargetInfo/IA64TargetInfo.h"
#include "llvm/CodeGen/TargetLoweringObjectFileImpl.h"
#include "llvm/MC/TargetRegistry.h"
#include "llvm/Support/Compiler.h"

using namespace llvm;

extern "C" LLVM_ABI LLVM_EXTERNAL_VISIBILITY void LLVMInitializeIA64Target() {
  RegisterTargetMachine<IA64TargetMachine> X(getTheIA64Target());
}

static Reloc::Model getEffectiveRelocModel(std::optional<Reloc::Model> RM) {
  return RM.value_or(Reloc::Static);
}

static std::unique_ptr<TargetLoweringObjectFile> createTLOF(const Triple &TT) {
  if (TT.isOSBinFormatCOFF())
    return std::make_unique<TargetLoweringObjectFileCOFF>();
  return std::make_unique<TargetLoweringObjectFileELF>();
}

std::string IA64TargetMachine::computeDataLayout(const Triple &TT) {
  // Windows IA-64 uses LLP64 with 64-bit IEEE double long double and COFF
  // mangling (m:w); ELF IA-64 uses LP64 with 80-bit extended long double
  // aligned to 16 bytes (f80:128) and ELF mangling (m:e).
  if (TT.isOSBinFormatCOFF())
    return "e-m:w-p:64:64-i64:64-i128:128-n64-S128";
  return "e-m:e-p:64:64-i64:64-i128:128-f80:128-n64-S128";
}

IA64TargetMachine::IA64TargetMachine(const Target &T, const Triple &TT,
                                     StringRef CPU, StringRef FS,
                                     const TargetOptions &Options,
                                     std::optional<Reloc::Model> RM,
                                     std::optional<CodeModel::Model> CM,
                                     CodeGenOptLevel OL, bool /*JIT*/)
    : CodeGenTargetMachineImpl(T, TT, CPU, FS, Options,
                               getEffectiveRelocModel(RM),
                               getEffectiveCodeModel(CM, CodeModel::Small), OL),
      TLOF(createTLOF(TT)) {
  initAsmInfo();
}

IA64TargetMachine::~IA64TargetMachine() = default;
