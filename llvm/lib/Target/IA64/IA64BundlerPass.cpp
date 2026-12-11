//===-- IA64BundlerPass.cpp - IA-64 128-Bit Bundle Packetizer Pass --------===//
//
// Part of the LLVM Project, under the Apache License v2.0 with LLVM Exceptions.
// See https://llvm.org/LICENSE.txt for license information.
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
//
//===----------------------------------------------------------------------===//
//
// Post-stop-bit pre-emit EPIC VLIW packetizer pass that packs stop-delimited
// IA-64 instruction sequences into legal 128-bit TargetOpcode::BUNDLE packets
// using all 24 valid 5-bit bundle templates (including MLX 2-slot bundles and
// M;;MI / MI;;I intra-bundle stop templates):
//   - DV-safe intra-group reordering to align M/A/F/I/X/B units with canonical
//     bundle slot orders and slash NOP density
//   - Aggressive exploitation of intra-bundle stop templates (0x02/0x03 MI;;I
//     and 0x0A/0x0B M;;MI) across adjacent stop groups
//   - Microarchitecture-aware multi-bundle dispersal optimization tracking
//     per-cycle functional unit usage for Itanium 1 (Merced: 2-bundle, 2M+2I),
//     Itanium 2 / Montecito / Tukwila (2-bundle, 4M+2I+2F+3B with dynamic A->M
//     steering), and Itanium 9500 (Poulson: 4-bundle 12-wide, 2M+2I+2A+2F+3B)
//   - Strict preservation of SCRA unwind prologue/epilogue boundaries, inline
//     asm, CFI, debug, and EH label barriers
//
// Supports both Legacy Pass Manager and LLVM 24 New Pass Manager (NPM).
//
//===----------------------------------------------------------------------===//

#include "IA64.h"
#include "IA64InstrInfo.h"
#include "IA64RegisterInfo.h"
#include "IA64Subtarget.h"
#include "MCTargetDesc/IA64BaseInfo.h"
#include "llvm/ADT/ArrayRef.h"
#include "llvm/ADT/DenseMap.h"
#include "llvm/ADT/SmallPtrSet.h"
#include "llvm/ADT/SmallSet.h"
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
#include <limits>
#include <utility>

#define DEBUG_TYPE "ia64-bundler"

using namespace llvm;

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

#define GET_IA64DispersalTable_DECL
#define GET_IA64DispersalTable_IMPL
#include "IA64GenSearchableTables.inc"

} // namespace llvm::IA64

namespace {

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
  bool FourthBundleBranchOnly = false;
  bool AvoidEvenMII = false;
};

DispersalLimits getDispersalLimits(const IA64Subtarget &STI) {
  IA64::MicroArchID ArchID = IA64::ArchItanium2;
  if (STI.isPoulson()) {
    ArchID = IA64::ArchPoulson;
  } else if (STI.isItanium1()) {
    ArchID = IA64::ArchItanium1;
  } else {
    StringRef CPU = STI.getCPU();
    if (CPU == "montecito" || CPU == "montvale" || CPU == "itanium2-9000" ||
        CPU == "itanium2-9100")
      ArchID = IA64::ArchMontecito;
    else if (CPU == "tukwila" || CPU == "itanium-9300")
      ArchID = IA64::ArchTukwila;
  }

  const IA64::DispersalTableEntry *Entry = IA64::lookupDispersalLimits(ArchID);
  assert(Entry && "Missing IA64DispersalTable entry for MicroArchID");

  DispersalLimits L;
  L.MaxBundlesPerCycle = Entry->MaxBundlesPerCycle;
  L.MaxM = Entry->MaxM;
  L.MaxTrueM = Entry->MaxTrueM;
  L.MaxMLoad = Entry->MaxMLoad;
  L.MaxMStore = Entry->MaxMStore;
  L.MaxI = Entry->MaxI;
  L.MaxTrueI = Entry->MaxTrueI;
  L.MaxALU = Entry->MaxALU;
  L.MaxF = Entry->MaxF;
  L.MaxB = Entry->MaxB;
  L.DynamicAToM = Entry->DynamicAToM;
  L.PreferMMALUInI = Entry->PreferMMALUInI;
  L.FourthBundleBranchOnly = Entry->FourthBundleBranchOnly;
  L.AvoidEvenMII = Entry->AvoidEvenMII;
  return L;
}

struct DispersalState {
  unsigned BundlesInCycle = 0;
  unsigned TemplateM = 0;
  unsigned TemplateI = 0;
  unsigned TrueM = 0;
  unsigned IntLoad = 0;
  unsigned Store = 0;
  unsigned TrueI = 0;
  unsigned UsedMMALU = 0;
  unsigned TotalALU = 0;
  unsigned SteerableAInI = 0;
  unsigned UsedF = 0;
  unsigned UsedB = 0;

  void reset() { *this = DispersalState{}; }
};

struct PendingInst {
  MachineInstr *MI = nullptr;
  IA64::UnitKind Unit = IA64::UnitNone;
  uint64_t TSFlags = 0;
  bool StopAfter = false;
  bool MustBeFirst = false;
  bool MustBeLast = false;
  bool MustBeSlot2 = false;
  bool IsIntLoad = false;
  bool IsStore = false;
  bool IsA9MMALU = false;
  bool IsRealBranch = false;
};

struct BundleMatch {
  uint8_t Template = 0x09;
  unsigned Count = 0;
  unsigned Slots[3] = {0, 0, 0};
  bool EndsGroup = true;
};

