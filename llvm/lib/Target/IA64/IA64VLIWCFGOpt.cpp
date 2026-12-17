//===-- IA64VLIWCFGOpt.cpp - IA-64 Post-RA CFG & Epilogue Folding -----------===//
//
// Part of the LLVM Project, under the Apache License v2.0 with LLVM Exceptions.
// See https://llvm.org/LICENSE.txt for license information.
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
//
//===----------------------------------------------------------------------===//

#include "IA64VLIWCommon.h"

using namespace llvm;

namespace llvm::ia64_vliw {

static void replaceFallthroughSuccessor(MachineBasicBlock &PredBB,
                                        MachineBasicBlock &FallBB) {
  const bool HasProbs = PredBB.hasSuccessorProbabilities();
  BranchProbability FallProb = BranchProbability::getZero();
  if (HasProbs) {
    auto FIt = llvm::find(PredBB.successors(), &FallBB);
    if (FIt != PredBB.succ_end())
      FallProb = PredBB.getSuccProbability(FIt);
  }
  SmallVector<std::pair<MachineBasicBlock *, BranchProbability>, 4> FallSuccs;
  const bool FallHasProbs = FallBB.hasSuccessorProbabilities();
  for (auto SI = FallBB.succ_begin(), SE = FallBB.succ_end(); SI != SE; ++SI) {
    BranchProbability SP =
        FallHasProbs
            ? FallBB.getSuccProbability(SI)
            : BranchProbability(1, std::max<unsigned>(1, FallBB.succ_size()));
    FallSuccs.push_back({*SI, SP});
  }
  PredBB.removeSuccessor(&FallBB);
  for (auto [Succ, SP] : FallSuccs) {
    BranchProbability Scaled = FallProb * SP;
    auto Existing = llvm::find(PredBB.successors(), Succ);
    if (Existing != PredBB.succ_end()) {
      if (HasProbs) {
        uint64_t SumN =
            static_cast<uint64_t>(
                PredBB.getSuccProbability(Existing).getNumerator()) +
            static_cast<uint64_t>(Scaled.getNumerator());
        uint32_t Clamped = static_cast<uint32_t>(
            std::min<uint64_t>(SumN, BranchProbability::getDenominator()));
        PredBB.setSuccProbability(Existing,
                                  BranchProbability::getRaw(Clamped));
      }
    } else if (HasProbs) {
      PredBB.addSuccessor(Succ, Scaled);
    } else {
      PredBB.addSuccessorWithoutProb(Succ);
    }
  }
  if (HasProbs && !PredBB.succ_empty())
    PredBB.normalizeSuccProbs();
}

static void eraseFoldedTrampolineBlock(MachineBasicBlock &DeadBB,
                                       MachineLoopInfo *MLI,
                                       IA64MachineFunctionInfo *IA64MFI) {
  while (!DeadBB.succ_empty())
    DeadBB.removeSuccessor(DeadBB.succ_begin());
  if (MLI && MLI->getLoopFor(&DeadBB))
    MLI->removeBlock(&DeadBB);
  if (IA64MFI)
    IA64MFI->eraseBlockFromScopeMap(&DeadBB);
  DeadBB.eraseFromParent();
}


bool IA64VLIWBundlerScheduler::foldEmptyBranchTrampolines() {
  if (OptNone || !EnableFoldEmptyTrampolines || !MRI.tracksLiveness() ||
      MF.size() < 2)
    return false;

  IA64MachineFunctionInfo *IA64MFI = MF.getInfo<IA64MachineFunctionInfo>();
  auto sameWinEHScope = [&](const MachineBasicBlock &A,
                            const MachineBasicBlock &B) -> bool {
    return ia64_vliw::sameWinEHScope(A, B, IA64MFI);
  };

  bool Changed = false;
  for (auto It = MF.begin(), End = MF.end(); It != End;) {
    MachineBasicBlock &PredBB = *It++;
    while (It != End) {
      MachineBasicBlock &FallBB = *It;
      if (PredBB.empty() || PredBB.hasEHPadSuccessor() ||
          !PredBB.isSuccessor(&FallBB) || FallBB.isEHPad() ||
          FallBB.isEHFuncletEntry() || FallBB.isEHScopeEntry() ||
          FallBB.isBeginSection() || FallBB.hasEHPadSuccessor() ||
          FallBB.getSectionID() != PredBB.getSectionID() ||
          !sameWinEHScope(PredBB, FallBB) ||
          FallBB.getAlignment() > Align(16) ||
          (MLI && MLI->isLoopHeader(&FallBB)))
        break;

      SmallVector<MachineInstr *, 4> Terms;
      MachineBasicBlock::iterator InsertBefore;
      bool HasUncondBr = false;
      bool HasReturn = false;
      if (!collectTrailingTerminators(PredBB, Terms, InsertBefore, HasUncondBr,
                                      HasReturn))
        break;
      if (Terms.empty() || HasUncondBr || Terms.size() >= Limits.MaxB)
        break;

      // Ensure none of PredBB's conditional branches target FallBB directly.
      bool TargetsFall = false;
      for (const MachineInstr *TMI : Terms) {
        if (TMI->isBranch() && TMI->getNumOperands() >= 1 &&
            TMI->getOperand(0).isMBB() &&
            TMI->getOperand(0).getMBB() == &FallBB) {
          TargetsFall = true;
          break;
        }
      }
      if (TargetsFall)
        break;

      // Collect all real instructions in FallBB: require strictly 1..2 direct
      // UnitB branches (no non-branch ops, no barriers/meta/FrameSetup/Destroy).
      SmallVector<MachineInstr *, 3> FallBrs;
      bool FallHasUncondBr = false;
      bool FallValid = true;
      for (MachineInstr &MI : FallBB) {
        if (MI.isDebugInstr() || MI.isKill())
          continue;
        if (MI.isMetaInstruction() || MI.isCFIInstruction() ||
            MI.isPosition() || MI.isEHLabel() || isHardRegionBarrier(MI) ||
            MI.getOpcode() == IA64::STOP ||
            MI.getOpcode() == IA64::STOP_TERM || FallHasUncondBr) {
          FallValid = false;
          break;
        }
        if (isPackableDirectUnitBBranch(MI) &&
            FallBrs.size() < Limits.MaxB) {
          if (extractInstQP(MI) == IA64::P0)
            FallHasUncondBr = true;
          FallBrs.push_back(&MI);
        } else {
          FallValid = false;
          break;
        }
      }
      if (!FallValid || FallBrs.empty() ||
          Terms.size() + FallBrs.size() > Limits.MaxB ||
          !verifyBranchOnlyBlockSuccessors(FallBB, FallBrs, FallHasUncondBr, MF))
        break;

      const bool SinglePredErasable =
          (FallBB.pred_size() == 1 && !FallBB.hasAddressTaken() &&
           !FallBB.isInlineAsmBrIndirectTarget());

      if (SinglePredErasable) {
        // Case 1: Single-predecessor fallthrough 1..2-branch block (uncond or
        // cond): splice directly into PredBB so all branches pack into one
        // .mbb/.bbb cycle and delete FallBB cleanly.
        MachineBasicBlock::iterator InsertPos =
            std::next(Terms.back()->getIterator());
        for (MachineInstr *BrMI : FallBrs) {
          for (MachineOperand &MO : BrMI->operands()) {
            if (MO.isReg() && MO.isUse())
              MO.setIsKill(false);
          }
          PredBB.splice(InsertPos, &FallBB, BrMI->getIterator());
        }
        replaceFallthroughSuccessor(PredBB, FallBB);
        ++It; // Advance past FallBB before erasing it.
        eraseFoldedTrampolineBlock(FallBB, MLI, IA64MFI);
        fixupKillsPredicatedSafe(PredBB, MRI, TRI);
        noteEmptyTrampolinesFolded();
        CFGChanged = true;
        Changed = true;
        // Loop to inspect the new layout successor of PredBB for 3-way cascades.
        continue;
      }

      // Case 2: Shared (pred_size >= 2) 1-op unconditional trampoline: clone
      // `br.cond TargetBB` directly into PredBB's trailing branch slot so
      // fallthrough execution packs into .mbb/.bbb (0 extra SGs).
      if (FallBrs.size() == 1 && FallHasUncondBr && FallBB.succ_size() == 1) {
        MachineInstr *SoleBr = FallBrs[0];
        MachineInstr *CloneBr = MF.CloneMachineInstr(SoleBr);
        for (MachineOperand &MO : CloneBr->operands()) {
          if (MO.isReg() && MO.isUse())
            MO.setIsKill(false);
        }
        PredBB.insert(std::next(Terms.back()->getIterator()), CloneBr);
        replaceFallthroughSuccessor(PredBB, FallBB);
        fixupKillsPredicatedSafe(PredBB, MRI, TRI);
        noteEmptyTrampolinesFolded();
        CFGChanged = true;
        Changed = true;
      }
      break;
    }
  }
  return Changed;
}

bool IA64VLIWBundlerScheduler::foldEarlyExitBranchAndCountedLoops(
    const DenseMap<MachineBasicBlock *, CoIssuedCallRecord> &CoIssuedCalls,
    const DenseMap<const MachineBasicBlock *, GRNaTMask> *EntryGRNaT,
    bool HasAnyControlSpecGR, bool HasAnyControlSpecFP) {
  if (OptNone || !EnableFoldEmptyTrampolines || !MRI.tracksLiveness() ||
      MF.size() < 2)
    return false;

  IA64MachineFunctionInfo *IA64MFI = MF.getInfo<IA64MachineFunctionInfo>();
  auto sameWinEHScope = [&](const MachineBasicBlock &A,
                            const MachineBasicBlock &B) -> bool {
    return ia64_vliw::sameWinEHScope(A, B, IA64MFI);
  };

  SmallPtrSet<const MachineBasicBlock *, 16> BlockedBBs;
  for (const auto &[Pred, Rec] : CoIssuedCalls) {
    BlockedBBs.insert(Pred);
    if (Rec.FallBB)
      BlockedBBs.insert(Rec.FallBB);
  }

  auto isRegLiveInMBB = [&](const MachineBasicBlock &B, MCRegister Reg) -> bool {
    for (const auto &LI : B.liveins()) {
      if (TRI.regsOverlap(LI.PhysReg, Reg))
        return true;
    }
    return false;
  };

  // Inspect a single-predecessor branch/br.cloop-only successor block.
  struct BranchOnlyInfo {
    bool Valid = false;
    bool IsCloop = false;
    bool EndsWithUncondBr = false;
    SmallVector<MachineInstr *, 2> Branches;
  };
  auto classifyBranchOrCloopOnlyBB =
      [&](MachineBasicBlock &BB, bool AllowRegularBranches) -> BranchOnlyInfo {
    BranchOnlyInfo Info;
    for (MachineInstr &MI : BB) {
      if (MI.isDebugInstr() || MI.isKill())
        continue;
      if (MI.isMetaInstruction() || MI.isCFIInstruction() || MI.isPosition() ||
          MI.isEHLabel() || isHardRegionBarrier(MI) ||
          MI.getOpcode() == IA64::STOP || MI.getOpcode() == IA64::STOP_TERM ||
          Info.EndsWithUncondBr)
        return {};
      if (isPackableCountedLoopBranch(MI)) {
        if (!Info.Branches.empty())
          return {};
        Info.IsCloop = true;
        Info.Branches.push_back(&MI);
      } else if (isPackableDirectUnitBBranch(MI)) {
        const bool IsUncond = (extractInstQP(MI) == IA64::P0);
        if (Info.IsCloop) {
          // Only allow a single trailing unpredicated exit branch after br.cloop.
          if (!IsUncond || Info.Branches.size() != 1)
            return {};
          Info.EndsWithUncondBr = true;
          Info.Branches.push_back(&MI);
        } else {
          if (!AllowRegularBranches || Info.Branches.size() >= Limits.MaxB)
            return {};
          if (IsUncond)
            Info.EndsWithUncondBr = true;
          Info.Branches.push_back(&MI);
        }
      } else {
        return {};
      }
    }
    if (Info.Branches.empty())
      return {};
    if (!verifyBranchOnlyBlockSuccessors(BB, Info.Branches,
                                         Info.EndsWithUncondBr, MF))
      return {};
    Info.Valid = true;
    return Info;
  };

  auto isCandidateTargetBB = [&](const MachineBasicBlock &PredBB,
                                 const MachineBasicBlock &TgtBB) -> bool {
    return &TgtBB != &PredBB && &TgtBB != &MF.front() &&
           TgtBB.pred_size() == 1 && !BlockedBBs.contains(&TgtBB) &&
           !TgtBB.hasAddressTaken() && !TgtBB.isInlineAsmBrIndirectTarget() &&
           !TgtBB.isEHPad() && !TgtBB.isEHFuncletEntry() &&
           !TgtBB.isEHScopeEntry() && !TgtBB.isBeginSection() &&
           !TgtBB.hasEHPadSuccessor() &&
           TgtBB.getSectionID() == PredBB.getSectionID() &&
           sameWinEHScope(PredBB, TgtBB) &&
           TgtBB.getAlignment() <= Align(16) &&
           !(MLI && MLI->isLoopHeader(&TgtBB));
  };

  // Obtain an exact complement predicate for P (either an already-live
  // complement predicate CompP from the defining dual-complement compare, or
  // by swapping Op0 <-> Op1 of a single-use dead-complement compare).
  auto findOrInvertPredForBranch =
      [&](MachineBasicBlock &PredBB, MachineInstr &CondBr, MCRegister P,
          const MachineBasicBlock &NextBB, const MachineBasicBlock &ExitBB,
          MachineInstr *&OutSwapCmp, MachineInstr *&OutClearDeadCmp,
          MCRegister &OutInvP) -> bool {
    OutSwapCmp = nullptr;
    OutClearDeadCmp = nullptr;
    OutInvP = MCRegister();

    bool SawEarlierReadOfP = false;
    MachineBasicBlock::iterator DefIt(CondBr);
    while (DefIt != PredBB.begin()) {
      --DefIt;
      if (isTransparentMeta(*DefIt))
        continue;
      if (DefIt->isCall() || DefIt->isInlineAsm() || DefIt->isBundle() ||
          TII.isPredicateBarrier(*DefIt))
        return false;
      if (!DefIt->modifiesRegister(P, &TRI)) {
        if (DefIt->readsRegister(P, &TRI))
          SawEarlierReadOfP = true;
        continue;
      }

      if (!IA64InstrInfo::isDualComplementCompare(*DefIt) ||
          extractInstQP(*DefIt) != IA64::P0 || DefIt->getNumOperands() < 2 ||
          !DefIt->getOperand(0).isReg() || !DefIt->getOperand(1).isReg() ||
          !DefIt->getOperand(0).getReg().isPhysical() ||
          !DefIt->getOperand(1).getReg().isPhysical())
        return false;

      // Guard against NaT / NaTVal inputs where both predicates clear to 0.
      // Because `setf.*` converts a NaT GR into a NaTVal FR, reject FP
      // compares whenever either FP or GR control speculation exists in MF.
      if (IA64::isFP(DefIt->getDesc().TSFlags)) {
        if (HasAnyControlSpecFP || HasAnyControlSpecGR)
          return false;
      } else if (HasAnyControlSpecGR) {
        for (unsigned I = 2, E = DefIt->getNumOperands(); I < E; ++I) {
          const MachineOperand &MO = DefIt->getOperand(I);
          if (!MO.isReg() || MO.isDef() || MO.isImplicit() ||
              !MO.getReg().isPhysical() ||
              !IA64::GRRegClass.contains(MO.getReg()) ||
              MO.getReg() == IA64::R0)
            continue;
          if (!isGRProvenNonNaTAt(PredBB, DefIt, MO.getReg().asMCReg(), TRI,
                                  EntryGRNaT))
            return false;
        }
      }

      MCRegister Op0 = DefIt->getOperand(0).getReg().asMCReg();
      MCRegister Op1 = DefIt->getOperand(1).getReg().asMCReg();
      if (Op0 != P && Op1 != P)
        return false;
      MCRegister Other = (Op0 == P) ? Op1 : Op0;

      // Option 1: Reuse existing live complement predicate CompP unmodified.
      if (Other >= IA64::P1 && Other <= IA64::P63 && Other != P) {
        bool CompClobbered = false;
        for (auto Fwd = std::next(DefIt);
             Fwd != MachineBasicBlock::iterator(CondBr); ++Fwd) {
          if (isTransparentMeta(*Fwd))
            continue;
          if (Fwd->isCall() || Fwd->isInlineAsm() || Fwd->isBundle() ||
              TII.isPredicateBarrier(*Fwd) ||
              Fwd->modifiesRegister(Other, &TRI)) {
            CompClobbered = true;
            break;
          }
        }
        if (!CompClobbered) {
          OutClearDeadCmp = &*DefIt;
          OutInvP = Other;
          return true;
        }
        return false;
      }

      // Option 2: Swap (P, P0) <-> (P0, P) when P is strictly single-use dead.
      if (Other == IA64::P0 && !SawEarlierReadOfP &&
          !isRegLiveInMBB(ExitBB, P)) {
        for (const MachineInstr &NMI : NextBB) {
          if (!isTransparentMeta(NMI) && NMI.readsRegister(P, &TRI))
            return false;
        }
        for (const MachineBasicBlock *Succ : NextBB.successors()) {
          if (isRegLiveInMBB(*Succ, P))
            return false;
        }
        OutSwapCmp = &*DefIt;
        OutInvP = P;
        return true;
      }
      return false;
    }
    return false;
  };

  bool Changed = false;
  for (auto It = MF.begin(), End = MF.end(); It != End;) {
    MachineBasicBlock &PredBB = *It++;
    if (PredBB.empty() || PredBB.hasEHPadSuccessor() ||
        BlockedBBs.contains(&PredBB))
      continue;

    SmallVector<MachineInstr *, 4> Terms;
    MachineBasicBlock::iterator InsertBefore;
    bool HasUncondBr = false;
    bool HasReturn = false;
    if (!collectTrailingTerminators(PredBB, Terms, InsertBefore, HasUncondBr,
                                    HasReturn))
      continue;
    if (Terms.empty() || HasReturn)
      continue;

    // Pattern A: Fallthrough `br.cloop` co-issue.
    //   `PredBB: ...; (p) br.cond ExitBB` falling through to single-pred
    //   `FallBB: br.cloop Header [; br.cond LoopExitBB]`
    // Packs `(p) br.cond ExitBB` (Slot 1) + `br.cloop Header` (Slot 2) into one
    // `.mbb` bundle inside the hot loop (zero duplication of `br.cloop`).
    if (!HasUncondBr && Terms.size() < Limits.MaxB && It != End) {
      MachineBasicBlock &FallBB = *It;
      if (PredBB.isSuccessor(&FallBB) && isCandidateTargetBB(PredBB, FallBB)) {
        bool TargetsFall = false;
        for (const MachineInstr *TMI : Terms) {
          if (TMI->isBranch() && TMI->getNumOperands() >= 1 &&
              TMI->getOperand(0).isMBB() &&
              TMI->getOperand(0).getMBB() == &FallBB) {
            TargetsFall = true;
            break;
          }
        }
        if (!TargetsFall) {
          BranchOnlyInfo Info =
              classifyBranchOrCloopOnlyBB(FallBB, /*AllowRegularBranches=*/false);
          if (Info.Valid && Info.IsCloop &&
              (!MLI || MLI->getLoopFor(&PredBB) == MLI->getLoopFor(&FallBB))) {
            MachineBasicBlock::iterator InsertPos =
                std::next(Terms.back()->getIterator());
            for (MachineInstr *BrMI : Info.Branches) {
              for (MachineOperand &MO : BrMI->operands()) {
                if (MO.isReg() && MO.isUse())
                  MO.setIsKill(false);
              }
              PredBB.splice(InsertPos, &FallBB, BrMI->getIterator());
            }
            replaceFallthroughSuccessor(PredBB, FallBB);
            ++It; // Advance past FallBB before erasing it.
            eraseFoldedTrampolineBlock(FallBB, MLI, IA64MFI);
            fixupKillsPredicatedSafe(PredBB, MRI, TRI);
            noteEarlyExitCountedLoopsFolded();
            CFGChanged = true;
            Changed = true;
            continue;
          }
        }
      }
    }

    // Pattern B: Jump-over-exit branch inversion.
    //   `PredBB: ...; (p) br.cond NextBB; br.cond ExitBB`
    //   `NextBB: br.cloop Header [; br.cond LoopExitBB]`
    //     OR `NextBB: (p2) br.cond T2 [; br.cond T3]`
    // Inverted to:
    //   `PredBB: ...; (~p) br.cond ExitBB; <NextBB branches>`
    // Eliminates both the unconditional `br.cond ExitBB` and the standalone
    // 1-op `br.cloop` / `(p2) br.cond` block so both co-issue in `.mbb`/`.bbb`!
    if (HasUncondBr && Terms.size() == 2 &&
        isPackableDirectUnitBBranch(*Terms[0]) &&
        isPackableDirectUnitBBranch(*Terms[1]) &&
        Terms[0]->findFirstPredOperandIdx() >= 0 &&
        extractInstQP(*Terms[1]) == IA64::P0) {
      MCRegister P = extractInstQP(*Terms[0]);
      if (P < IA64::P1 || P > IA64::P63)
        continue;
      MachineBasicBlock *NextBB = Terms[0]->getOperand(0).getMBB();
      MachineBasicBlock *ExitBB = Terms[1]->getOperand(0).getMBB();
      if (!NextBB || !ExitBB || NextBB == ExitBB ||
          !PredBB.isSuccessor(NextBB) || !isCandidateTargetBB(PredBB, *NextBB))
        continue;

      // Ensure no other instruction in PredBB references NextBB.
      bool HasOtherRef = false;
      for (const MachineInstr &PMI : PredBB) {
        if (&PMI == Terms[0])
          continue;
        for (const MachineOperand &MO : PMI.operands()) {
          if (MO.isMBB() && MO.getMBB() == NextBB) {
            HasOtherRef = true;
            break;
          }
        }
        if (HasOtherRef)
          break;
      }
      if (HasOtherRef)
        continue;

      BranchOnlyInfo Info =
          classifyBranchOrCloopOnlyBB(*NextBB, /*AllowRegularBranches=*/true);
      if (!Info.Valid)
        continue;
      if (Info.IsCloop && MLI &&
          MLI->getLoopFor(&PredBB) != MLI->getLoopFor(NextBB))
        continue;
      if (!Info.IsCloop && 1U + Info.Branches.size() > Limits.MaxB)
        continue;
      if (!Info.EndsWithUncondBr && !PredBB.isLayoutSuccessor(NextBB))
        continue;

      MachineInstr *SwapCmp = nullptr;
      MachineInstr *ClearDeadCmp = nullptr;
      MCRegister InvP;
      if (!findOrInvertPredForBranch(PredBB, *Terms[0], P, *NextBB, *ExitBB,
                                     SwapCmp, ClearDeadCmp, InvP))
        continue;

      if (SwapCmp) {
        MachineOperand &MO0 = SwapCmp->getOperand(0);
        MachineOperand &MO1 = SwapCmp->getOperand(1);
        MCRegister R0 = MO0.getReg().asMCReg();
        MCRegister R1 = MO1.getReg().asMCReg();
        MO0.setReg(R1);
        MO1.setReg(R0);
        MO0.setIsDead(R1 == IA64::P0);
        MO1.setIsDead(R0 == IA64::P0);
      } else if (ClearDeadCmp) {
        for (unsigned OpIdx = 0; OpIdx < 2; ++OpIdx) {
          MachineOperand &MO = ClearDeadCmp->getOperand(OpIdx);
          if (MO.isReg() && MO.isDef() && MO.getReg() == InvP)
            MO.setIsDead(false);
        }
      }

      Terms[0]->getOperand(0).setMBB(ExitBB);
      int PIdx = Terms[0]->findFirstPredOperandIdx();
      Terms[0]->getOperand(PIdx).setReg(InvP);
      Terms[0]->getOperand(PIdx).setIsKill(false);
      Terms[0]->getOperand(PIdx).setIsUndef(false);
      Terms[1]->eraseFromParent();

      MachineBasicBlock::iterator InsertPos =
          std::next(Terms[0]->getIterator());
      for (MachineInstr *BrMI : Info.Branches) {
        for (MachineOperand &MO : BrMI->operands()) {
          if (MO.isReg() && MO.isUse())
            MO.setIsKill(false);
        }
        PredBB.splice(InsertPos, NextBB, BrMI->getIterator());
      }
      replaceFallthroughSuccessor(PredBB, *NextBB);
      if (It != End && &*It == NextBB)
        ++It;
      eraseFoldedTrampolineBlock(*NextBB, MLI, IA64MFI);
      fixupKillsPredicatedSafe(PredBB, MRI, TRI);
      noteEarlyExitCountedLoopsFolded();
      CFGChanged = true;
      Changed = true;
    }
  }

  return Changed;
}

bool IA64VLIWBundlerScheduler::foldLeafReturns() {
  if (OptNone || !EnableLeafReturnFold || !MRI.tracksLiveness() ||
      MF.size() < 2)
    return false;

  const MachineFrameInfo &MFI = MF.getFrameInfo();
  IA64MachineFunctionInfo *IA64MFI = MF.getInfo<IA64MachineFunctionInfo>();
  // Restrict strictly to zero-frame functions so SCRA unwind `.restore sp`
  // epilogue tracking is never perturbed.
  if (MFI.hasVarSizedObjects() || MFI.getStackSize() > 0 ||
      (IA64MFI && IA64MFI->getFixedFrameSize() > 0) ||
      MF.getSubtarget().getFrameLowering()->hasFP(MF))
    return false;

  auto sameWinEHScope = [&](const MachineBasicBlock &A,
                            const MachineBasicBlock &B) -> bool {
    return ia64_vliw::sameWinEHScope(A, B, IA64MFI);
  };

  auto isPredTailSafeForLeafRet =
      [&](const MachineBasicBlock &PredBB,
          MachineBasicBlock::iterator InsertBefore) -> bool {
    for (auto Back = InsertBefore; Back != PredBB.begin();) {
      --Back;
      const MachineInstr &MI = *Back;
      if (isTransparentMeta(MI))
        continue;
      if (MI.getFlag(MachineInstr::FrameSetup) && MI.isCall())
        return false;
      if (isHardRegionBarrier(MI) || MI.getOpcode() == IA64::STOP ||
          MI.getOpcode() == IA64::STOP_TERM ||
          (MI.isCall() && !MI.isTerminator()))
        break;
      if (MI.getFlag(MachineInstr::FrameDestroy))
        return false;
    }
    return true;
  };

  auto buildFoldedRet = [&](MachineBasicBlock &PredBB,
                            MachineBasicBlock::iterator InsertPos,
                            const DebugLoc &DL, MCRegister QP,
                            const MachineInstr &OrigRet,
                            bool PreferTakenHint) {
    unsigned RetOpc = IA64::BR_RET_SPTK_MANY;
    if (QP != IA64::P0)
      RetOpc = PreferTakenHint ? IA64::BR_RET_DPTK_MANY
                               : IA64::BR_RET_DPNT_MANY;
    const MCInstrDesc &NewDesc = TII.get(RetOpc);
    auto NewRet = BuildMI(PredBB, InsertPos, DL, NewDesc)
                      .addReg(IA64::B0)
                      .addReg(QP);
    // Copy extra implicit operands (e.g. return-value regs $r8/$f8) without
    // duplicating TableGen-implicit uses/defs already added by BuildMI (such
    // as $ar64).
    const unsigned ExtraStart =
        static_cast<unsigned>(OrigRet.getDesc().getNumOperands() +
                              OrigRet.getDesc().implicit_defs().size() +
                              OrigRet.getDesc().implicit_uses().size());
    for (unsigned OpI = ExtraStart, OpE = OrigRet.getNumOperands();
         OpI < OpE; ++OpI) {
      MachineOperand MO = OrigRet.getOperand(OpI);
      if (MO.isReg() && MO.isUse())
        MO.setIsKill(false);
      NewRet.add(MO);
    }
  };

  const SmallSet<MCRegister, 32> CSRSet = collectCSRSet(MF, TRI);
  const SmallSet<MCRegister, 32> GlobalSaveRegs =
      collectGlobalSaveRegs(IA64MFI);
  bool Changed = false;
  SmallVector<MachineBasicBlock *, 8> DeadRetBBs;

  for (MachineBasicBlock &LeafRetBB : MF) {
    if (&LeafRetBB == &MF.front() || LeafRetBB.empty() ||
        !LeafRetBB.succ_empty() || LeafRetBB.pred_empty() ||
        LeafRetBB.isEHPad() || LeafRetBB.isEHFuncletEntry() ||
        LeafRetBB.isEHScopeEntry() || LeafRetBB.isBeginSection() ||
        (MLI && MLI->getLoopFor(&LeafRetBB)))
      continue;

    // Validate LeafRetBB as either:
    //  1. A pure single-instruction unpredicated `br.ret b0`, OR
    //  2. A 2-instruction constant-return leaf block (`adds/addl/mov rD = imm, r0`
    //     writing a single non-reserved GR/FR from hardwired constants, followed
    //     by unpredicated `br.ret b0`).
    const MachineInstr *DefMI = nullptr;
    MCRegister ConstDstReg;
    const MachineInstr *RetMI = nullptr;
    bool ValidLeafRet = true;
    for (const MachineInstr &MI : LeafRetBB) {
      if (MI.isDebugInstr() || MI.isKill())
        continue;
      if (RetMI || MI.isMetaInstruction() || MI.isCFIInstruction() ||
          MI.isPosition() || MI.isEHLabel() || isHardRegionBarrier(MI) ||
          MI.getOpcode() == IA64::STOP || MI.getOpcode() == IA64::STOP_TERM ||
          MI.getFlag(MachineInstr::FrameSetup) ||
          MI.getFlag(MachineInstr::FrameDestroy) || MI.isPseudo() ||
          MI.isBundle() || MI.isInlineAsm()) {
        ValidLeafRet = false;
        break;
      }
      const uint64_t TS = MI.getDesc().TSFlags;
      if (MI.isReturn() && !MI.isCall() && MI.getOpcode() != IA64::RFI &&
          IA64::getUnitKind(TS) == IA64::UnitB &&
          extractInstQP(MI) == IA64::P0 && !IA64::isPlaceFirst(TS) &&
          !IA64::isPlaceLast(TS) && !IA64::isPlaceSlot2(TS) &&
          (TS & (IA64::TSFlagsPlaceStopBefore | IA64::TSFlagsPlaceStopAfter)) ==
              0 &&
          IA64::isPredicableTS(TS) && MI.findFirstPredOperandIdx() >= 0 &&
          MI.getNumOperands() >= 2 && MI.getOperand(0).isReg() &&
          MI.getOperand(0).getReg() == IA64::B0) {
        RetMI = &MI;
      } else if (!DefMI && !MI.isBranch() && !MI.isCall() && !MI.isReturn() &&
                 !MI.isTerminator() && !MI.isCompare() && !MI.mayLoadOrStore() &&
                 !MI.hasUnmodeledSideEffects() &&
                 !isChkSPseudoOpc(MI.getOpcode()) &&
                 IA64::getCheckKind(TS) == IA64::Check_None &&
                 extractInstQP(MI) == IA64::P0 &&
                 getPostRAHoistSlotCost(MI) == 1 &&
                 !IA64::isPlaceFirst(TS) && !IA64::isPlaceLast(TS) &&
                 !IA64::isPlaceSlot2(TS) &&
                 (TS & (IA64::TSFlagsPlaceStopBefore |
                        IA64::TSFlagsPlaceStopAfter)) == 0 &&
                 (IA64::getUnitKind(TS) == IA64::UnitA ||
                  IA64::getUnitKind(TS) == IA64::UnitM ||
                  IA64::getUnitKind(TS) == IA64::UnitI)) {
        MCRegister Dst;
        bool DefValid = true;
        for (const MachineOperand &MO : MI.operands()) {
          if (MO.isRegMask()) {
            DefValid = false;
            break;
          }
          if (!MO.isReg())
            continue;
          if (!MO.getReg().isPhysical()) {
            DefValid = false;
            break;
          }
          MCRegister R = MO.getReg().asMCReg();
          if (MO.isDef()) {
            if (isConstantHardwiredReg(R) || MRI.isReserved(R) ||
                R == IA64::R1 || R == IA64::R12 || R == IA64::R13 ||
                CSRSet.contains(R) ||
                !(IA64::GRRegClass.contains(R) ||
                  IA64::FRRegClass.contains(R)) ||
                Dst.isValid()) {
              DefValid = false;
              break;
            }
            Dst = R;
          } else if (!MO.isUndef() || !MO.isImplicit()) {
            if (!isConstantHardwiredReg(R)) {
              DefValid = false;
              break;
            }
          }
        }
        if (DefValid && Dst.isValid()) {
          DefMI = &MI;
          ConstDstReg = Dst;
        } else {
          ValidLeafRet = false;
          break;
        }
      } else {
        ValidLeafRet = false;
        break;
      }
    }
    if (!ValidLeafRet || !RetMI)
      continue;

    // Phase A: Fold taken direct branches `(p) br.cond LeafRetBB` (and uncond
    // `br.cond LeafRetBB`) directly into `(p) br.ret b0` (plus unpredicated
    // constant-return materialization when ConstDstReg is dead on all other
    // exits).
    SmallVector<MachineBasicBlock *, 8> Preds;
    SmallPtrSet<MachineBasicBlock *, 8> SeenPreds;
    for (MachineBasicBlock *P : LeafRetBB.predecessors()) {
      if (SeenPreds.insert(P).second)
        Preds.push_back(P);
    }

    for (MachineBasicBlock *PredBB : Preds) {
      if (!PredBB || PredBB == &LeafRetBB || PredBB->empty() ||
          PredBB->hasEHPadSuccessor() ||
          PredBB->getSectionID() != LeafRetBB.getSectionID() ||
          !sameWinEHScope(*PredBB, LeafRetBB))
        continue;

      SmallVector<MachineInstr *, 4> Terms;
      MachineBasicBlock::iterator InsertBefore;
      bool HasUncondBr = false;
      bool HasReturn = false;
      if (!collectTrailingTerminators(*PredBB, Terms, InsertBefore, HasUncondBr,
                                      HasReturn))
        continue;
      if (Terms.empty())
        continue;
      if (!HasUncondBr && PredBB->isLayoutSuccessor(&LeafRetBB))
        continue;
      if (!isPredTailSafeForLeafRet(*PredBB, InsertBefore))
        continue;

      SmallVector<MachineInstr *, 4> MatchedBrs;
      SmallPtrSet<const MachineInstr *, 4> MatchedSet;
      for (MachineInstr *TMI : Terms) {
        if (TMI->isBranch() && !TMI->isReturn() && !TMI->isCall() &&
            !TMI->isIndirectBranch() && TMI->getNumOperands() >= 1 &&
            TMI->getOperand(0).isMBB() &&
            TMI->getOperand(0).getMBB() == &LeafRetBB) {
          MatchedBrs.push_back(TMI);
          MatchedSet.insert(TMI);
        }
      }
      if (MatchedBrs.empty())
        continue;

      // Preserve Pattern 2 fallthrough call co-issue (`(p) br.call | br.cond`)
      // when Terms[0] branches to a layout-adjacent FallBB starting with a
      // predicable `br.call` and Terms[1] is the unconditional jump to
      // LeafRetBB: replacing Terms[1] with `br.ret b0` would introduce a `b0`
      // RAW hazard preventing `(p) br.call` and `br.ret` from co-issuing.
      if (EnablePostRABranchCallCoIssue && HasUncondBr && Terms.size() == 2 &&
          MatchedBrs.size() == 1 && MatchedBrs[0] == Terms[1] &&
          Terms[0]->isBranch() && extractInstQP(*Terms[0]) != IA64::P0 &&
          Terms[0]->getNumOperands() >= 1 && Terms[0]->getOperand(0).isMBB()) {
        MachineBasicBlock *AltBB = Terms[0]->getOperand(0).getMBB();
        if (AltBB && AltBB != &LeafRetBB && PredBB->isLayoutSuccessor(AltBB) &&
            AltBB->pred_size() == 1 && !AltBB->hasEHPadSuccessor()) {
          bool AltStartsWithPredCall = false;
          for (const MachineInstr &AMI : *AltBB) {
            if (AMI.isDebugInstr() || AMI.isKill())
              continue;
            if (AMI.isMetaInstruction() || isHardRegionBarrier(AMI) ||
                AMI.getOpcode() == IA64::STOP ||
                AMI.getOpcode() == IA64::STOP_TERM)
              break;
            if (AMI.isCall() && !AMI.isReturn() && !AMI.isTerminator() &&
                !AMI.isPseudo() &&
                IA64::getUnitKind(AMI.getDesc().TSFlags) == IA64::UnitB &&
                extractInstQP(AMI) == IA64::P0 &&
                IA64::isPredicableTS(AMI.getDesc().TSFlags) &&
                AMI.findFirstPredOperandIdx() >= 0) {
              AltStartsWithPredCall = true;
              break;
            }
            if (AMI.mayLoadOrStore() || AMI.isBranch() || AMI.isReturn() ||
                AMI.isTerminator() || AMI.isPseudo())
              break;
          }
          if (AltStartsWithPredCall)
            continue;
        }
      }

      // Ensure no other instruction in PredBB references LeafRetBB.
      bool HasOtherRef = false;
      for (const MachineInstr &PMI : *PredBB) {
        if (MatchedSet.contains(&PMI))
          continue;
        for (const MachineOperand &MO : PMI.operands()) {
          if (MO.isMBB() && MO.getMBB() == &LeafRetBB) {
            HasOtherRef = true;
            break;
          }
        }
        if (HasOtherRef)
          break;
      }
      if (HasOtherRef)
        continue;

      if (DefMI) {
        // For 2-op constant-return blocks, require ConstDstReg to be dead on
        // every other exit of PredBB, untouched by PredBB's terminators, not
        // modified in PredBB's final scheduling region (zero WAW latency), and
        // absorbable into an existing open slot of PredBB (zero added cycles).
        LivePhysRegs OtherExitLive(TRI);
        populateOtherExitLive(*PredBB, LeafRetBB, Terms, CSRSet, OtherExitLive);
        if (OtherExitLive.contains(ConstDstReg))
          continue;
        bool TermTouchesDst = false;
        for (const MachineInstr *TMI : Terms) {
          if (TMI->readsRegister(ConstDstReg, &TRI) ||
              TMI->modifiesRegister(ConstDstReg, &TRI)) {
            TermTouchesDst = true;
            break;
          }
        }
        if (TermTouchesDst)
          continue;
        PredTailSummary P(TRI);
        if (!analyzePredTailSummary(*PredBB, TII, TRI, SchedModel, IA64MFI,
                                    GlobalSaveRegs, /*ReservedCallSlots=*/0,
                                    P) ||
            P.TailHasFrameSetup || P.TailHasFrameDestroy || P.OpenSlots == 0 ||
            P.ForbiddenDefs.contains(ConstDstReg) ||
            !P.PredTailDefs.available(ConstDstReg))
          continue;
        if (IA64::getSlotClass(DefMI->getDesc().TSFlags) == IA64::SlotI0Only &&
            P.UsedI0Only >= P.PredCycles)
          continue;
        bool TailTouchesDst = false;
        for (const MachineInstr *TMI : P.TailInsts) {
          if (TMI->modifiesRegister(ConstDstReg, &TRI) ||
              TMI->readsRegister(ConstDstReg, &TRI)) {
            TailTouchesDst = true;
            break;
          }
        }
        if (TailTouchesDst)
          continue;

        MachineInstr *CloneDef = MF.CloneMachineInstr(DefMI);
        for (MachineOperand &MO : CloneDef->operands()) {
          if (MO.isReg() && MO.isUse())
            MO.setIsKill(false);
        }
        PredBB->insert(InsertBefore, CloneDef);
      }

      const bool PreferTakenHint =
          MBPI &&
          MBPI->getEdgeProbability(PredBB, &LeafRetBB) >
              BranchProbability(1, 2);
      for (MachineInstr *BrMI : MatchedBrs) {
        MCRegister QP = extractInstQP(*BrMI);
        buildFoldedRet(*PredBB, BrMI->getIterator(), BrMI->getDebugLoc(), QP,
                       *RetMI, PreferTakenHint);
        BrMI->eraseFromParent();
        noteLeafReturnsFolded();
      }
      while (PredBB->isSuccessor(&LeafRetBB))
        PredBB->removeSuccessor(&LeafRetBB);
      fixupKillsPredicatedSafe(*PredBB, MRI, TRI);
      CFGChanged = true;
      Changed = true;
    }

    // Phase B: If LeafRetBB (pure 1-op br.ret) now has a single predecessor
    // that ends in 1..2 conditional branches and falls through directly to
    // LeafRetBB, append `br.ret b0` to PredBB so both pack into one
    // `.mbb`/`.bbb` cycle and LeafRetBB is deleted cleanly.
    if (!DefMI && LeafRetBB.pred_size() == 1) {
      MachineBasicBlock *PredBB = *LeafRetBB.pred_begin();
      if (PredBB && PredBB != &LeafRetBB && !PredBB->empty() &&
          !PredBB->hasEHPadSuccessor() &&
          PredBB->getSectionID() == LeafRetBB.getSectionID() &&
          sameWinEHScope(*PredBB, LeafRetBB) &&
          PredBB->isLayoutSuccessor(&LeafRetBB)) {
        SmallVector<MachineInstr *, 4> Terms;
        MachineBasicBlock::iterator InsertBefore;
        bool HasUncondBr = false;
        bool HasReturn = false;
        if (collectTrailingTerminators(*PredBB, Terms, InsertBefore,
                                       HasUncondBr, HasReturn) &&
            !Terms.empty() && Terms.size() < Limits.MaxB && !HasUncondBr &&
            !HasReturn && isPredTailSafeForLeafRet(*PredBB, InsertBefore)) {
          bool AnyRefToLeaf = false;
          for (const MachineInstr &PMI : *PredBB) {
            for (const MachineOperand &MO : PMI.operands()) {
              if (MO.isMBB() && MO.getMBB() == &LeafRetBB) {
                AnyRefToLeaf = true;
                break;
              }
            }
            if (AnyRefToLeaf)
              break;
          }
          if (!AnyRefToLeaf) {
            // Final preEmit2 pass invariant: analyzeBranch treats BR_RET_* as
            // unanalyzable and collectTrailingTerminators keys off qp == P0,
            // so appending an unpredicated br.ret after conditional branches
            // is safe even when a conditional target becomes layout-adjacent.
            buildFoldedRet(*PredBB, std::next(Terms.back()->getIterator()),
                           Terms.back()->getDebugLoc(), IA64::P0, *RetMI,
                           /*PreferTakenHint=*/false);
            while (PredBB->isSuccessor(&LeafRetBB))
              PredBB->removeSuccessor(&LeafRetBB);
            fixupKillsPredicatedSafe(*PredBB, MRI, TRI);
            noteLeafReturnsFolded();
            CFGChanged = true;
            Changed = true;
          }
        }
      }
    }

    if (LeafRetBB.pred_empty() && !LeafRetBB.hasAddressTaken() &&
        !LeafRetBB.isInlineAsmBrIndirectTarget())
      DeadRetBBs.push_back(&LeafRetBB);
  }

  for (MachineBasicBlock *DeadBB : DeadRetBBs) {
    assert((!MLI || !MLI->getLoopFor(DeadBB)) &&
           "Leaf return block must not belong to a loop");
    if (IA64MFI)
      IA64MFI->eraseBlockFromScopeMap(DeadBB);
    DeadBB->eraseFromParent();
  }

  return Changed;
}

bool IA64VLIWBundlerScheduler::preHoistEpilogueRestores(
    bool HasInlineAsm, bool HasBodyWholePROp) {
  if (OptNone || !EnableEpilogueRestoreHoist || !MRI.tracksLiveness() ||
      MF.size() < 2)
    return false;

  const IA64MachineFunctionInfo *IA64MFI =
      MF.getInfo<IA64MachineFunctionInfo>();
  if (!IA64MFI)
    return false;

  const BitVector Pristines = MF.getFrameInfo().getPristineRegs(MF);
  const SmallSet<MCRegister, 32> CSRSet = collectCSRSet(MF, TRI);
  const SmallSet<MCRegister, 32> GlobalSaveRegs = collectGlobalSaveRegs(IA64MFI);
  const bool HasRotSWP = IA64MFI->getHasRotatingSWP();

  auto sameWinEHScope = [&](const MachineBasicBlock &A,
                            const MachineBasicBlock &B) -> bool {
    return ia64_vliw::sameWinEHScope(A, B, IA64MFI);
  };

  // Detect whether PredBB's layout fallthrough (other than EpiBB) starts with
  // a br.call that coIssueFallthroughCalls() will later pack into PredBB's
  // 1-cycle branch bundle (where hoisting `mov.ret b0` would introduce a b0
  // WAW cycle split against `br.call`).
  auto predFallthroughHasCoIssueCall =
      [&](const MachineBasicBlock &PredBB, const MachineBasicBlock &EpiBB,
          const PredTailSummary &P) -> bool {
    if (!EnablePostRABranchCallCoIssue || P.Terms.empty() ||
        PredBB.hasEHPadSuccessor())
      return false;
    auto NextIt = std::next(PredBB.getIterator());
    if (NextIt == MF.end())
      return false;
    const MachineBasicBlock &FallBB = *NextIt;
    if (&FallBB == &EpiBB || !PredBB.isSuccessor(&FallBB) ||
        FallBB.pred_size() != 1 || FallBB.hasEHPadSuccessor())
      return false;
    for (const MachineInstr &MI : FallBB) {
      if (MI.isDebugInstr() || MI.isKill())
        continue;
      if (MI.isMetaInstruction() || isHardRegionBarrier(MI) ||
          MI.getOpcode() == IA64::STOP || MI.getOpcode() == IA64::STOP_TERM)
        return false;
      if (MI.isCall() && !MI.isReturn() && !MI.isTerminator() &&
          !MI.isPseudo() &&
          IA64::getUnitKind(MI.getDesc().TSFlags) == IA64::UnitB &&
          extractInstQP(MI) == IA64::P0)
        return true;
      if (MI.mayLoadOrStore() || MI.isBranch() || MI.isReturn() ||
          MI.isTerminator() || MI.isPseudo())
        return false;
    }
    return false;
  };

  // Verify SaveReg is live and unmodified at PredBB's InsertBefore position.
  // When P.TailHasFrameSetup is true (allowed exclusively for RK_Rp on the
  // parent entry block), require SaveReg to be defined once by a FrameSetup
  // `mov SaveReg = b0` before InsertBefore and never redefined afterward.
  auto isSaveRegLiveAtInsert = [&](const MachineBasicBlock &PredBB,
                                   const PredTailSummary &P,
                                   const MachineBasicBlock *ScopeEntry,
                                   MCRegister SaveReg,
                                   bool AllowFrameSetupRpDef) -> bool {
    if (!SaveReg.isValid())
      return false;
    if (P.TailHasFrameSetup) {
      if (!AllowFrameSetupRpDef || &PredBB != ScopeEntry)
        return false;
      unsigned DefCount = 0;
      for (auto It = PredBB.begin(); It != P.InsertBefore; ++It) {
        if (It->isDebugInstr() || It->isMetaInstruction())
          continue;
        if (It->modifiesRegister(SaveReg, &TRI)) {
          if (!It->definesRegister(SaveReg, &TRI) ||
              !It->getFlag(MachineInstr::FrameSetup) ||
              It->getOpcode() != IA64::MOV_FROM_BR ||
              It->getNumOperands() < 2 || !It->getOperand(1).isReg() ||
              It->getOperand(1).getReg() != IA64::B0)
            return false;
          ++DefCount;
        }
      }
      return DefCount == 1;
    }
    if (!P.PredTailDefs.available(SaveReg))
      return false;
    if (PredBB.isLiveIn(SaveReg)) {
      for (auto It = PredBB.begin(); It != P.InsertBefore; ++It) {
        if (It->isDebugInstr() || It->isMetaInstruction())
          continue;
        if (It->modifiesRegister(SaveReg, &TRI))
          return false;
      }
      return true;
    }
    if (&PredBB != ScopeEntry)
      return false;
    bool SeenDef = false;
    for (auto It = PredBB.begin(); It != P.InsertBefore; ++It) {
      if (It->isDebugInstr() || It->isMetaInstruction())
        continue;
      if (It->modifiesRegister(SaveReg, &TRI)) {
        if (!It->definesRegister(SaveReg, &TRI) ||
            !It->getFlag(MachineInstr::FrameSetup))
          return false;
        SeenDef = true;
      }
    }
    return SeenDef;
  };

  auto instTouchesPRMask = [&](const MachineInstr &MI, uint64_t Mask) -> bool {
    unsigned Opc = MI.getOpcode();
    if (Opc == IA64::MOV_FROM_PR)
      return Mask != 0ULL;
    if ((getWholePRWriteMask(MI) & Mask) != 0ULL)
      return true;
    for (const MachineOperand &MO : MI.operands()) {
      if (MO.isReg() && MO.getReg().isPhysical() &&
          IA64::PRRegClass.contains(MO.getReg()) && MO.getReg() != IA64::P0) {
        uint64_t Bit = 1ULL << (MO.getReg().asMCReg() - IA64::P0);
        if ((Mask & Bit) != 0ULL)
          return true;
      }
    }
    return false;
  };

  enum RestoreKind : unsigned {
    RK_Rp = 0,  // mov.ret b0 = SaveRpReg (highest priority: TAR lead time)
    RK_Pr = 1,  // mov pr = SavePrReg, 0x1003E
    RK_Lc = 2,  // mov.i ar.lc = SaveLcReg
    RK_Pfs = 3, // mov.i ar.pfs = SavePfsReg (lowest: 0-cyc bypass with br.ret)
  };
  struct EpilogueRestoreCand {
    MachineInstr *MI = nullptr;
    RestoreKind Kind = RK_Rp;
    MCRegister SaveReg;
    MCRegister DstReg;
    uint64_t PRMask = 0ULL;
  };

  SmallPtrSet<MachineBasicBlock *, 32> ModifiedMBBs;
  bool AnyChanged = false;

  for (MachineBasicBlock &EpiBB : MF) {
    if (&EpiBB == &MF.front() || EpiBB.empty() || !EpiBB.isReturnBlock() ||
        !EpiBB.succ_empty() || EpiBB.pred_empty() ||
        EpiBB.pred_size() > EpilogueHoistMaxPreds || EpiBB.isEHPad() ||
        EpiBB.isEHFuncletEntry() || EpiBB.isEHScopeEntry() ||
        EpiBB.hasAddressTaken() || EpiBB.isInlineAsmBrIndirectTarget() ||
        EpiBB.isBeginSection() || (MLI && MLI->getLoopFor(&EpiBB)))
      continue;

    const IA64ScopeRSEInfo ScopeInfo = IA64MFI->getScopeRSEInfoForMBB(EpiBB);
    const MachineBasicBlock *ScopeEntry = IA64MFI->getScopeEntryForMBB(EpiBB);
    if (!ScopeEntry)
      ScopeEntry = &MF.front();

    // Scan EpiBB up to its terminating return: collect I0-only restore
    // candidates and compute minimum non-I0 cycle count so we hoist ONLY when
    // an actual I0 bottleneck exists in EpiBB.
    SmallVector<MachineInstr *, 16> EpiOps;
    SmallVector<EpilogueRestoreCand, 4> Cands;
    unsigned RemainingI0Only = 0;
    bool EpiValid = true;
    bool SawRet = false;

    for (MachineInstr &MI : EpiBB) {
      if (MI.isDebugInstr() || MI.isKill())
        continue;
      if (SawRet || MI.isMetaInstruction() || MI.isCFIInstruction() ||
          MI.isPosition() || MI.isEHLabel() || isHardRegionBarrier(MI) ||
          MI.getOpcode() == IA64::STOP || MI.getOpcode() == IA64::STOP_TERM ||
          MI.isInlineAsm() || MI.isCall() || MI.getDesc().isTrap() ||
          MI.getFlag(MachineInstr::FrameSetup) || isChkSPseudoOpc(MI.getOpcode()) ||
          IA64::getCheckKind(MI.getDesc().TSFlags) != IA64::Check_None) {
        EpiValid = false;
        break;
      }
      if (MI.isReturn()) {
        if (MI.getOpcode() == IA64::RFI) {
          EpiValid = false;
          break;
        }
        if (MI.isPseudo() && MI.getOpcode() != IA64::CLEANUPRET) {
          EpiValid = false;
          break;
        }
        if (!MI.isPseudo() && (extractInstQP(MI) != IA64::P0 ||
                               IA64::getUnitKind(MI.getDesc().TSFlags) !=
                                   IA64::UnitB)) {
          EpiValid = false;
          break;
        }
        SawRet = true;
        EpiOps.push_back(&MI);
        continue;
      }
      if (MI.isBranch() || MI.isTerminator() || MI.isPseudo()) {
        EpiValid = false;
        break;
      }

      const uint64_t TS = MI.getDesc().TSFlags;
      if (IA64::getSlotClass(TS) == IA64::SlotI0Only)
        ++RemainingI0Only;

      if (MI.getFlag(MachineInstr::FrameDestroy) && !MI.mayLoadOrStore() &&
          !MI.definesRegister(IA64::R12, &TRI) &&
          extractInstQP(MI) == IA64::P0 &&
          IA64::getSlotClass(TS) == IA64::SlotI0Only) {
        unsigned Opc = MI.getOpcode();
        if (isMovToBROpc(Opc) && ScopeInfo.SaveRpReg.isValid() &&
            MI.getNumOperands() >= 2 && MI.getOperand(0).isReg() &&
            MI.getOperand(0).isDef() && MI.getOperand(0).getReg() == IA64::B0 &&
            MI.getOperand(1).isReg() && MI.getOperand(1).readsReg() &&
            MI.getOperand(1).getReg() == Register(ScopeInfo.SaveRpReg)) {
          Cands.push_back(
              {&MI, RK_Rp, ScopeInfo.SaveRpReg, IA64::B0, 0ULL});
        } else if (Opc == IA64::MOV_TO_PR && ScopeInfo.SavePrReg.isValid() &&
                   MI.getNumOperands() >= 2 && MI.getOperand(0).isReg() &&
                   MI.getOperand(0).readsReg() &&
                   MI.getOperand(0).getReg() == Register(ScopeInfo.SavePrReg) &&
                   MI.getOperand(1).isImm()) {
          uint64_t PRMask = getWholePRWriteMask(MI);
          if (PRMask != 0ULL)
            Cands.push_back(
                {&MI, RK_Pr, ScopeInfo.SavePrReg, MCRegister(), PRMask});
        } else if (Opc == IA64::MOV_TO_AR_I && ScopeInfo.SaveLcReg.isValid() &&
                   MI.getNumOperands() >= 2 && MI.getOperand(0).isReg() &&
                   MI.getOperand(0).isDef() &&
                   MI.getOperand(0).getReg() == IA64::AR65 &&
                   MI.getOperand(1).isReg() && MI.getOperand(1).readsReg() &&
                   MI.getOperand(1).getReg() == Register(ScopeInfo.SaveLcReg)) {
          Cands.push_back(
              {&MI, RK_Lc, ScopeInfo.SaveLcReg, IA64::AR65, 0ULL});
        } else if (Opc == IA64::MOV_TO_AR_I && ScopeInfo.SavePfsReg.isValid() &&
                   MI.getNumOperands() >= 2 && MI.getOperand(0).isReg() &&
                   MI.getOperand(0).isDef() &&
                   MI.getOperand(0).getReg() == IA64::AR64 &&
                   MI.getOperand(1).isReg() && MI.getOperand(1).readsReg() &&
                   MI.getOperand(1).getReg() == Register(ScopeInfo.SavePfsReg)) {
          Cands.push_back(
              {&MI, RK_Pfs, ScopeInfo.SavePfsReg, IA64::AR64, 0ULL});
        }
      }
      EpiOps.push_back(&MI);
    }

    if (!EpiValid || !SawRet || Cands.empty() || RemainingI0Only < 2)
      continue;

    // Estimate EpiBB's minimum non-I0 cycle count (accounting for RAW/WAW
    // latencies and ordered-mem / variable-frame R12 Lat=1 rules).
    DenseMap<MCRegUnit, unsigned> EpiAvail;
    DenseMap<MCRegUnit, unsigned> EpiLastDef;
    unsigned MaxMemCycle = 0;
    unsigned MaxOrdMemCycle = 0;
    bool SawMemOp = false;
    bool SawOrdMemOp = false;
    unsigned EpiCritCycle = 0;
    unsigned EpiSlotCost = 0;
    for (const MachineInstr *EMI : EpiOps) {
      if (EMI->isReturn())
        continue;
      EpiSlotCost += getPostRAHoistSlotCost(*EMI);
      unsigned Est = 0;
      if (EMI->getFlag(MachineInstr::FrameDestroy) &&
          EMI->definesRegister(IA64::R12, &TRI)) {
        if (SawOrdMemOp)
          Est = std::max(Est, MaxOrdMemCycle + 1U);
        if (!isFixedFrameSpRestore(*EMI) && SawMemOp)
          Est = std::max(Est, MaxMemCycle + 1U);
      }
      for (const MachineOperand &MO : EMI->operands()) {
        if (!MO.isReg() || !MO.getReg().isPhysical())
          continue;
        MCRegister R = MO.getReg().asMCReg();
        if (isConstantHardwiredReg(R))
          continue;
        if (MO.readsReg()) {
          for (MCRegUnit U : TRI.regunits(R))
            Est = std::max(Est, EpiAvail.lookup(U));
        } else if (MO.isDef()) {
          for (MCRegUnit U : TRI.regunits(R)) {
            if (auto It = EpiLastDef.find(U); It != EpiLastDef.end())
              Est = std::max(Est, It->second + 1U);
          }
        }
      }
      if (Est > EpiCritCycle)
        EpiCritCycle = Est;
      if (isOrderedMemoryOp(*EMI, TII) || isFullOrderBarrier(*EMI)) {
        SawOrdMemOp = true;
        MaxOrdMemCycle = std::max(MaxOrdMemCycle, Est);
      }
      if (EMI->mayLoadOrStore()) {
        SawMemOp = true;
        MaxMemCycle = std::max(MaxMemCycle, Est);
      }
      unsigned Lat = estimatePostRAHoistLatency(*EMI, SchedModel);
      for (const MachineOperand &MO : EMI->operands()) {
        if (!MO.isReg() || !MO.isDef() || !MO.getReg().isPhysical())
          continue;
        MCRegister R = MO.getReg().asMCReg();
        if (isConstantHardwiredReg(R))
          continue;
        for (MCRegUnit U : TRI.regunits(R)) {
          EpiAvail[U] = std::max(EpiAvail.lookup(U), Est + Lat);
          EpiLastDef[U] = std::max(EpiLastDef.lookup(U), Est);
        }
      }
    }
    const unsigned EpiWidthCycles =
        (EpiSlotCost + 1U + MaxCycleOps - 1U) / MaxCycleOps;
    const unsigned EpiMinCycles = std::max(EpiCritCycle + 1U, EpiWidthCycles);
    if (RemainingI0Only <= EpiMinCycles)
      continue;

    // Collect and validate ALL unique predecessors of EpiBB.
    SmallPtrSet<MachineBasicBlock *, 8> SeenPreds;
    SmallVector<std::unique_ptr<PredTailSummary>, 8> Preds;
    bool AllPredsValid = true;
    bool AllPredsUncond = true;
    unsigned PredsWithExistingCycle = 0;

    for (MachineBasicBlock *PredBB : EpiBB.predecessors()) {
      if (!PredBB || PredBB == &EpiBB) {
        AllPredsValid = false;
        break;
      }
      if (!SeenPreds.insert(PredBB).second)
        continue;
      if (PredBB->isEHPad() || PredBB->isEHScopeEntry() ||
          PredBB->hasEHPadSuccessor() ||
          PredBB->getSectionID() != EpiBB.getSectionID() ||
          !sameWinEHScope(*PredBB, EpiBB) ||
          (MLI && MLI->getLoopFor(PredBB) != nullptr)) {
        AllPredsValid = false;
        break;
      }
      Preds.push_back(std::make_unique<PredTailSummary>(TRI));
      PredTailSummary &P = *Preds.back();
      if (!analyzePredTailSummary(*PredBB, TII, TRI, SchedModel, IA64MFI,
                                  GlobalSaveRegs, /*ReservedCallSlots=*/0, P) ||
          P.TailHasFrameSetupCall || P.TailHasFrameDestroy ||
          P.OpenSlots == 0 || P.UsedI0Only >= P.PredCycles) {
        AllPredsValid = false;
        break;
      }
      if (P.TailHasFrameSetup &&
          (PredBB->isEHFuncletEntry() || P.PredCycles < 2)) {
        AllPredsValid = false;
        break;
      }
      if (P.PredSlotCost > 0)
        ++PredsWithExistingCycle;
      if ((P.TailHasFrameSetup || P.PredCycles <= 1 || P.OpenSlots <= 1) &&
          predFallthroughHasCoIssueCall(*PredBB, EpiBB, P)) {
        AllPredsValid = false;
        break;
      }
      populateOtherExitLive(*PredBB, EpiBB, P.Terms, CSRSet, P.OtherExitLive);
      if (!(PredBB->succ_size() == 1 && !P.HasReturn && P.Terms.size() <= 1))
        AllPredsUncond = false;
    }
    if (!AllPredsValid || Preds.empty() || PredsWithExistingCycle == 0)
      continue;

    std::stable_sort(Cands.begin(), Cands.end(),
                     [](const EpilogueRestoreCand &A,
                        const EpilogueRestoreCand &B) {
                       return A.Kind < B.Kind;
                     });

    for (const EpilogueRestoreCand &Cand : Cands) {
      if (RemainingI0Only <= EpiMinCycles)
        break;

      // Code-size gate for multi-pred shared epilogues: hoisting into a
      // predecessor with free NOP slots across its existing cycles adds 0
      // bytes, while EpiBB shrinks by 1 bundle. Cap extra pred bundles at 1 so
      // net static .text growth stays <= 0 bytes.
      if (Preds.size() >= 2) {
        unsigned ExtraPredBundles = 0;
        for (const std::unique_ptr<PredTailSummary> &PPtr : Preds) {
          const unsigned MinExistingBundles =
              std::max(PPtr->PredCycles, (PPtr->PredSlotCost + 2U) / 3U);
          if (PPtr->PredSlotCost == 0 ||
              PPtr->PredSlotCost >= 3U * MinExistingBundles)
            ++ExtraPredBundles;
        }
        if (ExtraPredBundles > 1)
          continue;
      }

      // Reserved ARs (ar.pfs, ar.lc) are not tracked in LivePhysRegs
      // OtherExitLive; restrict hoisting them strictly to unconditional edges.
      if ((Cand.Kind == RK_Pfs || Cand.Kind == RK_Lc) &&
          (!AllPredsUncond || HasRotSWP || HasInlineAsm))
        continue;
      if (Cand.Kind == RK_Pr && !AllPredsUncond &&
          (HasInlineAsm || HasRotSWP || HasBodyWholePROp))
        continue;

      // Verify no earlier instruction in EpiBB interferes with Cand.MI.
      bool BlockedInEpi = false;
      for (const MachineInstr &PrevMI : EpiBB) {
        if (&PrevMI == Cand.MI)
          break;
        if (PrevMI.isDebugInstr() || PrevMI.isKill())
          continue;
        if (PrevMI.definesRegister(Cand.SaveReg, &TRI)) {
          BlockedInEpi = true;
          break;
        }
        if (Cand.Kind == RK_Pr) {
          if (instTouchesPRMask(PrevMI, Cand.PRMask)) {
            BlockedInEpi = true;
            break;
          }
        } else {
          if (PrevMI.readsRegister(Cand.DstReg, &TRI) ||
              PrevMI.definesRegister(Cand.DstReg, &TRI)) {
            BlockedInEpi = true;
            break;
          }
        }
      }
      if (BlockedInEpi)
        continue;

      // Validate safety and I0/slot availability across EVERY predecessor.
      bool AllPredsAccept = true;
      for (const std::unique_ptr<PredTailSummary> &PPtr : Preds) {
        const PredTailSummary &P = *PPtr;
        if (P.OpenSlots == 0 || P.UsedI0Only >= P.PredCycles) {
          AllPredsAccept = false;
          break;
        }
        if (P.TailHasFrameSetup && Cand.Kind != RK_Rp) {
          AllPredsAccept = false;
          break;
        }
        if (!isSaveRegLiveAtInsert(*P.BB, P, ScopeEntry, Cand.SaveReg,
                                   /*AllowFrameSetupRpDef=*/Cand.Kind ==
                                       RK_Rp)) {
          AllPredsAccept = false;
          break;
        }

        if (Cand.Kind == RK_Rp) {
          if (P.OtherExitLive.contains(IA64::B0) ||
              !P.PredTailDefs.available(IA64::B0)) {
            AllPredsAccept = false;
            break;
          }
          if (P.TailHasFrameSetup) {
            unsigned ReadEst = 0;
            for (MCRegUnit U : TRI.regunits(Cand.SaveReg))
              ReadEst = std::max(ReadEst, P.RegAvailCycle.lookup(U));
            if (ReadEst > P.EffectiveCritCycle) {
              AllPredsAccept = false;
              break;
            }
          }
          for (const MachineInstr *TMI : P.TailInsts) {
            if (P.TailHasFrameSetup &&
                TMI->getFlag(MachineInstr::FrameSetup) &&
                TMI->getOpcode() == IA64::MOV_FROM_BR &&
                TMI->definesRegister(Cand.SaveReg, &TRI))
              continue;
            if (TMI->readsRegister(IA64::B0, &TRI) ||
                TMI->definesRegister(IA64::B0, &TRI)) {
              AllPredsAccept = false;
              break;
            }
          }
          if (!AllPredsAccept)
            break;
          for (const MachineInstr *TMI : P.Terms) {
            if (TMI->readsRegister(IA64::B0, &TRI) ||
                TMI->definesRegister(IA64::B0, &TRI)) {
              AllPredsAccept = false;
              break;
            }
          }
        } else if (Cand.Kind == RK_Pr) {
          for (const MachineInstr *TMI : P.TailInsts) {
            if (instTouchesPRMask(*TMI, Cand.PRMask)) {
              AllPredsAccept = false;
              break;
            }
          }
          if (!AllPredsAccept)
            break;
          for (const MachineInstr *TMI : P.Terms) {
            if (instTouchesPRMask(*TMI, Cand.PRMask)) {
              AllPredsAccept = false;
              break;
            }
          }
          if (!AllPredsAccept)
            break;
          // Pristine callee-saved PRs are never modified in MF, so restoring
          // them from SavePrReg is a value-preserving no-op; verify every
          // non-pristine PR in the mask is strictly dead on alternate exits.
          for (unsigned Bit = 1; Bit <= 63; ++Bit) {
            if ((Cand.PRMask & (1ULL << Bit)) == 0ULL)
              continue;
            MCRegister PReg = IA64::P0 + Bit;
            if (!Pristines.test(PReg) && P.OtherExitLive.contains(PReg)) {
              AllPredsAccept = false;
              break;
            }
          }
        } else {
          // RK_Lc (AR65) or RK_Pfs (AR64), already gated to AllPredsUncond.
          for (const MachineInstr *TMI : P.TailInsts) {
            if (TMI->readsRegister(Cand.DstReg, &TRI) ||
                TMI->definesRegister(Cand.DstReg, &TRI) ||
                (Cand.Kind == RK_Pfs && TMI->getOpcode() == IA64::ALLOC)) {
              AllPredsAccept = false;
              break;
            }
          }
          if (!AllPredsAccept)
            break;
          for (const MachineInstr *TMI : P.Terms) {
            if (TMI->readsRegister(Cand.DstReg, &TRI) ||
                TMI->definesRegister(Cand.DstReg, &TRI)) {
              AllPredsAccept = false;
              break;
            }
          }
        }
        if (!AllPredsAccept)
          break;
      }
      if (!AllPredsAccept)
        continue;

      // Commit hoist: clone Cand.MI into every predecessor (clearing
      // FrameDestroy so PredBB's bundle & subsequent Phase 0 passes remain
      // unencumbered while SCRA unwind still keys solely off SP restore in
      // EpiBB) and remove Cand.MI from EpiBB.
      for (const std::unique_ptr<PredTailSummary> &PPtr : Preds) {
        PredTailSummary &P = *PPtr;
        unsigned ReadEst = 0;
        for (MCRegUnit U : TRI.regunits(Cand.SaveReg))
          ReadEst = std::max(ReadEst, P.RegAvailCycle.lookup(U));
        MachineInstr *Clone = MF.CloneMachineInstr(Cand.MI);
        Clone->clearFlag(MachineInstr::FrameDestroy);
        for (MachineOperand &MO : Clone->operands()) {
          if (MO.isReg() && MO.isUse())
            MO.setIsKill(false);
        }
        P.BB->insert(P.InsertBefore, Clone);
        recordPredTailOpTiming(P, *Clone, ReadEst, /*IsBranchTerm=*/false, TRI,
                               SchedModel);
        P.TailInsts.push_back(Clone);
        P.OpenSlots -= 1U;
        ModifiedMBBs.insert(P.BB);
      }

      EpiBB.remove(Cand.MI);
      updateSuccLiveInsAfterHoist(EpiBB, *Cand.MI, TRI, MRI);
      MF.deleteMachineInstr(Cand.MI);
      --RemainingI0Only;
      noteEpilogueRestoresHoisted();
      ModifiedMBBs.insert(&EpiBB);
      AnyChanged = true;
    }
  }

  for (MachineBasicBlock *MBB : ModifiedMBBs)
    fixupKillsPredicatedSafe(*MBB, MRI, TRI);

  return AnyChanged;
}

bool IA64VLIWBundlerScheduler::tailDuplicateTinyJumpTargets() {
  if (OptNone || !EnableTinyJumpTargetDup || !MRI.tracksLiveness() ||
      MF.size() < 2)
    return false;

  IA64MachineFunctionInfo *IA64MFI = MF.getInfo<IA64MachineFunctionInfo>();

  auto sameWinEHScope = [&](const MachineBasicBlock &A,
                            const MachineBasicBlock &B) -> bool {
    return ia64_vliw::sameWinEHScope(A, B, IA64MFI);
  };

  bool Changed = false;
  SmallVector<MachineBasicBlock *, 8> DeadTgtBBs;

  for (MachineBasicBlock &TgtBB : MF) {
    if (&TgtBB == &MF.front() || TgtBB.empty() || TgtBB.succ_empty() ||
        TgtBB.pred_empty() || TgtBB.isEHPad() || TgtBB.isEHFuncletEntry() ||
        TgtBB.isEHScopeEntry() || TgtBB.isBeginSection() ||
        TgtBB.hasEHPadSuccessor() || TgtBB.isSuccessor(&TgtBB) ||
        (MLI && MLI->isLoopHeader(&TgtBB)))
      continue;

    SmallVector<MachineInstr *, 4> TgtTerms;
    MachineBasicBlock::iterator TgtInsertBefore;
    bool TgtHasUncondBr = false;
    bool TgtHasReturn = false;
    if (!collectTrailingTerminators(TgtBB, TgtTerms, TgtInsertBefore,
                                    TgtHasUncondBr, TgtHasReturn))
      continue;
    if (!TgtHasUncondBr || TgtHasReturn || TgtTerms.empty() ||
        TgtTerms.size() > Limits.MaxB)
      continue;

    SmallPtrSet<const MachineBasicBlock *, 4> TgtTermTargets;
    bool TgtTermsValid = true;
    for (const MachineInstr *TMI : TgtTerms) {
      const uint64_t TS = TMI->getDesc().TSFlags;
      if (!TMI->isBranch() || TMI->isIndirectBranch() || TMI->isCall() ||
          TMI->isReturn() || TMI->isPseudo() ||
          IA64::getUnitKind(TS) != IA64::UnitB ||
          IA64::isCountedBranch(TS) || IA64::isModSchedBranch(TS) ||
          IA64::isPlaceFirst(TS) || IA64::isPlaceLast(TS) ||
          IA64::isPlaceSlot2(TS) ||
          (TS & (IA64::TSFlagsPlaceStopBefore | IA64::TSFlagsPlaceStopAfter)) !=
              0 ||
          TMI->getNumOperands() < 1 || !TMI->getOperand(0).isMBB()) {
        TgtTermsValid = false;
        break;
      }
      const MachineBasicBlock *SuccMBB = TMI->getOperand(0).getMBB();
      if (!SuccMBB || SuccMBB == &TgtBB || !TgtBB.isSuccessor(SuccMBB)) {
        TgtTermsValid = false;
        break;
      }
      TgtTermTargets.insert(SuccMBB);
    }
    if (!TgtTermsValid || TgtTermTargets.size() != TgtBB.succ_size())
      continue;

    const bool CanEraseTgtIfEmpty =
        !TgtBB.hasAddressTaken() && !TgtBB.isInlineAsmBrIndirectTarget();
    const bool IsSinglePredTgt =
        (TgtBB.pred_size() == 1 && CanEraseTgtIfEmpty);
    const unsigned MaxAllowedInsts =
        IsSinglePredTgt ? 12U : static_cast<unsigned>(TinyJumpTargetMaxOps);
    const unsigned MaxAllowedSlots = IsSinglePredTgt ? 16U : 4U;

    SmallVector<const MachineInstr *, 12> TgtInsts;
    SmallPtrSet<const MachineInstr *, 4> TgtTermSet(TgtTerms.begin(),
                                                    TgtTerms.end());
    unsigned TgtSlotCost = 0;
    unsigned TgtLoads = 0;
    unsigned TgtStores = 0;
    bool TgtValid = true;
    for (const MachineInstr &MI : TgtBB) {
      if (MI.isDebugInstr() || MI.isKill())
        continue;
      if (MI.isMetaInstruction() || MI.isCFIInstruction() || MI.isPosition() ||
          MI.isEHLabel() || isHardRegionBarrier(MI) ||
          MI.getOpcode() == IA64::STOP || MI.getOpcode() == IA64::STOP_TERM ||
          MI.isPseudo() || MI.isBundle() || MI.isInlineAsm() || MI.isCall() ||
          MI.isReturn() || MI.getDesc().isTrap() ||
          MI.getFlag(MachineInstr::FrameSetup) ||
          MI.getFlag(MachineInstr::FrameDestroy) ||
          isChkSPseudoOpc(MI.getOpcode()) ||
          IA64::getCheckKind(MI.getDesc().TSFlags) != IA64::Check_None ||
          (MI.hasUnmodeledSideEffects() && !MI.isBranch()) ||
          isMemFenceOpc(MI.getOpcode()) || isSerializationOpc(MI.getOpcode()) ||
          (!IsSinglePredTgt &&
           (MI.getOpcode() == IA64::MOV_TO_PR ||
            MI.getOpcode() == IA64::MOV_TO_PR_ROT ||
            MI.getOpcode() == IA64::MOV_FROM_PR ||
            MI.getOpcode() == IA64::CLRRRB ||
            MI.getOpcode() == IA64::CLRRRB_PR)) ||
          (MI.mayLoadOrStore() &&
           (MI.hasOrderedMemoryRef() ||
            isAcquireReleaseOrAtomicOpc(MI, TII)))) {
        TgtValid = false;
        break;
      }
      if (!TgtTermSet.contains(&MI) && (MI.isBranch() || MI.isTerminator())) {
        TgtValid = false;
        break;
      }
      if (MI.mayLoadOrStore()) {
        if (!IsSinglePredTgt) {
          if (MI.mayLoad() && ++TgtLoads > 1) {
            TgtValid = false;
            break;
          }
          if (MI.mayStore() && ++TgtStores > 1) {
            TgtValid = false;
            break;
          }
        }
        for (const MachineMemOperand *MMO : MI.memoperands()) {
          if (MMO->isVolatile() || MMO->isAtomic() || !MMO->isUnordered()) {
            TgtValid = false;
            break;
          }
        }
        if (!TgtValid)
          break;
      }
      const uint64_t TS = MI.getDesc().TSFlags;
      const IA64::UnitKind U = IA64::getUnitKind(TS);
      if (U == IA64::UnitNone || U == IA64::UnitL ||
          IA64::isPlaceFirst(TS) || IA64::isPlaceLast(TS) ||
          IA64::isPlaceSlot2(TS) ||
          (TS & (IA64::TSFlagsPlaceStopBefore | IA64::TSFlagsPlaceStopAfter)) !=
              0) {
        TgtValid = false;
        break;
      }
      TgtInsts.push_back(&MI);
      TgtSlotCost += getPostRAHoistSlotCost(MI);
      if (TgtInsts.size() > MaxAllowedInsts || TgtSlotCost > MaxAllowedSlots) {
        TgtValid = false;
        break;
      }
    }
    if (!TgtValid || TgtInsts.empty())
      continue;

    SmallVector<std::pair<MachineBasicBlock *, BranchProbability>, 4> TgtSuccs;
    for (auto SI = TgtBB.succ_begin(), SE = TgtBB.succ_end(); SI != SE; ++SI)
      TgtSuccs.push_back({*SI, TgtBB.getSuccProbability(SI)});

    // Precompute registers read/defined by TgtBB so shared-target duplication
    // only fires when TgtBB has zero RAW/WAW cycle split against PredBB's tail.
    LiveRegUnits TgtUsesDefs(TRI);
    for (const MachineInstr *TMI : TgtInsts) {
      for (const MachineOperand &MO : TMI->operands()) {
        if (!MO.isReg() || !MO.getReg().isPhysical())
          continue;
        MCRegister R = MO.getReg().asMCReg();
        if (isConstantHardwiredReg(R))
          continue;
        if (MO.isDef() || MO.readsReg())
          TgtUsesDefs.addReg(R);
      }
    }

    const MachineLoop *TgtLoop = MLI ? MLI->getLoopFor(&TgtBB) : nullptr;
    SmallVector<MachineBasicBlock *, 8> Preds(TgtBB.pred_begin(),
                                              TgtBB.pred_end());

    for (MachineBasicBlock *PredBB : Preds) {
      if (!PredBB || PredBB == &TgtBB || PredBB->succ_size() != 1 ||
          *PredBB->succ_begin() != &TgtBB || PredBB->hasEHPadSuccessor() ||
          TgtBB.isSuccessor(PredBB) ||
          PredBB->getSectionID() != TgtBB.getSectionID() ||
          !sameWinEHScope(*PredBB, TgtBB))
        continue;
      if (MLI && MLI->getLoopFor(PredBB) != TgtLoop)
        continue;

      SmallVector<MachineInstr *, 4> PredTerms;
      MachineBasicBlock::iterator PredInsertBefore;
      bool PredHasUncondBr = false;
      bool PredHasReturn = false;
      if (!collectTrailingTerminators(*PredBB, PredTerms, PredInsertBefore,
                                      PredHasUncondBr, PredHasReturn))
        continue;
      MachineInstr *UncondBr = nullptr;
      if (PredTerms.empty()) {
        if (!PredBB->isLayoutSuccessor(&TgtBB))
          continue;
      } else if (PredTerms.size() == 1 && PredHasUncondBr && !PredHasReturn &&
                 PredTerms[0]->isBranch() && !PredTerms[0]->isIndirectBranch() &&
                 PredTerms[0]->getNumOperands() >= 1 &&
                 PredTerms[0]->getOperand(0).isMBB() &&
                 PredTerms[0]->getOperand(0).getMBB() == &TgtBB) {
        UncondBr = PredTerms[0];
      } else {
        continue;
      }

      bool HasOtherRef = false;
      for (const MachineInstr &PMI : *PredBB) {
        if (&PMI == UncondBr)
          continue;
        for (const MachineOperand &MO : PMI.operands()) {
          if (MO.isMBB() && MO.getMBB() == &TgtBB) {
            HasOtherRef = true;
            break;
          }
        }
        if (HasOtherRef)
          break;
      }
      if (HasOtherRef)
        continue;

      unsigned TailOps = 0;
      bool TailUnsafe = false;
      bool HasTailDepWithTgt = false;
      for (auto Back = PredInsertBefore; Back != PredBB->begin();) {
        --Back;
        const MachineInstr &MI = *Back;
        if (isTransparentMeta(MI))
          continue;
        if (MI.getFlag(MachineInstr::FrameSetup) && MI.isCall()) {
          TailUnsafe = true;
          break;
        }
        if (isHardRegionBarrier(MI) || MI.getOpcode() == IA64::STOP ||
            MI.getOpcode() == IA64::STOP_TERM ||
            (MI.isCall() && !MI.isTerminator()))
          break;
        if (MI.getFlag(MachineInstr::FrameDestroy) ||
            MI.getFlag(MachineInstr::FrameSetup) ||
            isChkSPseudoOpc(MI.getOpcode()) ||
            IA64::getCheckKind(MI.getDesc().TSFlags) != IA64::Check_None) {
          TailUnsafe = true;
          break;
        }
        if (!HasTailDepWithTgt) {
          if (MI.mayStore() && TgtLoads > 0)
            HasTailDepWithTgt = true;
          for (const MachineOperand &MO : MI.operands()) {
            if (MO.isReg() && MO.isDef() && MO.getReg().isPhysical()) {
              MCRegister R = MO.getReg().asMCReg();
              if (!isConstantHardwiredReg(R) && !TgtUsesDefs.available(R)) {
                HasTailDepWithTgt = true;
                break;
              }
            }
          }
        }
        TailOps = std::min(TailOps + getPostRAHoistSlotCost(MI),
                           MaxCycleOps + 1U);
      }
      if (TailUnsafe)
        continue;

      const bool ZeroDepSingleCyclePack =
          !HasTailDepWithTgt && (TailOps + TgtSlotCost <= MaxCycleOps);
      const bool PureTrampoline = (TgtInsts.size() == 1);
      const bool SinglePredMerge =
          (TgtBB.pred_size() == 1 && CanEraseTgtIfEmpty);
      if (UncondBr) {
        if (!ZeroDepSingleCyclePack && !PureTrampoline && !SinglePredMerge)
          continue;
      } else {
        // Fallthrough predecessor: require single-pred merge (erases TgtBB) or
        // strictly zero bundle growth in PredBB (`TailOps + TgtSlotCost <= 3`,
        // guaranteed to fit inside PredBB's existing final bundle) with zero
        // cycle split.
        const bool ZeroBundleGrowthFT =
            ZeroDepSingleCyclePack && TailOps > 0 &&
            (TailOps + TgtSlotCost <= 3U);
        if (!SinglePredMerge && !ZeroBundleGrowthFT)
          continue;
      }

      MachineBasicBlock::iterator InsertPos =
          UncondBr ? UncondBr->getIterator() : PredBB->end();
      for (const MachineInstr *OrigMI : TgtInsts) {
        MachineInstr *Clone = MF.CloneMachineInstr(OrigMI);
        for (MachineOperand &MO : Clone->operands()) {
          if (MO.isReg() && MO.isUse())
            MO.setIsKill(false);
        }
        PredBB->insert(InsertPos, Clone);
      }
      if (UncondBr)
        UncondBr->eraseFromParent();

      PredBB->removeSuccessor(&TgtBB);
      for (const auto &[Succ, Prob] : TgtSuccs) {
        if (!PredBB->isSuccessor(Succ))
          PredBB->addSuccessor(Succ, Prob);
      }
      fixupKillsPredicatedSafe(*PredBB, MRI, TRI);
      noteTinyJumpTargetDups();
      CFGChanged = true;
      Changed = true;
    }

    if (TgtBB.pred_empty() && CanEraseTgtIfEmpty) {
      while (!TgtBB.succ_empty())
        TgtBB.removeSuccessor(TgtBB.succ_begin());
      DeadTgtBBs.push_back(&TgtBB);
    }
  }

  for (MachineBasicBlock *DeadBB : DeadTgtBBs) {
    while (!DeadBB->succ_empty())
      DeadBB->removeSuccessor(DeadBB->succ_begin());
    if (MLI && MLI->getLoopFor(DeadBB))
      MLI->removeBlock(DeadBB);
    if (IA64MFI)
      IA64MFI->eraseBlockFromScopeMap(DeadBB);
    DeadBB->eraseFromParent();
  }

  return Changed;
}

bool IA64VLIWBundlerScheduler::tailDuplicateTinyEpilogues() {
  if (OptNone || !EnableTinyEpilogueDup || !MRI.tracksLiveness() ||
      MF.size() < 2)
    return false;

  IA64MachineFunctionInfo *IA64MFI = MF.getInfo<IA64MachineFunctionInfo>();

  auto sameWinEHScope = [&](const MachineBasicBlock &A,
                            const MachineBasicBlock &B) -> bool {
    return ia64_vliw::sameWinEHScope(A, B, IA64MFI);
  };

  bool Changed = false;
  SmallVector<MachineBasicBlock *, 8> DeadEpiBBs;

  for (MachineBasicBlock &EpiBB : MF) {
    if (&EpiBB == &MF.front() || EpiBB.empty() || !EpiBB.succ_empty() ||
        EpiBB.pred_empty() || EpiBB.isEHPad() || EpiBB.isEHFuncletEntry() ||
        EpiBB.isEHScopeEntry() || EpiBB.isBeginSection() ||
        (MLI && MLI->getLoopFor(&EpiBB)))
      continue;

    // Validate EpiBB as a compact pure return epilogue (<= TinyEpilogueMaxOps
    // for shared epilogues, or up to 12 ops for single-predecessor epilogues
    // that merge cleanly with zero code duplication).
    const bool IsSinglePredEpi =
        (EpiBB.pred_size() == 1) && !EpiBB.hasAddressTaken() &&
        !EpiBB.isInlineAsmBrIndirectTarget();
    const unsigned MaxEpiAllowedOps =
        IsSinglePredEpi ? 12U : static_cast<unsigned>(TinyEpilogueMaxOps);
    SmallVector<const MachineInstr *, 12> EpiInsts;
    bool EpiValid = true;
    bool EpiHasFrameDestroy = false;
    bool SawRet = false;
    unsigned EpiLoads = 0;
    unsigned EpiStores = 0;
    unsigned EpiSlotCost = 0;
    for (const MachineInstr &MI : EpiBB) {
      if (MI.isDebugInstr() || MI.isKill())
        continue;
      if (SawRet || MI.isMetaInstruction() || MI.isCFIInstruction() ||
          MI.isPosition() || MI.isEHLabel() || isHardRegionBarrier(MI) ||
          MI.getOpcode() == IA64::STOP || MI.getOpcode() == IA64::STOP_TERM ||
          MI.isPseudo() || MI.isBundle() || MI.isInlineAsm() || MI.isCall() ||
          MI.getDesc().isTrap() || MI.getFlag(MachineInstr::FrameSetup) ||
          isChkSPseudoOpc(MI.getOpcode()) ||
          IA64::getCheckKind(MI.getDesc().TSFlags) != IA64::Check_None ||
          MI.getOpcode() == IA64::MOV_FROM_IP ||
          (MI.hasUnmodeledSideEffects() && !MI.isReturn() &&
           !MI.getFlag(MachineInstr::FrameDestroy) &&
           !isMovRetToBROpc(MI.getOpcode())) ||
          isMemFenceOpc(MI.getOpcode()) ||
          isSerializationOpc(MI.getOpcode()) ||
          (MI.mayLoadOrStore() &&
           (MI.hasOrderedMemoryRef() ||
            isAcquireReleaseOrAtomicOpc(MI, TII)))) {
        EpiValid = false;
        break;
      }
      if (MI.mayLoadOrStore()) {
        if (!IsSinglePredEpi) {
          if (MI.mayLoad() && ++EpiLoads > 1) {
            EpiValid = false;
            break;
          }
          if (MI.mayStore() && ++EpiStores > 1) {
            EpiValid = false;
            break;
          }
        }
        for (const MachineMemOperand *MMO : MI.memoperands()) {
          if (MMO->isVolatile() || MMO->isAtomic() || !MMO->isUnordered()) {
            EpiValid = false;
            break;
          }
        }
        if (!EpiValid)
          break;
      }
      if (MI.getFlag(MachineInstr::FrameDestroy))
        EpiHasFrameDestroy = true;
      const uint64_t TS = MI.getDesc().TSFlags;
      const IA64::UnitKind U = IA64::getUnitKind(TS);
      if (U == IA64::UnitNone || U == IA64::UnitL) {
        EpiValid = false;
        break;
      }
      if (MI.isReturn()) {
        if (extractInstQP(MI) != IA64::P0 || U != IA64::UnitB ||
            MI.getOpcode() == IA64::RFI) {
          EpiValid = false;
          break;
        }
        SawRet = true;
      } else if (MI.isBranch() || MI.isTerminator()) {
        EpiValid = false;
        break;
      }
      EpiInsts.push_back(&MI);
      EpiSlotCost += getPostRAHoistSlotCost(MI);
      if (EpiInsts.size() > MaxEpiAllowedOps) {
        EpiValid = false;
        break;
      }
    }
    if (!EpiValid || !SawRet || EpiInsts.empty())
      continue;

    const unsigned EpiOps = static_cast<unsigned>(EpiInsts.size());
    bool EpiDefinesR12 = false;
    bool EpiHasNonFixedSpRestore = false;
    unsigned EpiI0Only = 0;
    for (const MachineInstr *EMI : EpiInsts) {
      if (IA64::getSlotClass(EMI->getDesc().TSFlags) == IA64::SlotI0Only)
        ++EpiI0Only;
      if (EMI->getFlag(MachineInstr::FrameDestroy) &&
          EMI->definesRegister(IA64::R12, &TRI)) {
        EpiDefinesR12 = true;
        if (!isFixedFrameSpRestore(*EMI))
          EpiHasNonFixedSpRestore = true;
      }
    }

    struct EpiPredCand {
      MachineBasicBlock *PredBB = nullptr;
      MachineInstr *UncondBr = nullptr;
      unsigned TailOps = 0;
      unsigned TailSlotTotal = 0;
      unsigned TailCycles = 1;
      bool HasI0Collision = false;
      bool FitsI0InTailCycles = false;
      bool LastCycleHasMemBlockingR12 = false;
    };
    SmallVector<EpiPredCand, 8> EligiblePreds;
    SmallPtrSet<MachineBasicBlock *, 8> SeenPreds;
    unsigned UniquePredCount = 0;

    for (MachineBasicBlock *PredBB : EpiBB.predecessors()) {
      if (!PredBB || !SeenPreds.insert(PredBB).second)
        continue;
      ++UniquePredCount;
      if (PredBB == &EpiBB || PredBB->succ_size() != 1 ||
          *PredBB->succ_begin() != &EpiBB || PredBB->hasEHPadSuccessor() ||
          PredBB->getSectionID() != EpiBB.getSectionID() ||
          !sameWinEHScope(*PredBB, EpiBB))
        continue;
      if (EpiHasFrameDestroy && PredBB->isEHFuncletEntry())
        continue;

      SmallVector<MachineInstr *, 4> Terms;
      MachineBasicBlock::iterator InsertBefore;
      bool HasUncondBr = false;
      bool HasReturn = false;
      if (!collectTrailingTerminators(*PredBB, Terms, InsertBefore, HasUncondBr,
                                      HasReturn))
        continue;

      MachineInstr *UncondBr = nullptr;
      if (Terms.empty()) {
        if (!PredBB->isLayoutSuccessor(&EpiBB))
          continue;
      } else if (Terms.size() == 1 && HasUncondBr && !HasReturn &&
                 Terms[0]->isBranch() && !Terms[0]->isIndirectBranch() &&
                 Terms[0]->getNumOperands() >= 1 &&
                 Terms[0]->getOperand(0).isMBB() &&
                 Terms[0]->getOperand(0).getMBB() == &EpiBB) {
        UncondBr = Terms[0];
      } else {
        continue;
      }

      // Ensure no other instruction in PredBB references EpiBB directly.
      bool HasOtherRef = false;
      for (const MachineInstr &PMI : *PredBB) {
        if (&PMI == UncondBr)
          continue;
        for (const MachineOperand &MO : PMI.operands()) {
          if (MO.isMBB() && MO.getMBB() == &EpiBB) {
            HasOtherRef = true;
            break;
          }
        }
        if (HasOtherRef)
          break;
      }
      if (HasOtherRef)
        continue;

      // Inspect PredBB's final scheduling region (after last call/barrier).
      unsigned TailOps = 0;
      unsigned TailSlotTotal = 0;
      unsigned TailI0Only = 0;
      SmallVector<const MachineInstr *, 16> TailInsts;
      bool TailTruncated = false;
      bool TailUnsafe = false;
      for (auto Back = InsertBefore; Back != PredBB->begin();) {
        --Back;
        const MachineInstr &MI = *Back;
        if (isTransparentMeta(MI))
          continue;
        if (MI.getFlag(MachineInstr::FrameSetup) && MI.isCall()) {
          TailUnsafe = true;
          break;
        }
        if (isHardRegionBarrier(MI) || MI.getOpcode() == IA64::STOP ||
            MI.getOpcode() == IA64::STOP_TERM ||
            (MI.isCall() && !MI.isTerminator()))
          break;
        if (MI.getFlag(MachineInstr::FrameDestroy) ||
            (EpiHasFrameDestroy && MI.getFlag(MachineInstr::FrameSetup)) ||
            isChkSPseudoOpc(MI.getOpcode()) ||
            IA64::getCheckKind(MI.getDesc().TSFlags) != IA64::Check_None) {
          TailUnsafe = true;
          break;
        }
        if (IA64::getSlotClass(MI.getDesc().TSFlags) == IA64::SlotI0Only)
          ++TailI0Only;
        unsigned Cost = getPostRAHoistSlotCost(MI);
        TailSlotTotal += Cost;
        // Always complete the full region safety scan (do not break early at
        // TailOps > MaxCycleOps because UncondBr elimination ignores TailOps).
        TailOps = std::min(TailOps + Cost, MaxCycleOps + 1U);
        if (TailInsts.size() < 16)
          TailInsts.push_back(&MI);
        else
          TailTruncated = true;
      }
      if (TailUnsafe)
        continue;

      // Estimate PredBB's tail cycles and check I0-only / R12-memory overlap.
      unsigned TailCycles = std::max(
          {1U, TailI0Only, (TailSlotTotal + MaxCycleOps - 1U) / MaxCycleOps});
      bool LastCycleHasMemBlockingR12 = false;
      if (!TailInsts.empty() && !TailTruncated) {
        std::reverse(TailInsts.begin(), TailInsts.end());
        DenseMap<MCRegUnit, unsigned> Avail;
        unsigned Crit = 0;
        unsigned MaxMemEst = 0;
        bool AnyMem = false;
        for (const MachineInstr *TMI : TailInsts) {
          unsigned Est = 0;
          for (const MachineOperand &MO : TMI->operands()) {
            if (MO.isReg() && MO.readsReg() && MO.getReg().isPhysical()) {
              MCRegister R = MO.getReg().asMCReg();
              if (!isConstantHardwiredReg(R))
                for (MCRegUnit U : TRI.regunits(R))
                  Est = std::max(Est, Avail.lookup(U));
            }
          }
          Crit = std::max(Crit, Est);
          const bool BlocksR12 =
              isOrderedMemoryOp(*TMI, TII) || isFullOrderBarrier(*TMI) ||
              (EpiHasNonFixedSpRestore && TMI->mayLoadOrStore());
          if (BlocksR12) {
            AnyMem = true;
            MaxMemEst = std::max(MaxMemEst, Est);
          }
          unsigned Lat = estimatePostRAHoistLatency(*TMI, SchedModel);
          for (const MachineOperand &MO : TMI->operands()) {
            if (MO.isReg() && MO.isDef() && MO.getReg().isPhysical()) {
              MCRegister R = MO.getReg().asMCReg();
              if (!isConstantHardwiredReg(R))
                for (MCRegUnit U : TRI.regunits(R))
                  Avail[U] = std::max(Avail.lookup(U), Est + Lat);
            }
          }
        }
        TailCycles = std::max(TailCycles, Crit + 1U);
        if (EpiDefinesR12 && AnyMem && MaxMemEst + 1U >= TailCycles)
          LastCycleHasMemBlockingR12 = true;
      } else if (TailTruncated && EpiDefinesR12) {
        LastCycleHasMemBlockingR12 = true;
      }

      const bool HasI0Collision =
          (TailI0Only > 0 && EpiI0Only > 0 && EpiBB.pred_size() >= 2 &&
           TailI0Only + EpiI0Only > TailCycles);
      const bool FitsI0InTailCycles = (TailI0Only + EpiI0Only <= TailCycles);

      EligiblePreds.push_back({PredBB, UncondBr, TailOps, TailSlotTotal,
                               TailCycles, HasI0Collision, FitsI0InTailCycles,
                               LastCycleHasMemBlockingR12});
    }

    const bool AllPredsEligible =
        (EligiblePreds.size() == UniquePredCount) &&
        !EpiBB.hasAddressTaken() && !EpiBB.isInlineAsmBrIndirectTarget();
    bool AllDualPredsKillable = AllPredsEligible && UniquePredCount == 2 &&
                                EpiOps <= EpilogueUncondDupMaxOps;
    if (AllDualPredsKillable) {
      for (const EpiPredCand &Cand : EligiblePreds) {
        const bool ZeroGrowth =
            !Cand.HasI0Collision &&
            (Cand.UncondBr != nullptr && EpiSlotCost <= 3);
        const bool SinglePack =
            !Cand.HasI0Collision &&
            (Cand.TailOps + EpiSlotCost <= MaxCycleOps) &&
            (Cand.TailOps > 0 || Cand.UncondBr != nullptr);
        const bool DualKill =
            (Cand.UncondBr != nullptr) && Cand.FitsI0InTailCycles;
        if (!ZeroGrowth && !SinglePack && !DualKill) {
          AllDualPredsKillable = false;
          break;
        }
      }
    }

    for (const EpiPredCand &Cand : EligiblePreds) {
      // Profitability gate (strict zero-SG-regression discipline):
      //  1. Zero-growth jump elimination when EpiBB fits in 1 bundle (<= 3
      //     slots) and PredBB ends in an unconditional jump to EpiBB, OR
      //  2. Tail + EpiBB packs into a single <= 6-slot cycle, OR
      //  3. Single-predecessor / all-killable 2-pred epilogue merge (deletes
      //     EpiBB entirely, strictly saving bundles and stop groups), OR
      //  4. Multi-cycle zero-extra-SG absorption: PredBB already spans >= 2
      //     cycles with free I0 and total slot room so `mov.ret b0`/`mov pr`
      //     float into earlier cycles and the return cycle co-issues with
      //     PredBB's final cycle with zero added stop groups.
      const bool ZeroGrowthJumpElim =
          !Cand.HasI0Collision &&
          (Cand.UncondBr != nullptr && EpiSlotCost <= 3);
      const bool SingleCyclePack =
          !Cand.HasI0Collision &&
          (Cand.TailOps + EpiSlotCost <= MaxCycleOps) &&
          (Cand.TailOps > 0 || Cand.UncondBr != nullptr);
      const bool KillSmallEpi =
          (AllPredsEligible && UniquePredCount == 1 &&
           (Cand.UncondBr != nullptr || Cand.TailOps > 0)) ||
          AllDualPredsKillable;
      const bool MultiCycleZeroExtraSG =
          Cand.FitsI0InTailCycles && (Cand.UncondBr != nullptr) &&
          (EpiOps <= EpilogueUncondDupMaxOps) && (Cand.TailCycles >= 2) &&
          (Cand.TailSlotTotal + EpiSlotCost <= MaxCycleOps * Cand.TailCycles) &&
          !Cand.LastCycleHasMemBlockingR12 &&
          (AllPredsEligible || UniquePredCount <= EpilogueUncondDupMaxPreds);
      if (!ZeroGrowthJumpElim && !SingleCyclePack && !KillSmallEpi &&
          !MultiCycleZeroExtraSG)
        continue;

      MachineBasicBlock *PredBB = Cand.PredBB;
      MachineBasicBlock::iterator InsertPos =
          Cand.UncondBr ? Cand.UncondBr->getIterator() : PredBB->end();
      for (const MachineInstr *OrigMI : EpiInsts) {
        MachineInstr *Clone = MF.CloneMachineInstr(OrigMI);
        for (MachineOperand &MO : Clone->operands()) {
          if (MO.isReg() && MO.isUse())
            MO.setIsKill(false);
        }
        PredBB->insert(InsertPos, Clone);
      }
      if (Cand.UncondBr)
        Cand.UncondBr->eraseFromParent();
      PredBB->removeSuccessor(&EpiBB);
      fixupKillsPredicatedSafe(*PredBB, MRI, TRI);
      noteTinyEpilogueDups();
      CFGChanged = true;
      Changed = true;
    }

    if (EpiBB.pred_empty() && !EpiBB.hasAddressTaken() &&
        !EpiBB.isInlineAsmBrIndirectTarget())
      DeadEpiBBs.push_back(&EpiBB);
  }

  for (MachineBasicBlock *DeadBB : DeadEpiBBs) {
    assert((!MLI || !MLI->getLoopFor(DeadBB)) &&
           "Return epilogue must not belong to a loop");
    if (IA64MFI)
      IA64MFI->eraseBlockFromScopeMap(DeadBB);
    DeadBB->eraseFromParent();
  }

  return Changed;
}


} // namespace llvm::ia64_vliw
