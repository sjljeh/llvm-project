//===- IfConversionHyperblock.cpp - Hyperblock if-conversion helpers ------===//
//
// Part of the LLVM Project, under the Apache License v2.0 with LLVM Exceptions.
// See https://llvm.org/LICENSE.txt for license information.
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
//
//===----------------------------------------------------------------------===//
//
// Hyperblock formation, cold-exit diamond if-conversion, parallel compare
// reduction folding, and multi-way branch cascade collapsing for targets that
// enable hyperblock if-conversion.
//
//===----------------------------------------------------------------------===//

#include "IfConversionImpl.h"
#include "llvm/ADT/STLExtras.h"
#include "llvm/ADT/Statistic.h"
#include "llvm/CodeGen/MachineInstrBuilder.h"
#include "llvm/Support/Debug.h"
#include "llvm/Support/raw_ostream.h"
#include <algorithm>
#include <cassert>

using namespace llvm;
using namespace llvm::ifcvt;

STATISTIC(NumParOrAndCmFolds,
          "Number of parallel .or.andcm compare reductions folded");
STATISTIC(NumCascadeCaseA,
          "Number of unpredicated multi-way branch cascades collapsed");
STATISTIC(NumCascadeCaseB,
          "Number of predicated guard-ladder branch cascades collapsed");

bool IfConverterImpl::doesBlockClobberPredReg(const BBInfo &BBI,
                                              MCRegister PReg,
                                              const MachineFunction &MF,
                                              bool IgnoreInternalUnc) const {
  if (!PReg)
    return true;
  if (BBI.ClobbersAllPreds)
    return true;
  const auto &ClobList =
      IgnoreInternalUnc ? BBI.NonUncClobberedPredRegs : BBI.ClobberedPredRegs;
  for (MCRegister Clob : ClobList) {
    if (TRI->regsOverlap(Clob, PReg))
      return true;
  }
  if (BBI.ClobbersVolatilePreds && !TII->isPredRegCalleeSaved(MF, PReg))
    return true;
  return false;
}

bool IfConverterImpl::sharedRangeTouchesPreds(
    const MachineBasicBlock &MBB, MachineBasicBlock::const_iterator IB,
    MachineBasicBlock::const_iterator IE, ArrayRef<MCRegister> Preds) const {
  if (Preds.empty())
    return false;
  auto touches = [&](const MachineInstr &MI) {
    for (MCRegister P : Preds) {
      if (MI.readsRegister(P, TRI) || MI.modifiesRegister(P, TRI))
        return true;
    }
    return false;
  };
  for (const MachineInstr &MI : make_range(MBB.begin(), IB)) {
    if (touches(MI))
      return true;
  }
  for (const MachineInstr &MI : make_range(IE, MBB.end())) {
    if (touches(MI))
      return true;
  }
  return false;
}

/// Alpha-rename strictly local scratch predicates in \p InternalPreds inside
/// \p ArmBB whenever they collide with any predicate in \p AvoidPreds (or are
/// live-in to SiblingBB/JoinBB/ExtraBB). When \p DryRun is true, only verifies
/// feasibility without mutating \p ArmBB.
bool IfConverterImpl::renameConflictingInternalPreds(
    MachineBasicBlock &ArmBB, ArrayRef<MCRegister> InternalPreds,
    ArrayRef<MCRegister> AvoidPreds, const MachineBasicBlock *SiblingBB,
    const MachineBasicBlock *JoinBB, const MachineBasicBlock *ExtraBB,
    bool DryRun, SmallVectorImpl<MachineOperand> *UpdateCond,
    SmallVectorImpl<std::pair<MCRegister, MCRegister>> *OutMapping) const {
  if (OutMapping)
    OutMapping->clear();
  if (InternalPreds.empty())
    return true;

  auto collidesWithAvoid = [&](MCRegister R) {
    for (MCRegister A : AvoidPreds) {
      if (A && TRI->regsOverlap(R, A))
        return true;
    }
    return false;
  };

  SmallVector<MCRegister, 4> ToRename;
  for (MCRegister IntP : InternalPreds) {
    bool NeedsRename = collidesWithAvoid(IntP) ||
                       (SiblingBB && SiblingBB->isLiveIn(IntP)) ||
                       (JoinBB && JoinBB->isLiveIn(IntP)) ||
                       (ExtraBB && ExtraBB->isLiveIn(IntP));
    if (NeedsRename && !llvm::is_contained(ToRename, IntP))
      ToRename.push_back(IntP);
  }
  if (ToRename.empty())
    return true;

  // Never mutate a multi-predecessor block in place.
  if (ArmBB.pred_size() > 1)
    return false;

  ArrayRef<MCPhysReg> ScratchPool = TII->getScratchPredicatePool();
  if (ScratchPool.empty())
    return false;

  // Reject if ArmBB has barriers or debug uses of any predicate we must rename,
  // or if any renamed predicate is live-in or live-out of ArmBB.
  LivePhysRegs LiveOut(*TRI);
  LiveOut.addLiveOuts(ArmBB);
  for (MCRegister OldP : ToRename) {
    bool InPool = llvm::any_of(ScratchPool, [&](MCPhysReg R) {
      return MCRegister(R) == OldP;
    });
    if (!InPool || ArmBB.isLiveIn(OldP))
      return false;
    if (JoinBB && JoinBB->isLiveIn(OldP))
      return false;
    if (ExtraBB && ExtraBB->isLiveIn(OldP))
      return false;
    if (LiveOut.contains(OldP))
      return false;
  }

  // Collect all physical registers touched anywhere in ArmBB or SiblingBB so
  // chosen replacements cannot interfere or violate p1 != p2.
  SmallVector<MCRegister, 16> UsedRegs;
  auto recordBBRegs = [&](const MachineBasicBlock *MBB) {
    if (!MBB)
      return;
    for (const auto &LI : MBB->liveins())
      UsedRegs.push_back(LI.PhysReg);
    for (const MachineInstr &MI : *MBB) {
      if (MI.isInlineAsm() || TII->isPredicateBarrier(MI)) {
        // Conservatively forbid renaming across barriers.
        UsedRegs.push_back(MCRegister::from(0));
        return;
      }
      for (const MachineOperand &MO : MI.operands()) {
        if (MO.isReg() && MO.getReg().isPhysical())
          UsedRegs.push_back(MO.getReg().asMCReg());
      }
    }
  };
  recordBBRegs(&ArmBB);
  if (llvm::is_contained(UsedRegs, MCRegister::from(0)))
    return false;
  if (SiblingBB) {
    for (const auto &LI : SiblingBB->liveins())
      UsedRegs.push_back(LI.PhysReg);
    for (const MachineInstr &MI : *SiblingBB) {
      for (const MachineOperand &MO : MI.operands()) {
        if (MO.isReg() && MO.getReg().isPhysical())
          UsedRegs.push_back(MO.getReg().asMCReg());
      }
    }
  }
  for (MCRegister OldP : ToRename) {
    for (const MachineInstr &MI : ArmBB) {
      if (MI.isDebugInstr() && MI.readsRegister(OldP, TRI))
        return false;
    }
  }

  SmallVector<std::pair<MCRegister, MCRegister>, 4> Mapping;
  for (MCRegister OldP : ToRename) {
    MCRegister Chosen;
    for (MCPhysReg CandPhys : ScratchPool) {
      MCRegister Cand(CandPhys);
      if (MRI->isReserved(Cand))
        continue;
      if (collidesWithAvoid(Cand))
        continue;
      if (LiveOut.contains(Cand))
        continue;
      if (JoinBB && JoinBB->isLiveIn(Cand))
        continue;
      if (ExtraBB && ExtraBB->isLiveIn(Cand))
        continue;
      bool Clashes = false;
      for (MCRegister U : UsedRegs) {
        if (U && TRI->regsOverlap(Cand, U)) {
          Clashes = true;
          break;
        }
      }
      if (!Clashes) {
        Chosen = Cand;
        UsedRegs.push_back(Cand);
        break;
      }
    }
    if (!Chosen)
      return false;
    Mapping.push_back({OldP, Chosen});
  }

  if (OutMapping)
    OutMapping->assign(Mapping.begin(), Mapping.end());

  if (DryRun)
    return true;

  // Apply the exact alpha-renaming across all operands in ArmBB (and
  // UpdateCond if supplied).
  for (MachineInstr &MI : ArmBB) {
    for (MachineOperand &MO : MI.operands()) {
      if (!MO.isReg() || !MO.getReg().isPhysical())
        continue;
      MCRegister Reg = MO.getReg().asMCReg();
      for (auto [OldP, NewP] : Mapping) {
        if (Reg == OldP) {
          MO.setReg(NewP);
          break;
        }
      }
    }
  }
  if (UpdateCond) {
    for (MachineOperand &MO : *UpdateCond) {
      if (!MO.isReg() || !MO.getReg().isPhysical())
        continue;
      MCRegister Reg = MO.getReg().asMCReg();
      for (auto [OldP, NewP] : Mapping) {
        if (Reg == OldP) {
          MO.setReg(NewP);
          break;
        }
      }
    }
  }
  return true;
}

bool IfConverterImpl::canPredicateArmWithCond(
    const BBInfo &ArmBBI, ArrayRef<MachineOperand> Cond,
    ArrayRef<MachineOperand> SiblingCond, const MachineBasicBlock *SiblingBB,
    const MachineBasicBlock *JoinBB, ArrayRef<MCRegister> ExtraAvoid,
    SmallVectorImpl<std::pair<MCRegister, MCRegister>> *OutMapping,
    const MachineBasicBlock *ExtraBB) const {
  if (!EnableHyperblock)
    return true;
  MCRegister PReg = extractCondPredReg(Cond);
  if (!PReg)
    return false;
  MCRegister SibPReg = extractCondPredReg(SiblingCond);
  const MachineFunction &MF = *ArmBBI.BB->getParent();

  // Critical call-surviving predicate invariant: if the arm executes
  // instructions after a predicated call, the qualifying predicate MUST
  // survive the call (i.e., be callee-saved and already saved in MF).
  if (ArmBBI.HasPostCallOps &&
      doesBlockClobberPredReg(ArmBBI, PReg, MF, /*IgnoreInternalUnc=*/true))
    return false;

  // Reject if a non-renamable instruction in the arm clobbers PReg or all preds.
  if (ArmBBI.ClobbersAllPreds)
    return false;
  for (MCRegister Clob : ArmBBI.NonUncClobberedPredRegs) {
    if (TRI->regsOverlap(Clob, PReg))
      return false;
  }

  // For nested hyperblocks containing internal unconditional compares
  // (`cmp*.unc`), verify that any colliding internal predicates can be
  // alpha-renamed to free scratch predicates before merging.
  if (ArmBBI.HasNestedPreds || !ArmBBI.InternalUncPreds.empty()) {
    if (ArmBBI.HyperblockDepth + 1 > MaxHyperblockNestingDepth)
      return false;
    SmallVector<MCRegister, 6> Avoid = {PReg};
    if (SibPReg)
      Avoid.push_back(SibPReg);
    Avoid.append(ExtraAvoid.begin(), ExtraAvoid.end());
    if (!renameConflictingInternalPreds(*ArmBBI.BB, ArmBBI.InternalUncPreds,
                                        Avoid, SiblingBB, JoinBB, ExtraBB,
                                        /*DryRun=*/true, /*UpdateCond=*/nullptr,
                                        OutMapping))
      return false;
  }
  return true;
}

bool IfConverterImpl::isDiamondArmDupProfitable(
    const MachineBasicBlock &HeaderBB, const BBInfo &ArmBBI,
    BranchProbability EdgeProb) const {
  if (!EnableHyperblock || !MBFI)
    return false;
  const Function &F = HeaderBB.getParent()->getFunction();
  if (F.hasMinSize() || F.hasOptSize())
    return false;
  if (ArmBBI.CannotBeCopied || ArmBBI.HasPredicableCall ||
      ArmBBI.HasNestedPreds || !ArmBBI.IsBrAnalyzable ||
      !ArmBBI.BrCond.empty() || ArmBBI.BB->hasAddressTaken())
    return false;
  if (ArmBBI.NonPredSize == 0 || ArmBBI.NonPredSize > MaxDiamondTailDupInsts)
    return false;
  BranchProbability MinProb = ArmBBI.NonPredSize <= 2
                                  ? BranchProbability(35, 100)
                                  : BranchProbability(60, 100);
  if (EdgeProb < MinProb)
    return false;
  BlockFrequency ArmFreq = MBFI->getBlockFreq(ArmBBI.BB);
  if (ArmFreq.getFrequency() == 0)
    return false;
  BlockFrequency EdgeFreq = MBFI->getBlockFreq(&HeaderBB) * EdgeProb;
  return EdgeFreq >= ArmFreq * MinProb;
}

