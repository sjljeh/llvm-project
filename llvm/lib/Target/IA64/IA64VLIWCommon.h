//===-- IA64VLIWCommon.h - Shared IA-64 EPIC Scheduler/Bundler Declarations -===//
//
// Part of the LLVM Project, under the Apache License v2.0 with LLVM Exceptions.
// See https://llvm.org/LICENSE.txt for license information.
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
//
//===----------------------------------------------------------------------===//

#ifndef LLVM_LIB_TARGET_IA64_IA64VLIWCOMMON_H
#define LLVM_LIB_TARGET_IA64_IA64VLIWCOMMON_H

#include "IA64.h"
#include "IA64InstrInfo.h"
#include "IA64MCInstLower.h"
#include "IA64MachineFunctionInfo.h"
#include "IA64RegisterInfo.h"
#include "IA64ScratchRegRenamer.h"
#include "IA64Subtarget.h"
#include "MCTargetDesc/IA64BaseInfo.h"
#include "MCTargetDesc/IA64MCChecker.h"
#include "llvm/ADT/ArrayRef.h"
#include "llvm/ADT/BitmaskEnum.h"
#include "llvm/ADT/DenseMap.h"
#include "llvm/ADT/PostOrderIterator.h"
#include "llvm/ADT/SmallPtrSet.h"
#include "llvm/ADT/SmallSet.h"
#include "llvm/ADT/SmallVector.h"
#include "llvm/Analysis/AliasAnalysis.h"
#include "llvm/CodeGen/LivePhysRegs.h"
#include "llvm/CodeGen/LiveRegUnits.h"
#include "llvm/CodeGen/MachineBasicBlock.h"
#include "llvm/CodeGen/MachineBranchProbabilityInfo.h"
#include "llvm/CodeGen/MachineFrameInfo.h"
#include "llvm/CodeGen/MachineFunction.h"
#include "llvm/CodeGen/MachineInstrBuilder.h"
#include "llvm/CodeGen/MachineInstrBundle.h"
#include "llvm/CodeGen/MachineLoopInfo.h"
#include "llvm/CodeGen/MachineMemOperand.h"
#include "llvm/CodeGen/MachinePredicateAnalysis.h"
#include "llvm/CodeGen/MachineRegisterInfo.h"
#include "llvm/CodeGen/PseudoSourceValue.h"
#include "llvm/CodeGen/TargetFrameLowering.h"
#include "llvm/CodeGen/TargetSchedule.h"
#include "llvm/IR/EHPersonalities.h"
#include "llvm/IR/Function.h"
#include "llvm/MC/MCInst.h"
#include "llvm/Support/BranchProbability.h"
#include "llvm/Support/CodeGen.h"
#include "llvm/Support/CommandLine.h"
#include "llvm/Support/ErrorHandling.h"
#include "llvm/Target/TargetMachine.h"
#include <algorithm>
#include <array>
#include <bit>
#include <cassert>
#include <cstdint>
#include <iterator>
#include <limits>
#include <memory>
#include <optional>
#include <string>
#include <utility>

namespace llvm::IA64 {

struct DispersalTableEntry {
  uint8_t ArchID;
  uint8_t MaxBundlesPerCycle;
  uint8_t MaxM;
  uint8_t MaxTrueM;
  uint8_t MaxMLoad;
  uint8_t MaxMStore;
  uint8_t MaxI;
  uint8_t MaxTrueI;
  uint8_t MaxALU;
  uint8_t MaxF;
  uint8_t MaxB;
  bool DynamicAToM;
  bool PreferMMALUInI;
  bool FourthBundleBranchOnly;
  bool AvoidEvenMII;
};

struct TemplateTableEntry {
  uint8_t Template;
  uint8_t Slot0;
  uint8_t Slot1;
  uint8_t Slot2;
  uint8_t MidStopKind;
  bool EndStop;
  uint8_t Priority;
};


#define GET_IA64DispersalTable_DECL
#define GET_IA64TemplateTable_DECL
#include "IA64GenSearchableTables.inc"

} // namespace llvm::IA64

