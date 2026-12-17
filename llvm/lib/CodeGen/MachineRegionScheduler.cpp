//===- MachineRegionScheduler.cpp - Pre-RA SSA Region Scheduler -----------===//
//
// Part of the LLVM Project, under the Apache License v2.0 with LLVM Exceptions.
// See https://llvm.org/LICENSE.txt for license information.
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
//
//===----------------------------------------------------------------------===//
//
// Target-agnostic pre-RA pure-SSA acyclic region wavefront global scheduler.
//
// Runs in addPreRegAlloc() while the function is still in pure SSA form (before
// LiveIntervals, PHIElimination, and TwoAddressInstructionPass), bypassing
// single-BB LiveIntervals constraints with zero SlotIndex mutation and zero
// code duplication (strictly hoisting from dominated blocks B_home into open
// issue slots of dominating blocks B_dst).
//
// Algorithm overview:
//   1. Compute initial inter-block SSA virtual-register pressure per pressure
//      set across all blocks in the function.
//   2. Process natural loops bottom-up (innermost first), then top-level
//      non-loop blocks. Partition each scope's acyclic CFG into Single-Entry
//      Multi-Exit (SEME) regions bounded by MaxRegionBlocks / MaxRegionInsts.
//   3. Within each acyclic region, walk destination blocks B_dst in topological
//      order:
//        - Find SafeInsertPt before B_dst.getFirstTerminator() outside any
//          call-frame setup/destroy bracket.
//        - Propagate cumulative reachability probabilities P(B_home | B_dst)
//          over up to MaxHoistLookahead dominated same-loop blocks.
//        - Phase A: Collect statically legal candidates (pure ALU via
//          TII->isSafeToSpeculateALU, or fault-free loads via
//          TII->isSafeMemoryAddress with all-path alias proof and reserved
//          physreg invariance proof across all CFG paths [B_dst..B_home)).
//        - Phase B: Iteratively pick the highest-priority data-ready candidate
//          fitting within open issue slots, MaxChainDepth, and register
//          pressure soft caps; hoist it before SafeInsertPt; clear kill flags;
//          and update incremental pressure and chain depth.
//
//===----------------------------------------------------------------------===//

#include "llvm/CodeGen/MachineRegionScheduler.h"
#include "llvm/ADT/DenseMap.h"
#include "llvm/ADT/DenseSet.h"
#include "llvm/ADT/SmallPtrSet.h"
#include "llvm/ADT/SmallVector.h"
#include "llvm/ADT/Statistic.h"
#include "llvm/Analysis/AliasAnalysis.h"
#include "llvm/CodeGen/MFPropsModifier.h"
#include "llvm/CodeGen/MachineBasicBlock.h"
#include "llvm/CodeGen/MachineBlockFrequencyInfo.h"
#include "llvm/CodeGen/MachineBranchProbabilityInfo.h"
#include "llvm/CodeGen/MachineDominators.h"
#include "llvm/CodeGen/MachineFunction.h"
#include "llvm/CodeGen/MachineFunctionPass.h"
#include "llvm/CodeGen/MachineInstr.h"
#include "llvm/CodeGen/MachineLoopInfo.h"
#include "llvm/CodeGen/MachineOperand.h"
#include "llvm/CodeGen/MachineRegisterInfo.h"
#include "llvm/CodeGen/Passes.h"
#include "llvm/CodeGen/TargetFrameLowering.h"
#include "llvm/CodeGen/TargetInstrInfo.h"
#include "llvm/CodeGen/TargetRegisterInfo.h"
#include "llvm/CodeGen/TargetSchedule.h"
#include "llvm/CodeGen/TargetSubtargetInfo.h"
#include "llvm/IR/EHPersonalities.h"
#include "llvm/IR/Function.h"
#include "llvm/InitializePasses.h"
#include "llvm/Support/CommandLine.h"
#include "llvm/Support/Debug.h"
#include <algorithm>
#include <cmath>
#include <optional>
#include <vector>

using namespace llvm;

#define DEBUG_TYPE "machine-region-scheduler"

STATISTIC(NumRegionsScheduled,
          "Number of acyclic SEME regions processed by MachineRegionScheduler");
STATISTIC(NumInstsHoisted,
          "Total number of instructions hoisted by MachineRegionScheduler");
STATISTIC(NumALUHoisted,
          "Number of pure ALU/compare instructions hoisted");
STATISTIC(NumSafeLoadsHoisted,
          "Number of fault-free loads hoisted");
STATISTIC(NumControlSpecLoadsHoisted,
          "Number of control-speculative loads hoisted (ld.s)");
STATISTIC(NumMultiHopSpecLoadsHoisted,
          "Number of multi-hop control-speculative pointer-chase loads hoisted");
STATISTIC(NumSpecALUChainsHoisted,
          "Number of speculative dependent-ALU chains hoisted above chk.s");
STATISTIC(NumDataSpecLoadsHoisted,
          "Number of cross-block data-speculative loads hoisted (ld.a)");
STATISTIC(NumControlDataSpecLoadsHoisted,
          "Number of combined control+data speculative loads hoisted (ld.sa)");
STATISTIC(NumIntraDataSpecLoadsHoisted,
          "Number of intra-block data-speculative loads hoisted (ld.a)");
STATISTIC(NumSiblingOpsMerged,
          "Number of identical sibling-branch instructions merged and hoisted");

static cl::opt<bool> EnableMachineRegionScheduler(
    "enable-machine-region-scheduler", cl::init(true), cl::Hidden,
    cl::desc("Enable pre-RA pure-SSA MachineRegionScheduler wavefront hoisting"));

static cl::opt<unsigned> RegionSchedMaxBlocks(
    "region-sched-max-blocks", cl::init(64), cl::Hidden,
    cl::desc("Maximum basic blocks per acyclic SEME scheduling region"));

static cl::opt<unsigned> RegionSchedMaxInsts(
    "region-sched-max-insts", cl::init(512), cl::Hidden,
    cl::desc("Maximum non-meta instructions per acyclic SEME region"));

static cl::opt<unsigned> RegionSchedMaxLookahead(
    "region-sched-max-lookahead", cl::init(24), cl::Hidden,
    cl::desc("Maximum dominated descendant blocks scanned per destination block"));

static cl::opt<unsigned> RegionSchedMaxChainDepth(
    "region-sched-max-chain-depth", cl::init(4), cl::Hidden,
    cl::desc("Maximum dependent hoist chain depth per destination block wave"));

static cl::opt<unsigned> RegionSchedMaxHoistPerBlock(
    "region-sched-max-hoist-per-block", cl::init(20), cl::Hidden,
    cl::desc("Maximum instructions hoisted into a single destination block"));

static cl::opt<unsigned> RegionSchedMinProbPct(
    "region-sched-min-prob-pct", cl::init(12), cl::Hidden,
    cl::desc("Minimum cumulative reachability probability (%) to hoist"));

static cl::opt<unsigned> RegionSchedPressureCapPct(
    "region-sched-pressure-cap-pct", cl::init(82), cl::Hidden,
    cl::desc("Soft register-pressure cap as percentage of pressure-set limit"));

static cl::opt<unsigned> RegionSchedCycleExtProbPct(
    "region-sched-cycle-ext-prob-pct", cl::init(75), cl::Hidden,
    cl::desc("Minimum probability (%) to allow hoisting a chain that extends "
             "destination block critical depth"));

static cl::opt<bool> RegionSchedPreserveDiamondCmp(
    "region-sched-preserve-diamond-cmp", cl::init(true), cl::Hidden,
    cl::desc("Keep branch-feeding compares inside small diamond headers so "
             "downstream IfConversion can discover dual-complement predicates"));

static cl::opt<bool> RegionSchedEnableControlSpec(
    "region-sched-enable-control-spec", cl::init(true), cl::Hidden,
    cl::desc("Enable pre-RA SSA control-speculative load hoisting (ld.s/chk.s)"));

static cl::opt<unsigned> RegionSchedControlSpecMinProbPct(
    "region-sched-control-spec-min-prob-pct", cl::init(30), cl::Hidden,
    cl::desc("Minimum cumulative reachability probability (%) to hoist a "
             "control-speculative load"));

static cl::opt<unsigned> RegionSchedMaxControlSpecPerBlock(
    "region-sched-max-control-spec-per-block", cl::init(8), cl::Hidden,
    cl::desc("Maximum control-speculative loads hoisted into one block"));

static cl::opt<unsigned> RegionSchedMaxMultiHopSpecPerBlock(
    "region-sched-max-multihop-spec-per-block", cl::init(3), cl::Hidden,
    cl::desc("Maximum multi-hop control-speculative pointer-chase loads "
             "hoisted into one destination block"));

static cl::opt<bool> RegionSchedEnableDataSpec(
    "region-sched-enable-data-spec", cl::init(true), cl::Hidden,
    cl::desc("Enable pre-RA SSA data and combined load speculation "
             "(ld.a / ld.sa / inline ld.c)"));

static cl::opt<unsigned> RegionSchedDataSpecMinProbPct(
    "region-sched-data-spec-min-prob-pct", cl::init(20), cl::Hidden,
    cl::desc("Minimum cumulative reachability probability (%) to hoist a "
             "cross-block data-speculative load (ld.a)"));

static cl::opt<unsigned> RegionSchedControlDataSpecMinProbPct(
    "region-sched-control-data-spec-min-prob-pct", cl::init(25), cl::Hidden,
    cl::desc("Minimum cumulative reachability probability (%) to hoist a "
             "combined control+data speculative load (ld.sa)"));

static cl::opt<unsigned> RegionSchedMaxDataSpecPerBlock(
    "region-sched-max-data-spec-per-block", cl::init(10), cl::Hidden,
    cl::desc("Maximum cross-block data/combined speculative loads hoisted into "
             "one destination block"));

static cl::opt<unsigned> RegionSchedIntraIntMinSep(
    "region-sched-intra-int-min-sep", cl::init(1), cl::Hidden,
    cl::desc("Minimum cycle separation before a may-alias store to advance an "
             "intra-block integer load (ld.a)"));

static cl::opt<unsigned> RegionSchedIntraFPMinSep(
    "region-sched-intra-fp-min-sep", cl::init(1), cl::Hidden,
    cl::desc("Minimum cycle separation before a may-alias store to advance an "
             "intra-block high-latency/FP load (ld.a)"));

static cl::opt<unsigned> RegionSchedMaxIntraDataSpecPerBlock(
    "region-sched-max-intra-data-spec-per-block", cl::init(24), cl::Hidden,
    cl::desc("Maximum intra-block data-speculative loads advanced per block"));

static cl::opt<bool> RegionSchedEnableSiblingMerge(
    "region-sched-enable-sibling-merge", cl::init(true), cl::Hidden,
    cl::desc("Enable pure-SSA identical sibling-branch instruction merging"));

static cl::opt<unsigned> RegionSchedMaxSiblingMergePerBlock(
    "region-sched-max-sibling-merge-per-block", cl::init(6), cl::Hidden,
    cl::desc("Maximum sibling-branch instructions merged into one block"));

namespace {

static constexpr unsigned MaxInterveningBlocks = 64;
static constexpr unsigned MaxInitialLiveWalkBlocks = 128;

/// Acyclic Single-Entry Multi-Exit (SEME) region within a single loop scope.
struct AcyclicRegion {
  MachineLoop *Loop = nullptr;
  SmallVector<MachineBasicBlock *, 16> Blocks;
  DenseMap<const MachineBasicBlock *, unsigned> BlockIndex;
};

/// Cached all-path CFG summary strictly between DstBB's insertion point and
/// HomeBB's entry across the true function CFG.
struct PathSummary {
  bool Valid = false;
  bool HasCallBetween = false;
  bool HasMemBarrierBetween = false;
  bool HasPhysRegBarrierBetween = false;
  SmallVector<MachineBasicBlock *, 8> BetweenBlocks;
  SmallVector<const MachineInstr *, 16> InterveningStores;
};

/// Mapping from a checked speculative load result in a dominated block back to
/// its unchecked speculative vreg already hoisted into B_dst.
struct SpecCheckedDef {
  Register SpecReg;
  unsigned ReadyCycle = 0;
  unsigned ChainDepth = 1;
};

/// Plan for hoisting a multi-hop control-speculative pointer-chase load
/// (`ld.s -> ld.s` or `ld.s -> addr-ALU -> ld.s`) into B_dst.
struct SpecHopPlan {
  bool Active = false;
  MachineInstr *AddrMI = nullptr;
  Register CheckedBaseReg;
  Register SpecBaseReg;
  unsigned AddrEndCycle = 0;
  unsigned LoadStartCycle = 0;
  unsigned ChainDepth = 1;
};

/// Scheduling state for the current destination block B_dst.
struct DstBlockState {
  MachineBasicBlock *MBB = nullptr;
  MachineBasicBlock::iterator SafeInsertPt;
  DenseSet<const MachineInstr *> InstsBeforeInsertPt;
  DenseSet<Register> UncheckedSpecVRegs;
  DenseMap<Register, SpecCheckedDef> CheckedToSpec;
  DenseMap<Register, unsigned> LocalReadyCycle;
  DenseMap<Register, unsigned> HoistChainDepth;
  unsigned NumOps = 0;
  unsigned CritDepth = 1;
  unsigned FreeSlots = 0;
  unsigned HoistedCount = 0;
  unsigned ControlSpecCount = 0;
  unsigned MultiHopSpecCount = 0;
  unsigned DataSpecCount = 0;
  bool Valid = false;
};

enum class LoadAliasStatus : uint8_t {
  NoAlias,
  Advanceable,
  Blocked
};

static bool isDataSpecKind(TargetInstrInfo::SpecLoadKind K) {
  return K == TargetInstrInfo::SpecLoadKind::DataSpec ||
         K == TargetInstrInfo::SpecLoadKind::ControlDataSpec;
}

/// Statically verified hoist candidate collected during Phase A for B_dst.
struct EligibleInst {
  MachineInstr *MI = nullptr;
  MachineBasicBlock *HomeBB = nullptr;
  unsigned PathIdx = 0;
  double Prob = 0.0;
  bool IsLoad = false;
  bool Hoisted = false;
  TargetInstrInfo::SpecLoadKind SpecKind = TargetInstrInfo::SpecLoadKind::None;
};

/// Scored data-ready candidate selected during Phase B.
struct ScoredCandidate {
  unsigned EligibleIdx = 0;
  unsigned ChainDepth = 1;
  unsigned StartCycle = 0;
  unsigned EndCycle = 1;
  double Priority = -1e9;
  SpecHopPlan HopPlan;
  SmallVector<std::pair<int, int>, 4> PSetDeltas;
};

static bool isCountableOp(const MachineInstr &MI) {
  return !MI.isPHI() && !MI.isDebugInstr() && !MI.isMetaInstruction() &&
         !MI.isPosition() && !MI.isLabel() && !MI.isCopy() && !MI.isTransient();
}

static unsigned getModelInstrLatency(const TargetSchedModel &SchedModel,
                                     const TargetSubtargetInfo &STI,
                                     const MachineInstr &MI) {
  if (SchedModel.hasInstrSchedModel()) {
    const MCSchedClassDesc *SCDesc = SchedModel.resolveSchedClass(&MI);
    if (SCDesc && SCDesc->isValid()) {
      unsigned Latency = 0;
      for (unsigned DefIdx = 0, DefEnd = SCDesc->NumWriteLatencyEntries;
           DefIdx != DefEnd; ++DefIdx) {
        int Cyc = STI.getWriteLatencyEntry(SCDesc, DefIdx)->Cycles;
        if (Cyc > 0)
          Latency = std::max(Latency, static_cast<unsigned>(Cyc));
      }
      if (Latency > 0)
        return Latency;
    }
  }
  return SchedModel.computeInstrLatency(&MI);
}

static bool isPureBranchInst(const MachineInstr &MI) {
  return MI.isBranch() && !MI.isCall() && !MI.mayLoad() && !MI.mayStore() &&
         !MI.isInlineAsm() && !MI.hasUnmodeledSideEffects() &&
         !MI.isIndirectBranch() && !MI.isReturn();
}

static bool isCallFramePseudo(const MachineInstr &MI,
                              const TargetInstrInfo &TII) {
  unsigned Opc = MI.getOpcode();
  return Opc == TII.getCallFrameSetupOpcode() ||
         Opc == TII.getCallFrameDestroyOpcode();
}

static bool isMemBarrierInst(const MachineInstr &MI, const TargetInstrInfo &TII,
                             bool HasReservedCallFrame) {
  if (isPureBranchInst(MI))
    return false;
  if (HasReservedCallFrame && isCallFramePseudo(MI, TII))
    return false;
  return MI.isCall() || MI.isInlineAsm() || MI.hasUnmodeledSideEffects() ||
         MI.hasOrderedMemoryRef();
}

static bool isPhysRegBarrierInst(const MachineInstr &MI,
                                 const TargetInstrInfo &TII,
                                 bool HasReservedCallFrame) {
  if (isPureBranchInst(MI))
    return false;
  if (isCallFramePseudo(MI, TII))
    return !HasReservedCallFrame;
  return MI.isCall() || MI.isInlineAsm() || MI.hasUnmodeledSideEffects();
}

class MachineRegionSchedulerImpl {
  MachineFunction &MF;
  MachineRegisterInfo &MRI;
  const TargetInstrInfo &TII;
  const TargetRegisterInfo &TRI;
  MachineDominatorTree &MDT;
  MachineLoopInfo &MLI;
  MachineBranchProbabilityInfo &MBPI;
  AAResults *RawAA = nullptr;
  mutable std::optional<BatchAAResults> BAA;
  TargetSchedModel SchedModel;

  unsigned IssueWidth = 1;
  unsigned NumPSets = 0;
  unsigned TargetScalarCap = 0;
  unsigned MaxActiveALAT = 8;
  bool HasReservedCallFrame = false;

  /// Flattened [MBBNum * NumPSets + PSet] inter-block live vreg count.
  std::vector<int> BlockLive;

  /// Active cross-block data-speculative loads (ld.a / ld.sa) live across each
  /// basic block, bounded by MaxActiveALAT.
  std::vector<unsigned> BlockActiveALAT;

  int &liveAt(unsigned MBBNum, int PSet) {
    return BlockLive[MBBNum * NumPSets + static_cast<unsigned>(PSet)];
  }
  int liveAt(unsigned MBBNum, int PSet) const {
    return BlockLive[MBBNum * NumPSets + static_cast<unsigned>(PSet)];
  }

  unsigned getEffectivePSetLimit(int PSet) const {
    unsigned Limit = TRI.getRegPressureSetLimit(MF, PSet);
    if (TargetScalarCap != 0 && Limit > TargetScalarCap)
      return TargetScalarCap;
    return Limit;
  }

