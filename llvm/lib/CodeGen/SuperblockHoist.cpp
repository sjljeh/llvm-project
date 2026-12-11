//===- SuperblockHoist.cpp - Resource-aware post-RA superblock hoisting ---===//
//
// Part of the LLVM Project, under the Apache License v2.0 with LLVM Exceptions.
// See https://llvm.org/LICENSE.txt for license information.
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
//
//===----------------------------------------------------------------------===//
//
// Generic post-RA, pre-sched2 pass that hoists safe instructions upward across
// hot single-entry side-exit branches (`DstMBB -> SrcMBB`) when resource
// headroom or load latency hiding makes hoisting profitable. Strictly a no-op
// unless opted in via TargetInstrInfo::getSuperblockHoistConfig(MF).Enabled.
//
//===----------------------------------------------------------------------===//

#include "llvm/CodeGen/SuperblockHoist.h"
#include "llvm/ADT/DenseMap.h"
#include "llvm/ADT/DenseSet.h"
#include "llvm/ADT/STLExtras.h"
#include "llvm/ADT/SmallVector.h"
#include "llvm/ADT/Statistic.h"
#include "llvm/Analysis/AliasAnalysis.h"
#include "llvm/CodeGen/LivePhysRegs.h"
#include "llvm/CodeGen/MFPropsModifier.h"
#include "llvm/CodeGen/MachineBasicBlock.h"
#include "llvm/CodeGen/MachineBranchProbabilityInfo.h"
#include "llvm/CodeGen/MachineFunction.h"
#include "llvm/CodeGen/MachineFunctionPass.h"
#include "llvm/CodeGen/MachineInstr.h"
#include "llvm/CodeGen/MachineLoopInfo.h"
#include "llvm/CodeGen/MachineOperand.h"
#include "llvm/CodeGen/MachinePassManager.h"
#include "llvm/CodeGen/MachineRegisterInfo.h"
#include "llvm/CodeGen/Passes.h"
#include "llvm/CodeGen/TargetInstrInfo.h"
#include "llvm/CodeGen/TargetRegisterInfo.h"
#include "llvm/CodeGen/TargetSubtargetInfo.h"
#include "llvm/IR/Analysis.h"
#include "llvm/InitializePasses.h"
#include "llvm/Pass.h"
#include "llvm/Support/BranchProbability.h"
#include "llvm/Support/CommandLine.h"
#include "llvm/Support/Debug.h"
#include "llvm/Support/raw_ostream.h"
#include <algorithm>

using namespace llvm;

#define DEBUG_TYPE "superblock-hoist"

STATISTIC(NumHoistedUnpred,
          "Number of instructions hoisted unpredicated across branches");
STATISTIC(NumHoistedPred,
          "Number of instructions hoisted predicated across branches");
STATISTIC(NumHoistedRenamed,
          "Number of instructions hoisted unpredicated via scratch renaming");

static cl::opt<bool> DisableSuperblockHoist(
    "disable-superblock-hoist", cl::Hidden, cl::init(false),
    cl::desc("Disable generic post-RA superblock hoisting"));

static cl::opt<bool> ForceSuperblockHoist(
    "force-superblock-hoist", cl::Hidden, cl::init(false),
    cl::desc("Force-enable generic post-RA superblock hoisting"));