// All 12 valid even base templates (bit 0 = EndStop).
constexpr uint8_t AllBaseTemplates[] = {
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

bool isHardBundleBarrier(const MachineInstr &MI) {
  return MI.isInlineAsm() || MI.isEHLabel() || MI.isPosition() || MI.isBundle();
}

bool isTransparentMeta(const MachineInstr &MI) {
  return !isHardBundleBarrier(MI) &&
         (MI.isDebugInstr() || MI.isImplicitDef() || MI.isKill() ||
          MI.isCFIInstruction() || MI.isMetaInstruction() || MI.isTransient());
}

bool isConstantHardwiredReg(MCRegister Reg) {
  return Reg == IA64::R0 || Reg == IA64::F0 || Reg == IA64::F1 ||
         Reg == IA64::P0;
}

struct PendingMeta {
  MachineInstr *MI = nullptr;
  MachineInstr *AnchorMI = nullptr;
  MachineInstr *NextMI = nullptr;
};

struct EmittedBundle {
  MachineInstr *Header = nullptr;
  bool HasTerminator = false;
};

/// Finalize a 128-bit IA-64 bundle while preserving EPIC group-level liveness:
///  - Within a single instruction group (no intervening mid-bundle stop), an
///    earlier predicated def of R followed by a sibling predicated use of R
///    reads the pre-bundle EXTERNAL value of R (never the earlier slot's def).
///    Strip `<kill>` on that use before `finalizeBundle` (so the earlier def is
///    not falsely marked `dead`), clear the spurious `InternalRead` flag after
///    `finalizeBundle`, and ensure R is recorded as an external use on the
///    `TargetOpcode::BUNDLE` header.
///  - Across a mid-bundle stop (`.m;mi` / `.mi;i`), preserve `<kill>` so a
///    genuinely consumed internal def is accurately marked `dead` on the header.
///  - Ensure no header def is marked `dead` when a sibling def in the same
///    final group (or an unkilled pre-stop def) remains live.
MachineInstr *finalizeIA64Bundle(MachineFunction &MF, MachineBasicBlock &MBB,
                                 MachineBasicBlock::instr_iterator First,
                                 MachineBasicBlock::instr_iterator Last,
                                 uint8_t Template,
                                 const TargetRegisterInfo *TRI) {
  const IA64::TemplateInfo &TI = IA64::getTemplateInfo(Template);
  const int MidStopSlot = TI.MidStopSlot;

  // Group boundary helper: slot index 0..MidStopSlot is group 0; > MidStopSlot
  // is group 1 (when MidStopSlot >= 0).
  auto groupOfSlot = [MidStopSlot](int SlotIdx) -> unsigned {
    return (MidStopSlot >= 0 && SlotIdx > MidStopSlot) ? 1U : 0U;
  };

  auto extractInstQP = [](const MachineInstr &MI) -> MCRegister {
    if (!IA64::isPredicated(MI.getDesc().TSFlags))
      return IA64::P0;
    int PIdx = MI.findFirstPredOperandIdx();
    if (PIdx != -1 && MI.getOperand(PIdx).isReg() &&
        MI.getOperand(PIdx).getReg().isPhysical())
      return MI.getOperand(PIdx).getReg().asMCReg();
    return IA64::P0;
  };

  // Track (DefReg, DefQP) in the current instruction group so we distinguish:
  //  - Mutually-exclusive predicated def-then-use (`(p6) def R ; (p7) use R`)
  //    in the same instruction group: strip `<kill>` on the later use before
  //    `finalizeBundle` so it does not falsely mark the sibling def `dead`,
  //    while leaving LLVM's `InternalRead` classification intact for LLVM's
  //    linear (non-predicate-aware) MachineVerifier.
  //  - Cross-mid-bundle-stop def-then-use (`.m;mi` / `.mi;i`): preserve
  //    `<kill>` so a genuinely consumed internal def is accurately marked
  //    `dead` on the `BUNDLE` header.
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
      if (isConstantHardwiredReg(UReg))
        continue;

      if (!MO.isKill())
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
        // Clear kill if another sub-instruction in the SAME instruction group
        // also reads UReg.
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

  // Ensure no header def is marked dead when a live inner def survives past
  // the bundle (either defined in the post-stop group, or defined in the
  // pre-stop group without being killed in the post-stop group).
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
  return &*HeaderIt;
}

bool isFPLoadInstr(const MachineInstr &MI) {
  if (!MI.mayLoad() || MI.getNumOperands() == 0)
    return false;
  const MachineOperand &Op0 = MI.getOperand(0);
  return Op0.isReg() && Op0.isDef() && IA64::FRRegClass.contains(Op0.getReg());
}

bool isEpilogueSpRestore(const MachineInstr &MI) {
  if (!MI.getFlag(MachineInstr::FrameDestroy))
    return false;
  unsigned Opc = MI.getOpcode();
  if (Opc != IA64::ADDS && Opc != IA64::ADD)
    return false;
  return MI.getNumOperands() >= 1 && MI.getOperand(0).isReg() &&
         MI.getOperand(0).isDef() && MI.getOperand(0).getReg() == IA64::R12;
}

unsigned getUnitSortPriority(const PendingInst &P,
                             const DispersalLimits &Limits) {
  switch (P.Unit) {
  case IA64::UnitM:
    return 0;
  case IA64::UnitA:
    // On Poulson (9500 SDM Table 2-33), A9 MM-ALU instructions cannot execute
    // on M-ports and perform best when placed in I-slots.
    return (Limits.PreferMMALUInI && P.IsA9MMALU) ? 3 : 1;
  case IA64::UnitF:
    return 2;
  case IA64::UnitI:
    return 3;
  case IA64::UnitX:
    return 4;
  case IA64::UnitB:
    return 5;
  default:
    return 6;
  }
}

bool canSwapInGroup(const PendingInst &X, const PendingInst &Y,
                    const TargetRegisterInfo *TRI) {
  const MachineInstr &MX = *X.MI;
  const MachineInstr &MY = *Y.MI;

  // Never reorder instructions with placement constraints, unwind flags,
  // control flow, traps, or unmodeled side effects.
  auto isPinned = [](const PendingInst &P, const MachineInstr &MI) {
    return P.MustBeFirst || P.MustBeLast || P.MustBeSlot2 ||
           MI.getFlag(MachineInstr::FrameSetup) ||
           MI.getFlag(MachineInstr::FrameDestroy) || MI.isCall() ||
           MI.isBranch() || MI.isReturn() || MI.isTerminator() ||
           MI.getDesc().isTrap() ||
           MI.hasUnmodeledSideEffects();
  };
  if (isPinned(X, MX) || isPinned(Y, MY))
    return false;

  // Preserve exact program order between any two memory operations.
  if (MX.mayLoadOrStore() && MY.mayLoadOrStore())
    return false;

  // Reject any RegMask operand on either instruction before pairwise checks.
  for (const MachineOperand &MOX : MX.operands())
    if (MOX.isRegMask())
      return false;
  for (const MachineOperand &MOY : MY.operands())
    if (MOY.isRegMask())
      return false;

  // Reject any RAW, WAR, or WAW register overlap (skipping hardwired constant
  // registers r0, f0, f1, p0 which have no mutable architectural state).
  for (const MachineOperand &MOX : MX.operands()) {
    if (!MOX.isReg() || !MOX.getReg().isPhysical())
      continue;
    MCRegister RX = MOX.getReg().asMCReg();
    if (isConstantHardwiredReg(RX))
      continue;

    for (const MachineOperand &MOY : MY.operands()) {
      if (!MOY.isReg() || !MOY.getReg().isPhysical())
        continue;
      MCRegister RY = MOY.getReg().asMCReg();
      if (isConstantHardwiredReg(RY))
        continue;

      if ((MOX.isDef() || MOY.isDef()) && TRI->regsOverlap(RX, RY))
        return false;
    }
  }

  return true;
}

void fixKillFlagsAfterSwap(MachineInstr &EarlierNew, MachineInstr &LaterNew,
                           const TargetRegisterInfo *TRI) {
  // EarlierNew was formerly after LaterNew; if EarlierNew killed a register
  // that LaterNew also reads, transfer/clear the kill flag so MachineVerifier
  // stays consistent. Skip <undef> operands so we never attach kill to undef.
  for (MachineOperand &MOE : EarlierNew.operands()) {
    if (!MOE.isReg() || !MOE.isUse() || MOE.isUndef() || !MOE.isKill() ||
        !MOE.getReg().isPhysical())
      continue;
    MCRegister RE = MOE.getReg().asMCReg();
    for (MachineOperand &MOL : LaterNew.operands()) {
      if (!MOL.isReg() || !MOL.isUse() || MOL.isUndef() ||
          !MOL.getReg().isPhysical())
        continue;
      MCRegister RL = MOL.getReg().asMCReg();
      if (TRI->regsOverlap(RE, RL)) {
        MOE.setIsKill(false);
        if (RE == RL)
          MOL.setIsKill(true);
        break;
      }
    }
  }
}

// Reorder independent instructions within each stop group so M/A/F/I/X/B units
// match legal IA-64 bundle slot orderings (e.g. [I, M] -> [M, I], [I, F, M] ->
// [M, F, I]), minimizing NOPs and bundle count without introducing any DV.
void optimizeStopGroups(MachineBasicBlock &MBB,
                        SmallVectorImpl<PendingInst> &Pending,
                        const TargetRegisterInfo *TRI,
                        const DispersalLimits &Limits) {
  const unsigned N = static_cast<unsigned>(Pending.size());
  unsigned GStart = 0;

  while (GStart < N) {
    unsigned GEnd = GStart + 1;
    while (GEnd < N && !Pending[GEnd - 1].StopAfter &&
           !Pending[GEnd - 1].MustBeLast && !Pending[GEnd].MustBeFirst) {
      ++GEnd;
    }

    if (GEnd - GStart >= 2) {
      const bool GroupHadStop = Pending[GEnd - 1].StopAfter;
      Pending[GEnd - 1].StopAfter = false;

      // Stable adjacent-swap insertion sort toward canonical slot priority.
      for (unsigned I = GStart + 1; I < GEnd; ++I) {
        unsigned J = I;
        while (J > GStart) {
          unsigned PPrev = getUnitSortPriority(Pending[J - 1], Limits);
          unsigned PCur = getUnitSortPriority(Pending[J], Limits);
          if (PCur >= PPrev)
            break;
          if (!canSwapInGroup(Pending[J - 1], Pending[J], TRI))
            break;

          MachineInstr *PrevMI = Pending[J - 1].MI;
          MachineInstr *CurMI = Pending[J].MI;
          MBB.splice(PrevMI->getIterator(), &MBB, CurMI->getIterator());
          fixKillFlagsAfterSwap(*CurMI, *PrevMI, TRI);
          std::swap(Pending[J - 1], Pending[J]);
          --J;
        }
      }

      Pending[GEnd - 1].StopAfter = GroupHadStop;
    }

    GStart = GEnd;
  }
}

// Compute resource usage of a range of slots [SlotBegin, SlotEnd) in a bundle.
void addSlotsToDispersal(DispersalState &S, uint8_t Template,
                         ArrayRef<PendingInst> Slice, const BundleMatch &M,
                         unsigned SlotBegin, unsigned SlotEnd) {
  const IA64::TemplateInfo &TI = IA64::getTemplateInfo(Template);
  const bool IsMLX = (TI.SlotUnits[1] == IA64::UnitL);

  if (IsMLX) {
    // MLX: Slot 0 = M-unit (or NOP), Slot 1+2 = X-unit (movl on I-port, brl on B).
    if (SlotBegin == 0) {
      ++S.TemplateM;
      for (unsigned I = 0; I < M.Count; ++I) {
        if (M.Slots[I] == 0) {
          const PendingInst &P = Slice[I];
          if (P.Unit == IA64::UnitM) {
            ++S.TrueM;
            if (P.IsIntLoad)
              ++S.IntLoad;
            if (P.IsStore)
              ++S.Store;
          }
          if (P.Unit == IA64::UnitM || P.Unit == IA64::UnitA)
            ++S.TotalALU;
          if (P.IsA9MMALU)
            ++S.UsedMMALU;
        } else if (M.Slots[I] == 1) {
          const PendingInst &P = Slice[I];
          if (P.IsRealBranch) {
            ++S.UsedB;
          } else {
            ++S.TemplateI;
            ++S.TrueI;
            ++S.TotalALU;
          }
        }
      }
    }
    return;
  }

  for (unsigned Slot = SlotBegin; Slot < SlotEnd; ++Slot) {
    IA64::UnitKind SU = TI.SlotUnits[Slot];
    const PendingInst *Assigned = nullptr;
    for (unsigned I = 0; I < M.Count; ++I) {
      if (M.Slots[I] == Slot) {
        Assigned = &Slice[I];
        break;
      }
    }

    switch (SU) {
    case IA64::UnitM:
      ++S.TemplateM;
      if (Assigned) {
        if (Assigned->Unit == IA64::UnitM) {
          ++S.TrueM;
          if (Assigned->IsIntLoad)
            ++S.IntLoad;
          if (Assigned->IsStore)
            ++S.Store;
        }
        if (Assigned->IsA9MMALU)
          ++S.UsedMMALU;
        ++S.TotalALU;
      }
      break;
    case IA64::UnitI:
      ++S.TemplateI;
      if (Assigned) {
        if (Assigned->Unit == IA64::UnitI)
          ++S.TrueI;
        else if (Assigned->Unit == IA64::UnitA)
          ++S.SteerableAInI;
        if (Assigned->IsA9MMALU)
          ++S.UsedMMALU;
        ++S.TotalALU;
      }
      break;
    case IA64::UnitF:
      if (Assigned)
        ++S.UsedF;
      break;
    case IA64::UnitB:
      if (Assigned)
        ++S.UsedB;
      break;
    default:
      break;
    }
  }
}

bool fitsInCycle(const DispersalState &S, const DispersalLimits &Limits,
                 bool IsFourthBundle, bool HasNonBranchInBundle) {
  if (S.BundlesInCycle > Limits.MaxBundlesPerCycle)
    return false;
  if (Limits.FourthBundleBranchOnly && IsFourthBundle && HasNonBranchInBundle)
    return false;
  if (S.TrueM > Limits.MaxTrueM || S.IntLoad > Limits.MaxMLoad ||
      S.Store > Limits.MaxMStore)
    return false;
  if (S.TrueI > Limits.MaxTrueI)
    return false;
  if (S.TotalALU > Limits.MaxALU)
    return false;
  if (S.UsedF > Limits.MaxF || S.UsedB > Limits.MaxB)
    return false;

  if (!Limits.DynamicAToM) {
    if (S.TemplateM > Limits.MaxM || S.TemplateI > Limits.MaxI)
      return false;
  } else {
    // Itanium 2 & Poulson: A-unit instructions in I-slots can dynamically
    // steer to available M/A ports, so TemplateI may exceed MaxI only up to
    // SteerableAInI (as long as total M+I template slots fit or on Poulson
    // total ALU ops <= MaxALU).
    if (Limits.PreferMMALUInI) {
      // Poulson (9500 SDM Table 2-3): A9/A10 MM-ALU instructions cannot issue
      // to M0/M1 and share the 4 I+A ports (I0, I1, A0, A1) with TrueI ops.
      if (S.TrueI + S.UsedMMALU > 4)
        return false;
    } else {
      if (S.TemplateM > Limits.MaxM)
        return false;
      if (S.TemplateI > Limits.MaxI) {
        unsigned ExcessI = S.TemplateI - Limits.MaxI;
        unsigned FreeM = (Limits.MaxM > S.TemplateM)
                             ? (Limits.MaxM - S.TemplateM)
                             : 0;
        if (ExcessI > S.SteerableAInI || ExcessI > FreeM)
          return false;
      }
    }
  }

  return true;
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
      // Never insert gratuitous mid-bundle stops when no stop is requested.
      return false;
    }
  }

  // 4. Validate mid-stop before P[0] (only allowed when P[0] is MustBeFirst
  // and !AtGroupStart, which step 2 already validated).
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
        (ForceEndStopOnLast && Slice.size() == K) ||
        (LastSlot < 2 && Last.MustBeLast))
      EndStop = true;
  }

  Out.Template = static_cast<uint8_t>(BaseT | (EndStop ? 1U : 0U));
  Out.Count = K;
  for (unsigned I = 0; I < K; ++I)
    Out.Slots[I] = Assign[I];
  Out.EndsGroup = EndStop;
  return true;
}