bool IfConverterImpl::isHyperblockTriangleProfitable(
    const BBInfo &HeaderBBI, const BBInfo &CvtBBI, unsigned Dups,
    BranchProbability Prob) const {
  if (!EnableHyperblock)
    return true;
  if (HeaderBBI.HyperblockBBCount + CvtBBI.HyperblockBBCount > MaxHyperblockBBs)
    return false;
  if (CvtBBI.HyperblockDepth + 1 > MaxHyperblockNestingDepth)
    return false;
  if (HeaderBBI.BB->size() + CvtBBI.NonPredSize > MaxHyperblockMergedInsts)
    return false;

  const Function &F = HeaderBBI.BB->getParent()->getFunction();
  if ((F.hasMinSize() || F.hasOptSize()) && Dups > 0)
    return false;

  // Never merge cold error/recovery blocks (P < 0.05) into hot paths unless
  // trivial (<= 2 ops with no call).
  const BranchProbability ColdThresh(5, 100);
  if (Prob < ColdThresh &&
      (CvtBBI.HasPredicableCall || CvtBBI.NonPredSize > 2))
    return false;

  if (CvtBBI.HasPredicableCall && CvtBBI.NonPredSize > 8)
    return false;

  // Issue-width-aware profitability estimate using TargetSchedModel.
  unsigned EffWidth = std::clamp(SchedModel.getIssueWidth(), 1U, 6U);
  double P = static_cast<double>(Prob.getNumerator()) /
             static_cast<double>(BranchProbability::getDenominator());
  double PMin = std::min(P, 1.0 - P);
  double PMisp = (PMin < 0.05) ? 0.0 : (0.5 * PMin);
  double MispSave = PMisp * TII->getBranchMispredictPenalty() + 1.0;

  double ArmWork = static_cast<double>(CvtBBI.NonPredSize + CvtBBI.ExtraCost);
  double ArmCycles = ArmWork / static_cast<double>(EffWidth);
  double SerialCycles = P * ArmCycles + MispSave;
  double MergedCycles = ArmCycles + 0.35 * static_cast<double>(Dups);
  return SerialCycles >= MergedCycles - 0.5;
}

bool IfConverterImpl::isHyperblockDiamondProfitable(
    const BBInfo &HeaderBBI, const BBInfo &TBBI, const BBInfo &FBBI,
    unsigned SharedDups, unsigned TailDupOps, BranchProbability TrueProb,
    bool HasColdExit) const {
  if (!EnableHyperblock)
    return true;
  if (HeaderBBI.HyperblockBBCount + TBBI.HyperblockBBCount +
          FBBI.HyperblockBBCount >
      MaxHyperblockBBs)
    return false;
  unsigned NewDepth = std::max(TBBI.HyperblockDepth, FBBI.HyperblockDepth) + 1;
  if (NewDepth > MaxHyperblockNestingDepth)
    return false;

  unsigned TOps = TBBI.NonPredSize > SharedDups ? TBBI.NonPredSize - SharedDups : 0;
  unsigned FOps = FBBI.NonPredSize > SharedDups ? FBBI.NonPredSize - SharedDups : 0;
  unsigned TotalPredOps = TOps + FOps;
  if (HeaderBBI.BB->size() + TotalPredOps > MaxHyperblockMergedInsts)
    return false;

  bool DualCall = TBBI.HasPredicableCall && FBBI.HasPredicableCall;
  unsigned MaxOps = DualCall ? 20U : (HasColdExit ? 16U : 20U);
  if (TotalPredOps == 0 || TotalPredOps > MaxOps)
    return false;

  const Function &F = HeaderBBI.BB->getParent()->getFunction();
  if ((F.hasMinSize() || F.hasOptSize()) && (TailDupOps > 0 || HasColdExit))
    return false;

  unsigned EffWidth = std::clamp(SchedModel.getIssueWidth(), 1U, 6U);
  double PT = static_cast<double>(TrueProb.getNumerator()) /
              static_cast<double>(BranchProbability::getDenominator());
  double PF = 1.0 - PT;
  double PMin = std::min(PT, PF);
  double PMisp = (PMin < 0.05) ? 0.0 : (0.5 * PMin);
  double MispSave = PMisp * TII->getBranchMispredictPenalty() + 1.0;

  double TCycles = std::max(
      static_cast<double>(TBBI.ExtraCost + 1),
      static_cast<double>(TOps) / static_cast<double>(EffWidth));
  double FCycles = std::max(
      static_cast<double>(FBBI.ExtraCost + 1),
      static_cast<double>(FOps) / static_cast<double>(EffWidth));
  double SerialCycles = PT * TCycles + PF * FCycles + MispSave;

  // On wide EPIC machines, mutually-exclusive diamond arms execute in parallel.
  double MergedResource =
      static_cast<double>(TotalPredOps) / static_cast<double>(EffWidth);
  double MergedCycles =
      std::max({TCycles, FCycles, MergedResource}) +
      0.35 * static_cast<double>(TailDupOps);
  return SerialCycles >= MergedCycles - 0.5;
}


/// ValidDiamondColdExit - Check whether HeaderBBI -> {TrueBBI, FalseBBI} forms
/// a diamond where one arm has a cold side-exit edge (P < 0.05) guarded by a
/// locally-defined unconditional compare (`cmp*.unc`), while both arms' hot
/// paths rejoin at TailBB.
bool IfConverterImpl::ValidDiamondColdExit(
    const BBInfo &HeaderBBI, BBInfo &TrueBBI, BBInfo &FalseBBI,
    ArrayRef<MachineOperand> TrueCond, ArrayRef<MachineOperand> FalseCond,
    bool &ExitOnTrue, MachineBasicBlock *&TailBB,
    MachineBasicBlock *&ColdBB) const {
  if (!EnableHyperblock || TrueCond.empty() || FalseCond.empty())
    return false;
  if (TrueBBI.IsBeingAnalyzed || TrueBBI.IsDone ||
      FalseBBI.IsBeingAnalyzed || FalseBBI.IsDone)
    return false;
  if (TrueBBI.BB == FalseBBI.BB ||
      TrueBBI.BB->pred_size() != 1 || FalseBBI.BB->pred_size() != 1 ||
      TrueBBI.BB->hasAddressTaken() || FalseBBI.BB->hasAddressTaken())
    return false;
  if (!TrueBBI.IsBrAnalyzable || !FalseBBI.IsBrAnalyzable)
    return false;

  bool TrueHasSplit = !TrueBBI.BrCond.empty() && TrueBBI.TrueBB && TrueBBI.FalseBB;
  bool FalseHasSplit = !FalseBBI.BrCond.empty() && FalseBBI.TrueBB && FalseBBI.FalseBB;
  if (TrueHasSplit == FalseHasSplit)
    return false;

  ExitOnTrue = TrueHasSplit;
  BBInfo &ExitArm = ExitOnTrue ? TrueBBI : FalseBBI;
  BBInfo &PlainArm = ExitOnTrue ? FalseBBI : TrueBBI;
  ArrayRef<MachineOperand> ExitArmCond = ExitOnTrue ? TrueCond : FalseCond;
  ArrayRef<MachineOperand> PlainArmCond = ExitOnTrue ? FalseCond : TrueCond;

  if (!PlainArm.BrCond.empty() || PlainArm.FalseBB)
    return false;
  if (ExitArm.BB->succ_size() != 2 || PlainArm.BB->succ_size() != 1)
    return false;
  TailBB = PlainArm.TrueBB ? PlainArm.TrueBB : getNextBlock(*PlainArm.BB);
  if (!TailBB || !PlainArm.BB->isSuccessor(TailBB) || TailBB == HeaderBBI.BB ||
      TailBB == TrueBBI.BB || TailBB == FalseBBI.BB)
    return false;

  bool NeedRevExit = false;
  if (ExitArm.FalseBB == TailBB && ExitArm.TrueBB != TailBB) {
    ColdBB = ExitArm.TrueBB;
    NeedRevExit = false;
  } else if (ExitArm.TrueBB == TailBB && ExitArm.FalseBB != TailBB) {
    ColdBB = ExitArm.FalseBB;
    NeedRevExit = true;
  } else {
    return false;
  }

  if (!ColdBB || ColdBB == HeaderBBI.BB || ColdBB == TrueBBI.BB ||
      ColdBB == FalseBBI.BB)
    return false;
  if (NeedRevExit && !ExitArm.IsBrReversible)
    return false;

  // Cold side-exit threshold: P(ExitArm -> ColdBB) < 0.05.
  if (MBPI->getEdgeProbability(ExitArm.BB, ColdBB) >=
      BranchProbability(5, 100))
    return false;

  // Determine the predicate guarding the cold side-exit branch.
  SmallVector<MachineOperand, 4> ExitBrCond(ExitArm.BrCond.begin(),
                                            ExitArm.BrCond.end());
  if (NeedRevExit && TII->reverseBranchCondition(ExitBrCond))
    return false;
  MCRegister ExitPred = extractCondPredReg(ExitBrCond);
  MCRegister ExitArmPReg = extractCondPredReg(ExitArmCond);
  MCRegister PlainArmPReg = extractCondPredReg(PlainArmCond);
  if (!ExitPred || !ExitArmPReg || !PlainArmPReg)
    return false;

  // Locate the defining compare of ExitPred inside ExitArm. It MUST be an
  // unpredicated unconditional predicate def (`cmp*.unc`) so predicating it
  // on ExitArmPReg guarantees ExitPred == 0 whenever ExitArmPReg == 0, and
  // no call or predicate barrier may intervene before the cold-exit branch.
  MachineBasicBlock::iterator FirstTerm = ExitArm.BB->getFirstTerminator();
  MachineInstr *DefCmp = nullptr;
  for (auto It = FirstTerm; It != ExitArm.BB->begin();) {
    --It;
    if (It->isDebugInstr() || It->isMetaInstruction())
      continue;
    if (It->isCall() || TII->isPredicateBarrier(*It))
      return false;
    if (It->modifiesRegister(ExitPred, TRI)) {
      DefCmp = &*It;
      break;
    }
  }
  if (!DefCmp || !DefCmp->isCompare() || !TII->isUncondPredicateDef(*DefCmp) ||
      TII->isPredicated(*DefCmp))
    return false;

  // Rescan the non-terminator instructions of both arms.
  BBInfo ExitCalc, PlainCalc;
  ExitCalc.BB = ExitArm.BB;
  PlainCalc.BB = PlainArm.BB;
  ExitCalc.IsBrAnalyzable = ExitArm.IsBrAnalyzable;
  PlainCalc.IsBrAnalyzable = PlainArm.IsBrAnalyzable;
  ExitCalc.Predicate = ExitArm.Predicate;
  PlainCalc.Predicate = PlainArm.Predicate;
  ExitCalc.HyperblockBBCount = ExitArm.HyperblockBBCount;
  PlainCalc.HyperblockBBCount = PlainArm.HyperblockBBCount;
  ExitCalc.HyperblockDepth = ExitArm.HyperblockDepth;
  PlainCalc.HyperblockDepth = PlainArm.HyperblockDepth;

  auto EBegin = ExitArm.BB->begin(), EEnd = FirstTerm;
  auto PBegin = PlainArm.BB->begin(), PEnd = PlainArm.BB->getFirstTerminator();
  ScanInstructions(ExitCalc, EBegin, EEnd, /*BranchUnpredicable=*/true);
  if (ExitCalc.IsUnpredicable)
    return false;
  ScanInstructions(PlainCalc, PBegin, PEnd, /*BranchUnpredicable=*/true);
  if (PlainCalc.IsUnpredicable)
    return false;

  if (ExitCalc.HyperblockDepth + 1 > MaxHyperblockNestingDepth ||
      PlainCalc.HyperblockDepth + 1 > MaxHyperblockNestingDepth)
    return false;

  // Verify ExitPred and any internal `.unc` predicates in ExitArm/PlainArm can
  // avoid colliding with outer predicates and each other (alpha-renaming local
  // scratch predicates inside ExitArm/PlainArm if needed).
  SmallVector<MCRegister, 4> ExitAvoid = {ExitArmPReg, PlainArmPReg};
  SmallVector<std::pair<MCRegister, MCRegister>, 4> ExitMap;
  if (!renameConflictingInternalPreds(*ExitArm.BB, ExitCalc.InternalUncPreds,
                                      ExitAvoid, PlainArm.BB, TailBB, ColdBB,
                                      /*DryRun=*/true, &ExitBrCond, &ExitMap))
    return false;
  MCRegister FinalExitPred = ExitPred;
  for (auto [OldP, NewP] : ExitMap) {
    if (OldP == ExitPred) {
      FinalExitPred = NewP;
      break;
    }
  }
  SmallVector<MCRegister, 6> PlainExtraAvoid = {FinalExitPred};
  for (auto [OldP, NewP] : ExitMap)
    PlainExtraAvoid.push_back(NewP);
  if (!canPredicateArmWithCond(PlainCalc, PlainArmCond, ExitArmCond, ExitArm.BB,
                               TailBB, PlainExtraAvoid, /*OutMapping=*/nullptr,
                               ColdBB))
    return false;

  // Also verify ExitArm's call-surviving predicate invariant.
  const MachineFunction &MF = *HeaderBBI.BB->getParent();
  if (ExitCalc.HasPostCallOps &&
      doesBlockClobberPredReg(ExitCalc, ExitArmPReg, MF,
                              /*IgnoreInternalUnc=*/true))
    return false;
  if (ExitCalc.ClobbersAllPreds)
    return false;
  for (MCRegister Clob : ExitCalc.NonUncClobberedPredRegs) {
    if (TRI->regsOverlap(Clob, ExitArmPReg))
      return false;
  }

  // Ensure PlainArm does not clobber the (possibly renamed) FinalExitPred via
  // a non-renamable clobber (e.g., call regmask, barrier, or non-unc def), and
  // that at least one arm ordering preserves the second arm's qualifying pred.
  if (doesBlockClobberPredReg(PlainCalc, FinalExitPred, MF,
                              /*IgnoreInternalUnc=*/true))
    return false;
  bool ExitFirstOK = !doesBlockClobberPredReg(ExitCalc, PlainArmPReg, MF,
                                              /*IgnoreInternalUnc=*/true);
  bool PlainFirstOK = !doesBlockClobberPredReg(PlainCalc, ExitArmPReg, MF,
                                               /*IgnoreInternalUnc=*/true);
  if (!ExitFirstOK && !PlainFirstOK)
    return false;

  BranchProbability TrueProb =
      MBPI->getEdgeProbability(HeaderBBI.BB, TrueBBI.BB);
  return isHyperblockDiamondProfitable(HeaderBBI, ExitOnTrue ? ExitCalc : PlainCalc,
                                       ExitOnTrue ? PlainCalc : ExitCalc,
                                       /*SharedDups=*/0, /*TailDupOps=*/0,
                                       TrueProb, /*HasColdExit=*/true);
}