  void computeInitialPressure();
  void collectLoopsBottomUp(MachineLoop *L,
                            SmallVectorImpl<MachineLoop *> &Out) const;
  void buildScopeRegions(MachineLoop *L,
                         SmallVectorImpl<AcyclicRegion> &Regions) const;

  bool scheduleRegion(const AcyclicRegion &Reg);
  bool hoistCommonSiblingOps(MachineBasicBlock &DstBB, MachineLoop *CurLoop);
  bool scheduleDstBlock(const AcyclicRegion &Reg, unsigned DstIdx);
  bool scheduleIntraBlockDataSpec(MachineBasicBlock &MBB);
  DstBlockState analyzeDstBlock(MachineBasicBlock &DstBB) const;

  bool shouldPreserveDiamondCmp(const MachineInstr &MI,
                                const MachineBasicBlock &HomeBB) const;
  bool canMergeSiblingOperands(
      const MachineInstr &IA, const MachineInstr &IB,
      SmallVectorImpl<std::pair<Register, Register>> &DefPairs) const;
  bool isSiblingMergeableInst(
      const MachineInstr &MI, const MachineBasicBlock &ArmBB, bool SawTrapInArm,
      bool SawMemBarrierInArm, ArrayRef<const MachineInstr *> ArmStores,
      bool DstHasMemBarrier, ArrayRef<const MachineInstr *> DstTailStores) const;
  bool checkSiblingMergePressure(
      const MachineInstr &IA, const MachineInstr &IB,
      ArrayRef<std::pair<Register, Register>> DefPairs,
      const MachineBasicBlock &DstBB, double CapFrac,
      SmallDenseMap<int, int, 4> &DeltaByPSet) const;
  void commitSiblingMerge(MachineInstr &IA, MachineInstr &IB,
                          ArrayRef<std::pair<Register, Register>> DefPairs,
                          bool DropPoisonFlags, MachineBasicBlock &SuccA,
                          DstBlockState &Dst,
                          const SmallDenseMap<int, int, 4> &DeltaByPSet);

  void computeReachableProbs(
      const AcyclicRegion &Reg, unsigned DstIdx,
      SmallVectorImpl<double> &Probs,
      SmallVectorImpl<unsigned> &ReachableOrder) const;

  PathSummary analyzePath(const DstBlockState &Dst,
                          MachineBasicBlock &HomeBB,
                          MachineLoop *CurLoop) const;

  bool canAllocateCrossBlockALAT(const MachineBasicBlock &DstBB,
                                 const PathSummary &Path,
                                 const MachineBasicBlock &HomeBB) const;
  void recordCrossBlockALAT(const MachineBasicBlock &DstBB,
                            const PathSummary &Path,
                            const MachineBasicBlock &HomeBB);

  bool classifyHoistableInst(const MachineInstr &MI,
                             const MachineBasicBlock &HomeBB, double Prob,
                             bool IsUncondReach, LoadAliasStatus AliasStatus,
                             TargetInstrInfo::SpecLoadKind &OutSpecKind) const;
  bool checkStaticOperands(const MachineInstr &MI, const DstBlockState &Dst,
                           const PathSummary &Path,
                           const MachineBasicBlock &HomeBB,
                           bool SawPhysBarrierInHome) const;
  bool checkReservedPhysRegInvariant(MCRegister PhysReg,
                                     const DstBlockState &Dst,
                                     const PathSummary &Path,
                                     const MachineBasicBlock &HomeBB,
                                     const MachineInstr &TargetMI) const;
  LoadAliasStatus
  analyzeLoadAliasing(const MachineInstr &LoadMI, const PathSummary &Path,
                      bool SawMemBarrierInHome,
                      ArrayRef<const MachineInstr *> HomeStoresBefore) const;

  bool checkDataReadiness(const MachineInstr &MI, const DstBlockState &Dst,
                          unsigned &OutChainDepth) const;
  bool checkSpeculativeLoadReadiness(const EligibleInst &Cand,
                                     const DstBlockState &Dst,
                                     ArrayRef<EligibleInst> Eligible,
                                     SpecHopPlan &OutPlan) const;
  bool scoreCandidate(const EligibleInst &Cand, unsigned EligibleIdx,
                      const DstBlockState &Dst, const PathSummary &Path,
                      unsigned ChainDepth, const SpecHopPlan &HopPlan,
                      ScoredCandidate &OutScored) const;
  MachineInstr *findSpecDependentALU(const EligibleInst &Cand,
                                     const ScoredCandidate &Scored,
                                     const DstBlockState &Dst,
                                     ArrayRef<EligibleInst> Eligible,
                                     unsigned &OutAluEndCycle) const;
  void hoistInstruction(const EligibleInst &Cand,
                        const ScoredCandidate &Scored, DstBlockState &Dst,
                        const PathSummary &Path,
                        MutableArrayRef<EligibleInst> Eligible);

public:
  MachineRegionSchedulerImpl(MachineFunction &MF, MachineDominatorTree &MDT,
                             MachineLoopInfo &MLI,
                             MachineBranchProbabilityInfo &MBPI,
                             AAResults *AA)
      : MF(MF), MRI(MF.getRegInfo()), TII(*MF.getSubtarget().getInstrInfo()),
        TRI(*MF.getSubtarget().getRegisterInfo()), MDT(MDT), MLI(MLI),
        MBPI(MBPI), RawAA(AA) {
    if (AA)
      BAA.emplace(*AA);
    SchedModel.init(&MF.getSubtarget());
    IssueWidth = std::clamp(SchedModel.getIssueWidth(), 1u, 6u);
    NumPSets = TRI.getNumRegPressureSets();
    TargetScalarCap = TII.getRegionSchedPressureLimit(MF);
    MaxActiveALAT = TII.getMaxActiveDataSpecLoads();
    if (const TargetFrameLowering *TFI = MF.getSubtarget().getFrameLowering())
      HasReservedCallFrame = TFI->hasReservedCallFrame(MF);
  }

