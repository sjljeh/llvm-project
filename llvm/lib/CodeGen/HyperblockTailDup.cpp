//===- HyperblockTailDup.cpp - Hyperblock side-entrance tail duplication --===//
//
// Part of the LLVM Project, under the Apache License v2.0 with LLVM Exceptions.
// See https://llvm.org/LICENSE.txt for license information.
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
//
//===----------------------------------------------------------------------===//
//
// Generic post-RA tail duplication pass that eliminates side entrances into
// hot hammocks and performs selective FSV-guided node splitting before
// IfConversion. Strictly a no-op unless opted in via
// TargetInstrInfo::getHyperblockConfig(MF).EnableTailDup.
//
//===----------------------------------------------------------------------===//

#include "llvm/CodeGen/HyperblockTailDup.h"
#include "llvm/ADT/SmallPtrSet.h"
#include "llvm/ADT/SmallVector.h"
#include "llvm/ADT/Statistic.h"
#include "llvm/Analysis/ProfileSummaryInfo.h"
#include "llvm/CodeGen/LivePhysRegs.h"
#include "llvm/CodeGen/MBFIWrapper.h"
#include "llvm/CodeGen/MFPropsModifier.h"
#include "llvm/CodeGen/MachineBasicBlock.h"
#include "llvm/CodeGen/MachineBlockFrequencyInfo.h"
#include "llvm/CodeGen/MachineBranchProbabilityInfo.h"
#include "llvm/CodeGen/MachineFunction.h"
#include "llvm/CodeGen/MachineFunctionPass.h"
#include "llvm/CodeGen/MachineLoopInfo.h"
#include "llvm/CodeGen/MachinePassManager.h"
#include "llvm/CodeGen/MachineRegisterInfo.h"
#include "llvm/CodeGen/Passes.h"
#include "llvm/CodeGen/TailDuplicator.h"
#include "llvm/CodeGen/TargetInstrInfo.h"
#include "llvm/CodeGen/TargetSubtargetInfo.h"
#include "llvm/IR/Analysis.h"
#include "llvm/InitializePasses.h"
#include "llvm/Pass.h"
#include "llvm/Support/CommandLine.h"
#include "llvm/Support/Debug.h"
#include "llvm/Support/raw_ostream.h"
#include <algorithm>

using namespace llvm;

#define DEBUG_TYPE "hyperblock-tail-dup"

STATISTIC(NumSideEntrancesEliminated,
          "Number of hyperblock side-entrance merge blocks duplicated");
STATISTIC(NumNodeSplits,
          "Number of unbalanced merge blocks split by FSV ratio");

static cl::opt<bool> DisableHyperblockTailDup(
    "disable-hyperblock-tail-dup", cl::Hidden, cl::init(false),
    cl::desc("Disable generic hyperblock side-entrance tail duplication"));

static cl::opt<bool> ForceHyperblockTailDup(
    "force-hyperblock-tail-dup", cl::Hidden, cl::init(false),
    cl::desc("Force-enable generic hyperblock tail duplication"));