namespace llvm::ia64_vliw {

inline bool sameWinEHScope(const MachineBasicBlock &A,
                           const MachineBasicBlock &B,
                           const IA64MachineFunctionInfo *IA64MFI) {
  if (A.getAsyncEHState() != B.getAsyncEHState())
    return false;
  if (!IA64MFI)
    return true;
  return IA64MFI->getScopeEntryForMBB(A) == IA64MFI->getScopeEntryForMBB(B);
}

// Shared command-line options (defined in IA64VLIWCommon.cpp).
extern cl::opt<bool> EnablePostRACrossBranchHoist;
extern cl::opt<bool> EnablePostRAJoinBlockHoist;
extern cl::opt<unsigned> JoinBlockHoistMaxPreds;
extern cl::opt<unsigned> JoinBlockHoistMaxOps;
extern cl::opt<bool> EnableTinyEpilogueDup;
extern cl::opt<unsigned> TinyEpilogueMaxOps;
extern cl::opt<unsigned> EpilogueUncondDupMaxOps;
extern cl::opt<unsigned> EpilogueUncondDupMaxPreds;
extern cl::opt<bool> EnableTinyJumpTargetDup;
extern cl::opt<unsigned> TinyJumpTargetMaxOps;
extern cl::opt<bool> EnableDeferEpilogueSpRestore;
extern cl::opt<bool> EnableHoistSuffixSlotCheck;
extern cl::opt<bool> EnableFoldEmptyTrampolines;
extern cl::opt<bool> EnableLeafReturnFold;
extern cl::opt<bool> EnableEpilogueRestoreHoist;
extern cl::opt<unsigned> EpilogueHoistMaxPreds;
extern cl::opt<bool> EnablePostRABranchCallCoIssue;
extern cl::opt<unsigned> CrossBranchMinProbPct;
extern cl::opt<unsigned> CrossBranchMaxHoistPerEdge;
extern cl::opt<unsigned> CrossBranchMaxHops;
extern cl::opt<bool> EnableCrossBranchSafeLoads;
extern cl::opt<bool> EnableCrossBranchHoistLdS;
extern cl::opt<bool> EnableCrossBranchPRRename;
extern cl::opt<bool> EnableCrossBranchCoalesce4Op;
extern cl::opt<bool> EnableCoalesce13Cycles;
extern cl::opt<bool> EnableCoalesce22Cycles;

// Statistic increment helpers (STATISTIC definitions live in IA64VLIWCommon.cpp).
void noteCyclesScheduled();
void noteSixOpCycles();
void noteBundlesEmitted();
void notePPGEdgesSuppressed();
void noteMidStopFusionsMMI();
void noteMidStopFusionsMII();
void noteCycleBalanceMoves();
void noteMultiWayBranchCycles();
void notePredNopFills();
void notePredEmptyBundlesDeleted();
void noteChkSMEmitted();
void noteChkSIEmitted();
void noteChkSFPEmitted();
void noteFreeSlotLFetchRead();
void noteFreeSlotLFetchWrite();
void noteBranchesCalibrated();
void noteCrossBranchHoists();
void noteCrossBranchScratchRenames();
void noteJoinBlockCompHoists();
void noteTinyEpilogueDups();
void noteTinyJumpTargetDups();
void noteEmptyTrampolinesFolded();
void noteEarlyExitCountedLoopsFolded();
void noteLeafReturnsFolded();
void noteEpilogueRestoresHoisted();
void noteCondBranchCallCoIssues();

// Hard compile-time bounds for region DAG construction and ready-queue scan.
constexpr unsigned MaxRegionInsts = 256;
constexpr unsigned MaxReadyScan = 64;
constexpr unsigned MaxCycleOps = 6;
constexpr unsigned MaxCycleBundles = 2;

using GRNaTMask = std::array<uint64_t, 2>;

enum class BrWhetherHint : uint8_t { SPTK, DPTK, DPNT };
enum class BrPrefetchHint : uint8_t { Few, Many };

//===----------------------------------------------------------------------===//
// Subtarget Dispersal Parameters (from TableGen IA64DispersalTable)
//===----------------------------------------------------------------------===//

struct DispersalLimits {
  unsigned MaxBundlesPerCycle = 2;
  unsigned MaxM = 4;
  unsigned MaxTrueM = 4;
  unsigned MaxMLoad = 2;
  unsigned MaxMStore = 2;
  unsigned MaxI = 2;
  unsigned MaxTrueI = 2;
  unsigned MaxALU = 6;
  unsigned MaxF = 2;
  unsigned MaxB = 3;
  bool DynamicAToM = true;
  bool PreferMMALUInI = false;
  bool AvoidEvenMII = false;
};


DispersalLimits getDispersalLimits(const IA64Subtarget &STI);

//===----------------------------------------------------------------------===//
// Architectural Classification & Register/Predicate/Unit/Slot Helpers
//===----------------------------------------------------------------------===//

bool isConstantHardwiredReg(MCRegister Reg);
bool isHardRegionBarrier(const MachineInstr &MI);
bool isTransparentMeta(const MachineInstr &MI);
bool isFPLoadInstr(const MachineInstr &MI);
uint64_t getWholePRWriteMask(const MachineInstr &MI);
bool isMovRetToBROpc(unsigned Opc);
bool isMovToBROpc(unsigned Opc);
bool isSt8SpillOpc(unsigned Opc);
bool isLd8FillOpc(unsigned Opc);
bool isMemFenceOpc(unsigned Opc);
bool isSerializationOpc(unsigned Opc);
bool isChkSPseudoOpc(unsigned Opc);
bool isIndirectBranchOrCall(const MachineInstr &MI);
unsigned getNopOpcodeForUnit(IA64::UnitKind U);
MCRegister extractInstQP(const MachineInstr &MI);
unsigned getPRIndexOrZero(MCRegister Reg);
bool isPredicatedNonUncond(const MachineInstr &MI);
bool isPureRegSideEffectOpc(const MachineInstr &MI);
bool isAcquireReleaseOrAtomicOpc(const MachineInstr &MI,
                                 const IA64InstrInfo &TII);
bool isOrderedMemoryOp(const MachineInstr &MI, const IA64InstrInfo &TII);
bool isNonStoreALAT(IA64::ALATKind K);
bool areSameStackObjectOverlap(const MachineInstr &A, const MachineInstr &B);
bool isFullOrderBarrier(const MachineInstr &MI);
bool isFixedFrameSpRestore(const MachineInstr &MI);
bool isRegionTerminatingOp(const MachineInstr &MI);
IA64MCChecker::PredWriteKind getParallelPredKindForOp(uint64_t TS,
                                                      unsigned OpIdx);
bool areSameParallelCombiner(uint64_t TSA, unsigned OpIdxA, uint64_t TSB,
                             unsigned OpIdxB);

// Post-bundling prefetch & branch-hint classification helpers.
bool isLFetchOpc(unsigned Opc);
bool isChkSOrChkA(const MachineInstr &MI);
bool isValidStreamPtrReg(MCRegister Reg);
bool isStackOrStaticMemOp(const MachineInstr &MI);
bool isSpillOrFillOpc(unsigned Opc);
int64_t getLdfpPostIncStride(unsigned Opc);
MCRegister getMemBasePtrReg(const MachineInstr &MI);
bool isBranchClrOpc(unsigned Opc);
unsigned getBrCondOpc(BrWhetherHint WH, BrPrefetchHint PH);
unsigned getBrlCondOpc(BrWhetherHint WH, BrPrefetchHint PH);
bool isBrlCondNonClrOpc(unsigned Opc);
bool isBrCtopNonClrOpc(unsigned Opc);
bool isBrWtopNonClrOpc(unsigned Opc);
bool isGRBitSet(const std::array<uint64_t, 2> &Mask, MCRegister R);

//===----------------------------------------------------------------------===//
// Instruction Metadata & Per-Region Dependency DAG
//===----------------------------------------------------------------------===//

struct PendingMeta {
  MachineInstr *MI = nullptr;
  MachineInstr *AnchorMI = nullptr;
  MachineInstr *NextMI = nullptr;
  unsigned OrigRegionPos = 0; // Index in RegionInsts immediately following meta
};

struct DAGNode {
  unsigned Index = 0;
  MachineInstr *MI = nullptr;
  MCInst TempMC;
  uint64_t TSFlags = 0;
  IA64::UnitKind Unit = IA64::UnitNone;
  IA64::SlotClass SlotCls = IA64::SlotAny;
  IA64::ALATKind ALAT = IA64::ALAT_None;
  MCRegister QP = IA64::P0;
  unsigned QPIdx = 0;

