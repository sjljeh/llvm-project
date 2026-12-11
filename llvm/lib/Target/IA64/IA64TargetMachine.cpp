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
// IA64CodeGenPassBuilder for LLVM 24 NPM).
//
//===----------------------------------------------------------------------===//

#include "IA64TargetMachine.h"
#include "IA64.h"
#include "IA64MachineFunctionInfo.h"
#include "IA64TargetObjectFile.h"
#include "IA64TargetTransformInfo.h"
#include "TargetInfo/IA64TargetInfo.h"
#include "llvm/CodeGen/MachineScheduler.h"
#include "llvm/CodeGen/Passes.h"
#include "llvm/CodeGen/RegisterClassInfo.h"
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

static cl::opt<bool> EnableIA64RotatingSWP(
    "ia64-enable-rotating-swp", cl::init(true), cl::Hidden,
    cl::desc("Enable IA-64 rotating-register br.ctop software pipelining"));

bool llvm::isIA64IfCvtEnabled() { return EnableIA64IfCvt; }
bool llvm::isIA64PipelinerEnabled() { return EnableIA64Pipeliner; }
bool llvm::isIA64RotatingSWPEnabled() { return EnableIA64RotatingSWP; }

extern "C" LLVM_ABI LLVM_EXTERNAL_VISIBILITY void LLVMInitializeIA64Target() {
  RegisterTargetMachine<IA64TargetMachine> X(getTheIA64Target());

  PassRegistry &PR = *PassRegistry::getPassRegistry();
  initializeIA64AsmPrinterPass(PR);
  initializeIA64DAGToDAGISelLegacyPass(PR);
  initializeIA64ParallelComparesLegacyPass(PR);
  initializeIA64SinkTrivialAddrLegacyPass(PR);
  initializeIA64RegAllocHintsLegacyPass(PR);
  initializeIA64ExpandPreSchedPseudoLegacyPass(PR);
  initializeIA64PrepareIfCvtLegacyPass(PR);
  initializeIA64CleanupIfCvtPredsLegacyPass(PR);
  initializeIA64ControlSpecLegacyPass(PR);
  initializeIA64LoadPairOptLegacyPass(PR);
  initializeIA64RSEFrameFinalizerLegacyPass(PR);
  initializeIA64RotatingSWPLegacyPass(PR);
  initializeIA64ExpandPseudoLegacyPass(PR);
  initializeIA64StopBitLegacyPass(PR);
  initializeIA64EmitRecoveryBlocksLegacyPass(PR);
  initializeIA64BundlerLegacyPass(PR);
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
      : TargetPassConfig(TM, PM) {
    if (TM.getOptLevel() != CodeGenOptLevel::None)
      substitutePass(&PostRASchedulerID, &PostMachineSchedulerID);
  }

  IA64TargetMachine &getIA64TargetMachine() const {
    return getTM<IA64TargetMachine>();
  }

  bool isMachinePipelinerEnabled() const override {
    return getOptLevel() >= CodeGenOptLevel::Default &&
           isIA64PipelinerEnabled();
  }

  void addIRPasses() override {
    addPass(createAtomicExpandLegacyPass());
    TargetPassConfig::addIRPasses();
  }

  bool addPreISel() override {
    if (getOptLevel() != CodeGenOptLevel::None)
      addPass(createHardwareLoopsLegacyPass());
    return false;
  }

  bool addInstSelector() override {
    addPass(createIA64ISelDag(getIA64TargetMachine(), getOptLevel()));
    return false;
  }

  bool addILPOpts() override {
    if (getOptLevel() != CodeGenOptLevel::None) {
      addPass(createIA64ParallelComparesPass());
      addPass(&MachineCombinerID);
      addPass(createIA64SinkTrivialAddrPass());
      addPass(createIA64RegAllocHintsPass());
    }
    return true;
  }

  void addPreSched2() override {
    addPass(createIA64ExpandPreSchedPseudoPass());
    if (getOptLevel() != CodeGenOptLevel::None && isIA64IfCvtEnabled()) {
      addPass(&HyperblockTailDupLegacyID);
      addPass(createIA64PrepareIfCvtPass());
      addPass(&IfConverterID);
      addPass(&PredicatedPromotionLegacyID);
    }
    if (getOptLevel() != CodeGenOptLevel::None) {
      addPass(&SuperblockHoistLegacyID);
      addPass(createIA64LoadPairOptPass());
      addPass(createIA64ControlSpecPass());
    }
  }

  void addPreEmitPass() override {
    addPass(createIA64RSEFrameFinalizerPass());
    if (getOptLevel() >= CodeGenOptLevel::Default &&
        isIA64RotatingSWPEnabled())
      addPass(createIA64RotatingSWPPass());
    addPass(createIA64ExpandPseudoPass());
    addPass(&BranchRelaxationPassID);
  }

  void addPreEmitPass2() override {
    addPass(createIA64StopBitPass());
    addPass(createIA64EmitRecoveryBlocksPass());
    addPass(createIA64BundlerPass());
  }
};

} // end anonymous namespace