int scoreCandidate(const BundleMatch &M, ArrayRef<PendingInst> Slice,
                   const DispersalState &CurCycle,
                   const DispersalLimits &Limits) {
  const IA64::TemplateInfo &TI = IA64::getTemplateInfo(M.Template);
  const uint8_t BaseT = M.Template & 0xFE;
  const bool IsMLX = (TI.SlotUnits[1] == IA64::UnitL);

  int Score = 0;

  // 1. Evaluate multi-bundle dispersal fit in the current issue cycle.
  DispersalState NextCycle = CurCycle;
  ++NextCycle.BundlesInCycle;
  unsigned PreStopEnd =
      (TI.MidStopSlot >= 0) ? static_cast<unsigned>(TI.MidStopSlot + 1) : 3U;
  if (IsMLX)
    PreStopEnd = 2U;

  bool HasNonBranchInPreStop = false;
  unsigned RealBCount = 0;
  unsigned RealFCount = 0;
  for (unsigned I = 0; I < M.Count; ++I) {
    if (Slice[I].IsRealBranch)
      ++RealBCount;
    else if (M.Slots[I] < PreStopEnd)
      HasNonBranchInPreStop = true;
    if (Slice[I].Unit == IA64::UnitF)
      ++RealFCount;
  }

  addSlotsToDispersal(NextCycle, M.Template, Slice, M, 0, PreStopEnd);
  bool IsFourth = (CurCycle.BundlesInCycle == 3);
  if (fitsInCycle(NextCycle, Limits, IsFourth, HasNonBranchInPreStop))
    Score += 1000;
  else if (CurCycle.BundlesInCycle > 0)
    Score -= 1000;

  // 2. Avoid MBB / BBB templates unless multiple B-unit instructions need them,
  // and strongly penalize branch templates mid-group (hardware split-issue).
  unsigned TemplateBSlots = 0;
  unsigned TemplateFSlots = 0;
  if (!IsMLX) {
    for (unsigned S = 0; S < 3; ++S) {
      if (TI.SlotUnits[S] == IA64::UnitB)
        ++TemplateBSlots;
      else if (TI.SlotUnits[S] == IA64::UnitF)
        ++TemplateFSlots;
    }
  }

  if (TemplateBSlots > 0 && RealBCount == 0)
    Score -= 400;
  if (TemplateBSlots >= 2 && RealBCount < 2)
    Score -= 600;
  if (TemplateBSlots > 0 && !M.EndsGroup)
    Score -= 500; // Implicit stop after B-bundle causes split-issue.
  // Strongly penalize templates that inject a synthetic `nop.f 0` slot into
  // bundles containing no real F-unit instructions so MMI/MII/MMB/MIB are
  // strictly preferred over MMF/MFI/MFB for integer-only bundles (even under
  // I-port saturation, avoiding Itanium 2's F-unit NOP dispersal/stall anomaly).
  if (TemplateFSlots > 0 && RealFCount == 0)
    Score -= 2100;

  // 3. One-bundle lookahead within the same instruction group: preserve scarce
  // I-ports (on Itanium 2) or M-ports (on Itanium 1) for upcoming instructions.
  if (!M.EndsGroup && M.Count < Slice.size()) {
    unsigned UpcomingTrueI = 0;
    unsigned UpcomingTrueM = 0;
    unsigned LookaheadEnd =
        std::min<unsigned>(static_cast<unsigned>(Slice.size()), M.Count + 3);
    for (unsigned J = M.Count; J < LookaheadEnd; ++J) {
      if (Slice[J].MustBeFirst)
        break;
      if (Slice[J].Unit == IA64::UnitI)
        ++UpcomingTrueI;
      else if (Slice[J].Unit == IA64::UnitM)
        ++UpcomingTrueM;
      if (Slice[J].StopAfter || Slice[J].MustBeLast)
        break;
    }

    // Count only the slots that share Group G+1 with upcoming instructions
    // (for mid-stop bundles 0x0A/0x02, exclude pre-stop Group G slots).
    unsigned LookaheadStartSlot =
        (!IsMLX && TI.MidStopSlot >= 0)
            ? static_cast<unsigned>(TI.MidStopSlot + 1)
            : 0U;
    unsigned GroupMSlots = 0;
    unsigned GroupISlots = 0;
    if (IsMLX) {
      GroupMSlots = 1;
    } else {
      for (unsigned S = LookaheadStartSlot; S < 3; ++S) {
        if (TI.SlotUnits[S] == IA64::UnitM)
          ++GroupMSlots;
        else if (TI.SlotUnits[S] == IA64::UnitI)
          ++GroupISlots;
      }
    }

    if (UpcomingTrueI > 0 && Limits.MaxM > Limits.MaxI) {
      // Itanium 2 / Montecito / Tukwila: save scarce I-ports for upcoming I-ops.
      Score -= static_cast<int>(GroupISlots) * 60;
      Score += static_cast<int>(GroupMSlots) * 40;
    }
    if (UpcomingTrueM > 0 && !Limits.DynamicAToM) {
      // Itanium 1 (Merced, 2M+2I): save scarce M-ports for upcoming M-ops.
      Score -= static_cast<int>(GroupMSlots) * 60;
      Score += static_cast<int>(GroupISlots) * 40;
    }
  }

  // 4. Poulson (Itanium 9500 SDM Table 2-33): prefer placing A9 MM-ALU ops in
  // I-slots rather than M-slots.
  if (Limits.PreferMMALUInI && !IsMLX) {
    for (unsigned I = 0; I < M.Count; ++I) {
      if (Slice[I].IsA9MMALU && TI.SlotUnits[M.Slots[I]] == IA64::UnitI)
        Score += 80;
    }
  }

  // 5. Prefer clean group-ending stop when already stopping after Last.
  if (M.EndsGroup)
    Score += 40;

  // 6. Canonical template preference tie-breakers.
  switch (BaseT) {
  case 0x08: // .mmi (preferred default on Itanium 2: 2M + 1I)
    Score += Limits.DynamicAToM ? 60 : 45;
    break;
  case 0x00: // .mii (preferred on Merced when balancing M/I, or Poulson)
    Score += Limits.DynamicAToM ? 50 : 60;
    break;
  case 0x0C: // .mfi
    Score += 55;
    break;
  case 0x0E: // .mmf
    Score += 54;
    break;
  case 0x18: // .mmb (saves I-port on Itanium 2 when UsedI >= 1)
    Score += (Limits.DynamicAToM && CurCycle.TemplateI >= 1) ? 58 : 48;
    break;
  case 0x10: // .mib
    Score += 52;
    break;
  case 0x1C: // .mfb
    Score += 50;
    break;
  case 0x04: // .mlx
    Score += 45;
    break;
  case 0x0A: // .m;mi (intra-bundle stop)
    Score += 42;
    break;
  case 0x02: // .mi;i (intra-bundle stop)
    Score += 40;
    break;
  case 0x12: // .mbb
    Score += 20;
    break;
  case 0x16: // .bbb
    Score += 10;
    break;
  default:
    break;
  }

  // 7. For K < 3, prefer placing real instructions in lower slots (except B
  // instructions which naturally prefer Slot 2).
  if (!IsMLX) {
    for (unsigned I = 0; I < M.Count; ++I) {
      if (Slice[I].Unit == IA64::UnitB)
        Score += static_cast<int>(M.Slots[I]) * 4;
      else
        Score -= static_cast<int>(M.Slots[I]) * 2;
    }
  }

  return Score;
}

