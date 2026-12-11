//===-- IA64CodeGenPassBuilder.cpp - IA-64 LLVM 24 NPM CodeGen Pipeline ---===//
//
// Part of the LLVM Project, under the Apache License v2.0 with LLVM Exceptions.
// See https://llvm.org/LICENSE.txt for license information.
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
//
//===----------------------------------------------------------------------===//
//
// Implements the native LLVM 24 New Pass Manager (NPM) CodeGenPassBuilder for
// Intel Itanium (IA-64), maintaining 1:1 parity with the Legacy IA64PassConfig.
//
//===----------------------------------------------------------------------===//

#include "IA64.h"
#include "IA64AsmPrinter.h"
#include "IA64TargetMachine.h"
#include "llvm/CodeGen/AtomicExpand.h"
#include "llvm/CodeGen/BranchRelaxation.h"
#include "llvm/CodeGen/HardwareLoops.h"
#include "llvm/CodeGen/HyperblockTailDup.h"
#include "llvm/CodeGen/IfConversion.h"
#include "llvm/CodeGen/MachineCombiner.h"
#include "llvm/CodeGen/PredicatedPromotion.h"
#include "llvm/CodeGen/SuperblockHoist.h"
#include "llvm/IR/PassInstrumentation.h"
#include "llvm/Passes/CodeGenPassBuilder.h"
#include "llvm/Passes/PassBuilder.h"
#include "llvm/Target/CGPassBuilderOption.h"

using namespace llvm;

namespace {

class IA64CodeGenPassBuilder : public CodeGenPassBuilder {
  using Base = CodeGenPassBuilder;

  IA64TargetMachine &getTM() const {
    return static_cast<IA64TargetMachine &>(TM);
  }

public:
  explicit IA64CodeGenPassBuilder(IA64TargetMachine &TM,
                                   const CGPassBuilderOption &Opts,
                                   PassInstrumentationCallbacks *PIC)
      : CodeGenPassBuilder(TM, Opts, PIC) {}

protected:
  bool isMachinePipelinerEnabled() const override {
    return getOptLevel() >= CodeGenOptLevel::Default &&
           isIA64PipelinerEnabled();
  }
  void addIRPasses(PassManagerWrapper &PMW) override;
  void addPreISel(PassManagerWrapper &PMW) override;
  Error addInstSelector(PassManagerWrapper &PMW) override;
  void addILPOpts(PassManagerWrapper &PMW) override;
  void addPreSched2(PassManagerWrapper &PMW) override;
  void addPreEmitPass(PassManagerWrapper &PMW) override;
  void addPreEmitPass2(PassManagerWrapper &PMW) override;
  void addAsmPrinterBegin(PassManagerWrapper &PMW) override;
  void addAsmPrinter(PassManagerWrapper &PMW) override;
  void addAsmPrinterEnd(PassManagerWrapper &PMW) override;
};

} // end anonymous namespace

void IA64CodeGenPassBuilder::addIRPasses(PassManagerWrapper &PMW) {
  addFunctionPass(AtomicExpandPass(getTM()), PMW);
  Base::addIRPasses(PMW);
}

void IA64CodeGenPassBuilder::addPreISel(PassManagerWrapper &PMW) {
  if (getOptLevel() != CodeGenOptLevel::None)
    addFunctionPass(HardwareLoopsPass(), PMW);
}

Error IA64CodeGenPassBuilder::addInstSelector(PassManagerWrapper &PMW) {
  addMachineFunctionPass(IA64DAGToDAGISelPass(getTM(), TM.getOptLevel()), PMW);
  return Error::success();
}

void IA64CodeGenPassBuilder::addILPOpts(PassManagerWrapper &PMW) {
  if (getOptLevel() != CodeGenOptLevel::None) {
    addMachineFunctionPass(IA64ParallelComparesPass(), PMW);
    addMachineFunctionPass(MachineCombinerPass(), PMW);
    addMachineFunctionPass(IA64SinkTrivialAddrPass(), PMW);
    addMachineFunctionPass(IA64RegAllocHintsPass(), PMW);
  }
}

void IA64CodeGenPassBuilder::addPreSched2(PassManagerWrapper &PMW) {
  addMachineFunctionPass(IA64ExpandPreSchedPseudoPass(), PMW);
  if (getOptLevel() != CodeGenOptLevel::None && isIA64IfCvtEnabled()) {
    addMachineFunctionPass(HyperblockTailDupPass(), PMW);
    addMachineFunctionPass(IA64PrepareIfCvtPass(), PMW);
    addMachineFunctionPass(IfConverterPass(), PMW);
    addMachineFunctionPass(PredicatedPromotionPass(), PMW);
  }
  if (getOptLevel() != CodeGenOptLevel::None) {
    addMachineFunctionPass(SuperblockHoistPass(), PMW);
    addMachineFunctionPass(IA64LoadPairOptPass(), PMW);
    addMachineFunctionPass(IA64ControlSpecPass(), PMW);
    addMachineFunctionPass(IA64DataSpecPass(), PMW);
  }
}

void IA64CodeGenPassBuilder::addPreEmitPass(PassManagerWrapper &PMW) {
  addMachineFunctionPass(IA64RSEFrameFinalizerPass(), PMW);
  if (getOptLevel() >= CodeGenOptLevel::Default && isIA64RotatingSWPEnabled())
    addMachineFunctionPass(IA64RotatingSWPPass(), PMW);
  addMachineFunctionPass(IA64ExpandPseudoPass(), PMW);
  addMachineFunctionPass(BranchRelaxationPass(), PMW);
}

void IA64CodeGenPassBuilder::addPreEmitPass2(PassManagerWrapper &PMW) {
  addMachineFunctionPass(IA64StopBitPass(), PMW);
  addMachineFunctionPass(IA64EmitRecoveryBlocksPass(), PMW);
  addMachineFunctionPass(IA64BundlerPass(), PMW);
}

void IA64CodeGenPassBuilder::addAsmPrinterBegin(PassManagerWrapper &PMW) {
  addModulePass(IA64AsmPrinterBeginPass(), PMW, /*Force=*/true);
}

void IA64CodeGenPassBuilder::addAsmPrinter(PassManagerWrapper &PMW) {
  addMachineFunctionPass(IA64AsmPrinterPass(), PMW);
}

void IA64CodeGenPassBuilder::addAsmPrinterEnd(PassManagerWrapper &PMW) {
  addModulePass(IA64AsmPrinterEndPass(), PMW, /*Force=*/true);
}

void IA64TargetMachine::registerPassBuilderCallbacks(PassBuilder &PB) {
#define GET_PASS_REGISTRY "IA64PassRegistry.def"
#include "llvm/Passes/TargetPassRegistry.inc"
}

Error IA64TargetMachine::buildCodeGenPipeline(
    ModulePassManager &MPM, ModuleAnalysisManager &MAM, raw_pwrite_stream &Out,
    raw_pwrite_stream *DwoOut, CodeGenFileType FileType,
    const CGPassBuilderOption &Opt, MCContext &Ctx,
    PassInstrumentationCallbacks *PIC) {
  CGPassBuilderOption LocalOpt = Opt;
  if (getOptLevel() != CodeGenOptLevel::None)
    LocalOpt.MISchedPostRA = true;
  auto CGPB = IA64CodeGenPassBuilder(*this, LocalOpt, PIC);
  return CGPB.buildPipeline(MPM, MAM, Out, DwoOut, FileType, Ctx);
}