namespace {

unsigned countNonMetaInsts(const MachineBasicBlock &MBB) {
  unsigned Count = 0;
  for (const MachineInstr &MI : MBB) {
    if (MI.isDebugInstr() || MI.isMetaInstruction() || MI.isPosition())
      continue;
    Count += MI.isBundle() ? MI.getBundleSize() : 1U;
  }
  return Count;
}

/// Compute block hazard characteristic in [0, 1]:
///   0.0 = hard hazard (calls, inline asm, ordered memops, frame/EH)
///   0.5 = unanalyzable store
///   1.0 = clean
float computeBlockHazardChar(const MachineBasicBlock &MBB) {
  if (MBB.isEHPad() || MBB.isEHFuncletEntry() || MBB.hasAddressTaken())
    return 0.0f;

  float Char = 1.0f;
  for (const MachineInstr &MI : MBB) {
    if (MI.isDebugInstr())
      continue;
    if (MI.isCall() || MI.isInlineAsm() || MI.hasUnmodeledSideEffects() ||
        MI.hasOrderedMemoryRef() || MI.getFlag(MachineInstr::FrameSetup) ||
        MI.getFlag(MachineInstr::FrameDestroy) || MI.isEHLabel() ||
        MI.isLabel() || MI.isCFIInstruction())
      return 0.0f;
    if (MI.isMetaInstruction() || MI.isPosition())
      continue;
    if (MI.mayStore() && MI.memoperands_empty())
      Char = std::min(Char, 0.5f);
  }
  return Char;
}

/// Check whether \p MBB is compatible with downstream IfConversion predication:
/// reject blocks containing calls, inline asm, indirect branches, traps,
/// ordered memory operations, unmodeled side effects, non-branch barriers,
/// already-predicated instructions (which IfConverter marks IsUnpredicable),
/// unanalyzable conditional branches, or unpredicable instructions.
/// Conditional branch terminators are allowed only when \p AllowCondBranchTerm
/// is true (e.g., a hammock tail block or superblock continuation).
bool isPredicationViableBlock(MachineBasicBlock &MBB,
                              const TargetInstrInfo *TII,
                              bool AllowCondBranchTerm) {
  bool CheckedCondBranch = false;
  for (const MachineInstr &MI : MBB) {
    if (MI.isDebugInstr() || MI.isMetaInstruction() || MI.isPosition() ||
        MI.isPHI())
      continue;
    if (MI.isCall() || MI.isInlineAsm() || MI.isIndirectBranch() ||
        MI.hasUnmodeledSideEffects() || MI.hasOrderedMemoryRef() ||
        MI.getDesc().isTrap())
      return false;
    if (MI.isConditionalBranch()) {
      if (!AllowCondBranchTerm)
        return false;
      if (!CheckedCondBranch) {
        MachineBasicBlock *TBB = nullptr;
        MachineBasicBlock *FBB = nullptr;
        SmallVector<MachineOperand, 4> Cond;
        if (TII->analyzeBranch(MBB, TBB, FBB, Cond, /*AllowModify=*/false))
          return false;
        CheckedCondBranch = true;
      }
      continue;
    }
    if (MI.isTerminator() && MI.isBarrier() && !MI.isUnconditionalBranch() &&
        !MI.isReturn())
      return false;
    if (TII->isPredicated(MI) || !TII->isPredicable(MI))
      return false;
  }
  return true;
}

/// Check if \p MBB is legally duplicable as a post-RA merge block and return
/// its non-meta instruction count in \p NumOps.
bool isLegallyDuplicableMerge(MachineBasicBlock &MBB,
                              const TargetInstrInfo *TII,
                              const MachineLoopInfo *MLI, unsigned MaxSize,
                              unsigned &NumOps) {
  const MachineFunction *MF = MBB.getParent();
  if (!MF || &MBB == &MF->front())
    return false;
  if (MBB.pred_size() < 2)
    return false;
  if (MBB.hasAddressTaken() || MBB.isEHPad() || MBB.isEHFuncletEntry() ||
      MBB.hasEHPadSuccessor() || MBB.isInlineAsmBrIndirectTarget())
    return false;
  if (MLI && MLI->isLoopHeader(&MBB))
    return false;

  // Reject blocks with unanalyzable fallthroughs (updateTerminator cannot
  // repair the fallthrough edge when duplicated into another predecessor).
  MachineBasicBlock *TBB = nullptr;
  MachineBasicBlock *FBB = nullptr;
  SmallVector<MachineOperand, 4> Cond;
  if (TII->analyzeBranch(MBB, TBB, FBB, Cond, /*AllowModify=*/false) &&
      MBB.canFallThrough())
    return false;

  NumOps = 0;
  for (const MachineInstr &MI : MBB) {
    if (MI.isDebugInstr())
      continue;
    if (MI.isPHI() || MI.isBundle() || MI.isInlineAsm() ||
        MI.getOpcode() == TargetOpcode::INLINEASM_BR || MI.isNotDuplicable() ||
        MI.isConvergent() || MI.isLabel() || MI.isCFIInstruction() ||
        MI.isEHLabel() || MI.getFlag(MachineInstr::FrameSetup) ||
        MI.getFlag(MachineInstr::FrameDestroy))
      return false;
    if (MI.isMetaInstruction() || MI.isPosition())
      continue;
    ++NumOps;
    if (NumOps > MaxSize)
      return false;
  }
  return NumOps > 0;
}

class HyperblockTailDupImpl {
  const MachineBranchProbabilityInfo *MBPI;
  const MachineBlockFrequencyInfo *MBFI;
  const MachineLoopInfo *MLI;
  ProfileSummaryInfo *PSI;

public:
  HyperblockTailDupImpl(const MachineBranchProbabilityInfo *MBPI,
                        const MachineBlockFrequencyInfo *MBFI,
                        const MachineLoopInfo *MLI, ProfileSummaryInfo *PSI)
      : MBPI(MBPI), MBFI(MBFI), MLI(MLI), PSI(PSI) {}

