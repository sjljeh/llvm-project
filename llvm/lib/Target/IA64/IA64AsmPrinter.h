//===-- IA64AsmPrinter.h - IA-64 LLVM Assembly Printer ----------*- C++ -*-===//
//
// Part of the LLVM Project, under the Apache License v2.0 with LLVM Exceptions.
// See https://llvm.org/LICENSE.txt for license information.
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
//
//===----------------------------------------------------------------------===//
//
// Declares the LLVM 24 New Pass Manager (NPM) AsmPrinter wrapper passes for
// the Intel Itanium (IA-64) backend.
//
//===----------------------------------------------------------------------===//

#ifndef LLVM_LIB_TARGET_IA64_IA64ASMPRINTER_H
#define LLVM_LIB_TARGET_IA64_IA64ASMPRINTER_H

#include "llvm/CodeGen/MachineFunctionAnalysisManager.h"
#include "llvm/IR/Analysis.h"
#include "llvm/IR/Module.h"
#include "llvm/IR/PassManager.h"

namespace llvm {

class IA64AsmPrinterBeginPass
    : public RequiredPassInfoMixin<IA64AsmPrinterBeginPass> {
public:
  PreservedAnalyses run(Module &M, ModuleAnalysisManager &MAM);
};

class IA64AsmPrinterPass : public RequiredPassInfoMixin<IA64AsmPrinterPass> {
public:
  PreservedAnalyses run(MachineFunction &MF,
                        MachineFunctionAnalysisManager &MFAM);
};

class IA64AsmPrinterEndPass
    : public RequiredPassInfoMixin<IA64AsmPrinterEndPass> {
public:
  PreservedAnalyses run(Module &M, ModuleAnalysisManager &MAM);
};

} // end namespace llvm

#endif // LLVM_LIB_TARGET_IA64_IA64ASMPRINTER_H