  bool MustBeFirst = false;
  bool MustBeLast = false;
  bool MustBeSlot2 = false;
  bool StopBefore = false;
  bool MustCloseCycle = false;
  bool StopAfter = false;
  bool IsChkS = false;
  bool IsMemFence = false;
  bool IsIntLoad = false;
  bool IsStore = false;
  bool IsA9MMALU = false;
  bool IsRealBranch = false;
  bool IsUncondBranch = false;
  bool IsUncondPred = false;
  bool IsIntPredWriter = false;
  bool IsFPPredWriter = false;
  bool IsMovToBR = false;
  bool IsIndirectBrTargetMov = false;
  bool IsCheckLoad = false;
  bool IsFrameSetup = false;
  bool IsFrameDestroy = false;
  bool IsEarlyEpilogueRestore = false;
  bool FeedsBranch = false;
  bool WritesAnyPR = false;

  unsigned SchedLatency = 1;
  unsigned Height = 0;
  unsigned BTargetHeight = 0;
  unsigned MinCycle = 0;
  unsigned LatencyReadyCycle = 0;
  unsigned ScheduledCycle = 0;
  unsigned NumPredsLeft = 0;
  bool Scheduled = false;

  // Directed edges: (TargetNodeIdx, Latency, IsHardOrder).
  struct Edge {
    unsigned Succ;
    uint16_t Latency;
    bool IsDataDep;
  };
  SmallVector<Edge, 8> Succs;
  SmallVector<unsigned, 4> ZeroCyclePreds;

