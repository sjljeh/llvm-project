//===- IfConversion.cpp - Machine code if conversion pass -----------------===//
//
// Part of the LLVM Project, under the Apache License v2.0 with LLVM Exceptions.
// See https://llvm.org/LICENSE.txt for license information.
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
//
//===----------------------------------------------------------------------===//
//
// This file implements the machine instruction level if-conversion pass, which
// tries to convert conditional branches into predicated instructions.
//
//===----------------------------------------------------------------------===//

#include "llvm/CodeGen/IfConversion.h"
#include "BranchFolding.h"
#include "CodeGenOptions.h"
#include "llvm/ADT/STLExtras.h"
#include "llvm/ADT/ScopeExit.h"
#include "llvm/ADT/SmallSet.h"
#include "llvm/ADT/SmallVector.h"
#include "llvm/ADT/SparseSet.h"
#include "llvm/ADT/Statistic.h"
#include "llvm/ADT/iterator_range.h"
#include "llvm/Analysis/ProfileSummaryInfo.h"
#include "llvm/CodeGen/LivePhysRegs.h"
#include "llvm/CodeGen/MBFIWrapper.h"
#include "llvm/CodeGen/MachineBasicBlock.h"
#include "llvm/CodeGen/MachineBlockFrequencyInfo.h"
#include "llvm/CodeGen/MachineBranchProbabilityInfo.h"
#include "llvm/CodeGen/MachineFunction.h"
#include "llvm/CodeGen/MachineFunctionAnalysisManager.h"
#include "llvm/CodeGen/MachineFunctionPass.h"
#include "llvm/CodeGen/MachineInstr.h"
#include "llvm/CodeGen/MachineInstrBuilder.h"
#include "llvm/CodeGen/MachineOperand.h"
#include "llvm/CodeGen/MachinePassManager.h"
#include "llvm/CodeGen/MachinePredicateAnalysis.h"
#include "llvm/CodeGen/MachineRegisterInfo.h"
#include "llvm/CodeGen/RegisterClassInfo.h"
#include "llvm/CodeGen/TargetInstrInfo.h"
#include "llvm/CodeGen/TargetRegisterInfo.h"
#include "llvm/CodeGen/TargetSchedule.h"
#include "llvm/CodeGen/TargetSubtargetInfo.h"
#include "llvm/IR/Analysis.h"
#include "llvm/IR/DebugLoc.h"
#include "llvm/InitializePasses.h"
#include "llvm/Pass.h"
#include "llvm/Support/BranchProbability.h"
#include "llvm/Support/Debug.h"
#include "llvm/Support/ErrorHandling.h"
#include "llvm/Support/raw_ostream.h"
#include <algorithm>
#include <cassert>
#include <functional>
#include <iterator>
#include <memory>
#include <utility>
#include <vector>

using namespace llvm;

#define DEBUG_TYPE "if-converter"

STATISTIC(NumSimple,       "Number of simple if-conversions performed");
STATISTIC(NumSimpleFalse,  "Number of simple (F) if-conversions performed");
STATISTIC(NumTriangle,     "Number of triangle if-conversions performed");
STATISTIC(NumTriangleRev,  "Number of triangle (R) if-conversions performed");
STATISTIC(NumTriangleFalse,"Number of triangle (F) if-conversions performed");
STATISTIC(NumTriangleFRev, "Number of triangle (F/R) if-conversions performed");
STATISTIC(NumDiamonds,     "Number of diamond if-conversions performed");
STATISTIC(NumDiamondColdExits,
          "Number of cold-exit diamond if-conversions performed");
STATISTIC(NumForkedDiamonds, "Number of forked-diamond if-conversions performed");
STATISTIC(NumIfConvBBs,    "Number of if-converted blocks");
STATISTIC(NumDupBBs,       "Number of duplicated blocks");
STATISTIC(NumDiamondTailDups,
          "Number of selective diamond arm tail-duplications performed");
STATISTIC(NumHyperblockPredCalls,
          "Number of predicated call blocks if-converted");
STATISTIC(NumHyperblockNested,
          "Number of nested hyperblock if-conversions performed");
STATISTIC(NumParOrAndCmFolds,
          "Number of parallel .or.andcm compare reductions folded");
STATISTIC(NumCascadeCaseA,
          "Number of unpredicated multi-way branch cascades collapsed");
STATISTIC(NumCascadeCaseB,
          "Number of predicated guard-ladder branch cascades collapsed");
STATISTIC(NumUnpred,       "Number of true blocks of diamonds unpredicated");

static constexpr unsigned MaxHyperblockBBs = 12;
static constexpr unsigned MaxHyperblockNestingDepth = 4;
static constexpr unsigned MaxHyperblockMergedInsts = 48;
static constexpr unsigned MaxDiamondTailDupInsts = 8;

namespace {

class IfConverterImpl {
  enum IfcvtKind {
    ICNotClassfied,  // BB data valid, but not classified.
    ICSimpleFalse,   // Same as ICSimple, but on the false path.
    ICSimple,        // BB is entry of an one split, no rejoin sub-CFG.
    ICTriangleFRev,  // Same as ICTriangleFalse, but false path rev condition.
    ICTriangleRev,   // Same as ICTriangle, but true path rev condition.
    ICTriangleFalse, // Same as ICTriangle, but on the false path.
    ICTriangle,      // BB is entry of a triangle sub-CFG.
    ICDiamond,       // BB is entry of a diamond sub-CFG.
    ICDiamondColdExit, // Diamond where one arm has a cold side-exit edge.
    ICForkedDiamond  // BB is entry of an almost diamond sub-CFG, with a
                     // common tail that can be shared.
  };

  /// One per MachineBasicBlock, this is used to cache the result
  /// if-conversion feasibility analysis. This includes results from
  /// TargetInstrInfo::analyzeBranch() (i.e. TBB, FBB, and Cond), and its
  /// classification, and common tail block of its successors (if it's a
  /// diamond shape), its size, whether it's predicable, and whether any
  /// instruction can clobber the 'would-be' predicate.
  ///
  /// IsDone          - True if BB is not to be considered for ifcvt.
  /// IsBeingAnalyzed - True if BB is currently being analyzed.
  /// IsAnalyzed      - True if BB has been analyzed (info is still valid).
  /// IsEnqueued      - True if BB has been enqueued to be ifcvt'ed.
  /// IsBrAnalyzable  - True if analyzeBranch() returns false.
  /// HasFallThrough  - True if BB has fallthrough to the following BB.
  ///                   Note that BB may have a fallthrough if both
  ///                   !HasFallThrough and !IsBrAnalyzable is true. Also note
  ///                   that blockNeverFallThrough() can be used to prove that
  ///                   there is no fall through.
  /// IsUnpredicable  - True if BB is known to be unpredicable.
  /// ClobbersPred    - True if BB could modify predicates (e.g. has
  ///                   cmp, call, etc.)
  /// NonPredSize     - Number of non-predicated instructions.
  /// ExtraCost       - Extra cost for multi-cycle instructions.
  /// ExtraCost2      - Some instructions are slower when predicated
  /// BB              - Corresponding MachineBasicBlock.
  /// TrueBB / FalseBB- See analyzeBranch(), but note that FalseBB can be set
  ///                   by AnalyzeBranches even if there is a fallthrough. So
  ///                   it doesn't correspond exactly to the result from
  ///                   TTI::analyzeBranch.
  /// BrCond          - Conditions for end of block conditional branches.
  /// Predicate       - Predicate used in the BB.
  struct BBInfo {
    bool IsDone : 1;
    bool IsBeingAnalyzed : 1;
    bool IsAnalyzed : 1;
    bool IsEnqueued : 1;
    bool IsBrAnalyzable : 1;
    bool IsBrReversible : 1;
    bool HasFallThrough : 1;
    bool IsUnpredicable : 1;
    bool CannotBeCopied : 1;
    bool ClobbersPred : 1;
    bool HasPredicableCall : 1;
    bool HasPostCallOps : 1;
    bool HasNestedPreds : 1;
    bool ClobbersVolatilePreds : 1;
    bool ClobbersAllPreds : 1;
    unsigned NonPredSize = 0;
    unsigned ExtraCost = 0;
    unsigned ExtraCost2 = 0;
    unsigned HyperblockBBCount = 1;
    unsigned HyperblockDepth = 0;
    MachineBasicBlock *BB = nullptr;
    MachineBasicBlock *TrueBB = nullptr;
    MachineBasicBlock *FalseBB = nullptr;
    SmallVector<MachineOperand, 4> BrCond;
    SmallVector<MachineOperand, 4> Predicate;
    SmallVector<MCRegister, 4> ClobberedPredRegs;
    SmallVector<MCRegister, 4> InternalUncPreds;
    SmallVector<MCRegister, 4> NonUncClobberedPredRegs;

    BBInfo()
        : IsDone(false), IsBeingAnalyzed(false), IsAnalyzed(false),
          IsEnqueued(false), IsBrAnalyzable(false), IsBrReversible(false),
          HasFallThrough(false), IsUnpredicable(false), CannotBeCopied(false),
          ClobbersPred(false), HasPredicableCall(false), HasPostCallOps(false),
          HasNestedPreds(false), ClobbersVolatilePreds(false),
          ClobbersAllPreds(false) {}
  };

  /// Record information about pending if-conversions to attempt:
  /// BBI             - Corresponding BBInfo.
  /// Kind            - Type of block. See IfcvtKind.
  /// NeedSubsumption - True if the to-be-predicated BB has already been
  ///                   predicated.
  /// NumDups      - Number of instructions that would be duplicated due
  ///                   to this if-conversion. (For diamonds, the number of
  ///                   identical instructions at the beginnings of both
  ///                   paths).
  /// NumDups2     - For diamonds, the number of identical instructions
  ///                   at the ends of both paths.
  struct IfcvtToken {
    BBInfo &BBI;
    IfcvtKind Kind;
    unsigned NumDups;
    unsigned NumDups2;
    bool NeedSubsumption : 1;
    bool TClobbersPred : 1;
    bool FClobbersPred : 1;

    IfcvtToken(BBInfo &b, IfcvtKind k, bool s, unsigned d, unsigned d2 = 0,
               bool tc = false, bool fc = false)
        : BBI(b), Kind(k), NumDups(d), NumDups2(d2), NeedSubsumption(s),
          TClobbersPred(tc), FClobbersPred(fc) {}
  };

  /// Results of if-conversion feasibility analysis indexed by basic block
  /// number.
  std::vector<BBInfo> BBAnalysis;
  TargetSchedModel SchedModel;

  const TargetInstrInfo *TII = nullptr;
  const TargetRegisterInfo *TRI = nullptr;
  const MachineBranchProbabilityInfo *MBPI = nullptr;
  MBFIWrapper *MBFI = nullptr;
  MachineRegisterInfo *MRI = nullptr;

  LivePhysRegs Redefs;

  bool PreRegAlloc = true;
  bool EnableHyperblock = false;
  bool MadeChange = false;
  int FnNum = -1;

  static MCRegister extractCondPredReg(ArrayRef<MachineOperand> Cond) {
    if (Cond.empty() || !Cond[0].isReg() || !Cond[0].getReg().isPhysical())
      return MCRegister();
    return Cond[0].getReg().asMCReg();
  }

  bool doesBlockClobberPredReg(const BBInfo &BBI, MCRegister PReg,
                               const MachineFunction &MF,
                               bool IgnoreInternalUnc = false) const;
  bool sharedRangeTouchesPreds(const MachineBasicBlock &MBB,
                               MachineBasicBlock::const_iterator IB,
                               MachineBasicBlock::const_iterator IE,
                               ArrayRef<MCRegister> Preds) const;
  bool renameConflictingInternalPreds(
      MachineBasicBlock &ArmBB, ArrayRef<MCRegister> InternalPreds,
      ArrayRef<MCRegister> AvoidPreds, const MachineBasicBlock *SiblingBB,
      const MachineBasicBlock *JoinBB, const MachineBasicBlock *ExtraBB,
      bool DryRun, SmallVectorImpl<MachineOperand> *UpdateCond = nullptr,
      SmallVectorImpl<std::pair<MCRegister, MCRegister>> *OutMapping =
          nullptr) const;
  bool canPredicateArmWithCond(
      const BBInfo &ArmBBI, ArrayRef<MachineOperand> Cond,
      ArrayRef<MachineOperand> SiblingCond, const MachineBasicBlock *SiblingBB,
      const MachineBasicBlock *JoinBB, ArrayRef<MCRegister> ExtraAvoid = {},
      SmallVectorImpl<std::pair<MCRegister, MCRegister>> *OutMapping = nullptr,
      const MachineBasicBlock *ExtraBB = nullptr) const;
  bool isDiamondArmDupProfitable(const MachineBasicBlock &HeaderBB,
                                 const BBInfo &ArmBBI,
                                 BranchProbability EdgeProb) const;
  bool isHyperblockTriangleProfitable(const BBInfo &HeaderBBI,
                                      const BBInfo &CvtBBI, unsigned Dups,
                                      BranchProbability Prob) const;
  bool isHyperblockDiamondProfitable(const BBInfo &HeaderBBI,
                                     const BBInfo &TBBI, const BBInfo &FBBI,
                                     unsigned SharedDups, unsigned TailDupOps,
                                     BranchProbability TrueProb,
                                     bool HasColdExit) const;
  bool foldParallelOrAndCmDiamonds(MachineFunction &MF);
  bool collapseMultiWayCascades(MachineFunction &MF);
  bool ValidDiamondColdExit(const BBInfo &HeaderBBI, BBInfo &TrueBBI,
                            BBInfo &FalseBBI, ArrayRef<MachineOperand> TrueCond,
                            ArrayRef<MachineOperand> FalseCond,
                            bool &ExitOnTrue,
                            MachineBasicBlock *&TailBB,
                            MachineBasicBlock *&ColdBB) const;
  bool IfConvertDiamondColdExit(BBInfo &BBI);

  bool reverseBranchCondition(BBInfo &BBI) const;
  bool ValidSimple(BBInfo &TrueBBI, unsigned &Dups,
                   BranchProbability Prediction) const;
  bool ValidTriangle(BBInfo &TrueBBI, BBInfo &FalseBBI, bool FalseBranch,
                     unsigned &Dups, BranchProbability Prediction) const;
  bool CountDuplicatedInstructions(
      MachineBasicBlock::iterator &TIB, MachineBasicBlock::iterator &FIB,
      MachineBasicBlock::iterator &TIE, MachineBasicBlock::iterator &FIE,
      unsigned &Dups1, unsigned &Dups2, MachineBasicBlock &TBB,
      MachineBasicBlock &FBB, bool SkipUnconditionalBranches) const;
  bool ValidDiamond(BBInfo &TrueBBI, BBInfo &FalseBBI, unsigned &Dups1,
                    unsigned &Dups2, BBInfo &TrueBBICalc,
                    BBInfo &FalseBBICalc,
                    const BBInfo *HeaderBBI = nullptr,
                    ArrayRef<MachineOperand> TrueCond = {},
                    ArrayRef<MachineOperand> FalseCond = {}) const;
  bool ValidForkedDiamond(BBInfo &TrueBBI, BBInfo &FalseBBI, unsigned &Dups1,
                          unsigned &Dups2, BBInfo &TrueBBICalc,
                          BBInfo &FalseBBICalc) const;
  void AnalyzeBranches(BBInfo &BBI);
  void ScanInstructions(BBInfo &BBI, MachineBasicBlock::iterator &Begin,
                        MachineBasicBlock::iterator &End,
                        bool BranchUnpredicable = false) const;
  bool RescanInstructions(MachineBasicBlock::iterator &TIB,
                          MachineBasicBlock::iterator &FIB,
                          MachineBasicBlock::iterator &TIE,
                          MachineBasicBlock::iterator &FIE, BBInfo &TrueBBI,
                          BBInfo &FalseBBI,
                          ArrayRef<MachineOperand> TrueCond = {},
                          ArrayRef<MachineOperand> FalseCond = {}) const;
  void AnalyzeBlock(MachineBasicBlock &MBB,
                    std::vector<std::unique_ptr<IfcvtToken>> &Tokens);
  bool FeasibilityAnalysis(BBInfo &BBI, SmallVectorImpl<MachineOperand> &Pred,
                           bool isTriangle = false, bool RevBranch = false,
                           bool hasCommonTail = false);
  void AnalyzeBlocks(MachineFunction &MF,
                     std::vector<std::unique_ptr<IfcvtToken>> &Tokens);
  void InvalidatePreds(MachineBasicBlock &MBB);
  bool IfConvertSimple(BBInfo &BBI, IfcvtKind Kind);
  bool IfConvertTriangle(BBInfo &BBI, IfcvtKind Kind);
  bool IfConvertDiamondCommon(BBInfo &BBI, BBInfo &TrueBBI, BBInfo &FalseBBI,
                              unsigned NumDups1, unsigned NumDups2,
                              bool TClobbersPred, bool FClobbersPred,
                              bool RemoveBranch, bool MergeAddEdges);
  bool IfConvertDiamond(BBInfo &BBI, IfcvtKind Kind, unsigned NumDups1,
                        unsigned NumDups2, bool TClobbers, bool FClobbers);
  bool IfConvertForkedDiamond(BBInfo &BBI, IfcvtKind Kind, unsigned NumDups1,
                              unsigned NumDups2, bool TClobbers,
                              bool FClobbers);
  void PredicateBlock(BBInfo &BBI, MachineBasicBlock::iterator E,
                      SmallVectorImpl<MachineOperand> &Cond,
                      SmallSet<MCRegister, 4> *LaterRedefs = nullptr);
  void CopyAndPredicateBlock(BBInfo &ToBBI, BBInfo &FromBBI,
                             SmallVectorImpl<MachineOperand> &Cond,
                             bool IgnoreBr = false);
  void MergeBlocks(BBInfo &ToBBI, BBInfo &FromBBI, bool AddEdges = true);

  bool MeetIfcvtSizeLimit(MachineBasicBlock &BB, unsigned Cycle, unsigned Extra,
                          BranchProbability Prediction) const {
    return Cycle > 0 && TII->isProfitableToIfCvt(BB, Cycle, Extra, Prediction);
  }

