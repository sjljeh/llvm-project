//===-- IA64VLIWDispersal.cpp - IA-64 2-Bundle 6-Wide Dispersal & Template Automaton ===//
//
// Part of the LLVM Project, under the Apache License v2.0 with LLVM Exceptions.
// See https://llvm.org/LICENSE.txt for license information.
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
//
//===----------------------------------------------------------------------===//

#include "IA64VLIWCommon.h"

using namespace llvm;

namespace llvm::ia64_vliw {

/// Return true if every chk.s in \p Plan resides in Bundle 0 (with no mid-stop)
/// and precedes every non-NOP, non-chk.s real instruction in slot order,
/// enabling Resume-at-Bundle-0 cold recovery with zero tail-op replay.
/// When \p OutEmitsPreLabel is non-null, sets it to true iff IA64AsmPrinter
/// emits `$Lchk_res:` BEFORE Bundle 0 (rather than after a standalone 1-chk.s
/// bundle with zero post-chk.s ops), matching IA64AsmPrinter::UseResumeAtBundle0
/// 1:1.
bool isFrontLoadedChkSPlan(ArrayRef<const DAGNode *> Ops, const CyclePlan &Plan,
                           bool StartsWithFusedBundle,
                           bool *OutEmitsPreLabel) {
  if (OutEmitsPreLabel)
    *OutEmitsPreLabel = false;
  if (StartsWithFusedBundle || Plan.NumBundles == 0)
    return false;
  const IA64::TemplateInfo &TI0 = IA64::getTemplateInfo(Plan.Templates[0]);
  if (TI0.MidStopSlot >= 0)
    return false;
  unsigned ChkCount = 0;
  bool SawNonChkReal = false;
  bool HasPostChkReal = false;
  for (unsigned B = 0; B < Plan.NumBundles; ++B) {
    for (unsigned S = 0; S < Plan.NumSlots[B]; ++S) {
      int8_t Idx = Plan.SlotOpIdx[B][S];
      if (Idx < 0)
        continue;
      if (Ops[Idx]->IsChkS) {
        if (B > 0 || SawNonChkReal)
          return false;
        ++ChkCount;
      } else if (!IA64::isNopOrHint(Ops[Idx]->TSFlags)) {
        SawNonChkReal = true;
        if (ChkCount > 0)
          HasPostChkReal = true;
      }
    }
  }
  if (ChkCount == 0)
    return false;
  if (OutEmitsPreLabel)
    *OutEmitsPreLabel = (ChkCount > 1 || HasPostChkReal || Plan.NumBundles > 1);
  return true;
}

bool emitsPreCycleChkResumeLabel(ArrayRef<const DAGNode *> Ops,
                                 const CyclePlan &Plan,
                                 bool StartsWithFusedBundle) {
  bool EmitsPreLabel = false;
  isFrontLoadedChkSPlan(Ops, Plan, StartsWithFusedBundle, &EmitsPreLabel);
  return EmitsPreLabel;
}

// Base (even) non-mid-stop templates for single-cycle packing (including
// multi-way branch templates .mbb and .bbb).
// Priority order comes from TableGen IA64TemplateTable.
constexpr uint8_t BaseNormalTemplates[] = {
    0x08, // .mmi (Priority 1)
    0x00, // .mii (Priority 2)
    0x0C, // .mfi (Priority 3)
    0x0E, // .mmf (Priority 4)
    0x10, // .mib (Priority 5)
    0x18, // .mmb (Priority 5)
    0x1C, // .mfb (Priority 6)
    0x12, // .mbb (Priority 7)
    0x16, // .bbb (Priority 8)
    0x04, // .mlx (Priority 9)
};

static unsigned countTemplateUnit(uint8_t BaseT, IA64::UnitKind U) {
  const IA64::TemplateInfo &TI = IA64::getTemplateInfo(BaseT);
  if (TI.SlotUnits[1] == IA64::UnitL)
    return (U == IA64::UnitM || U == IA64::UnitX) ? 1U : 0U;
  unsigned Cnt = 0;
  for (unsigned S = 0; S < 3; ++S)
    if (TI.SlotUnits[S] == U)
      ++Cnt;
  return Cnt;
}

bool templateHasUnit(uint8_t BaseT, IA64::UnitKind U) {
  return countTemplateUnit(BaseT, U) > 0;
}

bool fitsCycleDispersal(ArrayRef<const DAGNode *> Ops, const CyclePlan &Plan,
                        const DispersalLimits &Limits,
                        bool Bundle0PostMidStop) {
  if (Plan.NumBundles == 0 || Plan.NumBundles > Limits.MaxBundlesPerCycle)
    return false;

  unsigned TemplateM = 0;
  unsigned TemplateI = 0;
  unsigned TrueM = 0;
  unsigned IntLoad = 0;
  unsigned Store = 0;
  unsigned TrueI = 0;
  unsigned SteerableAInI = 0;
  unsigned UsedMMALU = 0;
  unsigned TotalALU = 0;
  unsigned UsedF = 0;
  unsigned UsedB = 0;
  unsigned UsedM0Only = 0;
  unsigned UsedI0Only = 0;
  unsigned UsedB0Only = 0;

  auto accountSlotClass = [&](const DAGNode *N) {
    if (!N)
      return;
    switch (N->SlotCls) {
    case IA64::SlotM0Only:
      // On Itanium 2+, chk.s.m / chk.s (FP) execute on any M-port (M0..M3);
      // only Itanium 1 restricts them to M0.
      if (!N->IsChkS || !Limits.DynamicAToM)
        ++UsedM0Only;
      break;
    case IA64::SlotI0Only:
      // On Itanium 2+, chk.s.i executes on any I-port (I0..I1); only Itanium 1
      // restricts it to I0.
      if (!N->IsChkS || !Limits.DynamicAToM)
        ++UsedI0Only;
      break;
    case IA64::SlotB0Only:
      // Real branch/call/ret ops execute across B0..B2 on Itanium 2/Poulson;
      // only B-unit system instructions (rfi/bsw/clrrrb/epc) are B0-only.
      if (!N->IsRealBranch || N->MI->getOpcode() == IA64::RFI)
        ++UsedB0Only;
      break;
    default:
      break;
    }
  };

  for (unsigned B = 0; B < Plan.NumBundles; ++B) {
    const IA64::TemplateInfo &TI = IA64::getTemplateInfo(Plan.Templates[B]);
    const bool IsMLX = (TI.SlotUnits[1] == IA64::UnitL);

    if (IsMLX) {
      ++TemplateM;
      if (int8_t Idx0 = Plan.SlotOpIdx[B][0]; Idx0 >= 0) {
        const DAGNode *N = Ops[Idx0];
        accountSlotClass(N);
        if (N->Unit == IA64::UnitM ||
            (N->IsChkS && N->Unit == IA64::UnitA)) {
          ++TrueM;
          if (N->IsChkS && N->Unit == IA64::UnitA && !Limits.DynamicAToM)
            ++UsedM0Only;
          if (N->IsIntLoad)
            ++IntLoad;
          if (N->IsStore)
            ++Store;
        }
        if (N->Unit == IA64::UnitM || N->Unit == IA64::UnitA)
          ++TotalALU;
        if (N->IsA9MMALU)
          ++UsedMMALU;
      }
      if (int8_t Idx1 = Plan.SlotOpIdx[B][1]; Idx1 >= 0) {
        const DAGNode *N = Ops[Idx1];
        accountSlotClass(N);
        if (N->IsRealBranch) {
          ++UsedB;
        } else {
          ++TemplateI;
          ++TrueI;
          ++TotalALU;
        }
      }
      continue;
    }

    // Determine active slot range for this cycle within Bundle B:
    //  - Bundle 0 starting after a mid-bundle stop uses [MidStopSlot+1 .. 3).
    //  - A trailing bundle ending at a mid-bundle stop uses [0 .. MidStopSlot+1).
    unsigned SlotBegin = 0;
    unsigned SlotEnd = 3;
    if (B == 0 && Bundle0PostMidStop && TI.MidStopSlot >= 0) {
      SlotBegin = static_cast<unsigned>(TI.MidStopSlot + 1);
    } else if (TI.MidStopSlot >= 0) {
      SlotEnd = static_cast<unsigned>(TI.MidStopSlot + 1);
    }

    for (unsigned S = SlotBegin; S < SlotEnd; ++S) {
      IA64::UnitKind SU = TI.SlotUnits[S];
      int8_t Idx = Plan.SlotOpIdx[B][S];
      const DAGNode *N = (Idx >= 0) ? Ops[Idx] : nullptr;
      accountSlotClass(N);

      switch (SU) {
      case IA64::UnitM:
        ++TemplateM;
        if (N) {
          if (N->Unit == IA64::UnitM ||
              (N->IsChkS && N->Unit == IA64::UnitA)) {
            ++TrueM;
            if (N->IsChkS && N->Unit == IA64::UnitA && !Limits.DynamicAToM)
              ++UsedM0Only;
            if (N->IsIntLoad)
              ++IntLoad;
            if (N->IsStore)
              ++Store;
          }
          if (N->IsA9MMALU)
            ++UsedMMALU;
          ++TotalALU;
        }
        break;
      case IA64::UnitI:
        ++TemplateI;
        if (N) {
          if (N->Unit == IA64::UnitI ||
              (N->IsChkS && N->Unit == IA64::UnitA)) {
            ++TrueI;
            if (N->IsChkS && N->Unit == IA64::UnitA && !Limits.DynamicAToM)
              ++UsedI0Only;
          } else if (N->Unit == IA64::UnitA) {
            ++SteerableAInI;
          }
          if (N->IsA9MMALU)
            ++UsedMMALU;
          ++TotalALU;
        }
        break;
      case IA64::UnitF:
        if (N)
          ++UsedF;
        break;
      case IA64::UnitB:
        if (N)
          ++UsedB;
        break;
      default:
        break;
      }
    }
  }

  if (TrueM > Limits.MaxTrueM || IntLoad > Limits.MaxMLoad ||
      Store > Limits.MaxMStore)
    return false;
  if (TrueI > Limits.MaxTrueI || TotalALU > Limits.MaxALU)
    return false;
  if (UsedF > Limits.MaxF || UsedB > Limits.MaxB)
    return false;
  if (UsedM0Only > 1 || UsedI0Only > 1 || UsedB0Only > 1)
    return false;

  if (!Limits.DynamicAToM) {
    // Itanium 1 (Merced): strict 2M + 2I template slot dispersal.
    if (TemplateM > Limits.MaxM || TemplateI > Limits.MaxI)
      return false;
  } else if (Limits.PreferMMALUInI) {
    // Poulson (Itanium 9500): A9 MM-ALU shares the 4 I+A ports (I0,I1,A0,A1)
    // with TrueI ops and cannot execute on M0/M1.
    if (TrueI + UsedMMALU > 4)
      return false;
  } else {
    // Itanium 2 / Montecito / Tukwila (Doc. 251110 §3.4.3): up to 4M + 2I
    // template slots, plus dynamic A->M steering when an A-unit op in an I-slot
    // can overflow onto a free M2/M3 port.
    if (TemplateM > Limits.MaxM)
      return false;
    if (TemplateI > Limits.MaxI) {
      unsigned ExcessI = TemplateI - Limits.MaxI;
      unsigned FreeM = Limits.MaxM - TemplateM;
      if (ExcessI > SteerableAInI || ExcessI > FreeM)
        return false;
    }
  }

  return true;
}

static int scoreCyclePlan(ArrayRef<const DAGNode *> Ops, const CyclePlan &Plan,
                   const DispersalLimits &Limits) {
  int Score = 0;

  // Strongly prefer 1 bundle over 2 bundles whenever the ops fit cleanly.
  if (Plan.NumBundles == 1)
    Score += 4000;

  unsigned RealF = 0;
  unsigned RealB = 0;
  for (const DAGNode *N : Ops) {
    if (N->Unit == IA64::UnitF)
      ++RealF;
    if (N->IsRealBranch)
      ++RealB;
  }

  for (unsigned B = 0; B < Plan.NumBundles; ++B) {
    const uint8_t BaseT = Plan.Templates[B] & 0xFE;
    const IA64::TemplateInfo &TI = IA64::getTemplateInfo(BaseT);
    const bool IsMLX = (TI.SlotUnits[1] == IA64::UnitL);

    // TableGen IA64TemplateTable canonical priority.
    if (const IA64::TemplateTableEntry *TE = IA64::lookupTemplateEntry(BaseT))
      Score += (16 - static_cast<int>(TE->Priority)) * 8;

    // Microarchitecture template preference tie-breakers.
    if (BaseT == 0x08) // .mmi
      Score += Limits.DynamicAToM ? 40 : 10;
    else if (BaseT == 0x00) // .mii
      Score += Limits.DynamicAToM ? 20 : 35;
    else if (BaseT == 0x18 && Limits.DynamicAToM) // .mmb saves scarce I-port
      Score += 15;

    // Penalize synthetic nop.f (used only as Itanium 1 2M+2I fallback).
    if (!IsMLX && templateHasUnit(BaseT, IA64::UnitF) && RealF == 0)
      Score -= 500;
    if (!IsMLX && templateHasUnit(BaseT, IA64::UnitB) && RealB == 0)
      Score -= 400;

    // Poulson: prefer A9 MM-ALU instructions in I-slots over M-slots.
    if (Limits.PreferMMALUInI && !IsMLX) {
      for (unsigned S = 0; S < 3; ++S) {
        int8_t Idx = Plan.SlotOpIdx[B][S];
        if (Idx >= 0 && Ops[Idx]->IsA9MMALU && TI.SlotUnits[S] == IA64::UnitI)
          Score += 60;
      }
    }

    // Prefer lower slots for non-B instructions so NOPs trail cleanly.
    // Front-loaded chk.s in Bundle 0 enables zero-tail Resume-at-Bundle-0
    // recovery; prefer lower slots for chk.s as well (and keep I-slot routing
    // preference for non-front-loaded dual-unit chk.s).
    if (!IsMLX) {
      for (unsigned S = 0; S < 3; ++S) {
        int8_t Idx = Plan.SlotOpIdx[B][S];
        if (Idx >= 0) {
          if (Ops[Idx]->Unit == IA64::UnitB) {
            Score += static_cast<int>(S) * 4;
          } else if (Ops[Idx]->IsChkS) {
            Score -= static_cast<int>(S) * 2;
            if (Ops[Idx]->Unit == IA64::UnitA && TI.SlotUnits[S] == IA64::UnitI)
              Score += 15;
          } else {
            Score -= static_cast<int>(S) * 2;
          }
        }
      }
    }
  }

  // Reward front-loaded Bundle-0 chk.s placement (Resume-at-Bundle-0 recovery
  // eliminates all cold tail-op replay while keeping 1-bundle +4000 dominant).
  if (isFrontLoadedChkSPlan(Ops, Plan))
    Score += 250;

  // Mid-bundle stop fusion synergy: when a 2-bundle cycle ends with a sparse
  // Bundle 1 (1 or 2 non-branch ops), prefer placing an M/A op in Slot 0 (or
  // M/A + I/A in Slots 0..1) so Bundle 1 fuses cleanly via .m;mi or .mi;i with
  // the subsequent cycle.
  if (Plan.NumBundles == 2) {
    const uint8_t TailBase = Plan.Templates[1] & 0xFE;
    const IA64::TemplateInfo &TailTI = IA64::getTemplateInfo(TailBase);
    if (TailTI.SlotUnits[1] != IA64::UnitL && TailTI.MidStopSlot < 0) {
      SmallVector<const DAGNode *, 3> TailOps;
      for (unsigned S = 0; S < 3; ++S)
        if (int8_t Idx = Plan.SlotOpIdx[1][S]; Idx >= 0)
          TailOps.push_back(Ops[Idx]);
      if (TailOps.size() == 1 && !TailOps[0]->IsRealBranch &&
          !TailOps[0]->MustCloseCycle &&
          IA64::unitFitsSlot(TailOps[0]->Unit, IA64::UnitM)) {
        Score += 30;
      } else if (TailOps.size() == 2 && !Limits.AvoidEvenMII &&
                 !TailOps[0]->IsRealBranch && !TailOps[1]->IsRealBranch &&
                 !TailOps[0]->MustCloseCycle && !TailOps[1]->MustCloseCycle &&
                 IA64::unitFitsSlot(TailOps[0]->Unit, IA64::UnitM) &&
                 IA64::unitFitsSlot(TailOps[1]->Unit, IA64::UnitI)) {
        Score += 15;
      }
    }
  }

  return Score;
}

// Backtracking exact slot matcher for a fixed 1- or 2-bundle template sequence.
static bool tryMatchTemplateSequence(ArrayRef<const DAGNode *> Ops,
                              const std::array<uint8_t, MaxCycleOps> &PredMask,
                              unsigned NumBundles,
                              const uint8_t (&BaseTemplates)[MaxCycleBundles],
                              const DispersalLimits &Limits, CyclePlan &Out,
                              bool RequireFrontLoadedChkS = false) {
  const unsigned K = static_cast<unsigned>(Ops.size());
  assert(K >= 1 && K <= MaxCycleOps);

  struct FlatSlot {
    uint8_t BundleIdx;
    uint8_t SlotInBundle;
    IA64::UnitKind Unit;
    bool IsMLXSlot;
    bool IsMidStopMOnly; // Slot 0 of 0x0A (.m;mi) for M-unit PlaceLast
    bool IsAfterMidStop; // Slots 1..2 of 0x0A must remain NOP
  };

  FlatSlot Slots[6];
  unsigned TotalSlots = 0;
  unsigned AvailM = 0, AvailI = 0, AvailF = 0, AvailB = 0, AvailX = 0;

  for (unsigned B = 0; B < NumBundles; ++B) {
    const IA64::TemplateInfo &TI = IA64::getTemplateInfo(BaseTemplates[B]);
    const bool IsMLX = (TI.SlotUnits[1] == IA64::UnitL);
    if (IsMLX) {
      Slots[TotalSlots++] = {static_cast<uint8_t>(B), 0, IA64::UnitM, true,
                             false, false};
      Slots[TotalSlots++] = {static_cast<uint8_t>(B), 1, IA64::UnitX, true,
                             false, false};
      ++AvailM;
      ++AvailX;
    } else if (TI.MidStopSlot == 0) {
      // Architectural .m;mi bundle dedicated to a PlaceLast M-unit op in Slot 0.
      Slots[TotalSlots++] = {static_cast<uint8_t>(B), 0, IA64::UnitM, false,
                             true, false};
      Slots[TotalSlots++] = {static_cast<uint8_t>(B), 1, IA64::UnitM, false,
                             false, true};
      Slots[TotalSlots++] = {static_cast<uint8_t>(B), 2, IA64::UnitI, false,
                             false, true};
      ++AvailM;
    } else {
      for (unsigned S = 0; S < 3; ++S) {
        IA64::UnitKind U = TI.SlotUnits[S];
        Slots[TotalSlots++] = {static_cast<uint8_t>(B), static_cast<uint8_t>(S),
                               U, false, false, false};
        if (U == IA64::UnitM)
          ++AvailM;
        else if (U == IA64::UnitI)
          ++AvailI;
        else if (U == IA64::UnitF)
          ++AvailF;
        else if (U == IA64::UnitB)
          ++AvailB;
      }
    }
  }

  // O(1) unit capacity pre-check before backtracking.
  unsigned NeedTrueM = 0, NeedTrueI = 0, NeedA = 0, NeedF = 0, NeedB = 0,
           NeedX = 0;
  for (const DAGNode *N : Ops) {
    switch (N->Unit) {
    case IA64::UnitM:
      ++NeedTrueM;
      break;
    case IA64::UnitI:
      ++NeedTrueI;
      break;
    case IA64::UnitA:
      ++NeedA;
      break;
    case IA64::UnitF:
      ++NeedF;
      break;
    case IA64::UnitB:
      ++NeedB;
      break;
    case IA64::UnitX:
      ++NeedX;
      break;
    default:
      return false;
    }
  }

  if (NeedTrueM > AvailM || NeedTrueI > AvailI ||
      (NeedTrueM + NeedTrueI + NeedA) > (AvailM + AvailI) ||
      NeedF > AvailF || NeedB > AvailB || NeedX > AvailX)
    return false;

  // Count active (non-after-mid-stop) slots available for placing ops.
  unsigned ActiveSlots = 0;
  for (unsigned S = 0; S < TotalSlots; ++S)
    if (!Slots[S].IsAfterMidStop)
      ++ActiveSlots;
  if (K > ActiveSlots)
    return false;

  // Setup target CyclePlan skeleton.
  CyclePlan Trial;
  Trial.NumBundles = NumBundles;
  for (unsigned B = 0; B < NumBundles; ++B) {
    bool IsLastBundle = (B + 1 == NumBundles);
    Trial.Templates[B] =
        static_cast<uint8_t>(BaseTemplates[B] | (IsLastBundle ? 1U : 0U));
    const IA64::TemplateInfo &TI = IA64::getTemplateInfo(BaseTemplates[B]);
    Trial.NumSlots[B] = (TI.SlotUnits[1] == IA64::UnitL) ? 2U : 3U;
    Trial.SlotOpIdx[B][0] = -1;
    Trial.SlotOpIdx[B][1] = -1;
    Trial.SlotOpIdx[B][2] = -1;
  }

  // Determine whether an op is strictly required to occupy the final active
  // slot or a specific slot.
  const unsigned LastBundleIdx = NumBundles - 1;
  const unsigned LastActiveSlot = ActiveSlots - 1;
  const uint8_t AllOpsMask = static_cast<uint8_t>((1U << K) - 1U);
  uint8_t ChkMask = 0;
  for (unsigned I = 0; I < K; ++I)
    if (Ops[I]->IsChkS)
      ChkMask |= static_cast<uint8_t>(1U << I);
  const uint8_t NonChkMask = static_cast<uint8_t>(AllOpsMask & ~ChkMask);
  if (RequireFrontLoadedChkS && ChkMask != 0 &&
      IA64::getTemplateInfo(BaseTemplates[0]).MidStopSlot >= 0)
    return false;

  auto opFitsFlatSlot = [&](unsigned OpIdx, unsigned FlatIdx,
                            uint8_t AssignedMask) -> bool {
    const DAGNode *N = Ops[OpIdx];
    const FlatSlot &FS = Slots[FlatIdx];
    if (FS.IsAfterMidStop)
      return false;
    if (!IA64::unitFitsSlot(N->Unit, FS.Unit))
      return false;
    if (RequireFrontLoadedChkS && ChkMask != 0) {
      if (N->IsChkS) {
        if (FS.BundleIdx != 0 || (AssignedMask & NonChkMask) != 0)
          return false;
      } else if ((ChkMask & ~AssignedMask) != 0) {
        return false;
      }
    }
    if (N->MustBeFirst && FlatIdx != 0)
      return false;
    if (N->MustBeSlot2 && (FS.IsMLXSlot || FS.SlotInBundle != 2 ||
                           FS.BundleIdx != LastBundleIdx))
      return false;
    if (N->IsRealBranch && FS.BundleIdx != LastBundleIdx)
      return false;
    if (N->MustBeLast) {
      // Must be the very last real instruction placed in the cycle.
      if ((AssignedMask | static_cast<uint8_t>(1U << OpIdx)) != AllOpsMask)
        return false;
      if (N->Unit == IA64::UnitM) {
        if (!FS.IsMidStopMOnly || FS.BundleIdx != LastBundleIdx)
          return false;
      } else if (N->Unit == IA64::UnitX) {
        if (!FS.IsMLXSlot || FS.SlotInBundle != 1 ||
            FS.BundleIdx != LastBundleIdx)
          return false;
      } else {
        if (FS.IsMLXSlot || FS.SlotInBundle != 2 ||
            FS.BundleIdx != LastBundleIdx)
          return false;
      }
    }
    if (FS.IsMidStopMOnly && (!N->MustBeLast || N->Unit != IA64::UnitM))
      return false;
    return true;
  };

  auto dfs = [&](auto &&Self, unsigned FlatIdx, uint8_t AssignedMask,
                 unsigned PlacedCount) -> bool {
    if (PlacedCount == K)
      return fitsCycleDispersal(Ops, Trial, Limits);
    if (FlatIdx >= ActiveSlots)
      return false;

    unsigned RemainingSlots = ActiveSlots - FlatIdx;
    unsigned RemainingOps = K - PlacedCount;
    if (RemainingOps > RemainingSlots)
      return false;

    const FlatSlot &FS = Slots[FlatIdx];

    // Collect candidate unplaced ops whose intra-cycle predecessors are placed.
    SmallVector<unsigned, MaxCycleOps> Cands;
    for (unsigned I = 0; I < K; ++I) {
      if (AssignedMask & (1U << I))
        continue;
      if ((PredMask[I] & ~AssignedMask) != 0)
        continue;
      if (!opFitsFlatSlot(I, FlatIdx, AssignedMask))
        continue;
      Cands.push_back(I);
    }

    // Order candidates to find a dispersal-valid assignment immediately:
    //  1. MustBeFirst at slot 0
    //  2. On Poulson, prefer A9 MM-ALU in I-slots and non-MM-ALU in M-slots
    //  3. Strict unit match (UnitM in M, UnitI in I) before flexible UnitA
    //     (unless DynamicAToM with I-slot overflow prefers UnitA in I)
    //  4. Non-branch before branch unless this is the final active slot
    std::stable_sort(Cands.begin(), Cands.end(), [&](unsigned A, unsigned B) {
      const DAGNode *NA = Ops[A];
      const DAGNode *NB = Ops[B];
      if (NA->MustBeFirst != NB->MustBeFirst)
        return NA->MustBeFirst;
      if (NA->IsChkS != NB->IsChkS)
        return NA->IsChkS;
      if (Limits.PreferMMALUInI && FS.Unit == IA64::UnitI &&
          NA->IsA9MMALU != NB->IsA9MMALU)
        return NA->IsA9MMALU;
      if (Limits.PreferMMALUInI && FS.Unit == IA64::UnitM &&
          NA->IsA9MMALU != NB->IsA9MMALU)
        return !NA->IsA9MMALU;
      bool ExactA = (NA->Unit == FS.Unit);
      bool ExactB = (NB->Unit == FS.Unit);
      if (ExactA != ExactB)
        return ExactA;
      // Prefer SlotI0Only ops for the first I-slot in multi-I cycles to avoid
      // Itanium 2 I0-only dispersal splits.
      if (FS.Unit == IA64::UnitI &&
          (NA->SlotCls == IA64::SlotI0Only) !=
              (NB->SlotCls == IA64::SlotI0Only))
        return NA->SlotCls == IA64::SlotI0Only;
      if (FlatIdx != LastActiveSlot && NA->IsRealBranch != NB->IsRealBranch)
        return !NA->IsRealBranch;
      return A < B;
    });

    // Try placing a candidate instruction in this slot.
    for (unsigned OpIdx : Cands) {
      Trial.SlotOpIdx[FS.BundleIdx][FS.SlotInBundle] =
          static_cast<int8_t>(OpIdx);
      if (Self(Self, FlatIdx + 1,
               static_cast<uint8_t>(AssignedMask | (1U << OpIdx)),
               PlacedCount + 1))
        return true;
      Trial.SlotOpIdx[FS.BundleIdx][FS.SlotInBundle] = -1;
    }

    // Try leaving this slot as a NOP (if enough slots remain and slot 0 is not
    // required by a MustBeFirst op).
    if (RemainingOps < RemainingSlots && !FS.IsMidStopMOnly) {
      bool NeedFirstHere = false;
      if (FlatIdx == 0) {
        for (unsigned I = 0; I < K; ++I)
          if (!(AssignedMask & (1U << I)) && Ops[I]->MustBeFirst)
            NeedFirstHere = true;
      }
      if (!NeedFirstHere) {
        if (Self(Self, FlatIdx + 1, AssignedMask, PlacedCount))
          return true;
      }
    }

    return false;
  };

  if (!dfs(dfs, 0, 0, 0))
    return false;

  Trial.Score = scoreCyclePlan(Ops, Trial, Limits);
  Out = Trial;
  return true;
}

bool tryAssignTwoBundleTemplates(
    ArrayRef<const DAGNode *> Ops,
    const std::array<uint8_t, MaxCycleOps> &PredMask,
    const DispersalLimits &Limits, CyclePlan &BestPlan,
    bool AllowTwoBundles, bool AllowMultiBranch,
    bool RequireFrontLoadedChkS) {
  const unsigned K = static_cast<unsigned>(Ops.size());
  if (K == 0 || K > MaxCycleOps)
    return false;

  unsigned NumF = 0, NumB = 0, NumX = 0, NumTrueM = 0, NumTrueI = 0,
           NumIntLd = 0, NumSt = 0, NumMMALU = 0;
  bool HasPlaceLastM = false;
  for (const DAGNode *N : Ops) {
    if (N->Unit == IA64::UnitF)
      ++NumF;
    if (N->Unit == IA64::UnitB)
      ++NumB;
    if (N->Unit == IA64::UnitX)
      ++NumX;
    if (N->Unit == IA64::UnitM) {
      ++NumTrueM;
      if (N->IsIntLoad)
        ++NumIntLd;
      if (N->IsStore)
        ++NumSt;
      if (N->MustBeLast)
        HasPlaceLastM = true;
    }
    if (N->Unit == IA64::UnitI)
      ++NumTrueI;
    if (N->IsA9MMALU)
      ++NumMMALU;
  }

  // Hard 6-slot (<= 2-bundle) cap; up to Limits.MaxB (3) compatible branches.
  const unsigned MaxBAllowed = AllowMultiBranch ? Limits.MaxB : 1U;
  if (K + NumX > 6 || NumX > MaxCycleBundles)
    return false;
  if (NumB > MaxBAllowed || NumF > Limits.MaxF)
    return false;
  if (NumTrueM > Limits.MaxTrueM || NumIntLd > Limits.MaxMLoad ||
      NumSt > Limits.MaxMStore || NumTrueI > Limits.MaxTrueI)
    return false;
  if (Limits.PreferMMALUInI && (NumTrueI + NumMMALU > 4))
    return false;

  // Build filtered candidate template lists for bundle 0 and the final bundle.
  auto collectCandidates = [&](bool IsLastBundle, bool AllowIt1SyntheticF,
                               SmallVectorImpl<uint8_t> &OutTmpls) {
    if (IsLastBundle && HasPlaceLastM) {
      OutTmpls.push_back(0x0A); // .m;mi (mandatory for PlaceLast M-unit)
      return;
    }
    for (uint8_t BaseT : BaseNormalTemplates) {
      if (BaseT == 0x04 && NumX == 0)
        continue;
      unsigned BSlots = countTemplateUnit(BaseT, IA64::UnitB);
      if (!IsLastBundle && BSlots > 0)
        continue; // Never place a B-template in Bundle 0 of a 2-bundle cycle.
      if (BSlots > 0 && NumB == 0)
        continue;
      if (BaseT == 0x12 && NumB < 2) // .mbb only for >= 2 branches
        continue;
      if (BaseT == 0x16 && NumB < 3) // .bbb only for 3 branches
        continue;
      if (templateHasUnit(BaseT, IA64::UnitF) && NumF == 0) {
        if (!AllowIt1SyntheticF || BaseT != 0x0C) // Only .mfi on Itanium 1
          continue;
      }
      OutTmpls.push_back(BaseT);
    }
  };

  bool Found = false;
  auto consider = [&](const CyclePlan &Cand) {
    if (!Found || Cand.Score > BestPlan.Score) {
      Found = true;
      BestPlan = Cand;
    }
  };

  // Phase 1: Try single-bundle templates first (optimal density & 0 extra bdl).
  if (K + NumX <= 3 && (!HasPlaceLastM || K == 1)) {
    SmallVector<uint8_t, 10> SingleTmpls;
    collectCandidates(/*IsLastBundle=*/true, /*AllowIt1SyntheticF=*/false,
                      SingleTmpls);
    for (uint8_t T0 : SingleTmpls) {
      if (NumB > 0 && countTemplateUnit(T0, IA64::UnitB) < NumB)
        continue;
      uint8_t Pair[MaxCycleBundles] = {T0, 0x08};
      CyclePlan Cand;
      if (tryMatchTemplateSequence(Ops, PredMask, /*NumBundles=*/1, Pair,
                                   Limits, Cand, RequireFrontLoadedChkS))
        consider(Cand);
    }
    if (Found)
      return true;
  }

  // Phase 2: Try 2-bundle template pairs (T0, T1) for 2..6 ops.
  if (!AllowTwoBundles || Limits.MaxBundlesPerCycle < 2)
    return false;

  const bool AllowIt1SyntheticF = (!Limits.DynamicAToM && K >= 4);
  SmallVector<uint8_t, 10> T0List;
  SmallVector<uint8_t, 10> T1List;
  collectCandidates(/*IsLastBundle=*/false, AllowIt1SyntheticF, T0List);
  collectCandidates(/*IsLastBundle=*/true, AllowIt1SyntheticF, T1List);

  for (uint8_t T0 : T0List) {
    for (uint8_t T1 : T1List) {
      // Quick MLX count check: need at least NumX MLX bundles.
      unsigned MLXCount = (T0 == 0x04 ? 1U : 0U) + (T1 == 0x04 ? 1U : 0U);
      if (MLXCount != NumX)
        continue;
      // Quick B-slot check: T1 must carry enough B slots for all branches.
      if (NumB > 0 && countTemplateUnit(T1, IA64::UnitB) < NumB)
        continue;

      uint8_t Pair[MaxCycleBundles] = {T0, T1};
      CyclePlan Cand;
      if (tryMatchTemplateSequence(Ops, PredMask, /*NumBundles=*/2, Pair,
                                   Limits, Cand, RequireFrontLoadedChkS))
        consider(Cand);
    }
  }

  return Found;
}

// Compute the 6-bit intra-cycle ordering mask for a candidate set of cycle ops.
// Bit J is set in Mask[I] (J < I) whenever Ops[J] must precede Ops[I] in final
// bundle/slot order to preserve WAR, 0-cycle RAW, memory, and placement safety.
void computeIntraCyclePredMask(ArrayRef<const DAGNode *> Ops,
                               const IA64MCChecker &Checker,
                               BatchAAResults *BatchAA,
                               bool PreserveExactOrder,
                               std::array<uint8_t, MaxCycleOps> &Mask) {
  Mask.fill(0);
  const unsigned K = static_cast<unsigned>(Ops.size());
  assert(K <= MaxCycleOps && "Cycle cannot exceed MaxCycleOps");
  if (K > MaxCycleOps)
    return;
  if (PreserveExactOrder) {
    for (unsigned I = 0; I < K; ++I)
      Mask[I] = static_cast<uint8_t>((1U << I) - 1U);
    return;
  }

  auto unitsOverlap = [](ArrayRef<MCRegUnit> A, ArrayRef<MCRegUnit> B) -> bool {
    for (MCRegUnit UA : A)
      for (MCRegUnit UB : B)
        if (UA == UB)
          return true;
    return false;
  };

  for (unsigned J = 0; J < K; ++J) {
    const DAGNode *NJ = Ops[J];
    for (unsigned I = J + 1; I < K; ++I) {
      const DAGNode *NI = Ops[I];
      bool MustOrder = false;

      // 1. Direct DAG edge J -> I or I -> J (evaluated first so reverse DAG
      //    edges never collide with Steps 2..4 and create cycles in Mask).
      bool FoundRevEdge = false;
      for (const DAGNode::Edge &E : NJ->Succs) {
        if (E.Succ == NI->Index) {
          MustOrder = true;
          break;
        }
      }
      if (!MustOrder) {
        for (const DAGNode::Edge &E : NI->Succs) {
          if (E.Succ == NJ->Index) {
            Mask[J] |= static_cast<uint8_t>(1U << I);
            FoundRevEdge = true;
            break;
          }
        }
      }
      if (FoundRevEdge)
        continue;

      // 2. Placement / branch / call / side-effect / RegMask / predicate-def
      //    ordering (never reorder a predicate writer across a predicated op in
      //    the same cycle, since IA64MCChecker invalidates prior mutex relations
      //    and group-write QPs at the slot where a predicate is overwritten).
      if (!MustOrder &&
          (NJ->MustBeFirst || NI->MustBeLast ||
           NI->IsRealBranch || NJ->IsRealBranch || NJ->HasRegMask ||
           NI->HasRegMask ||
           (NJ->TouchesAllPRs &&
            (NI->TouchesAllPRs || NI->WritesAnyPR || NI->QPIdx != 0)) ||
           (NI->TouchesAllPRs &&
            (NJ->TouchesAllPRs || NJ->WritesAnyPR || NJ->QPIdx != 0)) ||
           (NI->WritesAnyPR && NJ->QPIdx != 0) ||
           (NJ->WritesAnyPR && NI->QPIdx != 0) ||
           (NJ->TouchesUNAT && NI->TouchesUNAT) ||
           (NJ->TouchesFPSR && NI->TouchesFPSR) ||
           (NJ->TouchesCFMRSE && NI->TouchesCFMRSE))) {
        MustOrder = true;
      }

      // 3. Direct physical register overlap (WAR/RAW/WAW safety even if PPG
      //    suppressed a DAG edge that IA64MCChecker cannot prove mutex).
      if (!MustOrder) {
        bool RegConflict = unitsOverlap(NJ->UseUnits, NI->DefUnits) ||
                           unitsOverlap(NJ->DefUnits, NI->UseUnits) ||
                           unitsOverlap(NJ->DefUnits, NI->DefUnits);
        if (RegConflict) {
          bool CheckerMutex =
              (!NJ->IsUncondPred && !NI->IsUncondPred && NJ->QPIdx != 0 &&
               NI->QPIdx != 0 && Checker.arePredsMutex(NJ->QPIdx, NI->QPIdx));
          if (!CheckerMutex)
            MustOrder = true;
        }
      }

      // 4. Memory / ALAT ordering: preserve slot order between aliasing memory
      //    ops or non-store ALAT instructions (ld.a / ld.c / chk.a / invala).
      if (!MustOrder &&
          (NJ->MI->mayLoadOrStore() || isNonStoreALAT(NJ->ALAT)) &&
          (NI->MI->mayLoadOrStore() || isNonStoreALAT(NI->ALAT))) {
        bool ALATInteract =
            (isNonStoreALAT(NJ->ALAT) &&
             (isNonStoreALAT(NI->ALAT) || NI->MI->mayStore())) ||
            (isNonStoreALAT(NI->ALAT) &&
             (isNonStoreALAT(NJ->ALAT) || NJ->MI->mayStore()));
        if (ALATInteract ||
            NJ->MI->mayAlias(BatchAA, *NI->MI, /*UseTBAA=*/true))
          MustOrder = true;
      }

      if (MustOrder)
        Mask[I] |= static_cast<uint8_t>(1U << J);
    }
  }

  // Transitive closure (Floyd-Warshall) over K <= 6 elements.
  for (unsigned KMid = 0; KMid < K; ++KMid) {
    for (unsigned I = 0; I < K; ++I) {
      if (Mask[I] & (1U << KMid))
        Mask[I] |= Mask[KMid];
    }
  }
}

//===----------------------------------------------------------------------===//
// Bundle Finalization & Liveness Fixup
//===----------------------------------------------------------------------===//

/// Finalize a 128-bit IA-64 bundle while preserving EPIC group-level liveness
/// (handling mutually-exclusive predicated defs/uses cleanly for LLVM's
/// linear MachineVerifier).
MachineInstr *finalizeIA64Bundle(MachineFunction &MF, MachineBasicBlock &MBB,
                                 MachineBasicBlock::instr_iterator First,
                                 MachineBasicBlock::instr_iterator Last,
                                 uint8_t Template,
                                 const TargetRegisterInfo *TRI) {
  const IA64::TemplateInfo &TI = IA64::getTemplateInfo(Template);
  const int MidStopSlot = TI.MidStopSlot;

  auto groupOfSlot = [MidStopSlot](int SlotIdx) -> unsigned {
    return (MidStopSlot >= 0 && SlotIdx > MidStopSlot) ? 1U : 0U;
  };

  SmallVector<std::pair<MCRegister, MCRegister>, 8> CurGroupDefs;
  SmallVector<MCRegister, 8> PreStopLiveDefs;
  SmallVector<MCRegister, 8> PostStopLiveDefs;
  SmallVector<MCRegister, 8> PostStopKills;

  unsigned CurGroup = 0;
  int SlotIdx = 0;
  for (auto I = First; I != Last; ++I) {
    if (I->isDebugInstr())
      continue;
    unsigned G = groupOfSlot(SlotIdx);
    if (G != CurGroup) {
      CurGroup = G;
      CurGroupDefs.clear();
    }

    MCRegister CurQP = extractInstQP(*I);

    for (unsigned OpIdx = 0, E = I->getNumOperands(); OpIdx < E; ++OpIdx) {
      MachineOperand &MO = I->getOperand(OpIdx);
      if (!MO.isReg() || !MO.isUse() || MO.isUndef() ||
          !MO.getReg().isPhysical())
        continue;
      MCRegister UReg = MO.getReg().asMCReg();
      if (isConstantHardwiredReg(UReg) || !MO.isKill())
        continue;

      bool ClearKill = false;
      for (auto [DReg, DefQP] : CurGroupDefs) {
        if (TRI->regsOverlap(UReg, DReg) && DefQP != IA64::P0 &&
            CurQP != IA64::P0 && CurQP != DefQP) {
          ClearKill = true;
          break;
        }
      }

      if (!ClearKill) {
        int JSlot = SlotIdx + 1;
        for (auto J = std::next(I); J != Last && !ClearKill; ++J) {
          if (J->isDebugInstr())
            continue;
          if (groupOfSlot(JSlot++) != G)
            break;
          for (const MachineOperand &JMO : J->operands()) {
            if (JMO.isReg() && JMO.isUse() && !JMO.isUndef() &&
                JMO.getReg().isPhysical() &&
                TRI->regsOverlap(UReg, JMO.getReg().asMCReg())) {
              ClearKill = true;
              break;
            }
          }
        }
      }

      if (ClearKill)
        MO.setIsKill(false);
      else if (G == 1)
        PostStopKills.push_back(UReg);
    }

    for (const MachineOperand &MO : I->operands()) {
      if (!MO.isReg() || !MO.isDef() || !MO.getReg().isPhysical())
        continue;
      MCRegister DReg = MO.getReg().asMCReg();
      if (isConstantHardwiredReg(DReg))
        continue;
      CurGroupDefs.emplace_back(DReg, CurQP);
      if (!MO.isDead()) {
        if (G == 0)
          PreStopLiveDefs.push_back(DReg);
        else
          PostStopLiveDefs.push_back(DReg);
      }
    }
    ++SlotIdx;
  }

  finalizeBundle(MBB, First, Last);

  MachineBasicBlock::instr_iterator HeaderIt = std::prev(First);
  assert(HeaderIt->isBundle() && "Expected TargetOpcode::BUNDLE header");

  auto isSurvivingLiveDef = [&](MCRegister HReg) -> bool {
    for (MCRegister LReg : PostStopLiveDefs)
      if (TRI->regsOverlap(HReg, LReg))
        return true;
    for (MCRegister LReg : PreStopLiveDefs) {
      if (!TRI->regsOverlap(HReg, LReg))
        continue;
      bool KilledPostStop = false;
      for (MCRegister KReg : PostStopKills) {
        if (TRI->regsOverlap(LReg, KReg)) {
          KilledPostStop = true;
          break;
        }
      }
      if (!KilledPostStop)
        return true;
    }
    return false;
  };

  for (MachineOperand &MO : HeaderIt->operands()) {
    if (!MO.isReg() || !MO.isDef() || !MO.isDead() || !MO.getReg().isPhysical())
      continue;
    if (isSurvivingLiveDef(MO.getReg().asMCReg()))
      MO.setIsDead(false);
  }

  HeaderIt->addOperand(MF, MachineOperand::CreateImm(Template));
  assert(HeaderIt->getOperand(0).isImm() &&
         HeaderIt->getOperand(0).getImm() == Template &&
         "5-bit template must reside at Operand 0 of TargetOpcode::BUNDLE");
  noteBundlesEmitted();
  return &*HeaderIt;
}

/// Predicate-aware backward kill-flag recomputation over an unbundled MBB
/// after instruction reordering. Never marks predicated defs as killing
/// incoming live ranges, and preserves live ranges across INLINEASM,
/// CLEANUPRET/CATCHRET, and pre-existing BUNDLE instructions.
void fixupKillsPredicatedSafe(MachineBasicBlock &MBB,
                              const MachineRegisterInfo &MRI,
                              const TargetRegisterInfo &TRI) {
  if (!MRI.tracksLiveness()) {
    for (MachineInstr &MI : MBB) {
      if (MI.isDebugInstr() || MI.isMetaInstruction() || MI.isBundle() ||
          MI.isInlineAsm())
        continue;
      for (MachineOperand &MO : MI.operands()) {
        if (MO.isReg() && MO.isUse() && MO.isKill())
          MO.setIsKill(false);
      }
    }
    return;
  }

  LiveRegUnits LiveRegs(TRI);
  LiveRegs.addLiveOuts(MBB);
  SmallVector<MachineInstr *, 4> StaleKills;

  // Detect any non-terminator call positioned after a conditional terminator
  // (e.g., `(p) br.cond Target; br.call callee` scheduled into one .mbb/.bbb
  // cycle). Its RegMask/defs execute only on the fallthrough path and must not
  // kill values that remain live-in along taken terminator edges.
  SmallPtrSet<const MachineInstr *, 2> PostTermCalls;
  bool SawTerminator = false;
  for (const MachineInstr &MI : MBB) {
    if (MI.isDebugInstr() || MI.isMetaInstruction() || MI.isCFIInstruction() ||
        MI.isEHLabel() || MI.isPosition() || MI.isTransient())
      continue;
    if (MI.isTerminator())
      SawTerminator = true;
    else if (SawTerminator && MI.isCall())
      PostTermCalls.insert(&MI);
  }

  for (MachineInstr &MI : llvm::reverse(MBB)) {
    if (MI.isKill()) {
      StaleKills.push_back(&MI);
      continue;
    }
    if (MI.isDebugInstr() || MI.isMetaInstruction() || MI.isCFIInstruction() ||
        MI.isEHLabel() || MI.isPosition() || MI.isTransient())
      continue;

    // Pre-existing BUNDLEs and pseudo/inline-asm barriers still define,
    // clobber, and read physical registers; update LiveRegs across them
    // without mutating their internal kill flags. Control-speculation check
    // pseudos are real scheduled ops whose kill flags MUST be kept accurate.
    const bool PreserveKillFlags =
        MI.isBundle() || MI.isInlineAsm() ||
        (MI.isPseudo() && !isChkSPseudoOpc(MI.getOpcode()));
    const uint64_t TS = MI.getDesc().TSFlags;
    const bool HasNonZeroQP =
        !PreserveKillFlags && IA64::isPredicated(TS) &&
        extractInstQP(MI) != IA64::P0;
    const bool IsUncondPredOnly = HasNonZeroQP && IA64::isUncondPredWriter(TS);
    const bool IsPred =
        !PreserveKillFlags &&
        (isPredicatedNonUncond(MI) ||
         IA64::getParallelCmpKind(TS) != IA64::ParCmpNone ||
         PostTermCalls.contains(&MI));

    // Step backward across defs and RegMask clobbers (only unconditional defs
    // and unconditional RegMasks terminate incoming live ranges; note that
    // predicated `frcpa`/`frsqrta` write PR unconditionally but FR
    // conditionally).
    for (const MachineOperand &MO : MI.operands()) {
      if (MO.isReg()) {
        if (!MO.isDef() || !MO.getReg().isPhysical())
          continue;
        const bool IsCondFRDef =
            IsUncondPredOnly && IA64::FRRegClass.contains(MO.getReg());
        if (!IsPred && !IsCondFRDef && !MI.isBundle())
          LiveRegs.removeReg(MO.getReg());
      } else if (MO.isRegMask()) {
        if (!IsPred && !MI.isBundle())
          LiveRegs.removeRegsNotPreserved(MO.getRegMask());
      }
    }

    // Update kill flags on register uses for scheduled unbundled instructions.
    if (!PreserveKillFlags) {
      for (MachineOperand &MO : MI.operands()) {
        if (!MO.isReg() || !MO.readsReg() || !MO.getReg().isPhysical())
          continue;
        MCRegister Reg = MO.getReg().asMCReg();
        if (isConstantHardwiredReg(Reg) || MRI.isReserved(Reg)) {
          MO.setIsKill(false);
          continue;
        }
        bool IsKill = LiveRegs.available(Reg);
        MO.setIsKill(IsKill);
      }
    }

    // Add all non-undef reads to LiveRegs.
    for (const MachineOperand &MO : MI.operands()) {
      if (!MO.isReg() || !MO.readsReg() || !MO.getReg().isPhysical())
        continue;
      MCRegister Reg = MO.getReg().asMCReg();
      if (!isConstantHardwiredReg(Reg))
        LiveRegs.addReg(Reg);
    }
  }

  for (MachineInstr *KillMI : StaleKills)
    KillMI->eraseFromParent();
}

/// Return true if Plan emits instructions in a different order than the
/// pick-order sequence [0 .. NumOps-1].
bool planReordersOps(const CyclePlan &Plan, unsigned NumOps) {
  unsigned Expected = 0;
  for (unsigned B = 0; B < Plan.NumBundles; ++B) {
    for (unsigned S = 0; S < Plan.NumSlots[B]; ++S) {
      int8_t Idx = Plan.SlotOpIdx[B][S];
      if (Idx < 0)
        continue;
      if (static_cast<unsigned>(Idx) != Expected++)
        return true;
    }
  }
  return Expected != NumOps;
}

/// Replay a candidate CyclePlan in its exact final emitted slot order against
/// BaseChecker, ensuring 100% architectural DV equivalence with llvm-ias.
bool verifyPlanInEmittedSlotOrder(const IA64MCChecker &BaseChecker,
                                  ArrayRef<const DAGNode *> Ops,
                                  const CyclePlan &Plan,
                                  const IA64InstrInfo &TII,
                                  IA64MCChecker *OutChecker) {
  IA64MCChecker Replay = BaseChecker;
  SmallVector<std::string, 2> Diags;
  for (unsigned B = 0; B < Plan.NumBundles; ++B) {
    for (unsigned S = 0; S < Plan.NumSlots[B]; ++S) {
      int8_t Idx = Plan.SlotOpIdx[B][S];
      if (Idx < 0)
        continue;
      const MCInst &MC = Ops[Idx]->TempMC;
      if (Replay.hasInstructionsInGroup()) {
        if (Replay.requiresStopAfterPrev())
          return false;
        Diags.clear();
        if (Replay.checkInstruction(MC, TII, Diags))
          return false;
      }
      Replay.recordInstruction(MC, TII);
    }
  }
  if (OutChecker)
    *OutChecker = std::move(Replay);
  return true;
}

/// Return true if BundleHeader contains an unconditional, non-dead def of Reg.

} // namespace llvm::ia64_vliw
