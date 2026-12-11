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
#include "MCTargetDesc/IA64BaseInfo.h"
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

static cl::opt<bool> EnableIA64ScratchAntiDep(
    "ia64-postra-scratch-antidep", cl::init(true), cl::Hidden,
    cl::desc("Enable scratch-restricted post-RA ANTIDEP_ALL on IA-64"));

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
  initializeIA64DataSpecLegacyPass(PR);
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
      addPass(createIA64DataSpecPass());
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

static bool shouldUseIA64ScratchAntiDep(const MachineFunction &MF) {
  if (MF.hasEHFunclets() || MF.empty() ||
      MF.getFunction().hasFnAttribute(Attribute::Naked))
    return false;
  for (const MachineBasicBlock &MBB : MF) {
    for (const MachineInstr &MI : MBB) {
      unsigned Opc = MI.getOpcode();
      if (Opc == IA64::PSEUDO_GETREG || Opc == IA64::PSEUDO_SETREG)
        return false;
    }
  }
  return true;
}

namespace {

/// IA-64 Post-RA scheduling strategy extending PostGenericScheduler with
/// pseudo-aware EPIC M/I/B slot complementarity, universal critical-path
/// height priority, compare-to-branch tie-breaking, and tail-bundle anti-spill.
class IA64PostRASchedStrategy : public PostGenericScheduler {
  unsigned CurCycle = ~0U;
  unsigned MCnt = 0;
  unsigned ICnt = 0;
  unsigned ACnt = 0;
  unsigned FCnt = 0;
  unsigned BCnt = 0;
  unsigned XCnt = 0;
  unsigned IssueWidth = 6;
  unsigned RemainingOps = 0;
  bool RegionEndsWithExitBr = false;
  BitVector FeedsExitBranch;

  static IA64::UnitKind getUnitKindForMI(const MachineInstr *MI) {
    if (!MI || MI->isDebugInstr() || MI->isMetaInstruction())
      return IA64::UnitNone;
    if (MI->isPseudo()) {
      switch (MI->getOpcode()) {
      case IA64::PSEUDO_CHK_S_INT:
      case IA64::PSEUDO_CHK_S_CHAIN2_INT:
      case IA64::PSEUDO_CHK_S_GROUP_INT:
      case IA64::PSEUDO_GP_RESTORE:
      case IA64::PSEUDO_GP_SAVE:
      case IA64::PSEUDO_SP_SAVE:
      case IA64::PSEUDO_SP_RESTORE:
        return IA64::UnitA;
      case IA64::PSEUDO_CHK_S_FP:
      case IA64::PSEUDO_CHK_S_CHAIN2_FP:
      case IA64::PSEUDO_CHK_S_GROUP_FP:
      case IA64::PSEUDO_UNAT_SAVE:
      case IA64::PSEUDO_UNAT_RESTORE:
      case IA64::PSEUDO_PRIUNAT_SAVE:
      case IA64::PSEUDO_PRIUNAT_RESTORE:
      case IA64::PSEUDO_LOAD_GLOBAL_ADDR:
      case IA64::PSEUDO_LOAD_FPTR:
        return IA64::UnitM;
      case IA64::PSEUDO_MOV_IMM64:
      case IA64::PSEUDO_CALL_LONG:
      case IA64::PSEUDO_CHKSTK:
      case IA64::PSEUDO_CHKSTK_REG:
        return IA64::UnitX;
      case IA64::PSEUDO_BR_COND:
      case IA64::PSEUDO_BR:
      case IA64::PSEUDO_BR_CLOOP:
      case IA64::PSEUDO_BR_IND:
      case IA64::PSEUDO_CALL_DIRECT:
      case IA64::PSEUDO_CALL_INDIRECT:
      case IA64::PSEUDO_TAIL_CALL:
      case IA64::PSEUDO_RET:
      case IA64::PSEUDO_RET_COND:
        return IA64::UnitB;
      case IA64::PSEUDO_RP_SAVE:
      case IA64::PSEUDO_RP_RESTORE:
      case IA64::PSEUDO_PFS_RESTORE:
      case IA64::PSEUDO_PR_SAVE:
      case IA64::PSEUDO_PR_RESTORE:
      case IA64::PSEUDO_LC_SAVE:
      case IA64::PSEUDO_LC_RESTORE:
        return IA64::UnitI;
      default:
        return IA64::UnitNone;
      }
    }
    return IA64::getUnitKind(MI->getDesc().TSFlags);
  }

