//===-- IA64VLIWCycles.cpp - IA-64 Core Cycle-by-Cycle Scheduler Engine -----===//
//
// Part of the LLVM Project, under the Apache License v2.0 with LLVM Exceptions.
// See https://llvm.org/LICENSE.txt for license information.
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
//
//===----------------------------------------------------------------------===//

#include "IA64VLIWCommon.h"

using namespace llvm;

namespace llvm::ia64_vliw {

void IA64VLIWBundlerScheduler::scheduleCyclesInOrder(
    const RegionDAG &DAG, IA64MCChecker &Checker, BatchAAResults *BatchAA,
    bool AllowIntraCycleSlotFit,
    SmallVectorImpl<ScheduledCycle> &EmittedCycles) {
  SmallVector<const DAGNode *, MaxCycleOps> CurOps;
  CyclePlan CurPlan;
  SmallVector<std::string, 2> Diags;
  IA64MCChecker CycleStartChecker = Checker;
  bool CurPlanReordered = false;

  auto flushCycle = [&]() {
    if (CurOps.empty())
      return;
    if (CurPlanReordered)
      verifyPlanInEmittedSlotOrder(CycleStartChecker, CurOps, CurPlan, TII,
                                   &Checker);
    noteCyclesScheduled();
    if (CurOps.size() == 6)
      noteSixOpCycles();
    ScheduledCycle SC;
    SC.Plan = CurPlan;
    SC.Ops = CurOps;
    SC.IssueTime = static_cast<unsigned>(EmittedCycles.size());
    EmittedCycles.push_back(std::move(SC));
    CurOps.clear();
    CurPlanReordered = false;
    Checker.resetGroup();
    CycleStartChecker = Checker;
  };

  for (const DAGNode &Node : DAG.Nodes) {
    bool CanAdd = !CurOps.empty() && CurOps.size() < MaxCycleOps;
    if (CanAdd) {
      if (Node.StopBefore || Node.IsMemFence || Checker.requiresStopAfterPrev())
        CanAdd = false;
      if (CanAdd && Node.IsChkS) {
        // Never co-issue chk.s with a branch or a positive-latency producer
        // (such as a definition of its reload base address rBase).
        for (const DAGNode *Prev : CurOps) {
          if (Prev->IsRealBranch) {
            CanAdd = false;
            break;
          }
          for (const DAGNode::Edge &E : Prev->Succs) {
            if (E.Succ == Node.Index && E.Latency > 0) {
              CanAdd = false;
              break;
            }
          }
          if (!CanAdd)
            break;
        }
      }
    }

    if (CanAdd) {
      Diags.clear();
      if (Checker.checkInstruction(Node.TempMC, TII, Diags))
        CanAdd = false;
    }

    if (CanAdd) {
      SmallVector<const DAGNode *, MaxCycleOps> TrialOps = CurOps;
      TrialOps.push_back(&Node);
      std::array<uint8_t, MaxCycleOps> PredMask;
      computeIntraCyclePredMask(TrialOps, Checker, BatchAA,
                                /*PreserveExactOrder=*/!AllowIntraCycleSlotFit,
                                PredMask);
      CyclePlan TrialPlan;
      if (tryAssignTwoBundleTemplates(TrialOps, PredMask, Limits, TrialPlan,
                                      /*AllowTwoBundles=*/true,
                                      /*AllowMultiBranch=*/false)) {
        bool Reorders =
            planReordersOps(TrialPlan, static_cast<unsigned>(TrialOps.size()));
        if (!Reorders || verifyPlanInEmittedSlotOrder(
                             CycleStartChecker, TrialOps, TrialPlan, TII)) {
          CurOps.push_back(&Node);
          CurPlan = TrialPlan;
          CurPlanReordered = Reorders;
          Checker.recordInstruction(Node.TempMC, TII);
          if (Node.StopAfter || Node.IsChkS) {
            flushCycle();
            if (Node.IsChkS)
              Checker.clearPredRelations();
          }
          continue;
        }
      }
    }

    // Start a fresh cycle with Node.
    flushCycle();
    CurOps.push_back(&Node);
    std::array<uint8_t, MaxCycleOps> SingleMask;
    SingleMask.fill(0);
    bool OK = tryAssignTwoBundleTemplates(CurOps, SingleMask, Limits, CurPlan,
                                          /*AllowTwoBundles=*/true,
                                          /*AllowMultiBranch=*/false);
    assert(OK && "Every single valid IA-64 instruction must match a template");
    (void)OK;
    Checker.recordInstruction(Node.TempMC, TII);
    if (Node.StopAfter || Node.IsChkS) {
      flushCycle();
      if (Node.IsChkS)
        Checker.clearPredRelations();
    }
  }

  flushCycle();
}

void IA64VLIWBundlerScheduler::scheduleCyclesOptimized(
    RegionDAG &DAG, const MachinePredicateGraph &MPG, IA64MCChecker &Checker,
    BatchAAResults *BatchAA, PrologueCarryOver &CarryOver,
    SmallVectorImpl<PlannedBundle> &MBBBundles,
    SmallVectorImpl<ScheduledCycle> &EmittedCycles) {
  const unsigned N = static_cast<unsigned>(DAG.Nodes.size());
  const bool DisallowReturnInChkTail = disallowReturnInChkTail(DAG.Nodes, TRI);
  SmallVector<unsigned, 32> Ready;
  for (unsigned I = 0; I < N; ++I) {
    if (DAG.Nodes[I].NumPredsLeft == 0)
      Ready.push_back(I);
  }

  unsigned ScheduledCount = 0;
  unsigned CurCycle = 0;
  unsigned MaxInFlightFinish = 0;
  SmallVector<std::string, 2> Diags;

  auto releaseSuccessors = [&](unsigned NodeIdx, unsigned IssueCycle) {
    DAGNode &Node = DAG.Nodes[NodeIdx];
    Node.Scheduled = true;
    Node.ScheduledCycle = IssueCycle;
    ++ScheduledCount;
    if (IssueCycle + Node.Height > MaxInFlightFinish)
      MaxInFlightFinish = IssueCycle + Node.Height;

    for (const DAGNode::Edge &E : Node.Succs) {
      DAGNode &Succ = DAG.Nodes[E.Succ];
      unsigned ReqMinCycle = IssueCycle + (E.Latency > 0 ? 1U : 0U);
      unsigned ReqLatCycle = IssueCycle + E.Latency;
      if (ReqMinCycle > Succ.MinCycle)
        Succ.MinCycle = ReqMinCycle;
      if (ReqLatCycle > Succ.LatencyReadyCycle)
        Succ.LatencyReadyCycle = ReqLatCycle;
      assert(Succ.NumPredsLeft > 0);
      if (--Succ.NumPredsLeft == 0)
        Ready.push_back(E.Succ);
    }
  };

  // Optional 1-bundle continuation from an immediately preceding 1-bundle
  // FrameSetup prologue cycle (including post-stop ops of a fused .m;mi/.mi;i
  // prologue bundle): lets Body Bundle 0 co-issue in the same 2-bundle cycle
  // without mixing FrameSetup and body ops inside the same 128-bit bundle.
  if (CarryOver.Active && Limits.MaxBundlesPerCycle >= 2 && N > 0) {
    const unsigned CarryOps = static_cast<unsigned>(CarryOver.Ops.size());
    const unsigned MaxBodyOps =
        std::min<unsigned>(3U, MaxCycleOps - CarryOps);
    SmallVector<const DAGNode *, MaxCycleOps> BodyOps;
    CyclePlan BodyPlan;
    bool BodyClosed = false;
    bool BodyPlanReordered = false;
    SmallVector<const DAGNode *, 3> BodyBranches;
    IA64MCChecker CarryBaseChecker = Checker;

    auto fitsCombinedTwoBundle = [&](ArrayRef<const DAGNode *> TrialBodyOps,
                                     const CyclePlan &TrialBodyPlan) -> bool {
      if (TrialBodyPlan.NumBundles != 1)
        return false;
      SmallVector<const DAGNode *, MaxCycleOps> CombinedOps;
      for (const DAGNode &CN : CarryOver.Ops)
        CombinedOps.push_back(&CN);
      for (const DAGNode *BN : TrialBodyOps)
        CombinedOps.push_back(BN);

      CyclePlan CombinedPlan;
      CombinedPlan.NumBundles = 2;
      CombinedPlan.Templates[0] = CarryOver.BaseTemplate;
      CombinedPlan.Templates[1] = TrialBodyPlan.Templates[0];
      const IA64::TemplateInfo &TI0 =
          IA64::getTemplateInfo(CarryOver.BaseTemplate);
      CombinedPlan.NumSlots[0] = (TI0.SlotUnits[1] == IA64::UnitL) ? 2U : 3U;
      CombinedPlan.NumSlots[1] = TrialBodyPlan.NumSlots[0];
      for (unsigned S = 0; S < 3; ++S) {
        CombinedPlan.SlotOpIdx[0][S] =
            (S < CarryOver.SlotOpIdx.size()) ? CarryOver.SlotOpIdx[S] : -1;
        int8_t BIdx = TrialBodyPlan.SlotOpIdx[0][S];
        CombinedPlan.SlotOpIdx[1][S] =
            (BIdx >= 0) ? static_cast<int8_t>(CarryOps + BIdx) : -1;
      }
      return fitsCycleDispersal(CombinedOps, CombinedPlan, Limits,
                                /*Bundle0PostMidStop=*/CarryOver.MidStopSlot >=
                                    0);
    };

    while (!BodyClosed && BodyOps.size() < MaxBodyOps) {
      SmallVector<unsigned, 32> Cands;
      for (unsigned Idx : Ready) {
        const DAGNode &Node = DAG.Nodes[Idx];
        if (Node.MinCycle > 0 || Node.LatencyReadyCycle > 0 ||
            Node.StopBefore || Node.IsMemFence || Node.IsChkS)
          continue;
        if (!BodyBranches.empty()) {
          bool PackableWithAll = true;
          for (const DAGNode *PrevBr : BodyBranches) {
            if (!areBranchesPackableTogether(*PrevBr, Node, MPG, Checker,
                                             &Pattern2CoIssueCalls)) {
              PackableWithAll = false;
              break;
            }
          }
          if (!PackableWithAll)
            continue;
        }
        Cands.push_back(Idx);
      }
      if (Cands.empty())
        break;
      std::stable_sort(Cands.begin(), Cands.end(), [&](unsigned A, unsigned B) {
        const DAGNode &NA = DAG.Nodes[A];
        const DAGNode &NB = DAG.Nodes[B];
        bool ClosesA = (NA.IsRealBranch || NA.MustCloseCycle);
        bool ClosesB = (NB.IsRealBranch || NB.MustCloseCycle);
        if (ClosesA != ClosesB)
          return !ClosesA;
        unsigned EffHA = std::max(NA.Height, NA.BTargetHeight);
        unsigned EffHB = std::max(NB.Height, NB.BTargetHeight);
        if (EffHA != EffHB)
          return EffHA > EffHB;
        return NA.Index < NB.Index;
      });

      bool Picked = false;
      for (unsigned Idx : Cands) {
        const DAGNode &Node = DAG.Nodes[Idx];
        if (Checker.requiresStopAfterPrev())
          break;
        Diags.clear();
        if (Checker.checkInstruction(Node.TempMC, TII, Diags))
          continue;
        SmallVector<const DAGNode *, MaxCycleOps> TrialOps = BodyOps;
        TrialOps.push_back(&Node);
        std::array<uint8_t, MaxCycleOps> PredMask;
        computeIntraCyclePredMask(TrialOps, Checker, BatchAA,
                                  /*PreserveExactOrder=*/false, PredMask);
        CyclePlan TrialPlan;
        if (!tryAssignTwoBundleTemplates(TrialOps, PredMask, Limits, TrialPlan,
                                         /*AllowTwoBundles=*/false,
                                         /*AllowMultiBranch=*/true))
          continue;
        if (!fitsCombinedTwoBundle(TrialOps, TrialPlan))
          continue;
        bool Reorders =
            planReordersOps(TrialPlan, static_cast<unsigned>(TrialOps.size()));
        if (Reorders && !verifyPlanInEmittedSlotOrder(
                            CarryBaseChecker, TrialOps, TrialPlan, TII))
          continue;

        BodyOps.push_back(&Node);
        BodyPlan = TrialPlan;
        BodyPlanReordered = Reorders;
        Checker.recordInstruction(Node.TempMC, TII);
        auto RIt = llvm::find(Ready, Idx);
        assert(RIt != Ready.end());
        Ready.erase(RIt);
        releaseSuccessors(Idx, /*IssueCycle=*/0);
        Picked = true;
        if (Node.MustCloseCycle || Node.IsUncondBranch || Node.MustBeSlot2) {
          BodyClosed = true;
        } else if (Node.IsRealBranch) {
          BodyBranches.push_back(&Node);
          if (BodyBranches.size() >= Limits.MaxB)
            BodyClosed = true;
        }
        break;
      }
      if (!Picked)
        break;
    }

    if (!BodyOps.empty()) {
      if (BodyPlanReordered)
        verifyPlanInEmittedSlotOrder(CarryBaseChecker, BodyOps, BodyPlan, TII,
                                     &Checker);
      // Clear EndStop on the preceding FrameSetup bundle so both bundles form
      // one legal 2-bundle instruction group!
      MBBBundles[CarryOver.BundleIdx].Template &= static_cast<uint8_t>(~1U);
      if (CarryOps + BodyOps.size() == 6)
        noteSixOpCycles();
      if (BodyBranches.size() >= 2)
        noteMultiWayBranchCycles();
      ScheduledCycle SC;
      SC.Plan = BodyPlan;
      SC.Ops = BodyOps;
      SC.IsCarryOverBody = true;
      EmittedCycles.push_back(std::move(SC));
      CurCycle = 1;
    }
    Checker.resetGroup();
    CarryOver.Active = false;
  }

  while (ScheduledCount < N) {
    assert(!Ready.empty() && "Acyclic RegionDAG cannot deadlock");
    if (Ready.empty())
      break;

    // Two-pass order-independent cycle advance: first ensure at least one
    // ready node has MinCycle <= CurCycle, then advance to earliest latency.
    unsigned EarliestMin = std::numeric_limits<unsigned>::max();
    for (unsigned Idx : Ready)
      EarliestMin = std::min(EarliestMin, DAG.Nodes[Idx].MinCycle);
    if (EarliestMin > CurCycle)
      CurCycle = EarliestMin;
    unsigned EarliestLat = std::numeric_limits<unsigned>::max();
    for (unsigned Idx : Ready) {
      const DAGNode &Node = DAG.Nodes[Idx];
      if (Node.MinCycle <= CurCycle)
        EarliestLat = std::min(EarliestLat, Node.LatencyReadyCycle);
    }
    if (EarliestLat > CurCycle)
      CurCycle = EarliestLat;

    SmallVector<const DAGNode *, MaxCycleOps> CurOps;
    CyclePlan CurPlan;
    IA64MCChecker CycleStartChecker = Checker;
    bool CurPlanReordered = false;
    unsigned MaxPktHeight = 0;
    unsigned MaxPktInternalHeight = 0;
    unsigned CycleStall = 0;
    bool CycleClosed = false;
    bool CycleHasChkS = false;
    SmallVector<const DAGNode *, 3> BranchesInCycle;

    auto verifyPostChkSTailInSlotOrder =
        [&](ArrayRef<const DAGNode *> TrialOps,
            const CyclePlan &TrialPlan) -> bool {
      IA64MCChecker TailChk;
      TailChk.setItanium1(STI.isItanium1());
      SmallVector<std::string, 2> TailDiags;
      bool SawChk = false;
      for (unsigned B = 0; B < TrialPlan.NumBundles; ++B) {
        for (unsigned S = 0; S < TrialPlan.NumSlots[B]; ++S) {
          int8_t Idx = TrialPlan.SlotOpIdx[B][S];
          if (Idx < 0)
            continue;
          const DAGNode *N = TrialOps[Idx];
          if (!SawChk) {
            if (N->IsChkS)
              SawChk = true;
            continue;
          }
          if (!isLegalPostChkSTailOp(*N, TII, DisallowReturnInChkTail))
            return false;
          if (TailChk.hasInstructionsInGroup()) {
            if (TailChk.requiresStopAfterPrev())
              return false;
            TailDiags.clear();
            if (TailChk.checkInstruction(N->TempMC, TII, TailDiags))
              return false;
          }
          TailChk.recordInstruction(N->TempMC, TII);
        }
      }
      return true;
    };

    auto hasPositiveLatSucc = [](const DAGNode &N) -> bool {
      for (const DAGNode::Edge &E : N.Succs)
        if (E.Latency > 0)
          return true;
      return false;
    };

    while (!CycleClosed && CurOps.size() < MaxCycleOps) {
      // Compute current lower bound on region finish cycle across ready ops so
      // we can co-issue short-stall ops whenever stalling CurOps adds zero
      // cycles to the region's critical path. Use EffectiveCurCycle so 0-cycle
      // successors released after a stalled op (e.g. fcmp -> br1 -> br2) stay
      // eligible to co-issue in the same stalled cycle.
      const unsigned EffectiveCurCycle = CurCycle + CycleStall;
      unsigned RemainingCrit = MaxInFlightFinish;
      SmallVector<unsigned, 32> Cands;
      for (unsigned Idx : Ready) {
        const DAGNode &Node = DAG.Nodes[Idx];
        unsigned ReadyAt = std::max(EffectiveCurCycle, Node.LatencyReadyCycle);
        if (ReadyAt + Node.Height > RemainingCrit)
          RemainingCrit = ReadyAt + Node.Height;
        if (Node.MinCycle > EffectiveCurCycle)
          continue;
        if (!CurOps.empty() && (Node.StopBefore || Node.IsMemFence))
          continue;
        if (CycleHasChkS && !isLegalAfterFrontLoadedChkS(Node))
          continue;
        if (!BranchesInCycle.empty()) {
          if (Node.IsChkS)
            continue;
          bool PackableWithAll = true;
          for (const DAGNode *PrevBr : BranchesInCycle) {
            if (!areBranchesPackableTogether(*PrevBr, Node, MPG, Checker,
                                             &Pattern2CoIssueCalls)) {
              PackableWithAll = false;
              break;
            }
          }
          if (!PackableWithAll)
            continue;
        }
        Cands.push_back(Idx);
      }
      if (Cands.empty())
        break;

      std::stable_sort(Cands.begin(), Cands.end(), [&](unsigned A, unsigned B) {
        const DAGNode &NA = DAG.Nodes[A];
        const DAGNode &NB = DAG.Nodes[B];
        // 1. PlaceFirst highest priority when starting a cycle.
        if (CurOps.empty() && NA.MustBeFirst != NB.MustBeFirst)
          return NA.MustBeFirst;
        // 2. Zero-stall latency-ready ops strictly before stalled ops.
        bool ReadyA = (NA.LatencyReadyCycle <= EffectiveCurCycle);
        bool ReadyB = (NB.LatencyReadyCycle <= EffectiveCurCycle);
        if (ReadyA != ReadyB)
          return ReadyA;
        // 3. Complete SCRA prologue FrameSetup ops early (Cycles 0..2) so
        //    `.prologue` stays compact while body ops pack the remaining slots.
        if (NA.IsFrameSetup != NB.IsFrameSetup)
          return NA.IsFrameSetup;
        // 4. Non-closing ops (including chk.s) before cycle-closing branches /
        //    PlaceLast ops. Front-loaded chk.s at Bundle 0 uses Resume-at-
        //    Bundle-0 recovery with zero cold tail-op replay, so scheduling
        //    chk.s alongside other non-closing ops immediately releases its
        //    0-cycle consumers (cmp, mov b6, br.call, br.ret, chained chk.s).
        auto closingRank = [](const DAGNode &N) -> unsigned {
          if (N.IsRealBranch || N.MustCloseCycle)
            return 1;
          return 0;
        };
        unsigned RankA = closingRank(NA);
        unsigned RankB = closingRank(NB);
        if (RankA != RankB)
          return RankA < RankB;
        // 5. Critical-path Height (longest latency path to exit first), with
        //    BTargetHeight hoisting `mov b6` and its producer chain ahead of
        //    non-critical argument setup to avoid 6-cycle B-unit resteers, and
        //    a small SlotI0Only epilogue-restore priority nudge for `mov.ret b0`
        //    (Itanium 2 TAR prefetch lead time + avoiding I0 collision with
        //    `mov.i ar.pfs`) without ever outranking longer critical-path ops.
        auto effectiveHeight = [](const DAGNode &N) -> unsigned {
          unsigned H = std::max(N.Height, N.BTargetHeight);
          if (N.IsEarlyEpilogueRestore)
            H += N.IsMovToBR ? 2U : 1U;
          return H;
        };
        unsigned EffHA = effectiveHeight(NA);
        unsigned EffHB = effectiveHeight(NB);
        if (EffHA != EffHB)
          return EffHA > EffHB;
        // 6. Loads & multi-cycle ops early to maximize latency hiding, then
        //    chk.s (to release its 0-cycle consumers before cycle fill), then
        //    branch-feeding ops.
        bool LoadA = NA.MI->mayLoad() && !NA.IsChkS;
        bool LoadB = NB.MI->mayLoad() && !NB.IsChkS;
        if (LoadA != LoadB)
          return LoadA;
        if (NA.IsChkS != NB.IsChkS)
          return NA.IsChkS;
        if (NA.FeedsBranch != NB.FeedsBranch)
          return NA.FeedsBranch;
        if (NA.SchedLatency != NB.SchedLatency)
          return NA.SchedLatency > NB.SchedLatency;
        // 7. Deterministic original program order tie-breaker.
        return NA.Index < NB.Index;
      });

      bool PickedAny = false;
      unsigned ScanLimit =
          std::min<unsigned>(static_cast<unsigned>(Cands.size()), MaxReadyScan);

      for (unsigned CI = 0; CI < ScanLimit; ++CI) {
        unsigned Idx = Cands[CI];
        const DAGNode &Node = DAG.Nodes[Idx];

        // Defer a non-critical branch-feeding chk.s (zero positive-latency
        // successors) when adding it would spill a full 1-bundle cycle (3 ops)
        // into 2 bundles while the region still has a later cycle with plenty
        // of room (<= 5 remaining ops) to co-issue chk.s + cmp + br.cond.
        if (Node.IsChkS && Node.FeedsBranch && CurOps.size() == 3 &&
            !CycleHasChkS && !hasPositiveLatSucc(Node) &&
            RemainingCrit > EffectiveCurCycle + 1 &&
            (N - ScheduledCount) <= 5)
          continue;

        // Defer a non-critical leaf SlotI0Only op (e.g. a pre-hoisted
        // `mov.ret b0 = rSave`) when adding it would spill a full 1-bundle
        // cycle (3 ops, 0 NOPs) into 2 bundles while a later cycle is
        // guaranteed (critical path or saturated load/store ports) with <= 3
        // total remaining ops and no other unscheduled SlotI0Only op.
        if (Node.SlotCls == IA64::SlotI0Only && !Node.IsFrameSetup &&
            !Node.IsFrameDestroy && !Node.IsRealBranch &&
            !Node.MustCloseCycle && CurOps.size() == 3 &&
            CurPlan.NumBundles == 1 && !hasPositiveLatSucc(Node) &&
            (N - ScheduledCount) >= 2 && (N - ScheduledCount) <= 3) {
          bool NextCycleGuaranteed = (RemainingCrit > EffectiveCurCycle + 1);
          unsigned UnschedI0 = 0;
          unsigned CurStores = 0, CurLoads = 0;
          unsigned UnschedStores = 0, UnschedLoads = 0;
          if (!NextCycleGuaranteed) {
            for (const DAGNode *Op : CurOps) {
              if (Op->IsStore)
                ++CurStores;
              else if (Op->IsIntLoad)
                ++CurLoads;
            }
          }
          for (unsigned K = 0; K < N; ++K) {
            if (!DAG.Nodes[K].Scheduled) {
              if (DAG.Nodes[K].SlotCls == IA64::SlotI0Only)
                ++UnschedI0;
              if (DAG.Nodes[K].IsStore)
                ++UnschedStores;
              else if (DAG.Nodes[K].IsIntLoad)
                ++UnschedLoads;
            }
          }
          if ((UnschedStores > 0 && CurStores >= Limits.MaxMStore) ||
              (UnschedLoads > 0 && CurLoads >= Limits.MaxMLoad))
            NextCycleGuaranteed = true;
          if (NextCycleGuaranteed && UnschedI0 == 1)
            continue;
        }

        // Defer a FrameDestroy SP restore (`adds r12 = N, r12`) with no
        // positive-latency consumers when a later cycle containing `br.ret` is
        // guaranteed and has room: packing `.restore sp` directly into the
        // final `{ .mib adds r12; mov.i ar.pfs; br.ret ;; }` return bundle
        // raises return-cycle IPC, eliminates trailing 1-NOP return bundles,
        // and unlocks `.mi;i` fusion of earlier `mov.ret b0 ;; mov pr ;;`
        // cycles while keeping SCRA `.restore sp` tight against `br.ret`.
        if (EnableDeferEpilogueSpRestore && Node.IsFrameDestroy &&
            !Node.IsRealBranch && !Node.MustCloseCycle && !CurOps.empty() &&
            !Node.MI->mayLoadOrStore() && Node.QP == IA64::P0 &&
            Node.MI->definesRegister(IA64::R12, &TRI) &&
            !hasPositiveLatSucc(Node)) {
          bool CurHasRet = false;
          bool CurHasI0 = false;
          unsigned CurStores = 0, CurLoads = 0;
          for (const DAGNode *Op : CurOps) {
            if (Op->MI->isReturn())
              CurHasRet = true;
            if (Op->SlotCls == IA64::SlotI0Only)
              CurHasI0 = true;
            if (Op->IsStore)
              ++CurStores;
            else if (Op->IsIntLoad)
              ++CurLoads;
          }
          if (!CurHasRet) {
            bool HasUnschedRet = false;
            unsigned UnschedI0 = 0;
            unsigned UnschedStores = 0, UnschedLoads = 0;
            for (unsigned K = 0; K < N; ++K) {
              if (!DAG.Nodes[K].Scheduled) {
                if (DAG.Nodes[K].MI->isReturn())
                  HasUnschedRet = true;
                if (DAG.Nodes[K].SlotCls == IA64::SlotI0Only)
                  ++UnschedI0;
                if (DAG.Nodes[K].IsStore)
                  ++UnschedStores;
                else if (DAG.Nodes[K].IsIntLoad)
                  ++UnschedLoads;
              }
            }
            unsigned CritFuture =
                (RemainingCrit > EffectiveCurCycle + 1)
                    ? (RemainingCrit - EffectiveCurCycle - 1)
                    : 0U;
            unsigned I0Future =
                CurHasI0 ? UnschedI0 : (UnschedI0 > 1 ? UnschedI0 - 1 : 0U);
            unsigned MemFuture =
                ((UnschedStores > 0 && CurStores >= Limits.MaxMStore) ||
                 (UnschedLoads > 0 && CurLoads >= Limits.MaxMLoad))
                    ? 1U
                    : 0U;
            unsigned MinFutureCycles =
                std::max({CritFuture, I0Future, MemFuture});
            if (HasUnschedRet && MinFutureCycles >= 1 &&
                (N - ScheduledCount) <= MaxCycleOps * MinFutureCycles)
              continue;
          }
        }

        // Co-issue a non-latency-ready op whenever stalling CurOps adds zero
        // cycles to the region's critical path:
        //  - For a 1-cycle stall, only ops in CurOps with an in-region
        //    positive-latency consumer (MaxPktInternalHeight) can delay region
        //    completion; a live-out load or store with no in-region consumer
        //    does not delay region exit when paired with a 1-cycle-stall op.
        //  - For longer stalls (>= 2), compare against full MaxPktHeight.
        unsigned NodeStall = (Node.LatencyReadyCycle > CurCycle)
                                 ? (Node.LatencyReadyCycle - CurCycle)
                                 : 0U;
        unsigned EffectivePktHeight =
            (NodeStall == 1) ? MaxPktInternalHeight : MaxPktHeight;
        if (!CurOps.empty() && NodeStall > CycleStall &&
            Node.Height < EffectivePktHeight && (ScheduledCount + 1 < N)) {
          bool ZeroCritImpact =
              (NodeStall <= 2 &&
               (CurCycle + NodeStall + EffectivePktHeight) <= RemainingCrit);
          if (!ZeroCritImpact)
            continue;
        }

        // Architectural DV gate via shared IA64MCChecker.
        if (!CurOps.empty()) {
          if (Checker.requiresStopAfterPrev())
            break;
          Diags.clear();
          if (Checker.checkInstruction(Node.TempMC, TII, Diags))
            continue;
        }

        // Subtarget-exact 2-bundle dispersal & template check with A-type M<->I
        // swapping, multi-way .mbb/.bbb packing, and intra-cycle ordering.
        SmallVector<const DAGNode *, MaxCycleOps> TrialOps = CurOps;
        TrialOps.push_back(&Node);
        const bool TrialHasChkS = CycleHasChkS || Node.IsChkS;
        IA64MCChecker FreshChk;
        FreshChk.setItanium1(STI.isItanium1());
        std::array<uint8_t, MaxCycleOps> PredMask;
        computeIntraCyclePredMask(TrialOps, TrialHasChkS ? FreshChk : Checker,
                                  BatchAA, /*PreserveExactOrder=*/false,
                                  PredMask);
        CyclePlan TrialPlan;
        if (!tryAssignTwoBundleTemplates(TrialOps, PredMask, Limits, TrialPlan,
                                         /*AllowTwoBundles=*/true,
                                         /*AllowMultiBranch=*/true))
          continue;

        // If template slot assignment reordered ops relative to pick order,
        // replay the exact emitted slot sequence through IA64MCChecker to
        // guarantee 100% DV equivalence with llvm-ias.
        bool Reorders =
            planReordersOps(TrialPlan, static_cast<unsigned>(TrialOps.size()));
        if (TrialHasChkS) {
          unsigned ChkCount = 0;
          for (const DAGNode *Op : TrialOps)
            if (Op->IsChkS)
              ++ChkCount;
          bool EmitsPreLabel = false;
          bool FrontLoaded =
              isFrontLoadedChkSPlan(TrialOps, TrialPlan, false, &EmitsPreLabel);
          if (!FrontLoaded &&
              (ChkCount > 1 ||
               !verifyPostChkSTailInSlotOrder(TrialOps, TrialPlan))) {
            CyclePlan FrontPlan;
            if (!tryAssignTwoBundleTemplates(TrialOps, PredMask, Limits,
                                             FrontPlan,
                                             /*AllowTwoBundles=*/true,
                                             /*AllowMultiBranch=*/true,
                                             /*RequireFrontLoadedChkS=*/true))
              continue;
            TrialPlan = FrontPlan;
            FrontLoaded = isFrontLoadedChkSPlan(TrialOps, TrialPlan, false,
                                                &EmitsPreLabel);
            Reorders = planReordersOps(TrialPlan,
                                       static_cast<unsigned>(TrialOps.size()));
          }
          if (EmitsPreLabel) {
            // Front-loaded chk.s emits `$Lchk_res:` before Bundle 0, which
            // resets predicate-mutex state in llvm-ias; verify the full cycle
            // from a fresh IA64MCChecker.
            if (!verifyPlanInEmittedSlotOrder(FreshChk, TrialOps, TrialPlan,
                                              TII))
              continue;
          } else if (Reorders && !verifyPlanInEmittedSlotOrder(
                                     CycleStartChecker, TrialOps, TrialPlan,
                                     TII)) {
            continue;
          }
        } else if (Reorders && !verifyPlanInEmittedSlotOrder(
                                   CycleStartChecker, TrialOps, TrialPlan,
                                   TII)) {
          continue;
        }

        // Commit Node to the current cycle!
        // If NodeStall extends CycleStall, update downstream ready cycles of
        // already-committed ops in CurOps to reflect the true issue cycle.
        if (NodeStall > CycleStall) {
          unsigned NewIssueCycle = CurCycle + NodeStall;
          for (const DAGNode *PrevN : CurOps) {
            DAGNode &MutPrev = DAG.Nodes[PrevN->Index];
            MutPrev.ScheduledCycle = NewIssueCycle;
            if (NewIssueCycle + MutPrev.Height > MaxInFlightFinish)
              MaxInFlightFinish = NewIssueCycle + MutPrev.Height;
            for (const DAGNode::Edge &E : MutPrev.Succs) {
              if (E.Latency == 0)
                continue;
              DAGNode &Succ = DAG.Nodes[E.Succ];
              if (Succ.Scheduled)
                continue;
              Succ.MinCycle = std::max(Succ.MinCycle, NewIssueCycle + 1U);
              Succ.LatencyReadyCycle =
                  std::max(Succ.LatencyReadyCycle, NewIssueCycle + E.Latency);
            }
          }
          CycleStall = NodeStall;
        }

        CurOps.push_back(&Node);
        CurPlan = TrialPlan;
        CurPlanReordered = Reorders;
        if (Node.Height > MaxPktHeight)
          MaxPktHeight = Node.Height;
        if (hasPositiveLatSucc(Node) && Node.Height > MaxPktInternalHeight)
          MaxPktInternalHeight = Node.Height;
        Checker.recordInstruction(Node.TempMC, TII);

        // Remove Idx from Ready and immediately release any 0-cycle successors
        // (e.g., cmp -> br, mov b -> br, multi-way br -> br, arg -> call, WAR)
        // into this cycle.
        auto RIt = llvm::find(Ready, Idx);
        assert(RIt != Ready.end());
        Ready.erase(RIt);
        releaseSuccessors(Idx, CurCycle + CycleStall);

        PickedAny = true;
        if (Node.IsChkS)
          CycleHasChkS = true;
        if (Node.MustCloseCycle || Node.IsUncondBranch || Node.MustBeSlot2) {
          CycleClosed = true;
        } else if (Node.IsRealBranch) {
          BranchesInCycle.push_back(&Node);
          if (BranchesInCycle.size() >= Limits.MaxB)
            CycleClosed = true;
        }
        break;
      }

      if (!PickedAny)
        break;
    }

    assert(!CurOps.empty() && "Scheduler must make progress every cycle");
    const bool PreLabelChkS =
        CycleHasChkS && emitsPreCycleChkResumeLabel(CurOps, CurPlan);
    if (PreLabelChkS) {
      IA64MCChecker FreshChk;
      FreshChk.setItanium1(STI.isItanium1());
      verifyPlanInEmittedSlotOrder(FreshChk, CurOps, CurPlan, TII, &Checker);
    } else if (CurPlanReordered) {
      verifyPlanInEmittedSlotOrder(CycleStartChecker, CurOps, CurPlan, TII,
                                   &Checker);
    }
    noteCyclesScheduled();
    if (CurOps.size() == 6)
      noteSixOpCycles();
    if (BranchesInCycle.size() >= 2)
      noteMultiWayBranchCycles();

    ScheduledCycle SC;
    SC.Plan = CurPlan;
    SC.Ops = CurOps;
    SC.IssueTime = CurCycle + CycleStall;
    EmittedCycles.push_back(std::move(SC));

    Checker.resetGroup();
    if (CycleHasChkS && !PreLabelChkS)
      Checker.clearPredRelations();
    CurCycle += CycleStall + 1;
  }
}

void IA64VLIWBundlerScheduler::balanceCyclesBeforeDP(
    const RegionDAG &DAG, SmallVectorImpl<ScheduledCycle> &Cycles,
    ArrayRef<PendingMeta> RegionMetas, const MachinePredicateGraph &MPG,
    const IA64MCChecker &RegionStartChecker, IA64MCChecker &RegionEndChecker,
    BatchAAResults *BatchAA) {
  if (Cycles.size() < 2)
    return;

  auto hasMetaBarrierBetween = [&](const ScheduledCycle &C0,
                                   const ScheduledCycle &C1) -> bool {
    if (RegionMetas.empty())
      return false;
    unsigned MinAll = std::numeric_limits<unsigned>::max();
    unsigned MaxAll = 0;
    for (const DAGNode *N : C0.Ops) {
      MinAll = std::min(MinAll, N->Index);
      MaxAll = std::max(MaxAll, N->Index);
    }
    for (const DAGNode *N : C1.Ops) {
      MinAll = std::min(MinAll, N->Index);
      MaxAll = std::max(MaxAll, N->Index);
    }
    for (const PendingMeta &PM : RegionMetas) {
      if (!PM.MI->isImplicitDef() && !PM.MI->isCFIInstruction())
        continue;
      if (PM.OrigRegionPos > MinAll && PM.OrigRegionPos <= MaxAll)
        return true;
    }
    return false;
  };

  auto cycleHasChkS = [](const ScheduledCycle &C) -> bool {
    for (const DAGNode *N : C.Ops)
      if (N->IsChkS)
        return true;
    return false;
  };

  auto cycleClosesEarly = [](const ScheduledCycle &C) -> bool {
    for (const DAGNode *N : C.Ops)
      if (N->IsRealBranch || N->MustCloseCycle || N->StopAfter)
        return true;
    return false;
  };

  auto isMovableOp = [](const DAGNode *N) -> bool {
    return !N->MustBeFirst && !N->MustBeLast && !N->MustCloseCycle &&
           !N->StopAfter && !N->StopBefore && !N->IsRealBranch &&
           !N->IsMemFence && !N->IsChkS && !N->IsFrameSetup &&
           !N->IsFrameDestroy && !N->HasRegMask && !N->TouchesAllPRs;
  };

  auto tryBuildCycle = [&](ArrayRef<const DAGNode *> Ops,
                           const IA64MCChecker &StartChk, CyclePlan &OutPlan,
                           IA64MCChecker &OutChk) -> bool {
    if (Ops.empty() || Ops.size() > MaxCycleOps)
      return false;
    bool HasChkS = false;
    // Validate multi-way branch packability if >= 2 branches coexist.
    SmallVector<const DAGNode *, 3> Brs;
    for (const DAGNode *N : Ops) {
      if (N->IsChkS)
        HasChkS = true;
      if (N->IsRealBranch) {
        for (const DAGNode *PrevBr : Brs)
          if (!areBranchesPackableTogether(*PrevBr, *N, MPG, StartChk,
                                           &Pattern2CoIssueCalls))
            return false;
        Brs.push_back(N);
      }
    }
    if (HasChkS) {
      for (const DAGNode *N : Ops)
        if (!N->IsChkS && !isLegalAfterFrontLoadedChkS(*N))
          return false;
    }
    IA64MCChecker BaseChk = StartChk;
    if (HasChkS)
      BaseChk.clearPredRelations();
    std::array<uint8_t, MaxCycleOps> PredMask;
    computeIntraCyclePredMask(Ops, BaseChk, BatchAA,
                              /*PreserveExactOrder=*/false, PredMask);
    if (!tryAssignTwoBundleTemplates(Ops, PredMask, Limits, OutPlan,
                                     /*AllowTwoBundles=*/true,
                                     /*AllowMultiBranch=*/true,
                                     /*RequireFrontLoadedChkS=*/HasChkS))
      return false;
    bool EmitsPreLabel = false;
    if (HasChkS && !isFrontLoadedChkSPlan(Ops, OutPlan, false, &EmitsPreLabel))
      return false;
    if (!verifyPlanInEmittedSlotOrder(BaseChk, Ops, OutPlan, TII, &OutChk))
      return false;
    OutChk.resetGroup();
    if (HasChkS && !EmitsPreLabel)
      OutChk.clearPredRelations();
    return true;
  };

  auto verifySuffix = [&](unsigned StartIdx, IA64MCChecker Chk) -> bool {
    for (unsigned I = StartIdx; I < Cycles.size(); ++I) {
      const bool HasChk = cycleHasChkS(Cycles[I]);
      const bool PreLabel =
          HasChk && emitsPreCycleChkResumeLabel(Cycles[I].Ops, Cycles[I].Plan,
                                                Cycles[I].StartsWithFusedBundle);
      if (PreLabel)
        Chk.clearPredRelations();
      if (!verifyPlanInEmittedSlotOrder(Chk, Cycles[I].Ops, Cycles[I].Plan,
                                        TII, &Chk))
        return false;
      Chk.resetGroup();
      if (HasChk && !PreLabel)
        Chk.clearPredRelations();
    }
    return true;
  };

  // Precompute reverse DAG edges (Preds[To] = {(From, Latency)}) so canPullUpOp
  // verifies predecessor latencies across ALL earlier cycles 0..K in O(deg).
  SmallVector<SmallVector<std::pair<unsigned, uint16_t>, 4>, 32> NodePreds(
      DAG.Nodes.size());
  for (unsigned U = 0, E = static_cast<unsigned>(DAG.Nodes.size()); U < E; ++U) {
    for (const DAGNode::Edge &Edge : DAG.Nodes[U].Succs)
      NodePreds[Edge.Succ].push_back({U, Edge.Latency});
  }

  SmallVector<unsigned, 32> NodeToCycle(DAG.Nodes.size(), 0);
  auto rebuildNodeToCycle = [&]() {
    for (unsigned C = 0; C < Cycles.size(); ++C)
      for (const DAGNode *N : Cycles[C].Ops)
        NodeToCycle[N->Index] = C;
  };

  auto canDeferOp = [&](unsigned K, unsigned OpPos) -> bool {
    const DAGNode *X = Cycles[K].Ops[OpPos];
    if (!isMovableOp(X))
      return false;
    const unsigned NextIssue = Cycles[K + 1].IssueTime;
    for (const DAGNode::Edge &E : X->Succs) {
      unsigned SuccCyc = NodeToCycle[E.Succ];
      if (SuccCyc == K)
        return false;
      if (SuccCyc == K + 1) {
        if (E.Latency > 0)
          return false;
      } else if (SuccCyc > K + 1 && E.Latency > 0) {
        if (Cycles[SuccCyc].IssueTime < NextIssue + E.Latency)
          return false;
      }
    }
    return true;
  };

  auto canPullUpOp = [&](unsigned K, unsigned OpPos) -> bool {
    if (cycleClosesEarly(Cycles[K]))
      return false;
    const DAGNode *Y = Cycles[K + 1].Ops[OpPos];
    if (!isMovableOp(Y))
      return false;
    const unsigned TargetIssue = Cycles[K].IssueTime;
    for (auto [PredIdx, Lat] : NodePreds[Y->Index]) {
      unsigned PredCyc = NodeToCycle[PredIdx];
      if (PredCyc == K + 1)
        return false; // Cannot jump above an intra-cycle predecessor in K+1.
      if (PredCyc == K) {
        if (Lat > 0)
          return false;
      } else if (PredCyc < K && Lat > 0) {
        if (Cycles[PredCyc].IssueTime + Lat > TargetIssue)
          return false; // Would stall Cycle K waiting on an earlier producer.
      }
    }
    return true;
  };

  auto isIndirectBrTargetFedInNextCycle = [&](const DAGNode *X,
                                              unsigned K) -> bool {
    if (!X->IsIndirectBrTargetMov)
      return false;
    for (const DAGNode::Edge &E : X->Succs) {
      if (E.IsDataDep && E.Latency == 0 && NodeToCycle[E.Succ] == K + 1 &&
          isIndirectBranchOrCall(*DAG.Nodes[E.Succ].MI))
        return true;
    }
    return false;
  };

  auto wouldCollapseIndirectBrTarget = [&](unsigned K) -> bool {
    for (const DAGNode *X : Cycles[K].Ops)
      if (isIndirectBrTargetFedInNextCycle(X, K))
        return true;
    return false;
  };

  // Run up to 2 sweeps so cascading 1-op eliminations converge cleanly in O(M).
  for (unsigned Pass = 0; Pass < 2; ++Pass) {
    bool PassChanged = false;
    rebuildNodeToCycle();
    IA64MCChecker RunningChk = RegionStartChecker;

    for (unsigned K = 0; K + 1 < Cycles.size();) {
      ScheduledCycle &C0 = Cycles[K];
      ScheduledCycle &C1 = Cycles[K + 1];

      auto advanceRunningChk = [&]() {
        const bool HasChk = cycleHasChkS(Cycles[K]);
        const bool PreLabel =
            HasChk && emitsPreCycleChkResumeLabel(
                          Cycles[K].Ops, Cycles[K].Plan,
                          Cycles[K].StartsWithFusedBundle);
        if (PreLabel)
          RunningChk.clearPredRelations();
        verifyPlanInEmittedSlotOrder(RunningChk, Cycles[K].Ops, Cycles[K].Plan,
                                     TII, &RunningChk);
        RunningChk.resetGroup();
        if (HasChk && !PreLabel)
          RunningChk.clearPredRelations();
        ++K;
      };

      if (C0.IsCarryOverBody || C1.IsCarryOverBody ||
          C0.StartsWithFusedBundle || C1.StartsWithFusedBundle ||
          hasMetaBarrierBetween(C0, C1)) {
        advanceRunningChk();
        continue;
      }

      const unsigned K0 = static_cast<unsigned>(C0.Ops.size());
      const unsigned K1 = static_cast<unsigned>(C1.Ops.size());
      const bool MergedHasChkS = cycleHasChkS(C0) || cycleHasChkS(C1);
      bool DidMove = false;

      // 0. Coalesce two adjacent cycles (K0 + K1 <= 6) into one single cycle
      //    with zero latency regression and <= OrigBdls bundles (including
      //    1+1/1+2/2+1 bundle-saving merges, 2+2 -> 4, 1+3 / 3+1 -> 4, 2+3 -> 5,
      //    3+3 -> 6, and front-loaded chk.s merges).
      if (!DidMove && K0 + K1 <= MaxCycleOps) {
        bool AllCanMerge = true;
        bool AnyPRWriterInC0 = false;
        bool AnyLiveOutLoadInC0 = false;
        const unsigned NextIssue = C1.IssueTime;
        for (const DAGNode *X : C0.Ops) {
          bool MovableNonR12Epi =
              X->IsFrameDestroy && !X->IsEarlyEpilogueRestore &&
              !X->MustBeFirst && !X->MustBeLast && !X->MustCloseCycle &&
              !X->StopAfter && !X->StopBefore && !X->IsRealBranch &&
              !X->IsMemFence && !X->HasRegMask && !X->TouchesAllPRs &&
              !X->MI->definesRegister(IA64::R12, &TRI);
          if (!isMovableOp(X) && !X->IsChkS && !MovableNonR12Epi) {
            AllCanMerge = false;
            break;
          }
          if (X->WritesAnyPR)
            AnyPRWriterInC0 = true;
          bool HasInRegionPosLatSucc = false;
          for (const DAGNode::Edge &E : X->Succs) {
            unsigned SuccCyc = NodeToCycle[E.Succ];
            if (SuccCyc == K)
              continue;
            if (SuccCyc == K + 1) {
              if (E.Latency > 0) {
                AllCanMerge = false;
                break;
              }
            } else if (SuccCyc > K + 1 && E.Latency > 0) {
              if (E.IsDataDep)
                HasInRegionPosLatSucc = true;
              if (Cycles[SuccCyc].IssueTime < NextIssue + E.Latency) {
                AllCanMerge = false;
                break;
              }
            }
          }
          if (X->MI->mayLoad() && !X->IsChkS && !HasInRegionPosLatSucc)
            AnyLiveOutLoadInC0 = true;
          if (!AllCanMerge)
            break;
        }
        if (AllCanMerge) {
          SmallVector<const DAGNode *, MaxCycleOps> MergedOps(C0.Ops.begin(),
                                                              C0.Ops.end());
          MergedOps.append(C1.Ops.begin(), C1.Ops.end());
          CyclePlan MergedPlan;
          IA64MCChecker AfterC1Chk;
          if (tryBuildCycle(MergedOps, RunningChk, MergedPlan, AfterC1Chk)) {
            unsigned OrigBdls = C0.Plan.NumBundles + C1.Plan.NumBundles;
            bool SavesBundle = MergedPlan.NumBundles < OrigBdls;
            bool Allow4Op =
                (EnableCrossBranchCoalesce4Op && cycleClosesEarly(C1)) ||
                (EnableCoalesce13Cycles && (K0 == 1 || K1 == 1)) ||
                (EnableCoalesce22Cycles && K0 == 2 && K1 == 2);
            unsigned MinMergeOps = Allow4Op ? 4U : 5U;
            bool SavesCycle = (MergedPlan.NumBundles == OrigBdls) &&
                              (K0 + K1 >= MinMergeOps) && !AnyLiveOutLoadInC0;
            // Preserve `mov b6` separation when C1 already sits in a multi-cycle
            // latency shadow behind C0 (hoisting is free in hardware cycles).
            bool BlockShadowB6Collapse =
                C1.IssueTime > C0.IssueTime + 1 &&
                wouldCollapseIndirectBrTarget(K);
            if (!BlockShadowB6Collapse && (SavesBundle || SavesCycle) &&
                (!(AnyPRWriterInC0 || MergedHasChkS) ||
                 verifySuffix(K + 2, AfterC1Chk))) {
              C1.Ops = std::move(MergedOps);
              C1.Plan = MergedPlan;
              Cycles.erase(Cycles.begin() + K);
              rebuildNodeToCycle();
              noteCycleBalanceMoves();
              PassChanged = true;
              DidMove = true;
              continue;
            }
          }
        }
      }

      // 0b. Pull all ops of C1 (including a branch/call/ret tail) up into C0
      //     when every op in C1 is already latency-ready at C0.IssueTime and
      //     the merged cycle saves a bundle or turns two cycles into one
      //     4..6-op cycle with zero latency regression.
      if (!DidMove && K0 + K1 <= MaxCycleOps && !cycleClosesEarly(C0)) {
        bool AllCanPull = true;
        bool AnyPRWriterInC1 = false;
        const unsigned TargetIssue = C0.IssueTime;
        for (const DAGNode *Y : C1.Ops) {
          if (Y->MustBeFirst || Y->StopBefore || Y->IsMemFence ||
              Y->IsFrameSetup || Y->TouchesAllPRs) {
            AllCanPull = false;
            break;
          }
          if (Y->WritesAnyPR)
            AnyPRWriterInC1 = true;
          for (auto [PredIdx, Lat] : NodePreds[Y->Index]) {
            unsigned PredCyc = NodeToCycle[PredIdx];
            if (PredCyc == K + 1)
              continue; // Moving together with its intra-cycle predecessor.
            if (PredCyc == K) {
              if (Lat > 0) {
                AllCanPull = false;
                break;
              }
            } else if (PredCyc < K && Lat > 0) {
              if (Cycles[PredCyc].IssueTime + Lat > TargetIssue) {
                AllCanPull = false;
                break;
              }
            }
          }
          if (!AllCanPull)
            break;
        }
        if (AllCanPull) {
          SmallVector<const DAGNode *, MaxCycleOps> MergedOps(C0.Ops.begin(),
                                                              C0.Ops.end());
          MergedOps.append(C1.Ops.begin(), C1.Ops.end());
          CyclePlan MergedPlan;
          IA64MCChecker AfterC0Chk;
          if (tryBuildCycle(MergedOps, RunningChk, MergedPlan, AfterC0Chk)) {
            unsigned OrigBdls = C0.Plan.NumBundles + C1.Plan.NumBundles;
            bool SavesBundle = MergedPlan.NumBundles < OrigBdls;
            bool Allow4Op =
                (EnableCrossBranchCoalesce4Op && cycleClosesEarly(C1)) ||
                (EnableCoalesce13Cycles && (K0 == 1 || K1 == 1)) ||
                (EnableCoalesce22Cycles && K0 == 2 && K1 == 2);
            unsigned MinMergeOps = Allow4Op ? 4U : 5U;
            bool SavesCycle = (MergedPlan.NumBundles == OrigBdls) &&
                              (K0 + K1 >= MinMergeOps);
            bool BlockShadowB6Collapse =
                C1.IssueTime > C0.IssueTime + 1 &&
                wouldCollapseIndirectBrTarget(K);
            if (!BlockShadowB6Collapse && (SavesBundle || SavesCycle) &&
                (!(AnyPRWriterInC1 || MergedHasChkS) ||
                 verifySuffix(K + 2, AfterC0Chk))) {
              C0.Ops = std::move(MergedOps);
              C0.Plan = MergedPlan;
              Cycles.erase(Cycles.begin() + K + 1);
              rebuildNodeToCycle();
              noteCycleBalanceMoves();
              PassChanged = true;
              DidMove = true;
              continue;
            }
          }
        }
      }

      if (MergedHasChkS) {
        advanceRunningChk();
        continue;
      }

      // 1. Eliminate a 1-op C0 completely by deferring its sole op into C1
      //    without increasing C1's bundle count (saves 1 bundle + 1 cycle).
      if (!DidMove && K0 == 1 && K1 < MaxCycleOps && canDeferOp(K, 0) &&
          !(isIndirectBrTargetFedInNextCycle(C0.Ops[0], K) &&
            C1.IssueTime > C0.IssueTime + 1)) {
        const DAGNode *X = C0.Ops[0];
        SmallVector<const DAGNode *, MaxCycleOps> NewOps1;
        NewOps1.push_back(X);
        NewOps1.append(C1.Ops.begin(), C1.Ops.end());
        CyclePlan NewPlan1;
        IA64MCChecker AfterC1Chk;
        if (tryBuildCycle(NewOps1, RunningChk, NewPlan1, AfterC1Chk) &&
            NewPlan1.NumBundles <= C1.Plan.NumBundles &&
            (!X->WritesAnyPR || verifySuffix(K + 2, AfterC1Chk))) {
          C1.Ops = std::move(NewOps1);
          C1.Plan = NewPlan1;
          Cycles.erase(Cycles.begin() + K);
          rebuildNodeToCycle();
          noteCycleBalanceMoves();
          PassChanged = true;
          DidMove = true;
          continue; // Re-inspect new Cycles[K] at same RunningChk!
        }
      }

      // 2. Eliminate a 1-op C1 completely by pulling its sole op up into C0
      //    without increasing C0's bundle count (saves 1 bundle + 1 cycle).
      if (!DidMove && K1 == 1 && K0 < MaxCycleOps && canPullUpOp(K, 0)) {
        const DAGNode *Y = C1.Ops[0];
        SmallVector<const DAGNode *, MaxCycleOps> NewOps0(C0.Ops.begin(),
                                                          C0.Ops.end());
        NewOps0.push_back(Y);
        CyclePlan NewPlan0;
        IA64MCChecker AfterC0Chk;
        if (tryBuildCycle(NewOps0, RunningChk, NewPlan0, AfterC0Chk) &&
            NewPlan0.NumBundles <= C0.Plan.NumBundles &&
            (!Y->WritesAnyPR || verifySuffix(K + 2, AfterC0Chk))) {
          C0.Ops = std::move(NewOps0);
          C0.Plan = NewPlan0;
          Cycles.erase(Cycles.begin() + K + 1);
          rebuildNodeToCycle();
          noteCycleBalanceMoves();
          PassChanged = true;
          DidMove = true;
          continue; // Re-inspect expanded Cycles[K] with new Cycles[K+1]!
        }
      }

      // 3. Shrink a 2-bundle C0 (2..4 ops) down to 1 bundle by deferring 1 op
      //    into C1 without growing C1's bundle count (saves 1 full bundle).
      if (!DidMove && C0.Plan.NumBundles == 2 && K0 >= 2 && K0 <= 4 &&
          K1 < MaxCycleOps) {
        for (unsigned I = 0; I < K0; ++I) {
          if (!canDeferOp(K, I) ||
              isIndirectBrTargetFedInNextCycle(C0.Ops[I], K))
            continue;
          const DAGNode *X = C0.Ops[I];
          SmallVector<const DAGNode *, MaxCycleOps> NewOps0;
          for (unsigned J = 0; J < K0; ++J)
            if (J != I)
              NewOps0.push_back(C0.Ops[J]);
          SmallVector<const DAGNode *, MaxCycleOps> NewOps1;
          NewOps1.push_back(X);
          NewOps1.append(C1.Ops.begin(), C1.Ops.end());
          CyclePlan NewPlan0, NewPlan1;
          IA64MCChecker AfterC0Chk, AfterC1Chk;
          if (tryBuildCycle(NewOps0, RunningChk, NewPlan0, AfterC0Chk) &&
              NewPlan0.NumBundles == 1 &&
              tryBuildCycle(NewOps1, AfterC0Chk, NewPlan1, AfterC1Chk) &&
              NewPlan1.NumBundles <= C1.Plan.NumBundles &&
              (!X->WritesAnyPR || verifySuffix(K + 2, AfterC1Chk))) {
            C0.Ops = std::move(NewOps0);
            C0.Plan = NewPlan0;
            C1.Ops = std::move(NewOps1);
            C1.Plan = NewPlan1;
            NodeToCycle[X->Index] = K + 1;
            noteCycleBalanceMoves();
            PassChanged = true;
            DidMove = true;
            break;
          }
        }
      }

      // 4. Shrink a 2-bundle C1 (2..4 ops) down to 1 bundle by pulling 1 op up
      //    into C0 without growing C0's bundle count (saves 1 full bundle).
      //    Try indirect-branch `mov b6` ops first to increase B-unit lead time.
      if (!DidMove && C1.Plan.NumBundles == 2 && K1 >= 2 && K1 <= 4 &&
          K0 < MaxCycleOps) {
        for (unsigned Phase = 0; Phase < 2 && !DidMove; ++Phase) {
          for (unsigned I = 0; I < K1; ++I) {
            if ((Phase == 0) != C1.Ops[I]->IsIndirectBrTargetMov)
              continue;
            if (!canPullUpOp(K, I))
              continue;
            const DAGNode *Y = C1.Ops[I];
            SmallVector<const DAGNode *, MaxCycleOps> NewOps0(C0.Ops.begin(),
                                                              C0.Ops.end());
            NewOps0.push_back(Y);
            SmallVector<const DAGNode *, MaxCycleOps> NewOps1;
            for (unsigned J = 0; J < K1; ++J)
              if (J != I)
                NewOps1.push_back(C1.Ops[J]);
            CyclePlan NewPlan0, NewPlan1;
            IA64MCChecker AfterC0Chk, AfterC1Chk;
            if (tryBuildCycle(NewOps0, RunningChk, NewPlan0, AfterC0Chk) &&
                NewPlan0.NumBundles <= C0.Plan.NumBundles &&
                tryBuildCycle(NewOps1, AfterC0Chk, NewPlan1, AfterC1Chk) &&
                NewPlan1.NumBundles == 1 &&
                (!Y->WritesAnyPR || verifySuffix(K + 2, AfterC1Chk))) {
              C0.Ops = std::move(NewOps0);
              C0.Plan = NewPlan0;
              C1.Ops = std::move(NewOps1);
              C1.Plan = NewPlan1;
              NodeToCycle[Y->Index] = K;
              noteCycleBalanceMoves();
              PassChanged = true;
              DidMove = true;
              break;
            }
          }
        }
      }

      // 4b. Shrink a 2-bundle C0 (4..5 ops) + 1-op C1 down to 2 full/compact
      //     1-bundle cycles (e.g. 5+1 -> 3+3, 4+1 -> 2+3) by deferring 2
      //     independent movable ops with zero latency slip (saves 1 bundle).
      if (!DidMove && C0.Plan.NumBundles == 2 && C1.Plan.NumBundles == 1 &&
          (K0 == 4 || K0 == 5) && K1 == 1) {
        for (unsigned I = 0; I < K0 && !DidMove; ++I) {
          if (!canDeferOp(K, I) ||
              isIndirectBrTargetFedInNextCycle(C0.Ops[I], K))
            continue;
          for (unsigned J = I + 1; J < K0; ++J) {
            if (!canDeferOp(K, J) ||
                isIndirectBrTargetFedInNextCycle(C0.Ops[J], K))
              continue;
            const DAGNode *XI = C0.Ops[I];
            const DAGNode *XJ = C0.Ops[J];
            SmallVector<const DAGNode *, MaxCycleOps> NewOps0;
            for (unsigned P = 0; P < K0; ++P)
              if (P != I && P != J)
                NewOps0.push_back(C0.Ops[P]);
            SmallVector<const DAGNode *, MaxCycleOps> NewOps1;
            NewOps1.push_back(XI);
            NewOps1.push_back(XJ);
            NewOps1.append(C1.Ops.begin(), C1.Ops.end());
            CyclePlan NewPlan0, NewPlan1;
            IA64MCChecker AfterC0Chk, AfterC1Chk;
            if (tryBuildCycle(NewOps0, RunningChk, NewPlan0, AfterC0Chk) &&
                NewPlan0.NumBundles == 1 &&
                tryBuildCycle(NewOps1, AfterC0Chk, NewPlan1, AfterC1Chk) &&
                NewPlan1.NumBundles == 1 &&
                ((!XI->WritesAnyPR && !XJ->WritesAnyPR) ||
                 verifySuffix(K + 2, AfterC1Chk))) {
              C0.Ops = std::move(NewOps0);
              C0.Plan = NewPlan0;
              C1.Ops = std::move(NewOps1);
              C1.Plan = NewPlan1;
              NodeToCycle[XI->Index] = K + 1;
              NodeToCycle[XJ->Index] = K + 1;
              noteCycleBalanceMoves();
              PassChanged = true;
              DidMove = true;
              break;
            }
          }
        }
      }

      // 4c. Mirror of 4b: shrink 1-op C0 + 2-bundle C1 (4..5 ops) down to
      //     two 1-bundle cycles (e.g. 1+5 -> 3+3, 1+4 -> 3+2) by pulling 2
      //     independent movable ops up into C0 (saves 1 full bundle).
      if (!DidMove && C0.Plan.NumBundles == 1 && C1.Plan.NumBundles == 2 &&
          K0 == 1 && (K1 == 4 || K1 == 5)) {
        for (unsigned I = 0; I < K1 && !DidMove; ++I) {
          if (!canPullUpOp(K, I))
            continue;
          for (unsigned J = I + 1; J < K1; ++J) {
            if (!canPullUpOp(K, J))
              continue;
            const DAGNode *YI = C1.Ops[I];
            const DAGNode *YJ = C1.Ops[J];
            SmallVector<const DAGNode *, MaxCycleOps> NewOps0(C0.Ops.begin(),
                                                              C0.Ops.end());
            NewOps0.push_back(YI);
            NewOps0.push_back(YJ);
            SmallVector<const DAGNode *, MaxCycleOps> NewOps1;
            for (unsigned P = 0; P < K1; ++P)
              if (P != I && P != J)
                NewOps1.push_back(C1.Ops[P]);
            CyclePlan NewPlan0, NewPlan1;
            IA64MCChecker AfterC0Chk, AfterC1Chk;
            if (tryBuildCycle(NewOps0, RunningChk, NewPlan0, AfterC0Chk) &&
                NewPlan0.NumBundles == 1 &&
                tryBuildCycle(NewOps1, AfterC0Chk, NewPlan1, AfterC1Chk) &&
                NewPlan1.NumBundles == 1 &&
                ((!YI->WritesAnyPR && !YJ->WritesAnyPR) ||
                 verifySuffix(K + 2, AfterC1Chk))) {
              C0.Ops = std::move(NewOps0);
              C0.Plan = NewPlan0;
              C1.Ops = std::move(NewOps1);
              C1.Plan = NewPlan1;
              NodeToCycle[YI->Index] = K;
              NodeToCycle[YJ->Index] = K;
              noteCycleBalanceMoves();
              PassChanged = true;
              DidMove = true;
              break;
            }
          }
        }
      }

      // 5. Unlock 0-NOP `.m;mi` fusion on (2-op C0) + (1-op M-only C1):
      //    deferring 1 I/A op from C0 into C1 turns `[M/A, I/A] + [M]` (2 bdl,
      //    unbridgeable via `.mi;i`) into `[M/A] + [M, I/A]` -> 1 `.m;mi` bdl!
      if (!DidMove && C0.Plan.NumBundles == 1 && C1.Plan.NumBundles == 1 &&
          K0 == 2 && K1 == 1 && C1.Ops[0]->Unit == IA64::UnitM &&
          !C1.Ops[0]->MustBeFirst && !C1.Ops[0]->MustCloseCycle &&
          !C1.Ops[0]->MustBeSlot2 && !C1.Ops[0]->IsRealBranch) {
        for (unsigned I = 0; I < 2; ++I) {
          const DAGNode *X = C0.Ops[I];
          const DAGNode *Keep = C0.Ops[1 - I];
          if (!IA64::unitFitsSlot(X->Unit, IA64::UnitI) ||
              !IA64::unitFitsSlot(Keep->Unit, IA64::UnitM) ||
              Keep->IsRealBranch || Keep->MustCloseCycle ||
              Keep->MustBeSlot2 || Keep->Unit == IA64::UnitX)
            continue;
          if (!canDeferOp(K, I))
            continue;
          // Ensure X has no 0-cycle ordering edge or PR-ordering constraint
          // forcing X before UnitM C1.Ops[0] (which prevents [M, I/A] `.m;mi`).
          if ((X->WritesAnyPR && C1.Ops[0]->QPIdx != 0) ||
              (C1.Ops[0]->WritesAnyPR && X->QPIdx != 0))
            continue;
          bool HasZeroEdgeToC1 = false;
          for (const DAGNode::Edge &E : X->Succs) {
            if (E.Succ == C1.Ops[0]->Index) {
              HasZeroEdgeToC1 = true;
              break;
            }
          }
          if (HasZeroEdgeToC1)
            continue;
          SmallVector<const DAGNode *, MaxCycleOps> NewOps0 = {Keep};
          SmallVector<const DAGNode *, MaxCycleOps> NewOps1 = {X, C1.Ops[0]};
          CyclePlan NewPlan0, NewPlan1;
          IA64MCChecker AfterC0Chk, AfterC1Chk;
          if (tryBuildCycle(NewOps0, RunningChk, NewPlan0, AfterC0Chk) &&
              NewPlan0.NumBundles == 1 &&
              tryBuildCycle(NewOps1, AfterC0Chk, NewPlan1, AfterC1Chk) &&
              NewPlan1.NumBundles == 1 && NewPlan1.SlotOpIdx[0][0] == 1 &&
              (!X->WritesAnyPR || verifySuffix(K + 2, AfterC1Chk))) {
            C0.Ops = std::move(NewOps0);
            C0.Plan = NewPlan0;
            C1.Ops = std::move(NewOps1);
            C1.Plan = NewPlan1;
            NodeToCycle[X->Index] = K + 1;
            noteCycleBalanceMoves();
            PassChanged = true;
            DidMove = true;
            break;
          }
        }
      }

      advanceRunningChk();
    }

    if (!PassChanged)
      break;
  }

  // Keep RegionEndChecker exact in case balancing collapsed Cycles down to 1.
  IA64MCChecker FinalChk = RegionStartChecker;
  for (const ScheduledCycle &C : Cycles) {
    const bool HasChk = cycleHasChkS(C);
    const bool PreLabel =
        HasChk &&
        emitsPreCycleChkResumeLabel(C.Ops, C.Plan, C.StartsWithFusedBundle);
    if (PreLabel)
      FinalChk.clearPredRelations();
    verifyPlanInEmittedSlotOrder(FinalChk, C.Ops, C.Plan, TII, &FinalChk);
    FinalChk.resetGroup();
    if (HasChk && !PreLabel)
      FinalChk.clearPredRelations();
  }
  RegionEndChecker = std::move(FinalChk);
}

void IA64VLIWBundlerScheduler::fuseMidBundleStops(
    SmallVectorImpl<ScheduledCycle> &Cycles, ArrayRef<PendingMeta> RegionMetas,
    bool PreserveOrder, const IA64MCChecker &RegionStartChecker,
    IA64MCChecker &RegionEndChecker, BatchAAResults *BatchAA) {
  const unsigned NumCycles = static_cast<unsigned>(Cycles.size());
  if (NumCycles < 2)
    return;

  enum class BridgeMode : uint8_t {
    Clean = 0,  // Ended cleanly on a 16-byte bundle boundary (`;;`)
    TailM = 1,  // 1 M/A op carried into Slot 0 of `.m;mi` (0x0A/0x0B)
    TailMI = 2, // 2 [M/A, I/A] or 1 [nop.m, I] op carried into `.mi;i` (0x02/0x03)
    NumModes = 3
  };
  constexpr unsigned NumModes = static_cast<unsigned>(BridgeMode::NumModes);

  struct FusionCost {
    unsigned Bundles = 0;
    unsigned Nops = 0;
    unsigned PartialBundles = 0;
    unsigned MidStops = 0;

    bool operator<(const FusionCost &RHS) const {
      if (Bundles != RHS.Bundles)
        return Bundles < RHS.Bundles;
      if (Nops != RHS.Nops)
        return Nops < RHS.Nops;
      if (PartialBundles != RHS.PartialBundles)
        return PartialBundles < RHS.PartialBundles;
      return MidStops < RHS.MidStops;
    }

    FusionCost operator+(const FusionCost &RHS) const {
      return {Bundles + RHS.Bundles, Nops + RHS.Nops,
              PartialBundles + RHS.PartialBundles, MidStops + RHS.MidStops};
    }
  };

  struct CarriedTail {
    uint8_t BaseMidT = 0;
    const DAGNode *PreSlots[2] = {nullptr, nullptr};
  };

  struct StepPlan {
    CyclePlan Plan;
    bool StartsWithFusedBundle = false;
    const DAGNode *FusedPreSlots[2] = {nullptr, nullptr};
    CarriedTail OutTail;
  };

  struct DPState {
    bool Reachable = false;
    FusionCost Cost;
    uint8_t PrevMode = 0;
    StepPlan Step;
  };

  auto addBundleCost = [](FusionCost &C, unsigned RealOps, unsigned MaxSlots,
                          bool IsMidStop) {
    C.Bundles += 1;
    unsigned Nops = (MaxSlots > RealOps) ? (MaxSlots - RealOps) : 0U;
    C.Nops += Nops;
    if (Nops > 0)
      C.PartialBundles += 1;
    if (IsMidStop)
      C.MidStops += 1;
  };

  auto computePlanCost = [&](const CyclePlan &Plan,
                             bool StartsWithFused,
                             const DAGNode *const FusedPre[2]) -> FusionCost {
    FusionCost C;
    for (unsigned B = 0; B < Plan.NumBundles; ++B) {
      const IA64::TemplateInfo &TI = IA64::getTemplateInfo(Plan.Templates[B]);
      unsigned RealOps = 0;
      for (unsigned S = 0; S < Plan.NumSlots[B]; ++S) {
        if (B == 0 && StartsWithFused && TI.MidStopSlot >= 0 &&
            static_cast<int>(S) <= TI.MidStopSlot) {
          if (FusedPre[S] != nullptr)
            ++RealOps;
        } else if (Plan.SlotOpIdx[B][S] >= 0) {
          ++RealOps;
        }
      }
      addBundleCost(C, RealOps, Plan.NumSlots[B], TI.MidStopSlot >= 0);
    }
    return C;
  };

  auto hasMetaBarrierBetween = [&](const ScheduledCycle &C0,
                                   const ScheduledCycle &C1) -> bool {
    if (RegionMetas.empty())
      return false;
    unsigned MinAll = std::numeric_limits<unsigned>::max();
    unsigned MaxAll = 0;
    for (const DAGNode *N : C0.Ops) {
      MinAll = std::min(MinAll, N->Index);
      MaxAll = std::max(MaxAll, N->Index);
    }
    for (const DAGNode *N : C1.Ops) {
      MinAll = std::min(MinAll, N->Index);
      MaxAll = std::max(MaxAll, N->Index);
    }
    for (const PendingMeta &PM : RegionMetas) {
      if (!PM.MI->isImplicitDef() && !PM.MI->isCFIInstruction())
        continue;
      if (PM.OrigRegionPos > MinAll && PM.OrigRegionPos <= MaxAll)
        return true;
    }
    return false;
  };

  auto cycleHasChkS = [](const ScheduledCycle &C) -> bool {
    for (const DAGNode *N : C.Ops)
      if (N->IsChkS)
        return true;
    return false;
  };

  auto isTailEligible = [](const DAGNode *N) -> bool {
    return !N->IsRealBranch && !N->MustCloseCycle && !N->MustBeSlot2 &&
           N->Unit != IA64::UnitX;
  };

  auto isPeelableOp = [](const DAGNode *N) -> bool {
    // STRICT SAFETY: Never fuse PlaceFirst (alloc/flushrs/loadrs),
    // PlaceLast/StopAfter/memfence, PlaceSlot2, branches, or X-unit into
    // post-stop slots 1..2 of a mid-stop bundle.
    return !N->MustBeFirst && !N->MustCloseCycle && !N->MustBeSlot2 &&
           !N->IsRealBranch && N->Unit != IA64::UnitX;
  };

  auto replayNode = [&](const DAGNode *N, IA64MCChecker &Chk) -> bool {
    SmallVector<std::string, 2> Diags;
    if (Chk.hasInstructionsInGroup()) {
      if (Chk.requiresStopAfterPrev())
        return false;
      Diags.clear();
      if (Chk.checkInstruction(N->TempMC, TII, Diags))
        return false;
    }
    Chk.recordInstruction(N->TempMC, TII);
    return true;
  };

  auto replayBundleSlots = [&](const CyclePlan &Plan, unsigned B,
                               unsigned SlotBegin, ArrayRef<const DAGNode *> Ops,
                               IA64MCChecker &Chk) -> bool {
    for (unsigned S = SlotBegin; S < Plan.NumSlots[B]; ++S) {
      int8_t Idx = Plan.SlotOpIdx[B][S];
      if (Idx >= 0 && !replayNode(Ops[Idx], Chk))
        return false;
    }
    return true;
  };

  auto isSuffixMask = [](uint8_t TailMask, unsigned CK,
                         const std::array<uint8_t, MaxCycleOps> &PredMask) {
    for (unsigned I = 0; I < CK; ++I) {
      if ((TailMask & (1U << I)) == 0 && (PredMask[I] & TailMask) != 0)
        return false;
    }
    return true;
  };

  std::vector<std::array<DPState, NumModes>> DP(NumCycles + 1);
  DP[0][static_cast<unsigned>(BridgeMode::Clean)].Reachable = true;

  // Keep only 6 rolling IA64MCChecker instances total (O(1) space).
  std::array<IA64MCChecker, NumModes> CurCheckers;
  std::array<IA64MCChecker, NumModes> NextCheckers;
  CurCheckers[static_cast<unsigned>(BridgeMode::Clean)] = RegionStartChecker;

  // Track the final cycle containing any FrameSetup op so mid-bundle stop
  // fusion never bridges across the SCRA `.prologue` -> `.body` boundary (which
  // must open on a clean 16-byte bundle boundary before any `.restore sp`).
  int LastFrameSetupCycle = -1;
  for (unsigned K = 0; K < NumCycles; ++K) {
    for (const DAGNode *N : Cycles[K].Ops) {
      if (N->IsFrameSetup) {
        LastFrameSetupCycle = static_cast<int>(K);
        break;
      }
    }
  }

  for (unsigned K = 0; K < NumCycles; ++K) {
    const ScheduledCycle &CK = Cycles[K];
    const unsigned NumOps = static_cast<unsigned>(CK.Ops.size());
    const bool HasChkS = cycleHasChkS(CK);

    bool CanBridgeOut = (K + 1 < NumCycles) && !CK.IsCarryOverBody &&
                        static_cast<int>(K) != LastFrameSetupCycle &&
                        !HasChkS && !cycleHasChkS(Cycles[K + 1]) &&
                        !hasMetaBarrierBetween(CK, Cycles[K + 1]);
    if (CanBridgeOut) {
      for (const DAGNode *N : CK.Ops) {
        if (N->IsRealBranch || N->MustCloseCycle || N->StopAfter) {
          CanBridgeOut = false;
          break;
        }
      }
    }

    auto relax = [&](BridgeMode OutMode, const FusionCost &CandCost,
                     unsigned InM, const StepPlan &Step,
                     const IA64MCChecker &PostChk) {
      unsigned OutM = static_cast<unsigned>(OutMode);
      DPState &Dst = DP[K + 1][OutM];
      if (!Dst.Reachable || CandCost < Dst.Cost) {
        Dst.Reachable = true;
        Dst.Cost = CandCost;
        Dst.PrevMode = static_cast<uint8_t>(InM);
        Dst.Step = Step;
        NextCheckers[OutM] = PostChk;
      }
    };

    for (unsigned InM = 0; InM < NumModes; ++InM) {
      const DPState &Src = DP[K][InM];
      if (!Src.Reachable)
        continue;

      const IA64MCChecker &BaseChk = CurCheckers[InM];

      if (InM == static_cast<unsigned>(BridgeMode::Clean)) {
        // Transition 1: Clean -> Clean (keep existing optimal CyclePlan).
        {
          IA64MCChecker PostChk = BaseChk;
          const bool PreLabel =
              HasChkS && emitsPreCycleChkResumeLabel(CK.Ops, CK.Plan);
          if (PreLabel)
            PostChk.clearPredRelations();
          bool OK = true;
          for (unsigned B = 0; B < CK.Plan.NumBundles && OK; ++B)
            OK = replayBundleSlots(CK.Plan, B, 0, CK.Ops, PostChk);
          if (OK) {
            PostChk.resetGroup();
            if (HasChkS && !PreLabel)
              PostChk.clearPredRelations();
            StepPlan SP;
            SP.Plan = CK.Plan;
            const DAGNode *NoPre[2] = {nullptr, nullptr};
            FusionCost Delta = computePlanCost(SP.Plan, false, NoPre);
            relax(BridgeMode::Clean, Src.Cost + Delta, InM, SP, PostChk);
          }
        }

        // Transition 2: Clean -> TailM / TailMI (carry 1 or 2 suffix ops out).
        if (CanBridgeOut && NumOps >= 1 && NumOps <= 5) {
          std::array<uint8_t, MaxCycleOps> PredMaskK;
          computeIntraCyclePredMask(CK.Ops, BaseChk, BatchAA, PreserveOrder,
                                    PredMaskK);

          auto tryEmitCleanToTail = [&](BridgeMode OutMode, uint8_t BaseMidT,
                                        uint8_t TailMask, int8_t PreIdx0,
                                        int8_t PreIdx1) {
            if (!isSuffixMask(TailMask, NumOps, PredMaskK))
              return;
            SmallVector<const DAGNode *, MaxCycleOps> PrefixOps;
            SmallVector<unsigned, MaxCycleOps> PrefixOrig;
            for (unsigned I = 0; I < NumOps; ++I) {
              if ((TailMask & (1U << I)) == 0) {
                PrefixOps.push_back(CK.Ops[I]);
                PrefixOrig.push_back(I);
              }
            }
            if (PrefixOps.size() > 3)
              return;
            // PreIdx1 always lands in Slot 1 of `.mi;i`, so MustBeFirst is
            // never legal there; PreIdx0 lands in Slot 0 only when PrefixOps
            // is empty.
            if (PreIdx1 >= 0 && CK.Ops[PreIdx1]->MustBeFirst)
              return;
            if (!PrefixOps.empty() && PreIdx0 >= 0 &&
                CK.Ops[PreIdx0]->MustBeFirst)
              return;

            StepPlan SP;
            SP.OutTail.BaseMidT = BaseMidT;
            SP.OutTail.PreSlots[0] = (PreIdx0 >= 0) ? CK.Ops[PreIdx0] : nullptr;
            SP.OutTail.PreSlots[1] = (PreIdx1 >= 0) ? CK.Ops[PreIdx1] : nullptr;

            IA64MCChecker PostChk = BaseChk;
            FusionCost Delta;

            if (PrefixOps.empty()) {
              SP.Plan.NumBundles = 0;
              // Single-bundle dispersal check for pre-stop tail alone.
              CyclePlan DispPlan;
              DispPlan.NumBundles = 1;
              DispPlan.Templates[0] = BaseMidT;
              DispPlan.NumSlots[0] = 3;
              DispPlan.SlotOpIdx[0][0] = PreIdx0;
              DispPlan.SlotOpIdx[0][1] = PreIdx1;
              DispPlan.SlotOpIdx[0][2] = -1;
              if (!fitsCycleDispersal(CK.Ops, DispPlan, Limits))
                return;
            } else {
              std::array<uint8_t, MaxCycleOps> PrefMask;
              PrefMask.fill(0);
              for (unsigned PI = 0; PI < PrefixOps.size(); ++PI)
                for (unsigned PJ = 0; PJ < PrefixOps.size(); ++PJ)
                  if (PJ != PI &&
                      (PredMaskK[PrefixOrig[PI]] & (1U << PrefixOrig[PJ])))
                    PrefMask[PI] |= static_cast<uint8_t>(1U << PJ);

              CyclePlan PrefPlan;
              if (!tryAssignTwoBundleTemplates(PrefixOps, PrefMask, Limits,
                                               PrefPlan,
                                               /*AllowTwoBundles=*/false,
                                               /*AllowMultiBranch=*/false))
                return;
              assert(PrefPlan.NumBundles == 1);

              // Remap prefix slot indices into CK.Ops and clear EndStop.
              SP.Plan.NumBundles = 1;
              SP.Plan.Templates[0] =
                  static_cast<uint8_t>(PrefPlan.Templates[0] & 0xFE);
              SP.Plan.NumSlots[0] = PrefPlan.NumSlots[0];
              for (unsigned S = 0; S < 3; ++S) {
                int8_t PIdx = PrefPlan.SlotOpIdx[0][S];
                SP.Plan.SlotOpIdx[0][S] =
                    (PIdx >= 0) ? static_cast<int8_t>(PrefixOrig[PIdx]) : -1;
              }

              // Verify combined 2-bundle dispersal [Prefix, OutBridge(pre-stop)].
              CyclePlan DispPlan = SP.Plan;
              DispPlan.NumBundles = 2;
              DispPlan.Templates[1] = BaseMidT;
              DispPlan.NumSlots[1] = 3;
              DispPlan.SlotOpIdx[1][0] = PreIdx0;
              DispPlan.SlotOpIdx[1][1] = PreIdx1;
              DispPlan.SlotOpIdx[1][2] = -1;
              if (!fitsCycleDispersal(CK.Ops, DispPlan, Limits))
                return;

              if (!replayBundleSlots(SP.Plan, 0, 0, CK.Ops, PostChk))
                return;
              const DAGNode *NoPre[2] = {nullptr, nullptr};
              Delta = computePlanCost(SP.Plan, false, NoPre);
            }

            if (PreIdx0 >= 0 && !replayNode(CK.Ops[PreIdx0], PostChk))
              return;
            if (PreIdx1 >= 0 && !replayNode(CK.Ops[PreIdx1], PostChk))
              return;
            PostChk.resetGroup();
            relax(OutMode, Src.Cost + Delta, InM, SP, PostChk);
          };

          // 2a. OutMode = TailM (.m;mi, 1 M/A op in Slot 0).
          if (NumOps <= 4) {
            for (unsigned I = 0; I < NumOps; ++I) {
              if (!isTailEligible(CK.Ops[I]) ||
                  !IA64::unitFitsSlot(CK.Ops[I]->Unit, IA64::UnitM))
                continue;
              tryEmitCleanToTail(BridgeMode::TailM, 0x0A,
                                 static_cast<uint8_t>(1U << I),
                                 static_cast<int8_t>(I), -1);
            }
          }

          // 2b. OutMode = TailMI (.mi;i, gated on !Limits.AvoidEvenMII).
          if (!Limits.AvoidEvenMII) {
            // 2-op tail [M/A, I/A] in Slots 0..1.
            if (NumOps >= 2) {
              for (unsigned I = 0; I < NumOps; ++I) {
                if (!isTailEligible(CK.Ops[I]) ||
                    !IA64::unitFitsSlot(CK.Ops[I]->Unit, IA64::UnitM))
                  continue;
                for (unsigned J = 0; J < NumOps; ++J) {
                  if (J == I || !isTailEligible(CK.Ops[J]) ||
                      !IA64::unitFitsSlot(CK.Ops[J]->Unit, IA64::UnitI))
                    continue;
                  if (PredMaskK[I] & (1U << J))
                    continue; // J must precede I -> cannot put I before J.
                  tryEmitCleanToTail(
                      BridgeMode::TailMI, 0x02,
                      static_cast<uint8_t>((1U << I) | (1U << J)),
                      static_cast<int8_t>(I), static_cast<int8_t>(J));
                }
              }
            }
            // 1-op true UnitI tail [nop.m, I] in Slot 1.
            if (NumOps <= 4) {
              for (unsigned I = 0; I < NumOps; ++I) {
                if (!isTailEligible(CK.Ops[I]) ||
                    CK.Ops[I]->Unit != IA64::UnitI)
                  continue;
                tryEmitCleanToTail(BridgeMode::TailMI, 0x02,
                                   static_cast<uint8_t>(1U << I), -1,
                                   static_cast<int8_t>(I));
              }
            }
          }
        }
        continue;
      }

      // Incoming bridge (TailM or TailMI): cannot bridge into a chk.s cycle.
      if (HasChkS || NumOps == 0)
        continue;

      const CarriedTail &InTail = Src.Step.OutTail;
      std::array<uint8_t, MaxCycleOps> PredMaskK;
      computeIntraCyclePredMask(CK.Ops, BaseChk, BatchAA, PreserveOrder,
                                PredMaskK);

      struct PeelOption {
        int8_t Slot1Idx = -1;
        int8_t Slot2Idx = -1;
        uint8_t PeeledMask = 0;
      };
      SmallVector<PeelOption, 20> PeelOptions;

      if (InTail.BaseMidT == 0x0A) {
        // .m;mi: peel 2 ops (Slot 1 = M/A, Slot 2 = I/A), or 1 op.
        for (unsigned I = 0; I < NumOps; ++I) {
          if (PredMaskK[I] != 0 || !isPeelableOp(CK.Ops[I]) ||
              !IA64::unitFitsSlot(CK.Ops[I]->Unit, IA64::UnitM))
            continue;
          uint8_t MaskI = static_cast<uint8_t>(1U << I);
          for (unsigned J = 0; J < NumOps; ++J) {
            if (J == I)
              continue;
            if ((PredMaskK[J] & ~MaskI) != 0 || !isPeelableOp(CK.Ops[J]) ||
                !IA64::unitFitsSlot(CK.Ops[J]->Unit, IA64::UnitI))
              continue;
            PeelOptions.push_back(
                {static_cast<int8_t>(I), static_cast<int8_t>(J),
                 static_cast<uint8_t>(MaskI | (1U << J))});
          }
        }
        for (unsigned I = 0; I < NumOps; ++I) {
          if (PredMaskK[I] != 0 || !isPeelableOp(CK.Ops[I]))
            continue;
          uint8_t MaskI = static_cast<uint8_t>(1U << I);
          if (IA64::unitFitsSlot(CK.Ops[I]->Unit, IA64::UnitM))
            PeelOptions.push_back({static_cast<int8_t>(I), -1, MaskI});
          else if (IA64::unitFitsSlot(CK.Ops[I]->Unit, IA64::UnitI))
            PeelOptions.push_back({-1, static_cast<int8_t>(I), MaskI});
        }
      } else {
        // .mi;i: peel 1 op into Slot 2 (I/A).
        for (unsigned I = 0; I < NumOps; ++I) {
          if (PredMaskK[I] != 0 || !isPeelableOp(CK.Ops[I]) ||
              !IA64::unitFitsSlot(CK.Ops[I]->Unit, IA64::UnitI))
            continue;
          PeelOptions.push_back(
              {-1, static_cast<int8_t>(I), static_cast<uint8_t>(1U << I)});
        }
      }

      for (const PeelOption &PO : PeelOptions) {
        SmallVector<const DAGNode *, MaxCycleOps> RemOps;
        SmallVector<unsigned, MaxCycleOps> RemOrig;
        for (unsigned I = 0; I < NumOps; ++I) {
          if ((PO.PeeledMask & (1U << I)) == 0) {
            RemOps.push_back(CK.Ops[I]);
            RemOrig.push_back(I);
          }
        }

        // Transition 3: (TailM | TailMI) -> Clean.
        if (RemOps.empty()) {
          StepPlan SP;
          SP.StartsWithFusedBundle = true;
          SP.FusedPreSlots[0] = InTail.PreSlots[0];
          SP.FusedPreSlots[1] = InTail.PreSlots[1];
          SP.Plan.NumBundles = 1;
          SP.Plan.Templates[0] = static_cast<uint8_t>(InTail.BaseMidT | 1U);
          SP.Plan.NumSlots[0] = 3;
          SP.Plan.SlotOpIdx[0][0] = -1;
          SP.Plan.SlotOpIdx[0][1] = PO.Slot1Idx;
          SP.Plan.SlotOpIdx[0][2] = PO.Slot2Idx;
          if (fitsCycleDispersal(CK.Ops, SP.Plan, Limits,
                                 /*Bundle0PostMidStop=*/true)) {
            IA64MCChecker PostChk = BaseChk;
            unsigned PostStart =
                static_cast<unsigned>(
                    IA64::getTemplateInfo(InTail.BaseMidT).MidStopSlot + 1);
            if (replayBundleSlots(SP.Plan, 0, PostStart, CK.Ops, PostChk)) {
              PostChk.resetGroup();
              FusionCost Delta =
                  computePlanCost(SP.Plan, true, SP.FusedPreSlots);
              relax(BridgeMode::Clean, Src.Cost + Delta, InM, SP, PostChk);
            }
          }
        } else if (RemOps.size() <= 3) {
          std::array<uint8_t, MaxCycleOps> RemMask;
          RemMask.fill(0);
          for (unsigned RI = 0; RI < RemOps.size(); ++RI)
            for (unsigned RJ = 0; RJ < RemOps.size(); ++RJ)
              if (RJ != RI && (PredMaskK[RemOrig[RI]] & (1U << RemOrig[RJ])))
                RemMask[RI] |= static_cast<uint8_t>(1U << RJ);

          CyclePlan RemPlan;
          if (tryAssignTwoBundleTemplates(RemOps, RemMask, Limits, RemPlan,
                                          /*AllowTwoBundles=*/false,
                                          /*AllowMultiBranch=*/!PreserveOrder)) {
            StepPlan SP;
            SP.StartsWithFusedBundle = true;
            SP.FusedPreSlots[0] = InTail.PreSlots[0];
            SP.FusedPreSlots[1] = InTail.PreSlots[1];
            SP.Plan.NumBundles = 2;
            SP.Plan.Templates[0] = InTail.BaseMidT; // No EndStop; continues.
            SP.Plan.Templates[1] = RemPlan.Templates[0];
            SP.Plan.NumSlots[0] = 3;
            SP.Plan.NumSlots[1] = RemPlan.NumSlots[0];
            SP.Plan.SlotOpIdx[0][0] = -1;
            SP.Plan.SlotOpIdx[0][1] = PO.Slot1Idx;
            SP.Plan.SlotOpIdx[0][2] = PO.Slot2Idx;
            for (unsigned S = 0; S < 3; ++S) {
              int8_t RIdx = RemPlan.SlotOpIdx[0][S];
              SP.Plan.SlotOpIdx[1][S] =
                  (RIdx >= 0) ? static_cast<int8_t>(RemOrig[RIdx]) : -1;
            }
            if (fitsCycleDispersal(CK.Ops, SP.Plan, Limits,
                                   /*Bundle0PostMidStop=*/true)) {
              IA64MCChecker PostChk = BaseChk;
              unsigned PostStart =
                  static_cast<unsigned>(
                      IA64::getTemplateInfo(InTail.BaseMidT).MidStopSlot + 1);
              if (replayBundleSlots(SP.Plan, 0, PostStart, CK.Ops, PostChk) &&
                  replayBundleSlots(SP.Plan, 1, 0, CK.Ops, PostChk)) {
                PostChk.resetGroup();
                FusionCost Delta =
                    computePlanCost(SP.Plan, true, SP.FusedPreSlots);
                relax(BridgeMode::Clean, Src.Cost + Delta, InM, SP, PostChk);
              }
            }
          }
        }

        // Transition 4: (TailM | TailMI) -> (TailM | TailMI) (chained peeling!
        // e.g. 2+2+2 -> .mi;i + .m;mi, 1+3+3+2 -> .m;mi + .m;mi + .m;mi).
        if (CanBridgeOut && (RemOps.size() == 1 || RemOps.size() == 2)) {
          bool AllTailOK = true;
          for (const DAGNode *RN : RemOps) {
            if (!isTailEligible(RN) || RN->MustBeFirst) {
              AllTailOK = false;
              break;
            }
          }
          if (!AllTailOK)
            continue;

          auto tryChainBridge = [&](BridgeMode OutMode, uint8_t OutBaseMidT,
                                    int8_t OutPre0, int8_t OutPre1) {
            StepPlan SP;
            SP.StartsWithFusedBundle = true;
            SP.FusedPreSlots[0] = InTail.PreSlots[0];
            SP.FusedPreSlots[1] = InTail.PreSlots[1];
            SP.Plan.NumBundles = 1;
            SP.Plan.Templates[0] = InTail.BaseMidT; // No EndStop; continues!
            SP.Plan.NumSlots[0] = 3;
            SP.Plan.SlotOpIdx[0][0] = -1;
            SP.Plan.SlotOpIdx[0][1] = PO.Slot1Idx;
            SP.Plan.SlotOpIdx[0][2] = PO.Slot2Idx;
            SP.OutTail.BaseMidT = OutBaseMidT;
            SP.OutTail.PreSlots[0] = (OutPre0 >= 0) ? CK.Ops[OutPre0] : nullptr;
            SP.OutTail.PreSlots[1] = (OutPre1 >= 0) ? CK.Ops[OutPre1] : nullptr;

            // Verify 2-bundle dispersal [InBridge(post-stop), OutBridge(pre-stop)].
            CyclePlan DispPlan = SP.Plan;
            DispPlan.NumBundles = 2;
            DispPlan.Templates[1] = OutBaseMidT;
            DispPlan.NumSlots[1] = 3;
            DispPlan.SlotOpIdx[1][0] = OutPre0;
            DispPlan.SlotOpIdx[1][1] = OutPre1;
            DispPlan.SlotOpIdx[1][2] = -1;
            if (!fitsCycleDispersal(CK.Ops, DispPlan, Limits,
                                    /*Bundle0PostMidStop=*/true))
              return;

            IA64MCChecker PostChk = BaseChk;
            unsigned PostStart =
                static_cast<unsigned>(
                    IA64::getTemplateInfo(InTail.BaseMidT).MidStopSlot + 1);
            if (!replayBundleSlots(SP.Plan, 0, PostStart, CK.Ops, PostChk))
              return;
            if (OutPre0 >= 0 && !replayNode(CK.Ops[OutPre0], PostChk))
              return;
            if (OutPre1 >= 0 && !replayNode(CK.Ops[OutPre1], PostChk))
              return;
            PostChk.resetGroup();

            FusionCost Delta = computePlanCost(SP.Plan, true, SP.FusedPreSlots);
            relax(OutMode, Src.Cost + Delta, InM, SP, PostChk);
          };

          if (RemOps.size() == 1) {
            int8_t R0 = static_cast<int8_t>(RemOrig[0]);
            if (IA64::unitFitsSlot(RemOps[0]->Unit, IA64::UnitM))
              tryChainBridge(BridgeMode::TailM, 0x0A, R0, -1);
            else if (!Limits.AvoidEvenMII && RemOps[0]->Unit == IA64::UnitI)
              tryChainBridge(BridgeMode::TailMI, 0x02, -1, R0);
          } else if (RemOps.size() == 2 && !Limits.AvoidEvenMII) {
            unsigned I0 = RemOrig[0];
            unsigned I1 = RemOrig[1];
            if ((PredMaskK[I0] & (1U << I1)) == 0 &&
                IA64::unitFitsSlot(CK.Ops[I0]->Unit, IA64::UnitM) &&
                IA64::unitFitsSlot(CK.Ops[I1]->Unit, IA64::UnitI))
              tryChainBridge(BridgeMode::TailMI, 0x02, static_cast<int8_t>(I0),
                             static_cast<int8_t>(I1));
            if ((PredMaskK[I1] & (1U << I0)) == 0 &&
                IA64::unitFitsSlot(CK.Ops[I1]->Unit, IA64::UnitM) &&
                IA64::unitFitsSlot(CK.Ops[I0]->Unit, IA64::UnitI))
              tryChainBridge(BridgeMode::TailMI, 0x02, static_cast<int8_t>(I1),
                             static_cast<int8_t>(I0));
          }
        }
      }
    }

    CurCheckers = NextCheckers;
  }

  const unsigned CleanIdx = static_cast<unsigned>(BridgeMode::Clean);
  if (!DP[NumCycles][CleanIdx].Reachable)
    return;

  // Backtrack winning per-cycle plans from DP[NumCycles][Clean].
  SmallVector<const StepPlan *, 16> Winning(NumCycles, nullptr);
  unsigned CurM = CleanIdx;
  for (unsigned K = NumCycles; K > 0; --K) {
    const DPState &Node = DP[K][CurM];
    Winning[K - 1] = &Node.Step;
    CurM = Node.PrevMode;
  }

  for (unsigned K = 0; K < NumCycles; ++K) {
    const StepPlan &SP = *Winning[K];
    Cycles[K].Plan = SP.Plan;
    Cycles[K].StartsWithFusedBundle = SP.StartsWithFusedBundle;
    Cycles[K].FusedPreSlots[0] = SP.FusedPreSlots[0];
    Cycles[K].FusedPreSlots[1] = SP.FusedPreSlots[1];
    if (SP.StartsWithFusedBundle && SP.Plan.NumBundles > 0) {
      if ((SP.Plan.Templates[0] & 0xFE) == 0x0A)
        noteMidStopFusionsMMI();
      else if ((SP.Plan.Templates[0] & 0xFE) == 0x02)
        noteMidStopFusionsMII();
    }
  }

  RegionEndChecker = CurCheckers[CleanIdx];
}

bool IA64VLIWBundlerScheduler::scheduleRegion(
    MachineBasicBlock &MBB, SmallVectorImpl<MachineInstr *> &RegionInsts,
    SmallVectorImpl<PendingMeta> &RegionMetas,
    MachineBasicBlock::instr_iterator RunEnd, bool PreserveOrder,
    bool IsFrameSetupRegion, bool FollowedByBody, PrologueCarryOver &CarryOver,
    const MachinePredicateGraph &MPG, IA64MCChecker &Checker,
    BatchAAResults *BatchAA, MBBScheduleState &State) {
  if (RegionInsts.empty()) {
    RegionMetas.clear();
    return false;
  }

  // Park transparent metas at RunEnd while we reorder and materialize NOPs.
  for (const PendingMeta &PM : RegionMetas)
    MBB.splice(RunEnd, &MBB, PM.MI->getIterator());
  MachineBasicBlock::instr_iterator InsertBefore =
      RegionMetas.empty() ? RunEnd : RegionMetas.front().MI->getIterator();

  RegionDAG DAG;
  DAG.build(RegionInsts, RegionMetas, STI, TII, TRI, SchedModel, MPG, BatchAA);

  IA64MCChecker RegionStartChecker = Checker;
  SmallVector<ScheduledCycle, 16> Cycles;
  if (PreserveOrder) {
    CarryOver.Active = false;
    scheduleCyclesInOrder(DAG, Checker, BatchAA,
                          /*AllowIntraCycleSlotFit=*/!OptNone, Cycles);
  } else {
    scheduleCyclesOptimized(DAG, MPG, Checker, BatchAA, CarryOver,
                            State.Bundles, Cycles);
  }

  // If PrologueCarryOver was active on entry but no body op co-issued with the
  // prologue bundle, the prologue kept its EndStop (`;;`) so the body starts a
  // fresh instruction group for mid-bundle stop fusion.
  if (Cycles.empty() || !Cycles[0].IsCarryOverBody)
    RegionStartChecker.resetGroup();

  // Pre-DP cross-cycle 1-op balancing (defer/pull-up with zero latency slip
  // to eliminate 4th-op spill bundles, standalone 1-op cycles, and unlock
  // 0-NOP `.m;mi` fusions).
  if (!OptNone && !PreserveOrder && Cycles.size() >= 2)
    balanceCyclesBeforeDP(DAG, Cycles, RegionMetas, MPG, RegionStartChecker,
                          Checker, BatchAA);

  // Run exact linear-time DP mid-bundle stop fusion (.m;mi and .mi;i) within
  // this region (skipped at -O0; preserves strict order in FrameSetup prologues).
  if (!OptNone && Cycles.size() >= 2)
    fuseMidBundleStops(Cycles, RegionMetas, PreserveOrder, RegionStartChecker,
                       Checker, BatchAA);

  bool Reordered = false;
  unsigned PrevOrigIdx = 0;
  bool FirstReal = true;

  const uint32_t CurRegionID = State.NextRegionID++;
  RegionEmitRecord Rec;
  Rec.BundleStartIdx = static_cast<unsigned>(State.Bundles.size());
  Rec.OrigInsts.assign(RegionInsts.begin(), RegionInsts.end());

  // Splice real instructions in exact bundle/slot order and materialize
  // canonical NOPs for empty slots.
  for (const ScheduledCycle &SC : Cycles) {
    for (unsigned B = 0; B < SC.Plan.NumBundles; ++B) {
      PlannedBundle PB;
      PB.Template = SC.Plan.Templates[B];
      PB.NumSlots = SC.Plan.NumSlots[B];
      PB.RegionID = CurRegionID;
      PB.IsFrameSetup = IsFrameSetupRegion;
      const IA64::TemplateInfo &TI = IA64::getTemplateInfo(PB.Template);
      const bool IsMLX = (TI.SlotUnits[1] == IA64::UnitL);
      const unsigned CurBIdx = static_cast<unsigned>(State.Bundles.size());

      for (unsigned S = 0; S < PB.NumSlots; ++S) {
        const DAGNode *Node = nullptr;
        if (B == 0 && SC.StartsWithFusedBundle && TI.MidStopSlot >= 0 &&
            static_cast<int>(S) <= TI.MidStopSlot) {
          Node = SC.FusedPreSlots[S];
        } else if (int8_t OpIdx = SC.Plan.SlotOpIdx[B][S]; OpIdx >= 0) {
          Node = SC.Ops[OpIdx];
        }

        if (Node) {
          MachineInstr *MI = Node->MI;
          if (!FirstReal && Node->Index < PrevOrigIdx)
            Reordered = true;
          PrevOrigIdx = Node->Index;
          FirstReal = false;

          MBB.splice(InsertBefore, &MBB, MI->getIterator());
          if (MI->getOpcode() == IA64::PSEUDO_CHK_S_GR ||
              MI->getOpcode() == IA64::PSEUDO_CHK_S_CHAIN_IMM_GR ||
              MI->getOpcode() == IA64::PSEUDO_CHK_S_CHAIN_REG_GR) {
            IA64::UnitKind SlotUnit =
                (IsMLX && S == 1) ? IA64::UnitX : TI.SlotUnits[S];
            assert((SlotUnit == IA64::UnitM || SlotUnit == IA64::UnitI) &&
                   "PSEUDO_CHK_S_*_GR must land in an M or I slot");
            unsigned Opc = MI->getOpcode();
            if (SlotUnit == IA64::UnitI) {
              unsigned IOpc = (Opc == IA64::PSEUDO_CHK_S_GR)
                                  ? IA64::PSEUDO_CHK_S_I
                                  : (Opc == IA64::PSEUDO_CHK_S_CHAIN_IMM_GR
                                         ? IA64::PSEUDO_CHK_S_CHAIN_IMM_I
                                         : IA64::PSEUDO_CHK_S_CHAIN_REG_I);
              MI->setDesc(TII.get(IOpc));
              noteChkSIEmitted();
            } else {
              unsigned MOpc = (Opc == IA64::PSEUDO_CHK_S_GR)
                                  ? IA64::PSEUDO_CHK_S_M
                                  : (Opc == IA64::PSEUDO_CHK_S_CHAIN_IMM_GR
                                         ? IA64::PSEUDO_CHK_S_CHAIN_IMM_M
                                         : IA64::PSEUDO_CHK_S_CHAIN_REG_M);
              MI->setDesc(TII.get(MOpc));
              noteChkSMEmitted();
            }
          } else if (MI->getOpcode() == IA64::PSEUDO_CHK_S_FR) {
            noteChkSFPEmitted();
          }
          PB.Slots[S] = MI;
          PB.IsNopSlot[S] = false;
          State.MIToBundleIdx[MI] = CurBIdx;
          if (MI->isTerminator())
            PB.HasTerminator = true;
          if (MI->getFlag(MachineInstr::FrameSetup))
            PB.IsFrameSetup = true;
          if (MI->getFlag(MachineInstr::FrameDestroy))
            PB.IsFrameDestroy = true;
        } else {
          IA64::UnitKind SlotUnit =
              (IsMLX && S == 1) ? IA64::UnitX : TI.SlotUnits[S];
          unsigned NopOpc = getNopOpcodeForUnit(SlotUnit);
          MachineInstr *NopMI =
              BuildMI(MBB, InsertBefore, DebugLoc(), TII.get(NopOpc))
                  .addImm(0)
                  .addReg(IA64::P0);
          PB.Slots[S] = NopMI;
          PB.IsNopSlot[S] = true;
        }
      }

      State.Bundles.push_back(PB);
    }
  }

  Rec.BundleEndIdx = static_cast<unsigned>(State.Bundles.size());

  // Protect all bundles inside an interleaved SCRA `.prologue` span (from
  // region start through the final FrameSetup bundle) from post-bundling slot
  // mutations that could shift `.save`/`.fframe` slot offsets.
  int LastFrameSetupBIdx = -1;
  for (unsigned BIdx = Rec.BundleStartIdx; BIdx < Rec.BundleEndIdx; ++BIdx) {
    if (State.Bundles[BIdx].IsFrameSetup)
      LastFrameSetupBIdx = static_cast<int>(BIdx);
  }
  for (int BIdx = static_cast<int>(Rec.BundleStartIdx);
       BIdx <= LastFrameSetupBIdx; ++BIdx)
    State.Bundles[BIdx].IsFrameSetup = true;

  // If a FrameSetup prologue region ends with a 1-bundle cycle (including a
  // fused .m;mi or .mi;i prologue bundle whose post-stop ops don't close the
  // cycle) and is immediately followed by body code in the same MBB, record
  // carry-over state so Body Bundle 0 co-issues in the same 2-bundle cycle
  // while keeping FrameSetup and body ops in separate 128-bit bundles.
  CarryOver.Active = false;
  if (IsFrameSetupRegion && FollowedByBody && !OptNone && !Cycles.empty()) {
    const ScheduledCycle *LastNonEmpty = nullptr;
    for (int I = static_cast<int>(Cycles.size()) - 1; I >= 0; --I) {
      if (Cycles[I].Plan.NumBundles > 0) {
        LastNonEmpty = &Cycles[I];
        break;
      }
    }
    if (LastNonEmpty && LastNonEmpty->Plan.NumBundles == 1 &&
        !LastNonEmpty->Ops.empty()) {
      const uint8_t BaseT = LastNonEmpty->Plan.Templates[0] & 0xFE;
      const IA64::TemplateInfo &TI = IA64::getTemplateInfo(BaseT);
      bool HasStopAfterOp = false;
      for (const DAGNode *N : LastNonEmpty->Ops) {
        if (N->StopAfter || N->IsMemFence) {
          HasStopAfterOp = true;
          break;
        }
      }
      bool IsValidMidCarry =
          (TI.MidStopSlot < 0) || LastNonEmpty->StartsWithFusedBundle;
      if (!HasStopAfterOp && !templateHasUnit(BaseT, IA64::UnitB) &&
          IsValidMidCarry) {
        CarryOver.Active = true;
        CarryOver.BundleIdx = Rec.BundleEndIdx - 1;
        CarryOver.BaseTemplate = BaseT;
        CarryOver.MidStopSlot = TI.MidStopSlot;
        CarryOver.Ops.clear();
        CarryOver.SlotOpIdx.clear();
        unsigned SlotBegin =
            (TI.MidStopSlot >= 0) ? static_cast<unsigned>(TI.MidStopSlot + 1)
                                  : 0U;
        for (unsigned S = 0; S < LastNonEmpty->Plan.NumSlots[0]; ++S) {
          if (S < SlotBegin) {
            CarryOver.SlotOpIdx.push_back(-1);
            continue;
          }
          int8_t Idx = LastNonEmpty->Plan.SlotOpIdx[0][S];
          if (Idx >= 0) {
            int8_t LocalIdx = static_cast<int8_t>(CarryOver.Ops.size());
            CarryOver.Ops.push_back(*LastNonEmpty->Ops[Idx]);
            CarryOver.SlotOpIdx.push_back(LocalIdx);
            Checker.recordInstruction(LastNonEmpty->Ops[Idx]->TempMC, TII);
          } else {
            CarryOver.SlotOpIdx.push_back(-1);
          }
        }
      }
    }
  }

  // Erase stale TargetOpcode::KILL metas in reordered regions (kill flags on
  // real instructions are recomputed accurately via fixupKillsPredicatedSafe).
  for (const PendingMeta &PM : RegionMetas) {
    if (Reordered && PM.MI->isKill()) {
      PM.MI->eraseFromParent();
      continue;
    }
    Rec.Metas.push_back(PM);
  }

  if (!Rec.Metas.empty())
    State.EmitRecords.push_back(std::move(Rec));

  // Clear predicate relations across call boundaries to match IA64MCChecker.
  if (RegionInsts.back()->isCall())
    Checker.clearPredRelations();

  RegionInsts.clear();
  RegionMetas.clear();
  return Reordered;
}


} // namespace llvm::ia64_vliw
