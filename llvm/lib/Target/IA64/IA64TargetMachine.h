//===-- IA64TargetMachine.h - Define TargetMachine for IA-64 ----*- C++ -*-===//
//
// Part of the LLVM Project, under the Apache License v2.0 with LLVM Exceptions.
// See https://llvm.org/LICENSE.txt for license information.
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
//
//===----------------------------------------------------------------------===//
//
// This file declares the IA-64 (Intel Itanium) specific subclass of
// CodeGenTargetMachineImpl.
//
//===----------------------------------------------------------------------===//

#ifndef LLVM_LIB_TARGET_IA64_IA64TARGETMACHINE_H
#define LLVM_LIB_TARGET_IA64_IA64TARGETMACHINE_H

#include "llvm/CodeGen/CodeGenTargetMachineImpl.h"
#include <memory>
#include <optional>
#include <string>

namespace llvm {

class TargetLoweringObjectFile;

class IA64TargetMachine : public CodeGenTargetMachineImpl {
  std::unique_ptr<TargetLoweringObjectFile> TLOF;

public:
  IA64TargetMachine(const Target &T, const Triple &TT, StringRef CPU,
                    StringRef FS, const TargetOptions &Options,
                    std::optional<Reloc::Model> RM,
                    std::optional<CodeModel::Model> CM, CodeGenOptLevel OL,
                    bool JIT);
  ~IA64TargetMachine() override;

  TargetLoweringObjectFile *getObjFileLowering() const override {
    return TLOF.get();
  }

  /// Return the canonical LLVM DataLayout string for the given IA-64 triple
  /// (Windows COFF LLP64 vs. ELF LP64).
  static std::string computeDataLayout(const Triple &TT);
};

} // end namespace llvm

#endif // LLVM_LIB_TARGET_IA64_IA64TARGETMACHINE_H