namespace {

bool isRegOrAliasLive(const LivePhysRegs &LPR, MCRegister Reg,
                      const TargetRegisterInfo *TRI) {
  for (MCRegAliasIterator R(Reg, TRI, true); R.isValid(); ++R) {
    if (LPR.contains(*R))
      return true;
  }
  return false;
}

MachineBasicBlock *findOtherSucc(MachineBasicBlock &MBB,
                                 MachineBasicBlock *KnownSucc) {
  for (MachineBasicBlock *Succ : MBB.successors()) {
    if (Succ != KnownSucc)
      return Succ;
  }
  return nullptr;
}

/// Check that every physical predicate register in \p Cond is live (either
/// defined in [DstMBB.begin(), InsertPt) without clobber, or live-in to
/// DstMBB without clobber before InsertPt).
bool isPredLiveAtPoint(const MachineBasicBlock &DstMBB,
                       MachineBasicBlock::const_iterator InsertPt,
                       ArrayRef<MachineOperand> Cond,
                       const TargetRegisterInfo *TRI) {
  bool FoundPredReg = false;
  for (const MachineOperand &MO : Cond) {
    if (!MO.isReg() || !MO.getReg().isPhysical() ||
        TRI->isConstantPhysReg(MO.getReg()))
      continue;
    FoundPredReg = true;
    MCRegister PReg = MO.getReg().asMCReg();
    bool Defined = false;
    bool Clobbered = false;
    for (auto It = InsertPt; It != DstMBB.begin();) {
      --It;
      if (It->isDebugInstr() || It->isMetaInstruction() || It->isPosition())
        continue;
      if (It->definesRegister(PReg, TRI)) {
        Defined = true;
        break;
      }
      if (It->modifiesRegister(PReg, TRI)) {
        Clobbered = true;
        break;
      }
    }
    if (Clobbered)
      return false;
    if (!Defined && !DstMBB.isLiveIn(PReg))
      return false;
    // Only the primary predicate register (Cond[0]) is read by
    // PredicateInstruction; Cond[1] on IA-64 may be a complement or P0.
    break;
  }
  return FoundPredReg;
}

/// Check register and memory hazards between candidate \p MI and instructions
/// in [Begin, End).
bool hasHazardInRange(const MachineInstr &MI,
                      MachineBasicBlock::const_iterator Begin,
                      MachineBasicBlock::const_iterator End,
                      ArrayRef<MCRegister> Defs, ArrayRef<MCRegister> Uses,
                      const TargetInstrInfo *TII,
                      const TargetRegisterInfo *TRI, AAResults *AA) {
  bool IsLoad = MI.mayLoad();
  for (const MachineInstr &Other : make_range(Begin, End)) {
    if (Other.isDebugInstr() || Other.isMetaInstruction() || Other.isPosition())
      continue;
    if (Other.isCall() || Other.isInlineAsm() ||
        Other.hasUnmodeledSideEffects())
      return true;
    if (IsLoad && Other.hasOrderedMemoryRef())
      return true;
    if (IsLoad && Other.mayStore()) {
      if (!TII->areMemAccessesTriviallyDisjoint(Other, MI) &&
          Other.mayAlias(AA, MI, /*UseTBAA=*/true))
        return true;
    }
    for (MCRegister U : Uses) {
      if (Other.modifiesRegister(U, TRI))
        return true;
    }
    for (MCRegister D : Defs) {
      if (Other.readsRegister(D, TRI) || Other.modifiesRegister(D, TRI))
        return true;
    }
  }
  return false;
}

bool isLatencyCriticalLoad(const MachineInstr &MI,
                           MachineBasicBlock::const_iterator NextIt,
                           MachineBasicBlock::const_iterator End,
                           ArrayRef<MCRegister> Defs,
                           const TargetRegisterInfo *TRI) {
  if (!MI.mayLoad())
    return false;
  unsigned Window = 0;
  for (auto It = NextIt; It != End && Window < 3; ++It) {
    if (It->isDebugInstr() || It->isMetaInstruction() || It->isPosition())
      continue;
    ++Window;
    for (MCRegister D : Defs) {
      if (It->readsRegister(D, TRI))
        return true;
    }
  }
  return false;
}

bool instrClobbersViaRegMask(const MachineInstr &MI, MCRegister Reg) {
  for (const MachineOperand &MO : MI.operands()) {
    if (MO.isRegMask() && MO.clobbersPhysReg(Reg))
      return true;
  }
  return false;
}

bool regFitsOperandRC(const MachineFunction &MF, const MachineInstr &MI,
                      unsigned OpIdx, MCRegister Reg,
                      const TargetInstrInfo *TII,
                      const TargetRegisterInfo *TRI) {
  (void)MF;
  (void)TRI;
  const TargetRegisterClass *OpRC = TII->getRegClass(MI.getDesc(), OpIdx);
  return !OpRC || OpRC->contains(Reg);
}

/// Attempt to find a free caller-saved scratch register \p OutFreshReg in the
/// target's scratch register class to locally rename \p OrigDef (defined by
/// \p MI at \p CurIt in \p SrcMBB) across its single-BB live range in \p SrcMBB
/// so \p MI can be hoisted unpredicated into \p DstMBB at \p InsertPt.
bool findScratchRenameCandidate(
    MachineFunction &MF, MachineInstr &MI, MachineBasicBlock::iterator CurIt,
    MachineBasicBlock &SrcMBB, MachineBasicBlock &DstMBB,
    MachineBasicBlock::iterator InsertPt, const LivePhysRegs &SideExitLiveIn,
    ArrayRef<MachineOperand> EdgeCond, MCRegister OrigDef,
    const SmallDenseSet<MCRegister, 8> &HoistedEdgeDefs,
    const TargetInstrInfo *TII, const TargetRegisterInfo *TRI,
    const MachineRegisterInfo &MRI, MCRegister &OutFreshReg,
    unsigned &OutDefOpIdx,
    SmallVectorImpl<std::pair<MachineInstr *, unsigned>> &OutUseOps,
    SmallVectorImpl<std::pair<MachineInstr *, unsigned>> &OutDbgOps) {
  OutFreshReg = MCRegister();
  OutDefOpIdx = 0;
  OutUseOps.clear();
  OutDbgOps.clear();

  // Locate the single explicit, non-tied, non-early-clobber def of OrigDef.
  int DefIdx = -1;
  for (unsigned I = 0, E = MI.getNumOperands(); I < E; ++I) {
    const MachineOperand &MO = MI.getOperand(I);
    if (!MO.isReg() || !MO.isDef() || !MO.getReg().isPhysical())
      continue;
    if (!TRI->regsOverlap(MO.getReg(), OrigDef))
      continue;
    if (DefIdx != -1 || I >= MI.getNumExplicitOperands() || MO.isImplicit() ||
        MO.isTied() || MO.isEarlyClobber() || MO.isDead() ||
        MO.getReg() != OrigDef)
      return false;
    DefIdx = static_cast<int>(I);
  }
  if (DefIdx == -1)
    return false;

  const TargetRegisterClass *ScratchRC =
      TII->getSuperblockHoistScratchRC(MF, MI, OrigDef);
  if (!ScratchRC)
    return false;

  // Collect all uses of OrigDef inside its local single-BB live range in
  // SrcMBB, proving OrigDef does not escape SrcMBB.
  bool RangeEnded = false;
  MachineBasicBlock::iterator LastUseIt = CurIt;
  for (auto UIt = std::next(CurIt), End = SrcMBB.end(); UIt != End; ++UIt) {
    MachineInstr &UMI = *UIt;
    if (UMI.isDebugValue()) {
      for (unsigned I = 0, E = UMI.getNumOperands(); I < E; ++I) {
        const MachineOperand &MO = UMI.getOperand(I);
        if (MO.isReg() && MO.getReg() == OrigDef)
          OutDbgOps.push_back({&UMI, I});
      }
      continue;
    }
    if (UMI.isDebugInstr() || UMI.isPosition())
      continue;
    if (UMI.isMetaInstruction()) {
      if (UMI.isImplicitDef() && UMI.definesRegister(OrigDef, TRI)) {
        RangeEnded = true;
        break;
      }
      if (UMI.isKill() && UMI.readsRegister(OrigDef, TRI))
        return false;
      continue;
    }
    if (UMI.isInlineAsm() || UMI.isBundle() || UMI.isCFIInstruction())
      return false;

    for (unsigned I = 0, E = UMI.getNumOperands(); I < E; ++I) {
      const MachineOperand &MO = UMI.getOperand(I);
      if (!MO.isReg() || !MO.isUse() || !MO.getReg().isPhysical())
        continue;
      if (!TRI->regsOverlap(MO.getReg(), OrigDef))
        continue;
      if (I >= UMI.getNumExplicitOperands() || MO.isImplicit() || MO.isTied() ||
          MO.isUndef() || MO.getReg() != OrigDef)
        return false;
      OutUseOps.push_back({&UMI, I});
      LastUseIt = UIt;
    }

    if (!TII->isPredicated(UMI) && instrClobbersViaRegMask(UMI, OrigDef)) {
      RangeEnded = true;
      break;
    }
    if (UMI.modifiesRegister(OrigDef, TRI)) {
      if (!TII->isPredicated(UMI) && UMI.definesRegister(OrigDef, TRI)) {
        RangeEnded = true;
        break;
      }
      return false;
    }
  }

  if (OutUseOps.empty())
    return false;

  if (!RangeEnded) {
    LivePhysRegs SrcLiveOut(*TRI);
    SrcLiveOut.addLiveOuts(SrcMBB);
    if (isRegOrAliasLive(SrcLiveOut, OrigDef, TRI))
      return false;
  }

  LivePhysRegs DstLiveAtInsert(*TRI);
  DstLiveAtInsert.addLiveOuts(DstMBB);
  for (auto BIt = DstMBB.end(); BIt != InsertPt;) {
    --BIt;
    DstLiveAtInsert.stepBackward(*BIt);
  }

  LivePhysRegs SrcLiveIn(*TRI);
  SrcLiveIn.addLiveIns(SrcMBB);

  for (MCPhysReg CandPhys : *ScratchRC) {
    MCRegister Cand(CandPhys);
    if (Cand == OrigDef || HoistedEdgeDefs.contains(Cand) ||
        MRI.isReserved(Cand) || !MRI.isAllocatable(Cand) ||
        TRI->isConstantPhysReg(Cand))
      continue;
    if (isRegOrAliasLive(DstLiveAtInsert, Cand, TRI) ||
        isRegOrAliasLive(SideExitLiveIn, Cand, TRI) ||
        isRegOrAliasLive(SrcLiveIn, Cand, TRI))
      continue;
    if (MI.readsRegister(Cand, TRI) || MI.modifiesRegister(Cand, TRI))
      continue;
    if (!regFitsOperandRC(MF, MI, static_cast<unsigned>(DefIdx), Cand, TII,
                          TRI))
      continue;

    bool Conflicts = false;
    for (const MachineOperand &MO : EdgeCond) {
      if (MO.isReg() && MO.getReg().isPhysical() &&
          TRI->regsOverlap(MO.getReg(), Cand)) {
        Conflicts = true;
        break;
      }
    }
    if (Conflicts)
      continue;

    for (const MachineInstr &TailMI : make_range(InsertPt, DstMBB.end())) {
      if (TailMI.isDebugInstr() || TailMI.isMetaInstruction() ||
          TailMI.isPosition())
        continue;
      if (TailMI.readsRegister(Cand, TRI) ||
          TailMI.modifiesRegister(Cand, TRI) ||
          instrClobbersViaRegMask(TailMI, Cand)) {
        Conflicts = true;
        break;
      }
    }
    if (Conflicts)
      continue;

    for (auto SIt = SrcMBB.begin(); SIt != LastUseIt; ++SIt) {
      if (SIt == CurIt)
        continue;
      const MachineInstr &SMI = *SIt;
      if (SMI.isDebugInstr() || SMI.isMetaInstruction() || SMI.isPosition())
        continue;
      if (SMI.readsRegister(Cand, TRI) || SMI.modifiesRegister(Cand, TRI) ||
          instrClobbersViaRegMask(SMI, Cand)) {
        Conflicts = true;
        break;
      }
    }
    if (Conflicts)
      continue;

    if (LastUseIt->readsRegister(Cand, TRI))
      continue;
    int LastDefIdx =
        LastUseIt->findRegisterDefOperandIdx(Cand, TRI, false, true);
    if (LastDefIdx != -1 && LastUseIt->getOperand(LastDefIdx).isEarlyClobber())
      continue;

    for (const auto &[UseMI, UseOpIdx] : OutUseOps) {
      if (!regFitsOperandRC(MF, *UseMI, UseOpIdx, Cand, TII, TRI)) {
        Conflicts = true;
        break;
      }
    }
    if (Conflicts)
      continue;

    OutFreshReg = Cand;
    OutDefOpIdx = static_cast<unsigned>(DefIdx);
    return true;
  }

  return false;
}

class SuperblockHoistImpl {
  const MachineBranchProbabilityInfo *MBPI;
  const MachineLoopInfo *MLI;
  AAResults *AA;