  bool MeetIfcvtSizeLimit(BBInfo &TBBInfo, BBInfo &FBBInfo,
                          MachineBasicBlock &CommBB, unsigned Dups,
                          BranchProbability Prediction, bool Forked) const {
    const MachineFunction &MF = *TBBInfo.BB->getParent();
    if (MF.getFunction().hasMinSize()) {
      MachineBasicBlock::iterator TIB = TBBInfo.BB->begin();
      MachineBasicBlock::iterator FIB = FBBInfo.BB->begin();
      MachineBasicBlock::iterator TIE = TBBInfo.BB->end();
      MachineBasicBlock::iterator FIE = FBBInfo.BB->end();

      unsigned Dups1 = 0, Dups2 = 0;
      if (!CountDuplicatedInstructions(TIB, FIB, TIE, FIE, Dups1, Dups2,
                                       *TBBInfo.BB, *FBBInfo.BB,
                                       /*SkipUnconditionalBranches*/ true))
        llvm_unreachable("should already have been checked by ValidDiamond");

      unsigned BranchBytes = 0;
      unsigned CommonBytes = 0;

      // Count common instructions at the start of the true and false blocks.
      for (auto &I : make_range(TBBInfo.BB->begin(), TIB)) {
        LLVM_DEBUG(dbgs() << "Common inst: " << I);
        CommonBytes += TII->getInstSizeInBytes(I);
      }
      for (auto &I : make_range(FBBInfo.BB->begin(), FIB)) {
        LLVM_DEBUG(dbgs() << "Common inst: " << I);
        CommonBytes += TII->getInstSizeInBytes(I);
      }

      // Count instructions at the end of the true and false blocks, after
      // the ones we plan to predicate. Analyzable branches will be removed
      // (unless this is a forked diamond), and all other instructions are
      // common between the two blocks.
      for (auto &I : make_range(TIE, TBBInfo.BB->end())) {
        if (I.isBranch() && TBBInfo.IsBrAnalyzable && !Forked) {
          LLVM_DEBUG(dbgs() << "Saving branch: " << I);
          BranchBytes += TII->predictBranchSizeForIfCvt(I);
        } else {
          LLVM_DEBUG(dbgs() << "Common inst: " << I);
          CommonBytes += TII->getInstSizeInBytes(I);
        }
      }
      for (auto &I : make_range(FIE, FBBInfo.BB->end())) {
        if (I.isBranch() && FBBInfo.IsBrAnalyzable && !Forked) {
          LLVM_DEBUG(dbgs() << "Saving branch: " << I);
          BranchBytes += TII->predictBranchSizeForIfCvt(I);
        } else {
          LLVM_DEBUG(dbgs() << "Common inst: " << I);
          CommonBytes += TII->getInstSizeInBytes(I);
        }
      }
      for (auto &I : CommBB.terminators()) {
        if (I.isBranch()) {
          LLVM_DEBUG(dbgs() << "Saving branch: " << I);
          BranchBytes += TII->predictBranchSizeForIfCvt(I);
        }
      }

      // The common instructions in one branch will be eliminated, halving
      // their code size.
      CommonBytes /= 2;

      // Count the instructions which we need to predicate.
      unsigned NumPredicatedInstructions = 0;
      for (auto &I : make_range(TIB, TIE)) {
        if (!I.isDebugInstr()) {
          LLVM_DEBUG(dbgs() << "Predicating: " << I);
          NumPredicatedInstructions++;
        }
      }
      for (auto &I : make_range(FIB, FIE)) {
        if (!I.isDebugInstr()) {
          LLVM_DEBUG(dbgs() << "Predicating: " << I);
          NumPredicatedInstructions++;
        }
      }

      // Even though we're optimising for size at the expense of performance,
      // avoid creating really long predicated blocks.
      if (NumPredicatedInstructions > 15)
        return false;

      // Some targets (e.g. Thumb2) need to insert extra instructions to
      // start predicated blocks.
      unsigned ExtraPredicateBytes =
          TII->extraSizeToPredicateInstructions(MF, NumPredicatedInstructions);

      LLVM_DEBUG(
          dbgs() << "MeetIfcvtSizeLimit(BranchBytes=" << BranchBytes
                 << ", CommonBytes=" << CommonBytes
                 << ", NumPredicatedInstructions=" << NumPredicatedInstructions
                 << ", ExtraPredicateBytes=" << ExtraPredicateBytes << ")\n");
      return (BranchBytes + CommonBytes) > ExtraPredicateBytes;
    } else {
      unsigned TCycle = TBBInfo.NonPredSize + TBBInfo.ExtraCost - Dups;
      unsigned FCycle = FBBInfo.NonPredSize + FBBInfo.ExtraCost - Dups;
      bool Res = TCycle > 0 && FCycle > 0 &&
                 TII->isProfitableToIfCvt(
                     *TBBInfo.BB, TCycle, TBBInfo.ExtraCost2, *FBBInfo.BB,
                     FCycle, FBBInfo.ExtraCost2, Prediction);
      LLVM_DEBUG(dbgs() << "MeetIfcvtSizeLimit(TCycle=" << TCycle << ", FCycle="
                        << FCycle << ", TExtra=" << TBBInfo.ExtraCost2
                        << ", FExtra=" << FBBInfo.ExtraCost2 << ") = " << Res
                        << "\n");
      return Res;
    }
  }

  /// Returns true if Block ends without a terminator.
  bool blockAlwaysFallThrough(BBInfo &BBI) const {
    return BBI.IsBrAnalyzable && BBI.TrueBB == nullptr;
  }

  /// Returns true if Block is known not to fallthrough to the following BB.
  bool blockNeverFallThrough(BBInfo &BBI) const {
    // Trust "HasFallThrough" if we could analyze branches.
    if (BBI.IsBrAnalyzable)
      return !BBI.HasFallThrough;
    // If this is the last MBB in the function, or if the textual successor
    // isn't in the successor list, then there is no fallthrough.
    MachineFunction::iterator PI = BBI.BB->getIterator();
    MachineFunction::iterator I = std::next(PI);
    if (I == BBI.BB->getParent()->end() || !PI->isSuccessor(&*I))
      return true;
    // Could not prove that there is no fallthrough.
    return false;
  }

  /// Used to sort if-conversion candidates.
  static bool IfcvtTokenCmp(const std::unique_ptr<IfcvtToken> &C1,
                            const std::unique_ptr<IfcvtToken> &C2) {
    int Incr1 = (C1->Kind == ICDiamond) ? -(int)(C1->NumDups + C1->NumDups2)
                                        : (int)C1->NumDups;
    int Incr2 = (C2->Kind == ICDiamond) ? -(int)(C2->NumDups + C2->NumDups2)
                                        : (int)C2->NumDups;
    if (Incr1 > Incr2)
      return true;
    else if (Incr1 == Incr2) {
      // Favors subsumption.
      if (!C1->NeedSubsumption && C2->NeedSubsumption)
        return true;
      else if (C1->NeedSubsumption == C2->NeedSubsumption) {
        // Favors diamond over triangle, etc.
        if ((unsigned)C1->Kind < (unsigned)C2->Kind)
          return true;
        else if (C1->Kind == C2->Kind)
          return C1->BBI.BB->getNumber() < C2->BBI.BB->getNumber();
      }
    }
    return false;
  }

public:
  bool runOnMachineFunction(
      MachineFunction &MF, function_ref<MachineBlockFrequencyInfo &()> GetMBFI,
      function_ref<MachineBranchProbabilityInfo *()> GetMBPI,
      function_ref<ProfileSummaryInfo *()> GetPSI,
      function_ref<bool(const MachineFunction &MF)> PredicateFtor);
};

class IfConverterLegacy : public MachineFunctionPass {
  std::function<bool(const MachineFunction &)> PredicateFtor;

public:
  static char ID;

  IfConverterLegacy(std::function<bool(const MachineFunction &)> Ftor = nullptr)
      : MachineFunctionPass(ID), PredicateFtor(std::move(Ftor)) {}

  void getAnalysisUsage(AnalysisUsage &AU) const override {
    AU.addRequired<MachineBlockFrequencyInfoWrapperPass>();
    AU.addRequired<MachineBranchProbabilityInfoWrapperPass>();
    AU.addRequired<ProfileSummaryInfoWrapperPass>();
    AU.addPreserved<MachineRegisterClassInfoWrapperPass>();
    MachineFunctionPass::getAnalysisUsage(AU);
  }

  bool runOnMachineFunction(MachineFunction &MF) override;

  MachineFunctionProperties getRequiredProperties() const override {
    return MachineFunctionProperties().setNoVRegs();
  }
};

} // end anonymous namespace

char IfConverterLegacy::ID = 0;

char &llvm::IfConverterID = IfConverterLegacy::ID;

INITIALIZE_PASS_BEGIN(IfConverterLegacy, DEBUG_TYPE, "If Converter", false,
                      false)
INITIALIZE_PASS_DEPENDENCY(MachineBranchProbabilityInfoWrapperPass)
INITIALIZE_PASS_DEPENDENCY(ProfileSummaryInfoWrapperPass)
INITIALIZE_PASS_END(IfConverterLegacy, DEBUG_TYPE, "If Converter", false, false)

bool IfConverterImpl::runOnMachineFunction(
    MachineFunction &MF, function_ref<MachineBlockFrequencyInfo &()> GetMBFI,
    function_ref<MachineBranchProbabilityInfo *()> GetMBPI,
    function_ref<ProfileSummaryInfo *()> GetPSI,
    function_ref<bool(const MachineFunction &MF)> PredicateFtor) {
  if (PredicateFtor(MF))
    return false;

  const CodeGenOptions &Opts = getCodeGenOptions(MF);
  const TargetSubtargetInfo &ST = MF.getSubtarget();
  TII = ST.getInstrInfo();
  TRI = ST.getRegisterInfo();
  MBFIWrapper MBFIWrap(GetMBFI());
  MBFI = &MBFIWrap;
  MBPI = GetMBPI();
  ProfileSummaryInfo *PSI = GetPSI();
  MRI = &MF.getRegInfo();
  SchedModel.init(&ST);

  if (!TII) return false;

  PreRegAlloc = MRI->isSSA();
  EnableHyperblock = !PreRegAlloc && TII->enableHyperblockIfConversion();

  bool BFChange = false;
  if (!PreRegAlloc) {
    // Tail merge tend to expose more if-conversion opportunities.
    BranchFolder BF(true, false, MBFIWrap, *MBPI, PSI);
    BFChange = BF.OptimizeFunction(MF, TII, ST.getRegisterInfo());
  }

  LLVM_DEBUG(dbgs() << "\nIfcvt: function (" << ++FnNum << ") \'"
                    << MF.getName() << "\'");

  if (FnNum < Opts.ifcvt_fn_start ||
      (Opts.ifcvt_fn_stop != -1 && FnNum > Opts.ifcvt_fn_stop)) {
    LLVM_DEBUG(dbgs() << " skipped\n");
    return false;
  }
  LLVM_DEBUG(dbgs() << "\n");

  // In hyperblock mode, fold consecutive same-target guard branches into
  // parallel `.or.andcm` compares before if-conversion so compound `||`/`&&`
  // conditions expose clean dual-complement diamonds and triangles.
  if (EnableHyperblock)
    BFChange |= foldParallelOrAndCmDiamonds(MF);

  MF.RenumberBlocks();
  BBAnalysis.resize(MF.getNumBlockIDs());

  std::vector<std::unique_ptr<IfcvtToken>> Tokens;
  MadeChange = false;
  unsigned NumIfCvts = NumSimple + NumSimpleFalse + NumTriangle +
    NumTriangleRev + NumTriangleFalse + NumTriangleFRev + NumDiamonds;
  while (Opts.ifcvt_limit == -1 || (int)NumIfCvts < Opts.ifcvt_limit) {
    // Do an initial analysis for each basic block and find all the potential
    // candidates to perform if-conversion.
    bool Change = false;
    AnalyzeBlocks(MF, Tokens);
    while (!Tokens.empty()) {
      std::unique_ptr<IfcvtToken> Token = std::move(Tokens.back());
      Tokens.pop_back();
      BBInfo &BBI = Token->BBI;
      IfcvtKind Kind = Token->Kind;
      unsigned NumDups = Token->NumDups;
      unsigned NumDups2 = Token->NumDups2;

      // If the block has been evicted out of the queue or it has already been
      // marked dead (due to it being predicated), then skip it.
      if (BBI.IsDone)
        BBI.IsEnqueued = false;
      if (!BBI.IsEnqueued)
        continue;

      BBI.IsEnqueued = false;

      bool RetVal = false;
      switch (Kind) {
      default: llvm_unreachable("Unexpected!");
      case ICSimple:
      case ICSimpleFalse: {
        bool isFalse = Kind == ICSimpleFalse;
        if ((isFalse && !Opts.ifcvt_simple_false) ||
            (!isFalse && !Opts.ifcvt_simple))
          break;
        LLVM_DEBUG(dbgs() << "Ifcvt (Simple"
                          << (Kind == ICSimpleFalse ? " false" : "")
                          << "): " << printMBBReference(*BBI.BB) << " ("
                          << ((Kind == ICSimpleFalse) ? BBI.FalseBB->getNumber()
                                                      : BBI.TrueBB->getNumber())
                          << ") ");
        RetVal = IfConvertSimple(BBI, Kind);
        LLVM_DEBUG(dbgs() << (RetVal ? "succeeded!" : "failed!") << "\n");
        if (RetVal) {
          if (isFalse) ++NumSimpleFalse;
          else         ++NumSimple;
        }
       break;
      }
      case ICTriangle:
      case ICTriangleRev:
      case ICTriangleFalse:
      case ICTriangleFRev: {
        bool isFalse = Kind == ICTriangleFalse;
        bool isRev   = (Kind == ICTriangleRev || Kind == ICTriangleFRev);
        if (!Opts.ifcvt_triangle && !isFalse && !isRev)
          break;
        if (!Opts.ifcvt_triangle_rev && !isFalse && isRev)
          break;
        if (!Opts.ifcvt_triangle_false && isFalse && !isRev)
          break;
        LLVM_DEBUG(dbgs() << "Ifcvt (Triangle");
        if (isFalse)
          LLVM_DEBUG(dbgs() << " false");
        if (isRev)
          LLVM_DEBUG(dbgs() << " rev");
        LLVM_DEBUG(dbgs() << "): " << printMBBReference(*BBI.BB)
                          << " (T:" << BBI.TrueBB->getNumber()
                          << ",F:" << BBI.FalseBB->getNumber() << ") ");
        RetVal = IfConvertTriangle(BBI, Kind);
        LLVM_DEBUG(dbgs() << (RetVal ? "succeeded!" : "failed!") << "\n");
        if (RetVal) {
          if (isFalse)
            ++NumTriangleFalse;
          else if (isRev)
            ++NumTriangleRev;
          else
            ++NumTriangle;
        }
        break;
      }
      case ICDiamond:
        if (!Opts.ifcvt_diamond)
          break;
        LLVM_DEBUG(dbgs() << "Ifcvt (Diamond): " << printMBBReference(*BBI.BB)
                          << " (T:" << BBI.TrueBB->getNumber()
                          << ",F:" << BBI.FalseBB->getNumber() << ") ");
        RetVal = IfConvertDiamond(BBI, Kind, NumDups, NumDups2,
                                  Token->TClobbersPred,
                                  Token->FClobbersPred);
        LLVM_DEBUG(dbgs() << (RetVal ? "succeeded!" : "failed!") << "\n");
        if (RetVal) ++NumDiamonds;
        break;
      case ICDiamondColdExit:
        if (!Opts.ifcvt_diamond)
          break;
        LLVM_DEBUG(dbgs() << "Ifcvt (Diamond Cold Exit): "
                          << printMBBReference(*BBI.BB)
                          << " (T:" << BBI.TrueBB->getNumber()
                          << ",F:" << BBI.FalseBB->getNumber() << ") ");
        RetVal = IfConvertDiamondColdExit(BBI);
        LLVM_DEBUG(dbgs() << (RetVal ? "succeeded!" : "failed!") << "\n");
        if (RetVal)
          ++NumDiamondColdExits;
        break;
      case ICForkedDiamond:
        if (!Opts.ifcvt_forked_diamond)
          break;
        LLVM_DEBUG(dbgs() << "Ifcvt (Forked Diamond): "
                          << printMBBReference(*BBI.BB)
                          << " (T:" << BBI.TrueBB->getNumber()
                          << ",F:" << BBI.FalseBB->getNumber() << ") ");
        RetVal = IfConvertForkedDiamond(BBI, Kind, NumDups, NumDups2,
                                      Token->TClobbersPred,
                                      Token->FClobbersPred);
        LLVM_DEBUG(dbgs() << (RetVal ? "succeeded!" : "failed!") << "\n");
        if (RetVal) ++NumForkedDiamonds;
        break;
      }

      if (RetVal && MRI->tracksLiveness())
        recomputeLivenessFlags(*BBI.BB);

      Change |= RetVal;

      NumIfCvts = NumSimple + NumSimpleFalse + NumTriangle + NumTriangleRev +
        NumTriangleFalse + NumTriangleFRev + NumDiamonds;
      if (Opts.ifcvt_limit != -1 && (int)NumIfCvts >= Opts.ifcvt_limit)
        break;
    }

    if (!Change)
      break;
    MadeChange |= Change;
  }

  Tokens.clear();
  BBAnalysis.clear();

  if (MadeChange && Opts.ifcvt_branch_fold) {
    BranchFolder BF(false, false, MBFIWrap, *MBPI, PSI);
    BF.OptimizeFunction(MF, TII, MF.getSubtarget().getRegisterInfo());
  }

  if (EnableHyperblock) {
    MadeChange |= foldParallelOrAndCmDiamonds(MF);
    MadeChange |= collapseMultiWayCascades(MF);
  }

  MBFI = nullptr;
  MadeChange |= BFChange;
  return MadeChange;
}

/// BB has a fallthrough. Find its 'false' successor given its 'true' successor.
static MachineBasicBlock *findFalseBlock(MachineBasicBlock *BB,
                                         MachineBasicBlock *TrueBB) {
  for (MachineBasicBlock *SuccBB : BB->successors()) {
    if (SuccBB != TrueBB)
      return SuccBB;
  }
  return nullptr;
}