BundleMatch selectBundleTemplate(ArrayRef<PendingInst> Slice, bool AtGroupStart,
                                 bool ForceEndStopOnLast,
                                 const DispersalState &CurCycle,
                                 const DispersalLimits &Limits) {
  assert(!Slice.empty() && "Cannot bundle empty slice");

  unsigned MaxK = std::min<unsigned>(3U, static_cast<unsigned>(Slice.size()));
  for (unsigned K = MaxK; K >= 1; --K) {
    bool FoundAny = false;
    int BestScore = std::numeric_limits<int>::min();
    BundleMatch BestMatch;

    auto consider = [&](const BundleMatch &Cand) {
      int S = scoreCandidate(Cand, Slice, CurCycle, Limits);
      if (!FoundAny || S > BestScore) {
        FoundAny = true;
        BestScore = S;
        BestMatch = Cand;
      }
    };

    for (uint8_t BaseT : AllBaseTemplates) {
      // Poulson (Itanium 9500) even-address `.mi;i` erratum protection.
      if (BaseT == 0x02 && Limits.AvoidEvenMII)
        continue;
      BundleMatch Cand;
      if (BaseT == 0x04) {
        if (K <= 2 &&
            tryMatchMLX(Slice, K, AtGroupStart, ForceEndStopOnLast, Cand))
          consider(Cand);
        continue;
      }

      if (K == 3) {
        unsigned Assign[3] = {0, 1, 2};
        if (tryMatch3SlotAssignment(BaseT, Slice, 3, Assign, AtGroupStart,
                                    ForceEndStopOnLast, Cand))
          consider(Cand);
      } else if (K == 2) {
        static constexpr unsigned Pairs[3][3] = {
            {0, 1, 0},
            {0, 2, 0},
            {1, 2, 0},
        };
        for (const auto &P : Pairs) {
          if (tryMatch3SlotAssignment(BaseT, Slice, 2, P, AtGroupStart,
                                      ForceEndStopOnLast, Cand))
            consider(Cand);
        }
      } else {
        static constexpr unsigned Slots[3][3] = {
            {0, 0, 0}, {1, 0, 0}, {2, 0, 0}};
        for (const auto &S : Slots) {
          if (tryMatch3SlotAssignment(BaseT, Slice, 1, S, AtGroupStart,
                                      ForceEndStopOnLast, Cand))
            consider(Cand);
        }
      }
    }

    if (FoundAny)
      return BestMatch;
  }

  llvm_unreachable("Every valid IA-64 instruction must match a bundle template");
}