/// If-convert a diamond where one arm has a cold side-exit edge (P < 0.05)
/// guarded by an internal unconditional compare (`cmp*.unc`), while both arms'
/// hot paths rejoin at TailBB.
bool IfConverterImpl::IfConvertDiamondColdExit(BBInfo &BBI) {
  if (!EnableHyperblock || !BBI.TrueBB || !BBI.FalseBB)
    return false;

  BBInfo &TrueBBI = BBAnalysis[BBI.TrueBB->getNumber()];
  BBInfo &FalseBBI = BBAnalysis[BBI.FalseBB->getNumber()];

  SmallVector<MachineOperand, 4> RevCond(BBI.BrCond.begin(), BBI.BrCond.end());
  if (TII->reverseBranchCondition(RevCond))
    return false;

  bool ExitOnTrue = false;
  MachineBasicBlock *TailBB = nullptr;
  MachineBasicBlock *ColdBB = nullptr;
  if (!ValidDiamondColdExit(BBI, TrueBBI, FalseBBI, BBI.BrCond, RevCond,
                            ExitOnTrue, TailBB, ColdBB))
    return false;

  BBInfo &ExitArm = ExitOnTrue ? TrueBBI : FalseBBI;
  BBInfo &PlainArm = ExitOnTrue ? FalseBBI : TrueBBI;
  SmallVector<MachineOperand, 4> ExitArmCond = ExitOnTrue ? BBI.BrCond : RevCond;
  SmallVector<MachineOperand, 4> PlainArmCond = ExitOnTrue ? RevCond : BBI.BrCond;

  bool NeedRevExit = (ExitArm.TrueBB == TailBB);
  SmallVector<MachineOperand, 4> ExitBrCond(ExitArm.BrCond.begin(),
                                            ExitArm.BrCond.end());
  if (NeedRevExit && TII->reverseBranchCondition(ExitBrCond))
    return false;

  DebugLoc ExitDL;
  if (auto TermIt = ExitArm.BB->getFirstTerminator(); TermIt != ExitArm.BB->end())
    ExitDL = TermIt->getDebugLoc();

  // Rescan the non-terminator instructions of both arms so all internal
  // predicate and clobber checks are exact.
  BBInfo ExitCalc, PlainCalc;
  ExitCalc.BB = ExitArm.BB;
  PlainCalc.BB = PlainArm.BB;
  ExitCalc.IsBrAnalyzable = ExitArm.IsBrAnalyzable;
  PlainCalc.IsBrAnalyzable = PlainArm.IsBrAnalyzable;
  ExitCalc.Predicate = ExitArm.Predicate;
  PlainCalc.Predicate = PlainArm.Predicate;
  auto EBegin = ExitArm.BB->begin(), EEnd = ExitArm.BB->getFirstTerminator();
  auto PBegin = PlainArm.BB->begin(), PEnd = PlainArm.BB->getFirstTerminator();
  ScanInstructions(ExitCalc, EBegin, EEnd, /*BranchUnpredicable=*/true);
  if (ExitCalc.IsUnpredicable)
    return false;
  ScanInstructions(PlainCalc, PBegin, PEnd, /*BranchUnpredicable=*/true);
  if (PlainCalc.IsUnpredicable)
    return false;

  // Atomically dry-run alpha-renaming on BOTH arms before mutating either arm.
  MCRegister ExitArmPReg = extractCondPredReg(ExitArmCond);
  MCRegister PlainArmPReg = extractCondPredReg(PlainArmCond);
  MCRegister ExitPred = extractCondPredReg(ExitBrCond);
  SmallVector<MCRegister, 4> ExitAvoid = {ExitArmPReg, PlainArmPReg};
  SmallVector<std::pair<MCRegister, MCRegister>, 4> ExitMap;
  if (!ExitCalc.InternalUncPreds.empty() &&
      !renameConflictingInternalPreds(*ExitArm.BB, ExitCalc.InternalUncPreds,
                                      ExitAvoid, PlainArm.BB, TailBB, ColdBB,
                                      /*DryRun=*/true, &ExitBrCond, &ExitMap))
    return false;
  MCRegister FinalExitPred = ExitPred;
  for (auto [OldP, NewP] : ExitMap) {
    if (OldP == ExitPred) {
      FinalExitPred = NewP;
      break;
    }
  }
  SmallVector<MCRegister, 6> PlainAvoid = {ExitArmPReg, PlainArmPReg};
  if (FinalExitPred)
    PlainAvoid.push_back(FinalExitPred);
  for (auto [OldP, NewP] : ExitMap)
    PlainAvoid.push_back(NewP);
  if (!PlainCalc.InternalUncPreds.empty() &&
      !renameConflictingInternalPreds(*PlainArm.BB, PlainCalc.InternalUncPreds,
                                      PlainAvoid, ExitArm.BB, TailBB, ColdBB,
                                      /*DryRun=*/true))
    return false;

  // Both dry-runs succeeded; now apply the alpha-renamings cleanly.
  if (!ExitCalc.InternalUncPreds.empty()) {
    bool RenamedE = renameConflictingInternalPreds(
        *ExitArm.BB, ExitCalc.InternalUncPreds, ExitAvoid, PlainArm.BB, TailBB,
        ColdBB, /*DryRun=*/false, &ExitBrCond);
    assert(RenamedE && "DryRun succeeded but ExitArm rename failed");
    (void)RenamedE;
  }
  if (!PlainCalc.InternalUncPreds.empty()) {
    bool RenamedP = renameConflictingInternalPreds(
        *PlainArm.BB, PlainCalc.InternalUncPreds, PlainAvoid, ExitArm.BB,
        TailBB, ColdBB, /*DryRun=*/false);
    assert(RenamedP && "DryRun succeeded but PlainArm rename failed");
    (void)RenamedP;
  }

  // Order the two arms so Arm1 never clobbers Arm2's predicate.
  const MachineFunction &MF = *BBI.BB->getParent();
  MCRegister PlainPReg = extractCondPredReg(PlainArmCond);
  bool ExitFirst = !doesBlockClobberPredReg(ExitCalc, PlainPReg, MF,
                                            /*IgnoreInternalUnc=*/true);

  BBInfo *Arm1 = ExitFirst ? &ExitArm : &PlainArm;
  BBInfo *Arm2 = ExitFirst ? &PlainArm : &ExitArm;
  SmallVector<MachineOperand, 4> *Cond1 =
      ExitFirst ? &ExitArmCond : &PlainArmCond;
  SmallVector<MachineOperand, 4> *Cond2 =
      ExitFirst ? &PlainArmCond : &ExitArmCond;

  // Capture original edge probabilities before mutating CFG.
  BranchProbability PHeaderExit =
      MBPI->getEdgeProbability(BBI.BB, ExitArm.BB);
  BranchProbability PHeaderPlain =
      MBPI->getEdgeProbability(BBI.BB, PlainArm.BB);
  BranchProbability PExitCold =
      MBPI->getEdgeProbability(ExitArm.BB, ColdBB);
  BranchProbability PExitTail =
      MBPI->getEdgeProbability(ExitArm.BB, TailBB);

  // Initialize Redefs with entry live-ins of both arms (never TailBB/ColdBB
  // live-ins, which may be defined inside ExitArm or PlainArm).
  Redefs.init(*TRI);
  if (MRI->tracksLiveness()) {
    Redefs.addLiveInsNoPristines(*Arm1->BB);
    Redefs.addLiveInsNoPristines(*Arm2->BB);
  }
  clearStaleKillFlags(*Arm1->BB);
  clearStaleKillFlags(*Arm2->BB);

  // Remove branches from header and both arms.
  BBI.NonPredSize -= TII->removeBranch(*BBI.BB);
  Arm1->NonPredSize -= TII->removeBranch(*Arm1->BB);
  Arm2->NonPredSize -= TII->removeBranch(*Arm2->BB);

  // Predicate both arms and merge their non-branch bodies into BBI.BB.
  PredicateBlock(*Arm1, Arm1->BB->end(), *Cond1);
  PredicateBlock(*Arm2, Arm2->BB->end(), *Cond2);
  MergeBlocks(BBI, *Arm1, /*AddEdges=*/false);
  MergeBlocks(BBI, *Arm2, /*AddEdges=*/false);

  // Update CFG edges: remove the two merged arm blocks and wire ColdBB/TailBB.
  BBI.BB->removeSuccessor(TrueBBI.BB);
  BBI.BB->removeSuccessor(FalseBBI.BB, true);

  BranchProbability NewColdProb = PHeaderExit * PExitCold;
  BranchProbability NewTailProb = PHeaderPlain + PHeaderExit * PExitTail;

  BBI.BB->addSuccessor(ColdBB, NewColdProb);
  BBI.BB->addSuccessor(TailBB, NewTailProb);
  BBI.BB->normalizeSuccProbs();

  bool FallsToTail = canFallThroughTo(*BBI.BB, *TailBB);
  TII->insertBranch(*BBI.BB, ColdBB, FallsToTail ? nullptr : TailBB, ExitBrCond,
                    ExitDL);
  BBI.HasFallThrough = FallsToTail;

  if (TrueBBI.HasPredicableCall || FalseBBI.HasPredicableCall)
    noteHyperblockPredCall();
  if (TrueBBI.HasNestedPreds || FalseBBI.HasNestedPreds)
    noteHyperblockNested();

  BBI.HyperblockBBCount +=
      TrueBBI.HyperblockBBCount + FalseBBI.HyperblockBBCount;
  BBI.HyperblockDepth =
      std::max({BBI.HyperblockDepth, TrueBBI.HyperblockDepth + 1,
                FalseBBI.HyperblockDepth + 1});
  bool CanNestMore = BBI.HyperblockBBCount < MaxHyperblockBBs &&
                     BBI.HyperblockDepth < MaxHyperblockNestingDepth;
  BBI.IsDone = !CanNestMore;
  BBI.IsAnalyzed = false;
  TrueBBI.IsDone = true;
  FalseBBI.IsDone = true;
  InvalidatePreds(*BBI.BB);
  return true;
}

