//===-- IA64VLIWPostBundle.cpp - IA-64 Post-Bundling Optimizations & Finalization ===//
//
// Part of the LLVM Project, under the Apache License v2.0 with LLVM Exceptions.
// See https://llvm.org/LICENSE.txt for license information.
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
//
//===----------------------------------------------------------------------===//

#include "IA64VLIWCommon.h"

using namespace llvm;

namespace llvm::ia64_vliw {

bool IA64VLIWBundlerScheduler::fillPredecessorNopSlots(
    DenseMap<MachineBasicBlock *, MBBScheduleState> &MBBStates,
    BatchAAResults *BatchAA) {
  if (OptNone || !MRI.tracksLiveness())
    return false;

  bool Changed = false;

  // Shared helper: try fusing two standalone 1-bundle cycles (First + Second)
  // into a single 0- or 1-NOP mid-stop bundle (.m;mi 0x0B or .mi;i 0x03).
  // Validates placement rules, unit fit, Poulson AvoidEvenMII, dispersal, and
  // IA64MCChecker across both pre-stop and post-stop groups.
  auto tryFuseTwoStandaloneBundles =
      [&](const PlannedBundle &First, const PlannedBundle &Second,
          uint8_t &OutTemplate, MachineInstr *OutSlots[3]) -> bool {
    if (First.IsFrameSetup || Second.IsFrameSetup || First.NumSlots != 3 ||
        Second.NumSlots != 3)
      return false;
    if ((First.Template & 1U) == 0 || (Second.Template & 1U) == 0)
      return false;
    const IA64::TemplateInfo &FTI = IA64::getTemplateInfo(First.Template);
    const IA64::TemplateInfo &STI2 = IA64::getTemplateInfo(Second.Template);
    if (FTI.SlotUnits[1] == IA64::UnitL || FTI.MidStopSlot >= 0 ||
        STI2.SlotUnits[1] == IA64::UnitL || STI2.MidStopSlot >= 0)
      return false;

    SmallVector<DAGNode, 3> PreNodes;
    SmallVector<DAGNode, 3> PostNodes;
    for (unsigned S = 0; S < 3; ++S) {
      if (!First.IsNopSlot[S]) {
        DAGNode N = makeLightweightNode(*First.Slots[S]);
        if (N.IsChkS || N.IsRealBranch || N.MustCloseCycle || N.MustBeSlot2 ||
            N.Unit == IA64::UnitX)
          return false;
        PreNodes.push_back(std::move(N));
      }
      if (!Second.IsNopSlot[S]) {
        DAGNode N = makeLightweightNode(*Second.Slots[S]);
        if (N.IsChkS || N.IsRealBranch || N.MustBeFirst || N.MustCloseCycle ||
            N.MustBeSlot2 || N.Unit == IA64::UnitX)
          return false;
        PostNodes.push_back(std::move(N));
      }
    }
    if (PreNodes.empty() || PostNodes.empty() ||
        PreNodes.size() + PostNodes.size() > 3)
      return false;

    auto verifyFused = [&](uint8_t Tmpl, const DAGNode *S0, const DAGNode *S1,
                           const DAGNode *S2) -> bool {
      const IA64::TemplateInfo &TI = IA64::getTemplateInfo(Tmpl);
      const DAGNode *Arr[3] = {S0, S1, S2};
      IA64MCChecker Chk;
      Chk.setItanium1(STI.isItanium1());
      SmallVector<std::string, 2> Diags;
      auto checkAndRec = [&](const DAGNode *N) -> bool {
        if (!N)
          return true;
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
      for (int S = 0; S <= TI.MidStopSlot; ++S)
        if (!checkAndRec(Arr[S]))
          return false;
      Chk.resetGroup();
      for (int S = TI.MidStopSlot + 1; S < 3; ++S)
        if (!checkAndRec(Arr[S]))
          return false;

      // Verify both pre-stop and post-stop dispersal via fitsCycleDispersal.
      SmallVector<const DAGNode *, 3> PreList;
      CyclePlan PrePlan;
      PrePlan.NumBundles = 1;
      PrePlan.Templates[0] = Tmpl;
      PrePlan.NumSlots[0] = 3;
      PrePlan.SlotOpIdx[0][0] = -1;
      PrePlan.SlotOpIdx[0][1] = -1;
      PrePlan.SlotOpIdx[0][2] = -1;
      for (int S = 0; S <= TI.MidStopSlot; ++S) {
        if (Arr[S]) {
          PrePlan.SlotOpIdx[0][S] = static_cast<int8_t>(PreList.size());
          PreList.push_back(Arr[S]);
        }
      }
      if (!fitsCycleDispersal(PreList, PrePlan, Limits,
                              /*Bundle0PostMidStop=*/false))
        return false;

      SmallVector<const DAGNode *, 3> PostList;
      CyclePlan PostPlan;
      PostPlan.NumBundles = 1;
      PostPlan.Templates[0] = Tmpl;
      PostPlan.NumSlots[0] = 3;
      PostPlan.SlotOpIdx[0][0] = -1;
      PostPlan.SlotOpIdx[0][1] = -1;
      PostPlan.SlotOpIdx[0][2] = -1;
      for (int S = TI.MidStopSlot + 1; S < 3; ++S) {
        if (Arr[S]) {
          PostPlan.SlotOpIdx[0][S] = static_cast<int8_t>(PostList.size());
          PostList.push_back(Arr[S]);
        }
      }
      if (!fitsCycleDispersal(PostList, PostPlan, Limits,
                              /*Bundle0PostMidStop=*/true))
        return false;

      OutTemplate = Tmpl;
      OutSlots[0] = S0 ? S0->MI : nullptr;
      OutSlots[1] = S1 ? S1->MI : nullptr;
      OutSlots[2] = S2 ? S2->MI : nullptr;
      return true;
    };

    // Option 1: .m;mi (0x0B) with 1 M/A pre-stop op and 1..2 post-stop ops.
    if (PreNodes.size() == 1 &&
        IA64::unitFitsSlot(PreNodes[0].Unit, IA64::UnitM)) {
      if (PostNodes.size() == 2) {
        if (IA64::unitFitsSlot(PostNodes[0].Unit, IA64::UnitM) &&
            IA64::unitFitsSlot(PostNodes[1].Unit, IA64::UnitI) &&
            verifyFused(0x0B, &PreNodes[0], &PostNodes[0], &PostNodes[1]))
          return true;
        if (!opsConflictForHoist(*PostNodes[0].MI, *PostNodes[1].MI, TRI,
                                 BatchAA) &&
            IA64::unitFitsSlot(PostNodes[1].Unit, IA64::UnitM) &&
            IA64::unitFitsSlot(PostNodes[0].Unit, IA64::UnitI) &&
            verifyFused(0x0B, &PreNodes[0], &PostNodes[1], &PostNodes[0]))
          return true;
      } else if (PostNodes.size() == 1) {
        if (IA64::unitFitsSlot(PostNodes[0].Unit, IA64::UnitM) &&
            verifyFused(0x0B, &PreNodes[0], &PostNodes[0], nullptr))
          return true;
        if (IA64::unitFitsSlot(PostNodes[0].Unit, IA64::UnitI) &&
            verifyFused(0x0B, &PreNodes[0], nullptr, &PostNodes[0]))
          return true;
      }
    }

    // Option 2: .mi;i (0x03, gated on !Limits.AvoidEvenMII) with 1 I/A post op.
    if (!Limits.AvoidEvenMII && PostNodes.size() == 1 &&
        IA64::unitFitsSlot(PostNodes[0].Unit, IA64::UnitI)) {
      if (PreNodes.size() == 2) {
        if (IA64::unitFitsSlot(PreNodes[0].Unit, IA64::UnitM) &&
            IA64::unitFitsSlot(PreNodes[1].Unit, IA64::UnitI) &&
            verifyFused(0x03, &PreNodes[0], &PreNodes[1], &PostNodes[0]))
          return true;
        if (!PreNodes[0].MustBeFirst &&
            !opsConflictForHoist(*PreNodes[0].MI, *PreNodes[1].MI, TRI,
                                 BatchAA) &&
            IA64::unitFitsSlot(PreNodes[1].Unit, IA64::UnitM) &&
            IA64::unitFitsSlot(PreNodes[0].Unit, IA64::UnitI) &&
            verifyFused(0x03, &PreNodes[1], &PreNodes[0], &PostNodes[0]))
          return true;
      } else if (PreNodes.size() == 1 && PreNodes[0].Unit == IA64::UnitI &&
                 !PreNodes[0].MustBeFirst) {
        if (verifyFused(0x03, nullptr, &PreNodes[0], &PostNodes[0]))
          return true;
      }
    }

    return false;
  };

  for (MachineBasicBlock &B : MF) {
    if (B.pred_size() != 1 || B.isEHPad() || B.isEHFuncletEntry() ||
        B.isEHScopeEntry() || B.hasAddressTaken() ||
        B.isInlineAsmBrIndirectTarget() || B.isBeginSection())
      continue;

    MachineBasicBlock *Pred = *B.pred_begin();
    if (!Pred || Pred == &B || Pred->getSectionID() != B.getSectionID() ||
        !sameWinEHScope(*Pred, B, MF.getInfo<IA64MachineFunctionInfo>()))
      continue;

    auto ItPred = MBBStates.find(Pred);
    auto ItB = MBBStates.find(&B);
    if (ItPred == MBBStates.end() || ItB == MBBStates.end())
      continue;

    MBBScheduleState &PredState = ItPred->second;
    MBBScheduleState &BState = ItB->second;
    if (PredState.Bundles.empty() || BState.Bundles.empty() ||
        PredState.HasTrailingBarrier || BState.HasLeadingBarrier)
      continue;

    // Never hoist into PredPB if an earlier bundle in Pred already contains a
    // terminator (e.g. a multi-branch tail that split across 2 cycles): taking
    // the earlier branch could jump directly to B and skip PredPB.
    bool EarlierBundleHasTerminator = false;
    for (size_t BI = 0, BE = PredState.Bundles.size() - 1; BI < BE; ++BI) {
      if (PredState.Bundles[BI].HasTerminator) {
        EarlierBundleHasTerminator = true;
        break;
      }
    }
    if (EarlierBundleHasTerminator)
      continue;

    // Never touch FrameSetup / FrameDestroy / MLX / mid-stop bundles on Pred.
    PlannedBundle &PredPB = PredState.Bundles.back();
    if (PredPB.IsFrameSetup || PredPB.IsFrameDestroy || PredPB.NumSlots != 3)
      continue;
    const IA64::TemplateInfo &PredTI = IA64::getTemplateInfo(PredPB.Template);
    if (PredTI.SlotUnits[1] == IA64::UnitL || PredTI.MidStopSlot >= 0)
      continue;

    // Helper to count open non-B NOP slots in a bundle.
    auto countOpenNonBNopSlots = [](const PlannedBundle &PB) -> unsigned {
      const IA64::TemplateInfo &TI = IA64::getTemplateInfo(PB.Template);
      unsigned Cnt = 0;
      for (unsigned S = 0; S < PB.NumSlots; ++S)
        if (PB.IsNopSlot[S] && TI.SlotUnits[S] != IA64::UnitB)
          ++Cnt;
      return Cnt;
    };

    // Inspect PredPB's existing instructions to determine Case A (unconditional
    // fallthrough / single successor) vs Case B (conditional branch + layout
    // fallthrough).
    bool PredHasDisallowed = false;
    unsigned PredBranchCount = 0;
    MachineInstr *PredBranchMI = nullptr;
    for (unsigned S = 0; S < 3; ++S) {
      if (PredPB.IsNopSlot[S])
        continue;
      MachineInstr *PMI = PredPB.Slots[S];
      const uint64_t PTS = PMI->getDesc().TSFlags;
      if (PMI->isCall() || PMI->isReturn() || IA64::isPlaceLast(PTS) ||
          IA64::isPlaceSlot2(PTS) || (PTS & IA64::TSFlagsPlaceStopAfter) != 0 ||
          IA64::getCheckKind(PTS) != IA64::Check_None ||
          isMemFenceOpc(PMI->getOpcode()) ||
          isSerializationOpc(PMI->getOpcode()) ||
          PMI->getDesc().isIndirectBranch() || IA64::isModSchedBranch(PTS) ||
          IA64::isCountedBranch(PTS) ||
          (PMI->isBranch() &&
           (PMI->getNumOperands() < 1 || !PMI->getOperand(0).isMBB()))) {
        PredHasDisallowed = true;
        break;
      }
      if (PMI->isBranch()) {
        ++PredBranchCount;
        PredBranchMI = PMI;
      }
    }
    if (PredHasDisallowed || PredBranchCount > 1)
      continue;

    bool IsSpeculativeCondBr = false;
    LiveRegUnits LiveInTarget(TRI);
    SmallVector<MachineBasicBlock *, 2> NonEHSuccs;
    for (MachineBasicBlock *Succ : Pred->successors())
      if (!Succ->isEHPad())
        NonEHSuccs.push_back(Succ);

    if (Pred->succ_size() == 1) {
      // Case A: Pred unconditionally transfers to B (either direct fallthrough
      // or single unconditional branch to B).
      if (*Pred->succ_begin() != &B)
        continue;
    } else if (NonEHSuccs.size() == 1 && NonEHSuccs[0] == &B &&
               PredBranchCount == 0 && Pred->isLayoutSuccessor(&B)) {
      // Case A (invoke normal-dest fallthrough): Pred's throwing call was in
      // an earlier bundle and PredPB (e.g. post-call GP restore) has no
      // branch/call and unconditionally falls through to B.
    } else if (Pred->succ_size() == 2 && PredBranchCount == 1 &&
               PredBranchMI && Pred->isLayoutSuccessor(&B)) {
      // Case B: Pred ends in `(p) br.cond Target` and falls through to B.
      // Only allow pure non-trapping GR-def ops whose def is dead on Target.
      if (extractInstQP(*PredBranchMI) == IA64::P0)
        continue;
      MachineBasicBlock *Target = nullptr;
      for (MachineBasicBlock *Succ : Pred->successors()) {
        if (Succ != &B) {
          Target = Succ;
          break;
        }
      }
      if (!Target)
        continue;
      LiveInTarget.addLiveIns(*Target);
      IsSpeculativeCondBr = true;
    } else {
      continue;
    }

    // Check if B's bundle 0 has any non-debug meta anchored to it; if so,
    // conservatively skip hoisting out of B's bundle 0.
    bool B0HasPinnedMeta = false;
    for (const RegionEmitRecord &Rec : BState.EmitRecords) {
      if (Rec.BundleStartIdx > 0)
        continue;
      for (const PendingMeta &PM : Rec.Metas) {
        if (!PM.MI->isDebugInstr()) {
          B0HasPinnedMeta = true;
          break;
        }
      }
      if (B0HasPinnedMeta)
        break;
    }
    if (B0HasPinnedMeta)
      continue;

    const PlannedBundle *PredPrevPB = nullptr;
    if (PredState.Bundles.size() >= 2) {
      const PlannedBundle &Prev =
          PredState.Bundles[PredState.Bundles.size() - 2];
      if ((Prev.Template & 1U) == 0)
        PredPrevPB = &Prev;
    }
    if (PredPrevPB) {
      for (unsigned S = 0; S < PredPrevPB->NumSlots; ++S) {
        if (!PredPrevPB->IsNopSlot[S] &&
            isChkSPseudoOpc(PredPrevPB->Slots[S]->getOpcode())) {
          PredHasDisallowed = true;
          break;
        }
      }
      if (PredHasDisallowed)
        continue;
    }

    // Case A (unconditional fallthrough) 1-op Sink: if Pred's final bundle is
    // a standalone 1-op non-branch bundle (e.g. post-call `mov r1 = rSave`)
    // and B's first bundle has an open non-B NOP slot, sinking Pred's single
    // op into B's first bundle eliminates PredPB entirely (-16B, -1 SG, -3 NOP).
    const bool PredSoleBundlePinned =
        PredState.Bundles.size() <= 1 &&
        (Pred == &MF.front() || Pred->isEHPad() || Pred->isEHFuncletEntry() ||
         Pred->isEHScopeEntry() || Pred->hasAddressTaken() ||
         Pred->isInlineAsmBrIndirectTarget() || Pred->isBeginSection() ||
         PredState.HasLeadingEHLabel || PredState.HasLeadingBarrier);
    if (!IsSpeculativeCondBr && PredBranchCount == 0 && !PredPrevPB &&
        Pred->isLayoutSuccessor(&B) && !PredSoleBundlePinned) {
      SmallVector<MachineInstr *, 3> PredRealOps;
      for (unsigned PS = 0; PS < 3; ++PS)
        if (!PredPB.IsNopSlot[PS])
          PredRealOps.push_back(PredPB.Slots[PS]);

      const unsigned PredLastIdx =
          static_cast<unsigned>(PredState.Bundles.size() - 1);
      bool PredLastHasMeta = false;
      for (const RegionEmitRecord &Rec : PredState.EmitRecords) {
        if (Rec.BundleEndIdx > PredLastIdx && !Rec.Metas.empty()) {
          PredLastHasMeta = true;
          break;
        }
      }

      if (PredRealOps.size() == 1 && !PredLastHasMeta &&
          !BState.Bundles.empty()) {
        MachineInstr *SinkMI = PredRealOps[0];
        PlannedBundle &FirstPB = BState.Bundles.front();
        const IA64::TemplateInfo &FirstTI =
            IA64::getTemplateInfo(FirstPB.Template);
        MCRegister DummyDef;
        bool SinkOpSafe =
            (extractInstQP(*SinkMI) == IA64::P0) &&
            !IA64::isPlaceFirst(SinkMI->getDesc().TSFlags) &&
            (BState.HasLeadingEHLabel
                 ? (isPostCallGPRestore(*SinkMI) ||
                    isPureSpeculativeHoistOp(*SinkMI, MRI, DummyDef))
                 : isSafeFallthroughHoistOp(*SinkMI));
        const PlannedBundle *BSecondPBCheck =
            (BState.Bundles.size() >= 2 && (FirstPB.Template & 1U) == 0)
                ? &BState.Bundles[1]
                : nullptr;
        bool CycleHasFrameDestroy =
            FirstPB.IsFrameDestroy ||
            (BSecondPBCheck && BSecondPBCheck->IsFrameDestroy);
        bool CanSinkIntoFrameDestroy =
            !CycleHasFrameDestroy ||
            (isPostCallGPRestore(*SinkMI) ||
             (!SinkMI->mayLoadOrStore() &&
              !SinkMI->readsRegister(IA64::R12, &TRI) &&
              !SinkMI->definesRegister(IA64::R12, &TRI)));
        if (SinkOpSafe && !FirstPB.IsFrameSetup && CanSinkIntoFrameDestroy &&
            FirstPB.NumSlots == 3 && FirstTI.SlotUnits[1] != IA64::UnitL &&
            FirstTI.MidStopSlot < 0 && countOpenNonBNopSlots(FirstPB) >= 1) {
          SmallVector<DAGNode, 4> B0Nodes;
          B0Nodes.push_back(makeLightweightNode(*SinkMI));
          bool MemConflict = false;
          for (unsigned BS = 0; BS < 3; ++BS) {
            if (FirstPB.IsNopSlot[BS])
              continue;
            MachineInstr *BMI = FirstPB.Slots[BS];
            if (isChkSPseudoOpc(BMI->getOpcode())) {
              MemConflict = true;
              break;
            }
            if (SinkMI->mayLoadOrStore() && BMI->mayLoadOrStore() &&
                (SinkMI->mayStore() || BMI->mayStore()) &&
                SinkMI->mayAlias(BatchAA, *BMI, /*UseTBAA=*/true)) {
              MemConflict = true;
              break;
            }
            B0Nodes.push_back(makeLightweightNode(*BMI));
          }

          if (!MemConflict && B0Nodes.size() <= 3) {
            SmallVector<const DAGNode *, 3> B0Ptrs;
            for (const DAGNode &N : B0Nodes)
              B0Ptrs.push_back(&N);
            std::array<uint8_t, MaxCycleOps> ExactMask;
            ExactMask.fill(0);
            for (unsigned I = 0; I < B0Ptrs.size(); ++I)
              ExactMask[I] = static_cast<uint8_t>((1U << I) - 1U);

            CyclePlan NewB0Plan;
            if (tryAssignTwoBundleTemplates(B0Ptrs, ExactMask, Limits,
                                            NewB0Plan,
                                            /*AllowTwoBundles=*/false,
                                            /*AllowMultiBranch=*/true)) {
              // Include SecondPB if FirstPB continues a 2-bundle cycle in B.
              const PlannedBundle *BSecondPB =
                  (BState.Bundles.size() >= 2 && (FirstPB.Template & 1U) == 0)
                      ? &BState.Bundles[1]
                      : nullptr;
              SmallVector<DAGNode, 6> FullNodes;
              for (const DAGNode &N : B0Nodes)
                FullNodes.push_back(N);
              SmallVector<int8_t, 3> SecSlotMap(3, -1);
              bool SecOK = true;
              if (BSecondPB) {
                const IA64::TemplateInfo &SecTI =
                    IA64::getTemplateInfo(BSecondPB->Template);
                unsigned SecEnd =
                    (SecTI.MidStopSlot >= 0)
                        ? static_cast<unsigned>(SecTI.MidStopSlot + 1)
                        : BSecondPB->NumSlots;
                for (unsigned SS = 0; SS < SecEnd; ++SS) {
                  if (!BSecondPB->IsNopSlot[SS]) {
                    if (isChkSPseudoOpc(BSecondPB->Slots[SS]->getOpcode())) {
                      SecOK = false;
                      break;
                    }
                    if (SinkMI->mayLoadOrStore() &&
                        BSecondPB->Slots[SS]->mayLoadOrStore() &&
                        (SinkMI->mayStore() ||
                         BSecondPB->Slots[SS]->mayStore()) &&
                        SinkMI->mayAlias(BatchAA, *BSecondPB->Slots[SS],
                                         /*UseTBAA=*/true)) {
                      SecOK = false;
                      break;
                    }
                    SecSlotMap[SS] = static_cast<int8_t>(FullNodes.size());
                    FullNodes.push_back(
                        makeLightweightNode(*BSecondPB->Slots[SS]));
                  }
                }
              }

              if (SecOK && FullNodes.size() <= MaxCycleOps) {
                SmallVector<const DAGNode *, MaxCycleOps> FullPtrs;
                for (const DAGNode &N : FullNodes)
                  FullPtrs.push_back(&N);
                CyclePlan FullPlan;
                if (BSecondPB) {
                  FullPlan.NumBundles = 2;
                  FullPlan.Templates[0] =
                      static_cast<uint8_t>(NewB0Plan.Templates[0] & 0xFE);
                  FullPlan.Templates[1] = BSecondPB->Template;
                  FullPlan.NumSlots[0] = 3;
                  FullPlan.NumSlots[1] = BSecondPB->NumSlots;
                  for (unsigned PS = 0; PS < 3; ++PS) {
                    FullPlan.SlotOpIdx[0][PS] = NewB0Plan.SlotOpIdx[0][PS];
                    FullPlan.SlotOpIdx[1][PS] = SecSlotMap[PS];
                  }
                } else {
                  FullPlan = NewB0Plan;
                }

                IA64MCChecker FreshChk;
                FreshChk.setItanium1(STI.isItanium1());
                if (fitsCycleDispersal(FullPtrs, FullPlan, Limits) &&
                    verifyPlanInEmittedSlotOrder(FreshChk, FullPtrs, FullPlan,
                                                 TII)) {
                  // COMMIT SINK!
                  MachineBasicBlock::instr_iterator B0After =
                      std::next(FirstPB.Slots[2]->getIterator());
                  SmallVector<MachineInstr *, 3> OldB0Nops;
                  for (unsigned BS = 0; BS < 3; ++BS)
                    if (FirstPB.IsNopSlot[BS])
                      OldB0Nops.push_back(FirstPB.Slots[BS]);

                  uint8_t OrigEndStop = FirstPB.Template & 1U;
                  FirstPB.Template = static_cast<uint8_t>(
                      (NewB0Plan.Templates[0] & 0xFE) | OrigEndStop);
                  FirstPB.NumSlots = 3;
                  FirstPB.HasTerminator = false;
                  const IA64::TemplateInfo &NewB0TI =
                      IA64::getTemplateInfo(FirstPB.Template);
                  for (unsigned BS = 0; BS < 3; ++BS) {
                    int8_t LIdx = NewB0Plan.SlotOpIdx[0][BS];
                    if (LIdx >= 0) {
                      MachineInstr *SMI = B0Nodes[LIdx].MI;
                      B.splice(B0After, SMI->getParent(), SMI->getIterator());
                      FirstPB.Slots[BS] = SMI;
                      FirstPB.IsNopSlot[BS] = false;
                      BState.MIToBundleIdx[SMI] = 0;
                      if (SMI->isTerminator())
                        FirstPB.HasTerminator = true;
                    } else {
                      unsigned NopOpc =
                          getNopOpcodeForUnit(NewB0TI.SlotUnits[BS]);
                      MachineInstr *NewNop =
                          BuildMI(B, B0After, DebugLoc(), TII.get(NopOpc))
                              .addImm(0)
                              .addReg(IA64::P0);
                      FirstPB.Slots[BS] = NewNop;
                      FirstPB.IsNopSlot[BS] = true;
                    }
                  }
                  for (MachineInstr *OldNop : OldB0Nops)
                    OldNop->eraseFromParent();

                  // Delete the emptied PredPB from Pred.
                  PredState.MIToBundleIdx.erase(SinkMI);
                  for (unsigned PS = 0; PS < 3; ++PS)
                    if (PredPB.IsNopSlot[PS])
                      PredPB.Slots[PS]->eraseFromParent();
                  PredState.Bundles.pop_back();

                  // Update B's live-ins: remove pure defs of SinkMI (unless
                  // also read by SinkMI), then add non-reserved reads of
                  // SinkMI.
                  SmallVector<MCRegister, 4> SinkUses;
                  for (const MachineOperand &MO : SinkMI->operands()) {
                    if (MO.isReg() && MO.readsReg() && MO.getReg().isPhysical())
                      SinkUses.push_back(MO.getReg().asMCReg());
                  }
                  for (const MachineOperand &MO : SinkMI->operands()) {
                    if (MO.isReg() && MO.isDef() && MO.getReg().isPhysical()) {
                      MCRegister DReg = MO.getReg().asMCReg();
                      if (!isConstantHardwiredReg(DReg) &&
                          !MRI.isReserved(DReg) &&
                          !llvm::is_contained(SinkUses, DReg) &&
                          B.isLiveIn(DReg))
                        B.removeLiveIn(DReg);
                    }
                  }
                  for (MCRegister UReg : SinkUses) {
                    if (!isConstantHardwiredReg(UReg) &&
                        !MRI.isReserved(UReg) && !B.isLiveIn(UReg))
                      B.addLiveIn(UReg);
                  }

                  PredState.AnyReordered = true;
                  BState.AnyReordered = true;
                  notePredNopFills();
                  notePredEmptyBundlesDeleted();
                  Changed = true;
                  continue;
                }
              }
            }
          }
        }
      }
      // Case A (unconditional single-predecessor layout fallthrough) Cross-Block
      // Mid-Stop Fusion: when PredPB could not co-issue into B's FirstPB (e.g.
      // due to a RAW dependency like post-call `mov r1 = rSave` -> `addl r14 =
      // @ltoff(...), r1`), fuse PredPB + FirstPB into a single `.m;mi` / `.mi;i`
      // bundle inside B and delete PredPB (-16B, +1 full mid-stop bundle!).
      if (!PredLastHasMeta && !BState.HasLeadingEHLabel &&
          !BState.Bundles.empty() && !PredRealOps.empty() &&
          PredRealOps.size() <= 2) {
        bool AllPredOpsSafe = true;
        for (const MachineInstr *PMI : PredRealOps) {
          if (!isSafeFallthroughHoistOp(*PMI) && !isPostCallGPRestore(*PMI)) {
            AllPredOpsSafe = false;
            break;
          }
        }
        PlannedBundle &FirstPB = BState.Bundles.front();
        uint8_t FusedTmpl = 0;
        MachineInstr *FusedSlots[3] = {nullptr, nullptr, nullptr};
        if (AllPredOpsSafe &&
            tryFuseTwoStandaloneBundles(PredPB, FirstPB, FusedTmpl,
                                        FusedSlots)) {
          MachineBasicBlock::instr_iterator B0After =
              std::next(FirstPB.Slots[2]->getIterator());
          SmallVector<MachineInstr *, 3> OldB0Nops;
          for (unsigned BS = 0; BS < 3; ++BS)
            if (FirstPB.IsNopSlot[BS])
              OldB0Nops.push_back(FirstPB.Slots[BS]);

          FirstPB.Template = FusedTmpl;
          FirstPB.NumSlots = 3;
          FirstPB.HasTerminator = false;
          const IA64::TemplateInfo &FusedTI = IA64::getTemplateInfo(FusedTmpl);
          for (unsigned BS = 0; BS < 3; ++BS) {
            if (FusedSlots[BS]) {
              MachineInstr *SMI = FusedSlots[BS];
              B.splice(B0After, SMI->getParent(), SMI->getIterator());
              FirstPB.Slots[BS] = SMI;
              FirstPB.IsNopSlot[BS] = false;
              BState.MIToBundleIdx[SMI] = 0;
              if (SMI->isTerminator())
                FirstPB.HasTerminator = true;
              if (SMI->getFlag(MachineInstr::FrameDestroy))
                FirstPB.IsFrameDestroy = true;
            } else {
              unsigned NopOpc = getNopOpcodeForUnit(FusedTI.SlotUnits[BS]);
              MachineInstr *NewNop =
                  BuildMI(B, B0After, DebugLoc(), TII.get(NopOpc))
                      .addImm(0)
                      .addReg(IA64::P0);
              FirstPB.Slots[BS] = NewNop;
              FirstPB.IsNopSlot[BS] = true;
            }
          }
          for (MachineInstr *OldNop : OldB0Nops)
            OldNop->eraseFromParent();

          // Delete emptied PredPB from Pred.
          for (MachineInstr *PMI : PredRealOps)
            PredState.MIToBundleIdx.erase(PMI);
          for (unsigned PS = 0; PS < 3; ++PS)
            if (PredPB.IsNopSlot[PS])
              PredPB.Slots[PS]->eraseFromParent();
          PredState.Bundles.pop_back();

          // Update B's live-ins in reverse execution order across the moved
          // pre-stop instructions (so upward-exposed uses and killed defs are
          // exact even if two pre-stop ops have an intra-group def/use).
          const IA64::TemplateInfo &PreFusedTI =
              IA64::getTemplateInfo(FusedTmpl);
          for (int S = PreFusedTI.MidStopSlot; S >= 0; --S) {
            MachineInstr *PMI = FusedSlots[S];
            if (!PMI)
              continue;
            const uint64_t PTS = PMI->getDesc().TSFlags;
            const bool HasNonZeroQP = (extractInstQP(*PMI) != IA64::P0);
            if (!isPredicatedNonUncond(*PMI) &&
                IA64::getParallelCmpKind(PTS) == IA64::ParCmpNone) {
              for (const MachineOperand &MO : PMI->operands()) {
                if (MO.isReg() && MO.isDef() && MO.getReg().isPhysical()) {
                  MCRegister DReg = MO.getReg().asMCReg();
                  const bool IsCondFRDef = HasNonZeroQP &&
                                           IA64::isUncondPredWriter(PTS) &&
                                           IA64::FRRegClass.contains(DReg);
                  if (!IsCondFRDef && !isConstantHardwiredReg(DReg) &&
                      !MRI.isReserved(DReg) && B.isLiveIn(DReg))
                    B.removeLiveIn(DReg);
                }
              }
            }
            for (const MachineOperand &MO : PMI->operands()) {
              if (MO.isReg() && MO.readsReg() && MO.getReg().isPhysical()) {
                MCRegister UReg = MO.getReg().asMCReg();
                if (!isConstantHardwiredReg(UReg) && !MRI.isReserved(UReg) &&
                    !B.isLiveIn(UReg))
                  B.addLiveIn(UReg);
              }
            }
          }

          PredState.AnyReordered = true;
          BState.AnyReordered = true;
          notePredNopFills();
          notePredEmptyBundlesDeleted();
          if ((FusedTmpl & 0xFE) == 0x0A)
            noteMidStopFusionsMMI();
          else
            noteMidStopFusionsMII();
          Changed = true;
          continue;
        }
      }

      // Case A (unconditional single-predecessor layout fallthrough) 2-Bundle
      // Cross-Block Cycle Coalescing: when PredPB (1..3 ops) + B's standalone
      // FirstPB (1..3 ops) total 4..6 ops, move PredPB to the front of B and
      // clear its end-stop so both bundles form one 4..6-op cycle at zero
      // bundle cost (-1 full stop group, 0 extra bytes).
      if (!PredLastHasMeta && !BState.HasLeadingEHLabel &&
          !BState.Bundles.empty() && !PredRealOps.empty() &&
          (PredPB.Template & 1U) != 0 &&
          !templateHasUnit(PredPB.Template & 0xFE, IA64::UnitB)) {
        PlannedBundle &FirstPB = BState.Bundles.front();
        const IA64::TemplateInfo &FirstTI =
            IA64::getTemplateInfo(FirstPB.Template);
        bool B0HasTermDebugMeta = false;
        if (FirstPB.HasTerminator) {
          for (const RegionEmitRecord &Rec : BState.EmitRecords) {
            if (Rec.BundleStartIdx == 0 && !Rec.Metas.empty()) {
              B0HasTermDebugMeta = true;
              break;
            }
          }
        }
        if (!B0HasTermDebugMeta && !FirstPB.IsFrameSetup &&
            FirstPB.NumSlots == 3 && (FirstPB.Template & 1U) != 0 &&
            FirstTI.SlotUnits[1] != IA64::UnitL && FirstTI.MidStopSlot < 0) {
          SmallVector<MachineInstr *, 3> FirstRealOps;
          bool FirstHasNonFixedR12 = false;
          bool PairSafe = true;
          for (unsigned BS = 0; BS < 3; ++BS) {
            if (FirstPB.IsNopSlot[BS])
              continue;
            MachineInstr *BMI = FirstPB.Slots[BS];
            const uint64_t BTS = BMI->getDesc().TSFlags;
            if (isChkSPseudoOpc(BMI->getOpcode()) || IA64::isPlaceFirst(BTS) ||
                (BTS & IA64::TSFlagsPlaceStopBefore) != 0 ||
                isMemFenceOpc(BMI->getOpcode()) ||
                isSerializationOpc(BMI->getOpcode()) ||
                BMI->getFlag(MachineInstr::FrameSetup) ||
                (!BMI->isCall() && isOrderedMemoryOp(*BMI, TII))) {
              PairSafe = false;
              break;
            }
            if (BMI->getFlag(MachineInstr::FrameDestroy) &&
                BMI->definesRegister(IA64::R12, &TRI) &&
                !isFixedFrameSpRestore(*BMI))
              FirstHasNonFixedR12 = true;
            FirstRealOps.push_back(BMI);
          }
          const unsigned TotalOps =
              static_cast<unsigned>(PredRealOps.size() + FirstRealOps.size());
          if (PairSafe && !FirstRealOps.empty() && TotalOps >= 4 &&
              TotalOps <= MaxCycleOps) {
            for (const MachineInstr *PMI : PredRealOps) {
              if (extractInstQP(*PMI) != IA64::P0 ||
                  (!isSafeFallthroughHoistOp(*PMI) &&
                   !isPostCallGPRestore(*PMI)) ||
                  isOrderedMemoryOp(*PMI, TII) || isFullOrderBarrier(*PMI) ||
                  (FirstHasNonFixedR12 && PMI->mayLoadOrStore())) {
                PairSafe = false;
                break;
              }
            }
          } else {
            PairSafe = false;
          }

          if (PairSafe) {
            // Check cross-bundle memory/ALAT ordering rules requiring `;;`.
            for (const MachineInstr *PMI : PredRealOps) {
              const IA64::ALATKind PAK =
                  IA64::getALATKind(PMI->getDesc().TSFlags);
              for (const MachineInstr *BMI : FirstRealOps) {
                const IA64::ALATKind BAK =
                    IA64::getALATKind(BMI->getDesc().TSFlags);
                if (PMI->mayStore() &&
                    (BAK == IA64::ALAT_CheckClear || BAK == IA64::ALAT_CheckNC ||
                     BAK == IA64::ALAT_InvalAll ||
                     BAK == IA64::ALAT_InvalEntry ||
                     (BAK == IA64::ALAT_Alloc &&
                      PMI->mayAlias(BatchAA, *BMI, /*UseTBAA=*/true)))) {
                  PairSafe = false;
                  break;
                }
                if (PAK == IA64::ALAT_Alloc &&
                    (BMI->mayStore() || BAK == IA64::ALAT_CheckClear ||
                     BAK == IA64::ALAT_CheckNC || BAK == IA64::ALAT_InvalAll ||
                     BAK == IA64::ALAT_InvalEntry)) {
                  PairSafe = false;
                  break;
                }
                if (PMI->mayStore() && BMI->mayLoad() &&
                    areSameStackObjectOverlap(*PMI, *BMI)) {
                  PairSafe = false;
                  break;
                }
              }
              if (!PairSafe)
                break;
            }
          }

          if (PairSafe) {
            SmallVector<DAGNode, MaxCycleOps> FullNodes;
            CyclePlan FullPlan;
            FullPlan.NumBundles = 2;
            FullPlan.Templates[0] =
                static_cast<uint8_t>(PredPB.Template & 0xFE);
            FullPlan.Templates[1] = FirstPB.Template;
            FullPlan.NumSlots[0] = 3;
            FullPlan.NumSlots[1] = 3;
            for (unsigned S = 0; S < 3; ++S) {
              if (!PredPB.IsNopSlot[S]) {
                FullPlan.SlotOpIdx[0][S] = static_cast<int8_t>(FullNodes.size());
                FullNodes.push_back(makeLightweightNode(*PredPB.Slots[S]));
              } else {
                FullPlan.SlotOpIdx[0][S] = -1;
              }
            }
            for (unsigned S = 0; S < 3; ++S) {
              if (!FirstPB.IsNopSlot[S]) {
                FullPlan.SlotOpIdx[1][S] = static_cast<int8_t>(FullNodes.size());
                FullNodes.push_back(makeLightweightNode(*FirstPB.Slots[S]));
              } else {
                FullPlan.SlotOpIdx[1][S] = -1;
              }
            }
            SmallVector<const DAGNode *, MaxCycleOps> FullPtrs;
            for (const DAGNode &N : FullNodes)
              FullPtrs.push_back(&N);

            IA64MCChecker FreshChk;
            FreshChk.setItanium1(STI.isItanium1());
            if (fitsCycleDispersal(FullPtrs, FullPlan, Limits) &&
                verifyPlanInEmittedSlotOrder(FreshChk, FullPtrs, FullPlan,
                                             TII)) {
              // COMMIT: move PredPB to front of B before FirstPB with EndStop
              // cleared so both bundles issue in one 4..6-op cycle.
              MachineBasicBlock::instr_iterator BInsertBefore =
                  FirstPB.Slots[0]->getIterator();
              for (unsigned PS = 0; PS < 3; ++PS)
                B.splice(BInsertBefore, Pred, PredPB.Slots[PS]->getIterator());

              PlannedBundle MovedPB = PredPB;
              MovedPB.Template = static_cast<uint8_t>(PredPB.Template & 0xFE);
              MovedPB.RegionID = FirstPB.RegionID;
              MovedPB.HasTerminator = false;

              for (auto &KV : BState.MIToBundleIdx)
                KV.second += 1;
              for (RegionEmitRecord &Rec : BState.EmitRecords) {
                Rec.BundleStartIdx += 1;
                Rec.BundleEndIdx += 1;
              }
              for (MachineInstr *PMI : PredRealOps) {
                PredState.MIToBundleIdx.erase(PMI);
                BState.MIToBundleIdx[PMI] = 0;
              }
              BState.Bundles.insert(BState.Bundles.begin(), MovedPB);
              PredState.Bundles.pop_back();

              // Update B's live-ins in reverse slot order across moved ops.
              for (int PI = static_cast<int>(PredRealOps.size()) - 1; PI >= 0;
                   --PI) {
                MachineInstr *PMI = PredRealOps[PI];
                if (!isPredicatedNonUncond(*PMI) &&
                    IA64::getParallelCmpKind(PMI->getDesc().TSFlags) ==
                        IA64::ParCmpNone) {
                  for (const MachineOperand &MO : PMI->operands()) {
                    if (MO.isReg() && MO.isDef() && MO.getReg().isPhysical()) {
                      MCRegister DReg = MO.getReg().asMCReg();
                      if (!isConstantHardwiredReg(DReg) &&
                          !MRI.isReserved(DReg) && B.isLiveIn(DReg))
                        B.removeLiveIn(DReg);
                    }
                  }
                }
                for (const MachineOperand &MO : PMI->operands()) {
                  if (MO.isReg() && MO.readsReg() && MO.getReg().isPhysical()) {
                    MCRegister UReg = MO.getReg().asMCReg();
                    if (!isConstantHardwiredReg(UReg) &&
                        !MRI.isReserved(UReg) && !B.isLiveIn(UReg))
                      B.addLiveIn(UReg);
                  }
                }
              }

              PredState.AnyReordered = true;
              BState.AnyReordered = true;
              notePredNopFills();
              Changed = true;
              continue;
            }
          }
        }
      }
    }

    if (countOpenNonBNopSlots(PredPB) == 0)
      continue;

    // Try hoisting up to 2 leading ops from B's first bundle into PredPB.
    bool AnyHoistedFromB = false;
    for (unsigned Attempt = 0; Attempt < 2; ++Attempt) {
      if (BState.Bundles.empty() || countOpenNonBNopSlots(PredPB) == 0)
        break;
      PlannedBundle &FirstPB = BState.Bundles.front();
      if (FirstPB.IsFrameSetup || FirstPB.IsFrameDestroy ||
          FirstPB.NumSlots != 3)
        break;
      const IA64::TemplateInfo &FirstTI =
          IA64::getTemplateInfo(FirstPB.Template);
      if (FirstTI.SlotUnits[1] == IA64::UnitL)
        break;
      // Collect any registers checked by chk.s in B's first cycle so we never
      // hoist chk.s itself, anything after chk.s in FirstPB, or any op
      // touching a checked register.
      SmallVector<MCRegister, 2> FirstCycleChkRegs;
      auto recordChkReg = [&](const MachineInstr &CMI) {
        if (CMI.getNumOperands() >= 1 && CMI.getOperand(0).isReg() &&
            CMI.getOperand(0).getReg().isPhysical())
          FirstCycleChkRegs.push_back(CMI.getOperand(0).getReg().asMCReg());
      };
      unsigned FirstGroupEnd =
          (FirstTI.MidStopSlot >= 0)
              ? static_cast<unsigned>(FirstTI.MidStopSlot + 1)
              : 3U;
      for (unsigned S = 0; S < FirstGroupEnd; ++S) {
        if (!FirstPB.IsNopSlot[S] &&
            isChkSPseudoOpc(FirstPB.Slots[S]->getOpcode())) {
          recordChkReg(*FirstPB.Slots[S]);
          FirstGroupEnd = S;
          break;
        }
      }
      if (BState.Bundles.size() >= 2 && (FirstPB.Template & 1U) == 0) {
        const PlannedBundle &SecPB = BState.Bundles[1];
        for (unsigned S = 0; S < SecPB.NumSlots; ++S) {
          if (!SecPB.IsNopSlot[S] &&
              isChkSPseudoOpc(SecPB.Slots[S]->getOpcode()))
            recordChkReg(*SecPB.Slots[S]);
        }
      }
      if (FirstGroupEnd == 0)
        break;

      SmallVector<MachineInstr *, 3> EarlierUnhoisted;
      bool HoistedOne = false;

      for (unsigned S = 0; S < FirstGroupEnd; ++S) {
        if (FirstPB.IsNopSlot[S])
          continue;
        MachineInstr *CandMI = FirstPB.Slots[S];

        bool TouchesChkReg = false;
        for (MCRegister ChkR : FirstCycleChkRegs) {
          if (CandMI->readsRegister(ChkR, &TRI) ||
              CandMI->modifiesRegister(ChkR, &TRI)) {
            TouchesChkReg = true;
            break;
          }
        }
        if (TouchesChkReg) {
          EarlierUnhoisted.push_back(CandMI);
          continue;
        }

        // Verify CandMI does not conflict with earlier unhoisted ops in B0.
        bool ConflictsEarlier = false;
        for (const MachineInstr *EarlyMI : EarlierUnhoisted) {
          if (opsConflictForHoist(*EarlyMI, *CandMI, TRI, BatchAA)) {
            ConflictsEarlier = true;
            break;
          }
        }
        if (ConflictsEarlier) {
          EarlierUnhoisted.push_back(CandMI);
          continue;
        }

        // Check Case A vs Case B instruction safety. Across a leading EH_LABEL
        // in B, only pure non-trapping register ALU ops may hoist.
        MCRegister SpecDefReg;
        if (IsSpeculativeCondBr) {
          if (!isPureSpeculativeHoistOp(*CandMI, MRI, SpecDefReg) ||
              !LiveInTarget.available(SpecDefReg)) {
            EarlierUnhoisted.push_back(CandMI);
            continue;
          }
        } else if (BState.HasLeadingEHLabel) {
          if (!isPureSpeculativeHoistOp(*CandMI, MRI, SpecDefReg)) {
            EarlierUnhoisted.push_back(CandMI);
            continue;
          }
        } else {
          if (!isSafeFallthroughHoistOp(*CandMI)) {
            EarlierUnhoisted.push_back(CandMI);
            continue;
          }
        }

        // Build candidate full-cycle node list for Pred's final cycle
        // (PredPrevPB if 2-bundle + PredPB existing real ops + CandMI) and
        // check both fitsCycleDispersal and IA64MCChecker in exact slot order!
        SmallVector<DAGNode, 6> PrevNodes;
        SmallVector<int8_t, 3> PrevSlotMap(3, -1);
        bool PrevPostMid = false;
        if (PredPrevPB) {
          const IA64::TemplateInfo &PrevTI =
              IA64::getTemplateInfo(PredPrevPB->Template);
          unsigned PStart =
              (PrevTI.MidStopSlot >= 0)
                  ? static_cast<unsigned>(PrevTI.MidStopSlot + 1)
                  : 0U;
          PrevPostMid = (PrevTI.MidStopSlot >= 0);
          for (unsigned PS = PStart; PS < PredPrevPB->NumSlots; ++PS) {
            if (!PredPrevPB->IsNopSlot[PS]) {
              PrevSlotMap[PS] = static_cast<int8_t>(PrevNodes.size());
              PrevNodes.push_back(makeLightweightNode(*PredPrevPB->Slots[PS]));
            }
          }
        }

        // Collect PredPB's existing real ops (separating non-branch from
        // branch) and append CandMI BEFORE any trailing branch so B stays in
        // Slot 2 and CandMI executes after existing non-branch ops.
        SmallVector<DAGNode, 4> CurBdlNodes;
        SmallVector<DAGNode, 1> CurBrNodes;
        for (unsigned PS = 0; PS < 3; ++PS) {
          if (PredPB.IsNopSlot[PS])
            continue;
          DAGNode N = makeLightweightNode(*PredPB.Slots[PS]);
          if (N.IsRealBranch)
            CurBrNodes.push_back(std::move(N));
          else
            CurBdlNodes.push_back(std::move(N));
        }
        DAGNode CandNode = makeLightweightNode(*CandMI);

        // In Case A, if CandMI accesses memory, ensure no aliasing memory op
        // in Pred's final cycle conflicts with hoisting.
        if (CandMI->mayLoadOrStore()) {
          bool MemConflict = false;
          auto checkMemList = [&](ArrayRef<DAGNode> List) {
            for (const DAGNode &PN : List) {
              if (PN.MI->mayLoadOrStore() &&
                  (PN.MI->mayStore() || CandMI->mayStore()) &&
                  PN.MI->mayAlias(BatchAA, *CandMI, /*UseTBAA=*/true)) {
                MemConflict = true;
                return;
              }
            }
          };
          checkMemList(PrevNodes);
          checkMemList(CurBdlNodes);
          if (MemConflict) {
            EarlierUnhoisted.push_back(CandMI);
            continue;
          }
        }

        CurBdlNodes.push_back(std::move(CandNode));
        for (DAGNode &BN : CurBrNodes)
          CurBdlNodes.push_back(std::move(BN));

        if (PrevNodes.size() + CurBdlNodes.size() > MaxCycleOps ||
            CurBdlNodes.size() > 3) {
          EarlierUnhoisted.push_back(CandMI);
          continue;
        }

        // Solve single-bundle template for PredPB with CandMI added (preserving
        // exact order of PredPB's ops so no new intra-bundle WAR/RAW arises).
        SmallVector<const DAGNode *, 3> BdlPtrs;
        for (const DAGNode &N : CurBdlNodes)
          BdlPtrs.push_back(&N);
        std::array<uint8_t, MaxCycleOps> ExactMask;
        ExactMask.fill(0);
        for (unsigned I = 0; I < BdlPtrs.size(); ++I)
          ExactMask[I] = static_cast<uint8_t>((1U << I) - 1U);

        CyclePlan NewLastPlan;
        if (!tryAssignTwoBundleTemplates(BdlPtrs, ExactMask, Limits,
                                         NewLastPlan,
                                         /*AllowTwoBundles=*/false,
                                         /*AllowMultiBranch=*/false)) {
          EarlierUnhoisted.push_back(CandMI);
          continue;
        }

        // Verify combined 1- or 2-bundle dispersal for Pred's final cycle.
        SmallVector<const DAGNode *, MaxCycleOps> FullCyclePtrs;
        for (const DAGNode &N : PrevNodes)
          FullCyclePtrs.push_back(&N);
        for (const DAGNode &N : CurBdlNodes)
          FullCyclePtrs.push_back(&N);

        CyclePlan FullPlan;
        if (PredPrevPB) {
          FullPlan.NumBundles = 2;
          FullPlan.Templates[0] = PredPrevPB->Template;
          FullPlan.Templates[1] = NewLastPlan.Templates[0];
          FullPlan.NumSlots[0] = PredPrevPB->NumSlots;
          FullPlan.NumSlots[1] = NewLastPlan.NumSlots[0];
          for (unsigned PS = 0; PS < 3; ++PS) {
            FullPlan.SlotOpIdx[0][PS] = PrevSlotMap[PS];
            int8_t LIdx = NewLastPlan.SlotOpIdx[0][PS];
            FullPlan.SlotOpIdx[1][PS] =
                (LIdx >= 0) ? static_cast<int8_t>(PrevNodes.size() + LIdx) : -1;
          }
        } else {
          FullPlan = NewLastPlan;
        }

        if (!fitsCycleDispersal(FullCyclePtrs, FullPlan, Limits, PrevPostMid)) {
          EarlierUnhoisted.push_back(CandMI);
          continue;
        }

        // Authoritative IA64MCChecker check from a fresh (zero-mutex) state to
        // guarantee 100% DV safety with llvm-ias -N so.
        IA64MCChecker FreshChecker;
        FreshChecker.setItanium1(STI.isItanium1());
        if (!verifyPlanInEmittedSlotOrder(FreshChecker, FullCyclePtrs, FullPlan,
                                          TII)) {
          EarlierUnhoisted.push_back(CandMI);
          continue;
        }

        // COMMIT HOIST!
        // 1. Replace CandMI's slot in B's FirstPB with a canonical NOP.
        IA64::UnitKind OldUnit = FirstTI.SlotUnits[S];
        MachineInstr *RepNop =
            BuildMI(B, CandMI->getIterator(), DebugLoc(),
                    TII.get(getNopOpcodeForUnit(OldUnit)))
                .addImm(0)
                .addReg(IA64::P0);
        FirstPB.Slots[S] = RepNop;
        FirstPB.IsNopSlot[S] = true;
        BState.MIToBundleIdx.erase(CandMI);

        // 2. Rebuild PredPB in Pred at its exact insertion point, erasing its
        //    old synthetic NOPs and splicing real ops + new NOPs cleanly.
        MachineBasicBlock::instr_iterator PredAfter =
            std::next(PredPB.Slots[2]->getIterator());
        SmallVector<MachineInstr *, 3> OldPredNops;
        for (unsigned PS = 0; PS < 3; ++PS)
          if (PredPB.IsNopSlot[PS])
            OldPredNops.push_back(PredPB.Slots[PS]);

        PredPB.Template = NewLastPlan.Templates[0];
        PredPB.NumSlots = 3;
        PredPB.HasTerminator = false;
        const IA64::TemplateInfo &NewTI =
            IA64::getTemplateInfo(PredPB.Template);
        const unsigned PredLastBIdx =
            static_cast<unsigned>(PredState.Bundles.size() - 1);

        for (unsigned PS = 0; PS < 3; ++PS) {
          int8_t LIdx = NewLastPlan.SlotOpIdx[0][PS];
          if (LIdx >= 0) {
            MachineInstr *SlotMI = CurBdlNodes[LIdx].MI;
            Pred->splice(PredAfter, SlotMI->getParent(), SlotMI->getIterator());
            PredPB.Slots[PS] = SlotMI;
            PredPB.IsNopSlot[PS] = false;
            PredState.MIToBundleIdx[SlotMI] = PredLastBIdx;
            if (SlotMI->isTerminator())
              PredPB.HasTerminator = true;
          } else {
            unsigned NopOpc = getNopOpcodeForUnit(NewTI.SlotUnits[PS]);
            MachineInstr *NewNop =
                BuildMI(*Pred, PredAfter, DebugLoc(), TII.get(NopOpc))
                    .addImm(0)
                    .addReg(IA64::P0);
            PredPB.Slots[PS] = NewNop;
            PredPB.IsNopSlot[PS] = true;
          }
        }
        for (MachineInstr *OldNop : OldPredNops)
          OldNop->eraseFromParent();

        // 3. Update B's live-ins for any physical register defined by CandMI.
        for (const MachineOperand &MO : CandMI->operands()) {
          if (MO.isReg() && MO.isDef() && !MO.isDead() &&
              MO.getReg().isPhysical()) {
            MCRegister DefReg = MO.getReg().asMCReg();
            if (!isConstantHardwiredReg(DefReg) && !MRI.isReserved(DefReg) &&
                !B.isLiveIn(DefReg))
              B.addLiveIn(DefReg);
          }
        }

        // 4. Clean up orphaned mid-stop on B's FirstPB if hoisting emptied its
        //    pre-stop half (e.g. `.m;mi nop.m ;; ld ; nop.i` -> `.mmi ld ; ...`),
        //    verifying 2-bundle dispersal if FirstPB continues into SecondPB.
        if (FirstTI.MidStopSlot >= 0) {
          bool PreStopEmpty = true;
          for (int PS = 0; PS <= FirstTI.MidStopSlot; ++PS)
            if (!FirstPB.IsNopSlot[PS])
              PreStopEmpty = false;
          if (PreStopEmpty) {
            uint8_t ClearedTmpl =
                static_cast<uint8_t>(FirstPB.Template & static_cast<uint8_t>(~2U));
            bool CanClearMidStop = ((FirstPB.Template & 1U) != 0);
            if (!CanClearMidStop && BState.Bundles.size() >= 2) {
              const PlannedBundle &SecPB = BState.Bundles[1];
              const IA64::TemplateInfo &SecTI =
                  IA64::getTemplateInfo(SecPB.Template);
              SmallVector<DAGNode, 6> DispNodes;
              CyclePlan DispPlan;
              DispPlan.NumBundles = 2;
              DispPlan.Templates[0] = ClearedTmpl;
              DispPlan.Templates[1] = SecPB.Template;
              DispPlan.NumSlots[0] = FirstPB.NumSlots;
              DispPlan.NumSlots[1] = SecPB.NumSlots;
              for (unsigned DS = 0; DS < 3; ++DS) {
                if (!FirstPB.IsNopSlot[DS]) {
                  DispPlan.SlotOpIdx[0][DS] =
                      static_cast<int8_t>(DispNodes.size());
                  DispNodes.push_back(makeLightweightNode(*FirstPB.Slots[DS]));
                } else {
                  DispPlan.SlotOpIdx[0][DS] = -1;
                }
              }
              unsigned SecEnd =
                  (SecTI.MidStopSlot >= 0)
                      ? static_cast<unsigned>(SecTI.MidStopSlot + 1)
                      : SecPB.NumSlots;
              for (unsigned DS = 0; DS < 3; ++DS) {
                if (DS < SecEnd && !SecPB.IsNopSlot[DS]) {
                  DispPlan.SlotOpIdx[1][DS] =
                      static_cast<int8_t>(DispNodes.size());
                  DispNodes.push_back(makeLightweightNode(*SecPB.Slots[DS]));
                } else {
                  DispPlan.SlotOpIdx[1][DS] = -1;
                }
              }
              SmallVector<const DAGNode *, 6> DispPtrs;
              for (const DAGNode &DN : DispNodes)
                DispPtrs.push_back(&DN);
              CanClearMidStop =
                  DispPtrs.size() <= MaxCycleOps &&
                  fitsCycleDispersal(DispPtrs, DispPlan, Limits);
            }
            if (CanClearMidStop) {
              // Clear bit 1: 0x0A->0x08, 0x0B->0x09 (.mmi), 0x02->0x00,
              // 0x03->0x01 (.mii), preserving exact slot units.
              FirstPB.Template = ClearedTmpl;
              if ((FirstPB.Template & 0xFE) == 0x08 && FirstPB.IsNopSlot[0] &&
                  !FirstPB.IsNopSlot[1]) {
                B.splice(FirstPB.Slots[0]->getIterator(), &B,
                         FirstPB.Slots[1]->getIterator());
                std::swap(FirstPB.Slots[0], FirstPB.Slots[1]);
                std::swap(FirstPB.IsNopSlot[0], FirstPB.IsNopSlot[1]);
              }
            }
          }
        }

        // 5. If hoisting emptied B's FirstPB completely, delete the empty
        //    bundle and stop hoisting from B (never cross from an emptied
        //    bundle into a subsequent bundle that may follow an intervening
        //    barrier/INLINEASM/EH_LABEL/meta). Otherwise if FirstPB continues
        //    into SecondPB (2-bundle cycle) and total remaining ops <= 3,
        //    compact them into 1 bundle!
        bool EmptiedFirstPB = false;
        bool FirstPBEmpty =
            FirstPB.IsNopSlot[0] && FirstPB.IsNopSlot[1] && FirstPB.IsNopSlot[2];
        if (FirstPBEmpty) {
          EmptiedFirstPB = true;
          bool CanDelete = !(BState.HasLeadingEHLabel && BState.Bundles.size() <= 1);
          for (const RegionEmitRecord &Rec : BState.EmitRecords) {
            if (Rec.BundleStartIdx == 0 && Rec.BundleEndIdx <= 1 &&
                !Rec.Metas.empty()) {
              CanDelete = false;
              break;
            }
          }
          if (CanDelete) {
            for (unsigned DS = 0; DS < 3; ++DS)
              FirstPB.Slots[DS]->eraseFromParent();
            BState.Bundles.erase(BState.Bundles.begin());
            for (auto &KV : BState.MIToBundleIdx)
              if (KV.second > 0)
                --KV.second;
            for (RegionEmitRecord &Rec : BState.EmitRecords) {
              if (Rec.BundleStartIdx > 0)
                --Rec.BundleStartIdx;
              if (Rec.BundleEndIdx > 0)
                --Rec.BundleEndIdx;
            }
            notePredEmptyBundlesDeleted();
          }
        } else if (BState.Bundles.size() >= 2 &&
                   (FirstPB.Template & 1U) == 0 &&
                   IA64::getTemplateInfo(FirstPB.Template).MidStopSlot < 0) {
          PlannedBundle &SecondPB = BState.Bundles[1];
          const IA64::TemplateInfo &SecTI =
              IA64::getTemplateInfo(SecondPB.Template);
          if (!SecondPB.IsFrameSetup && !SecondPB.IsFrameDestroy &&
              SecondPB.NumSlots == 3 && SecTI.SlotUnits[1] != IA64::UnitL &&
              SecTI.MidStopSlot < 0) {
            SmallVector<DAGNode, 6> CombNodes;
            for (unsigned CS = 0; CS < 3; ++CS)
              if (!FirstPB.IsNopSlot[CS])
                CombNodes.push_back(makeLightweightNode(*FirstPB.Slots[CS]));
            for (unsigned CS = 0; CS < 3; ++CS)
              if (!SecondPB.IsNopSlot[CS])
                CombNodes.push_back(makeLightweightNode(*SecondPB.Slots[CS]));
            if (!CombNodes.empty() && CombNodes.size() <= 3) {
              SmallVector<const DAGNode *, 3> CombPtrs;
              for (const DAGNode &CN : CombNodes)
                CombPtrs.push_back(&CN);
              std::array<uint8_t, MaxCycleOps> CombMask;
              CombMask.fill(0);
              for (unsigned I = 0; I < CombPtrs.size(); ++I)
                CombMask[I] = static_cast<uint8_t>((1U << I) - 1U);
              CyclePlan CompactPlan;
              if (tryAssignTwoBundleTemplates(CombPtrs, CombMask, Limits,
                                              CompactPlan,
                                              /*AllowTwoBundles=*/false,
                                              /*AllowMultiBranch=*/true)) {
                IA64MCChecker CmpChk;
                CmpChk.setItanium1(STI.isItanium1());
                if (verifyPlanInEmittedSlotOrder(CmpChk, CombPtrs, CompactPlan,
                                                 TII)) {
                  MachineBasicBlock::instr_iterator AfterSec =
                      std::next(SecondPB.Slots[2]->getIterator());
                  SmallVector<MachineInstr *, 6> OldNops;
                  for (unsigned CS = 0; CS < 3; ++CS) {
                    if (FirstPB.IsNopSlot[CS])
                      OldNops.push_back(FirstPB.Slots[CS]);
                    if (SecondPB.IsNopSlot[CS])
                      OldNops.push_back(SecondPB.Slots[CS]);
                  }
                  uint8_t EndStopBit = SecondPB.Template & 1U;
                  FirstPB.Template = static_cast<uint8_t>(
                      (CompactPlan.Templates[0] & 0xFE) | EndStopBit);
                  FirstPB.NumSlots = 3;
                  FirstPB.HasTerminator = false;
                  const IA64::TemplateInfo &CmpTI =
                      IA64::getTemplateInfo(FirstPB.Template);
                  for (unsigned CS = 0; CS < 3; ++CS) {
                    int8_t CIdx = CompactPlan.SlotOpIdx[0][CS];
                    if (CIdx >= 0) {
                      MachineInstr *SMI = CombNodes[CIdx].MI;
                      B.splice(AfterSec, &B, SMI->getIterator());
                      FirstPB.Slots[CS] = SMI;
                      FirstPB.IsNopSlot[CS] = false;
                      BState.MIToBundleIdx[SMI] = 0;
                      if (SMI->isTerminator())
                        FirstPB.HasTerminator = true;
                    } else {
                      unsigned NopOpc =
                          getNopOpcodeForUnit(CmpTI.SlotUnits[CS]);
                      MachineInstr *NewNop =
                          BuildMI(B, AfterSec, DebugLoc(), TII.get(NopOpc))
                              .addImm(0)
                              .addReg(IA64::P0);
                      FirstPB.Slots[CS] = NewNop;
                      FirstPB.IsNopSlot[CS] = true;
                    }
                  }
                  for (MachineInstr *ON : OldNops)
                    ON->eraseFromParent();
                  BState.Bundles.erase(BState.Bundles.begin() + 1);
                  for (auto &KV : BState.MIToBundleIdx)
                    if (KV.second > 1)
                      --KV.second;
                  for (RegionEmitRecord &Rec : BState.EmitRecords) {
                    if (Rec.BundleStartIdx > 1)
                      --Rec.BundleStartIdx;
                    if (Rec.BundleEndIdx > 1)
                      --Rec.BundleEndIdx;
                  }
                  notePredEmptyBundlesDeleted();
                }
              }
            }
          }
        }

        PredState.AnyReordered = true;
        BState.AnyReordered = true;
        notePredNopFills();
        Changed = true;
        AnyHoistedFromB = true;
        HoistedOne = !EmptiedFirstPB;
        break;
      }

      if (!HoistedOne)
        break;
    }

    // Post-hoist intra-MBB mid-stop re-fusion: if hoisting left B's FirstPB as
    // a sparse standalone bundle (e.g., after stripping the pre-stop op of a
    // `.m;mi` bundle), re-fuse B.Bundles[0] + B.Bundles[1] into 1 mid-stop
    // bundle when they belong to the same scheduling region with no pinned meta.
    if (AnyHoistedFromB && BState.Bundles.size() >= 2) {
      PlannedBundle &B0 = BState.Bundles[0];
      PlannedBundle &B1 = BState.Bundles[1];
      bool HasMetaBetweenB0B1 = false;
      for (const RegionEmitRecord &Rec : BState.EmitRecords) {
        if (Rec.BundleStartIdx <= 1 && !Rec.Metas.empty()) {
          for (const PendingMeta &PM : Rec.Metas) {
            if (PM.MI->isImplicitDef() || PM.MI->isCFIInstruction()) {
              HasMetaBetweenB0B1 = true;
              break;
            }
          }
        }
        if (HasMetaBetweenB0B1)
          break;
      }
      uint8_t ReFusedTmpl = 0;
      MachineInstr *ReFusedSlots[3] = {nullptr, nullptr, nullptr};
      if (!HasMetaBetweenB0B1 && B0.RegionID == B1.RegionID &&
          tryFuseTwoStandaloneBundles(B0, B1, ReFusedTmpl, ReFusedSlots)) {
        MachineBasicBlock::instr_iterator AfterB1 =
            std::next(B1.Slots[2]->getIterator());
        SmallVector<MachineInstr *, 6> OldNops;
        for (unsigned S = 0; S < 3; ++S) {
          if (B0.IsNopSlot[S])
            OldNops.push_back(B0.Slots[S]);
          if (B1.IsNopSlot[S])
            OldNops.push_back(B1.Slots[S]);
        }
        B0.Template = ReFusedTmpl;
        B0.NumSlots = 3;
        B0.HasTerminator = false;
        B0.IsFrameDestroy |= B1.IsFrameDestroy;
        const IA64::TemplateInfo &ReTI = IA64::getTemplateInfo(ReFusedTmpl);
        for (unsigned S = 0; S < 3; ++S) {
          if (ReFusedSlots[S]) {
            MachineInstr *SMI = ReFusedSlots[S];
            B.splice(AfterB1, &B, SMI->getIterator());
            B0.Slots[S] = SMI;
            B0.IsNopSlot[S] = false;
            BState.MIToBundleIdx[SMI] = 0;
            if (SMI->isTerminator())
              B0.HasTerminator = true;
          } else {
            unsigned NopOpc = getNopOpcodeForUnit(ReTI.SlotUnits[S]);
            MachineInstr *NewNop =
                BuildMI(B, AfterB1, DebugLoc(), TII.get(NopOpc))
                    .addImm(0)
                    .addReg(IA64::P0);
            B0.Slots[S] = NewNop;
            B0.IsNopSlot[S] = true;
          }
        }
        for (MachineInstr *ON : OldNops)
          ON->eraseFromParent();
        BState.Bundles.erase(BState.Bundles.begin() + 1);
        for (auto &KV : BState.MIToBundleIdx)
          if (KV.second > 1)
            --KV.second;
        for (RegionEmitRecord &Rec : BState.EmitRecords) {
          if (Rec.BundleStartIdx > 1)
            --Rec.BundleStartIdx;
          if (Rec.BundleEndIdx > 1)
            --Rec.BundleEndIdx;
        }
        notePredEmptyBundlesDeleted();
        if ((ReFusedTmpl & 0xFE) == 0x0A)
          noteMidStopFusionsMMI();
        else
          noteMidStopFusionsMII();
      }
    }
  }

  return Changed;
}


bool IA64VLIWBundlerScheduler::postBundlePrefetchLoops(
    DenseMap<MachineBasicBlock *, MBBScheduleState> &MBBStates) {
  if (OptNone || !MRI.tracksLiveness() || !MLI)
    return false;

  // Candidate volatile scratch GR pool (non-argument, non-return, non-stacked).
  static constexpr std::array<MCRegister, 20> ScratchGRPool = {
      IA64::R14, IA64::R15, IA64::R16, IA64::R17, IA64::R18,
      IA64::R19, IA64::R20, IA64::R21, IA64::R22, IA64::R23,
      IA64::R24, IA64::R25, IA64::R26, IA64::R27, IA64::R28,
      IA64::R29, IA64::R30, IA64::R31, IA64::R2,  IA64::R3};
  constexpr uint32_t AllScratchMask = (1U << ScratchGRPool.size()) - 1U;
  constexpr unsigned MaxPrefetchesPerLoop = 2;

  struct FlatSlotInfo {
    unsigned BIdx = 0;
    unsigned Slot = 0;
    unsigned CycleIdx = 0;
    uint32_t RegionID = 0;
    IA64::UnitKind SlotUnit = IA64::UnitNone;
  };

  struct CycleSpan {
    uint32_t RegionID = 0;
    unsigned NumBundles = 0;
    unsigned BundleIdxs[MaxCycleBundles] = {0, 0};
    unsigned SlotBegin[MaxCycleBundles] = {0, 0};
    unsigned SlotEnd[MaxCycleBundles] = {0, 0};
    unsigned FlatStart = 0;
    unsigned FlatEnd = 0;
    bool Bundle0PostMidStop = false;
    bool HasUnsafeOp = false;
    bool HasTerminator = false;
  };

  struct StrideStream {
    MCRegister PtrReg;
    int64_t Stride = 0;
    bool IsWrite = false;
    unsigned CycleIdx = 0;
    uint32_t RegionID = 0;
  };

  auto buildCycles = [&](const MBBScheduleState &State,
                         SmallVectorImpl<FlatSlotInfo> &FlatSlots,
                         SmallVectorImpl<CycleSpan> &Cycles) {
    FlatSlots.clear();
    Cycles.clear();
    if (State.Bundles.empty())
      return;

    auto startCycle = [&](uint32_t RegID, unsigned FlatPos) -> unsigned {
      CycleSpan CS;
      CS.RegionID = RegID;
      CS.FlatStart = FlatPos;
      CS.FlatEnd = FlatPos;
      Cycles.push_back(CS);
      return static_cast<unsigned>(Cycles.size() - 1);
    };

    auto markBundleHazards = [&](CycleSpan &CS, const PlannedBundle &PB) {
      if (PB.IsFrameSetup || PB.IsFrameDestroy || PB.NumSlots != 3) {
        CS.HasUnsafeOp = true;
        return;
      }
      const IA64::TemplateInfo &TI = IA64::getTemplateInfo(PB.Template);
      if (TI.SlotUnits[1] == IA64::UnitL) {
        CS.HasUnsafeOp = true;
        return;
      }
      if (PB.HasTerminator)
        CS.HasTerminator = true;
      for (unsigned S = 0; S < PB.NumSlots; ++S) {
        if (PB.IsNopSlot[S])
          continue;
        const MachineInstr &MI = *PB.Slots[S];
        const unsigned Opc = MI.getOpcode();
        const uint64_t TS = MI.getDesc().TSFlags;
        if (isChkSOrChkA(MI) || MI.isCall() || MI.getDesc().isTrap() ||
            isMemFenceOpc(Opc) || isSerializationOpc(Opc) ||
            Opc == IA64::ALLOC || IA64::isModSchedBranch(TS)) {
          CS.HasUnsafeOp = true;
        }
        if (MI.isBranch() || MI.isReturn() || MI.isTerminator())
          CS.HasTerminator = true;
      }
    };

    auto appendBundleSlice = [&](CycleSpan &CS, unsigned BIdx, unsigned BeginS,
                                 unsigned EndS, bool PostMid) {
      if (CS.NumBundles >= MaxCycleBundles) {
        CS.HasUnsafeOp = true;
        return;
      }
      if (CS.NumBundles == 0)
        CS.Bundle0PostMidStop = PostMid;
      CS.BundleIdxs[CS.NumBundles] = BIdx;
      CS.SlotBegin[CS.NumBundles] = BeginS;
      CS.SlotEnd[CS.NumBundles] = EndS;
      ++CS.NumBundles;
      markBundleHazards(CS, State.Bundles[BIdx]);
    };

    unsigned CurC = startCycle(State.Bundles[0].RegionID, 0);
    bool CycleOpen = false;

    for (unsigned BIdx = 0, E = State.Bundles.size(); BIdx < E; ++BIdx) {
      const PlannedBundle &PB = State.Bundles[BIdx];
      const IA64::TemplateInfo &TI = IA64::getTemplateInfo(PB.Template);
      if (CycleOpen && Cycles[CurC].RegionID != PB.RegionID) {
        CurC = startCycle(PB.RegionID, static_cast<unsigned>(FlatSlots.size()));
        CycleOpen = false;
      }
      if (!CycleOpen) {
        Cycles[CurC].RegionID = PB.RegionID;
        Cycles[CurC].FlatStart = static_cast<unsigned>(FlatSlots.size());
        CycleOpen = true;
      }

      if (PB.NumSlots == 3 && TI.MidStopSlot >= 0) {
        unsigned MidEnd = static_cast<unsigned>(TI.MidStopSlot + 1);
        appendBundleSlice(Cycles[CurC], BIdx, 0, MidEnd, false);
        for (unsigned S = 0; S < MidEnd; ++S)
          FlatSlots.push_back({BIdx, S, CurC, PB.RegionID, TI.SlotUnits[S]});
        Cycles[CurC].FlatEnd = static_cast<unsigned>(FlatSlots.size());

        // Start post-mid-stop cycle.
        CurC = startCycle(PB.RegionID, static_cast<unsigned>(FlatSlots.size()));
        appendBundleSlice(Cycles[CurC], BIdx, MidEnd, 3, true);
        for (unsigned S = MidEnd; S < 3; ++S)
          FlatSlots.push_back({BIdx, S, CurC, PB.RegionID, TI.SlotUnits[S]});
        Cycles[CurC].FlatEnd = static_cast<unsigned>(FlatSlots.size());
      } else {
        appendBundleSlice(Cycles[CurC], BIdx, 0, PB.NumSlots, false);
        for (unsigned S = 0; S < PB.NumSlots; ++S)
          FlatSlots.push_back({BIdx, S, CurC, PB.RegionID, TI.SlotUnits[S]});
        Cycles[CurC].FlatEnd = static_cast<unsigned>(FlatSlots.size());
      }

      if ((PB.Template & 1U) != 0 && BIdx + 1 < E) {
        CurC = startCycle(State.Bundles[BIdx + 1].RegionID,
                          static_cast<unsigned>(FlatSlots.size()));
        CycleOpen = false;
      }
    }
  };

  auto computeLivenessAndDefs =
      [&](const MachineBasicBlock &MBB, const MBBScheduleState &State,
          ArrayRef<FlatSlotInfo> FlatSlots,
          SmallVectorImpl<uint32_t> &ScratchBusyAtSlot,
          SmallVectorImpl<std::array<uint64_t, 2>> &DefinedGRAtSlot,
          SmallVectorImpl<std::array<uint64_t, 2>> &LiveGRBeforeSlot) {
        const unsigned NumFlat = static_cast<unsigned>(FlatSlots.size());
        ScratchBusyAtSlot.assign(NumFlat, AllScratchMask);
        DefinedGRAtSlot.assign(NumFlat, {0ULL, 0ULL});
        LiveGRBeforeSlot.assign(NumFlat, {0ULL, 0ULL});

        DenseMap<const MachineInstr *, unsigned> MIToFlat;
        MIToFlat.reserve(NumFlat * 2);
        for (unsigned F = 0; F < NumFlat; ++F) {
          const PlannedBundle &PB = State.Bundles[FlatSlots[F].BIdx];
          MIToFlat[PB.Slots[FlatSlots[F].Slot]] = F;
        }

        // Forward pass: track defined physical GRs (r0..r127) from MBB live-ins.
        // Skip parked meta/debug/transient instructions (e.g. IMPLICIT_DEF /
        // KILL parked at RunEnd until finalizeMBB re-attaches them).
        std::array<uint64_t, 2> DefGR = {0ULL, 0ULL};
        auto setDefGR = [&](MCRegister R) {
          if (R >= IA64::R0 && R <= IA64::R127) {
            unsigned Idx = static_cast<unsigned>(R - IA64::R0);
            DefGR[Idx >> 6] |= (1ULL << (Idx & 63U));
          }
        };
        auto clearDefGR = [&](MCRegister R) {
          if (R >= IA64::R1 && R <= IA64::R127) {
            unsigned Idx = static_cast<unsigned>(R - IA64::R0);
            DefGR[Idx >> 6] &= ~(1ULL << (Idx & 63U));
          }
        };
        setDefGR(IA64::R0);
        setDefGR(IA64::R1);
        setDefGR(IA64::R12);
        setDefGR(IA64::R13);
        for (const MachineBasicBlock::RegisterMaskPair &LI : MBB.liveins())
          setDefGR(LI.PhysReg);

        for (const MachineInstr &MI : MBB) {
          auto ItF = MIToFlat.find(&MI);
          if (ItF != MIToFlat.end())
            DefinedGRAtSlot[ItF->second] = DefGR;
          if (MI.isDebugInstr() || MI.isMetaInstruction() ||
              MI.isCFIInstruction() || MI.isEHLabel() || MI.isPosition() ||
              MI.isTransient())
            continue;
          const bool IsPred = isPredicatedNonUncond(MI);
          for (const MachineOperand &MO : MI.operands()) {
            if (MO.isRegMask()) {
              for (unsigned R = 1; R < 128; ++R) {
                if (MO.clobbersPhysReg(IA64::R0 + R))
                  DefGR[R >> 6] &= ~(1ULL << (R & 63U));
              }
            } else if (MO.isReg() && MO.isDef() && MO.getReg().isPhysical()) {
              MCRegister Reg = MO.getReg().asMCReg();
              if (MO.isDead())
                clearDefGR(Reg);
              else if (!IsPred)
                setDefGR(Reg);
            }
          }
        }

        // Backward pass: predicated-safe LiveRegUnits over volatile scratch GRs
        // and full GR live-before sets (guaranteeing stream pointers are live
        // and non-dead at every candidate prefetch slot).
        LiveRegUnits LiveRegs(TRI);
        LiveRegs.addLiveOuts(MBB);
        uint32_t PendingBarrierBusy = 0;

        auto sampleLiveScratch = [&]() -> uint32_t {
          uint32_t Mask = 0;
          for (unsigned K = 0; K < ScratchGRPool.size(); ++K) {
            if (!LiveRegs.available(ScratchGRPool[K]))
              Mask |= (1U << K);
          }
          return Mask;
        };

        auto sampleLiveGRs = [&]() -> std::array<uint64_t, 2> {
          std::array<uint64_t, 2> Mask = {0ULL, 0ULL};
          for (unsigned R = 1; R < 128; ++R) {
            if (!LiveRegs.available(IA64::R0 + R))
              Mask[R >> 6] |= (1ULL << (R & 63U));
          }
          return Mask;
        };

        auto touchMaskForMI = [&](const MachineInstr &MI) -> uint32_t {
          if (MI.isCall() || MI.isInlineAsm() || isChkSOrChkA(MI) ||
              MI.isBundle())
            return AllScratchMask;
          uint32_t Mask = 0;
          for (const MachineOperand &MO : MI.operands()) {
            if (MO.isRegMask())
              return AllScratchMask;
            if (!MO.isReg() || !MO.getReg().isPhysical())
              continue;
            MCRegister R = MO.getReg().asMCReg();
            for (unsigned K = 0; K < ScratchGRPool.size(); ++K) {
              if (ScratchGRPool[K] == R) {
                Mask |= (1U << K);
                break;
              }
            }
          }
          return Mask;
        };

        for (const MachineInstr &MI : llvm::reverse(MBB)) {
          // Skip parked meta instructions (IMPLICIT_DEF, KILL, DBG_VALUE, etc.)
          // matching fixupKillsPredicatedSafe so parked metas at RunEnd never
          // prematurely kill live-out registers.
          if (MI.isDebugInstr() || MI.isMetaInstruction() ||
              MI.isCFIInstruction() || MI.isEHLabel() || MI.isPosition() ||
              MI.isTransient())
            continue;

          uint32_t AfterMask = sampleLiveScratch();
          uint32_t TouchMask = touchMaskForMI(MI);

          const bool PreserveDefs =
              MI.isBundle() || MI.isInlineAsm() ||
              (MI.isPseudo() && !isChkSPseudoOpc(MI.getOpcode()));
          const bool IsPred =
              !PreserveDefs &&
              (isPredicatedNonUncond(MI) ||
               IA64::getParallelCmpKind(MI.getDesc().TSFlags) !=
                   IA64::ParCmpNone);

          // Only unconditional non-opaque defs terminate incoming live ranges.
          if (!PreserveDefs && !IsPred) {
            for (const MachineOperand &MO : MI.operands()) {
              if (MO.isReg()) {
                if (MO.isDef() && MO.getReg().isPhysical())
                  LiveRegs.removeReg(MO.getReg());
              } else if (MO.isRegMask()) {
                LiveRegs.removeRegsNotPreserved(MO.getRegMask());
              }
            }
          }
          for (const MachineOperand &MO : MI.operands()) {
            if (!MO.isReg() || !MO.readsReg() || !MO.getReg().isPhysical())
              continue;
            MCRegister Reg = MO.getReg().asMCReg();
            if (!isConstantHardwiredReg(Reg))
              LiveRegs.addReg(Reg);
          }

          uint32_t BeforeMask = sampleLiveScratch();
          uint32_t SlotBusy =
              AfterMask | BeforeMask | TouchMask | PendingBarrierBusy;

          auto ItF = MIToFlat.find(&MI);
          if (ItF != MIToFlat.end()) {
            ScratchBusyAtSlot[ItF->second] = SlotBusy;
            LiveGRBeforeSlot[ItF->second] = sampleLiveGRs();
            PendingBarrierBusy = 0;
          } else {
            PendingBarrierBusy |= TouchMask;
          }
        }
      };

  auto validateCycleWithReplacement =
      [&](const MBBScheduleState &State, const CycleSpan &Cycle,
          unsigned TargetBIdx, unsigned TargetS, MachineInstr &TentativeMI,
          bool SwapIntoSlot0, bool IsLFetch) -> bool {
    if (Cycle.HasUnsafeOp || Cycle.NumBundles == 0 ||
        Cycle.NumBundles > MaxCycleBundles)
      return false;

    SmallVector<DAGNode, MaxCycleOps> Nodes;
    CyclePlan Plan;
    Plan.NumBundles = Cycle.NumBundles;
    unsigned MemReadOrLFetch = 0;
    unsigned MSlotOrdinal = 0;
    bool SawCloser = false;
    // Itanium 2 / Montecito / Tukwila (Doc. 251110 §3.4.3): M-slots disperse
    // positionally to M0..M3 and only M0/M1 execute loads (SlotM0M1) & lfetch.
    const bool EnforceIt2M0M1Port = Limits.DynamicAToM && !Limits.PreferMMALUInI;

    for (unsigned B = 0; B < Cycle.NumBundles; ++B) {
      unsigned BIdx = Cycle.BundleIdxs[B];
      const PlannedBundle &PB = State.Bundles[BIdx];
      Plan.Templates[B] = PB.Template;
      Plan.NumSlots[B] = PB.NumSlots;
      for (unsigned S = 0; S < 3; ++S)
        Plan.SlotOpIdx[B][S] = -1;

      const IA64::TemplateInfo &TI = IA64::getTemplateInfo(PB.Template);
      for (unsigned S = Cycle.SlotBegin[B]; S < Cycle.SlotEnd[B]; ++S) {
        const bool IsMSlot = (TI.SlotUnits[S] == IA64::UnitM);
        const unsigned CurMOrd = MSlotOrdinal;
        if (IsMSlot)
          ++MSlotOrdinal;

        MachineInstr *SlotMI = nullptr;
        bool IsInsertedOrShifted = false;
        if (BIdx == TargetBIdx && SwapIntoSlot0 && S == 0) {
          SlotMI = &TentativeMI;
          IsInsertedOrShifted = true;
        } else if (BIdx == TargetBIdx && SwapIntoSlot0 && S == 1) {
          SlotMI = PB.Slots[0];
          IsInsertedOrShifted = true;
        } else if (BIdx == TargetBIdx && !SwapIntoSlot0 && S == TargetS) {
          SlotMI = &TentativeMI;
          IsInsertedOrShifted = true;
        } else if (!PB.IsNopSlot[S]) {
          SlotMI = PB.Slots[S];
        }
        if (!SlotMI)
          continue;

        if (SawCloser)
          return false;

        if (Nodes.size() >= MaxCycleOps)
          return false;
        DAGNode DN = makeLightweightNode(*SlotMI);
        if (!IA64::unitFitsSlot(DN.Unit, TI.SlotUnits[S]))
          return false;
        if (S != 0 && DN.MustBeFirst)
          return false;
        if (DN.MustBeSlot2 && S != 2)
          return false;
        if (EnforceIt2M0M1Port && IsMSlot && IsInsertedOrShifted &&
            CurMOrd >= 2 &&
            (isLFetchOpc(SlotMI->getOpcode()) ||
             DN.SlotCls == IA64::SlotM0M1))
          return false;
        if (SlotMI->mayLoad() || isLFetchOpc(SlotMI->getOpcode()))
          ++MemReadOrLFetch;
        if (DN.MustCloseCycle || DN.IsRealBranch)
          SawCloser = true;

        Plan.SlotOpIdx[B][S] = static_cast<int8_t>(Nodes.size());
        Nodes.push_back(std::move(DN));
      }
    }

    if (IsLFetch && MemReadOrLFetch > Limits.MaxMLoad)
      return false;

    SmallVector<const DAGNode *, MaxCycleOps> NodePtrs;
    for (const DAGNode &DN : Nodes)
      NodePtrs.push_back(&DN);
    if (!fitsCycleDispersal(NodePtrs, Plan, Limits, Cycle.Bundle0PostMidStop))
      return false;

    // Replay the complete cycle in emitted slot order through a fresh
    // IA64MCChecker (matching `llvm-ias -N so` with zero cross-group state).
    IA64MCChecker Chk;
    Chk.setItanium1(STI.isItanium1());
    SmallVector<std::string, 2> Diags;
    for (unsigned B = 0; B < Plan.NumBundles; ++B) {
      for (unsigned S = Cycle.SlotBegin[B]; S < Cycle.SlotEnd[B]; ++S) {
        int8_t Idx = Plan.SlotOpIdx[B][S];
        if (Idx < 0)
          continue;
        const DAGNode *N = NodePtrs[Idx];
        if (Chk.hasInstructionsInGroup()) {
          if (Chk.requiresStopAfterPrev())
            return false;
          Diags.clear();
          if (Chk.checkInstruction(N->TempMC, TII, Diags))
            return false;
        }
        Chk.recordInstruction(N->TempMC, TII);
      }
    }
    return true;
  };

  auto cycleModifiesGR = [&](const MBBScheduleState &State,
                             const CycleSpan &CS, MCRegister Reg) -> bool {
    for (unsigned B = 0; B < CS.NumBundles; ++B) {
      const PlannedBundle &PB = State.Bundles[CS.BundleIdxs[B]];
      for (unsigned S = CS.SlotBegin[B]; S < CS.SlotEnd[B]; ++S) {
        if (PB.IsNopSlot[S])
          continue;
        if (PB.Slots[S]->modifiesRegister(Reg, &TRI))
          return true;
      }
    }
    return false;
  };

  // Collect innermost natural loops (1..4 blocks).
  SmallVector<const MachineLoop *, 16> InnerLoops;
  auto collectInnerLoops = [&](auto &&Self, const MachineLoop *L) -> void {
    if (L->isInnermost()) {
      if (L->getNumBlocks() >= 1 && L->getNumBlocks() <= 4)
        InnerLoops.push_back(L);
      return;
    }
    for (const MachineLoop *Sub : *L)
      Self(Self, Sub);
  };
  for (const MachineLoop *TopL : *MLI)
    collectInnerLoops(collectInnerLoops, TopL);

  bool Changed = false;

  for (const MachineLoop *L : InnerLoops) {
    // Scan raw MBB->instrs() (not just State.Bundles) so hard region barriers
    // like INLINEASM and pre-existing BUNDLEs are reliably detected, along with
    // rotating-register SWP branches (br.ctop/br.wtop) and pre-existing lfetch.
    bool SkipLoop = false;
    unsigned PrefetchesInLoop = 0;
    SmallVector<MCRegister, 4> PrefetchedPtrs;

    for (MachineBasicBlock *MBB : L->getBlocks()) {
      if (MBB->isEHPad()) {
        SkipLoop = true;
        break;
      }
      for (const MachineInstr &MI : MBB->instrs()) {
        if (MI.isDebugInstr() || MI.isMetaInstruction() ||
            MI.isCFIInstruction() || MI.isEHLabel() || MI.isPosition() ||
            MI.isTransient())
          continue;
        if (MI.isInlineAsm() || MI.isBundle() ||
            IA64::isModSchedBranch(MI.getDesc().TSFlags)) {
          SkipLoop = true;
          break;
        }
        if (isLFetchOpc(MI.getOpcode())) {
          ++PrefetchesInLoop;
          if (MI.getNumOperands() >= 1 && MI.getOperand(0).isReg() &&
              MI.getOperand(0).getReg().isPhysical())
            PrefetchedPtrs.push_back(MI.getOperand(0).getReg().asMCReg());
        }
      }
      if (SkipLoop)
        break;
    }
    if (SkipLoop || PrefetchesInLoop >= MaxPrefetchesPerLoop)
      continue;

    // Order loop blocks with header first.
    SmallVector<MachineBasicBlock *, 4> LoopBBs;
    if (MachineBasicBlock *Hdr = L->getHeader())
      LoopBBs.push_back(Hdr);
    for (MachineBasicBlock *MBB : L->getBlocks()) {
      if (MBB != L->getHeader())
        LoopBBs.push_back(MBB);
    }

    for (MachineBasicBlock *MBB : LoopBBs) {
      if (PrefetchesInLoop >= MaxPrefetchesPerLoop)
        break;
      auto ItS = MBBStates.find(MBB);
      if (ItS == MBBStates.end())
        continue;
      MBBScheduleState &State = ItS->second;
      if (State.Bundles.size() < 2)
        continue;

      SmallVector<FlatSlotInfo, 64> FlatSlots;
      SmallVector<CycleSpan, 32> Cycles;
      buildCycles(State, FlatSlots, Cycles);
      if (Cycles.size() < 2)
        continue;

      // Record loop-carried live-ins of MBB so we only prefetch genuine
      // loop-carried streaming pointers (not local fixed-struct field bumps).
      std::array<uint64_t, 2> MBBLiveInGR = {0ULL, 0ULL};
      for (const MachineBasicBlock::RegisterMaskPair &LI : MBB->liveins()) {
        if (LI.PhysReg >= IA64::R0 && LI.PhysReg <= IA64::R127) {
          unsigned Idx = static_cast<unsigned>(LI.PhysReg - IA64::R0);
          MBBLiveInGR[Idx >> 6] |= (1ULL << (Idx & 63U));
        }
      }

      // Map memory base pointers used in this MBB (for pointer-bump ADDS).
      DenseMap<MCRegister, bool> AddrPtrIsWrite;
      for (const FlatSlotInfo &FS : FlatSlots) {
        const PlannedBundle &PB = State.Bundles[FS.BIdx];
        if (PB.IsNopSlot[FS.Slot])
          continue;
        const MachineInstr &MI = *PB.Slots[FS.Slot];
        if (extractInstQP(MI) != IA64::P0)
          continue;
        IA64::SpecKind SK = IA64::getSpecKind(MI.getDesc().TSFlags);
        if (SK == IA64::Spec_Control || SK == IA64::Spec_ControlData)
          continue;
        if (MCRegister Base = getMemBasePtrReg(MI)) {
          auto ItW = AddrPtrIsWrite.find(Base);
          if (ItW == AddrPtrIsWrite.end())
            AddrPtrIsWrite[Base] = MI.mayStore();
          else if (MI.mayStore())
            ItW->second = true;
        }
      }

      // Discover stride-bearing read/write streams in this MBB.
      SmallVector<StrideStream, 8> Streams;
      for (const FlatSlotInfo &FS : FlatSlots) {
        const PlannedBundle &PB = State.Bundles[FS.BIdx];
        if (PB.IsNopSlot[FS.Slot] || PB.IsFrameSetup || PB.IsFrameDestroy)
          continue;
        const MachineInstr &MI = *PB.Slots[FS.Slot];
        if (extractInstQP(MI) != IA64::P0)
          continue;
        const unsigned Opc = MI.getOpcode();
        const uint64_t TS = MI.getDesc().TSFlags;

        MCRegister Ptr;
        int64_t Stride = 0;
        bool IsWrite = false;

        if (IA64::getPostIncKind(TS) == IA64::PostInc_Imm &&
            MI.mayLoadOrStore() && !(MI.mayLoad() && MI.mayStore()) &&
            !isSpillOrFillOpc(Opc) && !isStackOrStaticMemOp(MI)) {
          IA64::SpecKind SK = IA64::getSpecKind(TS);
          if (SK == IA64::Spec_Control || SK == IA64::Spec_ControlData)
            continue;
          if (MI.mayLoad()) {
            if (IA64::isLdfp(TS)) {
              if (MI.getNumOperands() >= 4 && MI.getOperand(3).isReg() &&
                  MI.getOperand(3).getReg().isPhysical()) {
                Ptr = MI.getOperand(3).getReg().asMCReg();
                Stride = getLdfpPostIncStride(Opc);
              }
            } else if (MI.getNumOperands() >= 5 && MI.getOperand(2).isReg() &&
                       MI.getOperand(2).getReg().isPhysical() &&
                       MI.getOperand(3).isImm()) {
              Ptr = MI.getOperand(2).getReg().asMCReg();
              Stride = MI.getOperand(3).getImm();
            }
          } else {
            IsWrite = true;
            if (MI.getNumOperands() >= 5 && MI.getOperand(1).isReg() &&
                MI.getOperand(1).getReg().isPhysical() &&
                MI.getOperand(3).isImm()) {
              Ptr = MI.getOperand(1).getReg().asMCReg();
              Stride = MI.getOperand(3).getImm();
            }
          }
        } else if (Opc == IA64::ADDS && MI.getNumOperands() >= 4 &&
                   MI.getOperand(0).isReg() && MI.getOperand(1).isImm() &&
                   MI.getOperand(2).isReg() &&
                   MI.getOperand(0).getReg().isPhysical() &&
                   MI.getOperand(0).getReg() == MI.getOperand(2).getReg()) {
          MCRegister Cand = MI.getOperand(0).getReg().asMCReg();
          auto ItW = AddrPtrIsWrite.find(Cand);
          if (ItW != AddrPtrIsWrite.end()) {
            Ptr = Cand;
            Stride = MI.getOperand(1).getImm();
            IsWrite = ItW->second;
          }
        }

        if (!isValidStreamPtrReg(Ptr) || Stride <= 0 || Stride > 256)
          continue;
        // Require the pointer to be live-in to MBB (loop-carried stream).
        if (!isGRBitSet(MBBLiveInGR, Ptr))
          continue;
        if (llvm::is_contained(PrefetchedPtrs, Ptr))
          continue;
        bool AlreadyQueued = false;
        for (const StrideStream &Prev : Streams) {
          if (Prev.PtrReg == Ptr) {
            AlreadyQueued = true;
            break;
          }
        }
        if (!AlreadyQueued)
          Streams.push_back({Ptr, Stride, IsWrite, FS.CycleIdx, FS.RegionID});
      }

      if (Streams.empty())
        continue;

      SmallVector<uint32_t, 64> ScratchBusyAtSlot;
      SmallVector<std::array<uint64_t, 2>, 64> DefinedGRAtSlot;
      SmallVector<std::array<uint64_t, 2>, 64> LiveGRBeforeSlot;
      bool LivenessDirty = true;

      for (const StrideStream &Stream : Streams) {
        if (PrefetchesInLoop >= MaxPrefetchesPerLoop)
          break;
        if (llvm::is_contained(PrefetchedPtrs, Stream.PtrReg))
          continue;
        if (LivenessDirty) {
          computeLivenessAndDefs(*MBB, State, FlatSlots, ScratchBusyAtSlot,
                                 DefinedGRAtSlot, LiveGRBeforeSlot);
          LivenessDirty = false;
        }

        const unsigned LFetchOpc = Stream.IsWrite ? IA64::LFETCH_EXCL_NT1
                                                  : IA64::LFETCH_NT1;
        const int64_t Lookahead = (Stream.Stride >= 64) ? 256 : 128;

        // Option 1: 2-slot zero-cost lookahead prefetch using a dead volatile
        // scratch GR `rDead` across cycles `c1 < c2` in the same RegionID:
        //   c1 (M/I NOP): adds rDead = Lookahead, rPtr
        //   c2 (M NOP):   lfetch[.excl].nt1 [rDead]
        bool Inserted = false;
        unsigned BestDist = std::numeric_limits<unsigned>::max();
        int BestISlotPriority = -1; // Prefer I-slot over M-slot for ADDS.
        unsigned BestF1 = 0, BestF2 = 0;
        MCRegister BestDead;
        bool BestSwapSlot0 = false;

        for (unsigned C1 = 0; C1 < Cycles.size(); ++C1) {
          const CycleSpan &CS1 = Cycles[C1];
          if (CS1.RegionID != Stream.RegionID || CS1.HasUnsafeOp ||
              CS1.HasTerminator)
            continue;

          // Ensure Stream.PtrReg is not overwritten between C1 and
          // Stream.CycleIdx (so C1 reads the actual stream pointer value).
          bool PtrClobberedBetween = false;
          unsigned LoC = std::min(C1, Stream.CycleIdx);
          unsigned HiC = std::max(C1, Stream.CycleIdx);
          for (unsigned MidC = LoC; MidC < HiC; ++MidC) {
            if (MidC == Stream.CycleIdx)
              continue;
            if (cycleModifiesGR(State, Cycles[MidC], Stream.PtrReg)) {
              PtrClobberedBetween = true;
              break;
            }
          }
          if (PtrClobberedBetween)
            continue;

          // Collect candidate free M/I NOP slots in C1 (preferring I-slots).
          SmallVector<std::pair<unsigned, bool>, 4> CandF1s;
          for (unsigned F1 = CS1.FlatStart; F1 < CS1.FlatEnd; ++F1) {
            const FlatSlotInfo &FS1 = FlatSlots[F1];
            const PlannedBundle &PB1 = State.Bundles[FS1.BIdx];
            if (!PB1.IsNopSlot[FS1.Slot])
              continue;
            if (FS1.SlotUnit != IA64::UnitM && FS1.SlotUnit != IA64::UnitI)
              continue;
            if (isGRBitSet(DefinedGRAtSlot[F1], Stream.PtrReg) &&
                isGRBitSet(LiveGRBeforeSlot[F1], Stream.PtrReg))
              CandF1s.push_back({F1, false});

            // Allow Slot0/Slot1 swap inside a non-mid-stop .mmi/.mmb/.mmf
            // bundle when Slot1 is nop.m and Slot0 is a non-MustBeFirst op
            // (e.g., post-inc load) so ADDS can execute before the post-inc.
            if (FS1.Slot == 1 && FS1.SlotUnit == IA64::UnitM &&
                !PB1.IsNopSlot[0] &&
                IA64::getTemplateInfo(PB1.Template).MidStopSlot < 0 &&
                IA64::getTemplateInfo(PB1.Template).SlotUnits[0] ==
                    IA64::UnitM) {
              const MachineInstr &Slot0MI = *PB1.Slots[0];
              const uint64_t S0TS = Slot0MI.getDesc().TSFlags;
              if (!IA64::isPlaceFirst(S0TS) &&
                  IA64::getSlotClass(S0TS) != IA64::SlotM0Only &&
                  !isChkSOrChkA(Slot0MI) && F1 > CS1.FlatStart &&
                  isGRBitSet(DefinedGRAtSlot[F1 - 1], Stream.PtrReg) &&
                  isGRBitSet(LiveGRBeforeSlot[F1 - 1], Stream.PtrReg))
                CandF1s.push_back({F1, true});
            }
          }
          if (CandF1s.empty())
            continue;

          for (unsigned C2 = C1 + 1; C2 < Cycles.size(); ++C2) {
            const CycleSpan &CS2 = Cycles[C2];
            if (CS2.RegionID != Stream.RegionID)
              break;
            if (CS2.HasUnsafeOp)
              continue;
            unsigned Dist = C2 - C1;
            if (Dist > BestDist)
              break;

            // Find a scratch GR completely dead & untouched across [C1 .. C2].
            uint32_t BusyMask = 0;
            for (unsigned F = CS1.FlatStart; F < CS2.FlatEnd; ++F)
              BusyMask |= ScratchBusyAtSlot[F];
            if ((BusyMask & AllScratchMask) == AllScratchMask)
              continue;

            MCRegister DeadReg;
            for (unsigned K = 0; K < ScratchGRPool.size(); ++K) {
              if ((BusyMask & (1U << K)) != 0U)
                continue;
              MCRegister Cand = ScratchGRPool[K];
              if (Cand == Stream.PtrReg || MRI.isReserved(Cand))
                continue;
              DeadReg = Cand;
              break;
            }
            if (!DeadReg)
              continue;

            // Find a valid M-NOP slot in C2 for lfetch[.excl].nt1 [rDead].
            MachineInstr *TentativeLF =
                BuildMI(MF, DebugLoc(), TII.get(LFetchOpc))
                    .addReg(DeadReg)
                    .addReg(IA64::P0);
            unsigned ValidF2 = std::numeric_limits<unsigned>::max();
            for (unsigned F2 = CS2.FlatStart; F2 < CS2.FlatEnd; ++F2) {
              const FlatSlotInfo &FS2 = FlatSlots[F2];
              const PlannedBundle &PB2 = State.Bundles[FS2.BIdx];
              if (!PB2.IsNopSlot[FS2.Slot] || FS2.SlotUnit != IA64::UnitM)
                continue;
              if (validateCycleWithReplacement(State, CS2, FS2.BIdx, FS2.Slot,
                                               *TentativeLF,
                                               /*SwapIntoSlot0=*/false,
                                               /*IsLFetch=*/true)) {
                ValidF2 = F2;
                break;
              }
            }
            MF.deleteMachineInstr(TentativeLF);
            if (ValidF2 == std::numeric_limits<unsigned>::max())
              continue;

            // Validate ADDS in C1.
            MachineInstr *TentativeAdds =
                BuildMI(MF, DebugLoc(), TII.get(IA64::ADDS), DeadReg)
                    .addImm(Lookahead)
                    .addReg(Stream.PtrReg)
                    .addReg(IA64::P0);
            for (auto [F1, Swap0] : CandF1s) {
              const FlatSlotInfo &FS1 = FlatSlots[F1];
              int Prio = (FS1.SlotUnit == IA64::UnitI) ? 2 : (Swap0 ? 0 : 1);
              if (Dist == BestDist && Prio <= BestISlotPriority)
                continue;
              if (validateCycleWithReplacement(State, CS1, FS1.BIdx, FS1.Slot,
                                               *TentativeAdds, Swap0,
                                               /*IsLFetch=*/false)) {
                BestDist = Dist;
                BestISlotPriority = Prio;
                BestF1 = F1;
                BestF2 = ValidF2;
                BestDead = DeadReg;
                BestSwapSlot0 = Swap0;
                Inserted = true;
              }
            }
            MF.deleteMachineInstr(TentativeAdds);
          }
        }

        if (Inserted) {
          const FlatSlotInfo &FS1 = FlatSlots[BestF1];
          const FlatSlotInfo &FS2 = FlatSlots[BestF2];
          PlannedBundle &PB1 = State.Bundles[FS1.BIdx];
          PlannedBundle &PB2 = State.Bundles[FS2.BIdx];

          if (BestSwapSlot0) {
            MachineInstr *OldNop1 = PB1.Slots[1];
            MachineInstr *NewAdds =
                BuildMI(*MBB, PB1.Slots[0]->getIterator(), DebugLoc(),
                        TII.get(IA64::ADDS), BestDead)
                    .addImm(Lookahead)
                    .addReg(Stream.PtrReg)
                    .addReg(IA64::P0);
            PB1.Slots[1] = PB1.Slots[0];
            PB1.IsNopSlot[1] = false;
            PB1.Slots[0] = NewAdds;
            PB1.IsNopSlot[0] = false;
            State.MIToBundleIdx[NewAdds] = FS1.BIdx;
            OldNop1->eraseFromParent();
          } else {
            MachineInstr *OldNop1 = PB1.Slots[FS1.Slot];
            MachineInstr *NewAdds =
                BuildMI(*MBB, OldNop1->getIterator(), DebugLoc(),
                        TII.get(IA64::ADDS), BestDead)
                    .addImm(Lookahead)
                    .addReg(Stream.PtrReg)
                    .addReg(IA64::P0);
            PB1.Slots[FS1.Slot] = NewAdds;
            PB1.IsNopSlot[FS1.Slot] = false;
            State.MIToBundleIdx[NewAdds] = FS1.BIdx;
            OldNop1->eraseFromParent();
          }

          MachineInstr *OldNop2 = PB2.Slots[FS2.Slot];
          MachineInstr *NewLF =
              BuildMI(*MBB, OldNop2->getIterator(), DebugLoc(),
                      TII.get(LFetchOpc))
                  .addReg(BestDead)
                  .addReg(IA64::P0);
          PB2.Slots[FS2.Slot] = NewLF;
          PB2.IsNopSlot[FS2.Slot] = false;
          State.MIToBundleIdx[NewLF] = FS2.BIdx;
          OldNop2->eraseFromParent();

          State.AnyReordered = true;
          LivenessDirty = true;
          PrefetchedPtrs.push_back(Stream.PtrReg);
          ++PrefetchesInLoop;
          if (Stream.IsWrite)
            noteFreeSlotLFetchWrite();
          else
            noteFreeSlotLFetchRead();
          Changed = true;
          continue;
        }

        // Option 2: 1-slot direct prefetch `lfetch[.excl].nt1 [rPtr]` in a
        // later cycle `c2 > Stream.CycleIdx` after a large stride (>= 32B)
        // post-increment, before any subsequent dereference or redefinition
        // of `rPtr`.
        if (Stream.Stride < 32)
          continue;

        MachineInstr *TentativeDirect =
            BuildMI(MF, DebugLoc(), TII.get(LFetchOpc))
                .addReg(Stream.PtrReg)
                .addReg(IA64::P0);
        unsigned DirectF2 = std::numeric_limits<unsigned>::max();

        for (unsigned C2 = Stream.CycleIdx + 1; C2 < Cycles.size(); ++C2) {
          const CycleSpan &CS2 = Cycles[C2];
          if (CS2.RegionID != Stream.RegionID)
            break;
          bool PtrReloadedOrRedefined = false;
          for (unsigned F = CS2.FlatStart; F < CS2.FlatEnd; ++F) {
            const FlatSlotInfo &FS = FlatSlots[F];
            const PlannedBundle &PB = State.Bundles[FS.BIdx];
            if (PB.IsNopSlot[FS.Slot])
              continue;
            const MachineInstr &CurMI = *PB.Slots[FS.Slot];
            if (getMemBasePtrReg(CurMI) == Stream.PtrReg ||
                CurMI.modifiesRegister(Stream.PtrReg, &TRI)) {
              PtrReloadedOrRedefined = true;
              break;
            }
          }
          if (PtrReloadedOrRedefined)
            break;
          if (CS2.HasUnsafeOp)
            continue;
          for (unsigned F2 = CS2.FlatStart; F2 < CS2.FlatEnd; ++F2) {
            const FlatSlotInfo &FS2 = FlatSlots[F2];
            const PlannedBundle &PB2 = State.Bundles[FS2.BIdx];
            if (!PB2.IsNopSlot[FS2.Slot] || FS2.SlotUnit != IA64::UnitM)
              continue;
            if (!isGRBitSet(DefinedGRAtSlot[F2], Stream.PtrReg) ||
                !isGRBitSet(LiveGRBeforeSlot[F2], Stream.PtrReg))
              continue;
            if (validateCycleWithReplacement(State, CS2, FS2.BIdx, FS2.Slot,
                                             *TentativeDirect,
                                             /*SwapIntoSlot0=*/false,
                                             /*IsLFetch=*/true)) {
              DirectF2 = F2;
              break;
            }
          }
          if (DirectF2 != std::numeric_limits<unsigned>::max())
            break;
        }
        MF.deleteMachineInstr(TentativeDirect);

        if (DirectF2 != std::numeric_limits<unsigned>::max()) {
          const FlatSlotInfo &FS2 = FlatSlots[DirectF2];
          PlannedBundle &PB2 = State.Bundles[FS2.BIdx];
          MachineInstr *OldNop2 = PB2.Slots[FS2.Slot];
          MachineInstr *NewLF =
              BuildMI(*MBB, OldNop2->getIterator(), DebugLoc(),
                      TII.get(LFetchOpc))
                  .addReg(Stream.PtrReg)
                  .addReg(IA64::P0);
          PB2.Slots[FS2.Slot] = NewLF;
          PB2.IsNopSlot[FS2.Slot] = false;
          State.MIToBundleIdx[NewLF] = FS2.BIdx;
          OldNop2->eraseFromParent();

          State.AnyReordered = true;
          LivenessDirty = true;
          PrefetchedPtrs.push_back(Stream.PtrReg);
          ++PrefetchesInLoop;
          if (Stream.IsWrite)
            noteFreeSlotLFetchWrite();
          else
            noteFreeSlotLFetchRead();
          Changed = true;
        }
      }
    }
  }

  return Changed;
}

bool IA64VLIWBundlerScheduler::calibrateBranchHints(
    const DenseMap<MachineBasicBlock *, MBBScheduleState> &MBBStates) {
  if (OptNone)
    return false;

  auto getTargetBundles = [&](const MachineBasicBlock *Tgt) -> unsigned {
    if (!Tgt)
      return 0;
    auto It = MBBStates.find(Tgt);
    if (It == MBBStates.end())
      return 0;
    return static_cast<unsigned>(It->second.Bundles.size());
  };

  auto isLoopBackedge = [&](const MachineBasicBlock &Src,
                            const MachineBasicBlock &Dst) -> bool {
    if (&Src == &Dst)
      return true;
    if (!MLI)
      return false;
    const MachineLoop *L = MLI->getLoopFor(&Src);
    while (L) {
      if (L->getHeader() == &Dst)
        return true;
      L = L->getParentLoop();
    }
    return false;
  };

  auto isColdOrReturnBlock = [](const MachineBasicBlock &Tgt) -> bool {
    return Tgt.isEHPad() || Tgt.succ_empty();
  };

  // Itanium 2 Doc. 251110 §4.2.2: use .few for tight targets (<= 6 bundles)
  // and .many only for large hot loop headers (> 6 bundles) or large hot
  // straight-line targets (> 8 bundles).
  constexpr unsigned LoopManyThreshold = 6;
  constexpr unsigned HotTargetManyThreshold = 8;
  const BranchProbability ProbHigh(3, 4);
  const BranchProbability ProbHalf(1, 2);
  const BranchProbability ProbLow(1, 4);

  auto classifyDirectBranch =
      [&](const MachineBasicBlock &Src, const MachineBasicBlock &Dst,
          MCRegister QP) -> std::pair<BrWhetherHint, BrPrefetchHint> {
    const unsigned TgtBdls = getTargetBundles(&Dst);
    const bool Backedge = isLoopBackedge(Src, Dst);
    const bool IsLoopHdr = Backedge || (MLI && MLI->isLoopHeader(&Dst));
    const bool ColdOrRet = isColdOrReturnBlock(Dst);

    if (QP == IA64::P0) {
      BrPrefetchHint PH = ((IsLoopHdr && TgtBdls > LoopManyThreshold) ||
                           (!ColdOrRet && TgtBdls > HotTargetManyThreshold))
                              ? BrPrefetchHint::Many
                              : BrPrefetchHint::Few;
      return {BrWhetherHint::SPTK, PH};
    }

    BranchProbability P = ProbHalf;
    if (MBPI && Src.isSuccessor(&Dst))
      P = MBPI->getEdgeProbability(&Src, &Dst);

    BrWhetherHint WH;
    if (Backedge || P >= ProbHigh)
      WH = BrWhetherHint::DPTK;
    else if (P < ProbLow)
      WH = BrWhetherHint::DPNT;
    else if (ColdOrRet && P <= ProbHalf)
      WH = BrWhetherHint::DPNT;
    else if (P >= ProbHalf)
      WH = BrWhetherHint::DPTK;
    else
      WH = BrWhetherHint::DPNT;

    BrPrefetchHint PH =
        ((Backedge && TgtBdls > LoopManyThreshold) ||
         (WH == BrWhetherHint::DPTK && P >= ProbHigh && !ColdOrRet &&
          TgtBdls > HotTargetManyThreshold))
            ? BrPrefetchHint::Many
            : BrPrefetchHint::Few;
    return {WH, PH};
  };

  bool Changed = false;
  for (MachineBasicBlock &MBB : MF) {
    auto ItS = MBBStates.find(&MBB);
    if (ItS == MBBStates.end())
      continue;
    for (const PlannedBundle &PB : ItS->second.Bundles) {
      for (unsigned S = 0; S < PB.NumSlots; ++S) {
        if (PB.IsNopSlot[S])
          continue;
        MachineInstr &MI = *PB.Slots[S];
        const unsigned Opc = MI.getOpcode();
        if (isBranchClrOpc(Opc))
          continue;
        const uint64_t TS = MI.getDesc().TSFlags;
        unsigned NewOpc = Opc;

        if (Opc == IA64::BR_UNCOND_SPTK_FEW ||
            Opc == IA64::BR_UNCOND_SPTK_MANY) {
          if (MI.getNumOperands() >= 1 && MI.getOperand(0).isMBB()) {
            const MachineBasicBlock *Dst = MI.getOperand(0).getMBB();
            auto [WH, PH] = classifyDirectBranch(MBB, *Dst, IA64::P0);
            (void)WH;
            NewOpc = (PH == BrPrefetchHint::Many) ? IA64::BR_UNCOND_SPTK_MANY
                                                  : IA64::BR_UNCOND_SPTK_FEW;
          }
        } else if (IA64::isDirectBrCond(TS)) {
          // Leave sibling tail calls (GlobalAddress / ExternalSymbol targets)
          // untouched as br.cond.sptk.many.
          if (MI.getNumOperands() >= 1 && MI.getOperand(0).isMBB()) {
            const MachineBasicBlock *Dst = MI.getOperand(0).getMBB();
            auto [WH, PH] =
                classifyDirectBranch(MBB, *Dst, extractInstQP(MI));
            NewOpc = getBrCondOpc(WH, PH);
          }
        } else if (isBrlCondNonClrOpc(Opc)) {
          if (MI.getNumOperands() >= 1 && MI.getOperand(0).isMBB()) {
            const MachineBasicBlock *Dst = MI.getOperand(0).getMBB();
            auto [WH, PH] =
                classifyDirectBranch(MBB, *Dst, extractInstQP(MI));
            NewOpc = getBrlCondOpc(WH, PH);
          }
        } else if (MI.isReturn() && !MI.isCall() && Opc != IA64::RFI) {
          MCRegister QP = extractInstQP(MI);
          if (QP == IA64::P0)
            NewOpc = IA64::BR_RET_SPTK_MANY;
          else if (Opc == IA64::BR_RET_DPTK_MANY ||
                   Opc == IA64::BR_RET_DPNT_MANY)
            NewOpc = Opc; // Preserve MBPI-calibrated hint from foldLeafReturns.
          else
            NewOpc = MBB.succ_empty() ? IA64::BR_RET_DPTK_MANY
                                      : IA64::BR_RET_DPNT_MANY;
        } else if (IA64::isCountedBranch(TS)) {
          if (MI.getNumOperands() >= 1 && MI.getOperand(0).isMBB()) {
            unsigned TgtBdls = getTargetBundles(MI.getOperand(0).getMBB());
            NewOpc = (TgtBdls > LoopManyThreshold) ? IA64::BR_CLOOP_DPTK_MANY
                                                   : IA64::BR_CLOOP_DPTK_FEW;
          }
        } else if (IA64::isModSchedBranch(TS)) {
          if (MI.getNumOperands() >= 1 && MI.getOperand(0).isMBB()) {
            unsigned TgtBdls = getTargetBundles(MI.getOperand(0).getMBB());
            if (isBrCtopNonClrOpc(Opc))
              NewOpc = (TgtBdls > LoopManyThreshold) ? IA64::BR_CTOP_DPTK_MANY
                                                     : IA64::BR_CTOP_DPTK_FEW;
            else if (isBrWtopNonClrOpc(Opc))
              NewOpc = (TgtBdls > LoopManyThreshold) ? IA64::BR_WTOP_DPTK_MANY
                                                     : IA64::BR_WTOP_DPTK_FEW;
          }
        }

        if (NewOpc != Opc) {
          MI.setDesc(TII.get(NewOpc));
          noteBranchesCalibrated();
          Changed = true;
        }
      }
    }
  }

  return Changed;
}

void IA64VLIWBundlerScheduler::finalizeMBB(MachineBasicBlock &MBB,
                                           MBBScheduleState &State) {
  if (State.Bundles.empty())
    return;

  // Recompute kill flags safely across the reordered unbundled MBB BEFORE
  // finalizing TargetOpcode::BUNDLE headers.
  if (State.AnyReordered)
    fixupKillsPredicatedSafe(MBB, MRI, TRI);

  // Finalize all planned 128-bit bundles in MBB.
  SmallVector<MachineInstr *, 32> BundleHeaders;
  BundleHeaders.reserve(State.Bundles.size());
  MachineInstr *FirstTermB = nullptr;
  unsigned FirstTermIdx = static_cast<unsigned>(State.Bundles.size());

  for (unsigned BIdx = 0, E = State.Bundles.size(); BIdx < E; ++BIdx) {
    const PlannedBundle &PB = State.Bundles[BIdx];
    MachineBasicBlock::instr_iterator First = PB.Slots[0]->getIterator();
    MachineBasicBlock::instr_iterator Last =
        std::next(PB.Slots[PB.NumSlots - 1]->getIterator());
    MachineInstr *Header =
        finalizeIA64Bundle(MF, MBB, First, Last, PB.Template, &TRI);
    BundleHeaders.push_back(Header);
    if (PB.HasTerminator && !FirstTermB) {
      FirstTermB = Header;
      FirstTermIdx = BIdx;
    }
  }

  // Re-attach transparent meta/debug instructions cleanly around their
  // finalized bundles, clamping non-debug/non-terminator metas strictly
  // before FirstTermB and placing IMPLICIT_DEF before its earliest consumer.
  for (const RegionEmitRecord &Rec : State.EmitRecords) {
    const unsigned RStart = Rec.BundleStartIdx;
    const unsigned REnd = Rec.BundleEndIdx;
    if (RStart >= REnd || REnd > BundleHeaders.size())
      continue;

    SmallVector<MachineBasicBlock::instr_iterator, 16> NextBundleStart;
    NextBundleStart.reserve(REnd - RStart + 1);
    for (unsigned B = RStart; B < REnd; ++B)
      NextBundleStart.push_back(BundleHeaders[B]->getIterator());
    NextBundleStart.push_back(
        getBundleEnd(BundleHeaders[REnd - 1]->getIterator()));

    for (const PendingMeta &PM : Rec.Metas) {
      MachineInstr *MetaMI = PM.MI;
      auto AnchorIt = State.MIToBundleIdx.find(PM.AnchorMI);
      unsigned BIdx =
          (AnchorIt != State.MIToBundleIdx.end()) ? AnchorIt->second : RStart;
      unsigned LocalBIdx =
          (BIdx >= RStart && BIdx < REnd) ? (BIdx - RStart) : 0U;

      if (MetaMI->isImplicitDef() && MetaMI->getNumOperands() >= 1 &&
          MetaMI->getOperand(0).isReg() &&
          MetaMI->getOperand(0).getReg().isPhysical()) {
        MCRegister DefReg = MetaMI->getOperand(0).getReg().asMCReg();

        unsigned EarliestUseBIdx = REnd;
        for (unsigned Pos = PM.OrigRegionPos, E = Rec.OrigInsts.size();
             Pos < E; ++Pos) {
          const MachineInstr *OrigMI = Rec.OrigInsts[Pos];
          if (!OrigMI->readsRegister(DefReg, &TRI))
            continue;
          auto ItB = State.MIToBundleIdx.find(OrigMI);
          if (ItB != State.MIToBundleIdx.end() && ItB->second < EarliestUseBIdx)
            EarliestUseBIdx = ItB->second;
        }

        if (EarliestUseBIdx < REnd) {
          unsigned TargetIdx = std::min(EarliestUseBIdx, FirstTermIdx);
          MBB.splice(BundleHeaders[TargetIdx]->getIterator(), &MBB,
                     MetaMI->getIterator());
          continue;
        }

        if (bundleHasUncondNonDeadDef(*BundleHeaders[BIdx], DefReg, TRI)) {
          MetaMI->eraseFromParent();
          continue;
        }

        unsigned LatestPriorBIdx = BIdx;
        for (unsigned Pos = 0; Pos < PM.OrigRegionPos; ++Pos) {
          const MachineInstr *OrigMI = Rec.OrigInsts[Pos];
          if (!OrigMI->readsRegister(DefReg, &TRI) &&
              !OrigMI->definesRegister(DefReg, &TRI))
            continue;
          auto ItB = State.MIToBundleIdx.find(OrigMI);
          if (ItB != State.MIToBundleIdx.end() && ItB->second > LatestPriorBIdx)
            LatestPriorBIdx = ItB->second;
        }
        if (FirstTermB && LatestPriorBIdx >= FirstTermIdx) {
          MBB.splice(FirstTermB->getIterator(), &MBB, MetaMI->getIterator());
        } else {
          unsigned TargetLocal =
              (LatestPriorBIdx >= RStart && LatestPriorBIdx < REnd)
                  ? (LatestPriorBIdx - RStart)
                  : LocalBIdx;
          MBB.splice(NextBundleStart[TargetLocal + 1], &MBB,
                     MetaMI->getIterator());
        }
        continue;
      }

      if (MetaMI->isTerminator()) {
        MBB.splice(NextBundleStart[LocalBIdx + 1], &MBB,
                   MetaMI->getIterator());
        continue;
      }

      if (MetaMI->isDebugInstr()) {
        if (FirstTermB && BIdx >= FirstTermIdx)
          MBB.splice(FirstTermB->getIterator(), &MBB, MetaMI->getIterator());
        else
          MBB.splice(NextBundleStart[LocalBIdx + 1], &MBB,
                     MetaMI->getIterator());
        continue;
      }

      if (MetaMI->isKill()) {
        bool RedefinedInBundle = false;
        for (const MachineOperand &MO : MetaMI->operands()) {
          if (MO.isReg() && MO.getReg().isPhysical() &&
              BundleHeaders[BIdx]->definesRegister(MO.getReg(), &TRI)) {
            RedefinedInBundle = true;
            break;
          }
        }
        if (RedefinedInBundle || (FirstTermB && BIdx >= FirstTermIdx)) {
          MetaMI->eraseFromParent();
          continue;
        }
      }

      if (FirstTermB && BIdx >= FirstTermIdx) {
        MBB.splice(FirstTermB->getIterator(), &MBB, MetaMI->getIterator());
      } else {
        MBB.splice(NextBundleStart[LocalBIdx + 1], &MBB,
                   MetaMI->getIterator());
      }
    }
  }
}

void IA64VLIWBundlerScheduler::emitTrailingCallSentinels(bool &Changed) {
  // Per Intel SDM Vol. 3 (`br.call`/`brl.call` sets b0 = bundle_ip + 16) and
  // SCRA §11.4 (unwind lookup requires Begin <= b0 < End), emit a trailing
  // 16-byte sentinel bundle whenever a procedure or WinEH funclet's final
  // emitted bundle contains a non-tail call instruction.
  auto bundleContainsNonTailCall = [](const MachineBasicBlock &MBB,
                                      const MachineInstr &MI) -> bool {
    if (MI.isCall() && !MI.isReturn())
      return true;
    if (!MI.isBundle())
      return false;
    for (auto MII = std::next(MI.getIterator()), MIE = MBB.instr_end();
         MII != MIE && MII->isInsideBundle(); ++MII) {
      if (MII->isCall() && !MII->isReturn())
        return true;
    }
    return false;
  };

  for (auto RegionBegin = MF.begin(), MFEnd = MF.end(); RegionBegin != MFEnd;) {
    auto RegionEnd = std::next(RegionBegin);
    while (RegionEnd != MFEnd && !RegionEnd->isEHFuncletEntry() &&
           !RegionEnd->isBeginSection())
      ++RegionEnd;

    bool LastIsCall = false;
    bool FoundAny = false;
    for (auto MBBI = RegionEnd; MBBI != RegionBegin && !FoundAny;) {
      --MBBI;
      for (auto MII = MBBI->rbegin(), MIE = MBBI->rend(); MII != MIE; ++MII) {
        const MachineInstr &MI = *MII;
        if (MI.isMetaInstruction() || MI.isDebugInstr() ||
            MI.isCFIInstruction() || MI.isPosition() || MI.isImplicitDef() ||
            MI.isKill() || MI.isTransient())
          continue;
        FoundAny = true;
        LastIsCall = bundleContainsNonTailCall(*MBBI, MI);
        break;
      }
    }

    if (LastIsCall) {
      MachineBasicBlock &TailMBB = *std::prev(RegionEnd);
      auto B0 = BuildMI(TailMBB, TailMBB.end(), DebugLoc(),
                        TII.get(IA64::BREAK_M))
                    .addImm(0)
                    .addReg(IA64::P0);
      BuildMI(TailMBB, TailMBB.end(), DebugLoc(), TII.get(IA64::NOP_M))
          .addImm(0)
          .addReg(IA64::P0);
      auto B2 = BuildMI(TailMBB, TailMBB.end(), DebugLoc(),
                        TII.get(IA64::NOP_I))
                    .addImm(0)
                    .addReg(IA64::P0);
      finalizeIA64Bundle(MF, TailMBB, B0->getIterator(),
                         std::next(B2->getIterator()), 0x09, &TRI);
      Changed = true;
    }

    RegionBegin = RegionEnd;
  }
}


} // namespace llvm::ia64_vliw