  bool run(MachineFunction &MF) {
    if (DisableHyperblockTailDup || MF.empty())
      return false;
    if (!MF.getProperties().hasNoVRegs() || !MF.getRegInfo().tracksLiveness())
      return false;
    if (MF.getFunction().hasOptSize())
      return false;

    const TargetInstrInfo *TII = MF.getSubtarget().getInstrInfo();
    if (!TII)
      return false;

    TargetInstrInfo::HyperblockConfig Cfg = TII->getHyperblockConfig(MF);
    if (!ForceHyperblockTailDup && (!Cfg.Enabled || !Cfg.EnableTailDup))
      return false;
    if (Cfg.MaxTailDupSize == 0)
      return false;

    unsigned OrigFuncInsts = 0;
    for (const MachineBasicBlock &MBB : MF)
      OrigFuncInsts += countNonMetaInsts(MBB);
    unsigned MaxAddedInsts =
        std::max<unsigned>(Cfg.MaxTailDupSize * 2U,
                           (OrigFuncInsts * Cfg.MaxCodeGrowthPct) / 100U);

    MBFIWrapper MBFIW(*MBFI);
    TailDuplicator Duplicator;
    Duplicator.initMF(MF, /*PreRegAlloc=*/false, MBPI, &MBFIW, PSI,
                      /*LayoutMode=*/false, Cfg.MaxTailDupSize);

    SmallVector<MachineBasicBlock *, 32> Worklist;
    for (MachineBasicBlock &MBB : MF) {
      if (MBB.pred_size() >= 2)
        Worklist.push_back(&MBB);
    }

    SmallPtrSet<MachineBasicBlock *, 16> DuplicatedSet;
    SmallPtrSet<MachineBasicBlock *, 16> RemovedSet;
    unsigned AddedInsts = 0;
    bool Changed = false;

    auto OnRemoveFn = [&](MachineBasicBlock *Dead) { RemovedSet.insert(Dead); };
    function_ref<void(MachineBasicBlock *)> OnRemove(OnRemoveFn);

    for (MachineBasicBlock *M : Worklist) {
      if (RemovedSet.contains(M) || DuplicatedSet.contains(M))
        continue;
      if (AddedInsts >= MaxAddedInsts)
        break;

      unsigned NumOps = 0;
      if (!isLegallyDuplicableMerge(*M, TII, MLI, Cfg.MaxTailDupSize, NumOps))
        continue;

      struct PredMetric {
        MachineBasicBlock *Pred = nullptr;
        double EdgeFreq = 0.0;
        double FSV = 0.0;
        float HazardChar = 1.0f;
        bool CanDup = false;
      };

      SmallVector<PredMetric, 8> Preds;
      double MaxEdgeFreq = 0.0;
      for (MachineBasicBlock *P : M->predecessors()) {
        if (P == M)
          continue;
        PredMetric PM;
        PM.Pred = P;
        uint64_t BF = MBFIW.getBlockFreq(P).getFrequency();
        BranchProbability Prob = MBPI->getEdgeProbability(P, M);
        double ProbD = Prob.isUnknown()
                           ? 0.5
                           : (static_cast<double>(Prob.getNumerator()) /
                              static_cast<double>(Prob.getDenominator()));
        PM.EdgeFreq = static_cast<double>(BF) * ProbD;
        PM.HazardChar = computeBlockHazardChar(*P);
        unsigned POps = std::max(1U, countNonMetaInsts(*P));
        PM.FSV = static_cast<double>(Cfg.ArchWidthScale) *
                 (PM.EdgeFreq / static_cast<double>(POps)) *
                 static_cast<double>(PM.HazardChar);
        PM.CanDup = Duplicator.canTailDuplicate(M, P);
        MaxEdgeFreq = std::max(MaxEdgeFreq, PM.EdgeFreq);
        Preds.push_back(PM);
      }

      if (Preds.size() < 2)
        continue;

      // Condition 1: Side-entrance elimination.
      // Partition predecessors into hot/clean hammock members vs cold or
      // hazard-excluded side-entrance predecessors.
      SmallVector<MachineBasicBlock *, 4> HotPreds;
      SmallVector<MachineBasicBlock *, 4> ExcludedPreds;
      double ColdCutoff = MaxEdgeFreq * 0.20;

      for (const PredMetric &PM : Preds) {
        bool IsExcluded =
            (PM.HazardChar == 0.0f) ||
            (MaxEdgeFreq > 0.0 && PM.EdgeFreq < ColdCutoff);
        if (IsExcluded)
          ExcludedPreds.push_back(PM.Pred);
        else
          HotPreds.push_back(PM.Pred);
      }

      SmallVector<MachineBasicBlock *, 4> CandPreds;
      MachineBasicBlock *KeepPred = nullptr;
      bool IsSideEntrance = false;

      if (!HotPreds.empty() && !ExcludedPreds.empty() &&
          ExcludedPreds.size() <= 2) {
        // Predication-viability pre-check: avoid permanently duplicating merge
        // block M into side-entrance predecessors unless M itself is free of
        // unpredicable instructions/calls/barriers AND the hot hammock arms
        // are viable for downstream IfConversion.
        bool MergeViable = isPredicationViableBlock(
            *M, TII, /*AllowCondBranchTerm=*/HotPreds.size() >= 2);
        // When HotPreds.size() == 1, the single hot predecessor is a hammock
        // header (not itself predicated by IfConverter); only require hot
        // hammock arms to be predication-viable when there are >= 2 hot arms.
        bool HotArmsViable =
            MergeViable &&
            (HotPreds.size() < 2 ||
             llvm::all_of(HotPreds, [&](MachineBasicBlock *HP) {
               return isPredicationViableBlock(*HP, TII,
                                               /*AllowCondBranchTerm=*/true);
             }));
        if (HotArmsViable) {
          for (MachineBasicBlock *C : ExcludedPreds) {
            if (Duplicator.canTailDuplicate(M, C))
              CandPreds.push_back(C);
          }
          if (!CandPreds.empty()) {
            KeepPred = HotPreds.front();
            IsSideEntrance = true;
          }
        }
      }

      // Condition 2: Selective node splitting for strongly unbalanced
      // intra-hyperblock merges (max(FSV) / min(FSV) >= NodeSplitFSVRatio).
      // Never split a merge block that contains a call or unpredicable barrier
      // (which would destroy if-convertibility of BestHot->Pred) or a 2-pred
      // diamond merge whose two arms share a single common parent (leaving it
      // intact for IfConverter to predicate as a diamond / 1-cold-exit diamond).
      bool MergeViableForSplit =
          isPredicationViableBlock(*M, TII, /*AllowCondBranchTerm=*/true);
      bool IsTwoArmDiamondMerge =
          Preds.size() == 2 && Preds[0].Pred->pred_size() == 1 &&
          Preds[1].Pred->pred_size() == 1 &&
          *Preds[0].Pred->pred_begin() == *Preds[1].Pred->pred_begin();
      if (CandPreds.empty() && MergeViableForSplit && !IsTwoArmDiamondMerge &&
          Cfg.NodeSplitFSVRatio > 1.0f) {
        const PredMetric *BestHot = nullptr;
        const PredMetric *WorstSlow = nullptr;
        for (const PredMetric &PM : Preds) {
          if (PM.HazardChar <= 0.0f)
            continue;
          if (!BestHot || PM.FSV > BestHot->FSV)
            BestHot = &PM;
          if (!WorstSlow || PM.FSV < WorstSlow->FSV)
            WorstSlow = &PM;
        }
        if (BestHot && WorstSlow && BestHot != WorstSlow && BestHot->CanDup &&
            WorstSlow->FSV > 0.0 &&
            BestHot->FSV >=
                WorstSlow->FSV * static_cast<double>(Cfg.NodeSplitFSVRatio)) {
          CandPreds.push_back(BestHot->Pred);
          KeepPred = WorstSlow->Pred;
        }
      }

      if (CandPreds.empty())
        continue;

      unsigned EstAdded = NumOps * CandPreds.size();
      if (AddedInsts + EstAdded > MaxAddedInsts)
        continue;

      LLVM_DEBUG(dbgs() << "HyperblockTailDup: duplicating "
                        << printMBBReference(*M) << " (" << NumOps
                        << " ops) into " << CandPreds.size() << " pred(s) ("
                        << (IsSideEntrance ? "side-entrance" : "node-split")
                        << ")\n");

      SmallVector<MachineBasicBlock *, 4> DupPreds;
      if (Duplicator.tailDuplicateAndUpdate(/*IsSimple=*/false, M, KeepPred,
                                            &DupPreds, &OnRemove,
                                            &CandPreds)) {
        DuplicatedSet.insert(M);
        AddedInsts += NumOps * DupPreds.size();
        for (MachineBasicBlock *DP : DupPreds) {
          if (!RemovedSet.contains(DP))
            recomputeLivenessFlags(*DP);
        }
        if (!RemovedSet.contains(M))
          recomputeLivenessFlags(*M);
        if (IsSideEntrance)
          ++NumSideEntrancesEliminated;
        else
          ++NumNodeSplits;
        Changed = true;
      }
    }

    return Changed;
  }
};

class HyperblockTailDupLegacy : public MachineFunctionPass {
public:
  static char ID;