  const TargetInstrInfo *TII = nullptr;
  const TargetRegisterInfo *TRI = nullptr;

public:
  SuperblockHoistImpl(const MachineBranchProbabilityInfo *MBPI,
                      const MachineLoopInfo *MLI, AAResults *AA)
      : MBPI(MBPI), MLI(MLI), AA(AA) {}

  bool run(MachineFunction &MF) {
    if (DisableSuperblockHoist || MF.empty())
      return false;
    if (!MF.getProperties().hasNoVRegs() || !MF.getRegInfo().tracksLiveness())
      return false;

    const TargetSubtargetInfo &ST = MF.getSubtarget();
    TII = ST.getInstrInfo();
    TRI = ST.getRegisterInfo();
    const MachineRegisterInfo &MRI = MF.getRegInfo();
    if (!TII || !TRI)
      return false;

    TargetInstrInfo::SuperblockHoistConfig Cfg =
        TII->getSuperblockHoistConfig(MF);
    if (!ForceSuperblockHoist && !Cfg.Enabled)
      return false;
    if (Cfg.MaxHoistsPerEdge == 0)
      return false;

    const BranchProbability MinHotProb(Cfg.MinFallthroughProbPct, 100);
    const BranchProbability RequireHeadroomBelowProb(
        Cfg.RequireHeadroomBelowProbPct, 100);
    const unsigned MaxIters = std::clamp(Cfg.MaxTraceLength, 1U, 4U);
    DenseMap<const MachineBasicBlock *, unsigned> TotalHoistedToDst;
    bool Changed = false;

    for (unsigned Iter = 0; Iter < MaxIters; ++Iter) {
      bool IterChanged = false;
      for (MachineBasicBlock &DstMBB : llvm::reverse(MF)) {
        if (DstMBB.empty() || DstMBB.succ_size() != 2)
          continue;
        unsigned &DstTotalHoisted = TotalHoistedToDst[&DstMBB];
        if (DstTotalHoisted >= Cfg.MaxHoistsPerEdge)
          continue;

      MachineBasicBlock *TBB = nullptr;
      MachineBasicBlock *FBB = nullptr;
      SmallVector<MachineOperand, 4> Cond;
      if (TII->analyzeBranch(DstMBB, TBB, FBB, Cond, /*AllowModify=*/false))
        continue;
      if (Cond.empty() || !TBB)
        continue;
      if (!FBB)
        FBB = findOtherSucc(DstMBB, TBB);
      if (!FBB || TBB == FBB)
        continue;

      // Pick the hottest qualifying single-entry continuation edge.
      MachineBasicBlock *SrcMBB = nullptr;
      MachineBasicBlock *SideExitMBB = nullptr;
      bool SrcIsTrueEdge = false;
      BranchProbability BestProb = BranchProbability::getZero();

      auto ConsiderEdge = [&](MachineBasicBlock *CandSrc,
                              MachineBasicBlock *CandExit, bool IsTrue) {
        if (CandSrc == &DstMBB || CandExit == &DstMBB)
          return;
        if (CandSrc->pred_size() != 1 || *CandSrc->pred_begin() != &DstMBB)
          return;
        if (CandSrc->empty() || CandSrc->isEHPad() ||
            CandSrc->isEHFuncletEntry() || CandSrc->hasAddressTaken())
          return;
        if (MLI && MLI->getLoopFor(&DstMBB) != MLI->getLoopFor(CandSrc))
          return;
        BranchProbability P = MBPI->getEdgeProbability(&DstMBB, CandSrc);
        if (P.isUnknown() || P < MinHotProb)
          return;
        if (!SrcMBB || P > BestProb) {
          SrcMBB = CandSrc;
          SideExitMBB = CandExit;
          SrcIsTrueEdge = IsTrue;
          BestProb = P;
        }
      };

      ConsiderEdge(FBB, TBB, false);
      ConsiderEdge(TBB, FBB, true);
      if (!SrcMBB)
        continue;

      // Compute condition guarding execution of SrcMBB (for predicated hoists).
      SmallVector<MachineOperand, 4> EdgeCond(Cond.begin(), Cond.end());
      bool HasEdgeCond = true;
      if (!SrcIsTrueEdge) {
        if (TII->reverseBranchCondition(EdgeCond)) {
          EdgeCond.clear();
          HasEdgeCond = false;
        }
      }

      LivePhysRegs SideExitLiveIn(*TRI);
      SideExitLiveIn.addLiveIns(*SideExitMBB);
      LivePhysRegs SideExitLiveInNoPristines(*TRI);
      SideExitLiveInNoPristines.addLiveInsNoPristines(*SideExitMBB);

      unsigned HoistedCount = DstTotalHoisted;
      bool EdgeChanged = false;
      SmallDenseSet<MCRegister, 8> HoistedEdgeDefs;
      SmallVector<MCRegister, 4> HoistedReservedDefs;
      MachineBasicBlock::iterator SrcEnd = SrcMBB->getFirstTerminator();

      for (auto It = SrcMBB->begin();
           It != SrcEnd && HoistedCount < Cfg.MaxHoistsPerEdge;) {
        MachineBasicBlock::iterator CurIt = It;
        MachineInstr &MI = *It++;
        if (MI.isDebugInstr() || MI.isMetaInstruction() || MI.isPosition())
          continue;

        // Hard barriers stop upward scanning for this edge.
        if (MI.isCall() || MI.isInlineAsm() || MI.hasOrderedMemoryRef() ||
            MI.hasUnmodeledSideEffects() || MI.isTerminator() ||
            MI.isBranch() || MI.isReturn() || MI.isBundle() || MI.isPHI())
          break;

        if (MI.getFlag(MachineInstr::FrameSetup) ||
            MI.getFlag(MachineInstr::FrameDestroy) || MI.mayStore() ||
            MI.isConvergent() || MI.isNotDuplicable() ||
            TII->isPredicated(MI))
          continue;

        bool SawStore = false;
        if (!MI.isSafeToMove(SawStore))
          continue;

        SmallVector<MCRegister, 4> Defs;
        SmallVector<MCRegister, 4> Uses;
        SmallVector<MCRegister, 4> TargetReservedDefs;
        bool HasUndefOrBadOp = false;
        for (const MachineOperand &MO : MI.operands()) {
          if (MO.isRegMask()) {
            HasUndefOrBadOp = true;
            break;
          }
          if (!MO.isReg())
            continue;
          Register Reg = MO.getReg();
          if (!Reg)
            continue;
          if (!Reg.isPhysical()) {
            HasUndefOrBadOp = true;
            break;
          }
          if (MO.isDef()) {
            if (TRI->isConstantPhysReg(Reg))
              continue;
            if (MRI.isReserved(Reg)) {
              if (Cfg.AllowTargetReservedDefs && !MO.isImplicit() &&
                  TII->isSafeReservedDefForSuperblockHoist(
                      Reg.asMCReg(), MI, *SrcMBB, DstMBB, *SideExitMBB)) {
                Defs.push_back(Reg.asMCReg());
                TargetReservedDefs.push_back(Reg.asMCReg());
                continue;
              }
              HasUndefOrBadOp = true;
              break;
            }
            Defs.push_back(Reg.asMCReg());
          } else {
            if (MO.isUndef()) {
              HasUndefOrBadOp = true;
              break;
            }
            if (!TRI->isConstantPhysReg(Reg))
              Uses.push_back(Reg.asMCReg());
          }
        }
        if (HasUndefOrBadOp || Defs.empty())
          continue;

        // Avoid colliding with any register freshly defined by an earlier
        // hoist on this same edge before SrcMBB live-ins recompute.
        bool TouchesHoistedDef = false;
        for (MCRegister D : Defs) {
          if (HoistedEdgeDefs.contains(D)) {
            TouchesHoistedDef = true;
            break;
          }
        }
        if (TouchesHoistedDef)
          continue;

        // Check side-exit liveness for all defined registers. Reject if any
        // def aliases a pristine or partial subregister live-in so adding
        // `implicit $D` is always sound on every target architecture.
        SmallVector<MCRegister, 4> LiveOnSideExitDefs;
        bool TouchesPristineOrPartial = false;
        for (MCRegister D : Defs) {
          if (isRegOrAliasLive(SideExitLiveIn, D, TRI)) {
            if (!SideExitLiveInNoPristines.contains(D)) {
              TouchesPristineOrPartial = true;
              break;
            }
            LiveOnSideExitDefs.push_back(D);
          }
        }
        if (TouchesPristineOrPartial)
          continue;

        auto ModifiesEdgeCond = [&]() -> bool {
          if (!HasEdgeCond)
            return false;
          for (const MachineOperand &MO : EdgeCond) {
            if (MO.isReg() && MO.getReg().isPhysical() &&
                !TRI->isConstantPhysReg(MO.getReg()) &&
                MI.modifiesRegister(MO.getReg(), TRI))
              return true;
          }
          return false;
        };

        bool WillPredicate = !LiveOnSideExitDefs.empty();
        bool WillScratchRename = false;
        MCRegister FreshRenameReg;
        unsigned RenameDefOpIdx = 0;
        SmallVector<std::pair<MachineInstr *, unsigned>, 4> RenameUseOps;
        SmallVector<std::pair<MachineInstr *, unsigned>, 4> RenameDbgOps;
        MachineBasicBlock::iterator InsertPt;
        SmallVector<MCRegister, 4> EffectiveDefs(Defs.begin(), Defs.end());

        auto tryPrepareScratchRename = [&]() -> bool {
          if (!Cfg.AllowScratchRename || !TargetReservedDefs.empty() ||
              Defs.size() != 1 || LiveOnSideExitDefs.size() != 1 ||
              LiveOnSideExitDefs[0] != Defs[0])
            return false;
          MachineBasicBlock::iterator UnpredPt =
              TII->getSuperblockHoistInsertPoint(DstMBB, MI,
                                                 /*WillPredicate=*/false,
                                                 EdgeCond);
          if (!TII->isSafeToHoistAcrossBranch(MI, *SrcMBB, DstMBB,
                                              /*WillPredicate=*/false,
                                              EdgeCond))
            return false;
          MCRegister CandReg;
          unsigned DefOpIdx = 0;
          SmallVector<std::pair<MachineInstr *, unsigned>, 4> UseOps;
          SmallVector<std::pair<MachineInstr *, unsigned>, 4> DbgOps;
          if (!findScratchRenameCandidate(MF, MI, CurIt, *SrcMBB, DstMBB,
                                          UnpredPt, SideExitLiveIn, EdgeCond,
                                          Defs[0], HoistedEdgeDefs, TII, TRI,
                                          MRI, CandReg, DefOpIdx, UseOps,
                                          DbgOps))
            return false;
          SmallVector<MCRegister, 1> CandDefs = {CandReg};
          if (hasHazardInRange(MI, SrcMBB->begin(), CurIt, CandDefs, Uses, TII,
                               TRI, AA))
            return false;
          if (hasHazardInRange(MI, UnpredPt, DstMBB.end(), CandDefs, Uses, TII,
                               TRI, AA))
            return false;
          WillPredicate = false;
          WillScratchRename = true;
          FreshRenameReg = CandReg;
          RenameDefOpIdx = DefOpIdx;
          RenameUseOps = std::move(UseOps);
          RenameDbgOps = std::move(DbgOps);
          InsertPt = UnpredPt;
          EffectiveDefs.assign(1, CandReg);
          return true;
        };

        auto tryPrepareDirectHoist = [&](bool PredMode) -> bool {
          if (PredMode) {
            if (!TargetReservedDefs.empty() || !Cfg.AllowPredicatedHoist ||
                !HasEdgeCond || !TII->isPredicable(MI) || ModifiesEdgeCond())
              return false;
          }
          if (!TII->isSafeToHoistAcrossBranch(MI, *SrcMBB, DstMBB, PredMode,
                                              EdgeCond))
            return false;
          MachineBasicBlock::iterator Pt = TII->getSuperblockHoistInsertPoint(
              DstMBB, MI, PredMode, EdgeCond);
          if (PredMode && !isPredLiveAtPoint(DstMBB, Pt, EdgeCond, TRI))
            return false;
          if (hasHazardInRange(MI, SrcMBB->begin(), CurIt, Defs, Uses, TII, TRI,
                               AA))
            return false;
          if (hasHazardInRange(MI, Pt, DstMBB.end(), Defs, Uses, TII, TRI, AA))
            return false;
          WillPredicate = PredMode;
          InsertPt = Pt;
          EffectiveDefs.assign(Defs.begin(), Defs.end());
          return true;
        };

        bool ReadyToHoist = false;
        if (!WillPredicate) {
          ReadyToHoist = tryPrepareDirectHoist(/*PredMode=*/false);
        } else if (Cfg.AllowScratchRename &&
                   Cfg.PreferUnpredicatedOverPredicated) {
          ReadyToHoist = tryPrepareScratchRename() ||
                         tryPrepareDirectHoist(/*PredMode=*/true);
        } else {
          ReadyToHoist = tryPrepareDirectHoist(/*PredMode=*/true) ||
                         tryPrepareScratchRename();
        }
        if (!ReadyToHoist)
          continue;

        // Resource headroom / load latency profitability gate.
        unsigned BaseCyc = TII->estimateBlockResourceCycles(DstMBB);
        unsigned NewCyc = TII->estimateBlockResourceCycles(DstMBB, {&MI});
        bool HasHeadroom = (NewCyc <= BaseCyc);
        bool NeedHeadroom =
            Cfg.RequirePacketHeadroom ||
            (Cfg.RequireHeadroomBelowProbPct > 0 &&
             BestProb < RequireHeadroomBelowProb);
        bool CriticalLoad =
            !NeedHeadroom && isLatencyCriticalLoad(MI, It, SrcEnd, Defs, TRI);
        if (!HasHeadroom && !CriticalLoad)
          continue;

        LLVM_DEBUG(dbgs() << "SuperblockHoist: hoisting ("
                          << (WillPredicate
                                  ? "pred"
                                  : (WillScratchRename ? "unpred-renamed"
                                                       : "unpred"))
                          << ") from " << printMBBReference(*SrcMBB) << " to "
                          << printMBBReference(DstMBB) << ": " << MI);

        if (WillScratchRename) {
          MI.getOperand(RenameDefOpIdx).setReg(FreshRenameReg);
          MI.getOperand(RenameDefOpIdx).setIsRenamable(true);
          for (const auto &[UseMI, UseOpIdx] : RenameUseOps) {
            UseMI->getOperand(UseOpIdx).setReg(FreshRenameReg);
            UseMI->getOperand(UseOpIdx).setIsKill(false);
            UseMI->getOperand(UseOpIdx).setIsRenamable(true);
          }
          for (const auto &[DbgMI, DbgOpIdx] : RenameDbgOps)
            DbgMI->getOperand(DbgOpIdx).setReg(FreshRenameReg);
          ++NumHoistedRenamed;
        }
        for (MCRegister D : EffectiveDefs) {
          for (MCRegAliasIterator A(D, TRI, true); A.isValid(); ++A)
            HoistedEdgeDefs.insert(*A);
        }

        DstMBB.splice(InsertPt, SrcMBB, CurIt);
        MI.clearKillInfo();

        if (WillPredicate) {
          bool PredOK = TII->PredicateInstruction(MI, EdgeCond);
          assert(PredOK && "PredicateInstruction failed after isPredicable");
          (void)PredOK;
          for (MCRegister D : LiveOnSideExitDefs) {
            if (!MI.readsRegister(D, TRI))
              MI.addOperand(MachineOperand::CreateReg(D, /*isDef=*/false,
                                                      /*isImp=*/true));
          }
          ++NumHoistedPred;
        } else {
          if (ModifiesEdgeCond()) {
            // Unpredicated hoist overwrote EdgeCond's predicate register; do
            // not allow subsequent predicated hoists on this edge to reuse it.
            HasEdgeCond = false;
            EdgeCond.clear();
          }
          for (MCRegister RD : TargetReservedDefs)
            HoistedReservedDefs.push_back(RD);
          ++NumHoistedUnpred;
        }

        ++HoistedCount;
        EdgeChanged = true;
      }

      if (EdgeChanged) {
        // Preserve any pre-existing reserved live-ins (plus any hoisted target
        // reserved defs) across recomputeLiveIns, since LivePhysRegs omits
        // reserved physical registers.
        SmallVector<MachineBasicBlock::RegisterMaskPair, 4> ReservedLiveIns;
        for (const auto &LI : SrcMBB->liveins()) {
          if (MRI.isReserved(LI.PhysReg))
            ReservedLiveIns.push_back(LI);
        }
        recomputeLiveIns(*SrcMBB);
        for (const auto &LI : ReservedLiveIns) {
          if (!SrcMBB->isLiveIn(LI.PhysReg))
            SrcMBB->addLiveIn(LI);
        }
        for (MCRegister RD : HoistedReservedDefs) {
          if (!SrcMBB->isLiveIn(RD))
            SrcMBB->addLiveIn(RD);
        }
        recomputeLivenessFlags(*SrcMBB);
        recomputeLivenessFlags(DstMBB);
        DstTotalHoisted = HoistedCount;
        IterChanged = true;
        Changed = true;
      }
      }
      if (!IterChanged)
        break;
    }

    return Changed;
  }
};

class SuperblockHoistLegacy : public MachineFunctionPass {
public:
  static char ID;

