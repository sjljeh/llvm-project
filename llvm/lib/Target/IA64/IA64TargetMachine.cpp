//===-- IA64TargetMachine.cpp - Define TargetMachine for IA-64 ------------===//
//
// Part of the LLVM Project, under the Apache License v2.0 with LLVM Exceptions.
// See https://llvm.org/LICENSE.txt for license information.
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
//
//===----------------------------------------------------------------------===//
//
// Implements the IA-64 (Intel Itanium) TargetMachine, subtarget caching,
// TargetLoweringObjectFile selection, and Legacy PassConfig (paired 1:1 with
// IA64CodeGenPassBuilder for NPM).
//
//===----------------------------------------------------------------------===//

#include "IA64TargetMachine.h"
#include "IA64.h"
#include "IA64MachineFunctionInfo.h"
#include "IA64TargetObjectFile.h"
#include "IA64TargetTransformInfo.h"
#include "TargetInfo/IA64TargetInfo.h"
#include "llvm/CodeGen/Passes.h"
#include "llvm/CodeGen/TargetPassConfig.h"
#include "llvm/IR/Function.h"
#include "llvm/IR/LegacyPassManager.h"
#include "llvm/MC/TargetRegistry.h"
#include "llvm/PassRegistry.h"
#include "llvm/Support/CommandLine.h"
#include "llvm/Support/Compiler.h"

using namespace llvm;

static cl::opt<bool> EnableIA64IfCvt(
    "ia64-enable-ifcvt", cl::init(true), cl::Hidden,
    cl::desc("Enable IA-64 post-RA if-conversion (EPIC predication)"));

static cl::opt<bool> EnableIA64Pipeliner(
    "ia64-enable-pipeliner", cl::init(true), cl::Hidden,
    cl::desc("Enable IA-64 MachinePipeliner (Swing Modulo Scheduling)"));

static cl::opt<bool> EnableIA64HardwareLoops(
    "ia64-hardware-loops", cl::init(true), cl::Hidden,
    cl::desc("Enable IA-64 hardware counted loops (ar.lc + br.cloop)"));

bool llvm::isIA64IfCvtEnabled() { return EnableIA64IfCvt; }
bool llvm::isIA64PipelinerEnabled() { return EnableIA64Pipeliner; }
bool llvm::isIA64HardwareLoopsEnabled() { return EnableIA64HardwareLoops; }

extern "C" LLVM_ABI LLVM_EXTERNAL_VISIBILITY void LLVMInitializeIA64Target() {
  RegisterTargetMachine<IA64TargetMachine> X(getTheIA64Target());

  PassRegistry &PR = *PassRegistry::getPassRegistry();
  initializeIA64AsmPrinterPass(PR);
  initializeIA64SIMDOptLegacyPassPass(PR);
  initializeIA64DAGToDAGISelLegacyPass(PR);
  initializeIA64OptExtLegacyPass(PR);
  initializeIA64PostIncFoldLegacyPass(PR);
  initializeIA64PrepareIfCvtLegacyPass(PR);
  initializeIA64RSEFrameFinalizerLegacyPass(PR);
  initializeIA64ExpandPseudoLegacyPass(PR);
  initializeIA64VLIWBundlerSchedulerLegacyPass(PR);
}

static Reloc::Model getEffectiveRelocModel(std::optional<Reloc::Model> RM) {
  return RM.value_or(Reloc::Static);
}

