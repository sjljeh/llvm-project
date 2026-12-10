//===-- IA64BundlerPass.cpp - IA-64 128-Bit Bundle Packetizer Pass --------===//
//
// Part of the LLVM Project, under the Apache License v2.0 with LLVM Exceptions.
// See https://llvm.org/LICENSE.txt for license information.
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
//
//===----------------------------------------------------------------------===//
//
// Post-stop-bit pre-emit pass that packs stop-delimited IA-64 instruction
// sequences into legal 128-bit TargetOpcode::BUNDLE packets using all 24 valid
// 5-bit bundle templates (including MLX 2-slot bundles and M;;MI / MI;;I
// mid-bundle stops), inserts explicit canonical NOPs for unused slots, attaches
// the 5-bit template encoding as Operand 0 of the TargetOpcode::BUNDLE header,
// and erases consumed IA64::STOP markers.
//
// Supports both Legacy Pass Manager and LLVM 24 New Pass Manager (NPM).
//
//===----------------------------------------------------------------------===//

#include "IA64.h"
#include "IA64InstrInfo.h"
#include "IA64Subtarget.h"
#include "MCTargetDesc/IA64BaseInfo.h"
#include "llvm/ADT/ArrayRef.h"
#include "llvm/ADT/SmallVector.h"
#include "llvm/CodeGen/MFPropsModifier.h"
#include "llvm/CodeGen/MachineBasicBlock.h"
#include "llvm/CodeGen/MachineFunction.h"
#include "llvm/CodeGen/MachineFunctionPass.h"
#include "llvm/CodeGen/MachineInstrBuilder.h"
#include "llvm/CodeGen/MachineInstrBundle.h"
#include "llvm/CodeGen/MachinePassManager.h"
#include "llvm/PassRegistry.h"
#include "llvm/Support/ErrorHandling.h"
#include <algorithm>
#include <cassert>
#include <cstdint>
#include <iterator>

#define DEBUG_TYPE "ia64-bundler"

using namespace llvm;