  SuperblockHoistLegacy() : MachineFunctionPass(ID) {
    initializeSuperblockHoistLegacyPass(*PassRegistry::getPassRegistry());
  }

  StringRef getPassName() const override {
    return "Resource-Aware Post-RA Superblock Hoisting";
  }

  MachineFunctionProperties getRequiredProperties() const override {
    return MachineFunctionProperties().setNoVRegs();
  }

  void getAnalysisUsage(AnalysisUsage &AU) const override {
    AU.setPreservesCFG();
    AU.addRequired<MachineBranchProbabilityInfoWrapperPass>();
    AU.addRequired<MachineLoopInfoWrapperPass>();
    AU.addUsedIfAvailable<AAResultsWrapperPass>();
    MachineFunctionPass::getAnalysisUsage(AU);
  }

  bool runOnMachineFunction(MachineFunction &MF) override {
    if (skipFunction(MF.getFunction()))
      return false;
    const auto *MBPI =
        &getAnalysis<MachineBranchProbabilityInfoWrapperPass>().getMBPI();
    const auto *MLI = &getAnalysis<MachineLoopInfoWrapperPass>().getLI();
    auto *AAW = getAnalysisIfAvailable<AAResultsWrapperPass>();
    AAResults *AA = AAW ? &AAW->getAAResults() : nullptr;
    SuperblockHoistImpl Impl(MBPI, MLI, AA);
    return Impl.run(MF);
  }
};

} // end anonymous namespace