  // Fast register-unit summaries for intra-cycle order checking.
  SmallVector<MCRegUnit, 6> DefUnits;
  SmallVector<MCRegUnit, 8> UseUnits;
  bool HasRegMask = false;
  bool TouchesAllPRs = false;
  bool TouchesUNAT = false;
  bool TouchesFPSR = false;
  bool TouchesCFMRSE = false;
};


bool disallowReturnInChkTail(ArrayRef<DAGNode> Nodes,
                             const TargetRegisterInfo &TRI);
bool isLegalAfterFrontLoadedChkS(const DAGNode &N);
bool isLegalPostChkSTailOp(const DAGNode &N, const IA64InstrInfo &TII,
                           bool DisallowReturnInChkTail);

struct RegionDAG {
  SmallVector<DAGNode, 32> Nodes;

  void addEdge(unsigned From, unsigned To, unsigned Latency, bool IsDataDep) {
    if (From == To)
      return;
    assert(From < To && "RegionDAG must remain strictly acyclic");
    for (DAGNode::Edge &E : Nodes[From].Succs) {
      if (E.Succ == To) {
        if (Latency > E.Latency)
          E.Latency = static_cast<uint16_t>(Latency);
        E.IsDataDep |= IsDataDep;
        return;
      }
    }
    Nodes[From].Succs.push_back(
        {To, static_cast<uint16_t>(Latency), IsDataDep});
    ++Nodes[To].NumPredsLeft;
    if (Latency == 0)
      Nodes[To].ZeroCyclePreds.push_back(From);
  }

  void build(ArrayRef<MachineInstr *> Insts, ArrayRef<PendingMeta> Metas,
             const IA64Subtarget &STI, const IA64InstrInfo &TII,
             const TargetRegisterInfo &TRI, const TargetSchedModel &SchedModel,
             const MachinePredicateGraph &MPG, BatchAAResults *BatchAA);