  bool run();
};

void MachineRegionSchedulerImpl::computeInitialPressure() {
  unsigned NumBlockIDs = MF.getNumBlockIDs();
  BlockLive.assign(NumBlockIDs * NumPSets, 0);
  BlockActiveALAT.assign(NumBlockIDs, 0);
  if (NumPSets == 0)
    return;

  // Stamp-based visited array avoids clearing a DenseSet per virtual register.
  std::vector<unsigned> VisitStamp(NumBlockIDs, 0);
  unsigned CurStamp = 0;
  SmallVector<const MachineBasicBlock *, 32> Worklist;

  for (unsigned Idx = 0, NumVRegs = MRI.getNumVirtRegs(); Idx < NumVRegs;
       ++Idx) {
    Register VReg = Register::index2VirtReg(Idx);
    const MachineInstr *DefMI = MRI.getUniqueVRegDef(VReg);
    if (!DefMI)
      continue;
    const MachineBasicBlock *DefBB = DefMI->getParent();
    if (!DefBB)
      continue;

    const TargetRegisterClass *RC = MRI.getRegClass(VReg);
    const int *PSets = TRI.getRegClassPressureSets(RC);
    if (!PSets || *PSets == -1)
      continue;

    ++CurStamp;
    if (CurStamp == 0) {
      std::fill(VisitStamp.begin(), VisitStamp.end(), 0);
      CurStamp = 1;
    }

    Worklist.clear();
    unsigned DefNum = DefBB->getNumber();
    unsigned WalkCount = 0;

    auto markBlockLiveOut = [&](const MachineBasicBlock *MBB) {
      unsigned Num = MBB->getNumber();
      if (VisitStamp[Num] == CurStamp)
        return;
      VisitStamp[Num] = CurStamp;
      for (const int *P = PSets; *P != -1; ++P)
        ++liveAt(Num, *P);
      if (Num != DefNum && WalkCount < MaxInitialLiveWalkBlocks) {
        ++WalkCount;
        Worklist.push_back(MBB);
      }
    };

    for (const MachineOperand &MO : MRI.use_nodbg_operands(VReg)) {
      if (MO.isUndef())
        continue;
      const MachineInstr *UseMI = MO.getParent();
      const MachineBasicBlock *UseBB = UseMI->getParent();
      if (!UseBB)
        continue;
      if (UseMI->isPHI()) {
        unsigned OpIdx = UseMI->getOperandNo(&MO);
        if (OpIdx + 1 < UseMI->getNumOperands() &&
            UseMI->getOperand(OpIdx + 1).isMBB()) {
          markBlockLiveOut(UseMI->getOperand(OpIdx + 1).getMBB());
        }
        continue;
      }
      if (UseBB == DefBB)
        continue;
      // Live-in to UseBB => live-out of all predecessors of UseBB.
      for (const MachineBasicBlock *Pred : UseBB->predecessors())
        markBlockLiveOut(Pred);
    }

    while (!Worklist.empty()) {
      const MachineBasicBlock *Cur = Worklist.pop_back_val();
      for (const MachineBasicBlock *Pred : Cur->predecessors())
        markBlockLiveOut(Pred);
    }
  }
}

void MachineRegionSchedulerImpl::collectLoopsBottomUp(
    MachineLoop *L, SmallVectorImpl<MachineLoop *> &Out) const {
  for (MachineLoop *SubL : L->getSubLoops())
    collectLoopsBottomUp(SubL, Out);
  Out.push_back(L);
}

void MachineRegionSchedulerImpl::buildScopeRegions(
    MachineLoop *L, SmallVectorImpl<AcyclicRegion> &Regions) const {
  SmallVector<MachineBasicBlock *, 32> ScopeBlocks;
  for (MachineBasicBlock &MBB : MF) {
    if (MLI.getLoopFor(&MBB) == L && MDT.isReachableFromEntry(&MBB))
      ScopeBlocks.push_back(&MBB);
  }
  if (ScopeBlocks.size() < 2)
    return;

  MachineBasicBlock *LoopHdr = L ? L->getHeader() : nullptr;

  auto isInternalAcyclicEdge = [&](const MachineBasicBlock *U,
                                   const MachineBasicBlock *V) -> bool {
    if (MLI.getLoopFor(V) != L)
      return false;
    if (V == LoopHdr)
      return false;
    if (!MDT.isReachableFromEntry(V))
      return false;
    if (MDT.dominates(V, U))
      return false;
    return true;
  };

  // Compute reverse post-order (topological order) over scope-internal acyclic
  // edges using an explicit DFS stack.
  SmallPtrSet<MachineBasicBlock *, 32> Visited;
  SmallVector<MachineBasicBlock *, 32> PostOrder;

  auto runDFS = [&](MachineBasicBlock *Start) {
    if (!Visited.insert(Start).second)
      return;
    SmallVector<std::pair<MachineBasicBlock *, MachineBasicBlock::succ_iterator>,
                32>
        Stack;
    Stack.push_back({Start, Start->succ_begin()});
    while (!Stack.empty()) {
      auto &[U, It] = Stack.back();
      if (It != U->succ_end()) {
        MachineBasicBlock *V = *It++;
        if (isInternalAcyclicEdge(U, V) && Visited.insert(V).second)
          Stack.push_back({V, V->succ_begin()});
      } else {
        PostOrder.push_back(U);
        Stack.pop_back();
      }
    }
  };

  if (LoopHdr && MLI.getLoopFor(LoopHdr) == L)
    runDFS(LoopHdr);
  else if (!L && !MF.empty() && MLI.getLoopFor(&MF.front()) == nullptr)
    runDFS(&MF.front());

  for (MachineBasicBlock *MBB : ScopeBlocks)
    runDFS(MBB);

  std::reverse(PostOrder.begin(), PostOrder.end());

  // Build one scope-level acyclic topological ordering; per-B_dst lookahead is
  // strictly bounded by RegionSchedMaxBlocks / RegionSchedMaxLookahead /
  // RegionSchedMaxInsts inside computeReachableProbs & scheduleDstBlock so no
  // parent-child edges are severed at arbitrary slice boundaries.
  if (PostOrder.size() >= 2) {
    AcyclicRegion Reg;
    Reg.Loop = L;
    Reg.Blocks.reserve(PostOrder.size());
    for (unsigned I = 0, E = PostOrder.size(); I < E; ++I) {
      Reg.Blocks.push_back(PostOrder[I]);
      Reg.BlockIndex[PostOrder[I]] = I;
    }
    Regions.push_back(std::move(Reg));
  }
}

DstBlockState
MachineRegionSchedulerImpl::analyzeDstBlock(MachineBasicBlock &DstBB) const {
  DstBlockState State;
  State.MBB = &DstBB;

  MachineBasicBlock::iterator FirstNonPHI =
      DstBB.SkipPHIsLabelsAndDebug(DstBB.begin());
  MachineBasicBlock::iterator FirstTerm = DstBB.getFirstTerminator();

  // Never insert inside an active stack-adjusting ADJCALLSTACKDOWN..UP bracket.
  // When hasReservedCallFrame(MF) is true, call-frame pseudos do not modify SP
  // and pure virtual-register ops may safely be inserted before terminators.
  unsigned SetupOpc = TII.getCallFrameSetupOpcode();
  unsigned DestroyOpc = TII.getCallFrameDestroyOpcode();
  int CallFrameDepth = 0;
  MachineBasicBlock::iterator LastZeroDepthPt = FirstNonPHI;
  bool SawZeroDepth = true;

  if (!HasReservedCallFrame) {
    for (MachineBasicBlock::iterator It = DstBB.begin(); It != FirstTerm;
         ++It) {
      unsigned Opc = It->getOpcode();
      if (Opc == SetupOpc) {
        if (CallFrameDepth == 0)
          LastZeroDepthPt = It;
        ++CallFrameDepth;
      } else if (Opc == DestroyOpc) {
        if (CallFrameDepth > 0)
          --CallFrameDepth;
        if (CallFrameDepth == 0)
          LastZeroDepthPt = std::next(It);
      }
    }
  }

  if (CallFrameDepth == 0) {
    State.SafeInsertPt = FirstTerm;
  } else {
    State.SafeInsertPt = LastZeroDepthPt;
    if (State.SafeInsertPt == DstBB.begin() && FirstNonPHI != DstBB.begin())
      SawZeroDepth = false;
  }

  if (!SawZeroDepth)
    return State;

  // Reject destination blocks that end in INLINEASM_BR (unusual control flow).
  for (MachineBasicBlock::iterator It = FirstTerm; It != DstBB.end(); ++It) {
    if (It->getOpcode() == TargetOpcode::INLINEASM_BR)
      return State;
  }

  // Record instructions strictly before SafeInsertPt and estimate critical
  // depth and open issue slots in DstBB. If DstBB contains a call before
  // SafeInsertPt, the call terminates its instruction group, so only
  // instructions after the last call compete for issue slots at SafeInsertPt
  // (while all pre-call defs are already ready at cycle 0 of the post-call
  // tail).
  MachineBasicBlock::iterator TailStart = DstBB.begin();
  for (MachineBasicBlock::iterator It = DstBB.begin();
       It != State.SafeInsertPt; ++It) {
    State.InstsBeforeInsertPt.insert(&*It);
    if (It->isCall())
      TailStart = std::next(It);
  }

  unsigned MaxDepth = 1;
  unsigned NumOps = 0;

  for (MachineBasicBlock::iterator It = TailStart; It != DstBB.end(); ++It) {
    const MachineInstr &MI = *It;
    if (!isCountableOp(MI))
      continue;
    ++NumOps;

    unsigned StartCycle = 0;
    for (const MachineOperand &MO : MI.all_uses()) {
      if (!MO.isReg() || !MO.getReg().isVirtual() || MO.isUndef())
        continue;
      if (auto CIt = State.LocalReadyCycle.find(MO.getReg());
          CIt != State.LocalReadyCycle.end()) {
        unsigned Ready = CIt->second;
        // On EPIC targets, a compare feeding a conditional branch has 0-cycle
        // bypass (same instruction group).
        if ((MI.isBranch() || MI.isTerminator()) && Ready > 0) {
          if (const MachineInstr *DefMI = MRI.getUniqueVRegDef(MO.getReg());
              DefMI && DefMI->isCompare())
            --Ready;
        }
        StartCycle = std::max(StartCycle, Ready);
      }
    }

    unsigned Lat = getModelInstrLatency(SchedModel, MF.getSubtarget(), MI);
    unsigned EndCycle = StartCycle + std::max(1u, Lat);
    MaxDepth = std::max(MaxDepth, EndCycle);

    for (const MachineOperand &MO : MI.all_defs()) {
      if (MO.isReg() && MO.getReg().isVirtual())
        State.LocalReadyCycle[MO.getReg()] = StartCycle + std::max(1u, Lat);
    }
  }

  State.NumOps = NumOps;
  State.CritDepth = MaxDepth;
  unsigned MinCycles =
      std::max({1u, MaxDepth, (NumOps + IssueWidth - 1) / IssueWidth});
  unsigned Capacity = MinCycles * IssueWidth;
  State.FreeSlots = (Capacity > NumOps) ? (Capacity - NumOps) : 0;
  State.Valid = true;
  return State;
}

void MachineRegionSchedulerImpl::computeReachableProbs(
    const AcyclicRegion &Reg, unsigned DstIdx, SmallVectorImpl<double> &Probs,
    SmallVectorImpl<unsigned> &ReachableOrder) const {
  const unsigned N = Reg.Blocks.size();
  Probs.assign(N, 0.0);
  ReachableOrder.clear();
  Probs[DstIdx] = 1.0;

  MachineBasicBlock *DstBB = Reg.Blocks[DstIdx];
  MachineBasicBlock *LoopHdr = Reg.Loop ? Reg.Loop->getHeader() : nullptr;
  const double MinProb = static_cast<double>(RegionSchedMinProbPct) / 100.0;
  const unsigned MaxLookahead = RegionSchedMaxLookahead;
  const unsigned MaxVisited =
      std::max(2u, static_cast<unsigned>(RegionSchedMaxBlocks));
  const unsigned MaxScannedInsts =
      std::max(16u, static_cast<unsigned>(RegionSchedMaxInsts));

  unsigned VisitedBlocks = 0;
  unsigned ScannedInsts = 0;

  for (unsigned I = DstIdx; I < N; ++I) {
    double P = Probs[I];
    if (P <= 0.0)
      continue;
    if (++VisitedBlocks > MaxVisited)
      break;
    MachineBasicBlock *U = Reg.Blocks[I];
    // Never hoist from or propagate probabilities through EH pads or
    // inlineasm_br indirect targets.
    if (I != DstIdx && (U->isEHPad() || U->isInlineAsmBrIndirectTarget()))
      continue;

    bool IsColdDirectSucc = P >= 0.03 && DstBB->isSuccessor(U);
    if (I != DstIdx && (P >= MinProb || IsColdDirectSucc) &&
        MDT.dominates(DstBB, U) && MLI.getLoopFor(U) == Reg.Loop) {
      ReachableOrder.push_back(I);
      ScannedInsts += U->size();
      if (ReachableOrder.size() >= MaxLookahead ||
          ScannedInsts >= MaxScannedInsts)
        break;
    }

    unsigned SuccIdx = 0;
    for (MachineBasicBlock *V : U->successors()) {
      unsigned CurSuccIdx = SuccIdx++;
      if (V == LoopHdr || MDT.dominates(V, U))
        continue;
      auto VIt = Reg.BlockIndex.find(V);
      if (VIt == Reg.BlockIndex.end() || VIt->second <= I)
        continue;
      BranchProbability BP = MBPI.getEdgeProbability(U, CurSuccIdx);
      double EdgeP = static_cast<double>(BP.getNumerator()) /
                     static_cast<double>(BranchProbability::getDenominator());
      Probs[VIt->second] = std::min(1.0, Probs[VIt->second] + P * EdgeP);
    }
  }
}

PathSummary
MachineRegionSchedulerImpl::analyzePath(const DstBlockState &Dst,
                                        MachineBasicBlock &HomeBB,
                                        MachineLoop *CurLoop) const {
  PathSummary Summary;
  MachineBasicBlock *DstBB = Dst.MBB;

  if (HomeBB.isEHPad() || HomeBB.isInlineAsmBrIndirectTarget())
    return Summary;

  // Walk backwards in the TRUE CFG from HomeBB's predecessors stopping at
  // DstBB. Because DstBB dominates HomeBB, this visits every block strictly on
  // ANY path from DstBB to HomeBB (including inner loops or side joins).
  SmallPtrSet<MachineBasicBlock *, 32> Visited;
  SmallVector<MachineBasicBlock *, 16> Worklist;

  auto isUnsafeIntermediateBB = [](const MachineBasicBlock *MBB) -> bool {
    if (MBB->isEHPad() || MBB->hasEHPadSuccessor() ||
        MBB->mayHaveInlineAsmBr() || MBB->isInlineAsmBrIndirectTarget())
      return true;
    for (const MachineInstr &Term : MBB->terminators()) {
      if (Term.isEHScopeReturn())
        return true;
    }
    return false;
  };

  auto enqueuePreds = [&](MachineBasicBlock *Cur) -> bool {
    if (Cur->pred_empty())
      return false;
    for (MachineBasicBlock *Pred : Cur->predecessors()) {
      if (Pred == DstBB)
        continue;
      // Reject irreducible cycles returning to HomeBB without passing DstBB.
      if (Pred == &HomeBB)
        return false;
      if (!MDT.isReachableFromEntry(Pred))
        continue;
      // Every reachable block on a path from DstBB to HomeBB must be dominated
      // by DstBB, remain in the same loop scope (never hoist across an inner
      // loop), and not traverse EH / inlineasm_br edges.
      if (!MDT.dominates(DstBB, Pred) || MLI.getLoopFor(Pred) != CurLoop ||
          isUnsafeIntermediateBB(Pred))
        return false;
      if (Visited.insert(Pred).second) {
        if (Visited.size() > MaxInterveningBlocks)
          return false;
        Summary.BetweenBlocks.push_back(Pred);
        Worklist.push_back(Pred);
      }
    }
    return true;
  };

  if (!enqueuePreds(&HomeBB))
    return Summary;

  while (!Worklist.empty()) {
    MachineBasicBlock *Cur = Worklist.pop_back_val();
    if (!enqueuePreds(Cur))
      return Summary;
  }

  unsigned SetupOpc = TII.getCallFrameSetupOpcode();
  unsigned DestroyOpc = TII.getCallFrameDestroyOpcode();
  bool UnbalancedCallFrame = false;

  auto scanRange = [&](MachineBasicBlock::const_iterator Begin,
                       MachineBasicBlock::const_iterator End) {
    int FrameDepth = 0;
    for (auto It = Begin; It != End; ++It) {
      const MachineInstr &MI = *It;
      unsigned Opc = MI.getOpcode();
      if (Opc == SetupOpc) {
        if (!HasReservedCallFrame) {
          ++FrameDepth;
          Summary.HasPhysRegBarrierBetween = true;
        }
        continue;
      }
      if (Opc == DestroyOpc) {
        if (!HasReservedCallFrame) {
          if (FrameDepth == 0)
            UnbalancedCallFrame = true;
          else
            --FrameDepth;
          Summary.HasPhysRegBarrierBetween = true;
        }
        continue;
      }
      if (MI.isLifetimeMarker()) {
        Summary.HasMemBarrierBetween = true;
        continue;
      }
      if (MI.isDebugInstr() || MI.isMetaInstruction() || MI.isPosition())
        continue;
      if (MI.isCall())
        Summary.HasCallBetween = true;
      if (isMemBarrierInst(MI, TII, HasReservedCallFrame))
        Summary.HasMemBarrierBetween = true;
      if (isPhysRegBarrierInst(MI, TII, HasReservedCallFrame))
        Summary.HasPhysRegBarrierBetween = true;
      if (MI.mayStore() && !Summary.HasMemBarrierBetween)
        Summary.InterveningStores.push_back(&MI);
    }
    if (FrameDepth != 0)
      UnbalancedCallFrame = true;
  };

  // Scan [Dst.SafeInsertPt, DstBB->end()) and every block in BetweenBlocks.
  scanRange(Dst.SafeInsertPt, DstBB->end());
  for (const MachineBasicBlock *MBB : Summary.BetweenBlocks)
    scanRange(MBB->begin(), MBB->end());

  if (UnbalancedCallFrame)
    return Summary;

  Summary.Valid = true;
  return Summary;
}

bool MachineRegionSchedulerImpl::canAllocateCrossBlockALAT(
    const MachineBasicBlock &DstBB, const PathSummary &Path,
    const MachineBasicBlock &HomeBB) const {
  if (MaxActiveALAT == 0)
    return false;
  if (BlockActiveALAT[DstBB.getNumber()] >= MaxActiveALAT ||
      BlockActiveALAT[HomeBB.getNumber()] >= MaxActiveALAT)
    return false;
  for (const MachineBasicBlock *BetweenBB : Path.BetweenBlocks) {
    if (BlockActiveALAT[BetweenBB->getNumber()] >= MaxActiveALAT)
      return false;
  }
  return true;
}

void MachineRegionSchedulerImpl::recordCrossBlockALAT(
    const MachineBasicBlock &DstBB, const PathSummary &Path,
    const MachineBasicBlock &HomeBB) {
  ++BlockActiveALAT[DstBB.getNumber()];
  for (const MachineBasicBlock *BetweenBB : Path.BetweenBlocks)
    ++BlockActiveALAT[BetweenBB->getNumber()];
  ++BlockActiveALAT[HomeBB.getNumber()];
}

bool MachineRegionSchedulerImpl::shouldPreserveDiamondCmp(
    const MachineInstr &MI, const MachineBasicBlock &HomeBB) const {
  if (!RegionSchedPreserveDiamondCmp || !MI.isCompare() ||
      HomeBB.succ_size() != 2)
    return false;
  bool FeedsHomeBranch = false;
  for (const MachineOperand &MO : MI.all_defs()) {
    if (!MO.isReg() || !MO.getReg().isVirtual() || MO.isDead())
      continue;
    for (const MachineInstr &User : MRI.use_nodbg_instructions(MO.getReg())) {
      if (User.getParent() == &HomeBB && User.isBranch()) {
        FeedsHomeBranch = true;
        break;
      }
    }
    if (FeedsHomeBranch)
      break;
  }
  if (!FeedsHomeBranch)
    return false;
  auto SIt = HomeBB.succ_begin();
  const MachineBasicBlock *S0 = *SIt++;
  const MachineBasicBlock *S1 = *SIt;
  auto isSmallArm = [](const MachineBasicBlock *B) {
    return B->size() <= 14 && B->succ_size() <= 1;
  };
  return (isSmallArm(S0) && isSmallArm(S1) &&
          ((S0->succ_empty() && S1->succ_empty()) ||
           (!S0->succ_empty() && !S1->succ_empty() &&
            *S0->succ_begin() == *S1->succ_begin()))) ||
         (isSmallArm(S0) && !S0->succ_empty() && *S0->succ_begin() == S1) ||
         (isSmallArm(S1) && !S1->succ_empty() && *S1->succ_begin() == S0);
}

bool MachineRegionSchedulerImpl::classifyHoistableInst(
    const MachineInstr &MI, const MachineBasicBlock &HomeBB, double Prob,
    bool IsUncondReach, LoadAliasStatus AliasStatus,
    TargetInstrInfo::SpecLoadKind &OutSpecKind) const {
  OutSpecKind = TargetInstrInfo::SpecLoadKind::None;
  if (MI.isPHI() || MI.isDebugInstr() || MI.isMetaInstruction() ||
      MI.isPosition() || MI.isLabel() || MI.isTerminator() || MI.isBranch() ||
      MI.isReturn() || MI.isCall() || MI.isInlineAsm() || MI.isConvergent() ||
      MI.hasUnmodeledSideEffects() || MI.isBundled() || MI.mayStore() ||
      MI.hasOrderedMemoryRef() || MI.isCopy() || MI.isTransient())
    return false;

  unsigned Opc = MI.getOpcode();
  if (Opc == TII.getCallFrameSetupOpcode() ||
      Opc == TII.getCallFrameDestroyOpcode())
    return false;

  if (!TII.isSafeToMove(MI, &HomeBB, MF) ||
      TII.isSchedulingBoundary(MI, &HomeBB, MF))
    return false;

  // When a compare directly feeds a conditional branch of a small diamond/
  // hammock header, keeping it in HomeBB preserves single-block complement
  // predicate discovery for downstream hyperblock IfConversion.
  if (shouldPreserveDiamondCmp(MI, HomeBB))
    return false;

  if (MI.mayLoad()) {
    if (AliasStatus == LoadAliasStatus::Blocked)
      return false;

    const bool IsSafeAddr = TII.isSafeMemoryAddress(MI, MF);
    const bool OptForSize =
        MF.getFunction().hasOptSize() || MF.getFunction().hasMinSize();

    if (AliasStatus == LoadAliasStatus::NoAlias) {
      if (IsSafeAddr)
        return true;
      const double ControlSpecMinProb =
          static_cast<double>(RegionSchedControlSpecMinProbPct) / 100.0;
      if (!IsUncondReach && RegionSchedEnableControlSpec && !OptForSize &&
          Prob >= ControlSpecMinProb &&
          TII.canSpeculateLoad(MI, TargetInstrInfo::SpecLoadKind::ControlSpec)) {
        OutSpecKind = TargetInstrInfo::SpecLoadKind::ControlSpec;
        return true;
      }
      return false;
    }

    // AliasStatus == LoadAliasStatus::Advanceable (may-alias store(s) present,
    // all verified by canAdvanceLoadAcrossStore).
    if (!RegionSchedEnableDataSpec || OptForSize || MaxActiveALAT == 0)
      return false;
    if (IsSafeAddr || IsUncondReach) {
      const double DataSpecMinProb =
          static_cast<double>(RegionSchedDataSpecMinProbPct) / 100.0;
      if (Prob >= DataSpecMinProb &&
          TII.canSpeculateLoad(MI, TargetInstrInfo::SpecLoadKind::DataSpec)) {
        OutSpecKind = TargetInstrInfo::SpecLoadKind::DataSpec;
        return true;
      }
      return false;
    }

    const double ControlDataSpecMinProb =
        static_cast<double>(RegionSchedControlDataSpecMinProbPct) / 100.0;
    if (Prob >= ControlDataSpecMinProb &&
        TII.canSpeculateLoad(MI,
                             TargetInstrInfo::SpecLoadKind::ControlDataSpec)) {
      OutSpecKind = TargetInstrInfo::SpecLoadKind::ControlDataSpec;
      return true;
    }
    return false;
  }

  if (MI.mayRaiseFPException())
    return false;

  return TII.isSafeToSpeculateALU(MI);
}

bool MachineRegionSchedulerImpl::checkReservedPhysRegInvariant(
    MCRegister PhysReg, const DstBlockState &Dst, const PathSummary &Path,
    const MachineBasicBlock &HomeBB, const MachineInstr &TargetMI) const {
  auto modifies = [&](const MachineInstr &MI) -> bool {
    if (MI.isDebugInstr() || MI.isMetaInstruction() || MI.isPosition())
      return false;
    if (HasReservedCallFrame && isCallFramePseudo(MI, TII))
      return false;
    if (isPhysRegBarrierInst(MI, TII, HasReservedCallFrame))
      return true;
    return MI.modifiesRegister(PhysReg, &TRI);
  };

  for (MachineBasicBlock::const_iterator It = Dst.SafeInsertPt;
       It != Dst.MBB->end(); ++It) {
    if (modifies(*It))
      return false;
  }
  for (const MachineBasicBlock *MBB : Path.BetweenBlocks) {
    for (const MachineInstr &MI : *MBB) {
      if (modifies(MI))
        return false;
    }
  }
  for (const MachineInstr &MI : HomeBB) {
    if (&MI == &TargetMI)
      break;
    if (modifies(MI))
      return false;
  }
  return true;
}

bool MachineRegionSchedulerImpl::checkStaticOperands(
    const MachineInstr &MI, const DstBlockState &Dst, const PathSummary &Path,
    const MachineBasicBlock &HomeBB, bool SawPhysBarrierInHome) const {
  bool HasLiveVirtDef = false;

  for (const MachineOperand &MO : MI.operands()) {
    if (MO.isRegMask())
      return false;
    if (MO.isFI()) {
      // Frame-index pseudos implicitly depend on the frame/stack base register
      // (sp or fp) after PEI; require that base register to be invariant along
      // every path from DstBB's insertion point to MI.
      if (Path.HasPhysRegBarrierBetween || SawPhysBarrierInHome)
        return false;
      Register FrameReg = TRI.getFrameRegister(MF);
      if (!FrameReg.isPhysical() ||
          !checkReservedPhysRegInvariant(FrameReg.asMCReg(), Dst, Path, HomeBB,
                                         MI))
        return false;
      continue;
    }
    if (!MO.isReg() || !MO.getReg().isValid())
      continue;

    Register Reg = MO.getReg();
    if (MO.isDef()) {
      if (Reg.isPhysical()) {
        // Allow dead writes to hardwired architectural sink registers (e.g.,
        // dead $p0 on dual-output compares). Reject all other physreg defs.
        if (!MO.isDead() || MO.isEarlyClobber() ||
            !TRI.isConstantPhysReg(Reg.asMCReg()))
          return false;
      } else {
        if (!TII.isSafeToMoveRegClassDefs(MRI.getRegClass(Reg)))
          return false;
        if (!MO.isDead() && !MRI.use_nodbg_empty(Reg))
          HasLiveVirtDef = true;
      }
      continue;
    }

    // Register use.
    if (MO.isUndef())
      continue;
    if (Reg.isPhysical()) {
      MCRegister PhysReg = Reg.asMCReg();
      if (TRI.isConstantPhysReg(PhysReg) ||
          TRI.isCallerPreservedPhysReg(PhysReg, MF))
        continue;
      if (!MRI.isReserved(PhysReg))
        return false;
      if (Path.HasPhysRegBarrierBetween || SawPhysBarrierInHome)
        return false;
      if (!checkReservedPhysRegInvariant(PhysReg, Dst, Path, HomeBB, MI))
        return false;
    } else {
      if (!MRI.getUniqueVRegDef(Reg))
        return false;
    }
  }

  return HasLiveVirtDef;
}

LoadAliasStatus MachineRegionSchedulerImpl::analyzeLoadAliasing(
    const MachineInstr &LoadMI, const PathSummary &Path,
    bool SawMemBarrierInHome,
    ArrayRef<const MachineInstr *> HomeStoresBefore) const {
  // Dereferenceable invariant loads (e.g., GOT / constant pool) cannot alias
  // stores or calls.
  if (LoadMI.isDereferenceableInvariantLoad())
    return LoadAliasStatus::NoAlias;

  if (Path.HasMemBarrierBetween || SawMemBarrierInHome)
    return LoadAliasStatus::Blocked;

  BatchAAResults *AA = BAA ? &*BAA : nullptr;
  bool SawMayAlias = false;
  auto checkStores = [&](ArrayRef<const MachineInstr *> Stores) -> bool {
    for (const MachineInstr *StoreMI : Stores) {
      if (!LoadMI.mayAlias(AA, *StoreMI, /*UseTBAA=*/true))
        continue;
      SawMayAlias = true;
      if (!RegionSchedEnableDataSpec || MaxActiveALAT == 0 ||
          !TII.canAdvanceLoadAcrossStore(LoadMI, *StoreMI, RawAA))
        return false;
    }
    return true;
  };

  if (!checkStores(Path.InterveningStores) || !checkStores(HomeStoresBefore))
    return LoadAliasStatus::Blocked;

  return SawMayAlias ? LoadAliasStatus::Advanceable : LoadAliasStatus::NoAlias;
}

bool MachineRegionSchedulerImpl::checkDataReadiness(
    const MachineInstr &MI, const DstBlockState &Dst,
    unsigned &OutChainDepth) const {
  unsigned MaxUseChain = 0;

  for (const MachineOperand &MO : MI.all_uses()) {
    if (!MO.isReg() || !MO.getReg().isVirtual() || MO.isUndef())
      continue;
    Register VReg = MO.getReg();
    const MachineInstr *DefMI = MRI.getUniqueVRegDef(VReg);
    if (!DefMI)
      return false;
    const MachineBasicBlock *DefBB = DefMI->getParent();
    if (DefBB == Dst.MBB) {
      if (!Dst.InstsBeforeInsertPt.contains(DefMI))
        return false;
      if (auto It = Dst.HoistChainDepth.find(VReg);
          It != Dst.HoistChainDepth.end()) {
        MaxUseChain = std::max(MaxUseChain, It->second);
      }
    } else if (!MDT.properlyDominates(DefBB, Dst.MBB)) {
      return false;
    }
  }

  OutChainDepth = MaxUseChain + 1;
  return OutChainDepth <= RegionSchedMaxChainDepth;
}

bool MachineRegionSchedulerImpl::checkSpeculativeLoadReadiness(
    const EligibleInst &Cand, const DstBlockState &Dst,
    ArrayRef<EligibleInst> Eligible, SpecHopPlan &OutPlan) const {
  OutPlan = SpecHopPlan();
  if (!Cand.IsLoad ||
      Cand.SpecKind != TargetInstrInfo::SpecLoadKind::ControlSpec ||
      Dst.CheckedToSpec.empty())
    return false;

  const MachineInstr &LoadMI = *Cand.MI;
  Register BaseReg = TII.getSpecLoadBaseReg(LoadMI);
  if (!BaseReg.isVirtual())
    return false;

  // Verify BaseReg is the only unready virtual operand of LoadMI.
  for (const MachineOperand &MO : LoadMI.all_uses()) {
    if (!MO.isReg() || !MO.getReg().isVirtual() || MO.isUndef())
      continue;
    Register U = MO.getReg();
    if (U == BaseReg)
      continue;
    const MachineInstr *DefMI = MRI.getUniqueVRegDef(U);
    if (!DefMI)
      return false;
    const MachineBasicBlock *DefBB = DefMI->getParent();
    if (DefBB == Dst.MBB) {
      if (!Dst.InstsBeforeInsertPt.contains(DefMI))
        return false;
    } else if (!MDT.properlyDominates(DefBB, Dst.MBB)) {
      return false;
    }
  }

  // Case 1: Direct multi-hop (`ld.s -> ld.s` or `(ld.s+addr) -> ld.s`):
  // BaseReg is directly the checked output of a ControlSpec load already
  // hoisted into DstBB.
  if (auto CIt = Dst.CheckedToSpec.find(BaseReg);
      CIt != Dst.CheckedToSpec.end()) {
    unsigned Depth = CIt->second.ChainDepth + 1;
    if (Depth > RegionSchedMaxChainDepth)
      return false;
    OutPlan.Active = true;
    OutPlan.CheckedBaseReg = BaseReg;
    OutPlan.SpecBaseReg = CIt->second.SpecReg;
    OutPlan.LoadStartCycle = CIt->second.ReadyCycle;
    OutPlan.ChainDepth = Depth;
    return true;
  }

  // Case 2: Address-ALU multi-hop (`ld.s -> addr-ALU -> ld.s`):
  // BaseReg is defined by a single-use pure address op in HomeBB consuming a
  // checked pointer in Dst.CheckedToSpec.
  MachineInstr *AddrMI = MRI.getUniqueVRegDef(BaseReg);
  MachineBasicBlock *HomeBB = Cand.HomeBB;
  if (!AddrMI || AddrMI->getParent() != HomeBB ||
      !MRI.hasOneNonDBGUse(BaseReg))
    return false;
  if (AddrMI->isPHI() || AddrMI->isDebugInstr() || AddrMI->isMetaInstruction() ||
      AddrMI->isPosition() || AddrMI->isLabel() || AddrMI->isTerminator() ||
      AddrMI->isBranch() || AddrMI->isReturn() || AddrMI->isCall() ||
      AddrMI->isInlineAsm() || AddrMI->isConvergent() ||
      AddrMI->hasUnmodeledSideEffects() || AddrMI->isBundled() ||
      AddrMI->mayLoadOrStore() || AddrMI->isCopy() || AddrMI->isTransient() ||
      AddrMI->mayRaiseFPException())
    return false;

  for (const EligibleInst &E : Eligible) {
    if (E.MI == AddrMI && E.Hoisted)
      return false;
  }

  // Verify AddrMI strictly precedes LoadMI in HomeBB without intervening calls
  // or call-frame/physreg barriers.
  unsigned SetupOpc = TII.getCallFrameSetupOpcode();
  unsigned DestroyOpc = TII.getCallFrameDestroyOpcode();
  bool FoundLoadAfterAddr = false;
  for (MachineBasicBlock::const_iterator
           It = std::next(static_cast<const MachineInstr *>(AddrMI)->getIterator()),
           End = HomeBB->end();
       It != End; ++It) {
    if (&*It == &LoadMI) {
      FoundLoadAfterAddr = true;
      break;
    }
    if (It->isDebugInstr() || It->isMetaInstruction() || It->isPosition())
      continue;
    unsigned Opc = It->getOpcode();
    if (It->isCall() ||
        (!HasReservedCallFrame && (Opc == SetupOpc || Opc == DestroyOpc)) ||
        isPhysRegBarrierInst(*It, TII, HasReservedCallFrame))
      return false;
  }
  if (!FoundLoadAfterAddr)
    return false;

  if (!TII.isSafeToSpeculateALU(*AddrMI) ||
      !TII.isSafeToMove(*AddrMI, HomeBB, MF) ||
      TII.isSchedulingBoundary(*AddrMI, HomeBB, MF))
    return false;

  // Verify AddrMI has single live virtual def == BaseReg, exactly one virtual
  // use in Dst.CheckedToSpec, and all other uses ready & non-NaT in DstBB.
  Register CheckedBaseReg;
  SpecCheckedDef CheckedDef;
  unsigned AddrStart = 0;
  bool SawBaseDef = false;
  for (const MachineOperand &MO : AddrMI->operands()) {
    if (MO.isRegMask() || MO.isFI())
      return false;
    if (!MO.isReg() || !MO.getReg().isValid())
      continue;
    Register Reg = MO.getReg();
    if (MO.isDef()) {
      if (Reg.isPhysical()) {
        if (!MO.isDead() || MO.isEarlyClobber() ||
            !TRI.isConstantPhysReg(Reg.asMCReg()))
          return false;
        continue;
      }
      if (SawBaseDef || Reg != BaseReg || MO.isDead() ||
          !TII.isSafeToMoveRegClassDefs(MRI.getRegClass(Reg)))
        return false;
      SawBaseDef = true;
      continue;
    }
    if (MO.isUndef())
      return false;
    if (Reg.isPhysical()) {
      if (!TRI.isConstantPhysReg(Reg.asMCReg()))
        return false;
      continue;
    }
    if (Dst.UncheckedSpecVRegs.contains(Reg))
      return false;
    if (auto CIt = Dst.CheckedToSpec.find(Reg);
        CIt != Dst.CheckedToSpec.end()) {
      if (CheckedBaseReg.isValid())
        return false; // Reject two speculative inputs or duplicate use.
      CheckedBaseReg = Reg;
      CheckedDef = CIt->second;
      AddrStart = std::max(AddrStart, CheckedDef.ReadyCycle);
      continue;
    }
    const MachineInstr *DefMI = MRI.getUniqueVRegDef(Reg);
    if (!DefMI)
      return false;
    const MachineBasicBlock *DefBB = DefMI->getParent();
    if (DefBB == Dst.MBB) {
      if (!Dst.InstsBeforeInsertPt.contains(DefMI))
        return false;
      if (auto RIt = Dst.LocalReadyCycle.find(Reg);
          RIt != Dst.LocalReadyCycle.end())
        AddrStart = std::max(AddrStart, RIt->second);
    } else if (!MDT.properlyDominates(DefBB, Dst.MBB)) {
      return false;
    }
  }
  if (!SawBaseDef || !CheckedBaseReg.isValid())
    return false;

  unsigned Depth = CheckedDef.ChainDepth + 2;
  if (Depth > RegionSchedMaxChainDepth)
    return false;
  if (!TII.canSpeculateAddrLoadChain(*AddrMI, LoadMI, CheckedBaseReg))
    return false;

  unsigned AddrLat =
      std::max(1u, getModelInstrLatency(SchedModel, MF.getSubtarget(), *AddrMI));
  OutPlan.Active = true;
  OutPlan.AddrMI = AddrMI;
  OutPlan.CheckedBaseReg = CheckedBaseReg;
  OutPlan.SpecBaseReg = CheckedDef.SpecReg;
  OutPlan.AddrEndCycle = AddrStart + AddrLat;
  OutPlan.LoadStartCycle = OutPlan.AddrEndCycle;
  OutPlan.ChainDepth = Depth;
  return true;
}

bool MachineRegionSchedulerImpl::scoreCandidate(
    const EligibleInst &Cand, unsigned EligibleIdx, const DstBlockState &Dst,
    const PathSummary &Path, unsigned ChainDepth, const SpecHopPlan &HopPlan,
    ScoredCandidate &OutScored) const {
  const MachineInstr &MI = *Cand.MI;
  const bool IsControlSpec =
      Cand.SpecKind == TargetInstrInfo::SpecLoadKind::ControlSpec;
  const bool IsDataSpec = isDataSpecKind(Cand.SpecKind);
  if (HopPlan.Active) {
    if (Dst.MultiHopSpecCount >= RegionSchedMaxMultiHopSpecPerBlock)
      return false;
    if (Cand.Prob < 0.50)
      return false;
    unsigned NeededOps = HopPlan.AddrMI ? 2u : 1u;
    if (Dst.HoistedCount + NeededOps > RegionSchedMaxHoistPerBlock)
      return false;
    if (Cand.Prob < 0.80 && Dst.FreeSlots < NeededOps)
      return false;
  }
  if (IsControlSpec &&
      Dst.ControlSpecCount >= RegionSchedMaxControlSpecPerBlock)
    return false;
  if (IsDataSpec) {
    if (Dst.DataSpecCount >= RegionSchedMaxDataSpecPerBlock)
      return false;
    if (!canAllocateCrossBlockALAT(*Dst.MBB, Path, *Cand.HomeBB))
      return false;
  }

  // Compute net register-pressure delta per pressure set.
  SmallDenseMap<int, int, 4> DeltaByPSet;
  bool FeedsLoad = false;
  bool FeedsBranch = false;

  for (const MachineOperand &MO : MI.all_defs()) {
    if (!MO.isReg() || !MO.getReg().isVirtual() || MO.isDead())
      continue;
    Register VReg = MO.getReg();
    if (MRI.use_nodbg_empty(VReg))
      continue;
    const int *PSets = TRI.getRegClassPressureSets(MRI.getRegClass(VReg));
    for (const int *P = PSets; PSets && *P != -1; ++P)
      DeltaByPSet[*P] += 1;

    for (const MachineInstr &User : MRI.use_nodbg_instructions(VReg)) {
      if (User.mayLoad())
        FeedsLoad = true;
      if (User.isBranch() || User.isTerminator())
        FeedsBranch = true;
    }
  }

  // Deduplicate virtual uses; if MI is the sole non-debug user of a vreg,
  // hoisting MI terminates its live range at B_dst (DeltaP -= 1).
  SmallVector<Register, 4> UniqueUses;
  for (const MachineOperand &MO : MI.all_uses()) {
    if (!MO.isReg() || !MO.getReg().isVirtual() || MO.isUndef())
      continue;
    Register VReg = MO.getReg();
    if (llvm::is_contained(UniqueUses, VReg))
      continue;
    UniqueUses.push_back(VReg);

    // For speculative loads, the base-address operand remains live until
    // HomePos (consumed by the materialized check/recovery instruction), so
    // hoisting does not shorten its live range.
    if (Cand.SpecKind == TargetInstrInfo::SpecLoadKind::None) {
      bool SoleUser = true;
      for (const MachineInstr &User : MRI.use_nodbg_instructions(VReg)) {
        if (&User != &MI) {
          SoleUser = false;
          break;
        }
      }
      if (SoleUser) {
        const int *PSets = TRI.getRegClassPressureSets(MRI.getRegClass(VReg));
        for (const int *P = PSets; PSets && *P != -1; ++P)
          DeltaByPSet[*P] -= 1;
      }
    }
  }

  // Compute start/end cycle inside DstBB if hoisted. Avoid extending DstBB's
  // critical path beyond its existing cycles for low/medium-probability ALU
  // chains (which would slow down the untaken / early-exit path).
  unsigned Lat =
      std::max(1u, getModelInstrLatency(SchedModel, MF.getSubtarget(), MI));
  unsigned StartCycle = HopPlan.Active ? HopPlan.LoadStartCycle : 0u;
  for (Register VReg : UniqueUses) {
    if (HopPlan.Active && VReg == HopPlan.CheckedBaseReg)
      continue;
    if (auto CIt = Dst.LocalReadyCycle.find(VReg);
        CIt != Dst.LocalReadyCycle.end()) {
      StartCycle = std::max(StartCycle, CIt->second);
    }
  }
  unsigned EndCycle = StartCycle + Lat;
  // A hoisted load's consumers live in B_home (not B_dst), so the load only
  // occupies an issue cycle in B_dst at StartCycle and does not extend B_dst's
  // own exit critical path by its full memory latency (e.g., 6-cycle FP load).
  unsigned DstIssueEnd = Cand.IsLoad ? (StartCycle + 1) : EndCycle;
  unsigned CycleExt =
      (DstIssueEnd > Dst.CritDepth) ? (DstIssueEnd - Dst.CritDepth) : 0;
  const double MinCycleExtProb =
      static_cast<double>(RegionSchedCycleExtProbPct) / 100.0;
  if (CycleExt > 0) {
    if (HopPlan.Active) {
      if (Cand.Prob < 0.80)
        return false;
    } else if (Cand.IsLoad) {
      if (Cand.SpecKind != TargetInstrInfo::SpecLoadKind::None) {
        // When DstBB has open issue slots (e.g., a 1-cycle cmp+br.cond block),
        // permit a 1-cycle extension for a dependent speculative load chain.
        bool AllowShortLoadExt =
            Dst.FreeSlots > 0 && CycleExt == 1 && Cand.Prob >= 0.30;
        if (!AllowShortLoadExt && Cand.Prob < MinCycleExtProb)
          return false;
      }
    } else {
      bool AllowAddrForLoad =
          FeedsLoad && Dst.FreeSlots > 0 && CycleExt == 1 && Cand.Prob >= 0.50;
      if (!AllowAddrForLoad && Cand.Prob < MinCycleExtProb)
        return false;
    }
  }

  // Check slot availability: if DstBB is already full, only allow high-prob
  // loads that start memory latency earlier.
  if (Dst.FreeSlots == 0) {
    if (!Cand.IsLoad || Cand.Prob < 0.65)
      return false;
    if (Cand.SpecKind != TargetInstrInfo::SpecLoadKind::None && Lat < 2 &&
        Cand.Prob < 0.75)
      return false;
  }

  // Enforce per-pressure-set soft cap across {B_dst} U BetweenBlocks.
  double RegPenalty = 0.0;
  int MaxPSetDelta = 0;
  const double CapFrac =
      static_cast<double>(RegionSchedPressureCapPct) / 100.0;
  const double LowProbCapFrac = std::min(CapFrac, 0.70);
  const double EffFrac = (Cand.Prob < 0.50) ? LowProbCapFrac : CapFrac;

  OutScored.PSetDeltas.clear();
  for (auto &[PSet, Delta] : DeltaByPSet) {
    if (Delta == 0)
      continue;
    MaxPSetDelta = std::max(MaxPSetDelta, Delta);
    OutScored.PSetDeltas.push_back({PSet, Delta});
    if (Delta > 0) {
      unsigned Limit = getEffectivePSetLimit(PSet);
      unsigned SoftCap =
          std::max(1u, static_cast<unsigned>(std::floor(Limit * EffFrac)));

      int MaxLive = liveAt(Dst.MBB->getNumber(), PSet);
      for (const MachineBasicBlock *BetweenBB : Path.BetweenBlocks)
        MaxLive = std::max(MaxLive, liveAt(BetweenBB->getNumber(), PSet));

      if (static_cast<unsigned>(std::max(0, MaxLive) + Delta) > SoftCap)
        return false;

      double Weight =
          (static_cast<unsigned>(std::max(0, MaxLive)) > (Limit * 2) / 3) ? 1.6
                                                                          : 1.0;
      RegPenalty += Weight * static_cast<double>(Delta);
    } else {
      RegPenalty += 0.5 * static_cast<double>(Delta);
    }
  }

  // Low-probability non-load ops (e.g., constants/moves from early-return
  // targets) are only hoisted as zero-cycle-extension open-slot fillers.
  // Very cold direct-successor targets (P < MinProb) may only hoist zero-use
  // constant materializers into open slots of DstBB.
  const double MinProb = static_cast<double>(RegionSchedMinProbPct) / 100.0;
  if (Cand.Prob < MinProb) {
    if (Cand.IsLoad || !UniqueUses.empty() || CycleExt > 0 ||
        Dst.FreeSlots == 0 || ChainDepth > 1 || MaxPSetDelta > 1)
      return false;
  } else if (!Cand.IsLoad && Cand.Prob < 0.25) {
    if (CycleExt > 0 || Dst.FreeSlots == 0 || ChainDepth > 1 ||
        MaxPSetDelta > 1)
      return false;
  }

  double EffLat = Cand.IsLoad ? std::max<double>(Lat, 2.0)
                              : static_cast<double>(Lat);
  double CritHeight = EffLat;
  if (Cand.IsLoad)
    CritHeight += 1.5;
  if (FeedsLoad)
    CritHeight += 1.5;
  if (FeedsBranch)
    CritHeight += 1.0;

  double SlotBonus = (Dst.FreeSlots > 0) ? 2.0 : 0.5;
  double CycleExtPenalty =
      (Cand.IsLoad && Dst.FreeSlots > 0 && CycleExt == 1)
          ? 0.5
          : 1.5 * static_cast<double>(CycleExt);
  double ChainPenalty =
      0.25 * static_cast<double>(ChainDepth - 1) + CycleExtPenalty;
  double SpecCost = 0.0;
  if (Cand.SpecKind == TargetInstrInfo::SpecLoadKind::DataSpec)
    SpecCost = 0.45;
  else if (Cand.SpecKind == TargetInstrInfo::SpecLoadKind::ControlDataSpec)
    SpecCost = 0.65;
  else if (Cand.SpecKind == TargetInstrInfo::SpecLoadKind::ControlSpec)
    SpecCost = HopPlan.Active ? 1.35 : 1.0;
  double Priority =
      CritHeight * Cand.Prob + SlotBonus - RegPenalty - ChainPenalty - SpecCost;

  if (Priority <= 0.0)
    return false;

  OutScored.EligibleIdx = EligibleIdx;
  OutScored.ChainDepth = ChainDepth;
  OutScored.StartCycle = StartCycle;
  OutScored.EndCycle = EndCycle;
  OutScored.Priority = Priority;
  OutScored.HopPlan = HopPlan;
  return true;
}

MachineInstr *MachineRegionSchedulerImpl::findSpecDependentALU(
    const EligibleInst &Cand, const ScoredCandidate &Scored,
    const DstBlockState &Dst, ArrayRef<EligibleInst> Eligible,
    unsigned &OutAluEndCycle) const {
  if (Cand.SpecKind != TargetInstrInfo::SpecLoadKind::ControlSpec)
    return nullptr;
  const MachineInstr &LoadMI = *Cand.MI;
  if (LoadMI.getNumOperands() < 2 || !LoadMI.getOperand(0).isReg() ||
      !LoadMI.getOperand(0).isDef() || !LoadMI.getOperand(0).getReg().isVirtual())
    return nullptr;

  Register LoadDstReg = LoadMI.getOperand(0).getReg();
  if (!MRI.hasOneNonDBGUse(LoadDstReg))
    return nullptr;

  MachineInstr &AluMI = *MRI.use_nodbg_instructions(LoadDstReg).begin();
  MachineBasicBlock *HomeBB = Cand.HomeBB;
  MachineBasicBlock *DstBB = Dst.MBB;
  if (AluMI.getParent() != HomeBB)
    return nullptr;
  if (AluMI.isPHI() || AluMI.isDebugInstr() || AluMI.isMetaInstruction() ||
      AluMI.isPosition() || AluMI.isLabel() || AluMI.isTerminator() ||
      AluMI.isBranch() || AluMI.isReturn() || AluMI.isCall() ||
      AluMI.isInlineAsm() || AluMI.isConvergent() ||
      AluMI.hasUnmodeledSideEffects() || AluMI.isBundled() ||
      AluMI.mayLoadOrStore() || AluMI.isCopy() || AluMI.isTransient() ||
      AluMI.mayRaiseFPException())
    return nullptr;

  // Verify AluMI has not already been hoisted.
  for (const EligibleInst &E : Eligible) {
    if (E.MI == &AluMI && E.Hoisted)
      return nullptr;
  }

  // Verify AluMI follows LoadMI in HomeBB with no intervening call or
  // call-frame setup/destroy bracket.
  unsigned SetupOpc = TII.getCallFrameSetupOpcode();
  unsigned DestroyOpc = TII.getCallFrameDestroyOpcode();
  bool FoundAluAfterLoad = false;
  for (MachineBasicBlock::const_iterator It = std::next(LoadMI.getIterator()),
                                         End = HomeBB->end();
       It != End; ++It) {
    if (&*It == &AluMI) {
      FoundAluAfterLoad = true;
      break;
    }
    if (It->isDebugInstr() || It->isMetaInstruction() || It->isPosition())
      continue;
    unsigned Opc = It->getOpcode();
    if (It->isCall() ||
        (!HasReservedCallFrame && (Opc == SetupOpc || Opc == DestroyOpc)) ||
        isPhysRegBarrierInst(*It, TII, HasReservedCallFrame))
      return nullptr;
  }
  if (!FoundAluAfterLoad)
    return nullptr;

  if (!TII.canSpeculateDependentALU(AluMI, LoadMI, LoadDstReg) ||
      !TII.isSafeToSpeculateALU(AluMI) || !TII.isSafeToMove(AluMI, HomeBB, MF) ||
      TII.isSchedulingBoundary(AluMI, HomeBB, MF))
    return nullptr;

  // Verify single live virtual def and non-NaT, dominating source operands.
  Register AluDstReg;
  unsigned AluStart = Scored.EndCycle;
  for (const MachineOperand &MO : AluMI.operands()) {
    if (MO.isRegMask() || MO.isFI())
      return nullptr;
    if (!MO.isReg() || !MO.getReg().isValid())
      continue;
    Register Reg = MO.getReg();
    if (MO.isDef()) {
      if (Reg.isPhysical()) {
        if (!MO.isDead() || MO.isEarlyClobber() ||
            !TRI.isConstantPhysReg(Reg.asMCReg()))
          return nullptr;
        continue;
      }
      if (AluDstReg.isValid() || MO.isDead() || MRI.use_nodbg_empty(Reg) ||
          !TII.isSafeToMoveRegClassDefs(MRI.getRegClass(Reg)))
        return nullptr;
      AluDstReg = Reg;
      continue;
    }
    if (MO.isUndef())
      return nullptr;
    if (Reg == LoadDstReg)
      continue;
    if (Reg.isPhysical()) {
      if (!TRI.isConstantPhysReg(Reg.asMCReg()))
        return nullptr;
      continue;
    }
    if (Dst.UncheckedSpecVRegs.contains(Reg))
      return nullptr;
    const MachineInstr *DefMI = MRI.getUniqueVRegDef(Reg);
    if (!DefMI)
      return nullptr;
    const MachineBasicBlock *DefBB = DefMI->getParent();
    if (DefBB == DstBB) {
      if (!Dst.InstsBeforeInsertPt.contains(DefMI))
        return nullptr;
      if (auto CIt = Dst.LocalReadyCycle.find(Reg);
          CIt != Dst.LocalReadyCycle.end())
        AluStart = std::max(AluStart, CIt->second);
    } else if (!MDT.properlyDominates(DefBB, DstBB)) {
      return nullptr;
    }
  }
  if (!AluDstReg.isValid())
    return nullptr;

  unsigned AluLat =
      std::max(1u, getModelInstrLatency(SchedModel, MF.getSubtarget(), AluMI));
  unsigned AluEnd = AluStart + AluLat;
  // Allow a 1-cycle extension when the speculative dependent ALU computes an
  // address directly feeding another load in HomeBB on a likely path (unlocks
  // multi-hop pointer chasing including FP loads); otherwise require zero cycle
  // extension on DstBB.
  bool FeedsHomeLoad = false;
  for (const MachineInstr &User : MRI.use_nodbg_instructions(AluDstReg)) {
    if (User.getParent() == HomeBB && User.mayLoad()) {
      FeedsHomeLoad = true;
      break;
    }
  }
  unsigned MaxAluEnd =
      (FeedsHomeLoad && Dst.FreeSlots > 0 && Cand.Prob >= 0.45)
          ? (Dst.CritDepth + 1)
          : Dst.CritDepth;
  if (AluEnd > MaxAluEnd)
    return nullptr;

  OutAluEndCycle = AluEnd;
  return &AluMI;
}

void MachineRegionSchedulerImpl::hoistInstruction(
    const EligibleInst &Cand, const ScoredCandidate &Scored, DstBlockState &Dst,
    const PathSummary &Path, MutableArrayRef<EligibleInst> Eligible) {
  MachineInstr *MI = Cand.MI;
  MachineBasicBlock *HomeBB = Cand.HomeBB;
  MachineBasicBlock *DstBB = Dst.MBB;
  const SpecHopPlan &HopPlan = Scored.HopPlan;

  LLVM_DEBUG(dbgs() << "MachineRegionScheduler: hoisting from %bb."
                    << HomeBB->getNumber() << " into %bb." << DstBB->getNumber()
                    << " (P=" << Cand.Prob << ", prio=" << Scored.Priority
                    << ", chain=" << Scored.ChainDepth
                    << ", multiHop=" << HopPlan.Active << "): " << *MI);

  // Check if a 1-hop control-speculative load can also hoist its single-use
  // NaT-propagating dependent ALU instruction in HomeBB above chk.s.
  unsigned ChainAluEndCycle = 0;
  MachineInstr *ChainAluMI =
      HopPlan.Active
          ? nullptr
          : findSpecDependentALU(Cand, Scored, Dst, Eligible, ChainAluEndCycle);

  // Clear kill flags on all uses of MI's (and chained ALU's) virtual source
  // operands across the function so moving earlier never leaves stale kills.
  auto clearUsesKillFlags = [&](MachineInstr &Inst) {
    for (MachineOperand &MO : Inst.all_uses()) {
      if (!MO.isReg() || !MO.getReg().isValid())
        continue;
      MO.setIsKill(false);
      if (MO.getReg().isVirtual())
        MRI.clearKillFlags(MO.getReg());
    }
  };
  clearUsesKillFlags(*MI);
  if (ChainAluMI)
    clearUsesKillFlags(*ChainAluMI);
  if (HopPlan.Active) {
    if (HopPlan.AddrMI)
      clearUsesKillFlags(*HopPlan.AddrMI);
    if (HopPlan.SpecBaseReg.isVirtual())
      MRI.clearKillFlags(HopPlan.SpecBaseReg);
    if (HopPlan.CheckedBaseReg.isVirtual())
      MRI.clearKillFlags(HopPlan.CheckedBaseReg);
  }

  const bool IsSpecLoad =
      Cand.SpecKind != TargetInstrInfo::SpecLoadKind::None;
  MachineBasicBlock::iterator HomePos = std::next(MI->getIterator());
  if (ChainAluMI && HomePos != HomeBB->end() && &*HomePos == ChainAluMI)
    HomePos = std::next(ChainAluMI->getIterator());

  if (IsSpecLoad) {
    bool Converted = TII.convertToSpeculativeLoad(*MI, Cand.SpecKind);
    assert(Converted &&
           "canSpeculateLoad() succeeded but convertToSpeculativeLoad() failed");
    (void)Converted;
  }

  if (HopPlan.Active && !HopPlan.AddrMI) {
    bool Rewrote = TII.rewriteSpecLoadBaseReg(*MI, HopPlan.CheckedBaseReg,
                                              HopPlan.SpecBaseReg);
    assert(Rewrote && "rewriteSpecLoadBaseReg() failed on multi-hop load");
    (void)Rewrote;
  }

  // Splice AddrMI (if multi-hop addr+load), MI, and ChainAluMI into DstBB
  // right before SafeInsertPt.
  if (HopPlan.Active && HopPlan.AddrMI) {
    Register AddrDstReg = HopPlan.AddrMI->getOperand(0).getReg();
    for (MachineOperand &MO :
         llvm::make_early_inc_range(MRI.use_operands(AddrDstReg))) {
      if (MO.isDebug())
        MO.setReg(Register());
    }
    DstBB->splice(Dst.SafeInsertPt, HomeBB, HopPlan.AddrMI);
  }
  DstBB->splice(Dst.SafeInsertPt, HomeBB, MI);
  if (ChainAluMI) {
    // Invalidate any DBG_VALUE uses of the intermediate speculative load vreg
    // since it is no longer materialized as a checked register in HomeBB.
    Register LoadDstReg = MI->getOperand(0).getReg();
    for (MachineOperand &MO :
         llvm::make_early_inc_range(MRI.use_operands(LoadDstReg))) {
      if (MO.isDebug())
        MO.setReg(Register());
    }
    DstBB->splice(Dst.SafeInsertPt, HomeBB, ChainAluMI);
  }

  // Materialize the SSA-tied check at HomePos BEFORE dropping DebugLoc so the
  // check retains the original home source location.
  TargetInstrInfo::SpeculativeCheckInfo CheckInfo;
  if (IsSpecLoad) {
    if (HopPlan.Active && HopPlan.AddrMI) {
      // Create the address+load chain check while AddrMI still references
      // CheckedBaseReg so operand-position analysis is unambiguous, then
      // rewrite AddrMI to consume the speculative SpecBaseReg in DstBB.
      CheckInfo = TII.createSpeculativeAddrLoadCheck(
          *HomeBB, HomePos, *HopPlan.AddrMI, *MI, HopPlan.CheckedBaseReg,
          Cand.SpecKind);
      for (MachineOperand &MO : HopPlan.AddrMI->all_uses()) {
        if (MO.isReg() && MO.getReg() == HopPlan.CheckedBaseReg) {
          MO.setReg(HopPlan.SpecBaseReg);
          MO.setIsKill(false);
        }
      }
    } else if (HopPlan.Active) {
      CheckInfo = TII.createSpeculativeCheckWithBase(
          *HomeBB, HomePos, *MI, Cand.SpecKind, HopPlan.CheckedBaseReg);
    } else if (ChainAluMI) {
      CheckInfo = TII.createSpeculativeChainCheck(*HomeBB, HomePos, *MI,
                                                  *ChainAluMI, Cand.SpecKind);
    } else {
      CheckInfo =
          TII.createSpeculativeCheck(*HomeBB, HomePos, *MI, Cand.SpecKind, {});
    }
    assert(CheckInfo.CheckMI &&
           "createSpeculativeCheck() must materialize a check instruction");
  }

  // Drop debug location when hoisting speculatively across a branch.
  if (DstBB->succ_size() > 1 || Cand.Prob < 1.0) {
    MI->setDebugLoc(DebugLoc());
    if (ChainAluMI)
      ChainAluMI->setDebugLoc(DebugLoc());
    if (HopPlan.Active && HopPlan.AddrMI)
      HopPlan.AddrMI->setDebugLoc(DebugLoc());
  }

  // Update DstBB tracking state.
  Dst.InstsBeforeInsertPt.insert(MI);
  if (HopPlan.Active && HopPlan.AddrMI) {
    Dst.InstsBeforeInsertPt.insert(HopPlan.AddrMI);
    Dst.UncheckedSpecVRegs.insert(HopPlan.AddrMI->getOperand(0).getReg());
    for (EligibleInst &E : Eligible) {
      if (E.MI == HopPlan.AddrMI) {
        E.Hoisted = true;
        break;
      }
    }
  }
  if (ChainAluMI) {
    Dst.InstsBeforeInsertPt.insert(ChainAluMI);
    Dst.UncheckedSpecVRegs.insert(MI->getOperand(0).getReg());
    Dst.UncheckedSpecVRegs.insert(ChainAluMI->getOperand(0).getReg());
    for (EligibleInst &E : Eligible) {
      if (E.MI == ChainAluMI) {
        E.Hoisted = true;
        break;
      }
    }
  }
  if (!IsSpecLoad) {
    for (const MachineOperand &MO : MI->all_defs()) {
      if (MO.isReg() && MO.getReg().isVirtual()) {
        Dst.HoistChainDepth[MO.getReg()] = Scored.ChainDepth;
        Dst.LocalReadyCycle[MO.getReg()] = Scored.EndCycle;
      }
    }
  } else if (Cand.SpecKind == TargetInstrInfo::SpecLoadKind::ControlSpec) {
    ++Dst.ControlSpecCount;
    if (MI->getNumOperands() >= 1 && MI->getOperand(0).isReg() &&
        MI->getOperand(0).getReg().isVirtual())
      Dst.UncheckedSpecVRegs.insert(MI->getOperand(0).getReg());
    if (CheckInfo.CheckMI && CheckInfo.CheckMI->getNumOperands() >= 1 &&
        CheckInfo.CheckMI->getOperand(0).isReg() &&
        CheckInfo.CheckMI->getOperand(0).getReg().isVirtual()) {
      Register CheckedReg = CheckInfo.CheckMI->getOperand(0).getReg();
      Register FinalSpecReg =
          ChainAluMI ? ChainAluMI->getOperand(0).getReg()
                     : MI->getOperand(0).getReg();
      unsigned FinalReady = ChainAluMI ? ChainAluEndCycle : Scored.EndCycle;
      unsigned FinalDepth =
          ChainAluMI ? (Scored.ChainDepth + 1) : Scored.ChainDepth;
      if (FinalSpecReg.isVirtual())
        Dst.CheckedToSpec[CheckedReg] = {FinalSpecReg, FinalReady, FinalDepth};
    }
  } else {
    ++Dst.DataSpecCount;
    recordCrossBlockALAT(*DstBB, Path, *HomeBB);
  }
  ++Dst.NumOps;
  ++Dst.HoistedCount;
  unsigned DstIssueEnd = Cand.IsLoad ? (Scored.StartCycle + 1) : Scored.EndCycle;
  if (HopPlan.Active && HopPlan.AddrMI) {
    ++Dst.NumOps;
    ++Dst.HoistedCount;
    DstIssueEnd = std::max(DstIssueEnd, HopPlan.AddrEndCycle);
  }
  if (ChainAluMI) {
    ++Dst.NumOps;
    ++Dst.HoistedCount;
    DstIssueEnd = std::max(DstIssueEnd, ChainAluEndCycle);
  }
  Dst.CritDepth = std::max(Dst.CritDepth, DstIssueEnd);
  unsigned MinCycles = std::max(
      {1u, Dst.CritDepth, (Dst.NumOps + IssueWidth - 1) / IssueWidth});
  unsigned Capacity = MinCycles * IssueWidth;
  Dst.FreeSlots = (Capacity > Dst.NumOps) ? (Capacity - Dst.NumOps) : 0;

  // Update incremental inter-block register pressure across
  // {DstBB} U Path.BetweenBlocks.
  for (auto [PSet, Delta] : Scored.PSetDeltas) {
    liveAt(DstBB->getNumber(), PSet) += Delta;
    for (const MachineBasicBlock *BetweenBB : Path.BetweenBlocks)
      liveAt(BetweenBB->getNumber(), PSet) += Delta;
  }

  ++NumInstsHoisted;
  if (HopPlan.Active) {
    ++Dst.MultiHopSpecCount;
    ++NumMultiHopSpecLoadsHoisted;
    if (HopPlan.AddrMI)
      ++NumInstsHoisted;
  }
  if (ChainAluMI) {
    ++NumInstsHoisted;
    ++NumSpecALUChainsHoisted;
  }
  if (Cand.SpecKind == TargetInstrInfo::SpecLoadKind::ControlSpec)
    ++NumControlSpecLoadsHoisted;
  else if (Cand.SpecKind == TargetInstrInfo::SpecLoadKind::DataSpec)
    ++NumDataSpecLoadsHoisted;
  else if (Cand.SpecKind == TargetInstrInfo::SpecLoadKind::ControlDataSpec)
    ++NumControlDataSpecLoadsHoisted;
  else if (Cand.IsLoad)
    ++NumSafeLoadsHoisted;
  else
    ++NumALUHoisted;
}

bool MachineRegionSchedulerImpl::scheduleDstBlock(const AcyclicRegion &Reg,
                                                  unsigned DstIdx) {
  MachineBasicBlock *DstBB = Reg.Blocks[DstIdx];
  if (DstBB->isEHPad() || DstBB->succ_empty() || !DstBB->isLegalToHoistInto())
    return false;

  DstBlockState Dst = analyzeDstBlock(*DstBB);
  if (!Dst.Valid)
    return false;

  SmallVector<double, 64> Probs;
  SmallVector<unsigned, 16> ReachableOrder;
  computeReachableProbs(Reg, DstIdx, Probs, ReachableOrder);
  if (ReachableOrder.empty())
    return false;

  // Phase A: Analyze paths once per lookahead block and collect all statically
  // legal candidates.
  SmallVector<PathSummary, 16> Paths;
  SmallVector<EligibleInst, 64> Eligible;

  unsigned SetupOpc = TII.getCallFrameSetupOpcode();
  unsigned DestroyOpc = TII.getCallFrameDestroyOpcode();

  for (unsigned HomeIdx : ReachableOrder) {
    MachineBasicBlock *HomeBB = Reg.Blocks[HomeIdx];
    PathSummary Path = analyzePath(Dst, *HomeBB, Reg.Loop);
    if (!Path.Valid || Path.HasCallBetween)
      continue;

    unsigned PathIdx = Paths.size();
    Paths.push_back(std::move(Path));
    const PathSummary &StoredPath = Paths.back();

    int CallFrameDepth = 0;
    bool SawCallInHome = false;
    bool SawMemBarrierInHome = false;
    bool SawPhysBarrierInHome = false;
    SmallVector<const MachineInstr *, 16> HomeStoresBefore;

    for (MachineInstr &MI : *HomeBB) {
      unsigned Opc = MI.getOpcode();
      if (Opc == SetupOpc) {
        if (!HasReservedCallFrame) {
          ++CallFrameDepth;
          SawPhysBarrierInHome = true;
        }
        continue;
      }
      if (Opc == DestroyOpc) {
        if (!HasReservedCallFrame) {
          if (CallFrameDepth == 0) {
            // HomeBB closes an unbalanced cross-BB call-frame bracket; discard
            // any instructions collected from inside that bracket and stop.
            while (!Eligible.empty() && Eligible.back().HomeBB == HomeBB)
              Eligible.pop_back();
            break;
          }
          --CallFrameDepth;
          SawPhysBarrierInHome = true;
        }
        continue;
      }

      if (MI.isLifetimeMarker()) {
        SawMemBarrierInHome = true;
        continue;
      }

      if (MI.isDebugInstr() || MI.isMetaInstruction() || MI.isPosition())
        continue;

      if (MI.isCall())
        SawCallInHome = true;

      // Never hoist across a call in B_home (avoids call-crossing register
      // pressure bloat) or out of an open call-frame setup bracket.
      if (!SawCallInHome && CallFrameDepth == 0) {
        const bool IsLoad = MI.mayLoad();
        const bool IsUncondReach =
            DstBB->succ_size() <= 1 && StoredPath.BetweenBlocks.empty();
        LoadAliasStatus AliasStatus =
            IsLoad ? analyzeLoadAliasing(MI, StoredPath, SawMemBarrierInHome,
                                         HomeStoresBefore)
                   : LoadAliasStatus::NoAlias;
        TargetInstrInfo::SpecLoadKind SpecKind =
            TargetInstrInfo::SpecLoadKind::None;
        if (classifyHoistableInst(MI, *HomeBB, Probs[HomeIdx], IsUncondReach,
                                  AliasStatus, SpecKind) &&
            checkStaticOperands(MI, Dst, StoredPath, *HomeBB,
                                SawPhysBarrierInHome)) {
          EligibleInst E;
          E.MI = &MI;
          E.HomeBB = HomeBB;
          E.PathIdx = PathIdx;
          E.Prob = Probs[HomeIdx];
          E.IsLoad = IsLoad;
          E.SpecKind = SpecKind;
          Eligible.push_back(E);
        }
      }

      if (isMemBarrierInst(MI, TII, HasReservedCallFrame))
        SawMemBarrierInHome = true;
      if (isPhysRegBarrierInst(MI, TII, HasReservedCallFrame))
        SawPhysBarrierInHome = true;
      if (MI.mayStore() && !SawMemBarrierInHome)
        HomeStoresBefore.push_back(&MI);
    }
  }

  if (Eligible.empty())
    return false;

  // Phase B: Priority-driven wavefront hoisting loop (unlocking multi-hop
  // chains up to RegionSchedMaxChainDepth).
  bool Changed = false;
  const unsigned MaxHoist = RegionSchedMaxHoistPerBlock;

  while (Dst.HoistedCount < MaxHoist) {
    bool FoundBest = false;
    ScoredCandidate Best;

    for (unsigned I = 0, E = Eligible.size(); I < E; ++I) {
      const EligibleInst &Cand = Eligible[I];
      if (Cand.Hoisted)
        continue;

      unsigned ChainDepth = 1;
      SpecHopPlan HopPlan;
      if (!checkDataReadiness(*Cand.MI, Dst, ChainDepth)) {
        if (!checkSpeculativeLoadReadiness(Cand, Dst, Eligible, HopPlan))
          continue;
        ChainDepth = HopPlan.ChainDepth;
      }

      ScoredCandidate Cur;
      if (!scoreCandidate(Cand, I, Dst, Paths[Cand.PathIdx], ChainDepth,
                          HopPlan, Cur))
        continue;

      if (!FoundBest || Cur.Priority > Best.Priority) {
        Best = std::move(Cur);
        FoundBest = true;
      }
    }

    if (!FoundBest)
      break;

    EligibleInst &Chosen = Eligible[Best.EligibleIdx];
    hoistInstruction(Chosen, Best, Dst, Paths[Chosen.PathIdx], Eligible);
    Chosen.Hoisted = true;
    Changed = true;
  }

  return Changed;
}

bool MachineRegionSchedulerImpl::scheduleIntraBlockDataSpec(
    MachineBasicBlock &MBB) {
  if (!RegionSchedEnableDataSpec || MaxActiveALAT == 0 ||
      MF.getFunction().hasOptSize() || MF.getFunction().hasMinSize())
    return false;
  if (MBB.isEHPad() || MBB.isInlineAsmBrIndirectTarget() ||
      !MDT.isReachableFromEntry(&MBB))
    return false;
  if (BlockActiveALAT[MBB.getNumber()] >= MaxActiveALAT)
    return false;

  const unsigned SetupOpc = TII.getCallFrameSetupOpcode();
  const unsigned DestroyOpc = TII.getCallFrameDestroyOpcode();
  BatchAAResults *AA = BAA ? &*BAA : nullptr;

  SmallVector<MachineInstr *, 64> Insts;
  SmallVector<int, 64> FrameDepth;
  SmallVector<unsigned, 64> Epoch;
  SmallVector<unsigned, 64> EpochStartIdx;
  SmallVector<unsigned, 64> EpochBaseCycle;
  SmallVector<unsigned, 64> EstCycle;
  DenseMap<Register, unsigned> DefPos;
  DenseMap<Register, unsigned> MinInsertIdx;
  DenseMap<Register, unsigned> VRegReadyCycle;

  unsigned FirstNonPHIIdx = 0;
  bool SawNonPHI = false;
  int CurFrameDepth = 0;
  unsigned CurEpoch = 0;
  unsigned CurEpochStart = 0;
  unsigned CurEpochBaseCycle = 0;
  SmallVector<unsigned, 16> StoresInEpoch;

  for (MachineInstr &MI : MBB) {
    unsigned Idx = Insts.size();
    Insts.push_back(&MI);

    unsigned Opc = MI.getOpcode();
    if (!HasReservedCallFrame && Opc == SetupOpc)
      ++CurFrameDepth;
    FrameDepth.push_back(CurFrameDepth);
    if (!HasReservedCallFrame && Opc == DestroyOpc) {
      if (CurFrameDepth > 0) {
        --CurFrameDepth;
      } else {
        // An unbalanced cross-BB call-frame destroy implies all earlier
        // instructions in this block lie inside an open call frame.
        for (unsigned K = 0; K <= Idx; ++K)
          FrameDepth[K] = std::max(FrameDepth[K], 1);
      }
    }

    if (!SawNonPHI && !MI.isPHI() && !MI.isLabel() && !MI.isDebugInstr()) {
      FirstNonPHIIdx = Idx;
      SawNonPHI = true;
    }

    const bool IsBarrier =
        MI.isCall() || MI.isLifetimeMarker() || MI.isTerminator() ||
        isMemBarrierInst(MI, TII, HasReservedCallFrame) ||
        isPhysRegBarrierInst(MI, TII, HasReservedCallFrame) ||
        TII.isSchedulingBoundary(MI, &MBB, MF);

    unsigned StartCyc = CurEpochBaseCycle;
    if (isCountableOp(MI)) {
      for (const MachineOperand &MO : MI.all_uses()) {
        if (!MO.isReg() || !MO.getReg().isVirtual() || MO.isUndef())
          continue;
        if (auto It = VRegReadyCycle.find(MO.getReg());
            It != VRegReadyCycle.end())
          StartCyc = std::max(StartCyc, It->second);
      }
      if (MI.mayLoad()) {
        for (unsigned SIdx : StoresInEpoch) {
          if (MI.mayAlias(AA, *Insts[SIdx], /*UseTBAA=*/true))
            StartCyc = std::max(StartCyc, EstCycle[SIdx]);
        }
      }
      unsigned Lat =
          std::max(1u, getModelInstrLatency(SchedModel, MF.getSubtarget(), MI));
      for (const MachineOperand &MO : MI.all_defs()) {
        if (MO.isReg() && MO.getReg().isVirtual()) {
          DefPos[MO.getReg()] = Idx;
          MinInsertIdx[MO.getReg()] = Idx + 1;
          VRegReadyCycle[MO.getReg()] = StartCyc + Lat;
        }
      }
    } else {
      for (const MachineOperand &MO : MI.all_defs()) {
        if (MO.isReg() && MO.getReg().isVirtual()) {
          DefPos[MO.getReg()] = Idx;
          MinInsertIdx[MO.getReg()] = Idx + 1;
          VRegReadyCycle[MO.getReg()] = StartCyc;
        }
      }
    }

    EstCycle.push_back(StartCyc);
    Epoch.push_back(CurEpoch);
    EpochStartIdx.push_back(CurEpochStart);
    EpochBaseCycle.push_back(CurEpochBaseCycle);

    if (IsBarrier) {
      ++CurEpoch;
      CurEpochStart = Idx + 1;
      CurEpochBaseCycle = StartCyc + 1;
      StoresInEpoch.clear();
    } else if (MI.mayStore()) {
      StoresInEpoch.push_back(Idx);
    }
  }

  if (!SawNonPHI || Insts.size() < 2)
    return false;

  const unsigned N = Insts.size();
  const unsigned BaseALAT = BlockActiveALAT[MBB.getNumber()];
  const double CapFrac =
      static_cast<double>(RegionSchedPressureCapPct) / 100.0;
  struct ActiveALATInterval {
    unsigned Lo = 0;
    unsigned Hi = 0;
    SmallVector<std::pair<int, int>, 4> PSetDeltas;
  };
  SmallVector<ActiveALATInterval, 16> ActiveIntervals;

  auto maxOverlapInRange = [&](unsigned Lo, unsigned Hi) -> unsigned {
    unsigned MaxOv = 0;
    auto countAt = [&](unsigned Pt) -> unsigned {
      unsigned Cnt = 0;
      for (const ActiveALATInterval &IV : ActiveIntervals)
        if (IV.Lo <= Pt && Pt <= IV.Hi)
          ++Cnt;
      return Cnt;
    };
    MaxOv = std::max(MaxOv, countAt(Lo));
    for (const ActiveALATInterval &IV : ActiveIntervals) {
      if (IV.Lo >= Lo && IV.Lo <= Hi)
        MaxOv = std::max(MaxOv, countAt(IV.Lo));
    }
    return MaxOv;
  };

  auto maxOverlapPSetInRange = [&](unsigned Lo, unsigned Hi,
                                   int PSet) -> unsigned {
    unsigned MaxOv = 0;
    auto countAt = [&](unsigned Pt) -> unsigned {
      unsigned Cnt = 0;
      for (const ActiveALATInterval &IV : ActiveIntervals) {
        if (IV.Lo <= Pt && Pt <= IV.Hi) {
          for (auto [PS, Delta] : IV.PSetDeltas) {
            if (PS == PSet && Delta > 0)
              Cnt += static_cast<unsigned>(Delta);
          }
        }
      }
      return Cnt;
    };
    MaxOv = std::max(MaxOv, countAt(Lo));
    for (const ActiveALATInterval &IV : ActiveIntervals) {
      if (IV.Lo >= Lo && IV.Lo <= Hi)
        MaxOv = std::max(MaxOv, countAt(IV.Lo));
    }
    return MaxOv;
  };

  bool Changed = false;
  unsigned IntraHoisted = 0;
  SmallVector<bool, 64> MovedEarlier(N, false);

  auto checkPureInstOperands =
      [&](const MachineInstr &MI, bool RequireLiveVirtDef,
          SmallVectorImpl<MCRegister> &ReservedPhysUses,
          SmallVectorImpl<Register> &VirtUses) -> bool {
    bool HasLiveVirtDef = false;
    for (const MachineOperand &MO : MI.operands()) {
      if (MO.isRegMask())
        return false;
      if (MO.isFI()) {
        Register FrameReg = TRI.getFrameRegister(MF);
        if (!FrameReg.isPhysical())
          return false;
        ReservedPhysUses.push_back(FrameReg.asMCReg());
        continue;
      }
      if (!MO.isReg() || !MO.getReg().isValid())
        continue;
      Register Reg = MO.getReg();
      if (MO.isDef()) {
        if (Reg.isPhysical()) {
          if (!MO.isDead() || MO.isEarlyClobber() ||
              !TRI.isConstantPhysReg(Reg.asMCReg()))
            return false;
        } else {
          if (!TII.isSafeToMoveRegClassDefs(MRI.getRegClass(Reg)))
            return false;
          if (!MO.isDead() && !MRI.use_nodbg_empty(Reg))
            HasLiveVirtDef = true;
        }
        continue;
      }
      if (MO.isUndef())
        continue;
      if (Reg.isPhysical()) {
        MCRegister PhysReg = Reg.asMCReg();
        if (TRI.isConstantPhysReg(PhysReg) ||
            TRI.isCallerPreservedPhysReg(PhysReg, MF))
          continue;
        if (!MRI.isReserved(PhysReg))
          return false;
        ReservedPhysUses.push_back(PhysReg);
      } else {
        if (!MRI.getUniqueVRegDef(Reg))
          return false;
        VirtUses.push_back(Reg);
      }
    }
    return !RequireLiveVirtDef || HasLiveVirtDef;
  };

  auto isHoistableIntraAddrOp = [&](unsigned Idx, unsigned EpochStart,
                                    unsigned LoadIdx) -> bool {
    if (Idx < FirstNonPHIIdx || Idx < EpochStart || Idx >= LoadIdx ||
        MovedEarlier[Idx] || FrameDepth[Idx] != 0)
      return false;
    const MachineInstr &AMI = *Insts[Idx];
    if (AMI.isPHI() || AMI.isDebugInstr() || AMI.isMetaInstruction() ||
        AMI.isPosition() || AMI.isLabel() || AMI.isTerminator() ||
        AMI.isBranch() || AMI.isReturn() || AMI.isCall() || AMI.isInlineAsm() ||
        AMI.isConvergent() || AMI.hasUnmodeledSideEffects() ||
        AMI.isBundled() || AMI.mayLoad() || AMI.mayStore() ||
        AMI.hasOrderedMemoryRef() || AMI.isCopy() || AMI.isTransient() ||
        AMI.mayRaiseFPException())
      return false;
    unsigned AOpc = AMI.getOpcode();
    if (AOpc == SetupOpc || AOpc == DestroyOpc)
      return false;
    return TII.isSafeToMove(AMI, &MBB, MF) &&
           !TII.isSchedulingBoundary(AMI, &MBB, MF) &&
           TII.isSafeToSpeculateALU(AMI);
  };

  for (unsigned I = FirstNonPHIIdx;
       I < N && IntraHoisted < RegionSchedMaxIntraDataSpecPerBlock; ++I) {
    if (MovedEarlier[I])
      continue;
    MachineInstr &LoadMI = *Insts[I];
    if (FrameDepth[I] != 0)
      continue;
    if (!LoadMI.mayLoad() || LoadMI.mayStore() || LoadMI.isPHI() ||
        LoadMI.isDebugInstr() || LoadMI.isMetaInstruction() ||
        LoadMI.isPosition() || LoadMI.isLabel() || LoadMI.isTerminator() ||
        LoadMI.isBranch() || LoadMI.isReturn() || LoadMI.isCall() ||
        LoadMI.isInlineAsm() || LoadMI.isConvergent() ||
        LoadMI.hasUnmodeledSideEffects() || LoadMI.isBundled() ||
        LoadMI.hasOrderedMemoryRef() || LoadMI.isCopy() || LoadMI.isTransient())
      continue;
    if (!TII.isSafeToMove(LoadMI, &MBB, MF) ||
        TII.isSchedulingBoundary(LoadMI, &MBB, MF))
      continue;
    if (!TII.canSpeculateLoad(LoadMI, TargetInstrInfo::SpecLoadKind::DataSpec))
      continue;

    const unsigned BaseMinIdx = std::max(FirstNonPHIIdx, EpochStartIdx[I]);
    SmallVector<MCRegister, 4> ReservedPhysUses;
    SmallVector<Register, 4> LoadVirtUses;
    if (!checkPureInstOperands(LoadMI, /*RequireLiveVirtDef=*/true,
                               ReservedPhysUses, LoadVirtUses))
      continue;

    // For high-latency loads (e.g. 6-cycle FP loads), optionally collect up to
    // 2 pure address-computation ops (e.g. adds / shladd) in the same epoch
    // that sit after a may-alias store and block hoisting LoadMI above it.
    const unsigned LoadLat = std::max(
        1u, getModelInstrLatency(SchedModel, MF.getSubtarget(), LoadMI));
    // For low-latency integer loads whose sole non-debug user is a store in
    // the same block (e.g. unrolled byte/word copy `st; ld; st`), advancing to
    // `ld.a` + `ld.c.clr` still serializes `ld.c.clr` behind the prior store
    // while adding an extra M-unit op and live register with no latency gain.
    // (Conservative target-agnostic heuristic: skips store-address sole uses
    // as well to avoid target-specific operand-index assumptions.)
    if (LoadLat < 4 && LoadMI.getNumOperands() >= 1 &&
        LoadMI.getOperand(0).isReg() && LoadMI.getOperand(0).isDef() &&
        LoadMI.getOperand(0).getReg().isVirtual()) {
      Register LoadDst = LoadMI.getOperand(0).getReg();
      if (MRI.hasOneNonDBGUse(LoadDst)) {
        const MachineInstr &SoleUser = *MRI.use_nodbg_instructions(LoadDst).begin();
        if (SoleUser.getParent() == &MBB && SoleUser.mayStore() &&
            !SoleUser.mayLoad())
          continue;
      }
    }
    SmallVector<unsigned, 2> AddrIndices;
    SmallVector<Register, 8> PendingUses(LoadVirtUses.begin(),
                                         LoadVirtUses.end());

    auto computeMinIdxFromUses = [&](unsigned &OutLatestDefIdx) -> unsigned {
      unsigned MinIdx = BaseMinIdx;
      OutLatestDefIdx = N;
      for (Register Reg : PendingUses) {
        auto MIt = MinInsertIdx.find(Reg);
        if (MIt == MinInsertIdx.end())
          continue;
        auto DIt = DefPos.find(Reg);
        unsigned OrigPos = (DIt != DefPos.end()) ? DIt->second : N;
        if (OrigPos < N && llvm::is_contained(AddrIndices, OrigPos))
          continue;
        unsigned ReqIdx = MIt->second;
        if (ReqIdx > MinIdx) {
          MinIdx = ReqIdx;
          OutLatestDefIdx =
              (OrigPos < N && !MovedEarlier[OrigPos]) ? OrigPos : N;
        }
      }
      return MinIdx;
    };

    auto hasStoreBefore = [&](unsigned LimitIdx) -> bool {
      for (unsigned J = LimitIdx; J > BaseMinIdx; --J) {
        const MachineInstr &PrevMI = *Insts[J - 1];
        if (PrevMI.mayStore() &&
            LoadMI.mayAlias(AA, PrevMI, /*UseTBAA=*/true) &&
            TII.canAdvanceLoadAcrossStore(LoadMI, PrevMI, RawAA))
          return true;
      }
      return false;
    };

    unsigned LatestDefIdx = N;
    unsigned MinLegalIdx = computeMinIdxFromUses(LatestDefIdx);
    const unsigned MaxAddrOps = (LoadLat >= 4) ? 3u : 2u;
    while (AddrIndices.size() < MaxAddrOps && LatestDefIdx < I &&
           hasStoreBefore(LatestDefIdx) &&
           isHoistableIntraAddrOp(LatestDefIdx, EpochStartIdx[I], I)) {
      SmallVector<MCRegister, 2> ExtraPhys;
      SmallVector<Register, 4> ExtraVirt;
      if (!checkPureInstOperands(*Insts[LatestDefIdx],
                                 /*RequireLiveVirtDef=*/false, ExtraPhys,
                                 ExtraVirt))
        break;
      AddrIndices.push_back(LatestDefIdx);
      ReservedPhysUses.append(ExtraPhys.begin(), ExtraPhys.end());
      PendingUses.append(ExtraVirt.begin(), ExtraVirt.end());
      MinLegalIdx = computeMinIdxFromUses(LatestDefIdx);
    }

    if (MinLegalIdx >= I)
      continue;

    std::sort(AddrIndices.begin(), AddrIndices.end());

    // Walk backward from I-1 down to MinLegalIdx collecting advanceable
    // may-alias stores; stop at the first un-advanceable aliasing store or
    // modification of any reserved physreg used by LoadMI or AddrIndices.
    unsigned FirstAliasStoreIdx = N;
    unsigned LastAliasStoreIdx = N;
    unsigned NumAliasStores = 0;

    for (unsigned J = I; J > MinLegalIdx; --J) {
      unsigned Idx = J - 1;
      const MachineInstr &PrevMI = *Insts[Idx];
      bool ModifiesPhys = false;
      for (MCRegister PhysReg : ReservedPhysUses) {
        if (PrevMI.modifiesRegister(PhysReg, &TRI)) {
          ModifiesPhys = true;
          break;
        }
      }
      if (ModifiesPhys) {
        MinLegalIdx = Idx + 1;
        break;
      }
      if (!PrevMI.mayStore())
        continue;
      if (!LoadMI.mayAlias(AA, PrevMI, /*UseTBAA=*/true))
        continue;
      if (!TII.canAdvanceLoadAcrossStore(LoadMI, PrevMI, RawAA)) {
        MinLegalIdx = Idx + 1;
        break;
      }
      if (LastAliasStoreIdx == N)
        LastAliasStoreIdx = Idx;
      FirstAliasStoreIdx = Idx;
      ++NumAliasStores;
    }

    if (NumAliasStores == 0 || FirstAliasStoreIdx >= I)
      continue;

    // Any collected address op that already precedes FirstAliasStoreIdx does
    // not need to move, and must remain strictly before HoistIdx (def-before-
    // use).
    for (unsigned AIdx : AddrIndices) {
      if (AIdx < FirstAliasStoreIdx)
        MinLegalIdx = std::max(MinLegalIdx, AIdx + 1);
    }
    llvm::erase_if(AddrIndices, [&](unsigned AIdx) {
      return AIdx < FirstAliasStoreIdx;
    });

    // Place AddrIndices + LoadMI at the earliest legal unmoved slot outside
    // any call-frame bracket strictly before FirstAliasStoreIdx.
    unsigned HoistIdx = MinLegalIdx;
    while (HoistIdx < FirstAliasStoreIdx &&
           (MovedEarlier[HoistIdx] || FrameDepth[HoistIdx] != 0 ||
            Insts[HoistIdx]->isPHI() || Insts[HoistIdx]->isLabel() ||
            Insts[HoistIdx]->isDebugInstr() ||
            Insts[HoistIdx]->getOpcode() == SetupOpc ||
            Insts[HoistIdx]->getOpcode() == DestroyOpc))
      ++HoistIdx;
    if (HoistIdx > FirstAliasStoreIdx || MovedEarlier[HoistIdx] ||
        FrameDepth[HoistIdx] != 0)
      continue;

    // Compute earliest cycle at which LoadMI can issue once the actually-moved
    // AddrIndices + LoadMI are hoisted (bounded below by EpochFloor).
    const unsigned EpochFloor = EpochBaseCycle[I];
    DenseMap<Register, unsigned> TempReady;
    for (unsigned AIdx : AddrIndices) {
      const MachineInstr &AMI = *Insts[AIdx];
      unsigned StartC = EpochFloor;
      for (const MachineOperand &MO : AMI.all_uses()) {
        if (!MO.isReg() || !MO.getReg().isVirtual() || MO.isUndef())
          continue;
        Register U = MO.getReg();
        if (auto TIt = TempReady.find(U); TIt != TempReady.end())
          StartC = std::max(StartC, TIt->second);
        else if (auto VIt = VRegReadyCycle.find(U); VIt != VRegReadyCycle.end())
          StartC = std::max(StartC, VIt->second);
      }
      unsigned ALat = std::max(
          1u, getModelInstrLatency(SchedModel, MF.getSubtarget(), AMI));
      for (const MachineOperand &MO : AMI.all_defs()) {
        if (MO.isReg() && MO.getReg().isVirtual())
          TempReady[MO.getReg()] = StartC + ALat;
      }
    }

    unsigned HoistReadyCycle = EpochFloor;
    for (Register U : LoadVirtUses) {
      if (auto TIt = TempReady.find(U); TIt != TempReady.end())
        HoistReadyCycle = std::max(HoistReadyCycle, TIt->second);
      else if (auto VIt = VRegReadyCycle.find(U); VIt != VRegReadyCycle.end())
        HoistReadyCycle = std::max(HoistReadyCycle, VIt->second);
    }

    // Require genuine latency-hiding separation before the last may-alias store
    // so adding inline ld.c.clr hides real pipeline/cache latency instead of
    // stretching a single-cycle st->ld pair.
    const unsigned LastStoreCycle = EstCycle[LastAliasStoreIdx];
    const unsigned MinSep =
        (LoadLat >= 4) ? static_cast<unsigned>(RegionSchedIntraFPMinSep)
                       : static_cast<unsigned>(RegionSchedIntraIntMinSep);
    if (LastStoreCycle < HoistReadyCycle + MinSep)
      continue;

    // Enforce active ALAT entry cap (cross-block + overlapping intra-block).
    if (BaseALAT + maxOverlapInRange(HoistIdx, I) >= MaxActiveALAT)
      continue;

    // Enforce register-pressure soft cap on MBB using true overlapping
    // intra-block intervals (non-overlapping advanced loads reuse registers
    // inside a single call-free epoch and may utilize volatile scratch GRs).
    bool PressureOK = true;
    SmallDenseMap<int, int, 4> IntraPSetDelta;
    auto addDefPressure = [&](const MachineInstr &DefInst) {
      for (const MachineOperand &MO : DefInst.all_defs()) {
        if (!MO.isReg() || !MO.getReg().isVirtual() || MO.isDead())
          continue;
        const int *PSets =
            TRI.getRegClassPressureSets(MRI.getRegClass(MO.getReg()));
        for (const int *P = PSets; PSets && *P != -1; ++P)
          IntraPSetDelta[*P] += 1;
      }
    };
    addDefPressure(LoadMI);
    for (unsigned AIdx : AddrIndices)
      addDefPressure(*Insts[AIdx]);

    for (auto &[PSet, Delta] : IntraPSetDelta) {
      unsigned RawLimit = TRI.getRegPressureSetLimit(MF, PSet);
      unsigned EffLimit = getEffectivePSetLimit(PSet);
      unsigned IntraLimit = std::min(RawLimit, EffLimit + 16u);
      unsigned SoftCap =
          std::max(1u, static_cast<unsigned>(std::floor(IntraLimit * CapFrac)));
      unsigned Overlap = maxOverlapPSetInRange(HoistIdx, I, PSet);
      if (static_cast<unsigned>(std::max(0, liveAt(MBB.getNumber(), PSet))) +
              Overlap + static_cast<unsigned>(Delta) >
          SoftCap) {
        PressureOK = false;
        break;
      }
    }
    if (!PressureOK)
      continue;

    LLVM_DEBUG(dbgs() << "MachineRegionScheduler: intra-block data-spec "
                      << "advancing in %bb." << MBB.getNumber()
                      << " (sep=" << (LastStoreCycle - HoistReadyCycle)
                      << ", lat=" << LoadLat
                      << ", addrOps=" << AddrIndices.size() << "): " << LoadMI);

    MachineBasicBlock::iterator InsertPt = Insts[HoistIdx]->getIterator();

    // Splice any hoisted pure address-computation ops in ascending order.
    for (unsigned AIdx : AddrIndices) {
      MachineInstr *AMI = Insts[AIdx];
      for (MachineOperand &MO : AMI->all_uses()) {
        if (!MO.isReg() || !MO.getReg().isValid())
          continue;
        MO.setIsKill(false);
        if (MO.getReg().isVirtual())
          MRI.clearKillFlags(MO.getReg());
      }
      MBB.splice(InsertPt, &MBB, AMI);
      AMI->setDebugLoc(DebugLoc());
      MovedEarlier[AIdx] = true;
      for (const MachineOperand &MO : AMI->all_defs()) {
        if (MO.isReg() && MO.getReg().isVirtual()) {
          MinInsertIdx[MO.getReg()] = HoistIdx;
          if (auto TIt = TempReady.find(MO.getReg()); TIt != TempReady.end())
            VRegReadyCycle[MO.getReg()] = TIt->second;
        }
      }
    }

    for (MachineOperand &MO : LoadMI.all_uses()) {
      if (!MO.isReg() || !MO.getReg().isValid())
        continue;
      MO.setIsKill(false);
      if (MO.getReg().isVirtual())
        MRI.clearKillFlags(MO.getReg());
    }

    bool Converted = TII.convertToSpeculativeLoad(
        LoadMI, TargetInstrInfo::SpecLoadKind::DataSpec);
    assert(Converted &&
           "canSpeculateLoad(DataSpec) succeeded but conversion failed");
    (void)Converted;

    MachineBasicBlock::iterator HomePos = std::next(LoadMI.getIterator());
    MBB.splice(InsertPt, &MBB, &LoadMI);

    TargetInstrInfo::SpeculativeCheckInfo CheckInfo =
        TII.createSpeculativeCheck(MBB, HomePos, LoadMI,
                                   TargetInstrInfo::SpecLoadKind::DataSpec, {});
    assert(CheckInfo.CheckMI &&
           "createSpeculativeCheck(DataSpec) must materialize check-load");
    LoadMI.setDebugLoc(DebugLoc());

    // Keep Insts[I] and DefPos/VRegReadyCycle synchronized with the materialized
    // check-load at the original load position.
    Insts[I] = CheckInfo.CheckMI;
    for (const MachineOperand &MO : CheckInfo.CheckMI->all_defs()) {
      if (MO.isReg() && MO.getReg().isVirtual()) {
        DefPos[MO.getReg()] = I;
        MinInsertIdx[MO.getReg()] = I + 1;
        VRegReadyCycle[MO.getReg()] =
            std::max(EstCycle[I], HoistReadyCycle + LoadLat);
      }
    }

    ActiveALATInterval NewIV;
    NewIV.Lo = HoistIdx;
    NewIV.Hi = I;
    for (auto &[PSet, Delta] : IntraPSetDelta)
      NewIV.PSetDeltas.push_back({PSet, Delta});
    ActiveIntervals.push_back(std::move(NewIV));

    ++IntraHoisted;
    ++NumIntraDataSpecLoadsHoisted;
    ++NumInstsHoisted;
    Changed = true;
  }

  return Changed;
}

bool MachineRegionSchedulerImpl::canMergeSiblingOperands(
    const MachineInstr &IA, const MachineInstr &IB,
    SmallVectorImpl<std::pair<Register, Register>> &DefPairs) const {
  DefPairs.clear();
  if (IA.getOpcode() != IB.getOpcode() ||
      IA.getNumOperands() != IB.getNumOperands())
    return false;

  for (unsigned K = 0, E = IA.getNumOperands(); K != E; ++K) {
    const MachineOperand &MOA = IA.getOperand(K);
    const MachineOperand &MOB = IB.getOperand(K);
    if (MOA.isRegMask() || MOB.isRegMask() || (MOA.isReg() && MOA.isTied()) ||
        (MOB.isReg() && MOB.isTied()))
      return false;

    if (MOA.isReg() || MOB.isReg()) {
      if (!MOA.isReg() || !MOB.isReg() || MOA.isDef() != MOB.isDef() ||
          MOA.isImplicit() != MOB.isImplicit() ||
          MOA.isUndef() != MOB.isUndef())
        return false;
      if (MOA.isDef()) {
        if (MOA.isEarlyClobber() || MOB.isEarlyClobber())
          return false;
        Register RegA = MOA.getReg();
        Register RegB = MOB.getReg();
        if (!RegA.isValid() || !RegB.isValid())
          return false;
        if (RegA.isPhysical() || RegB.isPhysical()) {
          if (RegA != RegB || !MOA.isDead() || !MOB.isDead() ||
              !TRI.isConstantPhysReg(RegA.asMCReg()))
            return false;
          continue;
        }
        if (MOA.getSubReg() != 0 || MOB.getSubReg() != 0 || MOA.isDead() ||
            MOB.isDead() || MRI.use_nodbg_empty(RegA) ||
            MRI.use_nodbg_empty(RegB))
          return false;
        const TargetRegisterClass *CommonRC =
            TRI.getCommonSubClass(MRI.getRegClass(RegA), MRI.getRegClass(RegB));
        if (!CommonRC || !TII.isSafeToMoveRegClassDefs(CommonRC))
          return false;
        DefPairs.push_back({RegA, RegB});
        continue;
      }
      if (MOA.isUndef() || !MOA.isIdenticalTo(MOB))
        return false;
      continue;
    }

    if (!MOA.isIdenticalTo(MOB))
      return false;
  }

  return !DefPairs.empty() && DefPairs.size() <= 2;
}

bool MachineRegionSchedulerImpl::isSiblingMergeableInst(
    const MachineInstr &MI, const MachineBasicBlock &ArmBB, bool SawTrapInArm,
    bool SawMemBarrierInArm, ArrayRef<const MachineInstr *> ArmStores,
    bool DstHasMemBarrier, ArrayRef<const MachineInstr *> DstTailStores) const {
  if (MI.isPHI() || MI.isDebugInstr() || MI.isMetaInstruction() ||
      MI.isPosition() || MI.isLabel() || MI.isTerminator() || MI.isBranch() ||
      MI.isReturn() || MI.isCall() || MI.isInlineAsm() || MI.isConvergent() ||
      MI.hasUnmodeledSideEffects() || MI.isBundled() || MI.mayStore() ||
      MI.hasOrderedMemoryRef() || MI.isCopy() || MI.isTransient() ||
      MI.mayRaiseFPException() || MI.getFlag(MachineInstr::NoMerge) ||
      MI.getFlag(MachineInstr::FrameSetup) ||
      MI.getFlag(MachineInstr::FrameDestroy) || TII.isPredicated(MI))
    return false;

  if (isCallFramePseudo(MI, TII))
    return false;

  if (!TII.isSafeToMove(MI, &ArmBB, MF) ||
      TII.isSchedulingBoundary(MI, &ArmBB, MF))
    return false;

  if (shouldPreserveDiamondCmp(MI, ArmBB))
    return false;

  if (!MI.mayLoad())
    return TII.isSafeToSpeculateALU(MI);

  // Restrict sibling load merging to plain target-validated scalar loads
  // (excluding target-special loads such as fill/advanced/speculative/pair
  // loads).
  const bool IsSafeAddr = TII.isSafeMemoryAddress(MI, MF);
  if (!IsSafeAddr &&
      !TII.canSpeculateLoad(MI, TargetInstrInfo::SpecLoadKind::DataSpec))
    return false;

  if (!MI.hasOneMemOperand())
    return false;
  const MachineMemOperand *MMO = *MI.memoperands_begin();
  if (!MMO || !MMO->isLoad() || MMO->isStore() || !MMO->isUnordered() ||
      MMO->isVolatile())
    return false;

  if (!MI.isDereferenceableInvariantLoad()) {
    if (DstHasMemBarrier || SawMemBarrierInArm)
      return false;
    BatchAAResults *AA = BAA ? &*BAA : nullptr;
    for (const MachineInstr *St : DstTailStores)
      if (MI.mayAlias(AA, *St, /*UseTBAA=*/true))
        return false;
    for (const MachineInstr *St : ArmStores)
      if (MI.mayAlias(AA, *St, /*UseTBAA=*/true))
        return false;
  }

  if (!IsSafeAddr && SawTrapInArm)
    return false;

  return true;
}

bool MachineRegionSchedulerImpl::checkSiblingMergePressure(
    const MachineInstr &IA, const MachineInstr &IB,
    ArrayRef<std::pair<Register, Register>> DefPairs,
    const MachineBasicBlock &DstBB, double CapFrac,
    SmallDenseMap<int, int, 4> &DeltaByPSet) const {
  DeltaByPSet.clear();
  for (auto [RegA, RegB] : DefPairs) {
    const TargetRegisterClass *CommonRC =
        TRI.getCommonSubClass(MRI.getRegClass(RegA), MRI.getRegClass(RegB));
    const int *PSets = TRI.getRegClassPressureSets(CommonRC);
    for (const int *P = PSets; PSets && *P != -1; ++P)
      DeltaByPSet[*P] += 1;
  }

  SmallVector<Register, 4> UniqueUses;
  for (const MachineOperand &MO : IA.all_uses()) {
    if (!MO.isReg() || !MO.getReg().isVirtual() || MO.isUndef())
      continue;
    Register U = MO.getReg();
    if (llvm::is_contained(UniqueUses, U))
      continue;
    UniqueUses.push_back(U);
    bool OnlyUsedByPair = true;
    for (const MachineInstr &User : MRI.use_nodbg_instructions(U)) {
      if (&User != &IA && &User != &IB) {
        OnlyUsedByPair = false;
        break;
      }
    }
    if (OnlyUsedByPair) {
      const int *PSets = TRI.getRegClassPressureSets(MRI.getRegClass(U));
      for (const int *P = PSets; PSets && *P != -1; ++P)
        DeltaByPSet[*P] -= 1;
    }
  }

  for (auto &[PSet, Delta] : DeltaByPSet) {
    if (Delta <= 0)
      continue;
    unsigned Limit = getEffectivePSetLimit(PSet);
    unsigned SoftCap =
        std::max(1u, static_cast<unsigned>(std::floor(Limit * CapFrac)));
    if (static_cast<unsigned>(std::max(0, liveAt(DstBB.getNumber(), PSet)) +
                              Delta) > SoftCap)
      return false;
  }
  return true;
}

void MachineRegionSchedulerImpl::commitSiblingMerge(
    MachineInstr &IA, MachineInstr &IB,
    ArrayRef<std::pair<Register, Register>> DefPairs, bool DropPoisonFlags,
    MachineBasicBlock &SuccA, DstBlockState &Dst,
    const SmallDenseMap<int, int, 4> &DeltaByPSet) {
  MachineBasicBlock &DstBB = *Dst.MBB;

  uint32_t CommonMIFlags = IA.getFlags() & IB.getFlags();
  if (DropPoisonFlags)
    CommonMIFlags &= ~MachineInstr::getPoisonGeneratingFlags();
  IA.setFlags(CommonMIFlags);

  if (IA.mayLoad()) {
    const MachineMemOperand *MA = *IA.memoperands_begin();
    const MachineMemOperand *MB = *IB.memoperands_begin();
    if (MA->getAlign() != MB->getAlign() || MA->getFlags() != MB->getFlags() ||
        MA->getAAInfo() != MB->getAAInfo() ||
        MA->getRanges() != MB->getRanges() ||
        MA->getPointerInfo().V != MB->getPointerInfo().V ||
        MA->getPointerInfo().StackID != MB->getPointerInfo().StackID ||
        MA->getOffset() != MB->getOffset()) {
      MachineMemOperand::Flags CommonFlags = MA->getFlags() & MB->getFlags();
      Align CommonAlign = std::min(MA->getAlign(), MB->getAlign());
      AAMDNodes CommonAA = (MA->getAAInfo() == MB->getAAInfo())
                               ? MA->getAAInfo()
                               : AAMDNodes();
      const MDNode *CommonRanges =
          (MA->getRanges() == MB->getRanges()) ? MA->getRanges() : nullptr;
      MachinePointerInfo CommonPtr =
          (MA->getPointerInfo().V == MB->getPointerInfo().V &&
           MA->getPointerInfo().StackID == MB->getPointerInfo().StackID &&
           MA->getOffset() == MB->getOffset())
              ? MA->getPointerInfo()
              : MachinePointerInfo(MA->getAddrSpace());
      IA.setMemRefs(MF, {MF.getMachineMemOperand(
                            CommonPtr, CommonFlags, MA->getSize(), CommonAlign,
                            MMOMetadata(CommonAA, CommonRanges))});
    }
  }

  for (MachineOperand &MO : IA.all_uses()) {
    if (!MO.isReg() || !MO.getReg().isValid())
      continue;
    MO.setIsKill(false);
    if (MO.getReg().isVirtual())
      MRI.clearKillFlags(MO.getReg());
  }

  for (auto [RegA, RegB] : DefPairs) {
    const TargetRegisterClass *Constrained =
        MRI.constrainRegClass(RegA, MRI.getRegClass(RegB));
    assert(Constrained && "getCommonSubClass verified compatibility");
    (void)Constrained;
    MRI.replaceRegWith(RegB, RegA);
    MRI.clearKillFlags(RegA);
  }

  DstBB.splice(Dst.SafeInsertPt, &SuccA, &IA);
  IA.setDebugLoc(DebugLoc());
  IA.setDebugInstrNum(0);
  IB.eraseFromParent();

  Dst.InstsBeforeInsertPt.insert(&IA);
  for (auto &[PSet, Delta] : DeltaByPSet)
    liveAt(DstBB.getNumber(), PSet) += Delta;
}

bool MachineRegionSchedulerImpl::hoistCommonSiblingOps(
    MachineBasicBlock &DstBB, MachineLoop *CurLoop) {
  if (!RegionSchedEnableSiblingMerge || RegionSchedMaxSiblingMergePerBlock == 0)
    return false;
  if (DstBB.isEHPad() || !DstBB.isLegalToHoistInto() ||
      DstBB.hasEHPadSuccessor() || DstBB.mayHaveInlineAsmBr() ||
      DstBB.succ_size() != 2)
    return false;

  auto SIt = DstBB.succ_begin();
  MachineBasicBlock *SuccA = *SIt++;
  MachineBasicBlock *SuccB = *SIt;
  if (SuccA == SuccB || SuccA == &DstBB || SuccB == &DstBB)
    return false;
  if (SuccA->pred_size() != 1 || SuccB->pred_size() != 1)
    return false;
  if (!MDT.properlyDominates(&DstBB, SuccA) ||
      !MDT.properlyDominates(&DstBB, SuccB))
    return false;
  if (SuccA->hasAddressTaken() || SuccB->hasAddressTaken())
    return false;
  if (MLI.getLoopFor(SuccA) != CurLoop || MLI.getLoopFor(SuccB) != CurLoop)
    return false;
  if (SuccA->isEHPad() || SuccB->isEHPad() ||
      SuccA->isInlineAsmBrIndirectTarget() ||
      SuccB->isInlineAsmBrIndirectTarget())
    return false;

  DstBlockState Dst = analyzeDstBlock(DstBB);
  if (!Dst.Valid)
    return false;

  const unsigned SetupOpc = TII.getCallFrameSetupOpcode();
  const unsigned DestroyOpc = TII.getCallFrameDestroyOpcode();

  bool DstTailHasCall = false;
  bool DstTailHasMemBarrier = false;
  bool DstTailHasPhysBarrier = false;
  bool DstTailHasTrap = false;
  SmallVector<const MachineInstr *, 8> DstTailStores;

  for (MachineBasicBlock::const_iterator It = Dst.SafeInsertPt,
                                         End = DstBB.end();
       It != End; ++It) {
    const MachineInstr &MI = *It;
    if (MI.isDebugInstr() || MI.isMetaInstruction() || MI.isPosition())
      continue;
    if (isCallFramePseudo(MI, TII)) {
      if (!HasReservedCallFrame) {
        DstTailHasPhysBarrier = true;
        DstTailHasTrap = true;
      }
      continue;
    }
    if (MI.isLifetimeMarker()) {
      DstTailHasMemBarrier = true;
      continue;
    }
    if (MI.isCall())
      DstTailHasCall = true;
    if (isMemBarrierInst(MI, TII, HasReservedCallFrame))
      DstTailHasMemBarrier = true;
    if (isPhysRegBarrierInst(MI, TII, HasReservedCallFrame))
      DstTailHasPhysBarrier = true;
    if (MI.mayStore())
      DstTailStores.push_back(&MI);
    if (!isPureBranchInst(MI))
      DstTailHasTrap = true;
  }
  if (DstTailHasCall)
    return false;

  PathSummary EmptyPath;
  EmptyPath.Valid = true;
  EmptyPath.HasMemBarrierBetween = DstTailHasMemBarrier;
  EmptyPath.HasPhysRegBarrierBetween = DstTailHasPhysBarrier;

  struct ArmCandidate {
    MachineInstr *MI = nullptr;
    bool SawTrap = false;
  };

  auto collectArmCandidates = [&](MachineBasicBlock &ArmBB,
                                  SmallVectorImpl<ArmCandidate> &Out) {
    Out.clear();
    int CallFrameDepth = 0;
    bool SawMemBarrier = false;
    bool SawPhysBarrier = false;
    bool SawTrap = false;
    SmallVector<const MachineInstr *, 8> ArmStores;
    unsigned Scanned = 0;

    for (MachineInstr &MI : ArmBB) {
      unsigned Opc = MI.getOpcode();
      if (Opc == SetupOpc) {
        if (!HasReservedCallFrame) {
          ++CallFrameDepth;
          SawPhysBarrier = true;
          SawTrap = true;
        }
        continue;
      }
      if (Opc == DestroyOpc) {
        if (!HasReservedCallFrame) {
          if (CallFrameDepth == 0) {
            Out.clear();
            break;
          }
          --CallFrameDepth;
          SawPhysBarrier = true;
        }
        continue;
      }
      if (MI.isLifetimeMarker()) {
        SawMemBarrier = true;
        continue;
      }
      if (MI.isDebugInstr() || MI.isMetaInstruction() || MI.isPosition() ||
          MI.isLabel() || MI.isPHI())
        continue;
      if (MI.isCall() || MI.isTerminator() || MI.isBranch())
        break;
      if (++Scanned > 24)
        break;

      if (CallFrameDepth == 0 &&
          isSiblingMergeableInst(MI, ArmBB, SawTrap, SawMemBarrier, ArmStores,
                                 DstTailHasMemBarrier, DstTailStores) &&
          checkStaticOperands(MI, Dst, EmptyPath, ArmBB, SawPhysBarrier)) {
        Out.push_back({&MI, SawTrap});
      }

      if (isMemBarrierInst(MI, TII, HasReservedCallFrame))
        SawMemBarrier = true;
      if (isPhysRegBarrierInst(MI, TII, HasReservedCallFrame))
        SawPhysBarrier = true;
      if (MI.mayStore() && !SawMemBarrier)
        ArmStores.push_back(&MI);
      if (MI.mayLoad() || MI.mayStore() || MI.hasUnmodeledSideEffects() ||
          MI.isInlineAsm() || MI.mayRaiseFPException() ||
          isMemBarrierInst(MI, TII, HasReservedCallFrame))
        SawTrap = true;
    }
  };

  const double CapFrac =
      static_cast<double>(RegionSchedPressureCapPct) / 100.0;
  bool Changed = false;
  unsigned Merges = 0;

  while (Merges < RegionSchedMaxSiblingMergePerBlock) {
    SmallVector<ArmCandidate, 16> CandsA, CandsB;
    collectArmCandidates(*SuccA, CandsA);
    collectArmCandidates(*SuccB, CandsB);
    if (CandsA.empty() || CandsB.empty())
      break;

    bool MergedOne = false;
    SmallVector<std::pair<Register, Register>, 2> DefPairs;
    SmallDenseMap<int, int, 4> DeltaByPSet;

    for (const ArmCandidate &CA : CandsA) {
      MachineInstr *IA = CA.MI;
      unsigned DummyChain = 1;
      if (!checkDataReadiness(*IA, Dst, DummyChain))
        continue;

      for (const ArmCandidate &CB : CandsB) {
        MachineInstr *IB = CB.MI;
        if (!canMergeSiblingOperands(*IA, *IB, DefPairs))
          continue;

        bool CrossedTrap = DstTailHasTrap || CA.SawTrap || CB.SawTrap;
        if (IA->mayLoad()) {
          const MachineMemOperand *MA = *IA->memoperands_begin();
          const MachineMemOperand *MB = *IB->memoperands_begin();
          if (MA->getSize() != MB->getSize() ||
              MA->getAddrSpace() != MB->getAddrSpace())
            continue;
          if ((!TII.isSafeMemoryAddress(*IA, MF) ||
               !TII.isSafeMemoryAddress(*IB, MF)) &&
              CrossedTrap)
            continue;
        }

        if (!checkSiblingMergePressure(*IA, *IB, DefPairs, DstBB, CapFrac,
                                       DeltaByPSet))
          continue;

        LLVM_DEBUG(dbgs() << "MachineRegionScheduler: merging sibling ops from "
                          << "%bb." << SuccA->getNumber() << " & %bb."
                          << SuccB->getNumber() << " into %bb."
                          << DstBB.getNumber() << ": " << *IA);

        commitSiblingMerge(*IA, *IB, DefPairs, CrossedTrap, *SuccA, Dst,
                           DeltaByPSet);

        ++Merges;
        ++NumSiblingOpsMerged;
        ++NumInstsHoisted;
        Changed = true;
        MergedOne = true;
        break;
      }
      if (MergedOne)
        break;
    }

    if (!MergedOne)
      break;
  }

  return Changed;
}

bool MachineRegionSchedulerImpl::scheduleRegion(const AcyclicRegion &Reg) {
  ++NumRegionsScheduled;
  bool Changed = false;
  // First merge identical pure ops from sibling branch arms bottom-up so
  // common prefixes collapse into dominating branch blocks before wavefront
  // speculative hoisting runs top-down.
  for (unsigned I = Reg.Blocks.size(); I > 0; --I)
    Changed |= hoistCommonSiblingOps(*Reg.Blocks[I - 1], Reg.Loop);
  for (unsigned DstIdx = 0, N = Reg.Blocks.size(); DstIdx + 1 < N; ++DstIdx)
    Changed |= scheduleDstBlock(Reg, DstIdx);
  return Changed;
}

bool MachineRegionSchedulerImpl::run() {
  if (!EnableMachineRegionScheduler)
    return false;
  if (!TII.enableRegionScheduling())
    return false;
  if (MF.getFunction().hasOptNone())
    return false;
  if (usesAsynchronousEH(MF.getFunction()))
    return false;
  if (!MF.getProperties().hasIsSSA())
    return false;
  if (MF.empty())
    return false;

  computeInitialPressure();

  bool Changed = false;
  if (MF.size() > 1) {
    // Schedule natural loops bottom-up (innermost first), then top-level blocks.
    SmallVector<MachineLoop *, 16> LoopsBottomUp;
    for (MachineLoop *TopLoop : MLI)
      collectLoopsBottomUp(TopLoop, LoopsBottomUp);

    SmallVector<AcyclicRegion, 8> Regions;

    for (MachineLoop *L : LoopsBottomUp) {
      Regions.clear();
      buildScopeRegions(L, Regions);
      for (const AcyclicRegion &Reg : Regions)
        Changed |= scheduleRegion(Reg);
    }

    Regions.clear();
    buildScopeRegions(/*L=*/nullptr, Regions);
    for (const AcyclicRegion &Reg : Regions)
      Changed |= scheduleRegion(Reg);
  }

  // Run intra-block data speculation (ld.a + inline ld.c.clr) across all
  // reachable blocks, including single-BB compute loops.
  if (RegionSchedEnableDataSpec && MaxActiveALAT > 0 &&
      !MF.getFunction().hasOptSize() && !MF.getFunction().hasMinSize()) {
    for (MachineBasicBlock &MBB : MF) {
      bool SkipMBB = false;
      for (const MachineInstr &Term : MBB.terminators()) {
        if (TII.isPredicateBarrier(Term)) {
          SkipMBB = true;
          break;
        }
      }
      if (!SkipMBB)
        Changed |= scheduleIntraBlockDataSpec(MBB);
    }
  }

  return Changed;
}

class MachineRegionSchedulerLegacy : public MachineFunctionPass {
public:
  static char ID;