namespace {

/// Extract target MBB and predicate register from a direct conditional branch
/// terminator (using TargetInstrInfo::extractPredicate and MBB operand).
static bool parseDirectBranchTerm(const MachineInstr &MI,
                                  const TargetInstrInfo &TII,
                                  MachineBasicBlock *&OutTarget,
                                  MCRegister &OutPred) {
  OutTarget = nullptr;
  OutPred = MCRegister();
  if (!MI.isBranch() || MI.isIndirectBranch() || MI.isInlineAsm() ||
      MI.hasUnmodeledSideEffects() || TII.isPredicateBarrier(MI))
    return false;
  for (const MachineOperand &MO : MI.operands()) {
    if (MO.isMBB()) {
      if (OutTarget)
        return false; // Multiple MBB operands (not a simple direct branch).
      OutTarget = MO.getMBB();
    }
  }
  if (!OutTarget)
    return false;
  bool IsInv = false;
  Register Pred = TII.extractPredicate(MI, IsInv);
  if (IsInv)
    return false;
  if (Pred.isValid()) {
    if (!Pred.isPhysical() || !MI.isConditionalBranch())
      return false;
    OutPred = Pred.asMCReg();
  } else {
    // Reject counted/modulo-scheduled loop branches (e.g. br.cloop/br.ctop)
    // which are unpredicated branches without barrier semantics.
    if (!MI.isUnconditionalBranch())
      return false;
  }
  return true;
}

/// Find the defining compare of \p PredReg inside \p MBB scanning backwards
/// from \p EndIt, returning nullptr if clobbered by a non-compare or barrier.
static MachineInstr *findLocalPredDefCmp(MachineBasicBlock &MBB,
                                         MachineBasicBlock::iterator EndIt,
                                         MCRegister PredReg,
                                         const TargetInstrInfo &TII,
                                         const TargetRegisterInfo &TRI) {
  for (auto It = EndIt; It != MBB.begin();) {
    --It;
    if (It->isDebugInstr() || It->isMetaInstruction())
      continue;
    if (It->isCall() || It->isInlineAsm() || TII.isPredicateBarrier(*It))
      return nullptr;
    if (It->modifiesRegister(PredReg, &TRI)) {
      if (!It->isCompare())
        return nullptr;
      return &*It;
    }
  }
  return nullptr;
}

/// Find a live, unmodified complementary predicate for \p PredReg defined in
/// \p MBB by an unpredicated dual-complement compare (or `.or.andcm` chain
/// anchored by one). Returns invalid MCRegister if none exists.
static MCRegister findLiveComplementPred(MachineBasicBlock &MBB,
                                         MachineBasicBlock::iterator EndIt,
                                         MCRegister PredReg,
                                         const TargetInstrInfo &TII,
                                         const TargetRegisterInfo &TRI,
                                         MachineInstr **OutDefCmp = nullptr) {
  using Kind = TargetInstrInfo::PredicateDefKind;
  if (OutDefCmp)
    *OutDefCmp = nullptr;
  if (!PredReg.isValid() || TRI.isConstantPhysReg(PredReg))
    return MCRegister();

  MCRegister ChainComp;
  SmallPtrSet<const MachineInstr *, 4> ChainParCmps;
  for (auto It = EndIt; It != MBB.begin();) {
    --It;
    if (It->isDebugInstr() || It->isMetaInstruction())
      continue;
    if (It->isCall() || It->isInlineAsm() || TII.isPredicateBarrier(*It))
      return MCRegister();
    if (!It->modifiesRegister(PredReg, &TRI))
      continue;

    auto Info = TII.analyzeComparePredicate(*It);
    if (Info.Kind == Kind::ParallelOrAndCm && !Info.QualPred.isValid() &&
        Info.TruePred.isValid() && Info.FalsePred.isValid() &&
        Info.TruePred.isPhysical() && Info.FalsePred.isPhysical()) {
      MCRegister Comp;
      if (Info.TruePred == PredReg)
        Comp = Info.FalsePred.asMCReg();
      else if (Info.FalsePred == PredReg)
        Comp = Info.TruePred.asMCReg();
      bool CompDeadOnPar = false;
      if (Comp.isValid()) {
        for (const MachineOperand &MO : It->defs()) {
          if (MO.isReg() && MO.getReg() == Comp && MO.isDead()) {
            CompDeadOnPar = true;
            break;
          }
        }
      }
      if (!CompDeadOnPar && Comp.isValid() && !TRI.isConstantPhysReg(Comp) &&
          Comp != PredReg && (!ChainComp || ChainComp == Comp)) {
        ChainComp = Comp;
        ChainParCmps.insert(&*It);
        continue;
      }
      return MCRegister();
    }

    if ((Info.Kind == Kind::Unconditional || Info.Kind == Kind::Normal) &&
        !Info.QualPred.isValid() && Info.TruePred.isValid() &&
        Info.FalsePred.isValid() && Info.TruePred.isPhysical() &&
        Info.FalsePred.isPhysical()) {
      MCRegister Comp;
      if (Info.TruePred == PredReg)
        Comp = Info.FalsePred.asMCReg();
      else if (Info.FalsePred == PredReg)
        Comp = Info.TruePred.asMCReg();
      else
        return MCRegister();

      if (Comp == PredReg || TRI.isConstantPhysReg(Comp))
        return MCRegister();
      if (ChainComp && ChainComp != Comp)
        return MCRegister();

      // Verify Comp is neither dead on the defining compare nor modified/killed
      // before EndIt (ignoring `.or.andcm` instructions in the same chain).
      bool CompDead = false;
      for (const MachineOperand &MO : It->defs()) {
        if (MO.isReg() && MO.getReg() == Comp && MO.isDead()) {
          CompDead = true;
          break;
        }
      }
      if (CompDead)
        return MCRegister();

      for (auto Fwd = std::next(It); Fwd != EndIt; ++Fwd) {
        if (Fwd->isDebugInstr() || Fwd->isMetaInstruction())
          continue;
        if (ChainParCmps.contains(&*Fwd))
          continue;
        if (Fwd->isCall() || Fwd->isInlineAsm() ||
            TII.isPredicateBarrier(*Fwd) || Fwd->modifiesRegister(Comp, &TRI) ||
            Fwd->killsRegister(Comp, &TRI))
          return MCRegister();
      }
      if (OutDefCmp)
        *OutDefCmp = &*It;
      return Comp;
    }
    return MCRegister();
  }
  return MCRegister();
}

static bool hasFrameFlagInMBB(const MachineBasicBlock &MBB) {
  for (const MachineInstr &MI : MBB) {
    if (MI.getFlag(MachineInstr::FrameSetup) ||
        MI.getFlag(MachineInstr::FrameDestroy))
      return true;
  }
  return false;
}

static bool isPureFaultFreeCascadeOp(const MachineInstr &MI,
                                     const MachineFunction &MF,
                                     const TargetInstrInfo &TII,
                                     const MachineBasicBlock *PredBB = nullptr) {
  if (MI.isDebugInstr() || MI.isMetaInstruction() || MI.isPosition())
    return true;
  if (MI.isTerminator() || MI.isBranch() || MI.isReturn() || MI.isCall() ||
      MI.isInlineAsm() || MI.isBundle() || MI.isBarrier() || MI.isConvergent() ||
      MI.hasUnmodeledSideEffects() || MI.mayStore() || MI.hasOrderedMemoryRef() ||
      MI.mayRaiseFPException() || MI.getDesc().isTrap() ||
      TII.isPredicateBarrier(MI) || TII.isPredicated(MI))
    return false;
  if (MI.mayLoad()) {
    // If PredBB already contains predicated instructions (post-if-conversion),
    // a predicated op on the non-B1 path could overwrite or leave uninitialized
    // the base pointer of a safe-MMO load in B1; do not hoist unpredicated.
    if (PredBB) {
      for (auto It = PredBB->begin(), End = PredBB->getFirstTerminator();
           It != End; ++It) {
        if (!It->isDebugInstr() && !It->isMetaInstruction() &&
            TII.isPredicated(*It))
          return false;
      }
    }
    return TII.isSafeMemoryAddress(MI, MF);
  }
  return TII.isSafeToSpeculateALU(MI);
}

static bool overlapsLivePhysRegs(MCRegister Reg, const LivePhysRegs &Live,
                                 const TargetRegisterInfo &TRI) {
  if (Live.contains(Reg))
    return true;
  for (MCRegAliasIterator A(Reg, &TRI, false); A.isValid(); ++A) {
    if (Live.contains(*A))
      return true;
  }
  return false;
}

/// Merge successor edge probabilities from \p B1 into \p B0 when collapsing
/// B0 -> B1 (removing B0 -> B1 and redirecting B1's outgoing edges to B0).
static void mergeCascadeSuccessors(MachineBasicBlock &B0,
                                   MachineBasicBlock &B1,
                                   const MachineBranchProbabilityInfo &MBPI) {
  B0.normalizeSuccProbs();
  BranchProbability P01 = MBPI.getEdgeProbability(&B0, &B1);
  SmallVector<std::pair<MachineBasicBlock *, BranchProbability>, 4> B1Edges;
  for (MachineBasicBlock *Succ : B1.successors())
    B1Edges.push_back({Succ, MBPI.getEdgeProbability(&B1, Succ)});

  B0.removeSuccessor(&B1);
  for (auto [Succ, P1S] : B1Edges) {
    B1.removeSuccessor(Succ);
    BranchProbability NewP = P01 * P1S;
    if (B0.isSuccessor(Succ)) {
      auto It = llvm::find(B0.successors(), Succ);
      B0.setSuccProbability(It, MBPI.getEdgeProbability(&B0, Succ) + NewP);
    } else {
      B0.addSuccessor(Succ, NewP);
    }
  }
  B0.normalizeSuccProbs();
}

} // end anonymous namespace