  static IA64::UnitKind getUnitKindForSU(const SUnit *SU) {
    if (!SU || !SU->isInstr())
      return IA64::UnitNone;
    return getUnitKindForMI(SU->getInstr());
  }

public:
  explicit IA64PostRASchedStrategy(const MachineSchedContext *C)
      : PostGenericScheduler(C) {}

  void initialize(ScheduleDAGMI *Dag) override {
    PostGenericScheduler::initialize(Dag);
    CurCycle = ~0U;
    MCnt = ICnt = ACnt = FCnt = BCnt = XCnt = 0;
    const auto &ST = DAG->MF.getSubtarget<IA64Subtarget>();
    IssueWidth = ST.isPoulson() ? 12U : 6U;

    const unsigned NumSUs = static_cast<unsigned>(DAG->SUnits.size());
    RemainingOps = 0;
    FeedsExitBranch.clear();
    FeedsExitBranch.resize(NumSUs);

    const MachineInstr *ExitMI = DAG->ExitSU.getInstr();
    RegionEndsWithExitBr = (getUnitKindForMI(ExitMI) == IA64::UnitB);

    for (const SUnit &SU : DAG->SUnits) {
      const MachineInstr *MI = SU.getInstr();
      if (!MI || MI->isDebugInstr() || MI->isMetaInstruction())
        continue;
      if (getUnitKindForMI(MI) != IA64::UnitNone)
        ++RemainingOps;
      if (!MI->isCompare())
        continue;
      for (const SDep &Dep : SU.Succs) {
        if (Dep.getKind() != SDep::Data)
          continue;
        const SUnit *SuccSU = Dep.getSUnit();
        if (!SuccSU)
          continue;
        if ((SuccSU == &DAG->ExitSU && RegionEndsWithExitBr) ||
            getUnitKindForSU(SuccSU) == IA64::UnitB) {
          FeedsExitBranch.set(SU.NodeNum);
          break;
        }
      }
    }
  }