static std::unique_ptr<TargetLoweringObjectFile> createTLOF(const Triple &TT) {
  if (TT.isOSBinFormatCOFF())
    return std::make_unique<IA64WinCOFFTargetObjectFile>();
  return std::make_unique<IA64ELFTargetObjectFile>();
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

const IA64Subtarget *
IA64TargetMachine::getSubtargetImpl(const Function &F) const {
  Attribute CPUAttr = F.getFnAttribute("target-cpu");
  Attribute TuneAttr = F.getFnAttribute("tune-cpu");
  Attribute FSAttr = F.getFnAttribute("target-features");
  std::string CPU =
      CPUAttr.isValid() ? CPUAttr.getValueAsString().str() : TargetCPU;
  std::string TuneCPU =
      TuneAttr.isValid() ? TuneAttr.getValueAsString().str() : CPU;
  std::string FS =
      FSAttr.isValid() ? FSAttr.getValueAsString().str() : TargetFS;

  // On IA-64 official function descriptor ABIs (Itanium SCRA Section 5.3.6),
  // function descriptors reside in read-only descriptor tables; enable
  // invariant descriptor loads at -O1+ (overridable via
  // -mattr=-invariant-function-descriptors for dynamic trampoline workloads).
  if (getOptLevel() != CodeGenOptLevel::None) {
    if (!FS.empty())
      FS = "+invariant-function-descriptors," + FS;
    else
      FS = "+invariant-function-descriptors";
  }

  std::string Key = CPU;
  Key.push_back('\0');
  Key += TuneCPU;
  Key.push_back('\0');
  Key += FS;
  auto &I = SubtargetMap[Key];
  if (!I)
    I = std::make_unique<IA64Subtarget>(TargetTriple, CPU, TuneCPU, FS, *this);
  return I.get();
}

namespace {

class IA64PassConfig : public TargetPassConfig {
public:
  IA64PassConfig(IA64TargetMachine &TM, PassManagerBase &PM)
      : TargetPassConfig(TM, PM) {}

  IA64TargetMachine &getIA64TargetMachine() const {
    return getTM<IA64TargetMachine>();
  }

  bool isMachinePipelinerEnabled() const override {
    return getOptLevel() >= CodeGenOptLevel::Default &&
           isIA64PipelinerEnabled();
  }

  void addIRPasses() override {
    addPass(createAtomicExpandLegacyPass());
    if (getOptLevel() != CodeGenOptLevel::None)
      addPass(createIA64SIMDOptPass());
    TargetPassConfig::addIRPasses();
  }

  bool addPreISel() override {
    if (getOptLevel() != CodeGenOptLevel::None && isIA64HardwareLoopsEnabled())
      addPass(createHardwareLoopsLegacyPass());
    return false;
  }

  bool addInstSelector() override {
    addPass(createIA64ISelDag(getIA64TargetMachine(), getOptLevel()));
    return false;
  }

  bool addILPOpts() override {
    if (getOptLevel() != CodeGenOptLevel::None) {
      addPass(createIA64OptExtPass());
      return true;
    }
    return false;
  }

  void addPreRegAlloc() override {
    if (getOptLevel() != CodeGenOptLevel::None) {
      addPass(createMachineRegionSchedulerPass());
      addPass(createIA64PostIncFoldPass());
    }
  }

  void addPreSched2() override {
    if (getOptLevel() != CodeGenOptLevel::None && isIA64IfCvtEnabled()) {
      addPass(createIA64PrepareIfCvtPass());
      addPass(&IfConverterID);
      addPass(&MachinePredicateRenamerID);
    }
  }

  void addPreEmitPass() override {
    addPass(createIA64RSEFrameFinalizerPass());
    addPass(createIA64ExpandPseudoPass());
  }

  void addPreEmitPass2() override {
    addPass(createIA64VLIWBundlerSchedulerPass());
  }
};

} // end anonymous namespace

TargetTransformInfo
IA64TargetMachine::getTargetTransformInfo(const Function &F) const {
  return TargetTransformInfo(std::make_unique<IA64TTIImpl>(this, F));
}

TargetPassConfig *IA64TargetMachine::createPassConfig(PassManagerBase &PM) {
  return new IA64PassConfig(*this, PM);
}

MachineFunctionInfo *IA64TargetMachine::createMachineFunctionInfo(
    BumpPtrAllocator &Allocator, const Function &F,
    const TargetSubtargetInfo *STI) const {
  return IA64MachineFunctionInfo::create<IA64MachineFunctionInfo>(Allocator, F,
                                                                  STI);
}