void updateDispersalAfterBundle(DispersalState &Cycle, const BundleMatch &M,
                                ArrayRef<PendingInst> Slice,
                                const DispersalLimits &Limits) {
  const IA64::TemplateInfo &TI = IA64::getTemplateInfo(M.Template);
  const bool IsMLX = (TI.SlotUnits[1] == IA64::UnitL);

  bool HasRealBranch = false;
  bool HasNonBranch = false;
  for (unsigned I = 0; I < M.Count; ++I) {
    if (Slice[I].IsRealBranch)
      HasRealBranch = true;
    else
      HasNonBranch = true;
  }

  // End-of-bundle stop or real branch terminates the current issue cycle.
  if (M.EndsGroup || HasRealBranch) {
    Cycle.reset();
    return;
  }

  // Mid-bundle stop without end-stop: Group G ended at MidStopSlot, and Group
  // G+1 begins at MidStopSlot + 1 inside this bundle.
  if (TI.MidStopSlot >= 0) {
    Cycle.reset();
    Cycle.BundlesInCycle = 1;
    addSlotsToDispersal(Cycle, M.Template, Slice, M,
                        static_cast<unsigned>(TI.MidStopSlot + 1), 3U);
    return;
  }

  // Continuation bundle within the same stop group: check whether it merged
  // into the current issue cycle or triggered hardware split-issue.
  DispersalState Trial = Cycle;
  ++Trial.BundlesInCycle;
  addSlotsToDispersal(Trial, M.Template, Slice, M, 0, IsMLX ? 2U : 3U);
  if (fitsInCycle(Trial, Limits, Cycle.BundlesInCycle == 3, HasNonBranch)) {
    Cycle = Trial;
    if (Cycle.BundlesInCycle >= Limits.MaxBundlesPerCycle)
      Cycle.reset();
  } else {
    // Hardware split-issued before this bundle, so this bundle starts a new cycle.
    Cycle.reset();
    Cycle.BundlesInCycle = 1;
    addSlotsToDispersal(Cycle, M.Template, Slice, M, 0, IsMLX ? 2U : 3U);
  }
}