TargetPassConfig *IA64TargetMachine::createPassConfig(PassManagerBase &PM) {
  return new IA64PassConfig(*this, PM);
}

TargetTransformInfo
IA64TargetMachine::getTargetTransformInfo(const Function &F) const {
  return TargetTransformInfo(std::make_unique<IA64TTIImpl>(this, F));
}

enum class IA64AntiDepPolicy : uint8_t {
  None,
  ScratchCritical,
  Full,
};

static IA64AntiDepPolicy classifyIA64AntiDepPolicy(const MachineFunction &MF) {
  if (MF.hasEHFunclets() || MF.empty() ||
      MF.getFunction().hasFnAttribute(Attribute::Naked))
    return IA64AntiDepPolicy::None;
  const IA64MachineFunctionInfo *IA64MFI =
      MF.getInfo<IA64MachineFunctionInfo>();
  unsigned NumIns = std::min(IA64MFI->getNumIns(), 8U);
  for (const auto &LI : MF.front().liveins()) {
    if (LI.PhysReg >= IA64::R32 && LI.PhysReg <= IA64::R39)
      NumIns = std::max(NumIns, static_cast<unsigned>(LI.PhysReg - IA64::R32) + 1);
  }
  bool EntryHasFrameSetup = false;
  bool NonEntryHasFrameSetup = false;
  bool HasExistingAllocNeed =
      IA64MFI->getHasCalls() || IA64MFI->getForceAlloc() ||
      IA64MFI->getNeedsUnatSave() || IA64MFI->getNeedsPriUnatSave() ||
      IA64MFI->getNeedsPrSave() || IA64MFI->getNeedsLcSave() ||
      IA64MFI->getNumOuts() > 0;
  for (const MachineBasicBlock &MBB : MF) {
    for (const MachineInstr &MI : MBB) {
      unsigned Opc = MI.getOpcode();
      if (Opc == IA64::PSEUDO_GETREG || Opc == IA64::PSEUDO_SETREG)
        return IA64AntiDepPolicy::None;
      if (MI.isCall() && Opc != IA64::PSEUDO_CHKSTK &&
          Opc != IA64::PSEUDO_CHKSTK_REG && Opc != IA64::PSEUDO_TAIL_CALL)
        HasExistingAllocNeed = true;
      if (MI.getFlag(MachineInstr::FrameSetup)) {
        if (&MBB == &MF.front())
          EntryHasFrameSetup = true;
        else
          NonEntryHasFrameSetup = true;
      }
      if (!HasExistingAllocNeed) {
        for (const MachineOperand &MO : MI.operands()) {
          if (!MO.isReg() || !MO.getReg().isPhysical())
            continue;
          MCRegister Reg = MO.getReg().asMCReg();
          if ((Reg >= IA64::R32 + NumIns && Reg <= IA64::R111) ||
              (Reg >= IA64::OUT0 && Reg <= IA64::OUT7)) {
            HasExistingAllocNeed = true;
            break;
          }
        }
      }
    }
  }
  // In shrink-wrapped functions and zero-alloc scratch-only leaf functions,
  // run ANTIDEP_CRITICAL strictly restricted to caller-saved scratch registers
  // (GR_SCRATCH + PR_SCRATCH) so WAW/WAR stalls break without ever forcing
  // `alloc`, touching stacked registers before prologue, or spilling CSRs.
  if ((!EntryHasFrameSetup && NonEntryHasFrameSetup) ||
      (!HasExistingAllocNeed && !EntryHasFrameSetup))
    return IA64AntiDepPolicy::ScratchCritical;
  return IA64AntiDepPolicy::Full;
}

