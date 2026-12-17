//===- IfConversionImpl.h - Internal IfConverterImpl declaration -*- C++ -*-===//
//
// Part of the LLVM Project, under the Apache License v2.0 with LLVM Exceptions.
// See https://llvm.org/LICENSE.txt for license information.
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
//
//===----------------------------------------------------------------------===//

#ifndef LLVM_LIB_CODEGEN_IFCONVERSIONIMPL_H
#define LLVM_LIB_CODEGEN_IFCONVERSIONIMPL_H

#include "BranchFolding.h"
#include "CodeGenOptions.h"
#include "llvm/ADT/SmallSet.h"
#include "llvm/ADT/SmallVector.h"
#include "llvm/ADT/SparseSet.h"
#include "llvm/Analysis/ProfileSummaryInfo.h"
#include "llvm/CodeGen/LivePhysRegs.h"
#include "llvm/CodeGen/MBFIWrapper.h"
#include "llvm/CodeGen/MachineBasicBlock.h"
#include "llvm/CodeGen/MachineBlockFrequencyInfo.h"
#include "llvm/CodeGen/MachineBranchProbabilityInfo.h"
#include "llvm/CodeGen/MachineFunction.h"
#include "llvm/CodeGen/MachineInstr.h"
#include "llvm/CodeGen/MachineOperand.h"
#include "llvm/CodeGen/MachinePredicateAnalysis.h"
#include "llvm/CodeGen/MachineRegisterInfo.h"
#include "llvm/CodeGen/RegisterClassInfo.h"
#include "llvm/CodeGen/TargetInstrInfo.h"
#include "llvm/CodeGen/TargetRegisterInfo.h"
#include "llvm/CodeGen/TargetSchedule.h"
#include "llvm/CodeGen/TargetSubtargetInfo.h"
#include "llvm/Support/BranchProbability.h"
#include "llvm/Support/Debug.h"
#include <functional>
#include <memory>
#include <vector>

#ifndef DEBUG_TYPE
#define DEBUG_TYPE "if-converter"
#endif

namespace llvm::ifcvt {

inline constexpr unsigned MaxHyperblockBBs = 12;
inline constexpr unsigned MaxHyperblockNestingDepth = 4;
inline constexpr unsigned MaxHyperblockMergedInsts = 48;
inline constexpr unsigned MaxDiamondTailDupInsts = 8;

inline MachineBasicBlock *getNextBlock(MachineBasicBlock &MBB) {
  MachineFunction::iterator I = MBB.getIterator();
  MachineFunction::iterator E = MBB.getParent()->end();
  if (++I == E)
    return nullptr;
  return &*I;
}

bool canFallThroughTo(MachineBasicBlock &MBB, MachineBasicBlock &ToMBB);
void clearStaleKillFlags(MachineBasicBlock &MBB);
void UpdatePredRedefs(MachineInstr &MI, LivePhysRegs &Redefs,
                      bool Deduplicate = false,
                      bool SkipImplicitUses = false);
void noteHyperblockPredCall();
void noteHyperblockNested();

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

} // namespace llvm::ifcvt

#endif // LLVM_LIB_CODEGEN_IFCONVERSIONIMPL_H