namespace {

struct PendingInst {
  MachineInstr *MI = nullptr;
  IA64::UnitKind Unit = IA64::UnitNone;
  uint64_t TSFlags = 0;
  bool StopAfter = false;
  bool MustBeFirst = false;
  bool MustBeLast = false;
  bool MustBeSlot2 = false;
};

struct BundleMatch {
  uint8_t Template = 0x09;
  unsigned Count = 0;
  unsigned Slots[3] = {0, 0, 0};
  bool EndsGroup = true;
};

// Preferred even base templates (bit 0 = EndStop). Ordered to favor standard
// Itanium 2 templates (MMI/MII/MFI/MMF/MIB/MMB/MFB/MBB/BBB), MLX for UnitX,
// and mid-bundle-stop templates (M;;MI 0x0A, MI;;I 0x02) when absorbing stops.
constexpr uint8_t PreferredBaseTemplates[] = {
    0x08, // .mmi
    0x00, // .mii
    0x0C, // .mfi
    0x0E, // .mmf
    0x10, // .mib
    0x18, // .mmb
    0x1C, // .mfb
    0x12, // .mbb
    0x16, // .bbb
    0x04, // .mlx
    0x0A, // .m;mi (mid-stop after slot 0)
    0x02, // .mi;i (mid-stop after slot 1)
};

unsigned getNopOpcodeForUnit(IA64::UnitKind U) {
  switch (U) {
  case IA64::UnitM:
  case IA64::UnitA:
    return IA64::NOP_M;
  case IA64::UnitI:
    return IA64::NOP_I;
  case IA64::UnitF:
    return IA64::NOP_F;
  case IA64::UnitB:
    return IA64::NOP_B;
  case IA64::UnitX:
    return IA64::NOP_X;
  case IA64::UnitL:
  case IA64::UnitNone:
    return IA64::NOP_M;
  }
  return IA64::NOP_M;
}

bool isBundleBarrier(const MachineInstr &MI) {
  return MI.isInlineAsm() || MI.isCFIInstruction() || MI.isPosition() ||
         MI.isDebugInstr() || MI.isImplicitDef() || MI.isKill() ||
         MI.isMetaInstruction() || MI.isTransient() || MI.isBundle();
}

bool tryMatchMLX(ArrayRef<PendingInst> Slice, unsigned K, bool AtGroupStart,
                 bool ForceEndStopOnLast, BundleMatch &Out) {
  if (K == 2) {
    const PendingInst &P0 = Slice[0];
    const PendingInst &P1 = Slice[1];
    if (!IA64::unitFitsSlot(P0.Unit, IA64::UnitM) || P1.Unit != IA64::UnitX)
      return false;
    if (P0.StopAfter || P0.MustBeLast || P0.MustBeSlot2)
      return false;
    if (P0.MustBeFirst && !AtGroupStart)
      return false;
    if (P1.MustBeFirst)
      return false;

    bool EndStop = P1.StopAfter || P1.MustBeLast ||
                   (Slice.size() > 2 && Slice[2].MustBeFirst) ||
                   (ForceEndStopOnLast && Slice.size() == 2);
    Out.Template = static_cast<uint8_t>(0x04 | (EndStop ? 1U : 0U));
    Out.Count = 2;
    Out.Slots[0] = 0;
    Out.Slots[1] = 1;
    Out.EndsGroup = EndStop;
    return true;
  }

  if (K == 1) {
    const PendingInst &P0 = Slice[0];
    if (P0.Unit != IA64::UnitX)
      return false;
    if (P0.MustBeFirst && !AtGroupStart)
      return false;
    bool EndStop = P0.StopAfter || P0.MustBeLast ||
                   (Slice.size() > 1 && Slice[1].MustBeFirst) ||
                   (ForceEndStopOnLast && Slice.size() == 1);
    Out.Template = static_cast<uint8_t>(0x04 | (EndStop ? 1U : 0U));
    Out.Count = 1;
    Out.Slots[0] = 1; // Slot 0 receives NOP_M, Op2 receives the X-unit MI.
    Out.EndsGroup = EndStop;
    return true;
  }

  return false;
}

bool tryMatch3SlotAssignment(uint8_t BaseT, ArrayRef<PendingInst> Slice,
                             unsigned K, const unsigned (&Assign)[3],
                             bool AtGroupStart, bool ForceEndStopOnLast,
                             BundleMatch &Out) {
  const IA64::TemplateInfo &TI = IA64::getTemplateInfo(BaseT);
  assert(TI.Valid && TI.SlotUnits[1] != IA64::UnitL);

  // 1. Validate unit compatibility and slot-2 placement for every instruction.
  for (unsigned I = 0; I < K; ++I) {
    unsigned S = Assign[I];
    if (!IA64::unitFitsSlot(Slice[I].Unit, TI.SlotUnits[S]))
      return false;
    if (Slice[I].MustBeSlot2 && S != 2)
      return false;
  }

  // 2. Validate PlaceFirst constraints: must be at the very start of its
  // instruction group (Slot 0 when AtGroupStart, or immediately after a
  // mid-bundle stop with no intervening NOP).
  for (unsigned I = 0; I < K; ++I) {
    if (!Slice[I].MustBeFirst)
      continue;
    unsigned S = Assign[I];
    if (I == 0) {
      bool AtMidStart = (TI.MidStopSlot >= 0 &&
                         static_cast<int>(S) == TI.MidStopSlot + 1);
      if (!((S == 0 && AtGroupStart) || AtMidStart))
        return false;
    } else {
      if (TI.MidStopSlot < 0 || static_cast<int>(S) != TI.MidStopSlot + 1)
        return false;
    }
  }

  // 3. Validate stops between consecutive instructions inside the bundle.
  for (unsigned I = 0; I + 1 < K; ++I) {
    bool HasMidStopBetween =
        (TI.MidStopSlot >= static_cast<int>(Assign[I]) &&
         TI.MidStopSlot < static_cast<int>(Assign[I + 1]));
    bool NeedStopBetween =
        Slice[I].StopAfter || Slice[I].MustBeLast || Slice[I + 1].MustBeFirst;
    if (NeedStopBetween) {
      if (!HasMidStopBetween)
        return false;
      // For PlaceLast (e.g., ptc.g), require the stop immediately after its
      // slot so no NOP sits between the PlaceLast instruction and `;;`.
      if (Slice[I].MustBeLast &&
          TI.MidStopSlot != static_cast<int>(Assign[I]))
        return false;
    } else if (HasMidStopBetween) {
      // Avoid inserting gratuitous mid-bundle stops when no stop is requested.
      return false;
    }
  }

  // 4. Validate mid-stop before P[0] (reject if gratuitous when P[0] doesn't
  // need a leading stop; mid-stop before P[0] is only useful if P[0] is
  // MustBeFirst and !AtGroupStart, which step 2 already allowed).
  if (TI.MidStopSlot >= 0 && static_cast<int>(Assign[0]) > TI.MidStopSlot) {
    if (!Slice[0].MustBeFirst || AtGroupStart)
      return false;
  }

  // 5. Validate trailing stop behavior for P[K-1].
  const PendingInst &Last = Slice[K - 1];
  unsigned LastSlot = Assign[K - 1];
  bool HasMidStopAfterLast = (TI.MidStopSlot >= static_cast<int>(LastSlot));
  bool NeedStopAfterLast = Last.StopAfter || Last.MustBeLast ||
                           (Slice.size() > K && Slice[K].MustBeFirst) ||
                           (ForceEndStopOnLast && Slice.size() == K);

  if (HasMidStopAfterLast && !NeedStopAfterLast)
    return false;

  if (Last.MustBeLast) {
    // Require `;;` immediately after a PlaceLast instruction: either it is in
    // Slot 2 with EndStop, or its slot has an immediate mid-bundle stop
    // (e.g., M-unit ptc.g in Slot 0 of 0x0A/0x0B `.m;mi`).
    bool ImmediateMid = (TI.MidStopSlot == static_cast<int>(LastSlot));
    if (LastSlot != 2 && !ImmediateMid)
      return false;
  }

  bool EndStop = false;
  if (NeedStopAfterLast) {
    bool NextNeedsGroupStart = (Slice.size() > K && Slice[K].MustBeFirst);
    if (!HasMidStopAfterLast || NextNeedsGroupStart ||
        (ForceEndStopOnLast && Slice.size() == K))
      EndStop = true;
  }

  Out.Template = static_cast<uint8_t>(BaseT | (EndStop ? 1U : 0U));
  Out.Count = K;
  for (unsigned I = 0; I < K; ++I)
    Out.Slots[I] = Assign[I];
  // A bundle only leaves the stream at a clean group start (with no trailing
  // NOPs after a mid-bundle stop) when bit 0 (EndStop) is set.
  Out.EndsGroup = EndStop;
  return true;
}

BundleMatch selectBundleTemplate(ArrayRef<PendingInst> Slice, bool AtGroupStart,
                                 bool ForceEndStopOnLast) {
  assert(!Slice.empty() && "Cannot bundle empty slice");
  BundleMatch Match;

  unsigned MaxK = std::min<unsigned>(3U, static_cast<unsigned>(Slice.size()));
  for (unsigned K = MaxK; K >= 1; --K) {
    for (uint8_t BaseT : PreferredBaseTemplates) {
      if (BaseT == 0x04) {
        if (K <= 2 &&
            tryMatchMLX(Slice, K, AtGroupStart, ForceEndStopOnLast, Match))
          return Match;
        continue;
      }

      if (K == 3) {
        unsigned Assign[3] = {0, 1, 2};
        if (tryMatch3SlotAssignment(BaseT, Slice, 3, Assign, AtGroupStart,
                                    ForceEndStopOnLast, Match))
          return Match;
      } else if (K == 2) {
        // For PlaceLast / PlaceSlot2 on P[1], prefer placing P[1] in Slot 2.
        static constexpr unsigned Pairs[3][3] = {
            {0, 1, 0},
            {0, 2, 0},
            {1, 2, 0},
        };
        for (const auto &P : Pairs) {
          if (tryMatch3SlotAssignment(BaseT, Slice, 2, P, AtGroupStart,
                                      ForceEndStopOnLast, Match))
            return Match;
        }
      } else {
        // K == 1: prefer Slot 0 for normal M/A ops, Slot 2 for B/PlaceSlot2/
        // PlaceLast, and natural slot otherwise.
        static constexpr unsigned SlotsNormal[3][3] = {
            {0, 0, 0}, {1, 0, 0}, {2, 0, 0}};
        static constexpr unsigned SlotsEndFirst[3][3] = {
            {2, 0, 0}, {0, 0, 0}, {1, 0, 0}};
        const auto &Order =
            (Slice[0].MustBeSlot2 ||
             (Slice[0].MustBeLast && Slice[0].Unit == IA64::UnitB))
                ? SlotsEndFirst
                : SlotsNormal;
        for (const auto &S : Order) {
          if (tryMatch3SlotAssignment(BaseT, Slice, 1, S, AtGroupStart,
                                      ForceEndStopOnLast, Match))
            return Match;
        }
      }
    }
  }

  llvm_unreachable("Every valid IA-64 instruction must match a bundle template");
}

void forceStopOnLastBundle(MachineInstr *LastBundleHeader, bool &AtGroupStart,
                           bool &Changed) {
  if (LastBundleHeader && !AtGroupStart) {
    int64_t T = LastBundleHeader->getOperand(0).getImm();
    if ((T & 1) == 0) {
      LastBundleHeader->getOperand(0).setImm(T | 1);
      Changed = true;
    }
  }
  AtGroupStart = true;
}

void emitPackedRun(MachineFunction &MF, MachineBasicBlock &MBB,
                   const IA64InstrInfo *TII,
                   SmallVectorImpl<PendingInst> &Pending,
                   bool &AtGroupStart, MachineInstr *&LastBundleHeader,
                   bool ForceEndStop) {
  if (Pending.empty())
    return;

  if (ForceEndStop)
    Pending.back().StopAfter = true;

  unsigned Pos = 0;
  const unsigned N = static_cast<unsigned>(Pending.size());

  while (Pos < N) {
    ArrayRef<PendingInst> Slice(Pending.data() + Pos, N - Pos);
    BundleMatch M =
        selectBundleTemplate(Slice, AtGroupStart, ForceEndStop);
    const IA64::TemplateInfo &TI = IA64::getTemplateInfo(M.Template);
    const bool IsMLX = (TI.SlotUnits[1] == IA64::UnitL);
    const unsigned NumSlots = IsMLX ? 2U : 3U;

    MachineInstr *SlotMIs[3] = {nullptr, nullptr, nullptr};
    for (unsigned I = 0; I < M.Count; ++I)
      SlotMIs[M.Slots[I]] = Slice[I].MI;

    // Insert canonical NOPs in exact slot positions around the real MIs so all
    // NumSlots instructions form a contiguous range in MBB.
    MachineBasicBlock::instr_iterator AfterLast =
        std::next(Slice[M.Count - 1].MI->getIterator());

    MachineInstr *FinalSlots[3] = {nullptr, nullptr, nullptr};
    for (unsigned S = 0; S < NumSlots; ++S) {
      if (SlotMIs[S]) {
        FinalSlots[S] = SlotMIs[S];
        continue;
      }

      // Insert NOP immediately before the next real MI in this bundle, or at
      // AfterLast if no real MI follows in this bundle.
      MachineBasicBlock::instr_iterator InsertPt = AfterLast;
      for (unsigned NextS = S + 1; NextS < NumSlots; ++NextS) {
        if (SlotMIs[NextS]) {
          InsertPt = SlotMIs[NextS]->getIterator();
          break;
        }
      }

      IA64::UnitKind SlotUnit =
          (IsMLX && S == 1) ? IA64::UnitX : TI.SlotUnits[S];
      unsigned NopOpc = getNopOpcodeForUnit(SlotUnit);
      MachineInstr *NopMI =
          BuildMI(MBB, InsertPt, DebugLoc(), TII->get(NopOpc))
              .addImm(0)
              .addReg(IA64::P0);
      FinalSlots[S] = NopMI;
    }

    MachineBasicBlock::instr_iterator BundleFirst =
        FinalSlots[0]->getIterator();
    MachineBasicBlock::instr_iterator BundleLast =
        std::next(FinalSlots[NumSlots - 1]->getIterator());

    finalizeBundle(MBB, BundleFirst, BundleLast);

    // finalizeBundle prepends TargetOpcode::BUNDLE before BundleFirst with
    // only implicit register operands (post-RA, no tied operands). Adding an
    // explicit immediate operand places the 5-bit template at Operand 0.
    MachineBasicBlock::instr_iterator HeaderIt = std::prev(BundleFirst);
    assert(HeaderIt->isBundle() && "Expected TargetOpcode::BUNDLE header");
    HeaderIt->addOperand(MF, MachineOperand::CreateImm(M.Template));
    assert(HeaderIt->getOperand(0).isImm() &&
           HeaderIt->getOperand(0).getImm() == M.Template &&
           "5-bit template must reside at Operand 0 of TargetOpcode::BUNDLE");

    LastBundleHeader = &*HeaderIt;
    AtGroupStart = M.EndsGroup;
    Pos += M.Count;
  }

  Pending.clear();
}

} // end anonymous namespace

