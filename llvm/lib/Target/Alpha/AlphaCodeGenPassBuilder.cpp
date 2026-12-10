//===----------------------------------------------------------------------===//
//
// Part of the LLVM Project, under the Apache License v2.0 with LLVM Exceptions.
// See https://llvm.org/LICENSE.txt for license information.
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
//
//===----------------------------------------------------------------------===//

#include "Alpha.h"
#include "AlphaAsmPrinter.h"
#include "AlphaTargetMachine.h"
#include "llvm/CodeGen/AtomicExpand.h"
#include "llvm/CodeGen/EarlyIfConversion.h"
#include "llvm/CodeGen/MachineCombiner.h"
#include "llvm/IR/PassInstrumentation.h"
#include "llvm/Passes/CodeGenPassBuilder.h"
#include "llvm/Passes/PassBuilder.h"
#include "llvm/Target/CGPassBuilderOption.h"

using namespace llvm;

namespace {

class AlphaCodeGenPassBuilder : public CodeGenPassBuilder {
  using Base = CodeGenPassBuilder;

  AlphaTargetMachine &getTM() const {
    return static_cast<AlphaTargetMachine &>(TM);
  }

public:
  explicit AlphaCodeGenPassBuilder(AlphaTargetMachine &TM,
                                   const CGPassBuilderOption &Opts,
                                   PassInstrumentationCallbacks *PIC)
      : CodeGenPassBuilder(TM, Opts, PIC) {
    Opt.EnableTailMerge = false;
    Opt.MISchedPostRA = true;
  }

protected:
  void addIRPasses(PassManagerWrapper &PMW) override;
  void addPreISel(PassManagerWrapper &PMW) override;
  Error addInstSelector(PassManagerWrapper &PMW) override;
  void addILPOpts(PassManagerWrapper &PMW) override;
  void addPreEmitPass(PassManagerWrapper &PMW) override;
  void addPreEmitPass2(PassManagerWrapper &PMW) override;
  void addAsmPrinterBegin(PassManagerWrapper &PMW) override;
  void addAsmPrinter(PassManagerWrapper &PMW) override;
  void addAsmPrinterEnd(PassManagerWrapper &PMW) override;
};

} // namespace

void AlphaCodeGenPassBuilder::addIRPasses(PassManagerWrapper &PMW) {
  addFunctionPass(AtomicExpandPass(getTM()), PMW);
  Base::addIRPasses(PMW);
}

void AlphaCodeGenPassBuilder::addPreISel(PassManagerWrapper &PMW) {
  if (TM.getTargetTriple().isOSWindows() &&
      !TM.getTargetTriple().usesNTRISCTableUnwind())
    addFunctionPass(AlphaWinEHStatePass(), PMW);
}

Error AlphaCodeGenPassBuilder::addInstSelector(PassManagerWrapper &PMW) {
  addMachineFunctionPass(AlphaDAGToDAGISelPass(getTM()), PMW);
  return Error::success();
}

void AlphaCodeGenPassBuilder::addILPOpts(PassManagerWrapper &PMW) {
  addMachineFunctionPass(EarlyIfConverterPass(), PMW);
  addMachineFunctionPass(MachineCombinerPass(), PMW);
}

void AlphaCodeGenPassBuilder::addPreEmitPass(PassManagerWrapper &PMW) {
  addMachineFunctionPass(AlphaExpandPseudoPass(), PMW);
}

void AlphaCodeGenPassBuilder::addPreEmitPass2(PassManagerWrapper &PMW) {
  // Lower the COND_BRANCH pseudos at every optimization level; late
  // optimization does not run at -O0. These passes depend on the final block
  // order, so they run after FuncletLayout: alignment nops after a funclet
  // return would otherwise hide it from EH scope analysis.
  addMachineFunctionPass(AlphaBranchSelectorPass(), PMW);
  addMachineFunctionPass(AlphaTrapShadowPass(), PMW);
  addMachineFunctionPass(AlphaLLRPPass(), PMW);
}

void AlphaCodeGenPassBuilder::addAsmPrinterBegin(PassManagerWrapper &PMW) {
  addModulePass(AlphaAsmPrinterBeginPass(), PMW, /*Force=*/true);
}

void AlphaCodeGenPassBuilder::addAsmPrinter(PassManagerWrapper &PMW) {
  addMachineFunctionPass(AlphaAsmPrinterPass(), PMW);
}

void AlphaCodeGenPassBuilder::addAsmPrinterEnd(PassManagerWrapper &PMW) {
  addModulePass(AlphaAsmPrinterEndPass(), PMW, /*Force=*/true);
}

void AlphaTargetMachine::registerPassBuilderCallbacks(PassBuilder &PB) {
#define GET_PASS_REGISTRY "AlphaPassRegistry.def"
#include "llvm/Passes/TargetPassRegistry.inc"
}

Error AlphaTargetMachine::buildCodeGenPipeline(
    ModulePassManager &MPM, ModuleAnalysisManager &MAM, raw_pwrite_stream &Out,
    raw_pwrite_stream *DwoOut, CodeGenFileType FileType,
    const CGPassBuilderOption &Opt, MCContext &Ctx,
    PassInstrumentationCallbacks *PIC) {
  auto CGPB = AlphaCodeGenPassBuilder(*this, Opt, PIC);
  return CGPB.buildPipeline(MPM, MAM, Out, DwoOut, FileType, Ctx);
}