  void computeHeights();
};


//===----------------------------------------------------------------------===//
// 2-Bundle 6-Wide Dispersal & Template Automaton
//===----------------------------------------------------------------------===//

struct CyclePlan {
  unsigned NumBundles = 0;
  uint8_t Templates[MaxCycleBundles] = {0x09, 0x09};
  unsigned NumSlots[MaxCycleBundles] = {3, 3};
  // Index into CycleOps (0..K-1), or -1 for canonical NOP.
  int8_t SlotOpIdx[MaxCycleBundles][3] = {{-1, -1, -1}, {-1, -1, -1}};
  int Score = std::numeric_limits<int>::min();
};


bool isFrontLoadedChkSPlan(ArrayRef<const DAGNode *> Ops, const CyclePlan &Plan,
                           bool StartsWithFusedBundle = false,
                           bool *OutEmitsPreLabel = nullptr);
bool emitsPreCycleChkResumeLabel(ArrayRef<const DAGNode *> Ops,
                                 const CyclePlan &Plan,
                                 bool StartsWithFusedBundle = false);
bool templateHasUnit(uint8_t BaseT, IA64::UnitKind U);
bool fitsCycleDispersal(ArrayRef<const DAGNode *> Ops, const CyclePlan &Plan,
                        const DispersalLimits &Limits,
                        bool Bundle0PostMidStop = false);
bool tryAssignTwoBundleTemplates(
    ArrayRef<const DAGNode *> Ops,
    const std::array<uint8_t, MaxCycleOps> &PredMask,
    const DispersalLimits &Limits, CyclePlan &BestPlan,
    bool AllowTwoBundles = true, bool AllowMultiBranch = true,
    bool RequireFrontLoadedChkS = false);
void computeIntraCyclePredMask(ArrayRef<const DAGNode *> Ops,
                               const IA64MCChecker &Checker,
                               BatchAAResults *BatchAA,
                               bool PreserveExactOrder,
                               std::array<uint8_t, MaxCycleOps> &Mask);
MachineInstr *finalizeIA64Bundle(MachineFunction &MF, MachineBasicBlock &MBB,
                                 MachineBasicBlock::instr_iterator First,
                                 MachineBasicBlock::instr_iterator Last,
                                 uint8_t Template,
                                 const TargetRegisterInfo *TRI);
void fixupKillsPredicatedSafe(MachineBasicBlock &MBB,
                              const MachineRegisterInfo &MRI,
                              const TargetRegisterInfo &TRI);
bool planReordersOps(const CyclePlan &Plan, unsigned NumOps);
bool verifyPlanInEmittedSlotOrder(const IA64MCChecker &BaseChecker,
                                  ArrayRef<const DAGNode *> Ops,
                                  const CyclePlan &Plan,
                                  const IA64InstrInfo &TII,
                                  IA64MCChecker *OutChecker = nullptr);

//===----------------------------------------------------------------------===//
// Shared Bundle, Hoisting & CFG Analysis Helpers
//===----------------------------------------------------------------------===//

bool bundleHasUncondNonDeadDef(const MachineInstr &BundleHeader, MCRegister Reg,
                               const TargetRegisterInfo &TRI);
bool areBranchesPackableTogether(
    const DAGNode &PrevBr, const DAGNode &NewBr,
    const MachinePredicateGraph &MPG, const IA64MCChecker &Checker,
    const SmallPtrSetImpl<const MachineInstr *> *Pattern2Calls = nullptr);
DAGNode makeLightweightNode(MachineInstr &MI);
bool isPureSpeculativeHoistOp(const MachineInstr &MI,
                              const MachineRegisterInfo &MRI,
                              MCRegister &OutDefReg);
bool isPostCallGPRestore(const MachineInstr &MI);
bool isSafeFallthroughHoistOp(const MachineInstr &MI);
bool opsConflictForHoist(const MachineInstr &Earlier, const MachineInstr &Later,
                         const TargetRegisterInfo &TRI,
                         BatchAAResults *BatchAA);

SmallSet<MCRegister, 32>
collectGlobalSaveRegs(const IA64MachineFunctionInfo *IA64MFI);
DenseMap<const MachineBasicBlock *, GRNaTMask>
computeGRNaTEntryMasks(const MachineFunction &MF);
bool isGRProvenNonNaTAt(
    const MachineBasicBlock &MBB, MachineBasicBlock::const_iterator CurIt,
    MCRegister SrcR, const TargetRegisterInfo &TRI,
    const DenseMap<const MachineBasicBlock *, GRNaTMask> *EntryGRNaT);
void updateSuccLiveInsAfterHoist(MachineBasicBlock &SuccBB,
                                 const MachineInstr &HoistedMI,
                                 const TargetRegisterInfo &TRI,
                                 const MachineRegisterInfo &MRI);
bool collectTrailingTerminators(
    MachineBasicBlock &MBB, SmallVectorImpl<MachineInstr *> &Terms,
    MachineBasicBlock::iterator &InsertBefore, bool &HasUncondBranch,
    bool &HasReturn);

/// Predecessor tail-region analysis summary shared by single-predecessor
/// cross-branch hoisting and multi-predecessor join-block compensation hoisting.
struct PredTailSummary {
  MachineBasicBlock *BB = nullptr;
  SmallVector<MachineInstr *, 4> Terms;
  MachineBasicBlock::iterator InsertBefore;
  bool HasUncondBr = false;
  bool HasReturn = false;
  SmallVector<MachineInstr *, 32> TailInsts;
  bool TailHasFrameSetup = false;
  bool TailHasFrameSetupCall = false;
  bool TailHasFrameDestroy = false;
  bool TailModifiesR12 = false;
  bool TailHasOrderedMem = false;
  SmallVector<const MachineInstr *, 8> TailStores;