static bool runIA64BundlerPass(MachineFunction &MF) {
  const IA64Subtarget &STI = MF.getSubtarget<IA64Subtarget>();
  const IA64InstrInfo *TII = STI.getInstrInfo();
  bool Changed = false;

  for (MachineBasicBlock &MBB : MF) {
    SmallVector<PendingInst, 16> Pending;
    bool AtGroupStart = true;
    bool PrevWasFrameSetup = false;
    MachineInstr *LastBundleHeader = nullptr;

    for (auto It = MBB.begin(), End = MBB.end(); It != End;) {
      MachineInstr &MI = *It++;

      if (MI.getOpcode() == IA64::STOP) {
        if (!Pending.empty())
          Pending.back().StopAfter = true;
        else
          forceStopOnLastBundle(LastBundleHeader, AtGroupStart, Changed);
        MI.eraseFromParent();
        Changed = true;
        continue;
      }

      if (isBundleBarrier(MI)) {
        bool NeedStopBeforeBarrier =
            MI.isInlineAsm() || MI.isEHLabel() || MI.isBundle();
        if (!Pending.empty()) {
          emitPackedRun(MF, MBB, TII, Pending, AtGroupStart, LastBundleHeader,
                        NeedStopBeforeBarrier);
          Changed = true;
        } else if (NeedStopBeforeBarrier) {
          forceStopOnLastBundle(LastBundleHeader, AtGroupStart, Changed);
        }
        if (MI.isInlineAsm() || MI.isBundle()) {
          LastBundleHeader = nullptr;
          AtGroupStart = true;
        }
        continue;
      }

      const uint64_t TS = MI.getDesc().TSFlags;
      IA64::UnitKind Unit = IA64::getUnitKind(TS);
      if (Unit == IA64::UnitNone || Unit == IA64::UnitL) {
        // Unexpected pseudo/non-slot instruction: flush before it and leave it
        // untouched so downstream verification reports it clearly.
        if (!Pending.empty()) {
          emitPackedRun(MF, MBB, TII, Pending, AtGroupStart, LastBundleHeader,
                        /*ForceEndStop=*/true);
          Changed = true;
        } else {
          forceStopOnLastBundle(LastBundleHeader, AtGroupStart, Changed);
        }
        LastBundleHeader = nullptr;
        AtGroupStart = true;
        continue;
      }

      // Never mix prologue FrameSetup instructions with body instructions in
      // the same 128-bit bundle so SCRA `.prologue` / `.body` boundaries align
      // exactly to bundle boundaries without needing extra stop bits.
      const bool CurIsFrameSetup = MI.getFlag(MachineInstr::FrameSetup);
      if (!Pending.empty() && PrevWasFrameSetup && !CurIsFrameSetup) {
        emitPackedRun(MF, MBB, TII, Pending, AtGroupStart, LastBundleHeader,
                      /*ForceEndStop=*/false);
        Changed = true;
      }
      PrevWasFrameSetup = CurIsFrameSetup;

      PendingInst PI;
      PI.MI = &MI;
      PI.Unit = Unit;
      PI.TSFlags = TS;
      PI.MustBeFirst = IA64::isPlaceFirst(TS);
      PI.MustBeLast =
          IA64::isPlaceLast(TS) || (TS & IA64::TSFlagsPlaceStopAfter) != 0;
      PI.MustBeSlot2 = IA64::isPlaceSlot2(TS);
      PI.StopAfter = PI.MustBeLast || MI.isBranch() || MI.isCall() ||
                     MI.isReturn();

      if (PI.MustBeFirst || (TS & IA64::TSFlagsPlaceStopBefore) != 0) {
        if (!Pending.empty())
          Pending.back().StopAfter = true;
        else
          forceStopOnLastBundle(LastBundleHeader, AtGroupStart, Changed);
      }

      Pending.push_back(PI);
    }

    if (!Pending.empty()) {
      // Always close the final bundle of every MBB with a stop bit.
      emitPackedRun(MF, MBB, TII, Pending, AtGroupStart, LastBundleHeader,
                    /*ForceEndStop=*/true);
      Changed = true;
    } else {
      forceStopOnLastBundle(LastBundleHeader, AtGroupStart, Changed);
    }
  }

  return Changed;
}