bool IfConverterImpl::foldParallelOrAndCmDiamonds(MachineFunction &MF) {
  if (!EnableHyperblock || !MRI->tracksLiveness())
    return false;

  bool Changed = false;
  SmallVector<MachineBasicBlock *, 64> Worklist;
  for (MachineBasicBlock &MBB : MF)
    Worklist.push_back(&MBB);
  SmallPtrSet<const MachineBasicBlock *, 16> Erased;

  auto getLiveSiblingPred = [&](const MachineInstr &MI,
                                MCRegister MainP) -> MCRegister {
    auto CmpInfo = TII->analyzeComparePredicate(MI);
    for (const MachineOperand &MO : MI.defs()) {
      if (!MO.isReg() || !MO.getReg().isPhysical() || MO.isDead())
        continue;
      MCRegister R = MO.getReg().asMCReg();
      if (R == MainP || TRI->isConstantPhysReg(R))
        continue;
      if (MO.getReg() == CmpInfo.TruePred || MO.getReg() == CmpInfo.FalsePred)
        return R;
    }
    return MCRegister();
  };

  auto isValidStageB1 = [&](MachineBasicBlock *B0, MachineBasicBlock *B1,
                            MachineBasicBlock *LHit) -> bool {
    if (!B1 || !LHit || B1 == B0 || B1 == LHit || LHit == B0 ||
        !B0->isSuccessor(B1) || !B0->isSuccessor(LHit) ||
        B1->pred_size() != 1 || *B1->pred_begin() != B0)
      return false;
    if (B1->empty() || B1->isEHPad() || B1->hasAddressTaken() ||
        B1->isInlineAsmBrIndirectTarget() || B1->hasEHPadSuccessor() ||
        B1->mayHaveInlineAsmBr() || hasFrameFlagInMBB(*B1) ||
        B0->getAsyncEHState() != B1->getAsyncEHState())
      return false;
    return B0->size() + B1->size() <= MaxHyperblockMergedInsts;
  };

  for (MachineBasicBlock *B0 : Worklist) {
    if (Erased.contains(B0))
      continue;

    for (unsigned Iter = 0; Iter < 8; ++Iter) {
      if (B0->empty() || B0->isEHPad() || B0->hasEHPadSuccessor() ||
          B0->mayHaveInlineAsmBr())
        break;

      MachineBasicBlock *B0TBB = nullptr, *B0FBB = nullptr;
      SmallVector<MachineOperand, 4> B0Cond;
      if (TII->analyzeBranch(*B0, B0TBB, B0FBB, B0Cond, /*AllowModify=*/false))
        break;
      if (!B0TBB || B0Cond.empty())
        break;
      MCRegister P0 = extractCondPredReg(B0Cond);
      if (!P0.isValid() || TRI->isConstantPhysReg(P0))
        break;
      MachineBasicBlock *B0Fall = B0FBB ? B0FBB : getNextBlock(*B0);
      if (!B0Fall)
        break;

      // Try both orientations of B0's 2-way branch:
      //  - OR-exit mode  (IsAndMode == false): P0 jumps to LHit, !P0 -> B1.
      //  - AND-cont mode (IsAndMode == true):  P0 jumps to B1,   !P0 -> LHit.
      struct LadderCand {
        MachineBasicBlock *LHit = nullptr;
        MachineBasicBlock *B1 = nullptr;
        MachineBasicBlock *B2 = nullptr;
        MCRegister P1;
        bool IsAndMode = false;
        bool FoldInvert = false;
      };
      LadderCand Cand;
      bool FoundCand = false;
      for (bool TryAndMode : {false, true}) {
        MachineBasicBlock *TryLHit = TryAndMode ? B0Fall : B0TBB;
        MachineBasicBlock *TryB1 = TryAndMode ? B0TBB : B0Fall;
        if (!isValidStageB1(B0, TryB1, TryLHit))
          continue;

        MachineBasicBlock *B1TBB = nullptr, *B1FBB = nullptr;
        SmallVector<MachineOperand, 4> B1Cond;
        if (TII->analyzeBranch(*TryB1, B1TBB, B1FBB, B1Cond,
                               /*AllowModify=*/false))
          continue;
        if (!B1TBB || B1Cond.empty())
          continue;
        MCRegister TryP1 = extractCondPredReg(B1Cond);
        if (!TryP1.isValid() || TRI->isConstantPhysReg(TryP1))
          continue;
        MachineBasicBlock *B1Fall = B1FBB ? B1FBB : getNextBlock(*TryB1);

        MachineBasicBlock *TryB2 = nullptr;
        bool TryInvert = false;
        if (B1TBB == TryLHit) {
          TryB2 = B1Fall;
          TryInvert = false;
        } else if (B1Fall == TryLHit && TryB1->isSuccessor(TryLHit)) {
          TryB2 = B1TBB;
          TryInvert = true;
        } else {
          continue;
        }
        if (!TryB2 || TryB2 == TryB1 || TryB2 == TryLHit ||
            !TryB1->isSuccessor(TryB2))
          continue;

        Cand = {TryLHit, TryB1, TryB2, TryP1, TryAndMode, TryInvert};
        FoundCand = true;
        break;
      }
      if (!FoundCand)
        break;

      MachineBasicBlock *LHit = Cand.LHit;
      MachineBasicBlock *B1 = Cand.B1;
      MachineBasicBlock *B2 = Cand.B2;
      MCRegister P1 = Cand.P1;
      const bool IsAndMode = Cand.IsAndMode;
      const bool FoldInvert = Cand.FoldInvert;

      // Locate defining compares in B1 (or hoisted into B0) and count body ops
      // for profitability.
      auto B0FirstTerm = B0->getFirstTerminator();
      auto B1FirstTerm = B1->getFirstTerminator();

      unsigned B1BodyCount = 0;
      for (auto It = B1->begin(); It != B1FirstTerm; ++It)
        if (!It->isDebugInstr() && !It->isMetaInstruction() &&
            !It->isPosition())
          ++B1BodyCount;

      MachineInstr *CmpA = findLocalPredDefCmp(*B0, B0FirstTerm, P0, *TII, *TRI);
      MachineInstr *CmpB = findLocalPredDefCmp(*B1, B1FirstTerm, P1, *TII, *TRI);
      bool CmpBInB0 = false;
      if (!CmpB) {
        // Check if MachineRegionScheduler hoisted CmpB into B0 while leaving
        // B1 as a branch-only (or pure) block with no clobber of P1.
        bool B1TouchesP1 = false;
        for (auto It = B1->begin(); It != B1FirstTerm; ++It) {
          if (!It->isDebugInstr() && !It->isMetaInstruction() &&
              (It->readsRegister(P1, TRI) || It->modifiesRegister(P1, TRI) ||
               It->isCall() || It->isInlineAsm() ||
               TII->isPredicateBarrier(*It))) {
            B1TouchesP1 = true;
            break;
          }
        }
        if (!B1TouchesP1 && P1 != P0 && CmpA) {
          CmpB = findLocalPredDefCmp(*B0, B0FirstTerm, P1, *TII, *TRI);
          if (CmpB && CmpA != CmpB)
            CmpBInB0 = true;
          else
            CmpB = nullptr;
        }
      }
      if (!CmpB)
        break;

      // Profitability check: collapse any diamond/triangle, 3+ stage ladder,
      // AND-orientation ladder (not handled by fallthrough cascade collapse),
      // existing parallel compare chain, multi-op B1 stage, or B0 with
      // preceding work that hides parallel-compare initialization latency.
      auto isSmallArm = [](const MachineBasicBlock *B) {
        return B->size() <= 16 && B->succ_size() <= 1 && !B->isEHPad();
      };
      bool FormsDiamondOrTri =
          (isSmallArm(LHit) && isSmallArm(B2) &&
           ((LHit->succ_empty() && B2->succ_empty()) ||
            (!LHit->succ_empty() && !B2->succ_empty() &&
             *LHit->succ_begin() == *B2->succ_begin()))) ||
          (isSmallArm(LHit) && !LHit->succ_empty() &&
           *LHit->succ_begin() == B2) ||
          (isSmallArm(B2) && !B2->succ_empty() && *B2->succ_begin() == LHit);

      bool ChainedThird = false;
      if (!FormsDiamondOrTri && B2->pred_size() == 1 && !B2->isEHPad() &&
          !B2->hasAddressTaken()) {
        MachineBasicBlock *B2TBB = nullptr, *B2FBB = nullptr;
        SmallVector<MachineOperand, 4> B2Cond;
        if (!TII->analyzeBranch(*B2, B2TBB, B2FBB, B2Cond,
                                /*AllowModify=*/false) &&
            !B2Cond.empty()) {
          MachineBasicBlock *B2Fall = B2FBB ? B2FBB : getNextBlock(*B2);
          if (B2TBB == LHit || (B2Fall == LHit && B2->isSuccessor(LHit)))
            ChainedThird = true;
        }
      }

      bool B0AlreadyPar = CmpA && TII->isParallelPredicateDef(*CmpA);
      bool B0HasPrecedingWork = false;
      for (auto It = B0->begin(); It != B0FirstTerm; ++It) {
        if (It->isDebugInstr() || It->isMetaInstruction() || It->isPosition() ||
            &*It == CmpA || &*It == CmpB)
          continue;
        B0HasPrecedingWork = true;
        break;
      }

      if (!FormsDiamondOrTri && !ChainedThird && !IsAndMode && !B0AlreadyPar &&
          B1BodyCount < 2 && !B0HasPrecedingWork)
        break;

      // Determine anchor vs folded compare. Three cases:
      //  1) Normal: CmpA anchors KeepP, CmpB folds into `.or.andcm`.
      //  2) CmpBInB0 with CmpB preceding CmpA (symmetric polarity): swap roles
      //     so CmpB anchors and CmpA folds in-place.
      //  3) SwapCmpAB: CmpB is non-parallel (e.g., `cmp.lt rA, rB`) while CmpA
      //     is parallel-foldable (e.g., `cmp.eq`) and symmetric (`A || B` or
      //     `A && B`); splice B1 before moving & folding CmpA after CmpB.
      MCRegister KeepP = P0;
      MCRegister FoldP = P1;
      MachineInstr *FoldCmp = CmpB;
      bool EffectiveInvert = FoldInvert;
      bool SwapCmpAB = false;

      if (CmpBInB0) {
        bool CmpBFollowsCmpA = false;
        for (auto It = std::next(CmpA->getIterator()); It != B0FirstTerm;
             ++It) {
          if (&*It == CmpB) {
            CmpBFollowsCmpA = true;
            break;
          }
        }
        if (!CmpBFollowsCmpA) {
          if (IsAndMode != FoldInvert)
            break;
          std::swap(KeepP, FoldP);
          FoldCmp = CmpA;
          EffectiveInvert = IsAndMode;
        }
        MachineInstr *AnchorCmp = (FoldCmp == CmpB) ? CmpA : CmpB;
        bool CleanInB0 = true;
        for (auto It = std::next(AnchorCmp->getIterator()); It != B0FirstTerm;
             ++It) {
          if (It->isDebugInstr() || It->isMetaInstruction() || &*It == FoldCmp)
            continue;
          if (It->isCall() || It->isInlineAsm() ||
              TII->isPredicateBarrier(*It) || It->readsRegister(KeepP, TRI) ||
              It->modifiesRegister(KeepP, TRI) ||
              It->readsRegister(FoldP, TRI) ||
              It->modifiesRegister(FoldP, TRI)) {
            CleanInB0 = false;
            break;
          }
        }
        if (!CleanInB0)
          break;
      } else if (!TII->canFoldToParallelOrAndCm(*CmpB, P1)) {
        // Attempt symmetric CmpA <-> CmpB swap when CmpA is parallel-foldable.
        // If B0 and B1 have opposite branch polarities (IsAndMode != FoldInvert),
        // use B1's live complement predicate as KeepP so CmpB's polarity matches.
        if (!CmpA || TII->isPredicated(*CmpA) ||
            TII->isParallelPredicateDef(*CmpA) ||
            !TII->canFoldToParallelOrAndCm(*CmpA, P0) ||
            TII->isPredicated(*CmpB) || TII->isParallelPredicateDef(*CmpB))
          break;
        MCRegister SwapKeepP = P1;
        if (IsAndMode != FoldInvert) {
          SwapKeepP = findLiveComplementPred(*B1, B1FirstTerm, P1, *TII, *TRI);
          if (!SwapKeepP.isValid())
            break;
        }
        SwapCmpAB = true;
        KeepP = SwapKeepP;
        FoldP = P0;
        FoldCmp = CmpA;
        EffectiveInvert = IsAndMode;
      }

      if (!TII->canFoldToParallelOrAndCm(*FoldCmp, FoldP, EffectiveInvert))
        break;

      MCRegister FoldPOther = getLiveSiblingPred(*FoldCmp, FoldP);

      // Check liveness on LHit and B2.
      LivePhysRegs LiveOnLHit(*TRI);
      LiveOnLHit.addLiveIns(*LHit);
      LivePhysRegs LiveOnB2(*TRI);
      LiveOnB2.addLiveIns(*B2);

      if (overlapsLivePhysRegs(KeepP, LiveOnLHit, *TRI) ||
          overlapsLivePhysRegs(KeepP, LiveOnB2, *TRI))
        break;
      if (overlapsLivePhysRegs(FoldP, LiveOnLHit, *TRI) ||
          overlapsLivePhysRegs(FoldP, LiveOnB2, *TRI))
        break;
      if (FoldPOther.isValid() &&
          (overlapsLivePhysRegs(FoldPOther, LiveOnLHit, *TRI) ||
           overlapsLivePhysRegs(FoldPOther, LiveOnB2, *TRI)))
        break;

      // Discover live complement predicate for KeepP.
      MCRegister KeepPComp;
      if (SwapCmpAB) {
        KeepPComp =
            findLiveComplementPred(*B1, B1FirstTerm, KeepP, *TII, *TRI);
      } else {
        KeepPComp = findLiveComplementPred(
            *B0, CmpBInB0 ? FoldCmp->getIterator() : B0FirstTerm, KeepP, *TII,
            *TRI);
      }
      if (KeepPComp.isValid()) {
        if (overlapsLivePhysRegs(KeepPComp, LiveOnLHit, *TRI) ||
            overlapsLivePhysRegs(KeepPComp, LiveOnB2, *TRI) ||
            KeepPComp == KeepP || KeepPComp == FoldP)
          KeepPComp = MCRegister();
        else if (CmpBInB0) {
          for (auto It = std::next(FoldCmp->getIterator()); It != B0FirstTerm;
               ++It) {
            if (!It->isDebugInstr() && !It->isMetaInstruction() &&
                (It->readsRegister(KeepPComp, TRI) ||
                 It->modifiesRegister(KeepPComp, TRI))) {
              KeepPComp = MCRegister();
              break;
            }
          }
        }
      }

      if ((CmpBInB0 || SwapCmpAB) && FoldPOther.isValid()) {
        bool OtherUsedInB0 = false;
        for (auto It = std::next(FoldCmp->getIterator()); It != B0FirstTerm;
             ++It) {
          if (!It->isDebugInstr() && !It->isMetaInstruction() &&
              (It->readsRegister(FoldPOther, TRI) ||
               It->modifiesRegister(FoldPOther, TRI))) {
            OtherUsedInB0 = true;
            break;
          }
        }
        if (OtherUsedInB0)
          break;
      }

      // For SwapCmpAB, verify CmpA can safely sink past (CmpA, B0FirstTerm)
      // and all of B1 without violating any RAW/WAR/WAW hazard.
      SmallVector<MCRegister, 4> CmpASrcRegs;
      if (SwapCmpAB) {
        bool CanSinkCmpA = true;
        for (const MachineOperand &MO : CmpA->uses()) {
          if (!MO.isReg() || MO.isImplicit() || !MO.getReg().isPhysical())
            continue;
          MCRegister R = MO.getReg().asMCReg();
          if (!TRI->isConstantPhysReg(R))
            CmpASrcRegs.push_back(R);
        }
        for (auto It = std::next(CmpA->getIterator()); It != B0FirstTerm;
             ++It) {
          if (It->isDebugInstr() || It->isMetaInstruction())
            continue;
          if (It->isCall() || It->isInlineAsm() ||
              TII->isPredicateBarrier(*It) || It->readsRegister(FoldP, TRI) ||
              It->modifiesRegister(FoldP, TRI) ||
              (FoldPOther.isValid() && (It->readsRegister(FoldPOther, TRI) ||
                                        It->modifiesRegister(FoldPOther, TRI)))) {
            CanSinkCmpA = false;
            break;
          }
          for (MCRegister SrcR : CmpASrcRegs) {
            if (It->modifiesRegister(SrcR, TRI)) {
              CanSinkCmpA = false;
              break;
            }
          }
          if (!CanSinkCmpA)
            break;
        }
        if (!CanSinkCmpA || CmpA->readsRegister(KeepP, TRI) ||
            (KeepPComp.isValid() && CmpA->readsRegister(KeepPComp, TRI)))
          break;
      }

      unsigned BodyOps = 0;
      bool Safe = true;
      for (auto It = B1->begin(); It != B1FirstTerm; ++It) {
        const MachineInstr &MI = *It;
        if (MI.isDebugInstr() || MI.isMetaInstruction() || MI.isPosition())
          continue;
        if (++BodyOps > 6 || !isPureFaultFreeCascadeOp(MI, MF, *TII, B0)) {
          Safe = false;
          break;
        }
        if (SwapCmpAB) {
          for (MCRegister SrcR : CmpASrcRegs) {
            if (MI.modifiesRegister(SrcR, TRI)) {
              Safe = false;
              break;
            }
          }
          if (!Safe)
            break;
          if (&MI == CmpB) {
            if (MI.readsRegister(FoldP, TRI) ||
                (FoldPOther.isValid() && MI.readsRegister(FoldPOther, TRI))) {
              Safe = false;
              break;
            }
            // CmpB executes unconditionally when hoisted into B0; ensure none
            // of its destination predicates (including dead/sibling defs)
            // clobber a reserved register or a register live-in on LHit.
            for (const MachineOperand &MO : MI.defs()) {
              if (!MO.isReg() || !MO.getReg().isPhysical())
                continue;
              MCRegister Reg = MO.getReg().asMCReg();
              if (TRI->isConstantPhysReg(Reg))
                continue;
              if (MRI->isReserved(Reg) ||
                  overlapsLivePhysRegs(Reg, LiveOnLHit, *TRI)) {
                Safe = false;
                break;
              }
            }
            if (!Safe)
              break;
            continue;
          }
        } else if (&MI == FoldCmp) {
          if (MI.readsRegister(KeepP, TRI) ||
              (KeepPComp.isValid() && MI.readsRegister(KeepPComp, TRI))) {
            Safe = false;
            break;
          }
          continue;
        }
        if (MI.readsRegister(KeepP, TRI) || MI.modifiesRegister(KeepP, TRI) ||
            (KeepPComp.isValid() && (MI.readsRegister(KeepPComp, TRI) ||
                                     MI.modifiesRegister(KeepPComp, TRI))) ||
            MI.readsRegister(FoldP, TRI) || MI.modifiesRegister(FoldP, TRI) ||
            (FoldPOther.isValid() && (MI.readsRegister(FoldPOther, TRI) ||
                                      MI.modifiesRegister(FoldPOther, TRI)))) {
          Safe = false;
          break;
        }
        for (const MachineOperand &MO : MI.defs()) {
          if (!MO.isReg() || !MO.getReg().isPhysical())
            continue;
          MCRegister Reg = MO.getReg().asMCReg();
          if (TRI->isConstantPhysReg(Reg))
            continue;
          if (MRI->isReserved(Reg) ||
              overlapsLivePhysRegs(Reg, LiveOnLHit, *TRI)) {
            Safe = false;
            break;
          }
        }
        if (!Safe)
          break;
      }
      if (!Safe)
        break;
      if (CmpBInB0 &&
          (FoldCmp->readsRegister(KeepP, TRI) ||
           (KeepPComp.isValid() && FoldCmp->readsRegister(KeepPComp, TRI))))
        break;

      // TargetTruePred receives OR (LHit), TargetFalsePred receives ANDCM (B2).
      MCRegister TargetTrue = IsAndMode ? KeepPComp : KeepP;
      MCRegister TargetFalse = IsAndMode ? KeepP : KeepPComp;
      if (!TII->foldToParallelOrAndCm(*FoldCmp, FoldP, TargetTrue, TargetFalse,
                                      MCRegister(), EffectiveInvert))
        break;

      TII->removeBranch(*B0);
      TII->removeBranch(*B1);

      // Splice B1's non-terminator ops to the end of B0; for SwapCmpAB, sink
      // the folded CmpA after B1's anchor CmpB.
      B0->splice(B0->end(), B1, B1->begin(), B1->end());
      if (SwapCmpAB)
        B0->splice(B0->end(), B0, FoldCmp->getIterator());
      mergeCascadeSuccessors(*B0, *B1, *MBPI);
      Erased.insert(B1);
      B1->eraseFromParent();

      // Re-emit a layout-friendly branch preserving fallthrough when possible.
      MachineBasicBlock *NextMBB = getNextBlock(*B0);
      MachineBasicBlock *BrTarget = IsAndMode ? B2 : LHit;
      MachineBasicBlock *FallTarget = IsAndMode ? LHit : B2;
      MCRegister BrPred = KeepP;
      MCRegister BrComp = KeepPComp;
      if (NextMBB == BrTarget && BrComp.isValid()) {
        std::swap(BrTarget, FallTarget);
        std::swap(BrPred, BrComp);
      }
      MachineBasicBlock *NewFBB = (NextMBB == FallTarget) ? nullptr : FallTarget;
      SmallVector<MachineOperand, 2> NewCond;
      NewCond.push_back(MachineOperand::CreateReg(BrPred, /*isDef=*/false));
      if (BrComp.isValid())
        NewCond.push_back(MachineOperand::CreateReg(BrComp, /*isDef=*/false));
      TII->insertBranch(*B0, BrTarget, NewFBB, NewCond, DebugLoc());
      recomputeLivenessFlags(*B0);
      // Preserve live complement predicate liveness along the `.or.andcm`
      // chain so downstream IfConverter diamond formation and branch reversal
      // never observe stale `dead`/`killed` flags on BrComp.
      if (BrComp.isValid()) {
        for (auto It = B0->getFirstTerminator(); It != B0->begin();) {
          --It;
          if (It->isDebugInstr() || It->isMetaInstruction())
            continue;
          bool TouchedComp = false;
          for (MachineOperand &MO : It->operands()) {
            if (!MO.isReg() || MO.getReg() != BrComp)
              continue;
            if (MO.isDef()) {
              MO.setIsDead(false);
              TouchedComp = true;
            } else if (MO.isUse() && MO.isKill()) {
              MO.setIsKill(false);
            }
          }
          if (TouchedComp && !TII->isParallelPredicateDef(*It))
            break;
        }
      }

      ++NumParOrAndCmFolds;
      Changed = true;
    }
  }

  return Changed;
}