  DenseMap<MCRegUnit, unsigned> RegAvailCycle;
  DenseMap<MCRegUnit, unsigned> RegLastDefCycle;
  LiveRegUnits PredTailDefs;
  unsigned PredCritCycle = 0;
  unsigned PredSlotCost = 0;
  unsigned UsedI0Only = 0;
  unsigned PredCycles = 1;
  unsigned EffectiveCritCycle = 0;
  unsigned OpenSlots = 0;
  SmallVector<unsigned, 8> SlotsInCycle;

  bool hasSuffixSlotRoom(unsigned StartCyc, unsigned SlotCost) const {
    if (!EnableHoistSuffixSlotCheck)
      return true;
    if (StartCyc > EffectiveCritCycle)
      return false;
    unsigned SuffixSlots = SlotCost;
    for (unsigned C = StartCyc; C <= EffectiveCritCycle; ++C) {
      if (C < SlotsInCycle.size())
        SuffixSlots += SlotsInCycle[C];
    }
    unsigned SuffixBudget = MaxCycleOps * (EffectiveCritCycle - StartCyc + 1U);
    return SuffixSlots <= SuffixBudget;
  }

  SmallSet<MCRegister, 16> ProvenNonNaTGRs;
  SmallSet<MCRegister, 16> ProvenConstGPBase;
  SmallSet<MCRegister, 16> ProvenConstStackBase;
  SmallSet<MCRegister, 32> ForbiddenDefs;
  LivePhysRegs OtherExitLive;

  PredTailSummary(const TargetRegisterInfo &TRI)
      : PredTailDefs(TRI), OtherExitLive(TRI) {}
};


unsigned getPostRAHoistSlotCost(const MachineInstr &MI);
unsigned estimatePostRAHoistLatency(const MachineInstr &MI,
                                    const TargetSchedModel &SchedModel);
void recordPredTailOpTiming(PredTailSummary &S, const MachineInstr &MI,
                            unsigned EstCyc, bool IsBranchTerm,
                            const TargetRegisterInfo &TRI,
                            const TargetSchedModel &SchedModel);
void updatePredProvenBaseRegs(PredTailSummary &S, const MachineInstr &MI);
bool analyzePredTailSummary(
    MachineBasicBlock &PredBB, const IA64InstrInfo &TII,
    const TargetRegisterInfo &TRI, const TargetSchedModel &SchedModel,
    const IA64MachineFunctionInfo *IA64MFI,
    const SmallSet<MCRegister, 32> &GlobalSaveRegs, unsigned ReservedCallSlots,
    PredTailSummary &S);
void populateOtherExitLive(const MachineBasicBlock &PredBB,
                           const MachineBasicBlock &TargetSucc,
                           ArrayRef<MachineInstr *> Terms,
                           const SmallSet<MCRegister, 32> &CSRSet,
                           LivePhysRegs &OtherExitLive);
SmallSet<MCRegister, 32>
collectCSRSet(const MachineFunction &MF, const TargetRegisterInfo &TRI);
bool isPackableDirectUnitBBranch(const MachineInstr &MI);
bool isPackableCountedLoopBranch(const MachineInstr &MI);
bool verifyBranchOnlyBlockSuccessors(const MachineBasicBlock &BB,
                                     ArrayRef<MachineInstr *> Branches,
                                     bool EndsWithUncondBr,
                                     const MachineFunction &MF);

//===----------------------------------------------------------------------===//
// Unified IA-64 EPIC Bundler & Scheduler Engine
//===----------------------------------------------------------------------===//

class IA64VLIWBundlerScheduler {
  MachineFunction &MF;
  const IA64Subtarget &STI;
  const IA64InstrInfo &TII;
  const TargetRegisterInfo &TRI;
  const MachineRegisterInfo &MRI;
  const DispersalLimits Limits;
  TargetSchedModel SchedModel;
  AliasAnalysis *AA;
  const MachineBranchProbabilityInfo *MBPI;
  MachineLoopInfo *MLI;
  bool OptNone;
  bool CFGChanged = false;
  SmallPtrSet<const MachineInstr *, 16> Pattern2CoIssueCalls;