namespace {

class IA64BundlerLegacy : public MachineFunctionPass {
public:
  static char ID;

  IA64BundlerLegacy() : MachineFunctionPass(ID) {
    initializeIA64BundlerLegacyPass(*PassRegistry::getPassRegistry());
  }

  StringRef getPassName() const override {
    return "IA-64 128-bit bundle packetizer pass";
  }

  MachineFunctionProperties getRequiredProperties() const override {
    return MachineFunctionProperties().setNoVRegs();
  }

  bool runOnMachineFunction(MachineFunction &MF) override {
    return runIA64BundlerPass(MF);
  }
};

} // end anonymous namespace

char IA64BundlerLegacy::ID = 0;

INITIALIZE_PASS(IA64BundlerLegacy, "ia64-bundler",
                "IA-64 128-bit bundle packetizer pass", false, false)

FunctionPass *llvm::createIA64BundlerPass() {
  return new IA64BundlerLegacy();
}

PreservedAnalyses
IA64BundlerPass::run(MachineFunction &MF,
                     MachineFunctionAnalysisManager &MFAM) {
  MFPropsModifier _(*this, MF);
  if (!runIA64BundlerPass(MF))
    return PreservedAnalyses::all();
  auto PA = getMachineFunctionPassPreservedAnalyses();
  PA.preserveSet<CFGAnalyses>();
  return PA;
}