  MachineRegionSchedulerLegacy() : MachineFunctionPass(ID) {
    initializeMachineRegionSchedulerLegacyPass(
        *PassRegistry::getPassRegistry());
  }

  StringRef getPassName() const override {
    return "Machine Region Scheduler";
  }

  void getAnalysisUsage(AnalysisUsage &AU) const override {
    AU.setPreservesCFG();
    AU.addRequired<MachineDominatorTreeWrapperPass>();
    AU.addRequired<MachineLoopInfoWrapperPass>();
    AU.addRequired<MachineBranchProbabilityInfoWrapperPass>();
    AU.addRequired<AAResultsWrapperPass>();
    AU.addPreserved<MachineDominatorTreeWrapperPass>();
    AU.addPreserved<MachineLoopInfoWrapperPass>();
    AU.addPreserved<MachineBranchProbabilityInfoWrapperPass>();
    AU.addPreserved<MachineBlockFrequencyInfoWrapperPass>();
    AU.addPreserved<AAResultsWrapperPass>();
    MachineFunctionPass::getAnalysisUsage(AU);
  }

  MachineFunctionProperties getRequiredProperties() const override {
    return MachineFunctionProperties().setIsSSA();
  }

  bool runOnMachineFunction(MachineFunction &MF) override {
    if (skipFunction(MF.getFunction()))
      return false;
    auto &MDT = getAnalysis<MachineDominatorTreeWrapperPass>().getDomTree();
    auto &MLI = getAnalysis<MachineLoopInfoWrapperPass>().getLI();
    auto &MBPI = getAnalysis<MachineBranchProbabilityInfoWrapperPass>().getMBPI();
    auto *AA = &getAnalysis<AAResultsWrapperPass>().getAAResults();

    MachineRegionSchedulerImpl Impl(MF, MDT, MLI, MBPI, AA);
    return Impl.run();
  }
};

} // end anonymous namespace