/// Reverse the condition of the end of the block branch. Swap block's 'true'
/// and 'false' successors.
bool IfConverterImpl::reverseBranchCondition(BBInfo &BBI) const {
  DebugLoc dl;  // FIXME: this is nowhere
  if (!TII->reverseBranchCondition(BBI.BrCond)) {
    TII->removeBranch(*BBI.BB);
    TII->insertBranch(*BBI.BB, BBI.FalseBB, BBI.TrueBB, BBI.BrCond, dl);
    std::swap(BBI.TrueBB, BBI.FalseBB);
    return true;
  }
  return false;
}

/// Returns the next block in the function blocks ordering. If it is the end,
/// returns NULL.
static inline MachineBasicBlock *getNextBlock(MachineBasicBlock &MBB) {
  MachineFunction::iterator I = MBB.getIterator();
  MachineFunction::iterator E = MBB.getParent()->end();
  if (++I == E)
    return nullptr;
  return &*I;
}

/// Returns true if the 'true' block (along with its predecessor) forms a valid
/// simple shape for ifcvt. It also returns the number of instructions that the
/// ifcvt would need to duplicate if performed in Dups.
bool IfConverterImpl::ValidSimple(BBInfo &TrueBBI, unsigned &Dups,
                                  BranchProbability Prediction) const {
  Dups = 0;
  if (TrueBBI.IsBeingAnalyzed || TrueBBI.IsDone)
    return false;

  if (TrueBBI.IsBrAnalyzable)
    return false;

  if (TrueBBI.BB->pred_size() > 1) {
    if (TrueBBI.CannotBeCopied ||
        !TII->isProfitableToDupForIfCvt(*TrueBBI.BB, TrueBBI.NonPredSize,
                                        Prediction))
      return false;
    Dups = TrueBBI.NonPredSize;
  }

  return true;
}

/// Returns true if the 'true' and 'false' blocks (along with their common
/// predecessor) forms a valid triangle shape for ifcvt. If 'FalseBranch' is
/// true, it checks if 'true' block's false branch branches to the 'false' block
/// rather than the other way around. It also returns the number of instructions
/// that the ifcvt would need to duplicate if performed in 'Dups'.
bool IfConverterImpl::ValidTriangle(BBInfo &TrueBBI, BBInfo &FalseBBI,
                                    bool FalseBranch, unsigned &Dups,
                                    BranchProbability Prediction) const {
  Dups = 0;
  if (TrueBBI.BB == FalseBBI.BB)
    return false;

  if (TrueBBI.IsBeingAnalyzed || TrueBBI.IsDone)
    return false;

  if (TrueBBI.BB->pred_size() > 1) {
    if (TrueBBI.CannotBeCopied)
      return false;

    unsigned Size = TrueBBI.NonPredSize;
    if (TrueBBI.IsBrAnalyzable) {
      if (TrueBBI.TrueBB && TrueBBI.BrCond.empty())
        // Ends with an unconditional branch. It will be removed.
        --Size;
      else {
        MachineBasicBlock *FExit = FalseBranch
          ? TrueBBI.TrueBB : TrueBBI.FalseBB;
        if (FExit)
          // Require a conditional branch
          ++Size;
      }
    }
    if (!TII->isProfitableToDupForIfCvt(*TrueBBI.BB, Size, Prediction))
      return false;
    Dups = Size;
  }

  MachineBasicBlock *TExit = FalseBranch ? TrueBBI.FalseBB : TrueBBI.TrueBB;
  if (!TExit && blockAlwaysFallThrough(TrueBBI)) {
    MachineFunction::iterator I = TrueBBI.BB->getIterator();
    if (++I == TrueBBI.BB->getParent()->end())
      return false;
    TExit = &*I;
  }
  return TExit && TExit == FalseBBI.BB;
}

/// Count duplicated instructions and move the iterators to show where they
/// are.
/// @param TIB True Iterator Begin
/// @param FIB False Iterator Begin
/// These two iterators initially point to the first instruction of the two
/// blocks, and finally point to the first non-shared instruction.
/// @param TIE True Iterator End
/// @param FIE False Iterator End
/// These two iterators initially point to End() for the two blocks() and
/// finally point to the first shared instruction in the tail.
/// Upon return [TIB, TIE), and [FIB, FIE) mark the un-duplicated portions of
/// two blocks.
/// @param Dups1 count of duplicated instructions at the beginning of the 2
/// blocks.
/// @param Dups2 count of duplicated instructions at the end of the 2 blocks.
/// @param SkipUnconditionalBranches if true, Don't make sure that
/// unconditional branches at the end of the blocks are the same. True is
/// passed when the blocks are analyzable to allow for fallthrough to be
/// handled.
/// @return false if the shared portion prevents if conversion.
bool IfConverterImpl::CountDuplicatedInstructions(
    MachineBasicBlock::iterator &TIB, MachineBasicBlock::iterator &FIB,
    MachineBasicBlock::iterator &TIE, MachineBasicBlock::iterator &FIE,
    unsigned &Dups1, unsigned &Dups2, MachineBasicBlock &TBB,
    MachineBasicBlock &FBB, bool SkipUnconditionalBranches) const {
  while (TIB != TIE && FIB != FIE) {
    // Skip dbg_value instructions. These do not count.
    TIB = skipDebugInstructionsForward(TIB, TIE, false);
    FIB = skipDebugInstructionsForward(FIB, FIE, false);
    if (TIB == TIE || FIB == FIE)
      break;
    if (!TIB->isIdenticalTo(*FIB))
      break;
    // A pred-clobbering instruction in the shared portion prevents
    // if-conversion.
    std::vector<MachineOperand> PredDefs;
    if (TII->ClobbersPredicate(*TIB, PredDefs, false))
      return false;
    // If we get all the way to the branch instructions, don't count them.
    if (!TIB->isBranch())
      ++Dups1;
    ++TIB;
    ++FIB;
  }

  // Check for already containing all of the block.
  if (TIB == TIE || FIB == FIE)
    return true;
  // Now, in preparation for counting duplicate instructions at the ends of the
  // blocks, switch to reverse_iterators. Note that getReverse() returns an
  // iterator that points to the same instruction, unlike std::reverse_iterator.
  // We have to do our own shifting so that we get the same range.
  MachineBasicBlock::reverse_iterator RTIE = std::next(TIE.getReverse());
  MachineBasicBlock::reverse_iterator RFIE = std::next(FIE.getReverse());
  const MachineBasicBlock::reverse_iterator RTIB = std::next(TIB.getReverse());
  const MachineBasicBlock::reverse_iterator RFIB = std::next(FIB.getReverse());

  if (!TBB.succ_empty() || !FBB.succ_empty()) {
    if (SkipUnconditionalBranches) {
      while (RTIE != RTIB && RTIE->isUnconditionalBranch())
        ++RTIE;
      while (RFIE != RFIB && RFIE->isUnconditionalBranch())
        ++RFIE;
    }
  }

  // Count duplicate instructions at the ends of the blocks.
  while (RTIE != RTIB && RFIE != RFIB) {
    // Skip dbg_value instructions. These do not count.
    // Note that these are reverse iterators going forward.
    RTIE = skipDebugInstructionsForward(RTIE, RTIB, false);
    RFIE = skipDebugInstructionsForward(RFIE, RFIB, false);
    if (RTIE == RTIB || RFIE == RFIB)
      break;
    if (!RTIE->isIdenticalTo(*RFIE))
      break;
    // We have to verify that any branch instructions are the same, and then we
    // don't count them toward the # of duplicate instructions.
    if (!RTIE->isBranch())
      ++Dups2;
    ++RTIE;
    ++RFIE;
  }
  TIE = std::next(RTIE.getReverse());
  FIE = std::next(RFIE.getReverse());
  return true;
}

/// RescanInstructions - Run ScanInstructions on a pair of blocks.
/// @param TIB - True Iterator Begin, points to first non-shared instruction
/// @param FIB - False Iterator Begin, points to first non-shared instruction
/// @param TIE - True Iterator End, points past last non-shared instruction
/// @param FIE - False Iterator End, points past last non-shared instruction
/// @param TrueBBI  - BBInfo to update for the true block.
/// @param FalseBBI - BBInfo to update for the false block.
/// @returns - false if either block cannot be predicated or if both blocks end
///   with a predicate-clobbering instruction.
bool IfConverterImpl::RescanInstructions(
    MachineBasicBlock::iterator &TIB, MachineBasicBlock::iterator &FIB,
    MachineBasicBlock::iterator &TIE, MachineBasicBlock::iterator &FIE,
    BBInfo &TrueBBI, BBInfo &FalseBBI, ArrayRef<MachineOperand> TrueCond,
    ArrayRef<MachineOperand> FalseCond) const {
  bool BranchUnpredicable = true;
  TrueBBI.IsUnpredicable = FalseBBI.IsUnpredicable = false;
  ScanInstructions(TrueBBI, TIB, TIE, BranchUnpredicable);
  if (TrueBBI.IsUnpredicable)
    return false;
  ScanInstructions(FalseBBI, FIB, FIE, BranchUnpredicable);
  if (FalseBBI.IsUnpredicable)
    return false;
  if (TrueBBI.ClobbersPred && FalseBBI.ClobbersPred) {
    if (!EnableHyperblock || TrueCond.empty() || FalseCond.empty())
      return false;
    // Allow both arms to contain predicate-clobbering instructions (such as
    // dual predicated calls or nested .unc compares) iff at least one
    // sequential ordering preserves the second arm's qualifying predicate.
    const MachineFunction &MF = *TrueBBI.BB->getParent();
    MCRegister TPred = extractCondPredReg(TrueCond);
    MCRegister FPred = extractCondPredReg(FalseCond);
    if (!TPred || !FPred)
      return false;
    bool TrueFirstOK = !doesBlockClobberPredReg(TrueBBI, FPred, MF,
                                                /*IgnoreInternalUnc=*/true);
    bool FalseFirstOK = !doesBlockClobberPredReg(FalseBBI, TPred, MF,
                                                 /*IgnoreInternalUnc=*/true);
    if (!TrueFirstOK && !FalseFirstOK)
      return false;
  }
  return true;
}

#ifndef NDEBUG
static void verifySameBranchInstructions(
    MachineBasicBlock *MBB1,
    MachineBasicBlock *MBB2) {
  const MachineBasicBlock::reverse_iterator B1 = MBB1->rend();
  const MachineBasicBlock::reverse_iterator B2 = MBB2->rend();
  MachineBasicBlock::reverse_iterator E1 = MBB1->rbegin();
  MachineBasicBlock::reverse_iterator E2 = MBB2->rbegin();
  while (E1 != B1 && E2 != B2) {
    skipDebugInstructionsForward(E1, B1, false);
    skipDebugInstructionsForward(E2, B2, false);
    if (E1 == B1 && E2 == B2)
      break;

    if (E1 == B1) {
      assert(!E2->isBranch() && "Branch mis-match, one block is empty.");
      break;
    }
    if (E2 == B2) {
      assert(!E1->isBranch() && "Branch mis-match, one block is empty.");
      break;
    }

    if (E1->isBranch() || E2->isBranch())
      assert(E1->isIdenticalTo(*E2) &&
             "Branch mis-match, branch instructions don't match.");
    else
      break;
    ++E1;
    ++E2;
  }
}
#endif

/// ValidForkedDiamond - Returns true if the 'true' and 'false' blocks (along
/// with their common predecessor) form a diamond if a common tail block is
/// extracted.
/// While not strictly a diamond, this pattern would form a diamond if
/// tail-merging had merged the shared tails.
///           EBB
///         _/   \_
///         |     |
///        TBB   FBB
///        /  \ /   \
///  FalseBB TrueBB FalseBB
/// Currently only handles analyzable branches.
/// Specifically excludes actual diamonds to avoid overlap.
bool IfConverterImpl::ValidForkedDiamond(BBInfo &TrueBBI, BBInfo &FalseBBI,
                                         unsigned &Dups1, unsigned &Dups2,
                                         BBInfo &TrueBBICalc,
                                         BBInfo &FalseBBICalc) const {
  Dups1 = Dups2 = 0;
  if (TrueBBI.IsBeingAnalyzed || TrueBBI.IsDone ||
      FalseBBI.IsBeingAnalyzed || FalseBBI.IsDone)
    return false;

  if (!TrueBBI.IsBrAnalyzable || !FalseBBI.IsBrAnalyzable)
    return false;
  // Don't IfConvert blocks that can't be folded into their predecessor.
  if  (TrueBBI.BB->pred_size() > 1 || FalseBBI.BB->pred_size() > 1)
    return false;

  // This function is specifically looking for conditional tails, as
  // unconditional tails are already handled by the standard diamond case.
  if (TrueBBI.BrCond.size() == 0 ||
      FalseBBI.BrCond.size() == 0)
    return false;

  MachineBasicBlock *TT = TrueBBI.TrueBB;
  MachineBasicBlock *TF = TrueBBI.FalseBB;
  MachineBasicBlock *FT = FalseBBI.TrueBB;
  MachineBasicBlock *FF = FalseBBI.FalseBB;

  if (!TT)
    TT = getNextBlock(*TrueBBI.BB);
  if (!TF)
    TF = getNextBlock(*TrueBBI.BB);
  if (!FT)
    FT = getNextBlock(*FalseBBI.BB);
  if (!FF)
    FF = getNextBlock(*FalseBBI.BB);

  if (!TT || !TF)
    return false;

  // Check successors. If they don't match, bail.
  if (!((TT == FT && TF == FF) || (TF == FT && TT == FF)))
    return false;

  bool FalseReversed = false;
  if (TF == FT && TT == FF) {
    // If the branches are opposing, but we can't reverse, don't do it.
    if (!FalseBBI.IsBrReversible)
      return false;
    FalseReversed = true;
    reverseBranchCondition(FalseBBI);
  }
  llvm::scope_exit UnReverseOnExit([&]() {
    if (FalseReversed)
      reverseBranchCondition(FalseBBI);
  });

  // Count duplicate instructions at the beginning of the true and false blocks.
  MachineBasicBlock::iterator TIB = TrueBBI.BB->begin();
  MachineBasicBlock::iterator FIB = FalseBBI.BB->begin();
  MachineBasicBlock::iterator TIE = TrueBBI.BB->end();
  MachineBasicBlock::iterator FIE = FalseBBI.BB->end();
  if(!CountDuplicatedInstructions(TIB, FIB, TIE, FIE, Dups1, Dups2,
                                  *TrueBBI.BB, *FalseBBI.BB,
                                  /* SkipUnconditionalBranches */ true))
    return false;

  TrueBBICalc.BB = TrueBBI.BB;
  FalseBBICalc.BB = FalseBBI.BB;
  TrueBBICalc.IsBrAnalyzable = TrueBBI.IsBrAnalyzable;
  FalseBBICalc.IsBrAnalyzable = FalseBBI.IsBrAnalyzable;
  if (!RescanInstructions(TIB, FIB, TIE, FIE, TrueBBICalc, FalseBBICalc))
    return false;

  // The size is used to decide whether to if-convert, and the shared portions
  // are subtracted off. When ScanInstructions bailed early on an unpredicable
  // common tail (e.g., identical returns in both diamond arms),
  // TrueBBI/FalseBBI.NonPredSize did not count the Dups2 tail instructions;
  // restore the full count from the rescanned un-duplicated range so
  // MeetIfcvtSizeLimit and hyperblock profitability do not underflow to 0.
  if (EnableHyperblock) {
    TrueBBICalc.NonPredSize += Dups1 + Dups2;
    FalseBBICalc.NonPredSize += Dups1 + Dups2;
  } else {
    TrueBBICalc.NonPredSize = TrueBBI.NonPredSize;
    FalseBBICalc.NonPredSize = FalseBBI.NonPredSize;
  }
  return true;
}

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