  HyperblockTailDupLegacy() : MachineFunctionPass(ID) {
    initializeHyperblockTailDupLegacyPass(*PassRegistry::getPassRegistry());
  }

  StringRef getPassName() const override {
    return "Hyperblock Side-Entrance Tail Duplication";
  }

  MachineFunctionProperties getRequiredProperties() const override {
    return MachineFunctionProperties().setNoVRegs();
  }

  void getAnalysisUsage(AnalysisUsage &AU) const override {
    AU.addRequired<MachineBranchProbabilityInfoWrapperPass>();
    AU.addRequired<MachineBlockFrequencyInfoWrapperPass>();
    AU.addRequired<MachineLoopInfoWrapperPass>();
    AU.addRequired<ProfileSummaryInfoWrapperPass>();
    MachineFunctionPass::getAnalysisUsage(AU);
  }

  bool runOnMachineFunction(MachineFunction &MF) override {
    if (skipFunction(MF.getFunction()))
      return false;
    const auto *MBPI =
        &getAnalysis<MachineBranchProbabilityInfoWrapperPass>().getMBPI();
    const auto *MBFI =
        &getAnalysis<MachineBlockFrequencyInfoWrapperPass>().getMBFI();
    const auto *MLI = &getAnalysis<MachineLoopInfoWrapperPass>().getLI();
    auto *PSI = &getAnalysis<ProfileSummaryInfoWrapperPass>().getPSI();
    HyperblockTailDupImpl Impl(MBPI, MBFI, MLI, PSI);
    return Impl.run(MF);
  }
};

} // end anonymous namespace