  struct PlannedBundle {
    uint8_t Template = 0x09;
    unsigned NumSlots = 3;
    uint32_t RegionID = 0;
    MachineInstr *Slots[3] = {nullptr, nullptr, nullptr};
    bool IsNopSlot[3] = {false, false, false};
    bool HasTerminator = false;
    bool IsFrameSetup = false;
    bool IsFrameDestroy = false;
  };

  struct ScheduledCycle {
    CyclePlan Plan;
    SmallVector<const DAGNode *, MaxCycleOps> Ops;
    unsigned IssueTime = 0;
    // When true, Bundle 0 of Plan is a fused mid-stop bundle (.m;mi or .mi;i)
    // whose pre-stop slots (0..MidStopSlot) belong to the preceding cycle.
    bool StartsWithFusedBundle = false;
    const DAGNode *FusedPreSlots[2] = {nullptr, nullptr};
    // True when Bundle 0 of this cycle continues a FrameSetup CarryOver group.
    bool IsCarryOverBody = false;
  };

  struct RegionEmitRecord {
    unsigned BundleStartIdx = 0;
    unsigned BundleEndIdx = 0;
    SmallVector<PendingMeta, 8> Metas;
    SmallVector<MachineInstr *, 16> OrigInsts;
  };

  struct MBBScheduleState {
    SmallVector<PlannedBundle, 32> Bundles;
    DenseMap<const MachineInstr *, unsigned> MIToBundleIdx;
    SmallVector<RegionEmitRecord, 8> EmitRecords;
    uint32_t NextRegionID = 0;
    bool AnyReordered = false;
    bool HasLeadingBarrier = false;
    bool HasLeadingEHLabel = false;
    bool HasTrailingBarrier = false;
  };

  struct PrologueCarryOver {
    bool Active = false;
    unsigned BundleIdx = 0;
    uint8_t BaseTemplate = 0x08;
    int8_t MidStopSlot = -1;
    SmallVector<DAGNode, 3> Ops;
    SmallVector<int8_t, 3> SlotOpIdx;
  };

  bool scheduleRegion(MachineBasicBlock &MBB,
                      SmallVectorImpl<MachineInstr *> &RegionInsts,
                      SmallVectorImpl<PendingMeta> &RegionMetas,
                      MachineBasicBlock::instr_iterator RunEnd,
                      bool PreserveOrder, bool IsFrameSetupRegion,
                      bool FollowedByBody, PrologueCarryOver &CarryOver,
                      const MachinePredicateGraph &MPG,
                      IA64MCChecker &Checker, BatchAAResults *BatchAA,
                      MBBScheduleState &State);

  void scheduleCyclesInOrder(const RegionDAG &DAG, IA64MCChecker &Checker,
                             BatchAAResults *BatchAA,
                             bool AllowIntraCycleSlotFit,
                             SmallVectorImpl<ScheduledCycle> &EmittedCycles);

  void scheduleCyclesOptimized(RegionDAG &DAG, const MachinePredicateGraph &MPG,
                               IA64MCChecker &Checker, BatchAAResults *BatchAA,
                               PrologueCarryOver &CarryOver,
                               SmallVectorImpl<PlannedBundle> &MBBBundles,
                               SmallVectorImpl<ScheduledCycle> &EmittedCycles);

