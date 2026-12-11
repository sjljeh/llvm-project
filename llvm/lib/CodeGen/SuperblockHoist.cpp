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
        if (WillPredicate) {
          if (!Cfg.AllowPredicatedHoist || !HasEdgeCond ||
              !TII->isPredicable(MI) || ModifiesEdgeCond())
            continue;
        }

        if (!TII->isSafeToHoistAcrossBranch(MI, *SrcMBB, DstMBB, WillPredicate,
                                            EdgeCond))
          continue;

        MachineBasicBlock::iterator InsertPt =
            TII->getSuperblockHoistInsertPoint(DstMBB, MI, WillPredicate,
                                               EdgeCond);

        if (WillPredicate &&
            !isPredLiveAtPoint(DstMBB, InsertPt, EdgeCond, TRI))
          continue;

        // Verify no register or memory hazard against SrcMBB prefix and
        // DstMBB tail [InsertPt, DstMBB.end()).
        if (hasHazardInRange(MI, SrcMBB->begin(), CurIt, Defs, Uses,
                             TII, TRI, AA))
          continue;
        if (hasHazardInRange(MI, InsertPt, DstMBB.end(), Defs, Uses, TII, TRI,
                             AA))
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
            !NeedHeadroom &&
            isLatencyCriticalLoad(MI, It, SrcEnd, Defs, TRI);
        if (!HasHeadroom && !CriticalLoad)
          continue;

        LLVM_DEBUG(dbgs() << "SuperblockHoist: hoisting ("
                          << (WillPredicate ? "pred" : "unpred") << ") from "
                          << printMBBReference(*SrcMBB) << " to "
                          << printMBBReference(DstMBB) << ": " << MI);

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
          ++NumHoistedUnpred;
        }

        ++HoistedCount;
        EdgeChanged = true;
      }

      if (EdgeChanged) {
        // Preserve any pre-existing reserved live-ins across recomputeLiveIns,
        // since SuperblockHoist never hoists instructions defining reserved
        // physical registers and LivePhysRegs omits reserved registers.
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