namespace {

/// Owns a RegisterClassInfo restricted strictly to IA-64 volatile caller-saved
/// scratch registers (GR_SCRATCH + PR_SCRATCH) for CriticalAntiDepBreaker on
/// leaf and shrink-wrapped functions. Constructed before ScheduleDAGMI and
/// destroyed after ScheduleDAGMI so AntiDepBreaker's reference remains valid.
struct IA64ScratchRCIHolder {
  RegisterClassInfo ScratchRCI;
  RegisterClassInfo *SavedRCI = nullptr;
  MachineSchedContext *Ctx = nullptr;

  explicit IA64ScratchRCIHolder(MachineSchedContext *C) : Ctx(C) {
    ScratchRCI.runOnMachineFunction(*C->MF);
    const MachineRegisterInfo &MRI = C->MF->getRegInfo();
    const TargetRegisterInfo *TRI = C->MF->getSubtarget().getRegisterInfo();
    BitVector ScratchReserved = MRI.getReservedRegs();
    for (unsigned R = 1, E = TRI->getNumRegs(); R != E; ++R) {
      if (!IA64::GR_SCRATCHRegClass.contains(R) &&
          !IA64::PR_SCRATCHRegClass.contains(R))
        ScratchReserved.set(R);
    }
    ScratchRCI.updateReservedRegs(ScratchReserved);
    SavedRCI = C->RegClassInfo;
    C->RegClassInfo = &ScratchRCI;
  }

  ~IA64ScratchRCIHolder() {
    if (Ctx && SavedRCI)
      Ctx->RegClassInfo = SavedRCI;
  }
};

class IA64ScratchAntiDepScheduleDAGMI : private IA64ScratchRCIHolder,
                                        public ScheduleDAGMI {
public:
  explicit IA64ScratchAntiDepScheduleDAGMI(MachineSchedContext *C)
      : IA64ScratchRCIHolder(C),
        ScheduleDAGMI(C, std::make_unique<PostGenericScheduler>(C),
                      /*RemoveKillFlags=*/true,
                      TargetSubtargetInfo::ANTIDEP_CRITICAL) {
    // AntiDepState has bound CriticalAntiDepBreaker to ScratchRCI; restore
    // C->RegClassInfo immediately so external callers stay untouched.
    C->RegClassInfo = SavedRCI;
    SavedRCI = nullptr;
  }
};

} // end anonymous namespace

ScheduleDAGInstrs *
IA64TargetMachine::createMachineScheduler(MachineSchedContext *C) const {
  ScheduleDAGMILive *DAG = createSchedLive(C);
  DAG->addMutation(createLoadClusterDAGMutation(DAG->TII));
  DAG->addMutation(IA64Subtarget::createMacroFusionDAGMutation());
  return DAG;
}

ScheduleDAGInstrs *
IA64TargetMachine::createPostMachineScheduler(MachineSchedContext *C) const {
  const IA64Subtarget &ST = C->MF->getSubtarget<IA64Subtarget>();
  TargetSubtargetInfo::AntiDepBreakMode AntiDepMode = getPostRABreakAntiDeps();
  ScheduleDAGMI *DAG = nullptr;
  if (AntiDepMode == TargetSubtargetInfo::ANTIDEP_NONE &&
      C->MF->getRegInfo().tracksLiveness()) {
    switch (classifyIA64AntiDepPolicy(*C->MF)) {
    case IA64AntiDepPolicy::None:
      break;
    case IA64AntiDepPolicy::ScratchCritical:
      DAG = new IA64ScratchAntiDepScheduleDAGMI(C);
      break;
    case IA64AntiDepPolicy::Full:
      AntiDepMode = ST.getAntiDepBreakMode();
      break;
    }
  }
  if (!DAG) {
    DAG = new ScheduleDAGMI(C, std::make_unique<PostGenericScheduler>(C),
                            /*RemoveKillFlags=*/true, AntiDepMode);
  }
  DAG->addMutation(IA64Subtarget::createMacroFusionDAGMutation());
  DAG->addMutation(IA64Subtarget::createMemoryHazardDAGMutation());
  DAG->addMutation(IA64Subtarget::createSpecCheckDAGMutation());
  return DAG;
}

MachineFunctionInfo *IA64TargetMachine::createMachineFunctionInfo(
    BumpPtrAllocator &Allocator, const Function &F,
    const TargetSubtargetInfo *STI) const {
  return IA64MachineFunctionInfo::create<IA64MachineFunctionInfo>(Allocator, F,
                                                                  STI);
}