  void schedNode(SUnit *SU, bool IsTopNode) override {
    PostGenericScheduler::schedNode(SU, IsTopNode);
    if (!IsTopNode)
      return;
    IA64::UnitKind U = getUnitKindForSU(SU);
    if (U != IA64::UnitNone && RemainingOps > 0)
      --RemainingOps;

    // If Top.bumpNode(SU) finished the cycle (CurrMOps reset to 0), SU belonged
    // to the previous cycle; start the new cycle cleanly with zero counts.
    if (Top.getCurrMOps() == 0) {
      CurCycle = Top.getCurrCycle();
      MCnt = ICnt = ACnt = FCnt = BCnt = XCnt = 0;
      return;
    }
    unsigned Now = Top.getCurrCycle();
    if (Now != CurCycle) {
      CurCycle = Now;
      MCnt = ICnt = ACnt = FCnt = BCnt = XCnt = 0;
    }
    switch (U) {
    case IA64::UnitM:
      ++MCnt;
      break;
    case IA64::UnitI:
      ++ICnt;
      break;
    case IA64::UnitA:
      ++ACnt;
      break;
    case IA64::UnitF:
      ++FCnt;
      break;
    case IA64::UnitB:
      ++BCnt;
      break;
    case IA64::UnitX:
      ++XCnt;
      break;
    default:
      break;
    }
  }

protected:
  bool tryCandidate(SchedCandidate &Cand, SchedCandidate &TryCand) override {
    if (!Cand.isValid()) {
      TryCand.Reason = FirstValid;
      return true;
    }

    if (tryLess(Top.getLatencyStallCycles(TryCand.SU),
                Top.getLatencyStallCycles(Cand.SU), TryCand, Cand, Stall))
      return TryCand.Reason != NoCand;

    unsigned CandZoneCluster = Cand.AtTop ? TopClusterID : BotClusterID;
    unsigned TryCandZoneCluster = TryCand.AtTop ? TopClusterID : BotClusterID;
    bool CandIsClusterSucc =
        isTheSameCluster(CandZoneCluster, Cand.SU->ParentClusterIdx);
    bool TryCandIsClusterSucc =
        isTheSameCluster(TryCandZoneCluster, TryCand.SU->ParentClusterIdx);
    if (tryGreater(TryCandIsClusterSucc, CandIsClusterSucc, TryCand, Cand,
                   Cluster))
      return TryCand.Reason != NoCand;

    if (Cand.AtTop && TryCand.AtTop) {
      unsigned Now = Top.getCurrCycle();
      unsigned CurM = (Now == CurCycle) ? MCnt : 0;
      unsigned CurI = (Now == CurCycle) ? ICnt : 0;
      unsigned CurA = (Now == CurCycle) ? ACnt : 0;
      unsigned CurF = (Now == CurCycle) ? FCnt : 0;
      unsigned CurB = (Now == CurCycle) ? BCnt : 0;
      unsigned CurX = (Now == CurCycle) ? XCnt : 0;
      unsigned CurTotal = CurM + CurI + CurA + CurF + CurB + 2U * CurX;
      unsigned SlotInBundle = CurTotal % 3U;

      IA64::UnitKind TryU = getUnitKindForSU(TryCand.SU);
      IA64::UnitKind CandU = getUnitKindForSU(Cand.SU);

      // Tail-bundle anti-spill for ready branch/call ops: fill Slots 0/1 with
      // M/I/A/F ops before issuing a ready UnitB call/branch, and complete
      // Slot 2 of a bundle with a ready UnitB op.
      auto branchTailScore = [&](IA64::UnitKind U) -> int {
        if (U != IA64::UnitB)
          return 0;
        if (SlotInBundle == 2)
          return 1;
        if (RemainingOps > 1)
          return -1;
        return 0;
      };
      if (tryGreater(branchTailScore(TryU), branchTailScore(CandU), TryCand,
                     Cand, ResourceDemand))
        return TryCand.Reason != NoCand;

      // Critical-path height priority on ALL slots and ALL subtargets
      // (including 12-wide Poulson): launching long-latency chains as early as
      // possible maximizes instruction-group width (ILP) before the downstream
      // cross-group DP bundler packs slots optimally.
      if (tryGreater(static_cast<int>(TryCand.SU->getHeight()),
                     static_cast<int>(Cand.SU->getHeight()), TryCand, Cand,
                     BotHeightReduce))
        return TryCand.Reason != NoCand;

      if (tryLess(TryCand.ResDelta.CritResources, Cand.ResDelta.CritResources,
                  TryCand, Cand, ResourceReduce))
        return TryCand.Reason != NoCand;
      if (tryGreater(TryCand.ResDelta.DemandedResources,
                     Cand.ResDelta.DemandedResources, TryCand, Cand,
                     ResourceDemand))
        return TryCand.Reason != NoCand;

      if (Cand.Policy.ReduceLatency && tryLatency(TryCand, Cand, Top))
        return TryCand.Reason != NoCand;

      auto slotComplementScore = [&](IA64::UnitKind U) -> int {
        // 1. Break M-port bursts (e.g. st+st or ld+ld) by preferring an I/A
        //    op to fill the bundle's I-slot instead of spilling a 3rd M-op.
        if (CurM >= 2 && CurI == 0 && CurA == 0) {
          if (U == IA64::UnitI)
            return 3;
          if (U == IA64::UnitA)
            return 2;
          if (U == IA64::UnitF)
            return 1;
          if (U == IA64::UnitM)
            return -2;
          return 0;
        }
        // 2. Break I-port bursts by preferring M/A to fill the M-slot.
        if (CurI >= 2 && CurM == 0 && CurA == 0) {
          if (U == IA64::UnitM)
            return 3;
          if (U == IA64::UnitA)
            return 2;
          if (U == IA64::UnitF)
            return 1;
          if (U == IA64::UnitI)
            return -2;
          return 0;
        }
        // 3. Seed Slot 0 M-unit when a bundle currently has only 1 I/A op.
        if (CurTotal == 1 && CurM == 0 && (CurI + CurA) == 1) {
          if (U == IA64::UnitM)
            return 2;
          if (U == IA64::UnitA)
            return 1;
          return 0;
        }
        // 4. Starting Bundle 1 of a 6-wide cycle: balance M/I slots.
        if (CurTotal == 3 && IssueWidth == 6) {
          if (CurM >= 2 && CurI == 0) {
            if (U == IA64::UnitI)
              return 2;
            if (U == IA64::UnitA)
              return 1;
            if (U == IA64::UnitM)
              return -1;
          } else if (CurM == 0) {
            if (U == IA64::UnitM)
              return 2;
            if (U == IA64::UnitA)
              return 1;
          }
        }
        return 0;
      };

      if (tryGreater(slotComplementScore(TryU), slotComplementScore(CandU),
                     TryCand, Cand, ResourceDemand))
        return TryCand.Reason != NoCand;

      // Secondary tie-breaker: start compare-to-branch chains as early as
      // data dependencies allow while slots remain open in the current cycle.
      if (CurTotal < IssueWidth) {
        bool TryFeedsBr = TryCand.SU->NodeNum < FeedsExitBranch.size() &&
                          FeedsExitBranch.test(TryCand.SU->NodeNum);
        bool CandFeedsBr = Cand.SU->NodeNum < FeedsExitBranch.size() &&
                           FeedsExitBranch.test(Cand.SU->NodeNum);
        if (tryGreater(TryFeedsBr, CandFeedsBr, TryCand, Cand,
                       BotHeightReduce))
          return TryCand.Reason != NoCand;
      }
    } else {
      if (tryLess(TryCand.ResDelta.CritResources, Cand.ResDelta.CritResources,
                  TryCand, Cand, ResourceReduce))
        return TryCand.Reason != NoCand;
      if (tryGreater(TryCand.ResDelta.DemandedResources,
                     Cand.ResDelta.DemandedResources, TryCand, Cand,
                     ResourceDemand))
        return TryCand.Reason != NoCand;
      if (Cand.AtTop == TryCand.AtTop && Cand.Policy.ReduceLatency &&
          tryLatency(TryCand, Cand, Cand.AtTop ? Top : Bot))
        return TryCand.Reason != NoCand;
    }

    if (TryCand.SU->NodeNum < Cand.SU->NodeNum) {
      TryCand.Reason = NodeOrder;
      return true;
    }

    return false;
  }
};

/// Owns a RegisterClassInfo restricted strictly to IA-64 volatile caller-saved
/// scratch registers (GR_SCRATCH: r14..r31, PR_SCRATCH: p6..p15, FR_SCRATCH:
/// f6..f15) for AggressiveAntiDepBreaker (ANTIDEP_ALL). Because stacked
/// registers (r32..r127), all CSRs, and rotating FRs (f32..f127) are marked
/// reserved in ScratchRCI, ANTIDEP_ALL guarantees delta-sof == 0 and never
/// forces `alloc` on leaf functions or touches pre-prologue stacked frames.
/// Constructed before ScheduleDAGMI and destroyed after ScheduleDAGMI so
/// AntiDepBreaker's reference remains valid.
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
          !IA64::PR_SCRATCHRegClass.contains(R) &&
          !IA64::FR_SCRATCHRegClass.contains(R))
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
  explicit IA64ScratchAntiDepScheduleDAGMI(
      MachineSchedContext *C,
      TargetSubtargetInfo::AntiDepBreakMode Mode =
          TargetSubtargetInfo::ANTIDEP_ALL)
      : IA64ScratchRCIHolder(C),
        ScheduleDAGMI(C, std::make_unique<IA64PostRASchedStrategy>(C),
                      /*RemoveKillFlags=*/true, Mode) {
    // AntiDepState has bound AntiDepBreaker to ScratchRCI; restore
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
  TargetSubtargetInfo::AntiDepBreakMode AntiDepMode = getPostRABreakAntiDeps();
  ScheduleDAGMI *DAG = nullptr;
  if (C->MF->getRegInfo().tracksLiveness() &&
      shouldUseIA64ScratchAntiDep(*C->MF)) {
    if (AntiDepMode == TargetSubtargetInfo::ANTIDEP_NONE &&
        EnableIA64ScratchAntiDep) {
      DAG = new IA64ScratchAntiDepScheduleDAGMI(
          C, TargetSubtargetInfo::ANTIDEP_ALL);
    } else if (AntiDepMode != TargetSubtargetInfo::ANTIDEP_NONE) {
      // Even under explicit CLI override, keep anti-dep breaking restricted to
      // scratch registers so delta-sof == 0 and CSR/rotating safety hold.
      DAG = new IA64ScratchAntiDepScheduleDAGMI(C, AntiDepMode);
    }
  }
  if (!DAG) {
    DAG = new ScheduleDAGMI(C, std::make_unique<IA64PostRASchedStrategy>(C),
                            /*RemoveKillFlags=*/true,
                            TargetSubtargetInfo::ANTIDEP_NONE);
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