char HyperblockTailDupLegacy::ID = 0;
char &llvm::HyperblockTailDupLegacyID = HyperblockTailDupLegacy::ID;

INITIALIZE_PASS_BEGIN(HyperblockTailDupLegacy, DEBUG_TYPE,
                      "Hyperblock Side-Entrance Tail Duplication", false, false)
INITIALIZE_PASS_DEPENDENCY(MachineBranchProbabilityInfoWrapperPass)
INITIALIZE_PASS_DEPENDENCY(MachineBlockFrequencyInfoWrapperPass)
INITIALIZE_PASS_DEPENDENCY(MachineLoopInfoWrapperPass)
INITIALIZE_PASS_DEPENDENCY(ProfileSummaryInfoWrapperPass)
INITIALIZE_PASS_END(HyperblockTailDupLegacy, DEBUG_TYPE,
                    "Hyperblock Side-Entrance Tail Duplication", false, false)

PreservedAnalyses
HyperblockTailDupPass::run(MachineFunction &MF,
                           MachineFunctionAnalysisManager &MFAM) {
  MFPropsModifier _(*this, MF);
  const auto *MBPI = &MFAM.getResult<MachineBranchProbabilityAnalysis>(MF);
  const auto *MBFI = &MFAM.getResult<MachineBlockFrequencyAnalysis>(MF);
  const auto *MLI = &MFAM.getResult<MachineLoopAnalysis>(MF);
  auto *PSI = MFAM.getResult<ModuleAnalysisManagerMachineFunctionProxy>(MF)
                  .getCachedResult<ProfileSummaryAnalysis>(
                      *MF.getFunction().getParent());

  HyperblockTailDupImpl Impl(MBPI, MBFI, MLI, PSI);
  if (!Impl.run(MF))
    return PreservedAnalyses::all();
  return getMachineFunctionPassPreservedAnalyses();
}