/// ValidDiamond - Returns true if the 'true' and 'false' blocks (along
/// with their common predecessor) forms a valid diamond shape for ifcvt.
bool IfConverterImpl::ValidDiamond(BBInfo &TrueBBI, BBInfo &FalseBBI,
                                   unsigned &Dups1, unsigned &Dups2,
                                   BBInfo &TrueBBICalc, BBInfo &FalseBBICalc,
                                   const BBInfo *HeaderBBI,
                                   ArrayRef<MachineOperand> TrueCond,
                                   ArrayRef<MachineOperand> FalseCond) const {
  Dups1 = Dups2 = 0;
  if (TrueBBI.IsBeingAnalyzed || TrueBBI.IsDone ||
      FalseBBI.IsBeingAnalyzed || FalseBBI.IsDone)
    return false;

  // If the True and False BBs are equal we're dealing with a degenerate case
  // that we don't treat as a diamond.
  if (TrueBBI.BB == FalseBBI.BB)
    return false;

  MachineBasicBlock *TT = TrueBBI.TrueBB;
  MachineBasicBlock *FT = FalseBBI.TrueBB;

  if (!TT && blockAlwaysFallThrough(TrueBBI))
    TT = getNextBlock(*TrueBBI.BB);
  if (!FT && blockAlwaysFallThrough(FalseBBI))
    FT = getNextBlock(*FalseBBI.BB);
  if (TT != FT)
    return false;
  if (!TT && (TrueBBI.IsBrAnalyzable || FalseBBI.IsBrAnalyzable))
    return false;

  bool HasMultiPredArm =
      TrueBBI.BB->pred_size() > 1 || FalseBBI.BB->pred_size() > 1;
  if (HasMultiPredArm) {
    if (!EnableHyperblock || !HeaderBBI || !TT)
      return false;
    BranchProbability TrueProb =
        MBPI->getEdgeProbability(HeaderBBI->BB, TrueBBI.BB);
    if (TrueBBI.BB->pred_size() > 1 &&
        !isDiamondArmDupProfitable(*HeaderBBI->BB, TrueBBI, TrueProb))
      return false;
    if (FalseBBI.BB->pred_size() > 1 &&
        !isDiamondArmDupProfitable(*HeaderBBI->BB, FalseBBI,
                                   TrueProb.getCompl()))
      return false;
  }

  // FIXME: Allow true block to have an early exit?
  if (TrueBBI.FalseBB || FalseBBI.FalseBB)
    return false;

  // Count duplicate instructions at the beginning and end of the true and
  // false blocks.
  // Skip unconditional branches only if we are considering an analyzable
  // diamond. Otherwise the branches must be the same.
  bool SkipUnconditionalBranches =
      TrueBBI.IsBrAnalyzable && FalseBBI.IsBrAnalyzable;
  MachineBasicBlock::iterator TIB = TrueBBI.BB->begin();
  MachineBasicBlock::iterator FIB = FalseBBI.BB->begin();
  MachineBasicBlock::iterator TIE = TrueBBI.BB->end();
  MachineBasicBlock::iterator FIE = FalseBBI.BB->end();
  if (!HasMultiPredArm) {
    if (!CountDuplicatedInstructions(TIB, FIB, TIE, FIE, Dups1, Dups2,
                                     *TrueBBI.BB, *FalseBBI.BB,
                                     SkipUnconditionalBranches))
      return false;
  } else {
    // When tail-duplicating a shared arm, keep the full arm body intact and
    // skip trailing unconditional branches only.
    while (TIE != TIB && std::prev(TIE)->isUnconditionalBranch())
      --TIE;
    while (FIE != FIB && std::prev(FIE)->isUnconditionalBranch())
      --FIE;
  }

  TrueBBICalc.BB = TrueBBI.BB;
  FalseBBICalc.BB = FalseBBI.BB;
  TrueBBICalc.IsBrAnalyzable = TrueBBI.IsBrAnalyzable;
  FalseBBICalc.IsBrAnalyzable = FalseBBI.IsBrAnalyzable;
  TrueBBICalc.HyperblockBBCount = TrueBBI.HyperblockBBCount;
  FalseBBICalc.HyperblockBBCount = FalseBBI.HyperblockBBCount;
  TrueBBICalc.HyperblockDepth = TrueBBI.HyperblockDepth;
  FalseBBICalc.HyperblockDepth = FalseBBI.HyperblockDepth;
  if (!RescanInstructions(TIB, FIB, TIE, FIE, TrueBBICalc, FalseBBICalc,
                          TrueCond, FalseCond))
    return false;
  if (EnableHyperblock && !TrueCond.empty() && !FalseCond.empty()) {
    if ((Dups1 > 0 || Dups2 > 0) &&
        (sharedRangeTouchesPreds(*TrueBBI.BB, TIB, TIE,
                                 TrueBBICalc.InternalUncPreds) ||
         sharedRangeTouchesPreds(*FalseBBI.BB, FIB, FIE,
                                 FalseBBICalc.InternalUncPreds)))
      return false;
    SmallVector<std::pair<MCRegister, MCRegister>, 4> TrueMap;
    if (!canPredicateArmWithCond(TrueBBICalc, TrueCond, FalseCond, FalseBBI.BB,
                                 TT, /*ExtraAvoid=*/{}, &TrueMap))
      return false;
    SmallVector<MCRegister, 4> FalseExtraAvoid;
    for (auto [OldP, NewP] : TrueMap)
      FalseExtraAvoid.push_back(NewP);
    if (!canPredicateArmWithCond(FalseBBICalc, FalseCond, TrueCond, TrueBBI.BB,
                                 TT, FalseExtraAvoid))
      return false;
  }
  // The size is used to decide whether to if-convert, and the shared portions
  // are subtracted off. When ScanInstructions bailed early on an unpredicable
  // common tail (e.g., identical returns in both diamond arms),
  // TrueBBI/FalseBBI.NonPredSize did not count the Dups2 tail instructions;
  // restore the full count from the rescanned un-duplicated range so
  // MeetIfcvtSizeLimit and hyperblock profitability do not underflow to 0.
  if (EnableHyperblock) {
    TrueBBICalc.NonPredSize += Dups1 + Dups2;
    FalseBBICalc.NonPredSize += Dups1 + Dups2;
  } else {
    TrueBBICalc.NonPredSize = TrueBBI.NonPredSize;
    FalseBBICalc.NonPredSize = FalseBBI.NonPredSize;
  }
  return true;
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

/// AnalyzeBranches - Look at the branches at the end of a block to determine if
/// the block is predicable.
void IfConverterImpl::AnalyzeBranches(BBInfo &BBI) {
  if (BBI.IsDone)
    return;

  BBI.TrueBB = BBI.FalseBB = nullptr;
  BBI.BrCond.clear();
  BBI.IsBrAnalyzable =
      !TII->analyzeBranch(*BBI.BB, BBI.TrueBB, BBI.FalseBB, BBI.BrCond);
  if (!BBI.IsBrAnalyzable) {
    BBI.TrueBB = nullptr;
    BBI.FalseBB = nullptr;
    BBI.BrCond.clear();
  }

  SmallVector<MachineOperand, 4> RevCond(BBI.BrCond.begin(), BBI.BrCond.end());
  BBI.IsBrReversible = (RevCond.size() == 0) ||
      !TII->reverseBranchCondition(RevCond);
  BBI.HasFallThrough = BBI.IsBrAnalyzable && BBI.FalseBB == nullptr;

  if (BBI.BrCond.size()) {
    // No false branch. This BB must end with a conditional branch and a
    // fallthrough.
    if (!BBI.FalseBB)
      BBI.FalseBB = findFalseBlock(BBI.BB, BBI.TrueBB);
    if (!BBI.FalseBB) {
      // Malformed bcc? True and false blocks are the same?
      BBI.IsUnpredicable = true;
    }
  }
}

/// ScanInstructions - Scan all the instructions in the block to determine if
/// the block is predicable. In most cases, that means all the instructions
/// in the block are isPredicable(). Also checks if the block contains any
/// instruction which can clobber a predicate (e.g. condition code register).
/// If so, the block is not predicable unless it's the last instruction.
void IfConverterImpl::ScanInstructions(BBInfo &BBI,
                                       MachineBasicBlock::iterator &Begin,
                                       MachineBasicBlock::iterator &End,
                                       bool BranchUnpredicable) const {
  if (BBI.IsDone || BBI.IsUnpredicable)
    return;

  bool AlreadyPredicated = !BBI.Predicate.empty();

  BBI.NonPredSize = 0;
  BBI.ExtraCost = 0;
  BBI.ExtraCost2 = 0;
  BBI.ClobbersPred = false;
  BBI.HasPredicableCall = false;
  BBI.HasPostCallOps = false;
  BBI.HasNestedPreds = false;
  BBI.ClobbersVolatilePreds = false;
  BBI.ClobbersAllPreds = false;
  BBI.ClobberedPredRegs.clear();
  BBI.InternalUncPreds.clear();
  BBI.NonUncClobberedPredRegs.clear();

  SmallSet<MCRegister, 8> DefinedUncPreds;
  bool SawCall = false;

  auto recordClobberedPreds = [&](MachineInstr &MI) {
    std::vector<MachineOperand> PredDefs;
    if (!TII->ClobbersPredicate(MI, PredDefs, true))
      return;
    BBI.ClobbersPred = true;
    if (!EnableHyperblock)
      return;
    if (TII->isPredicateBarrier(MI)) {
      BBI.ClobbersAllPreds = true;
      return;
    }
    for (const MachineOperand &MO : PredDefs) {
      if (MO.isRegMask()) {
        if (MI.isCall() && TII->isCallPredicable(MI))
          BBI.ClobbersVolatilePreds = true;
        else
          BBI.ClobbersAllPreds = true;
      } else if (MO.isReg() && MO.getReg().isPhysical()) {
        MCRegister R = MO.getReg().asMCReg();
        if (!llvm::is_contained(BBI.ClobberedPredRegs, R))
          BBI.ClobberedPredRegs.push_back(R);
        if (!llvm::is_contained(BBI.NonUncClobberedPredRegs, R))
          BBI.NonUncClobberedPredRegs.push_back(R);
      }
    }
  };

  for (MachineInstr &MI : make_range(Begin, End)) {
    if (MI.isDebugInstr())
      continue;

    if (MI.isNotDuplicable() || MI.isConvergent())
      BBI.CannotBeCopied = true;

    bool isPredicated = TII->isPredicated(MI);
    bool isCondBr = BBI.IsBrAnalyzable && MI.isConditionalBranch();

    if (BranchUnpredicable && MI.isBranch()) {
      BBI.IsUnpredicable = true;
      return;
    }

    // A conditional branch is not predicable, but it may be eliminated.
    if (isCondBr)
      continue;

    if (EnableHyperblock) {
      // Handle unconditional predicate-defining compares (`cmp*.unc`) inside
      // nested hyperblocks and cold-exit arms. Predicating an unpredicated
      // `cmp*.unc` on P_outer clears its outputs to 0 whenever P_outer == 0,
      // transitively guarding all downstream ops predicated on those outputs.
      if (MI.isCompare() && !MI.isPseudo() && TII->isUncondPredicateDef(MI) &&
          !MI.getFlag(MachineInstr::FrameSetup) &&
          !MI.getFlag(MachineInstr::FrameDestroy)) {
        bool ValidNestedUnc = false;
        if (!isPredicated) {
          ValidNestedUnc = true;
          if (SawCall)
            BBI.HasPostCallOps = true;
        } else {
          bool IsInv = false;
          Register Q = TII->extractPredicate(MI, IsInv);
          if (!IsInv && Q.isPhysical() && DefinedUncPreds.contains(Q.asMCReg())) {
            ValidNestedUnc = true;
            BBI.HasNestedPreds = true;
          }
        }
        if (!ValidNestedUnc) {
          BBI.IsUnpredicable = true;
          return;
        }
        TargetInstrInfo::PredicateDefInfo Info =
            TII->analyzeComparePredicate(MI);
        auto recordUncDest = [&](Register R) {
          if (R.isValid() && R.isPhysical()) {
            MCRegister PR = R.asMCReg();
            DefinedUncPreds.insert(PR);
            if (!llvm::is_contained(BBI.InternalUncPreds, PR))
              BBI.InternalUncPreds.push_back(PR);
            if (!llvm::is_contained(BBI.ClobberedPredRegs, PR))
              BBI.ClobberedPredRegs.push_back(PR);
          }
        };
        recordUncDest(Info.TruePred);
        recordUncDest(Info.FalsePred);
        BBI.ClobbersPred = true;
        BBI.NonPredSize++;
        unsigned NumCycles = SchedModel.computeInstrLatency(&MI, false);
        if (NumCycles > 1)
          BBI.ExtraCost += NumCycles - 1;
        BBI.ExtraCost2 += TII->getPredicationCost(MI);
        continue;
      }

      if (isPredicated) {
        bool IsInv = false;
        Register Q = TII->extractPredicate(MI, IsInv);
        if (!IsInv && Q.isPhysical() && DefinedUncPreds.contains(Q.asMCReg())) {
          BBI.HasNestedPreds = true;
          BBI.NonPredSize++;
          unsigned NumCycles = SchedModel.computeInstrLatency(&MI, false);
          if (NumCycles > 1)
            BBI.ExtraCost += NumCycles - 1;
          if (MI.isCall()) {
            BBI.HasPredicableCall = true;
            SawCall = true;
            BBI.ClobbersVolatilePreds = true;
            BBI.ClobbersPred = true;
          } else {
            recordClobberedPreds(MI);
          }
          continue;
        }
        if (!AlreadyPredicated || !TII->isPredicable(MI)) {
          BBI.IsUnpredicable = true;
          return;
        }
        recordClobberedPreds(MI);
        continue;
      }

      if (!isPredicated) {
        if (SawCall && !MI.isBranch())
          BBI.HasPostCallOps = true;
        if (BBI.ClobbersAllPreds) {
          BBI.IsUnpredicable = true;
          return;
        }
        if (MI.isCall()) {
          if (!TII->isCallPredicable(MI)) {
            BBI.IsUnpredicable = true;
            return;
          }
          BBI.HasPredicableCall = true;
          SawCall = true;
        }
        if (!TII->isPredicable(MI)) {
          BBI.IsUnpredicable = true;
          return;
        }
        BBI.NonPredSize++;
        unsigned ExtraPredCost = TII->getPredicationCost(MI);
        unsigned NumCycles = SchedModel.computeInstrLatency(&MI, false);
        if (NumCycles > 1)
          BBI.ExtraCost += NumCycles - 1;
        BBI.ExtraCost2 += ExtraPredCost;
        recordClobberedPreds(MI);
        continue;
      }
    }

    if (!isPredicated) {
      BBI.NonPredSize++;
      unsigned ExtraPredCost = TII->getPredicationCost(MI);
      unsigned NumCycles = SchedModel.computeInstrLatency(&MI, false);
      if (NumCycles > 1)
        BBI.ExtraCost += NumCycles-1;
      BBI.ExtraCost2 += ExtraPredCost;
    } else if (!AlreadyPredicated) {
      // FIXME: This instruction is already predicated before the
      // if-conversion pass. It's probably something like a conditional move.
      // Mark this block unpredicable for now.
      BBI.IsUnpredicable = true;
      return;
    }

    if (BBI.ClobbersPred && !isPredicated) {
      // Predicate modification instruction should end the block (except for
      // already predicated instructions and end of block branches).
      // Predicate may have been modified, the subsequent (currently)
      // unpredicated instructions cannot be correctly predicated.
      BBI.IsUnpredicable = true;
      return;
    }

    // FIXME: Make use of PredDefs? e.g. ADDC, SUBC sets predicates but are
    // still potentially predicable.
    recordClobberedPreds(MI);

    if (!TII->isPredicable(MI)) {
      BBI.IsUnpredicable = true;
      return;
    }
  }
}

/// Determine if the block is a suitable candidate to be predicated by the
/// specified predicate.
/// @param BBI BBInfo for the block to check
/// @param Pred Predicate array for the branch that leads to BBI
/// @param isTriangle true if the Analysis is for a triangle
/// @param RevBranch true if Reverse(Pred) leads to BBI (e.g. BBI is the false
///        case
/// @param hasCommonTail true if BBI shares a tail with a sibling block that
///        contains any instruction that would make the block unpredicable.
bool IfConverterImpl::FeasibilityAnalysis(BBInfo &BBI,
                                          SmallVectorImpl<MachineOperand> &Pred,
                                          bool isTriangle, bool RevBranch,
                                          bool hasCommonTail) {
  if (!Pred.empty() && !TII->canPredicateBranchCond(Pred))
    return false;

  // If the block is dead or unpredicable, then it cannot be predicated.
  // Two blocks may share a common unpredicable tail, but this doesn't prevent
  // them from being if-converted. The non-shared portion is assumed to have
  // been checked
  if (BBI.IsDone || (BBI.IsUnpredicable && !hasCommonTail))
    return false;

  // If it is already predicated but we couldn't analyze its terminator, the
  // latter might fallthrough, but we can't determine where to.
  // Conservatively avoid if-converting again.
  if (BBI.Predicate.size() && !BBI.IsBrAnalyzable)
    return false;

  // If it is already predicated, check if the new predicate subsumes
  // its predicate. In hyperblock mode, a nested hyperblock whose internal
  // predicated ops are all derived from internal `.unc` compares (verified by
  // ScanInstructions + canPredicateArmWithCond) does not require subsumption.
  if (BBI.Predicate.size() && !TII->SubsumesPredicate(Pred, BBI.Predicate)) {
    if (!EnableHyperblock || !BBI.HasNestedPreds)
      return false;
  }

  if (EnableHyperblock && !hasCommonTail &&
      !canPredicateArmWithCond(BBI, Pred, /*SiblingCond=*/{},
                               /*SiblingBB=*/nullptr, /*JoinBB=*/nullptr))
    return false;

  if (!hasCommonTail && BBI.BrCond.size()) {
    if (!isTriangle)
      return false;

    // Test predicate subsumption.
    SmallVector<MachineOperand, 4> RevPred(Pred.begin(), Pred.end());
    SmallVector<MachineOperand, 4> Cond(BBI.BrCond.begin(), BBI.BrCond.end());
    if (RevBranch) {
      if (TII->reverseBranchCondition(Cond))
        return false;
    }
    if (TII->reverseBranchCondition(RevPred) ||
        !TII->SubsumesPredicate(Cond, RevPred))
      return false;
  }

  return true;
}

/// Analyze the structure of the sub-CFG starting from the specified block.
/// Record its successors and whether it looks like an if-conversion candidate.
void IfConverterImpl::AnalyzeBlock(
    MachineBasicBlock &MBB, std::vector<std::unique_ptr<IfcvtToken>> &Tokens) {
  struct BBState {
    BBState(MachineBasicBlock &MBB) : MBB(&MBB) {}
    MachineBasicBlock *MBB;

    /// This flag is true if MBB's successors have been analyzed.
    bool SuccsAnalyzed = false;
  };

  // Push MBB to the stack.
  SmallVector<BBState, 16> BBStack(1, MBB);

  while (!BBStack.empty()) {
    BBState &State = BBStack.back();
    MachineBasicBlock *BB = State.MBB;
    BBInfo &BBI = BBAnalysis[BB->getNumber()];

    if (!State.SuccsAnalyzed) {
      if (BBI.IsAnalyzed || BBI.IsBeingAnalyzed) {
        BBStack.pop_back();
        continue;
      }

      BBI.BB = BB;
      BBI.IsBeingAnalyzed = true;

      AnalyzeBranches(BBI);
      MachineBasicBlock::iterator Begin = BBI.BB->begin();
      MachineBasicBlock::iterator End = BBI.BB->end();
      ScanInstructions(BBI, Begin, End);

      // Unanalyzable or ends with fallthrough or unconditional branch, or if is
      // not considered for ifcvt anymore.
      if (!BBI.IsBrAnalyzable || BBI.BrCond.empty() || BBI.IsDone ||
          !TII->canPredicateBranchCond(BBI.BrCond)) {
        BBI.IsBeingAnalyzed = false;
        BBI.IsAnalyzed = true;
        BBStack.pop_back();
        continue;
      }

      // Do not ifcvt if either path is a back edge to the entry block.
      if (BBI.TrueBB == BB || BBI.FalseBB == BB) {
        BBI.IsBeingAnalyzed = false;
        BBI.IsAnalyzed = true;
        BBStack.pop_back();
        continue;
      }

      // Do not ifcvt if true and false fallthrough blocks are the same.
      if (!BBI.FalseBB) {
        BBI.IsBeingAnalyzed = false;
        BBI.IsAnalyzed = true;
        BBStack.pop_back();
        continue;
      }

      // Push the False and True blocks to the stack.
      State.SuccsAnalyzed = true;
      BBStack.push_back(*BBI.FalseBB);
      BBStack.push_back(*BBI.TrueBB);
      continue;
    }

    BBInfo &TrueBBI = BBAnalysis[BBI.TrueBB->getNumber()];
    BBInfo &FalseBBI = BBAnalysis[BBI.FalseBB->getNumber()];

    if (TrueBBI.IsDone && FalseBBI.IsDone) {
      BBI.IsBeingAnalyzed = false;
      BBI.IsAnalyzed = true;
      BBStack.pop_back();
      continue;
    }

    SmallVector<MachineOperand, 4>
        RevCond(BBI.BrCond.begin(), BBI.BrCond.end());
    bool CanRevCond = !TII->reverseBranchCondition(RevCond);

    unsigned Dups = 0;
    unsigned Dups2 = 0;
    bool TNeedSub = !TrueBBI.Predicate.empty();
    bool FNeedSub = !FalseBBI.Predicate.empty();
    bool Enqueued = false;

    BranchProbability Prediction = MBPI->getEdgeProbability(BB, TrueBBI.BB);

    if (CanRevCond) {
      BBInfo TrueBBICalc, FalseBBICalc;
      auto feasibleDiamond = [&](bool Forked) {
        bool MeetsSize = MeetIfcvtSizeLimit(TrueBBICalc, FalseBBICalc, *BB,
                                            Dups + Dups2, Prediction, Forked);
        if (EnableHyperblock && !MeetsSize && !Forked) {
          // Allow issue-width-aware hyperblock profitability to approve
          // dual-call or wide-EPIC diamonds that exceed the scalar cycle cap.
          unsigned TailDupOps = 0;
          if (TrueBBI.BB->pred_size() > 1)
            TailDupOps += TrueBBI.NonPredSize;
          if (FalseBBI.BB->pred_size() > 1)
            TailDupOps += FalseBBI.NonPredSize;
          MeetsSize = isHyperblockDiamondProfitable(
              BBI, TrueBBICalc, FalseBBICalc, Dups + Dups2, TailDupOps,
              Prediction, /*HasColdExit=*/false);
        } else if (EnableHyperblock && MeetsSize && !Forked) {
          unsigned TailDupOps = 0;
          if (TrueBBI.BB->pred_size() > 1)
            TailDupOps += TrueBBI.NonPredSize;
          if (FalseBBI.BB->pred_size() > 1)
            TailDupOps += FalseBBI.NonPredSize;
          MeetsSize = isHyperblockDiamondProfitable(
              BBI, TrueBBICalc, FalseBBICalc, Dups + Dups2, TailDupOps,
              Prediction, /*HasColdExit=*/false);
        }
        bool TrueFeasible = FeasibilityAnalysis(TrueBBI, BBI.BrCond,
                                                /* IsTriangle */ false, /* RevCond */ false,
                                                /* hasCommonTail */ true);
        bool FalseFeasible = FeasibilityAnalysis(FalseBBI, RevCond,
                                                 /* IsTriangle */ false, /* RevCond */ false,
                                                 /* hasCommonTail */ true);
        return MeetsSize && TrueFeasible && FalseFeasible;
      };

      if (ValidDiamond(TrueBBI, FalseBBI, Dups, Dups2,
                       TrueBBICalc, FalseBBICalc, &BBI, BBI.BrCond, RevCond)) {
        if (feasibleDiamond(false)) {
          // Diamond:
          //   EBB
          //   / \_
          //  |   |
          // TBB FBB
          //   \ /
          //  TailBB
          // Note TailBB can be empty.
          Tokens.push_back(std::make_unique<IfcvtToken>(
              BBI, ICDiamond, TNeedSub | FNeedSub, Dups, Dups2,
              (bool) TrueBBICalc.ClobbersPred, (bool) FalseBBICalc.ClobbersPred));
          Enqueued = true;
        }
      } else if (ValidForkedDiamond(TrueBBI, FalseBBI, Dups, Dups2,
                                    TrueBBICalc, FalseBBICalc)) {
        if (feasibleDiamond(true)) {
          // ForkedDiamond:
          // if TBB and FBB have a common tail that includes their conditional
          // branch instructions, then we can If Convert this pattern.
          //          EBB
          //         _/ \_
          //         |   |
          //        TBB  FBB
          //        / \ /   \
          //  FalseBB TrueBB FalseBB
          //
          Tokens.push_back(std::make_unique<IfcvtToken>(
              BBI, ICForkedDiamond, TNeedSub | FNeedSub, Dups, Dups2,
              (bool) TrueBBICalc.ClobbersPred, (bool) FalseBBICalc.ClobbersPred));
          Enqueued = true;
        }
      } else if (EnableHyperblock) {
        bool ExitOnTrue = false;
        MachineBasicBlock *ColdTailBB = nullptr;
        MachineBasicBlock *ColdExitBB = nullptr;
        if (ValidDiamondColdExit(BBI, TrueBBI, FalseBBI, BBI.BrCond, RevCond,
                                 ExitOnTrue, ColdTailBB, ColdExitBB)) {
          Tokens.push_back(std::make_unique<IfcvtToken>(
              BBI, ICDiamondColdExit, TNeedSub | FNeedSub, 0, 0,
              (bool)TrueBBI.ClobbersPred, (bool)FalseBBI.ClobbersPred));
          Enqueued = true;
        }
      }
    }

    auto hyperblockTriangleOK = [&](const BBInfo &ArmBBI,
                                    const BBInfo &JoinBBI,
                                    ArrayRef<MachineOperand> Cond,
                                    unsigned DupCount,
                                    BranchProbability Prob) {
      if (!EnableHyperblock)
        return true;
      if (ArmBBI.HasNestedPreds && ArmBBI.FalseBB)
        return false;
      return isHyperblockTriangleProfitable(BBI, ArmBBI, DupCount, Prob) &&
             canPredicateArmWithCond(ArmBBI, Cond, /*SiblingCond=*/{},
                                     /*SiblingBB=*/nullptr, JoinBBI.BB);
    };

    if (ValidTriangle(TrueBBI, FalseBBI, false, Dups, Prediction) &&
        MeetIfcvtSizeLimit(*TrueBBI.BB, TrueBBI.NonPredSize + TrueBBI.ExtraCost,
                           TrueBBI.ExtraCost2, Prediction) &&
        FeasibilityAnalysis(TrueBBI, BBI.BrCond, true) &&
        hyperblockTriangleOK(TrueBBI, FalseBBI, BBI.BrCond, Dups, Prediction)) {
      // Triangle:
      //   EBB
      //   | \_
      //   |  |
      //   | TBB
      //   |  /
      //   FBB
      Tokens.push_back(
          std::make_unique<IfcvtToken>(BBI, ICTriangle, TNeedSub, Dups));
      Enqueued = true;
    }

    if (ValidTriangle(TrueBBI, FalseBBI, true, Dups, Prediction) &&
        MeetIfcvtSizeLimit(*TrueBBI.BB, TrueBBI.NonPredSize + TrueBBI.ExtraCost,
                           TrueBBI.ExtraCost2, Prediction) &&
        FeasibilityAnalysis(TrueBBI, BBI.BrCond, true, true) &&
        hyperblockTriangleOK(TrueBBI, FalseBBI, BBI.BrCond, Dups, Prediction)) {
      Tokens.push_back(
          std::make_unique<IfcvtToken>(BBI, ICTriangleRev, TNeedSub, Dups));
      Enqueued = true;
    }

    if (ValidSimple(TrueBBI, Dups, Prediction) &&
        (!EnableHyperblock ||
         (!TrueBBI.HasPredicableCall && !TrueBBI.HasNestedPreds)) &&
        MeetIfcvtSizeLimit(*TrueBBI.BB, TrueBBI.NonPredSize + TrueBBI.ExtraCost,
                           TrueBBI.ExtraCost2, Prediction) &&
        FeasibilityAnalysis(TrueBBI, BBI.BrCond)) {
      // Simple (split, no rejoin):
      //   EBB
      //   | \_
      //   |  |
      //   | TBB---> exit
      //   |
      //   FBB
      Tokens.push_back(
          std::make_unique<IfcvtToken>(BBI, ICSimple, TNeedSub, Dups));
      Enqueued = true;
    }

    if (CanRevCond) {
      // Try the other path...
      if (ValidTriangle(FalseBBI, TrueBBI, false, Dups,
                        Prediction.getCompl()) &&
          MeetIfcvtSizeLimit(*FalseBBI.BB,
                             FalseBBI.NonPredSize + FalseBBI.ExtraCost,
                             FalseBBI.ExtraCost2, Prediction.getCompl()) &&
          FeasibilityAnalysis(FalseBBI, RevCond, true) &&
          hyperblockTriangleOK(FalseBBI, TrueBBI, RevCond, Dups,
                               Prediction.getCompl())) {
        Tokens.push_back(std::make_unique<IfcvtToken>(BBI, ICTriangleFalse,
                                                       FNeedSub, Dups));
        Enqueued = true;
      }

      if (ValidTriangle(FalseBBI, TrueBBI, true, Dups,
                        Prediction.getCompl()) &&
          MeetIfcvtSizeLimit(*FalseBBI.BB,
                             FalseBBI.NonPredSize + FalseBBI.ExtraCost,
                           FalseBBI.ExtraCost2, Prediction.getCompl()) &&
          FeasibilityAnalysis(FalseBBI, RevCond, true, true) &&
          hyperblockTriangleOK(FalseBBI, TrueBBI, RevCond, Dups,
                               Prediction.getCompl())) {
        Tokens.push_back(
            std::make_unique<IfcvtToken>(BBI, ICTriangleFRev, FNeedSub, Dups));
        Enqueued = true;
      }

      if (ValidSimple(FalseBBI, Dups, Prediction.getCompl()) &&
          (!EnableHyperblock ||
           (!FalseBBI.HasPredicableCall && !FalseBBI.HasNestedPreds)) &&
          MeetIfcvtSizeLimit(*FalseBBI.BB,
                             FalseBBI.NonPredSize + FalseBBI.ExtraCost,
                             FalseBBI.ExtraCost2, Prediction.getCompl()) &&
          FeasibilityAnalysis(FalseBBI, RevCond)) {
        Tokens.push_back(
            std::make_unique<IfcvtToken>(BBI, ICSimpleFalse, FNeedSub, Dups));
        Enqueued = true;
      }
    }

    BBI.IsEnqueued = Enqueued;
    BBI.IsBeingAnalyzed = false;
    BBI.IsAnalyzed = true;
    BBStack.pop_back();
  }
}

/// Analyze all blocks and find entries for all if-conversion candidates.
void IfConverterImpl::AnalyzeBlocks(
    MachineFunction &MF, std::vector<std::unique_ptr<IfcvtToken>> &Tokens) {
  for (MachineBasicBlock &MBB : MF)
    AnalyzeBlock(MBB, Tokens);

  // Sort to favor more complex ifcvt scheme.
  llvm::stable_sort(Tokens, IfcvtTokenCmp);
}

/// Returns true either if ToMBB is the next block after MBB or that all the
/// intervening blocks are empty (given MBB can fall through to its next block).
static bool canFallThroughTo(MachineBasicBlock &MBB, MachineBasicBlock &ToMBB) {
  MachineFunction::iterator PI = MBB.getIterator();
  MachineFunction::iterator I = std::next(PI);
  MachineFunction::iterator TI = ToMBB.getIterator();
  MachineFunction::iterator E = MBB.getParent()->end();
  while (I != TI) {
    // Check isSuccessor to avoid case where the next block is empty, but
    // it's not a successor.
    if (I == E || !I->empty() || !PI->isSuccessor(&*I))
      return false;
    PI = I++;
  }
  // Finally see if the last I is indeed a successor to PI.
  return PI->isSuccessor(&*I);
}

/// Invalidate predecessor BB info so it would be re-analyzed to determine if it
/// can be if-converted. If predecessor is already enqueued, dequeue it!
void IfConverterImpl::InvalidatePreds(MachineBasicBlock &MBB) {
  for (const MachineBasicBlock *Predecessor : MBB.predecessors()) {
    BBInfo &PBBI = BBAnalysis[Predecessor->getNumber()];
    if (PBBI.IsDone || PBBI.BB == &MBB)
      continue;
    PBBI.IsAnalyzed = false;
    PBBI.IsEnqueued = false;
  }
}

/// Inserts an unconditional branch from \p MBB to \p ToMBB.
static void InsertUncondBranch(MachineBasicBlock &MBB, MachineBasicBlock &ToMBB,
                               const TargetInstrInfo *TII) {
  DebugLoc dl;  // FIXME: this is nowhere
  SmallVector<MachineOperand, 0> NoCond;
  TII->insertBranch(MBB, &ToMBB, nullptr, NoCond, dl);
}

/// Clear stale kill flags in \p MBB prior to predication in hyperblock mode so
/// LivePhysRegs::stepForward() does not prematurely drop registers that remain
/// live-in to a sibling or merged block; recomputeLivenessFlags() restores
/// exact kill/dead flags immediately after if-conversion.
static void clearStaleKillFlags(MachineBasicBlock &MBB) {
  for (MachineInstr &MI : MBB)
    MI.clearKillInfo();
}

/// Behaves like LivePhysRegs::stepForward() but also adds implicit uses to all
/// values defined in MI which are also live/used by MI.
static void UpdatePredRedefs(MachineInstr &MI, LivePhysRegs &Redefs,
                             bool Deduplicate = false,
                             bool SkipImplicitUses = false) {
  const TargetRegisterInfo *TRI = MI.getMF()->getSubtarget().getRegisterInfo();

  // Before stepping forward past MI, remember which regs were live
  // before MI. This is needed to set the Undef flag only when reg is
  // dead.
  SparseSet<MCPhysReg, MCPhysReg> LiveBeforeMI;
  LiveBeforeMI.setUniverse(TRI->getNumRegs());
  for (unsigned Reg : Redefs)
    LiveBeforeMI.insert(Reg);

  SmallVector<std::pair<MCPhysReg, const MachineOperand*>, 4> Clobbers;
  Redefs.stepForward(MI, Clobbers);

  if (SkipImplicitUses)
    return;

  // Now add the implicit uses for each of the clobbered values.
  for (auto Clobber : Clobbers) {
    // FIXME: Const cast here is nasty, but better than making StepForward
    // take a mutable instruction instead of const.
    unsigned Reg = Clobber.first;
    MachineOperand &Op = const_cast<MachineOperand&>(*Clobber.second);
    MachineInstr *OpMI = Op.getParent();
    MachineInstrBuilder MIB(*OpMI->getMF(), OpMI);
    if (Op.isRegMask()) {
      // First handle regmasks.  They clobber any entries in the mask which
      // means that we need a def for those registers.
      if (LiveBeforeMI.count(Reg)) {
        if (!Deduplicate || !OpMI->readsRegister(Reg, TRI))
          MIB.addReg(Reg, RegState::Implicit);
      }

      // We also need to add an implicit def of this register for the later
      // use to read from.
      if (Deduplicate) {
        bool HasDef = false;
        for (MachineOperand &MO : OpMI->operands()) {
          if (MO.isReg() && MO.isDef() && MO.getReg() == Reg) {
            if (LiveBeforeMI.count(Reg))
              MO.setIsDead(false);
            HasDef = true;
            break;
          }
        }
        if (!HasDef)
          MIB.addReg(Reg, RegState::Implicit | RegState::Define);
        if (LiveBeforeMI.count(Reg))
          Redefs.addReg(Reg);
      } else {
        MIB.addReg(Reg, RegState::Implicit | RegState::Define);
      }
      continue;
    }
    if (any_of(TRI->subregs_inclusive(Reg),
               [&](MCPhysReg S) { return LiveBeforeMI.count(S); })) {
      if (!Deduplicate || !OpMI->readsRegister(Reg, TRI))
        MIB.addReg(Reg, RegState::Implicit);
    }
  }
}

/// If convert a simple (split, no rejoin) sub-CFG.
bool IfConverterImpl::IfConvertSimple(BBInfo &BBI, IfcvtKind Kind) {
  BBInfo &TrueBBI  = BBAnalysis[BBI.TrueBB->getNumber()];
  BBInfo &FalseBBI = BBAnalysis[BBI.FalseBB->getNumber()];
  BBInfo *CvtBBI = &TrueBBI;
  BBInfo *NextBBI = &FalseBBI;

  SmallVector<MachineOperand, 4> Cond(BBI.BrCond.begin(), BBI.BrCond.end());
  if (Kind == ICSimpleFalse)
    std::swap(CvtBBI, NextBBI);

  MachineBasicBlock &CvtMBB = *CvtBBI->BB;
  MachineBasicBlock &NextMBB = *NextBBI->BB;
  if (CvtBBI->IsDone ||
      (CvtBBI->CannotBeCopied && CvtMBB.pred_size() > 1)) {
    // Something has changed. It's no longer safe to predicate this block.
    BBI.IsAnalyzed = false;
    CvtBBI->IsAnalyzed = false;
    return false;
  }

  if (CvtMBB.hasAddressTaken())
    // Conservatively abort if-conversion if BB's address is taken.
    return false;

  if (Kind == ICSimpleFalse)
    if (TII->reverseBranchCondition(Cond))
      llvm_unreachable("Unable to reverse branch condition!");

  Redefs.init(*TRI);

  if (MRI->tracksLiveness()) {
    // Initialize liveins to the first BB. These are potentially redefined by
    // predicated instructions.
    Redefs.addLiveInsNoPristines(CvtMBB);
    Redefs.addLiveInsNoPristines(NextMBB);
  }

  // Remove the branches from the entry so we can add the contents of the true
  // block to it.
  BBI.NonPredSize -= TII->removeBranch(*BBI.BB);

  if (CvtMBB.pred_size() > 1) {
    // Copy instructions in the true block, predicate them, and add them to
    // the entry block.
    CopyAndPredicateBlock(BBI, *CvtBBI, Cond);

    // Keep the CFG updated.
    BBI.BB->removeSuccessor(&CvtMBB, true);
  } else {
    // Predicate the instructions in the true block.
    PredicateBlock(*CvtBBI, CvtMBB.end(), Cond);

    // Merge converted block into entry block. The BB to Cvt edge is removed
    // by MergeBlocks.
    MergeBlocks(BBI, *CvtBBI);
  }

  bool IterIfcvt = true;
  if (!canFallThroughTo(*BBI.BB, NextMBB)) {
    InsertUncondBranch(*BBI.BB, NextMBB, TII);
    BBI.HasFallThrough = false;
    // Now ifcvt'd block will look like this:
    // BB:
    // ...
    // t, f = cmp
    // if t op
    // b BBf
    //
    // We cannot further ifcvt this block because the unconditional branch
    // will have to be predicated on the new condition, that will not be
    // available if cmp executes.
    IterIfcvt = false;
  }

  // Update block info. BB can be iteratively if-converted.
  if (!IterIfcvt)
    BBI.IsDone = true;
  InvalidatePreds(*BBI.BB);
  CvtBBI->IsDone = true;

  // FIXME: Must maintain LiveIns.
  return true;
}

/// If convert a triangle sub-CFG.
bool IfConverterImpl::IfConvertTriangle(BBInfo &BBI, IfcvtKind Kind) {
  BBInfo &TrueBBI = BBAnalysis[BBI.TrueBB->getNumber()];
  BBInfo &FalseBBI = BBAnalysis[BBI.FalseBB->getNumber()];
  BBInfo *CvtBBI = &TrueBBI;
  BBInfo *NextBBI = &FalseBBI;
  DebugLoc dl;  // FIXME: this is nowhere

  SmallVector<MachineOperand, 4> Cond(BBI.BrCond.begin(), BBI.BrCond.end());
  if (Kind == ICTriangleFalse || Kind == ICTriangleFRev)
    std::swap(CvtBBI, NextBBI);

  MachineBasicBlock &CvtMBB = *CvtBBI->BB;
  MachineBasicBlock &NextMBB = *NextBBI->BB;
  if (CvtBBI->IsDone ||
      (CvtBBI->CannotBeCopied && CvtMBB.pred_size() > 1)) {
    // Something has changed. It's no longer safe to predicate this block.
    BBI.IsAnalyzed = false;
    CvtBBI->IsAnalyzed = false;
    return false;
  }

  if (CvtMBB.hasAddressTaken())
    // Conservatively abort if-conversion if BB's address is taken.
    return false;

  if (Kind == ICTriangleFalse || Kind == ICTriangleFRev)
    if (TII->reverseBranchCondition(Cond))
      llvm_unreachable("Unable to reverse branch condition!");

  if (Kind == ICTriangleRev || Kind == ICTriangleFRev) {
    if (reverseBranchCondition(*CvtBBI)) {
      // BB has been changed, modify its predecessors (except for this
      // one) so they don't get ifcvt'ed based on bad intel.
      for (MachineBasicBlock *PBB : CvtMBB.predecessors()) {
        if (PBB == BBI.BB)
          continue;
        BBInfo &PBBI = BBAnalysis[PBB->getNumber()];
        if (PBBI.IsEnqueued) {
          PBBI.IsAnalyzed = false;
          PBBI.IsEnqueued = false;
        }
      }
    }
  }

  // Initialize liveins to the first BB. These are potentially redefined by
  // predicated instructions.
  Redefs.init(*TRI);
  if (MRI->tracksLiveness()) {
    Redefs.addLiveInsNoPristines(CvtMBB);
    Redefs.addLiveInsNoPristines(NextMBB);
  }

  bool HasEarlyExit = CvtBBI->FalseBB != nullptr;
  BranchProbability CvtNext, CvtFalse, BBNext, BBCvt;

  if (HasEarlyExit) {
    // Get probabilities before modifying CvtMBB and BBI.BB.
    CvtNext = MBPI->getEdgeProbability(&CvtMBB, &NextMBB);
    CvtFalse = MBPI->getEdgeProbability(&CvtMBB, CvtBBI->FalseBB);
    BBNext = MBPI->getEdgeProbability(BBI.BB, &NextMBB);
    BBCvt = MBPI->getEdgeProbability(BBI.BB, &CvtMBB);
  }

  // In hyperblock mode, alpha-rename any internal `.unc` predicates in CvtMBB
  // that collide with Cond BEFORE mutating BBI.BB's branch. For multi-pred
  // blocks, renameConflictingInternalPreds returns true iff no renaming is
  // needed and false if a collision exists (refusing to mutate in place).
  if (EnableHyperblock && !CvtBBI->InternalUncPreds.empty()) {
    MCRegister PReg = extractCondPredReg(Cond);
    SmallVector<MCRegister, 2> Avoid;
    if (PReg)
      Avoid.push_back(PReg);
    if (!renameConflictingInternalPreds(
            CvtMBB, CvtBBI->InternalUncPreds, Avoid, /*SiblingBB=*/nullptr,
            &NextMBB, HasEarlyExit ? CvtBBI->FalseBB : nullptr,
            /*DryRun=*/false, HasEarlyExit ? &CvtBBI->BrCond : nullptr))
      return false;
  }

  // Remove the branches from the entry so we can add the contents of the true
  // block to it.
  BBI.NonPredSize -= TII->removeBranch(*BBI.BB);

  if (CvtMBB.pred_size() > 1) {
    // Copy instructions in the true block, predicate them, and add them to
    // the entry block.
    CopyAndPredicateBlock(BBI, *CvtBBI, Cond, true);
  } else {
    if (EnableHyperblock)
      clearStaleKillFlags(CvtMBB);
    // Predicate the 'true' block after removing its branch.
    CvtBBI->NonPredSize -= TII->removeBranch(CvtMBB);
    PredicateBlock(*CvtBBI, CvtMBB.end(), Cond);

    // Now merge the entry of the triangle with the true block.
    MergeBlocks(BBI, *CvtBBI, false);
  }

  // Keep the CFG updated.
  BBI.BB->removeSuccessor(&CvtMBB, true);

  // If 'true' block has a 'false' successor, add an exit branch to it.
  if (HasEarlyExit) {
    SmallVector<MachineOperand, 4> RevCond(CvtBBI->BrCond.begin(),
                                           CvtBBI->BrCond.end());
    if (TII->reverseBranchCondition(RevCond))
      llvm_unreachable("Unable to reverse branch condition!");

    // Update the edge probability for both CvtBBI->FalseBB and NextBBI.
    // NewNext = New_Prob(BBI.BB, NextMBB) =
    //   Prob(BBI.BB, NextMBB) +
    //   Prob(BBI.BB, CvtMBB) * Prob(CvtMBB, NextMBB)
    // NewFalse = New_Prob(BBI.BB, CvtBBI->FalseBB) =
    //   Prob(BBI.BB, CvtMBB) * Prob(CvtMBB, CvtBBI->FalseBB)
    auto NewTrueBB = getNextBlock(*BBI.BB);
    auto NewNext = BBNext + BBCvt * CvtNext;
    auto NewTrueBBIter = find(BBI.BB->successors(), NewTrueBB);
    if (NewTrueBBIter != BBI.BB->succ_end())
      BBI.BB->setSuccProbability(NewTrueBBIter, NewNext);

    auto NewFalse = BBCvt * CvtFalse;
    TII->insertBranch(*BBI.BB, CvtBBI->FalseBB, nullptr, RevCond, dl);
    BBI.BB->addSuccessor(CvtBBI->FalseBB, NewFalse);
  }

  // Merge in the 'false' block if the 'false' block has no other
  // predecessors. Otherwise, add an unconditional branch to 'false'.
  bool FalseBBDead = false;
  bool IterIfcvt = true;
  bool isFallThrough = canFallThroughTo(*BBI.BB, NextMBB);
  if (!isFallThrough) {
    // Only merge them if the true block does not fallthrough to the false
    // block. By not merging them, we make it possible to iteratively
    // ifcvt the blocks.
    if (!HasEarlyExit && NextMBB.pred_size() == 1 &&
        blockNeverFallThrough(*NextBBI) && !NextMBB.hasAddressTaken()) {
      MergeBlocks(BBI, *NextBBI);
      FalseBBDead = true;
    } else {
      InsertUncondBranch(*BBI.BB, NextMBB, TII);
      BBI.HasFallThrough = false;
    }
    // Mixed predicated and unpredicated code. This cannot be iteratively
    // predicated.
    IterIfcvt = false;
  }

  // Update block info. BB can be iteratively if-converted.
  if (EnableHyperblock) {
    if (CvtBBI->HasPredicableCall)
      ++NumHyperblockPredCalls;
    if (CvtBBI->HasNestedPreds)
      ++NumHyperblockNested;
    BBI.HyperblockBBCount += CvtBBI->HyperblockBBCount;
    BBI.HyperblockDepth =
        std::max(BBI.HyperblockDepth, CvtBBI->HyperblockDepth + 1);
    if (!IterIfcvt && !HasEarlyExit &&
        BBI.HyperblockBBCount < MaxHyperblockBBs &&
        BBI.HyperblockDepth < MaxHyperblockNestingDepth)
      IterIfcvt = true;
  }
  if (!IterIfcvt)
    BBI.IsDone = true;
  InvalidatePreds(*BBI.BB);
  CvtBBI->IsDone = true;
  if (FalseBBDead)
    NextBBI->IsDone = true;

  // FIXME: Must maintain LiveIns.
  return true;
}

/// Common code shared between diamond conversions.
/// \p BBI, \p TrueBBI, and \p FalseBBI form the diamond shape.
/// \p NumDups1 - number of shared instructions at the beginning of \p TrueBBI
///               and FalseBBI
/// \p NumDups2 - number of shared instructions at the end of \p TrueBBI
///               and \p FalseBBI
/// \p RemoveBranch - Remove the common branch of the two blocks before
///                   predicating. Only false for unanalyzable fallthrough
///                   cases. The caller will replace the branch if necessary.
/// \p MergeAddEdges - Add successor edges when merging blocks. Only false for
///                    unanalyzable fallthrough
bool IfConverterImpl::IfConvertDiamondCommon(
    BBInfo &BBI, BBInfo &TrueBBI, BBInfo &FalseBBI, unsigned NumDups1,
    unsigned NumDups2, bool TClobbersPred, bool FClobbersPred,
    bool RemoveBranch, bool MergeAddEdges) {

  bool HasMultiPredArm =
      TrueBBI.BB->pred_size() > 1 || FalseBBI.BB->pred_size() > 1;
  auto isMultiPredArmValid = [](const BBInfo &Arm) {
    return !Arm.CannotBeCopied && !Arm.HasPredicableCall &&
           !Arm.HasNestedPreds && Arm.IsBrAnalyzable && Arm.BrCond.empty() &&
           Arm.InternalUncPreds.empty();
  };
  if (TrueBBI.IsDone || FalseBBI.IsDone ||
      (HasMultiPredArm &&
       (!EnableHyperblock || NumDups1 != 0 || NumDups2 != 0 || !RemoveBranch ||
        (TrueBBI.BB->pred_size() > 1 && !isMultiPredArmValid(TrueBBI)) ||
        (FalseBBI.BB->pred_size() > 1 && !isMultiPredArmValid(FalseBBI))))) {
    // Something has changed. It's no longer safe to predicate these blocks.
    BBI.IsAnalyzed = false;
    TrueBBI.IsAnalyzed = false;
    FalseBBI.IsAnalyzed = false;
    return false;
  }

  if ((TrueBBI.BB->pred_size() == 1 && TrueBBI.BB->hasAddressTaken()) ||
      (FalseBBI.BB->pred_size() == 1 && FalseBBI.BB->hasAddressTaken()))
    // Conservatively abort if-conversion if either BB has its address taken.
    return false;

  // Put the predicated instructions from the 'true' block before the
  // instructions from the 'false' block, unless the true block would clobber
  // the predicate, in which case, do the opposite.
  BBInfo *BBI1 = &TrueBBI;
  BBInfo *BBI2 = &FalseBBI;
  SmallVector<MachineOperand, 4> RevCond(BBI.BrCond.begin(), BBI.BrCond.end());
  if (TII->reverseBranchCondition(RevCond))
    llvm_unreachable("Unable to reverse branch condition!");
  SmallVector<MachineOperand, 4> *Cond1 = &BBI.BrCond;
  SmallVector<MachineOperand, 4> *Cond2 = &RevCond;

  BBInfo TrueCalc, FalseCalc;
  BBInfo *Calc1 = &TrueBBI;
  BBInfo *Calc2 = &FalseBBI;

  // Figure out the more profitable ordering.
  bool DoSwap = false;
  if (EnableHyperblock) {
    // Rescan the exact non-shared instruction ranges of both arms so all
    // hyperblock predicate/call decisions reflect the exact instructions that
    // will be predicated (excluding shared Dups1/Dups2 and trailing branches).
    auto computeArmRange = [&](const BBInfo &ArmBBI,
                               MachineBasicBlock::iterator &BeginIt,
                               MachineBasicBlock::iterator &EndIt) {
      MachineBasicBlock &MBB = *ArmBBI.BB;
      BeginIt = MBB.begin();
      if (!HasMultiPredArm && NumDups1 > 0) {
        BeginIt = MBB.getFirstNonDebugInstr(false);
        for (unsigned i = 0; i < NumDups1 && BeginIt != MBB.end(); ++BeginIt) {
          if (!BeginIt->isDebugInstr())
            ++i;
        }
      }
      EndIt = MBB.end();
      while (EndIt != BeginIt) {
        auto Prev = std::prev(EndIt);
        if (!Prev->isBranch() && !Prev->isDebugInstr())
          break;
        EndIt = Prev;
      }
      if (!HasMultiPredArm) {
        unsigned RemDups2 = NumDups2;
        while (RemDups2 != 0 && EndIt != BeginIt) {
          --EndIt;
          if (!EndIt->isDebugInstr())
            --RemDups2;
        }
      }
    };

    MachineBasicBlock::iterator TIB, TIE, FIB, FIE;
    computeArmRange(TrueBBI, TIB, TIE);
    computeArmRange(FalseBBI, FIB, FIE);

    TrueCalc.BB = TrueBBI.BB;
    FalseCalc.BB = FalseBBI.BB;
    TrueCalc.IsBrAnalyzable = TrueBBI.IsBrAnalyzable;
    FalseCalc.IsBrAnalyzable = FalseBBI.IsBrAnalyzable;
    TrueCalc.Predicate = TrueBBI.Predicate;
    FalseCalc.Predicate = FalseBBI.Predicate;
    TrueCalc.HyperblockDepth = TrueBBI.HyperblockDepth;
    FalseCalc.HyperblockDepth = FalseBBI.HyperblockDepth;
    ScanInstructions(TrueCalc, TIB, TIE, /*BranchUnpredicable=*/true);
    if (TrueCalc.IsUnpredicable)
      return false;
    ScanInstructions(FalseCalc, FIB, FIE, /*BranchUnpredicable=*/true);
    if (FalseCalc.IsUnpredicable)
      return false;

    if (HasMultiPredArm) {
      auto isMultiPredCalcValid = [](const BBInfo &Calc) {
        return !Calc.HasPredicableCall && !Calc.HasNestedPreds &&
               Calc.InternalUncPreds.empty();
      };
      if ((TrueBBI.BB->pred_size() > 1 && !isMultiPredCalcValid(TrueCalc)) ||
          (FalseBBI.BB->pred_size() > 1 && !isMultiPredCalcValid(FalseCalc)))
        return false;
    }

    if ((NumDups1 > 0 || NumDups2 > 0) &&
        (sharedRangeTouchesPreds(*TrueBBI.BB, TIB, TIE,
                                 TrueCalc.InternalUncPreds) ||
         sharedRangeTouchesPreds(*FalseBBI.BB, FIB, FIE,
                                 FalseCalc.InternalUncPreds)))
      return false;

    const MachineFunction &MF = *BBI.BB->getParent();
    MCRegister TPred = extractCondPredReg(BBI.BrCond);
    MCRegister FPred = extractCondPredReg(RevCond);
    if (!TPred || !FPred)
      return false;

    bool TClobF = doesBlockClobberPredReg(TrueCalc, FPred, MF,
                                          /*IgnoreInternalUnc=*/true);
    bool FClobT = doesBlockClobberPredReg(FalseCalc, TPred, MF,
                                          /*IgnoreInternalUnc=*/true);
    if (TClobF && FClobT)
      return false;

    MachineBasicBlock *JoinBB = TrueBBI.TrueBB ? TrueBBI.TrueBB
                                               : (blockAlwaysFallThrough(TrueBBI)
                                                      ? getNextBlock(*TrueBBI.BB)
                                                      : nullptr);
    MachineBasicBlock *ExtraBB = TrueBBI.FalseBB;

    // Atomically verify both arms (including cross-arm alpha-renaming) in
    // DryRun mode BEFORE mutating either arm.
    SmallVector<std::pair<MCRegister, MCRegister>, 4> TrueMap;
    if (!canPredicateArmWithCond(TrueCalc, BBI.BrCond, RevCond, FalseBBI.BB,
                                 JoinBB, /*ExtraAvoid=*/{}, &TrueMap, ExtraBB))
      return false;
    SmallVector<MCRegister, 6> FalseExtraAvoid;
    for (auto [OldP, NewP] : TrueMap)
      FalseExtraAvoid.push_back(NewP);
    if (!canPredicateArmWithCond(FalseCalc, RevCond, BBI.BrCond, TrueBBI.BB,
                                 JoinBB, FalseExtraAvoid, /*OutMapping=*/nullptr,
                                 ExtraBB))
      return false;

    // Both dry-runs succeeded; now apply the alpha-renamings cleanly.
    SmallVector<MCRegister, 6> TrueAvoid = {TPred, FPred};
    if (!TrueCalc.InternalUncPreds.empty()) {
      bool RenamedT = renameConflictingInternalPreds(
          *TrueBBI.BB, TrueCalc.InternalUncPreds, TrueAvoid, FalseBBI.BB,
          JoinBB, ExtraBB, /*DryRun=*/false);
      assert(RenamedT && "DryRun succeeded but TrueArm rename failed");
      (void)RenamedT;
    }
    SmallVector<MCRegister, 6> FalseAvoid = {TPred, FPred};
    FalseAvoid.append(FalseExtraAvoid.begin(), FalseExtraAvoid.end());
    if (!FalseCalc.InternalUncPreds.empty()) {
      bool RenamedF = renameConflictingInternalPreds(
          *FalseBBI.BB, FalseCalc.InternalUncPreds, FalseAvoid, TrueBBI.BB,
          JoinBB, ExtraBB, /*DryRun=*/false);
      assert(RenamedF && "DryRun succeeded but FalseArm rename failed");
      (void)RenamedF;
    }

    Calc1 = &TrueCalc;
    Calc2 = &FalseCalc;

    if (TClobF && !FClobT)
      DoSwap = true;
    else if (!TClobF && !FClobT) {
      // When only one arm contains a predicated call, prefer placing the
      // non-call arm first so its operations co-issue before the call's stop
      // bit and the call's regmask does not cross the sibling's volatile uses.
      if (TrueCalc.HasPredicableCall != FalseCalc.HasPredicableCall)
        DoSwap = TrueCalc.HasPredicableCall;
      else if (TrueBBI.NonPredSize > FalseBBI.NonPredSize)
        DoSwap = true;
    }
  } else {
    if (TClobbersPred && !FClobbersPred)
      DoSwap = true;
    else if (!TClobbersPred && !FClobbersPred) {
      if (TrueBBI.NonPredSize > FalseBBI.NonPredSize)
        DoSwap = true;
    } else if (TClobbersPred && FClobbersPred)
      llvm_unreachable("Predicate info cannot be clobbered by both sides.");
  }
  if (DoSwap) {
    std::swap(BBI1, BBI2);
    std::swap(Calc1, Calc2);
    std::swap(Cond1, Cond2);
  }

  // Selective diamond tail-duplication path (hyperblock mode only): copy and
  // predicate any multi-predecessor arm while merging single-predecessor arms.
  if (HasMultiPredArm) {
    BBI.NonPredSize -= TII->removeBranch(*BBI.BB);
    MachineBasicBlock &MBB1 = *BBI1->BB;
    MachineBasicBlock &MBB2 = *BBI2->BB;

    Redefs.init(*TRI);
    if (MRI->tracksLiveness()) {
      Redefs.addLiveInsNoPristines(MBB1);
      Redefs.addLiveInsNoPristines(MBB2);
    }

    auto emitArm = [&](BBInfo *Arm, SmallVectorImpl<MachineOperand> &Cond) {
      if (Arm->BB->pred_size() > 1) {
        CopyAndPredicateBlock(BBI, *Arm, Cond, /*IgnoreBr=*/true);
        ++NumDiamondTailDups;
      } else {
        clearStaleKillFlags(*Arm->BB);
        Arm->NonPredSize -= TII->removeBranch(*Arm->BB);
        PredicateBlock(*Arm, Arm->BB->end(), Cond);
        MergeBlocks(BBI, *Arm, /*AddEdges=*/false);
      }
    };
    emitArm(BBI1, *Cond1);
    emitArm(BBI2, *Cond2);
    return true;
  }

  // Remove the conditional branch from entry to the blocks.
  BBI.NonPredSize -= TII->removeBranch(*BBI.BB);

  MachineBasicBlock &MBB1 = *BBI1->BB;
  MachineBasicBlock &MBB2 = *BBI2->BB;

  // Initialize the Redefs:
  // - BB2 live-in regs need implicit uses before being redefined by BB1
  //   instructions.
  // - BB1 live-out regs need implicit uses before being redefined by BB2
  //   instructions. We start with BB1 live-ins so we have the live-out regs
  //   after tracking the BB1 instructions.
  Redefs.init(*TRI);
  if (MRI->tracksLiveness()) {
    Redefs.addLiveInsNoPristines(MBB1);
    Redefs.addLiveInsNoPristines(MBB2);
  }
  if (EnableHyperblock) {
    clearStaleKillFlags(MBB1);
    clearStaleKillFlags(MBB2);
  }

  // Remove the duplicated instructions at the beginnings of both paths.
  // Skip dbg_value instructions.
  MachineBasicBlock::iterator DI1 = MBB1.getFirstNonDebugInstr(false);
  MachineBasicBlock::iterator DI2 = MBB2.getFirstNonDebugInstr(false);
  if (EnableHyperblock) {
    BBI1->NonPredSize =
        BBI1->NonPredSize > NumDups1 ? BBI1->NonPredSize - NumDups1 : 0;
    BBI2->NonPredSize =
        BBI2->NonPredSize > NumDups1 ? BBI2->NonPredSize - NumDups1 : 0;
  } else {
    BBI1->NonPredSize -= NumDups1;
    BBI2->NonPredSize -= NumDups1;
  }

  // Skip past the dups on each side separately since there may be
  // differing dbg_value entries. NumDups1 can include a "return"
  // instruction, if it's not marked as "branch".
  for (unsigned i = 0; i < NumDups1; ++DI1) {
    if (DI1 == MBB1.end())
      break;
    if (!DI1->isDebugInstr())
      ++i;
  }
  while (NumDups1 != 0) {
    // Since this instruction is going to be deleted, update call
    // info state if the instruction is call instruction.
    if (DI2->shouldUpdateAdditionalCallInfo())
      MBB2.getParent()->eraseAdditionalCallInfo(&*DI2);

    ++DI2;
    if (DI2 == MBB2.end())
      break;
    if (!DI2->isDebugInstr())
      --NumDups1;
  }

  if (MRI->tracksLiveness()) {
    for (const MachineInstr &MI : make_range(MBB1.begin(), DI1)) {
      SmallVector<std::pair<MCPhysReg, const MachineOperand*>, 4> Dummy;
      Redefs.stepForward(MI, Dummy);
    }
  }

  BBI.BB->splice(BBI.BB->end(), &MBB1, MBB1.begin(), DI1);
  MBB2.erase(MBB2.begin(), DI2);

  // The branches have been checked to match, so it is safe to remove the
  // branch in BB1 and rely on the copy in BB2. The complication is that
  // the blocks may end with a return instruction, which may or may not
  // be marked as "branch". If it's not, then it could be included in
  // "dups1", leaving the blocks potentially empty after moving the common
  // duplicates.
#ifndef NDEBUG
  // Unanalyzable branches must match exactly. Check that now.
  if (!BBI1->IsBrAnalyzable)
    verifySameBranchInstructions(&MBB1, &MBB2);
#endif
  // Remove duplicated instructions from the tail of MBB1: any branch
  // instructions, and the common instructions counted by NumDups2.
  DI1 = MBB1.end();
  while (DI1 != MBB1.begin()) {
    MachineBasicBlock::iterator Prev = std::prev(DI1);
    if (!Prev->isBranch() && !Prev->isDebugInstr())
      break;
    DI1 = Prev;
  }
  for (unsigned i = 0; i != NumDups2; ) {
    // NumDups2 only counted non-dbg_value instructions, so this won't
    // run off the head of the list.
    assert(DI1 != MBB1.begin());

    --DI1;

    // Since this instruction is going to be deleted, update call
    // info state if the instruction is call instruction.
    if (DI1->shouldUpdateAdditionalCallInfo())
      MBB1.getParent()->eraseAdditionalCallInfo(&*DI1);

    // skip dbg_value instructions
    if (!DI1->isDebugInstr())
      ++i;
  }
  MBB1.erase(DI1, MBB1.end());

  DI2 = BBI2->BB->end();
  // The branches have been checked to match. Skip over the branch in the false
  // block so that we don't try to predicate it.
  if (RemoveBranch) {
    unsigned Removed = TII->removeBranch(*BBI2->BB);
    if (EnableHyperblock)
      BBI2->NonPredSize =
          BBI2->NonPredSize > Removed ? BBI2->NonPredSize - Removed : 0;
    else
      BBI2->NonPredSize -= Removed;
  } else {
    // Make DI2 point to the end of the range where the common "tail"
    // instructions could be found.
    while (DI2 != MBB2.begin()) {
      MachineBasicBlock::iterator Prev = std::prev(DI2);
      if (!Prev->isBranch() && !Prev->isDebugInstr())
        break;
      DI2 = Prev;
    }
  }
  while (NumDups2 != 0) {
    // NumDups2 only counted non-dbg_value instructions, so this won't
    // run off the head of the list.
    assert(DI2 != MBB2.begin());
    --DI2;
    // skip dbg_value instructions
    if (!DI2->isDebugInstr())
      --NumDups2;
  }

  // Dual-call diamond layout (hyperblock mode): when both arms end with a
  // mutually-exclusive predicable call (and neither has post-call ops), emit
  // both arms' pre-call argument setups before both adjacent calls so
  // downstream VLIW/EPIC bundlers can co-issue both calls in one .mbb bundle.
  if (EnableHyperblock && Calc1->HasPredicableCall && Calc2->HasPredicableCall &&
      !Calc1->HasPostCallOps && !Calc2->HasPostCallOps &&
      !MBB1.empty() && DI2 != MBB2.begin()) {
    auto findLastNonDebug = [](MachineBasicBlock &MBB,
                               MachineBasicBlock::iterator EndIt)
        -> MachineBasicBlock::iterator {
      auto It = EndIt;
      while (It != MBB.begin()) {
        --It;
        if (!It->isDebugInstr())
          return It;
      }
      return EndIt;
    };
    auto Call1It = findLastNonDebug(MBB1, MBB1.end());
    auto Call2It = findLastNonDebug(MBB2, DI2);
    if (Call1It != MBB1.end() && Call2It != DI2 &&
        Call1It->isCall() && !Call1It->isTerminator() &&
        TII->isCallPredicable(*Call1It) &&
        Call2It->isCall() && !Call2It->isTerminator() &&
        TII->isCallPredicable(*Call2It)) {
      PredicateBlock(*BBI1, Call1It, *Cond1);
      PredicateBlock(*BBI2, Call2It, *Cond2);
      if (!TII->PredicateInstruction(*Call1It, *Cond1))
        llvm_unreachable("Unable to predicate dual-call arm 1!");
      UpdatePredRedefs(*Call1It, Redefs, /*Deduplicate=*/true);
      if (!TII->PredicateInstruction(*Call2It, *Cond2))
        llvm_unreachable("Unable to predicate dual-call arm 2!");
      UpdatePredRedefs(*Call2It, Redefs, /*Deduplicate=*/true);

      BBI.BB->splice(BBI.BB->end(), &MBB1, MBB1.begin(), Call1It);
      BBI.BB->splice(BBI.BB->end(), &MBB2, MBB2.begin(), Call2It);
      BBI.BB->splice(BBI.BB->end(), &MBB1, Call1It, MBB1.end());
      BBI.BB->splice(BBI.BB->end(), &MBB2, Call2It, MBB2.end());

      MergeBlocks(BBI, *BBI1, MergeAddEdges);
      MergeBlocks(BBI, *BBI2, MergeAddEdges);
      return true;
    }
  }

  // Remember which registers would later be defined by the false block.
  // This allows us not to predicate instructions in the true block that would
  // later be re-defined. That is, rather than
  //   subeq  r0, r1, #1
  //   addne  r0, r1, #1
  // generate:
  //   sub    r0, r1, #1
  //   addne  r0, r1, #1
  SmallSet<MCRegister, 4> RedefsByFalse;
  SmallSet<MCRegister, 4> ExtUses;
  bool AllowUnpred =
      (!EnableHyperblock ||
       (!Calc1->HasPredicableCall && !Calc2->HasPredicableCall &&
        !Calc1->HasNestedPreds && !Calc2->HasNestedPreds)) &&
      TII->isProfitableToUnpredicate(MBB1, MBB2);
  if (AllowUnpred) {
    for (const MachineInstr &FI : make_range(MBB2.begin(), DI2)) {
      if (FI.isDebugInstr())
        continue;
      SmallVector<MCRegister, 4> Defs;
      for (const MachineOperand &MO : FI.operands()) {
        if (!MO.isReg())
          continue;
        Register Reg = MO.getReg();
        if (!Reg)
          continue;
        if (MO.isDef()) {
          Defs.push_back(Reg);
        } else if (!RedefsByFalse.count(Reg)) {
          // These are defined before ctrl flow reach the 'false' instructions.
          // They cannot be modified by the 'true' instructions.
          ExtUses.insert_range(TRI->subregs_inclusive(Reg));
        }
      }

      for (MCRegister Reg : Defs) {
        if (!ExtUses.contains(Reg))
          RedefsByFalse.insert_range(TRI->subregs_inclusive(Reg));
      }
    }
  }

  // Predicate the 'true' block.
  PredicateBlock(*BBI1, MBB1.end(), *Cond1, &RedefsByFalse);

  // After predicating BBI1, if there is a predicated terminator in BBI1 and
  // a non-predicated in BBI2, then we don't want to predicate the one from
  // BBI2. The reason is that if we merged these blocks, we would end up with
  // two predicated terminators in the same block.
  // Also, if the branches in MBB1 and MBB2 were non-analyzable, then don't
  // predicate them either. They were checked to be identical, and so the
  // same branch would happen regardless of which path was taken.
  if (!MBB2.empty() && (DI2 == MBB2.end())) {
    MachineBasicBlock::iterator BBI1T = MBB1.getFirstTerminator();
    MachineBasicBlock::iterator BBI2T = MBB2.getFirstTerminator();
    bool BB1Predicated = BBI1T != MBB1.end() && TII->isPredicated(*BBI1T);
    bool BB2NonPredicated = BBI2T != MBB2.end() && !TII->isPredicated(*BBI2T);
    if (BB2NonPredicated && (BB1Predicated || !BBI2->IsBrAnalyzable))
      --DI2;
  }

  // Predicate the 'false' block.
  PredicateBlock(*BBI2, DI2, *Cond2);

  // Merge the true block into the entry of the diamond.
  MergeBlocks(BBI, *BBI1, MergeAddEdges);
  MergeBlocks(BBI, *BBI2, MergeAddEdges);
  return true;
}

/// If convert an almost-diamond sub-CFG where the true
/// and false blocks share a common tail.
bool IfConverterImpl::IfConvertForkedDiamond(BBInfo &BBI, IfcvtKind Kind,
                                             unsigned NumDups1,
                                             unsigned NumDups2,
                                             bool TClobbersPred,
                                             bool FClobbersPred) {
  BBInfo &TrueBBI  = BBAnalysis[BBI.TrueBB->getNumber()];
  BBInfo &FalseBBI = BBAnalysis[BBI.FalseBB->getNumber()];

  // Save the debug location for later.
  DebugLoc dl;
  MachineBasicBlock::iterator TIE = TrueBBI.BB->getFirstTerminator();
  if (TIE != TrueBBI.BB->end())
    dl = TIE->getDebugLoc();
  // Removing branches from both blocks is safe, because we have already
  // determined that both blocks have the same branch instructions. The branch
  // will be added back at the end, unpredicated.
  if (!IfConvertDiamondCommon(
      BBI, TrueBBI, FalseBBI,
      NumDups1, NumDups2,
      TClobbersPred, FClobbersPred,
      /* RemoveBranch */ true, /* MergeAddEdges */ true))
    return false;

  // Add back the branch.
  // Debug location saved above when removing the branch from BBI2
  TII->insertBranch(*BBI.BB, TrueBBI.TrueBB, TrueBBI.FalseBB,
                    TrueBBI.BrCond, dl);

  // Update block info.
  BBI.IsDone = TrueBBI.IsDone = FalseBBI.IsDone = true;
  InvalidatePreds(*BBI.BB);

  // FIXME: Must maintain LiveIns.
  return true;
}

/// If convert a diamond sub-CFG.
bool IfConverterImpl::IfConvertDiamond(BBInfo &BBI, IfcvtKind Kind,
                                       unsigned NumDups1, unsigned NumDups2,
                                       bool TClobbersPred, bool FClobbersPred) {
  BBInfo &TrueBBI  = BBAnalysis[BBI.TrueBB->getNumber()];
  BBInfo &FalseBBI = BBAnalysis[BBI.FalseBB->getNumber()];
  MachineBasicBlock *TailBB = TrueBBI.TrueBB;

  // True block must fall through or end with an unanalyzable terminator.
  if (!TailBB) {
    if (blockAlwaysFallThrough(TrueBBI))
      TailBB = FalseBBI.TrueBB;
    assert((TailBB || !TrueBBI.IsBrAnalyzable) && "Unexpected!");
  }

  if (!IfConvertDiamondCommon(
      BBI, TrueBBI, FalseBBI,
      NumDups1, NumDups2,
      TClobbersPred, FClobbersPred,
      /* RemoveBranch */ TrueBBI.IsBrAnalyzable,
      /* MergeAddEdges */ TailBB == nullptr))
    return false;

  // If the if-converted block falls through or unconditionally branches into
  // the tail block, and the tail block does not have other predecessors, then
  // fold the tail block in as well. Otherwise, unless it falls through to the
  // tail, add a unconditional branch to it.
  if (TailBB) {
    // We need to remove the edges to the true and false blocks manually since
    // we didn't let IfConvertDiamondCommon update the CFG.
    BBI.BB->removeSuccessor(TrueBBI.BB);
    BBI.BB->removeSuccessor(FalseBBI.BB, true);

    BBInfo &TailBBI = BBAnalysis[TailBB->getNumber()];
    bool CanMergeTail =
        blockNeverFallThrough(TailBBI) && !TailBBI.BB->hasAddressTaken();
    if (EnableHyperblock &&
        (!TrueBBI.BB->pred_empty() || !FalseBBI.BB->pred_empty()))
      CanMergeTail = false;
    // The if-converted block can still have a predicated terminator
    // (e.g. a predicated return). If that is the case, we cannot merge
    // it with the tail block.
    MachineBasicBlock::const_iterator TI = BBI.BB->getFirstTerminator();
    if (TI != BBI.BB->end() && TII->isPredicated(*TI))
      CanMergeTail = false;
    // There may still be a fall-through edge from BBI1 or BBI2 to TailBB;
    // check if there are any other predecessors besides those.
    unsigned NumPreds = TailBB->pred_size();
    if (NumPreds > 1)
      CanMergeTail = false;
    else if (NumPreds == 1 && CanMergeTail) {
      MachineBasicBlock::pred_iterator PI = TailBB->pred_begin();
      if (*PI != TrueBBI.BB && *PI != FalseBBI.BB)
        CanMergeTail = false;
    }
    if (CanMergeTail) {
      MergeBlocks(BBI, TailBBI);
      TailBBI.IsDone = true;
    } else if (EnableHyperblock &&
               TrueBBI.BB->pred_empty() && FalseBBI.BB->pred_empty() &&
               TailBB != &BBI.BB->getParent()->front() &&
               TailBB != BBI.BB && !TailBBI.IsDone && TailBBI.IsAnalyzed &&
               !TailBBI.BB->hasAddressTaken() &&
               (TI == BBI.BB->end() || !TII->isPredicated(*TI)) &&
               (NumPreds == 0 ||
                (NumPreds == 1 && (*TailBB->pred_begin() == TrueBBI.BB ||
                                   *TailBB->pred_begin() == FalseBBI.BB))) &&
               TailBBI.IsBrAnalyzable && TailBBI.BrCond.empty() &&
               TailBBI.HasFallThrough && !TailBBI.TrueBB && !TailBBI.FalseBB &&
               TailBB->succ_size() == 1 &&
               BBI.HyperblockBBCount + TrueBBI.HyperblockBBCount +
                       FalseBBI.HyperblockBBCount + TailBBI.HyperblockBBCount <=
                   MaxHyperblockBBs) {
      MachineBasicBlock *TailNext = getNextBlock(*TailBB);
      if (TailNext && TailBB->isSuccessor(TailNext)) {
        MergeBlocks(BBI, TailBBI, /*AddEdges=*/false);
        TailBBI.IsDone = true;
        BBI.HyperblockBBCount += TailBBI.HyperblockBBCount;
        BBI.BB->addSuccessor(TailNext, BranchProbability::getOne());
        if (!canFallThroughTo(*BBI.BB, *TailNext)) {
          InsertUncondBranch(*BBI.BB, *TailNext, TII);
          BBI.HasFallThrough = false;
        } else {
          BBI.HasFallThrough = true;
        }
      } else {
        BBI.BB->addSuccessor(TailBB, BranchProbability::getOne());
        InsertUncondBranch(*BBI.BB, *TailBB, TII);
        BBI.HasFallThrough = false;
      }
    } else {
      BBI.BB->addSuccessor(TailBB, BranchProbability::getOne());
      InsertUncondBranch(*BBI.BB, *TailBB, TII);
      BBI.HasFallThrough = false;
    }
  }

  // Update block info.
  if (EnableHyperblock) {
    if (TrueBBI.HasPredicableCall || FalseBBI.HasPredicableCall)
      ++NumHyperblockPredCalls;
    if (TrueBBI.HasNestedPreds || FalseBBI.HasNestedPreds)
      ++NumHyperblockNested;
    BBI.HyperblockBBCount +=
        TrueBBI.HyperblockBBCount + FalseBBI.HyperblockBBCount;
    BBI.HyperblockDepth =
        std::max({BBI.HyperblockDepth, TrueBBI.HyperblockDepth + 1,
                  FalseBBI.HyperblockDepth + 1});
    bool CanNestMore = BBI.HyperblockBBCount < MaxHyperblockBBs &&
                       BBI.HyperblockDepth < MaxHyperblockNestingDepth;
    BBI.IsDone = !CanNestMore;
    BBI.IsAnalyzed = false;
    // Only mark merged arms done if they have no remaining external preds.
    if (TrueBBI.BB->pred_empty())
      TrueBBI.IsDone = true;
    else
      TrueBBI.IsAnalyzed = false;
    if (FalseBBI.BB->pred_empty())
      FalseBBI.IsDone = true;
    else
      FalseBBI.IsAnalyzed = false;
  } else {
    BBI.IsDone = TrueBBI.IsDone = FalseBBI.IsDone = true;
  }
  InvalidatePreds(*BBI.BB);

  // FIXME: Must maintain LiveIns.
  return true;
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
    ++NumHyperblockPredCalls;
  if (TrueBBI.HasNestedPreds || FalseBBI.HasNestedPreds)
    ++NumHyperblockNested;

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

static bool MaySpeculate(const MachineInstr &MI,
                         SmallSet<MCRegister, 4> &LaterRedefs) {
  bool SawStore = true;
  if (!MI.isSafeToMove(SawStore))
    return false;

  for (const MachineOperand &MO : MI.operands()) {
    if (!MO.isReg())
      continue;
    Register Reg = MO.getReg();
    if (!Reg)
      continue;
    if (MO.isDef() && !LaterRedefs.count(Reg))
      return false;
  }

  return true;
}

/// Predicate instructions from the start of the block to the specified end with
/// the specified condition.
void IfConverterImpl::PredicateBlock(BBInfo &BBI, MachineBasicBlock::iterator E,
                                     SmallVectorImpl<MachineOperand> &Cond,
                                     SmallSet<MCRegister, 4> *LaterRedefs) {
  bool AnyUnpred = false;
  bool MaySpec = LaterRedefs != nullptr;
  for (MachineInstr &I : make_range(BBI.BB->begin(), E)) {
    if (I.isDebugInstr())
      continue;
    if (TII->isPredicated(I)) {
      if (EnableHyperblock) {
        MaySpec = false;
        UpdatePredRedefs(I, Redefs, /*Deduplicate=*/true,
                         /*SkipImplicitUses=*/TII->isUncondPredicateDef(I));
      }
      continue;
    }
    // It may be possible not to predicate an instruction if it's the 'true'
    // side of a diamond and the 'false' side may re-define the instruction's
    // defs.
    if (MaySpec && MaySpeculate(I, *LaterRedefs)) {
      AnyUnpred = true;
      continue;
    }
    // If any instruction is predicated, then every instruction after it must
    // be predicated.
    MaySpec = false;
    if (!TII->PredicateInstruction(I, Cond)) {
#ifndef NDEBUG
      dbgs() << "Unable to predicate " << I << "!\n";
#endif
      llvm_unreachable(nullptr);
    }

    // A predicated use doesn't end the live range of a register, as the value
    // survives if the predicate is false. Clear kill flags, so that
    // UpdatePredRedefs keeps such a register live and adds an implicit use to
    // its later predicated redefinition. They are recomputed after conversion.
    I.clearKillInfo();

    // If the predicated instruction now redefines a register as the result of
    // if-conversion, add an implicit kill.
    UpdatePredRedefs(
        I, Redefs, /*Deduplicate=*/EnableHyperblock,
        /*SkipImplicitUses=*/EnableHyperblock && TII->isUncondPredicateDef(I));
  }

  BBI.Predicate.append(Cond.begin(), Cond.end());

  BBI.IsAnalyzed = false;
  BBI.NonPredSize = 0;

  ++NumIfConvBBs;
  if (AnyUnpred)
    ++NumUnpred;
}

/// Copy and predicate instructions from source BB to the destination block.
/// Skip end of block branches if IgnoreBr is true.
void IfConverterImpl::CopyAndPredicateBlock(
    BBInfo &ToBBI, BBInfo &FromBBI, SmallVectorImpl<MachineOperand> &Cond,
    bool IgnoreBr) {
  MachineFunction &MF = *ToBBI.BB->getParent();

  MachineBasicBlock &FromMBB = *FromBBI.BB;
  for (MachineInstr &I : FromMBB) {
    // Do not copy the end of the block branches.
    if (IgnoreBr && I.isBranch())
      break;

    MachineInstr *MI = MF.CloneMachineInstr(&I);
    if (EnableHyperblock)
      MI->clearKillInfo();
    // Make a copy of the call info.
    if (I.isCandidateForAdditionalCallInfo())
      MF.copyAdditionalCallInfo(&I, MI);

    ToBBI.BB->insert(ToBBI.BB->end(), MI);
    ToBBI.NonPredSize++;
    unsigned ExtraPredCost = TII->getPredicationCost(I);
    unsigned NumCycles = SchedModel.computeInstrLatency(&I, false);
    if (NumCycles > 1)
      ToBBI.ExtraCost += NumCycles-1;
    ToBBI.ExtraCost2 += ExtraPredCost;

    if (!TII->isPredicated(I) && !MI->isDebugInstr()) {
      if (!TII->PredicateInstruction(*MI, Cond)) {
#ifndef NDEBUG
        dbgs() << "Unable to predicate " << I << "!\n";
#endif
        llvm_unreachable(nullptr);
      }
    }

    // See PredicateBlock.
    MI->clearKillInfo();

    // If the predicated instruction now redefines a register as the result of
    // if-conversion, add an implicit kill.
    UpdatePredRedefs(
        *MI, Redefs, /*Deduplicate=*/EnableHyperblock,
        /*SkipImplicitUses=*/EnableHyperblock &&
            TII->isUncondPredicateDef(*MI));
  }

  if (!IgnoreBr) {
    std::vector<MachineBasicBlock *> Succs(FromMBB.succ_begin(),
                                           FromMBB.succ_end());
    MachineBasicBlock *NBB = getNextBlock(FromMBB);
    MachineBasicBlock *FallThrough = FromBBI.HasFallThrough ? NBB : nullptr;

    for (MachineBasicBlock *Succ : Succs) {
      // Fallthrough edge can't be transferred.
      if (Succ == FallThrough)
        continue;
      ToBBI.BB->addSuccessor(Succ);
    }
  }

  ToBBI.Predicate.append(FromBBI.Predicate.begin(), FromBBI.Predicate.end());
  ToBBI.Predicate.append(Cond.begin(), Cond.end());

  ToBBI.ClobbersPred |= FromBBI.ClobbersPred;
  ToBBI.IsAnalyzed = false;

  ++NumDupBBs;
}

/// Move all instructions from FromBB to the end of ToBB.  This will leave
/// FromBB as an empty block, so remove all of its successor edges and move it
/// to the end of the function.  If AddEdges is true, i.e., when FromBBI's
/// branch is being moved, add those successor edges to ToBBI and remove the old
/// edge from ToBBI to FromBBI.
void IfConverterImpl::MergeBlocks(BBInfo &ToBBI, BBInfo &FromBBI,
                                  bool AddEdges) {
  MachineBasicBlock &FromMBB = *FromBBI.BB;
  assert(!FromMBB.hasAddressTaken() &&
         "Removing a BB whose address is taken!");

  // If we're about to splice an INLINEASM_BR from FromBBI, we need to update
  // ToBBI's successor list accordingly.
  if (FromMBB.mayHaveInlineAsmBr())
    for (MachineInstr &MI : FromMBB)
      if (MI.getOpcode() == TargetOpcode::INLINEASM_BR)
        for (MachineOperand &MO : MI.operands())
          if (MO.isMBB() && !ToBBI.BB->isSuccessor(MO.getMBB()))
            ToBBI.BB->addSuccessor(MO.getMBB(), BranchProbability::getZero());

  // In case FromMBB contains terminators (e.g. return instruction),
  // first move the non-terminator instructions, then the terminators.
  MachineBasicBlock::iterator FromTI = FromMBB.getFirstTerminator();
  MachineBasicBlock::iterator ToTI = ToBBI.BB->getFirstTerminator();
  ToBBI.BB->splice(ToTI, &FromMBB, FromMBB.begin(), FromTI);

  // If FromBB has non-predicated terminator we should copy it at the end.
  if (FromTI != FromMBB.end() && !TII->isPredicated(*FromTI))
    ToTI = ToBBI.BB->end();
  ToBBI.BB->splice(ToTI, &FromMBB, FromTI, FromMBB.end());

  // Force normalizing the successors' probabilities of ToBBI.BB to convert all
  // unknown probabilities into known ones.
  // FIXME: This usage is too tricky and in the future we would like to
  // eliminate all unknown probabilities in MBB.
  if (ToBBI.IsBrAnalyzable)
    ToBBI.BB->normalizeSuccProbs();

  SmallVector<MachineBasicBlock *, 4> FromSuccs(FromMBB.successors());
  MachineBasicBlock *NBB = getNextBlock(FromMBB);
  MachineBasicBlock *FallThrough = FromBBI.HasFallThrough ? NBB : nullptr;
  // The edge probability from ToBBI.BB to FromMBB, which is only needed when
  // AddEdges is true and FromMBB is a successor of ToBBI.BB.
  auto To2FromProb = BranchProbability::getZero();
  if (AddEdges && ToBBI.BB->isSuccessor(&FromMBB)) {
    // Remove the old edge but remember the edge probability so we can calculate
    // the correct weights on the new edges being added further down.
    To2FromProb = MBPI->getEdgeProbability(ToBBI.BB, &FromMBB);
    ToBBI.BB->removeSuccessor(&FromMBB);
  }

  for (MachineBasicBlock *Succ : FromSuccs) {
    // Fallthrough edge can't be transferred.
    if (Succ == FallThrough) {
      FromMBB.removeSuccessor(Succ);
      continue;
    }

    auto NewProb = BranchProbability::getZero();
    if (AddEdges) {
      // Calculate the edge probability for the edge from ToBBI.BB to Succ,
      // which is a portion of the edge probability from FromMBB to Succ. The
      // portion ratio is the edge probability from ToBBI.BB to FromMBB (if
      // FromBBI is a successor of ToBBI.BB. See comment below for exception).
      NewProb = MBPI->getEdgeProbability(&FromMBB, Succ);

      // To2FromProb is 0 when FromMBB is not a successor of ToBBI.BB. This
      // only happens when if-converting a diamond CFG and FromMBB is the
      // tail BB.  In this case FromMBB post-dominates ToBBI.BB and hence we
      // could just use the probabilities on FromMBB's out-edges when adding
      // new successors.
      if (!To2FromProb.isZero())
        NewProb *= To2FromProb;
    }

    FromMBB.removeSuccessor(Succ);

    if (AddEdges) {
      // If the edge from ToBBI.BB to Succ already exists, update the
      // probability of this edge by adding NewProb to it. An example is shown
      // below, in which A is ToBBI.BB and B is FromMBB. In this case we
      // don't have to set C as A's successor as it already is. We only need to
      // update the edge probability on A->C. Note that B will not be
      // immediately removed from A's successors. It is possible that B->D is
      // not removed either if D is a fallthrough of B. Later the edge A->D
      // (generated here) and B->D will be combined into one edge. To maintain
      // correct edge probability of this combined edge, we need to set the edge
      // probability of A->B to zero, which is already done above. The edge
      // probability on A->D is calculated by scaling the original probability
      // on A->B by the probability of B->D.
      //
      // Before ifcvt:      After ifcvt (assume B->D is kept):
      //
      //       A                A
      //      /|               /|\
      //     / B              / B|
      //    | /|             |  ||
      //    |/ |             |  |/
      //    C  D             C  D
      //
      if (ToBBI.BB->isSuccessor(Succ))
        ToBBI.BB->setSuccProbability(
            find(ToBBI.BB->successors(), Succ),
            MBPI->getEdgeProbability(ToBBI.BB, Succ) + NewProb);
      else
        ToBBI.BB->addSuccessor(Succ, NewProb);
    }
  }

  // Move the now empty FromMBB out of the way to the end of the function so
  // it doesn't interfere with fallthrough checks done by canFallThroughTo().
  MachineBasicBlock *Last = &*FromMBB.getParent()->rbegin();
  if (Last != &FromMBB)
    FromMBB.moveAfter(Last);

  // Normalize the probabilities of ToBBI.BB's successors with all adjustment
  // we've done above.
  if (ToBBI.IsBrAnalyzable && FromBBI.IsBrAnalyzable)
    ToBBI.BB->normalizeSuccProbs();

  ToBBI.Predicate.append(FromBBI.Predicate.begin(), FromBBI.Predicate.end());
  FromBBI.Predicate.clear();

  ToBBI.NonPredSize += FromBBI.NonPredSize;
  ToBBI.ExtraCost += FromBBI.ExtraCost;
  ToBBI.ExtraCost2 += FromBBI.ExtraCost2;
  FromBBI.NonPredSize = 0;
  FromBBI.ExtraCost = 0;
  FromBBI.ExtraCost2 = 0;

  ToBBI.ClobbersPred |= FromBBI.ClobbersPred;
  ToBBI.HasFallThrough = FromBBI.HasFallThrough;
  ToBBI.IsAnalyzed = false;
  FromBBI.IsAnalyzed = false;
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
        B1->mayHaveInlineAsmBr() || hasFrameFlagInMBB(*B1))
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
          B1->mayHaveInlineAsmBr() || hasFrameFlagInMBB(*B1))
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

FunctionPass *llvm::createIfConverterLegacyPass(
    std::function<bool(const MachineFunction &)> Ftor) {
  return new IfConverterLegacy(std::move(Ftor));
}

bool IfConverterLegacy::runOnMachineFunction(MachineFunction &MF) {
  if (skipFunction(MF.getFunction()))
    return false;
  IfConverterImpl Impl;
  return Impl.runOnMachineFunction(
      MF,
      [&]() -> MachineBlockFrequencyInfo & {
        return getAnalysis<MachineBlockFrequencyInfoWrapperPass>().getMBFI();
      },
      [&]() {
        return &getAnalysis<MachineBranchProbabilityInfoWrapperPass>()
                    .getMBPI();
      },
      [&]() { return &getAnalysis<ProfileSummaryInfoWrapperPass>().getPSI(); },
      [&](const MachineFunction &MF) {
        return PredicateFtor && !PredicateFtor(MF);
      });
}

PreservedAnalyses IfConverterPass::run(MachineFunction &MF,
                                       MachineFunctionAnalysisManager &MFAM) {
  IfConverterImpl Impl;
  bool Changed = Impl.runOnMachineFunction(
      MF,
      [&]() -> MachineBlockFrequencyInfo & {
        return MFAM.getResult<MachineBlockFrequencyAnalysis>(MF);
      },
      [&]() { return &MFAM.getResult<MachineBranchProbabilityAnalysis>(MF); },
      [&]() {
        ProfileSummaryInfo *PSI =
            MFAM.getResult<ModuleAnalysisManagerMachineFunctionProxy>(MF)
                .getCachedResult<ProfileSummaryAnalysis>(
                    *MF.getFunction().getParent());
        if (!PSI)
          reportFatalUsageError("if-converter requires profile-summary");
        return PSI;
      },
      [&](const MachineFunction &MF) {
        return PredicateFtor && !PredicateFtor(MF);
      });
  if (!Changed)
    return PreservedAnalyses::all();
  return getMachineFunctionPassPreservedAnalyses();
}