void forceStopOnLastBundle(MachineInstr *LastBundleHeader, bool &AtGroupStart,
                           DispersalState &Cycle, bool &Changed) {
  if (LastBundleHeader && !AtGroupStart) {
    int64_t T = LastBundleHeader->getOperand(0).getImm();
    if ((T & 1) == 0) {
      LastBundleHeader->getOperand(0).setImm(T | 1);
      Changed = true;
    }
  }
  AtGroupStart = true;
  Cycle.reset();
}

void emitPackedRun(MachineFunction &MF, MachineBasicBlock &MBB,
                   const IA64InstrInfo *TII, const TargetRegisterInfo *TRI,
                   const DispersalLimits &Limits,
                   SmallVectorImpl<PendingInst> &Pending,
                   SmallVectorImpl<PendingMeta> &PendingMetas,
                   MachineBasicBlock::instr_iterator RunEnd, bool &AtGroupStart,
                   DispersalState &Cycle, MachineInstr *&LastBundleHeader,
                   bool ForceEndStop) {
  if (Pending.empty()) {
    PendingMetas.clear();
    return;
  }

  // Temporarily splice transparent meta instructions to RunEnd so all real MIs
  // in Pending are strictly contiguous during group reordering and bundling.
  for (const PendingMeta &PM : PendingMetas)
    MBB.splice(RunEnd, &MBB, PM.MI->getIterator());

  if (ForceEndStop)
    Pending.back().StopAfter = true;

  // Optimize unit ordering within each stop group before packetization.
  optimizeStopGroups(MBB, Pending, TRI, Limits);

  unsigned Pos = 0;
  const unsigned N = static_cast<unsigned>(Pending.size());
  SmallVector<EmittedBundle, 16> Bundles;
  DenseMap<const MachineInstr *, unsigned> MIToBundleIdx;
  MachineInstr *FirstTermB = nullptr;

  while (Pos < N) {
    ArrayRef<PendingInst> Slice(Pending.data() + Pos, N - Pos);
    BundleMatch M = selectBundleTemplate(Slice, AtGroupStart, ForceEndStop,
                                         Cycle, Limits);
    const IA64::TemplateInfo &TI = IA64::getTemplateInfo(M.Template);
    const bool IsMLX = (TI.SlotUnits[1] == IA64::UnitL);
    const unsigned NumSlots = IsMLX ? 2U : 3U;

    MachineInstr *SlotMIs[3] = {nullptr, nullptr, nullptr};
    bool BundleHasTerm = false;
    unsigned CurBundleIdx = static_cast<unsigned>(Bundles.size());
    for (unsigned I = 0; I < M.Count; ++I) {
      SlotMIs[M.Slots[I]] = Slice[I].MI;
      MIToBundleIdx[Slice[I].MI] = CurBundleIdx;
      if (Slice[I].MI->isTerminator())
        BundleHasTerm = true;
    }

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

    MachineInstr *Header =
        finalizeIA64Bundle(MF, MBB, BundleFirst, BundleLast, M.Template, TRI);

    if (BundleHasTerm && !FirstTermB)
      FirstTermB = Header;
    Bundles.push_back({Header, BundleHasTerm});

    LastBundleHeader = Header;
    AtGroupStart = M.EndsGroup;
    updateDispersalAfterBundle(Cycle, M, Slice, Limits);
    Pos += M.Count;
  }

  // Re-splice transparent meta instructions back around their anchor bundles
  // using exact MI->bundle tracking (robust across optimizeStopGroups swaps)
  // and forward-order-preserving NextBundleStart cursors (so metas after the
  // last bundle never reverse order).
  if (!PendingMetas.empty()) {
    unsigned FirstTermIdx = Bundles.size();
    SmallVector<MachineBasicBlock::instr_iterator, 16> NextBundleStart;
    NextBundleStart.reserve(Bundles.size() + 1);
    for (unsigned I = 0; I < Bundles.size(); ++I) {
      NextBundleStart.push_back(Bundles[I].Header->getIterator());
      if (Bundles[I].Header == FirstTermB)
        FirstTermIdx = I;
    }
    NextBundleStart.push_back(RunEnd);

    for (const PendingMeta &PM : PendingMetas) {
      MachineInstr *MetaMI = PM.MI;
      auto AnchorIt = MIToBundleIdx.find(PM.AnchorMI);
      unsigned BIdx =
          (AnchorIt != MIToBundleIdx.end()) ? AnchorIt->second : 0U;

      if (MetaMI->isImplicitDef() && MetaMI->getNumOperands() >= 1 &&
          MetaMI->getOperand(0).isReg() &&
          MetaMI->getOperand(0).getReg().isPhysical()) {
        MCRegister DefReg = MetaMI->getOperand(0).getReg().asMCReg();
        // If the immediately following real instruction's bundle reads DefReg,
        // place IMPLICIT_DEF right before that bundle (never hoisting across
        // unrelated earlier bundles that may read an incoming live-in value).
        if (PM.NextMI) {
          auto NextIt = MIToBundleIdx.find(PM.NextMI);
          if (NextIt != MIToBundleIdx.end()) {
            unsigned NextBIdx = NextIt->second;
            if (NextBIdx <= BIdx &&
                Bundles[NextBIdx].Header->readsRegister(DefReg, TRI)) {
              unsigned TargetIdx = std::min(NextBIdx, FirstTermIdx);
              MBB.splice(Bundles[TargetIdx].Header->getIterator(), &MBB,
                         MetaMI->getIterator());
              continue;
            }
          }
        }
        // If the anchor bundle already defines DefReg (without reading it for
        // NextMI), emitting IMPLICIT_DEF after it would clobber the live def.
        if (Bundles[BIdx].Header->definesRegister(DefReg, TRI)) {
          MetaMI->eraseFromParent();
          continue;
        }
        if (FirstTermB && BIdx >= FirstTermIdx) {
          MBB.splice(FirstTermB->getIterator(), &MBB, MetaMI->getIterator());
        } else {
          MBB.splice(NextBundleStart[BIdx + 1], &MBB, MetaMI->getIterator());
        }
        continue;
      }

      if (MetaMI->isDebugInstr() || MetaMI->isTerminator()) {
        MBB.splice(NextBundleStart[BIdx + 1], &MBB, MetaMI->getIterator());
        continue;
      }

      // KILL meta: erase if clamped across FirstTermB or if the anchor bundle
      // redefines any register referenced by KILL (e.g. across a mid-stop).
      if (MetaMI->isKill()) {
        bool RedefinedInBundle = false;
        for (const MachineOperand &MO : MetaMI->operands()) {
          if (MO.isReg() && MO.getReg().isPhysical() &&
              Bundles[BIdx].Header->definesRegister(MO.getReg(), TRI)) {
            RedefinedInBundle = true;
            break;
          }
        }
        if (RedefinedInBundle || (FirstTermB && BIdx >= FirstTermIdx)) {
          MetaMI->eraseFromParent();
          continue;
        }
      }

      // Non-debug, non-terminator meta (CFI_INSTRUCTION /
      // JUMP_TABLE_DEBUG_INFO / safe KILL): never place after FirstTermB.
      if (FirstTermB && BIdx >= FirstTermIdx) {
        MBB.splice(FirstTermB->getIterator(), &MBB, MetaMI->getIterator());
      } else {
        MBB.splice(NextBundleStart[BIdx + 1], &MBB, MetaMI->getIterator());
      }
    }
    PendingMetas.clear();
  }

  Pending.clear();
}

} // end anonymous namespace