bool IfConverterImpl::collapseMultiWayCascades(MachineFunction &MF) {
  if (!EnableHyperblock || !MRI->tracksLiveness())
    return false;

  ArrayRef<MCPhysReg> RawPool = TII->getScratchPredicatePool();
  SmallVector<MCRegister, 16> ScratchPool;
  for (MCPhysReg R : RawPool) {
    MCRegister Reg(R);
    if (!MRI->isReserved(Reg) && !llvm::is_contained(ScratchPool, Reg))
      ScratchPool.push_back(Reg);
  }

  const Function &F = MF.getFunction();
  const bool OptForSize = F.hasMinSize() || F.hasOptSize();

  bool Changed = false;
  SmallVector<MachineBasicBlock *, 64> Worklist;
  for (MachineBasicBlock &MBB : MF)
    Worklist.push_back(&MBB);
  SmallPtrSet<const MachineBasicBlock *, 16> Erased;

  // Helper: fold adjacent same-target conditional branches inside a block into
  // parallel `.or.andcm` compares when the block has >= MinTerms terminators,
  // freeing a B-slot for cascade collapsing or denser `.mmb`/`.mib` bundles.
  // When RequireZeroLatencyGain is true, 2-terminator blocks are only folded
  // when the folded compare is already predicated `.unc` or the anchor is
  // already a parallel compare (eliminating a branch with zero added latency).
  auto tryFoldAdjacentInBlock = [&](MachineBasicBlock *BB, unsigned MinTerms,
                                    bool RequireZeroLatencyGain = false)
      -> bool {
    auto FirstTerm = BB->getFirstTerminator();
    SmallVector<MachineInstr *, 4> Terms;
    for (auto It = FirstTerm; It != BB->end(); ++It)
      if (!It->isDebugInstr() && !It->isMetaInstruction())
        Terms.push_back(&*It);
    if (Terms.size() < MinTerms)
      return false;

    LivePhysRegs LiveOut(*TRI);
    LiveOut.addLiveOuts(*BB);

    for (unsigned I = 0; I + 1 < Terms.size(); ++I) {
      MachineBasicBlock *TA = nullptr, *TB = nullptr;
      MCRegister PA, PB;
      if (!parseDirectBranchTerm(*Terms[I], *TII, TA, PA) || !PA.isValid() ||
          !parseDirectBranchTerm(*Terms[I + 1], *TII, TB, PB) ||
          !PB.isValid() || TA != TB || PA == PB)
        continue;
      if (overlapsLivePhysRegs(PA, LiveOut, *TRI) ||
          overlapsLivePhysRegs(PB, LiveOut, *TRI))
        continue;

      bool UsedElsewhere = false;
      for (unsigned K = 0; K < Terms.size(); ++K) {
        if (K == I || K == I + 1)
          continue;
        if (Terms[K]->readsRegister(PA, TRI) ||
            Terms[K]->readsRegister(PB, TRI)) {
          UsedElsewhere = true;
          break;
        }
      }
      if (UsedElsewhere)
        continue;

      MachineInstr *CmpA = findLocalPredDefCmp(*BB, FirstTerm, PA, *TII, *TRI);
      MachineInstr *CmpB = findLocalPredDefCmp(*BB, FirstTerm, PB, *TII, *TRI);
      if (!CmpA || !CmpB || CmpA == CmpB)
        continue;

      bool BFollowsA = false;
      for (auto It = std::next(CmpA->getIterator()); It != FirstTerm; ++It) {
        if (&*It == CmpB) {
          BFollowsA = true;
          break;
        }
      }
      MCRegister KeepP = BFollowsA ? PA : PB;
      MCRegister FoldP = BFollowsA ? PB : PA;
      MachineInstr *AnchorCmp = BFollowsA ? CmpA : CmpB;
      MachineInstr *FoldCmp = BFollowsA ? CmpB : CmpA;
      bool SinkFoldAfterAnchor = false;

      if (!TII->canFoldToParallelOrAndCm(*FoldCmp, FoldP)) {
        // When the later compare is non-parallel (e.g., `cmp.lt rA, rB`) but
        // the earlier compare is parallel-foldable (e.g., `cmp.lt 0, r` or
        // `cmp.eq`), try swapping roles by sinking the earlier compare right
        // after the later compare.
        if (TII->isPredicated(*AnchorCmp) ||
            TII->isParallelPredicateDef(*AnchorCmp) ||
            !TII->canFoldToParallelOrAndCm(*AnchorCmp, KeepP))
          continue;
        std::swap(KeepP, FoldP);
        std::swap(AnchorCmp, FoldCmp);
        SinkFoldAfterAnchor = true;
      }

      if (RequireZeroLatencyGain && Terms.size() < 3 &&
          !TII->isPredicated(*FoldCmp) &&
          !TII->isParallelPredicateDef(*AnchorCmp))
        continue;

      auto FoldInfo = TII->analyzeComparePredicate(*FoldCmp);
      MCRegister FoldOther;
      for (const MachineOperand &MO : FoldCmp->defs()) {
        if (!MO.isReg() || !MO.getReg().isPhysical() || MO.isDead())
          continue;
        MCRegister R = MO.getReg().asMCReg();
        if (R != FoldP && !TRI->isConstantPhysReg(R) &&
            (MO.getReg() == FoldInfo.TruePred ||
             MO.getReg() == FoldInfo.FalsePred)) {
          FoldOther = R;
          break;
        }
      }
      if (FoldOther.isValid()) {
        if (overlapsLivePhysRegs(FoldOther, LiveOut, *TRI))
          continue;
        bool FoldOtherReadByTerm = false;
        for (MachineInstr *T : Terms) {
          if (T->readsRegister(FoldOther, TRI)) {
            FoldOtherReadByTerm = true;
            break;
          }
        }
        if (FoldOtherReadByTerm)
          continue;
      }

      bool Clean = !FoldCmp->readsRegister(KeepP, TRI);
      if (SinkFoldAfterAnchor) {
        // Verify FoldCmp can sink past (FoldCmp, AnchorCmp] without WAR/RAW
        // hazards, and KeepP/FoldP/FoldOther are untouched in (AnchorCmp,
        // FirstTerm).
        SmallVector<MCRegister, 4> FoldSrcRegs;
        for (const MachineOperand &MO : FoldCmp->uses()) {
          if (!MO.isReg() || MO.isImplicit() || !MO.getReg().isPhysical())
            continue;
          MCRegister R = MO.getReg().asMCReg();
          if (!TRI->isConstantPhysReg(R))
            FoldSrcRegs.push_back(R);
        }
        bool PassedAnchor = false;
        for (auto It = std::next(FoldCmp->getIterator());
             Clean && It != FirstTerm; ++It) {
          if (It->isDebugInstr() || It->isMetaInstruction())
            continue;
          if (It->isCall() || It->isInlineAsm() || TII->isPredicateBarrier(*It)) {
            Clean = false;
            break;
          }
          if (!PassedAnchor) {
            for (MCRegister SrcR : FoldSrcRegs) {
              if (It->modifiesRegister(SrcR, TRI)) {
                Clean = false;
                break;
              }
            }
            if (!Clean)
              break;
            if (It->readsRegister(FoldP, TRI) ||
                It->modifiesRegister(FoldP, TRI) ||
                (FoldOther.isValid() && (It->readsRegister(FoldOther, TRI) ||
                                         It->modifiesRegister(FoldOther, TRI)))) {
              Clean = false;
              break;
            }
            if (&*It == AnchorCmp)
              PassedAnchor = true;
          } else {
            if (It->readsRegister(KeepP, TRI) ||
                It->modifiesRegister(KeepP, TRI) ||
                It->readsRegister(FoldP, TRI) ||
                It->modifiesRegister(FoldP, TRI) ||
                (FoldOther.isValid() && (It->readsRegister(FoldOther, TRI) ||
                                         It->modifiesRegister(FoldOther, TRI))))
              Clean = false;
          }
        }
        if (!PassedAnchor)
          Clean = false;
      } else {
        for (auto It = std::next(AnchorCmp->getIterator());
             Clean && It != FirstTerm; ++It) {
          if (It->isDebugInstr() || It->isMetaInstruction() || &*It == FoldCmp)
            continue;
          if (It->isCall() || It->isInlineAsm() ||
              TII->isPredicateBarrier(*It) || It->readsRegister(KeepP, TRI) ||
              It->modifiesRegister(KeepP, TRI) ||
              It->readsRegister(FoldP, TRI) ||
              It->modifiesRegister(FoldP, TRI) ||
              (FoldOther.isValid() && (It->readsRegister(FoldOther, TRI) ||
                                       It->modifiesRegister(FoldOther, TRI))))
            Clean = false;
        }
      }
      if (!Clean)
        continue;

      if (!TII->foldToParallelOrAndCm(*FoldCmp, FoldP, KeepP, MCRegister(),
                                      MCRegister()))
        continue;

      if (SinkFoldAfterAnchor)
        BB->splice(std::next(AnchorCmp->getIterator()), BB,
                   FoldCmp->getIterator());

      for (MachineOperand &MO : Terms[I]->uses()) {
        if (MO.isReg() && MO.getReg() == PA) {
          MO.setReg(KeepP);
          break;
        }
      }
      Terms[I + 1]->eraseFromParent();
      recomputeLivenessFlags(*BB);
      ++NumParOrAndCmFolds;
      Changed = true;
      return true;
    }
    return false;
  };

  for (MachineBasicBlock *B0 : Worklist) {
    if (Erased.contains(B0))
      continue;

    // Iteratively absorb single-predecessor fallthrough/uncond cascade stages
    // into B0 (up to 3 total branches -> `.mmi + .bbb` / `.mmi + .mbb`).
    for (unsigned Iter = 0; Iter < 8; ++Iter) {
      if (B0->empty() || B0->isEHPad() || B0->hasEHPadSuccessor() ||
          B0->mayHaveInlineAsmBr())
        break;

      auto B0FirstTerm = B0->getFirstTerminator();
      SmallVector<MachineInstr *, 4> B0Terms;
      for (auto It = B0FirstTerm; It != B0->end(); ++It) {
        if (!It->isDebugInstr() && !It->isMetaInstruction())
          B0Terms.push_back(&*It);
      }
      if (B0Terms.empty())
        break;

      // Classify B0's terminators: `1..3` conditional/predicated exits,
      // optionally followed by a single unconditional direct branch to B1.
      MachineInstr *B0TrailingUncondBr = nullptr;
      MachineBasicBlock *B1 = nullptr;
      SmallVector<MachineInstr *, 4> B0CondTerms;
      SmallVector<MachineBasicBlock *, 4> B0ExitTargets;
      SmallVector<MCRegister, 4> B0CondPreds;
      bool B0HasPredRet = false;
      bool B0Valid = true;

      for (unsigned I = 0, E = B0Terms.size(); I < E; ++I) {
        MachineInstr *T = B0Terms[I];
        MachineBasicBlock *Target = nullptr;
        MCRegister Pred;
        if (parseDirectBranchTerm(*T, *TII, Target, Pred)) {
          if (!Pred.isValid()) {
            // Unconditional direct branch: valid only as the last terminator.
            if (I + 1 != E) {
              B0Valid = false;
              break;
            }
            B0TrailingUncondBr = T;
            B1 = Target;
          } else {
            B0CondTerms.push_back(T);
            B0ExitTargets.push_back(Target);
            B0CondPreds.push_back(Pred);
          }
          continue;
        }
        if (T->isReturn() && TII->isPredicated(*T)) {
          bool IsInv = false;
          Register PredR = TII->extractPredicate(*T, IsInv);
          if (IsInv || !PredR.isValid() || !PredR.isPhysical()) {
            B0Valid = false;
            break;
          }
          B0CondTerms.push_back(T);
          B0CondPreds.push_back(PredR.asMCReg());
          B0HasPredRet = true;
          continue;
        }
        B0Valid = false;
        break;
      }

      if (!B0Valid || B0CondTerms.empty() || B0CondTerms.size() > 3)
        break;
      if (!B0TrailingUncondBr)
        B1 = getNextBlock(*B0);
      if (!B1 || B1 == B0 || !B0->isSuccessor(B1) ||
          llvm::is_contained(B0ExitTargets, B1))
        break;
      if (B1->empty() || B1->pred_size() != 1 || *B1->pred_begin() != B0 ||
          B1->isEHPad() || B1->hasAddressTaken() ||
          B1->isInlineAsmBrIndirectTarget() || B1->hasEHPadSuccessor() ||
          B1->mayHaveInlineAsmBr() || hasFrameFlagInMBB(*B1) ||
          B0->getAsyncEHState() != B1->getAsyncEHState())
        break;
      if (B0->size() + B1->size() > 36)
        break;

      // Inspect B1's terminators.
      auto B1FirstTerm = B1->getFirstTerminator();
      SmallVector<MachineInstr *, 4> B1Terms;
      bool B1HasReturn = false;
      bool B1EndsUncond = false;
      bool B1ValidTerms = true;
      for (auto It = B1FirstTerm; It != B1->end(); ++It) {
        if (It->isDebugInstr() || It->isMetaInstruction())
          continue;
        if (It->isCall() || It->isInlineAsm() || It->isEHScopeReturn() ||
            It->getDesc().isTrap()) {
          B1ValidTerms = false;
          break;
        }
        MachineBasicBlock *Target = nullptr;
        MCRegister Pred;
        if (parseDirectBranchTerm(*It, *TII, Target, Pred)) {
          if (!Pred.isValid()) {
            if (std::next(It) != B1->end()) {
              B1ValidTerms = false;
              break;
            }
            B1EndsUncond = true;
          }
          B1Terms.push_back(&*It);
          continue;
        }
        if (It->isReturn()) {
          if (!TII->isPredicated(*It)) {
            if (std::next(It) != B1->end()) {
              B1ValidTerms = false;
              break;
            }
            B1EndsUncond = true;
          }
          B1HasReturn = true;
          B1Terms.push_back(&*It);
          continue;
        }
        B1ValidTerms = false;
        break;
      }
      if (!B1ValidTerms || B1Terms.empty())
        break;
      if (B1HasReturn && hasFrameFlagInMBB(*B0))
        break;

      // Determine B1's fallthrough target (if any) and whether splicing B1
      // into B0 would require an explicit unconditional branch to preserve it.
      MachineBasicBlock *B1FallThrough = nullptr;
      if (!B1EndsUncond) {
        MachineBasicBlock *NextAfterB1 = getNextBlock(*B1);
        if (NextAfterB1 && B1->isSuccessor(NextAfterB1))
          B1FallThrough = NextAfterB1;
      }
      const bool NeedsRepairBr =
          (B1FallThrough != nullptr) && (B0TrailingUncondBr != nullptr) &&
          (getNextBlock(*B0) != B1FallThrough);

      // Compute registers live on ANY early exit of B0: first live-ins of all
      // B0 exit targets + CSRs if returning (`LiveOnB0ExitTargets`), then plus
      // operands read by B0's conditional terminators (`LiveOnB0Exits`).
      auto populateExitTargets = [&](LivePhysRegs &L) {
        for (MachineBasicBlock *ExitBB : B0ExitTargets)
          L.addLiveIns(*ExitBB);
        if (B0HasPredRet) {
          if (const MCPhysReg *CSRs = TRI->getCalleeSavedRegs(&MF)) {
            for (const MCPhysReg *R = CSRs; *R; ++R)
              L.addReg(*R);
          }
        }
      };
      LivePhysRegs LiveOnB0ExitTargets(*TRI);
      populateExitTargets(LiveOnB0ExitTargets);
      LivePhysRegs LiveOnB0Exits(*TRI);
      populateExitTargets(LiveOnB0Exits);
      for (MachineInstr *T : B0CondTerms) {
        for (const MachineOperand &MO : T->uses()) {
          if (MO.isReg() && !MO.isUndef() && MO.getReg().isPhysical())
            LiveOnB0Exits.addReg(MO.getReg().asMCReg());
        }
      }

      LivePhysRegs LiveOutOfB1(*TRI);
      LiveOutOfB1.addLiveOuts(*B1);
      LivePhysRegs LiveInOfB1(*TRI);
      LiveInOfB1.addLiveIns(*B1);

      // Helper to finish merging B1 into B0 after B1Body / B1Terms have been
      // prepared in-place.
      auto commitMerge = [&]() {
        if (B0TrailingUncondBr)
          B0TrailingUncondBr->eraseFromParent();
        auto InsertBodyPt = B0->getFirstTerminator();
        auto CurB1FirstTerm = B1->getFirstTerminator();
        B0->splice(InsertBodyPt, B1, B1->begin(), CurB1FirstTerm);
        B0->splice(B0->end(), B1, CurB1FirstTerm, B1->end());
        mergeCascadeSuccessors(*B0, *B1, *MBPI);
        Erased.insert(B1);
        B1->eraseFromParent();
        if (B1FallThrough && getNextBlock(*B0) != B1FallThrough)
          TII->insertBranch(*B0, B1FallThrough, nullptr, {}, DebugLoc());
        recomputeLivenessFlags(*B0);
      };

      // =====================================================================
      // Priority 1: Parallel `.or.andcm` fold when B0's last exit and B1's
      // first branch target the SAME MBB `LHit` (0 extra B-slots!).
      // =====================================================================
      bool Merged = false;
      {
        MachineBasicBlock *B0LastTarget = nullptr;
        MCRegister B0LastPred;
        MachineBasicBlock *B1FirstTarget = nullptr;
        MCRegister B1FirstPred;
        if (parseDirectBranchTerm(*B0CondTerms.back(), *TII, B0LastTarget,
                                  B0LastPred) &&
            B0LastPred.isValid() &&
            parseDirectBranchTerm(*B1Terms.front(), *TII, B1FirstTarget,
                                  B1FirstPred) &&
            B1FirstPred.isValid() && B0LastTarget == B1FirstTarget &&
            B0CondTerms.size() + (B1Terms.size() - 1) +
                    (NeedsRepairBr ? 1U : 0U) <=
                3) {
          MachineInstr *CmpB =
              findLocalPredDefCmp(*B1, B1FirstTerm, B1FirstPred, *TII, *TRI);
          if (CmpB && TII->canFoldToParallelOrAndCm(*CmpB, B1FirstPred)) {
            // Check profitability: fold via `.or.andcm` when it frees a B-slot
            // under 3+ branch pressure, when B1 computes ALU ops feeding CmpB
            // (already cycle c+1), or when B0's last pred is already a parallel
            // compare (co-issues in same cycle!). Keep simple 2-way independent
            // compares as 1-cycle `.mmi + .mbb`.
            unsigned B1BodyCount = 0;
            for (auto It = B1->begin(); It != B1FirstTerm; ++It)
              if (!It->isDebugInstr() && !It->isMetaInstruction() &&
                  !It->isPosition())
                ++B1BodyCount;
            MachineInstr *B0LastCmp = findLocalPredDefCmp(
                *B0, B0FirstTerm, B0LastPred, *TII, *TRI);
            bool B0AlreadyPar =
                B0LastCmp && TII->isParallelPredicateDef(*B0LastCmp);
            bool HasFurtherCascade =
                B1FallThrough && B1FallThrough->pred_size() == 1 &&
                !B1FallThrough->isEHPad() && !B1FallThrough->hasAddressTaken() &&
                B1FallThrough->getFirstTerminator() != B1FallThrough->end();
            bool ProfitableParFold = B0CondTerms.size() >= 2 ||
                                     B1Terms.size() >= 2 || HasFurtherCascade ||
                                     B1BodyCount >= 2 || B0AlreadyPar;

            if (ProfitableParFold && B1BodyCount <= 6) {
              // Ensure B0LastPred is not used by any earlier B0 terminator and
              // not live-out on LHit or B1's other successors.
              bool B0PredUsedEarlier = false;
              for (unsigned K = 0; K + 1 < B0CondTerms.size(); ++K) {
                if (B0CondTerms[K]->readsRegister(B0LastPred, TRI)) {
                  B0PredUsedEarlier = true;
                  break;
                }
              }
              auto CmpBInfo = TII->analyzeComparePredicate(*CmpB);
              MCRegister P1Other;
              for (const MachineOperand &MO : CmpB->defs()) {
                if (!MO.isReg() || !MO.getReg().isPhysical() || MO.isDead())
                  continue;
                MCRegister R = MO.getReg().asMCReg();
                if (R != B1FirstPred && !TRI->isConstantPhysReg(R) &&
                    (MO.getReg() == CmpBInfo.TruePred ||
                     MO.getReg() == CmpBInfo.FalsePred)) {
                  P1Other = R;
                  break;
                }
              }

              MCRegister B0LastComp = findLiveComplementPred(
                  *B0, B0FirstTerm, B0LastPred, *TII, *TRI);
              if (B0LastComp.isValid() &&
                  (overlapsLivePhysRegs(B0LastComp, LiveOnB0Exits, *TRI) ||
                   overlapsLivePhysRegs(B0LastComp, LiveOutOfB1, *TRI)))
                B0LastComp = MCRegister();

              bool ParSafe =
                  !B0PredUsedEarlier &&
                  !overlapsLivePhysRegs(B0LastPred, LiveOnB0ExitTargets,
                                        *TRI) &&
                  !overlapsLivePhysRegs(B0LastPred, LiveOutOfB1, *TRI) &&
                  !overlapsLivePhysRegs(B1FirstPred, LiveOutOfB1, *TRI) &&
                  (!P1Other.isValid() ||
                   !overlapsLivePhysRegs(P1Other, LiveOutOfB1, *TRI));
              // Also verify B1's remaining terminators do not read B1FirstPred,
              // P1Other, B0LastPred, or B0LastComp.
              for (unsigned K = 1; ParSafe && K < B1Terms.size(); ++K) {
                if (B1Terms[K]->readsRegister(B1FirstPred, TRI) ||
                    B1Terms[K]->readsRegister(B0LastPred, TRI) ||
                    (P1Other.isValid() &&
                     B1Terms[K]->readsRegister(P1Other, TRI)) ||
                    (B0LastComp.isValid() &&
                     B1Terms[K]->readsRegister(B0LastComp, TRI)))
                  ParSafe = false;
              }
              for (auto It = B1->begin(); ParSafe && It != B1FirstTerm; ++It) {
                const MachineInstr &MI = *It;
                if (MI.isDebugInstr() || MI.isMetaInstruction() ||
                    MI.isPosition())
                  continue;
                if (!isPureFaultFreeCascadeOp(MI, MF, *TII, B0)) {
                  ParSafe = false;
                  break;
                }
                if (&MI == CmpB) {
                  if (MI.readsRegister(B0LastPred, TRI) ||
                      (B0LastComp.isValid() &&
                       MI.readsRegister(B0LastComp, TRI)))
                    ParSafe = false;
                  continue;
                }
                if (MI.readsRegister(B0LastPred, TRI) ||
                    MI.modifiesRegister(B0LastPred, TRI) ||
                    (B0LastComp.isValid() &&
                     (MI.readsRegister(B0LastComp, TRI) ||
                      MI.modifiesRegister(B0LastComp, TRI))) ||
                    MI.readsRegister(B1FirstPred, TRI) ||
                    MI.modifiesRegister(B1FirstPred, TRI) ||
                    (P1Other.isValid() &&
                     (MI.readsRegister(P1Other, TRI) ||
                      MI.modifiesRegister(P1Other, TRI)))) {
                  ParSafe = false;
                  break;
                }
                for (const MachineOperand &MO : MI.defs()) {
                  if (!MO.isReg() || !MO.getReg().isPhysical())
                    continue;
                  MCRegister Reg = MO.getReg().asMCReg();
                  if (TRI->isConstantPhysReg(Reg))
                    continue;
                  if (MRI->isReserved(Reg) ||
                      overlapsLivePhysRegs(Reg, LiveOnB0Exits, *TRI)) {
                    ParSafe = false;
                    break;
                  }
                }
              }

              if (ParSafe &&
                  TII->foldToParallelOrAndCm(*CmpB, B1FirstPred, B0LastPred,
                                             B0LastComp, MCRegister())) {
                B1Terms.front()->eraseFromParent();
                commitMerge();
                ++NumParOrAndCmFolds;
                Changed = true;
                Merged = true;
              }
            }
          }
        }
      }
      if (Merged)
        continue;

      auto tryFoldAdjacentInB0 = [&](unsigned MinTerms) -> bool {
        return tryFoldAdjacentInBlock(B0, MinTerms);
      };

      // Remaining cases require total terminators <= 3 (`.bbb` capacity).
      const unsigned TotalBranchesAfter =
          B0CondTerms.size() + B1Terms.size() + (NeedsRepairBr ? 1U : 0U);
      if (TotalBranchesAfter > 3) {
        if (B0CondTerms.size() >= 2 && tryFoldAdjacentInB0(/*MinTerms=*/2))
          continue;
        break;
      }

      // Helper to check if a conflicting local scratch predicate in B1 can be
      // alpha-renamed to a fresh unused scratch predicate in ScratchPool.
      auto tryPlanPredAlphaRename =
          [&](SmallVectorImpl<std::pair<MCRegister, MCRegister>> &Renames,
              const LivePhysRegs &AvoidLive, ArrayRef<MCRegister> ExtraAvoid,
              bool OnlyCheckUncCmpDefs = false) -> bool {
        Renames.clear();
        // Collect all registers read/written anywhere in B1 to avoid collisions.
        SmallSet<MCRegister, 16> UsedInB1;
        for (const MachineInstr &MI : *B1) {
          if (MI.isDebugInstr())
            continue;
          for (const MachineOperand &MO : MI.operands()) {
            if (MO.isReg() && MO.getReg().isPhysical())
              UsedInB1.insert(MO.getReg().asMCReg());
          }
        }

        auto isAvoided = [&](MCRegister Reg) {
          return overlapsLivePhysRegs(Reg, AvoidLive, *TRI) ||
                 llvm::is_contained(ExtraAvoid, Reg);
        };

        // Find all conflicting predicate defs in B1Body and verify each is a
        // strictly local scratch predicate (not upward-exposed, not live-out,
        // defined by a full-overwrite compare).
        SmallVector<MCRegister, 4> ConflictPreds;
        SmallSet<MCRegister, 8> DefinedSoFar;
        for (auto It = B1->begin(); It != B1FirstTerm; ++It) {
          const MachineInstr &MI = *It;
          if (MI.isDebugInstr() || MI.isMetaInstruction())
            continue;
          auto CmpInfo = TII->analyzeComparePredicate(MI);
          bool IsFullCmpDef =
              CmpInfo.Kind == TargetInstrInfo::PredicateDefKind::Unconditional ||
              (CmpInfo.Kind == TargetInstrInfo::PredicateDefKind::Normal &&
               !CmpInfo.QualPred.isValid());
          const bool IsUncCmp =
              MI.isCompare() && TII->isUncondPredicateDef(MI);
          for (const MachineOperand &MO : MI.defs()) {
            if (!MO.isReg() || !MO.getReg().isPhysical())
              continue;
            MCRegister Reg = MO.getReg().asMCReg();
            if (TRI->isConstantPhysReg(Reg))
              continue;
            bool MustRename = OnlyCheckUncCmpDefs
                                  ? (llvm::is_contained(ExtraAvoid, Reg) ||
                                     (IsUncCmp && isAvoided(Reg)))
                                  : isAvoided(Reg);
            if (!MustRename) {
              DefinedSoFar.insert(Reg);
              continue;
            }
            if (!IsFullCmpDef || !llvm::is_contained(ScratchPool, Reg) ||
                overlapsLivePhysRegs(Reg, LiveInOfB1, *TRI) ||
                overlapsLivePhysRegs(Reg, LiveOutOfB1, *TRI) ||
                DefinedSoFar.contains(Reg))
              return false;
            if (!llvm::is_contained(ConflictPreds, Reg))
              ConflictPreds.push_back(Reg);
            DefinedSoFar.insert(Reg);
          }
        }

        // Verify no upward-exposed read (or debug-value read) of any
        // ConflictPred in B1.
        SmallSet<MCRegister, 4> SeenDef;
        for (const MachineInstr &MI : *B1) {
          if (MI.isDebugInstr()) {
            for (const MachineOperand &MO : MI.operands()) {
              if (MO.isReg() && MO.getReg().isPhysical() &&
                  llvm::is_contained(ConflictPreds, MO.getReg().asMCReg()))
                return false;
            }
            continue;
          }
          if (MI.isMetaInstruction())
            continue;
          for (const MachineOperand &MO : MI.uses()) {
            if (MO.isReg() && MO.getReg().isPhysical() && !MO.isUndef()) {
              MCRegister R = MO.getReg().asMCReg();
              if (llvm::is_contained(ConflictPreds, R) && !SeenDef.contains(R))
                return false;
            }
          }
          for (const MachineOperand &MO : MI.defs()) {
            if (MO.isReg() && MO.getReg().isPhysical())
              SeenDef.insert(MO.getReg().asMCReg());
          }
        }

        SmallSet<MCRegister, 8> Claimed;
        for (MCRegister OldP : ConflictPreds) {
          MCRegister FreshP;
          for (MCRegister Cand : ScratchPool) {
            if (Claimed.contains(Cand) || UsedInB1.contains(Cand) ||
                isAvoided(Cand) || overlapsLivePhysRegs(Cand, LiveInOfB1, *TRI) ||
                overlapsLivePhysRegs(Cand, LiveOutOfB1, *TRI))
              continue;
            FreshP = Cand;
            break;
          }
          if (!FreshP.isValid())
            return false;
          Claimed.insert(FreshP);
          Renames.push_back({OldP, FreshP});
        }
        return true;
      };

      auto applyPredRenames =
          [&](ArrayRef<std::pair<MCRegister, MCRegister>> Renames) {
            if (Renames.empty())
              return;
            for (MachineInstr &MI : *B1) {
              if (MI.isDebugInstr())
                continue;
              for (MachineOperand &MO : MI.operands()) {
                if (!MO.isReg() || !MO.getReg().isPhysical())
                  continue;
                MCRegister R = MO.getReg().asMCReg();
                for (auto [OldP, NewP] : Renames) {
                  if (R == OldP) {
                    MO.setReg(NewP);
                    break;
                  }
                }
              }
            }
          };

      // =====================================================================
      // Priority 2 — Case A: Unpredicated Cascade (Zero Extra Predication!)
      // =====================================================================
      {
        unsigned BodyOps = 0;
        bool CaseASafe = true;
        bool NeedsPredRename = false;
        for (auto It = B1->begin(); It != B1FirstTerm; ++It) {
          const MachineInstr &MI = *It;
          if (MI.isDebugInstr() || MI.isMetaInstruction() || MI.isPosition())
            continue;
          if (++BodyOps > 6 || !isPureFaultFreeCascadeOp(MI, MF, *TII, B0)) {
            CaseASafe = false;
            break;
          }
          for (const MachineOperand &MO : MI.defs()) {
            if (!MO.isReg() || !MO.getReg().isPhysical())
              continue;
            MCRegister Reg = MO.getReg().asMCReg();
            if (TRI->isConstantPhysReg(Reg))
              continue;
            if (MRI->isReserved(Reg)) {
              CaseASafe = false;
              break;
            }
            if (overlapsLivePhysRegs(Reg, LiveOnB0Exits, *TRI)) {
              if (llvm::is_contained(ScratchPool, Reg))
                NeedsPredRename = true;
              else {
                CaseASafe = false;
                break;
              }
            }
          }
          if (!CaseASafe)
            break;
        }

        SmallVector<std::pair<MCRegister, MCRegister>, 4> Renames;
        if (CaseASafe && NeedsPredRename)
          CaseASafe = tryPlanPredAlphaRename(Renames, LiveOnB0Exits, {});

        if (CaseASafe) {
          applyPredRenames(Renames);
          commitMerge();
          ++NumCascadeCaseA;
          Changed = true;
          Merged = true;
        }
      }
      if (Merged)
        continue;

      // =====================================================================
      // Priority 3 — Case B: Predicated Guard-Ladder Cascade (Handles Loads,
      // chk.s, and Live-on-L1 Defs via B0's live complement predicate!)
      // =====================================================================
      if (!OptForSize && B0CondTerms.size() == 1) {
        MCRegister P0 = B0CondPreds[0];
        MachineInstr *B0DefCmp = nullptr;
        MCRegister P0False = findLiveComplementPred(*B0, B0FirstTerm, P0, *TII,
                                                    *TRI, &B0DefCmp);
        if (P0False.isValid()) {
          unsigned BodyOps = 0;
          bool CaseBSafe = true;
          bool NeedsPredRename = false;
          SmallVector<MCRegister, 2> GuardAvoid = {P0, P0False};

          for (auto It = B1->begin(); It != B1FirstTerm; ++It) {
            const MachineInstr &MI = *It;
            if (MI.isDebugInstr() || MI.isMetaInstruction() || MI.isPosition())
              continue;
            if (++BodyOps > 4) {
              CaseBSafe = false;
              break;
            }
            if (MI.isTerminator() || MI.isBranch() || MI.isReturn() ||
                MI.isCall() || MI.isInlineAsm() || MI.isBundle() ||
                MI.isBarrier() || MI.isConvergent() || MI.mayStore() ||
                MI.hasOrderedMemoryRef() || MI.getDesc().isTrap() ||
                TII->isPredicateBarrier(MI) || TII->isPredicated(MI)) {
              CaseBSafe = false;
              break;
            }
            const bool IsUncCmp =
                MI.isCompare() && TII->isUncondPredicateDef(MI);
            if (!IsUncCmp && !TII->isPredicable(MI)) {
              CaseBSafe = false;
              break;
            }
            if (MI.readsRegister(P0, TRI) || MI.readsRegister(P0False, TRI)) {
              CaseBSafe = false;
              break;
            }
            for (const MachineOperand &MO : MI.defs()) {
              if (!MO.isReg() || !MO.getReg().isPhysical())
                continue;
              MCRegister Reg = MO.getReg().asMCReg();
              if (TRI->isConstantPhysReg(Reg))
                continue;
              // Unconditional predicate defs (`cmp*.unc`) write 0 even when
              // predicated false, so their outputs MUST NOT overlap any reg
              // live on B0's exit (or P0/P0False) unless alpha-renamed first!
              bool ClashesGuard = (Reg == P0 || Reg == P0False);
              bool ClashesExitOnUnc =
                  IsUncCmp && overlapsLivePhysRegs(Reg, LiveOnB0Exits, *TRI);
              if (ClashesGuard || ClashesExitOnUnc) {
                if (IsUncCmp && llvm::is_contained(ScratchPool, Reg))
                  NeedsPredRename = true;
                else {
                  CaseBSafe = false;
                  break;
                }
              }
            }
            if (!CaseBSafe)
              break;
          }

          SmallVector<std::pair<MCRegister, MCRegister>, 4> Renames;
          if (CaseBSafe && NeedsPredRename) {
            CaseBSafe = tryPlanPredAlphaRename(Renames, LiveOnB0Exits,
                                               GuardAvoid,
                                               /*OnlyCheckUncCmpDefs=*/true);
          }

          if (CaseBSafe) {
            applyPredRenames(Renames);
            clearStaleKillFlags(*B1);

            // Compute exact live registers at B0's first terminator so
            // UpdatePredRedefs attaches implicit preservation uses whenever a
            // predicated instruction in B1 redefines a live register.
            LivePhysRegs LiveAtMerge(*TRI);
            LiveAtMerge.addLiveOuts(*B0);
            for (auto RIt = B0->rbegin(), REnd = B0->rend();
                 RIt != REnd && &*RIt != &*B0FirstTerm; ++RIt) {
              if (!RIt->isDebugInstr())
                LiveAtMerge.stepBackward(*RIt);
            }
            if (B0FirstTerm != B0->end() && !B0FirstTerm->isDebugInstr())
              LiveAtMerge.stepBackward(*B0FirstTerm);

            SmallVector<MachineOperand, 2> PredCond;
            PredCond.push_back(
                MachineOperand::CreateReg(P0False, /*isDef=*/false));
            PredCond.push_back(MachineOperand::CreateReg(P0, /*isDef=*/false));

            for (auto It = B1->begin(); It != B1FirstTerm; ++It) {
              MachineInstr &MI = *It;
              if (MI.isDebugInstr() || MI.isMetaInstruction() ||
                  MI.isPosition())
                continue;
              if (!TII->PredicateInstruction(MI, PredCond))
                llvm_unreachable("Case B cascade predication failed!");
              UpdatePredRedefs(MI, LiveAtMerge, /*Deduplicate=*/true,
                               /*SkipImplicitUses=*/TII->isUncondPredicateDef(MI));
            }

            // Ensure P0False is marked non-dead on its defining compare in B0.
            if (B0DefCmp) {
              for (MachineOperand &MO : B0DefCmp->defs()) {
                if (MO.isReg() && MO.getReg() == P0False)
                  MO.setIsDead(false);
              }
            }

            commitMerge();
            ++NumCascadeCaseB;
            Changed = true;
            Merged = true;
          }
        }
      }
      if (Merged) {
        // Immediately compact adjacent same-target branches if B0 reached >= 3
        // terminators so any remaining cascade block can still fit in `.bbb`.
        while (tryFoldAdjacentInB0(/*MinTerms=*/3)) {
        }
        continue;
      }

      if (B0CondTerms.size() >= 2 && tryFoldAdjacentInB0(/*MinTerms=*/2))
        continue;
      break;
    }

    // Even if B0 could not absorb a successor cascade block, compact any
    // remaining 3+ terminator block that has adjacent same-target conditional
    // branches into `.or.andcm` to free a B-slot.
    if (!Erased.contains(B0) && !B0->empty() && !B0->isEHPad() &&
        !B0->hasEHPadSuccessor() && !B0->mayHaveInlineAsmBr()) {
      while (tryFoldAdjacentInBlock(B0, /*MinTerms=*/3)) {
      }
    }
    if (!Erased.contains(B0) && !B0->empty() && !B0->isEHPad() &&
        !B0->hasEHPadSuccessor() && !B0->mayHaveInlineAsmBr()) {
      while (tryFoldAdjacentInBlock(B0, /*MinTerms=*/2,
                                    /*RequireZeroLatencyGain=*/true)) {
      }
    }
  }

  return Changed;
}