char SuperblockHoistLegacy::ID = 0;
char &llvm::SuperblockHoistLegacyID = SuperblockHoistLegacy::ID;

INITIALIZE_PASS_BEGIN(SuperblockHoistLegacy, DEBUG_TYPE,
                      "Resource-Aware Post-RA Superblock Hoisting", false,
                      false)
INITIALIZE_PASS_DEPENDENCY(MachineBranchProbabilityInfoWrapperPass)
INITIALIZE_PASS_DEPENDENCY(MachineLoopInfoWrapperPass)
INITIALIZE_PASS_END(SuperblockHoistLegacy, DEBUG_TYPE,
                    "Resource-Aware Post-RA Superblock Hoisting", false, false)

PreservedAnalyses
SuperblockHoistPass::run(MachineFunction &MF,
                         MachineFunctionAnalysisManager &MFAM) {
  MFPropsModifier _(*this, MF);
  const auto *MBPI = &MFAM.getResult<MachineBranchProbabilityAnalysis>(MF);
  const auto *MLI = &MFAM.getResult<MachineLoopAnalysis>(MF);
  auto &FAM = MFAM.getResult<FunctionAnalysisManagerMachineFunctionProxy>(MF)
                  .getManager();
  AAResults *AA = FAM.getCachedResult<AAManager>(MF.getFunction());

  SuperblockHoistImpl Impl(MBPI, MLI, AA);
  if (!Impl.run(MF))
    return PreservedAnalyses::all();

  auto PA = getMachineFunctionPassPreservedAnalyses();
  PA.preserveSet<CFGAnalyses>();
  return PA;
}