static bool runIA64BundlerPass(MachineFunction &MF) {
  const IA64Subtarget &STI = MF.getSubtarget<IA64Subtarget>();
  const IA64InstrInfo *TII = STI.getInstrInfo();
  const TargetRegisterInfo *TRI = STI.getRegisterInfo();
  const DispersalLimits Limits = getDispersalLimits(STI);
  bool Changed = false;

  for (MachineBasicBlock &MBB : MF) {
    SmallVector<PendingInst, 16> Pending;
    SmallVector<PendingMeta, 8> PendingMetas;
    bool AtGroupStart = true;
    bool PrevWasFrameSetup = false;
    DispersalState Cycle;
    MachineInstr *LastBundleHeader = nullptr;

    for (auto It = MBB.begin(), End = MBB.end(); It != End;) {
      MachineInstr &MI = *It++;

      if (MI.getOpcode() == IA64::STOP || MI.getOpcode() == IA64::STOP_TERM) {
        if (!Pending.empty())
          Pending.back().StopAfter = true;
        else
          forceStopOnLastBundle(LastBundleHeader, AtGroupStart, Cycle, Changed);
        MI.eraseFromParent();
        Changed = true;
        continue;
      }

      if (isTransparentMeta(MI)) {
        if (!Pending.empty())
          PendingMetas.push_back({&MI, Pending.back().MI, nullptr});
        continue;
      }

      if (isHardBundleBarrier(MI)) {
        bool NeedStopBeforeBarrier =
            MI.isInlineAsm() || MI.isEHLabel() || MI.isBundle();
        if (!Pending.empty()) {
          emitPackedRun(MF, MBB, TII, TRI, Limits, Pending, PendingMetas,
                        MI.getIterator(), AtGroupStart, Cycle, LastBundleHeader,
                        NeedStopBeforeBarrier);
          Changed = true;
        } else if (NeedStopBeforeBarrier) {
          forceStopOnLastBundle(LastBundleHeader, AtGroupStart, Cycle, Changed);
        }
        if (MI.isInlineAsm() || MI.isBundle()) {
          LastBundleHeader = nullptr;
          AtGroupStart = true;
          Cycle.reset();
        }
        continue;
      }

      const uint64_t TS = MI.getDesc().TSFlags;
      IA64::UnitKind Unit = IA64::getUnitKind(TS);
      if (Unit == IA64::UnitNone || Unit == IA64::UnitL) {
        // Unexpected pseudo/non-slot instruction: flush before it and leave it
        // untouched so downstream verification reports it clearly.
        if (!Pending.empty()) {
          emitPackedRun(MF, MBB, TII, TRI, Limits, Pending, PendingMetas,
                        MI.getIterator(), AtGroupStart, Cycle, LastBundleHeader,
                        /*ForceEndStop=*/true);
          Changed = true;
        } else {
          forceStopOnLastBundle(LastBundleHeader, AtGroupStart, Cycle, Changed);
        }
        LastBundleHeader = nullptr;
        AtGroupStart = true;
        Cycle.reset();
        continue;
      }

      // Never mix prologue FrameSetup instructions with body instructions in
      // the same 128-bit bundle so SCRA `.prologue` / `.body` boundaries align
      // exactly to bundle boundaries without needing extra stop bits.
      const bool CurIsFrameSetup = MI.getFlag(MachineInstr::FrameSetup);
      if (!Pending.empty() && PrevWasFrameSetup != CurIsFrameSetup) {
        emitPackedRun(MF, MBB, TII, TRI, Limits, Pending, PendingMetas,
                      MI.getIterator(), AtGroupStart, Cycle, LastBundleHeader,
                      /*ForceEndStop=*/false);
        Changed = true;
      }
      PrevWasFrameSetup = CurIsFrameSetup;

      // Align epilogue SP-restore (`adds sp = N, sp`) to Slot 0 of its bundle
      // so IA64AsmPrinter's `.restore sp` directive records the exact slot.
      if (!Pending.empty() && isEpilogueSpRestore(MI)) {
        emitPackedRun(MF, MBB, TII, TRI, Limits, Pending, PendingMetas,
                      MI.getIterator(), AtGroupStart, Cycle, LastBundleHeader,
                      /*ForceEndStop=*/false);
        Changed = true;
      }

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
      PI.IsIntLoad = (Unit == IA64::UnitM && MI.mayLoad() && !MI.mayStore() &&
                      !IA64::isFP(TS) && !isFPLoadInstr(MI));
      PI.IsStore = (Unit == IA64::UnitM && MI.mayStore());
      PI.IsA9MMALU = (Unit == IA64::UnitA && IA64::isA9MMALU(TS));
      PI.IsRealBranch = (MI.isBranch() || MI.isCall() || MI.isReturn());

      if (PI.MustBeFirst || (TS & IA64::TSFlagsPlaceStopBefore) != 0) {
        if (!Pending.empty())
          Pending.back().StopAfter = true;
        else
          forceStopOnLastBundle(LastBundleHeader, AtGroupStart, Cycle, Changed);
      }

      for (auto ItM = PendingMetas.rbegin(), EndM = PendingMetas.rend();
           ItM != EndM && ItM->NextMI == nullptr; ++ItM)
        ItM->NextMI = &MI;
      Pending.push_back(PI);
    }

    if (!Pending.empty()) {
      // Always close the final bundle of every MBB with a stop bit.
      emitPackedRun(MF, MBB, TII, TRI, Limits, Pending, PendingMetas,
                    MBB.instr_end(), AtGroupStart, Cycle, LastBundleHeader,
                    /*ForceEndStop=*/true);
      Changed = true;
    } else {
      forceStopOnLastBundle(LastBundleHeader, AtGroupStart, Cycle, Changed);
    }
  }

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
                        TII->get(IA64::BREAK_M))
                    .addImm(0)
                    .addReg(IA64::P0);
      BuildMI(TailMBB, TailMBB.end(), DebugLoc(), TII->get(IA64::NOP_M))
          .addImm(0)
          .addReg(IA64::P0);
      auto B2 = BuildMI(TailMBB, TailMBB.end(), DebugLoc(),
                        TII->get(IA64::NOP_I))
                    .addImm(0)
                    .addReg(IA64::P0);
      finalizeIA64Bundle(MF, TailMBB, B0->getIterator(),
                         std::next(B2->getIterator()), 0x09, TRI);
      Changed = true;
    }

    RegionBegin = RegionEnd;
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