char MachineRegionSchedulerLegacy::ID = 0;

char &llvm::MachineRegionSchedulerID = MachineRegionSchedulerLegacy::ID;

INITIALIZE_PASS_BEGIN(MachineRegionSchedulerLegacy, DEBUG_TYPE,
                      "Machine Region Scheduler", false, false)
INITIALIZE_PASS_DEPENDENCY(MachineDominatorTreeWrapperPass)
INITIALIZE_PASS_DEPENDENCY(MachineLoopInfoWrapperPass)
INITIALIZE_PASS_DEPENDENCY(MachineBranchProbabilityInfoWrapperPass)
INITIALIZE_PASS_DEPENDENCY(AAResultsWrapperPass)
INITIALIZE_PASS_END(MachineRegionSchedulerLegacy, DEBUG_TYPE,
                    "Machine Region Scheduler", false, false)

MachineFunctionPass *llvm::createMachineRegionSchedulerPass() {
  return new MachineRegionSchedulerLegacy();
}

PreservedAnalyses
MachineRegionSchedulerPass::run(MachineFunction &MF,
                                MachineFunctionAnalysisManager &MFAM) {
  MFPropsModifier _(*this, MF);
  if (!EnableMachineRegionScheduler ||
      !MF.getSubtarget().getInstrInfo()->enableRegionScheduling() ||
      MF.getFunction().hasOptNone() || !MF.getProperties().hasIsSSA() ||
      MF.empty())
    return PreservedAnalyses::all();

  auto &MDT = MFAM.getResult<MachineDominatorTreeAnalysis>(MF);
  auto &MLI = MFAM.getResult<MachineLoopAnalysis>(MF);
  auto &MBPI = MFAM.getResult<MachineBranchProbabilityAnalysis>(MF);
  auto *AA = &MFAM.getResult<FunctionAnalysisManagerMachineFunctionProxy>(MF)
                  .getManager()
                  .getResult<AAManager>(MF.getFunction());

  MachineRegionSchedulerImpl Impl(MF, MDT, MLI, MBPI, AA);
  if (!Impl.run())
    return PreservedAnalyses::all();

  auto PA = getMachineFunctionPassPreservedAnalyses();
  PA.preserveSet<CFGAnalyses>();
  PA.preserve<MachineDominatorTreeAnalysis>();
  PA.preserve<MachineLoopAnalysis>();
  PA.preserve<MachineBranchProbabilityAnalysis>();
  PA.preserve<MachineBlockFrequencyAnalysis>();
  return PA;
}