  void balanceCyclesBeforeDP(const RegionDAG &DAG,
                             SmallVectorImpl<ScheduledCycle> &Cycles,
                             ArrayRef<PendingMeta> RegionMetas,
                             const MachinePredicateGraph &MPG,
                             const IA64MCChecker &RegionStartChecker,
                             IA64MCChecker &RegionEndChecker,
                             BatchAAResults *BatchAA);

  void fuseMidBundleStops(SmallVectorImpl<ScheduledCycle> &Cycles,
                          ArrayRef<PendingMeta> RegionMetas,
                          bool PreserveOrder,
                          const IA64MCChecker &RegionStartChecker,
                          IA64MCChecker &RegionEndChecker,
                          BatchAAResults *BatchAA);

  struct CoIssuedCallRecord {
    MachineBasicBlock *FallBB = nullptr;
    MachineInstr *CallMI = nullptr;
    MachineInstr *ReplacedCondBr = nullptr; // Non-null for Pattern 2 ((p) br.call | br.cond)
    MachineInstr *PairedTermBr = nullptr;   // Uncond br.cond for Pattern 2
    SmallVector<MachineBasicBlock::RegisterMaskPair, 16> OrigFallLiveIns;
    SmallVector<std::pair<MachineInstr *, unsigned>, 2> OrigPredChkSOpcs;
  };

  bool foldEmptyBranchTrampolines();

  bool foldEarlyExitBranchAndCountedLoops(
      const DenseMap<MachineBasicBlock *, CoIssuedCallRecord> &CoIssuedCalls,
      const DenseMap<const MachineBasicBlock *, std::array<uint64_t, 2>>
          *EntryGRNaT,
      bool HasAnyControlSpecGR, bool HasAnyControlSpecFP);

  bool foldLeafReturns();

  bool preHoistEpilogueRestores(bool HasInlineAsm, bool HasBodyWholePROp);

  bool tailDuplicateTinyJumpTargets();

  bool tailDuplicateTinyEpilogues();

  bool hoistAcrossBranchesGlobal(BatchAAResults *BatchAA,
                                 bool HasAnyControlSpecGR,
                                 bool HasAnyControlSpecFP,
                                 bool AllowHighFRRename);

  bool hoistJoinBlocksAllPreds(BatchAAResults *BatchAA,
                               bool HasAnyControlSpecGR,
                               bool HasAnyControlSpecFP,
                               bool AllowHighFRRename);

  bool coIssueFallthroughCalls(
      DenseMap<MachineBasicBlock *, CoIssuedCallRecord> &CoIssuedCalls);

  bool fillPredecessorNopSlots(
      DenseMap<MachineBasicBlock *, MBBScheduleState> &MBBStates,
      BatchAAResults *BatchAA);

  bool postBundlePrefetchLoops(
      DenseMap<MachineBasicBlock *, MBBScheduleState> &MBBStates);

  bool calibrateBranchHints(
      const DenseMap<MachineBasicBlock *, MBBScheduleState> &MBBStates);

  void finalizeMBB(MachineBasicBlock &MBB, MBBScheduleState &State);

  void emitTrailingCallSentinels(bool &Changed);

public:
  IA64VLIWBundlerScheduler(MachineFunction &MF, AliasAnalysis *AA,
                           const MachineBranchProbabilityInfo *MBPI,
                           MachineLoopInfo *MLI)
      : MF(MF), STI(MF.getSubtarget<IA64Subtarget>()), TII(*STI.getInstrInfo()),
        TRI(*STI.getRegisterInfo()), MRI(MF.getRegInfo()),
        Limits(getDispersalLimits(STI)), AA(AA), MBPI(MBPI), MLI(MLI),
        OptNone(MF.getFunction().hasOptNone() ||
                MF.getTarget().getOptLevel() == CodeGenOptLevel::None) {
    SchedModel.init(&STI);
  }

  bool didModifyCFG() const { return CFGChanged; }

  bool run();
};


} // namespace llvm::ia64_vliw

#endif // LLVM_LIB_TARGET_IA64_IA64VLIWCOMMON_H
