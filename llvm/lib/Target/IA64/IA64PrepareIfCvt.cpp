//===-- IA64PrepareIfCvt.cpp - IA-64 Dual-Predicate If-Conversion Prep ----===//
//
// Part of the LLVM Project, under the Apache License v2.0 with LLVM Exceptions.
// See https://llvm.org/LICENSE.txt for license information.
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
//
//===----------------------------------------------------------------------===//
//
// Runs immediately before LLVM's post-RA IfConverter to expose complementary
// predicate outputs on IA-64 unconditional dual-predicate compares (`cmp pT, pF
// = ...`) that feed a trailing conditional branch.
//
// On IA-64, every unconditional normal/.unc compare writes both a true target
// and its exact logical complement in a single instruction. When Register
// Allocation leaves the unused complement marked `dead` (or tied to `p0`),
// this pass clears `dead` (or assigns a free scratch predicate in `p6..p15`
// that is dead across `(DefMI, MBB.end()]` and not live-out of `MBB`).
// IA64InstrInfo::analyzeBranch() and reverseBranchCondition() then expose the
// live `{pT, pF}` pair so IfConverter can form zero-overhead dual-predicate
// diamonds and branch inversions without emitting extra compare instructions.
//
// Supports both Legacy Pass Manager and LLVM 24 New Pass Manager (NPM).
//
//===----------------------------------------------------------------------===//

#include "IA64.h"
#include "IA64InstrInfo.h"
#include "IA64MachineFunctionInfo.h"
#include "IA64Subtarget.h"
#include "llvm/ADT/SmallSet.h"
#include "llvm/ADT/SmallVector.h"
#include "llvm/ADT/Statistic.h"
#include "llvm/CodeGen/LivePhysRegs.h"
#include "llvm/CodeGen/MFPropsModifier.h"
#include "llvm/CodeGen/MachineBasicBlock.h"
#include "llvm/CodeGen/MachineFunction.h"
#include "llvm/CodeGen/MachineFunctionPass.h"
#include "llvm/CodeGen/MachinePassManager.h"
#include "llvm/CodeGen/MachineRegisterInfo.h"
#include "llvm/PassRegistry.h"
#include <algorithm>

#define DEBUG_TYPE "ia64-prepare-ifcvt"

STATISTIC(NumDualPredsPreserved,
          "Number of dead complement predicates preserved for if-conversion");
STATISTIC(NumDualPredsAllocated,
          "Number of scratch complement predicates allocated for if-conversion");
STATISTIC(NumUnusedPredsCleaned,
          "Number of unused compare complement predicates cleaned to p0");

using namespace llvm;

static bool isDirectBrCondOpcode(unsigned Opc) {
  switch (Opc) {
  case IA64::BR_COND_SPTK_FEW:
  case IA64::BR_COND_SPTK_FEW_CLR:
  case IA64::BR_COND_SPTK_MANY:
  case IA64::BR_COND_SPTK_MANY_CLR:
  case IA64::BR_COND_SPNT_FEW:
  case IA64::BR_COND_SPNT_FEW_CLR:
  case IA64::BR_COND_SPNT_MANY:
  case IA64::BR_COND_SPNT_MANY_CLR:
  case IA64::BR_COND_DPTK_FEW:
  case IA64::BR_COND_DPTK_FEW_CLR:
  case IA64::BR_COND_DPTK_MANY:
  case IA64::BR_COND_DPTK_MANY_CLR:
  case IA64::BR_COND_DPNT_FEW:
  case IA64::BR_COND_DPNT_FEW_CLR:
  case IA64::BR_COND_DPNT_MANY:
  case IA64::BR_COND_DPNT_MANY_CLR:
    return true;
  default:
    return false;
  }
}

/// Extract the branch predicate register if \p MI is a single conditional
/// branch analyzable by IA64InstrInfo::analyzeBranch.
static MCRegister getCondBranchPredReg(const MachineInstr &MI) {
  unsigned Opc = MI.getOpcode();
  Register Reg;
  if (Opc == IA64::PSEUDO_BR_COND) {
    if (MI.getNumOperands() < 2 || !MI.getOperand(0).isReg() ||
        !MI.getOperand(1).isMBB())
      return MCRegister();
    Reg = MI.getOperand(0).getReg();
  } else if (isDirectBrCondOpcode(Opc)) {
    if (MI.getNumOperands() < 2 || !MI.getOperand(0).isMBB() ||
        !MI.getOperand(1).isReg())
      return MCRegister();
    Reg = MI.getOperand(1).getReg();
  } else {
    return MCRegister();
  }

  if (!Reg.isPhysical())
    return MCRegister();
  MCRegister PReg = Reg.asMCReg();
  if (PReg < IA64::P1 || PReg > IA64::P63)
    return MCRegister();
  return PReg;
}

static bool isUncondBranchInstr(const MachineInstr &MI) {
  unsigned Opc = MI.getOpcode();
  return (Opc == IA64::PSEUDO_BR || Opc == IA64::BR_UNCOND_SPTK_FEW ||
          Opc == IA64::BR_UNCOND_SPTK_MANY) &&
         MI.getNumOperands() >= 1 && MI.getOperand(0).isMBB();
}

/// Return true if no instruction in `(DefIt, MBB.end())` reads, kills, or
/// clobbers \p PReg, and (unless \p AllowSelfRead is set for paired `or.andcm`
/// tied RMW outputs) \p DefMI itself does not read \p PReg.
static bool isPredCleanAfterDef(const MachineBasicBlock &MBB,
                                MachineBasicBlock::const_iterator DefIt,
                                MCRegister PReg, const TargetRegisterInfo *TRI,
                                bool AllowSelfRead = false) {
  if (!AllowSelfRead && DefIt->readsRegister(PReg, TRI))
    return false;
  for (auto It = std::next(DefIt), End = MBB.end(); It != End; ++It) {
    if (It->isDebugInstr() || It->isMetaInstruction())
      continue;
    if (It->readsRegister(PReg, TRI) || It->killsRegister(PReg, TRI) ||
        IA64InstrInfo::instrClobbersPredReg(*It, PReg, TRI))
      return false;
  }
  return true;
}

/// Collect scratch predicates in `P6..P15` that are clobbered in immediate
/// successors of \p MBB so we prefer choosing a complement predicate that
/// IfConverter can hold live across both sides of a diamond.
static SmallSet<MCRegister, 10>
collectSuccClobberedScratchPreds(const MachineBasicBlock &MBB,
                                 const TargetRegisterInfo *TRI) {
  SmallSet<MCRegister, 10> Clobbered;
  for (const MachineBasicBlock *Succ : MBB.successors()) {
    for (const MachineInstr &MI : *Succ) {
      if (MI.isDebugInstr() || MI.isMetaInstruction())
        continue;
      for (unsigned P = IA64::P6; P <= IA64::P15; ++P) {
        MCRegister PReg(P);
        if (!Clobbered.contains(PReg) &&
            IA64InstrInfo::instrClobbersPredReg(MI, PReg, TRI))
          Clobbered.insert(PReg);
      }
      if (Clobbered.size() == 10)
        return Clobbered;
    }
  }
  return Clobbered;
}

static bool runIA64PrepareIfCvt(MachineFunction &MF) {
  // Gate off br.cloop analysis while IfConverter runs immediately after this
  // pass; IA64LoadPairOpt clears the flag once IfConverter finishes so
  // MachineBlockPlacement can analyze br.cloop and delete dead fallthroughs.
  if (auto *IA64MFI = MF.getInfo<IA64MachineFunctionInfo>())
    IA64MFI->setInIfConverter(true);

  const MachineRegisterInfo &MRI = MF.getRegInfo();
  if (!MF.getProperties().hasNoVRegs() || !MRI.tracksLiveness())
    return false;

  const IA64Subtarget &STI = MF.getSubtarget<IA64Subtarget>();
  const TargetRegisterInfo *TRI = STI.getRegisterInfo();
  bool Changed = false;

  for (MachineBasicBlock &MBB : MF) {
    if (MBB.empty() || MBB.succ_size() != 2)
      continue;

    // Collect trailing terminators in program order, matching
    // IA64InstrInfo::analyzeBranch().
    MachineBasicBlock::iterator I = MBB.getLastNonDebugInstr();
    if (I == MBB.end() || !I->isTerminator())
      continue;

    SmallVector<MachineInstr *, 4> Terms;
    while (true) {
      if (I->isDebugInstr()) {
        if (I == MBB.begin())
          break;
        --I;
        continue;
      }
      if (!I->isTerminator())
        break;
      Terms.push_back(&*I);
      if (I == MBB.begin())
        break;
      --I;
    }
    std::reverse(Terms.begin(), Terms.end());

    // Expect either `[CondBr]` or `[CondBr, UncondBr]`.
    if (Terms.empty() || Terms.size() > 2)
      continue;
    MachineInstr *CondBr = Terms[0];
    MCRegister PredReg = getCondBranchPredReg(*CondBr);
    if (!PredReg)
      continue;
    if (Terms.size() == 2 && !isUncondBranchInstr(*Terms[1]))
      continue;

    // Scan backwards from CondBr for the defining instruction of PredReg.
    auto DefIt = CondBr->getIterator();
    MachineBasicBlock *DefMBB = &MBB;
    MachineInstr *DefMI = nullptr;
    bool FoundClobberInMBB = false;
    while (DefIt != MBB.begin()) {
      --DefIt;
      if (DefIt->isDebugInstr() || DefIt->isMetaInstruction())
        continue;
      if (IA64InstrInfo::instrClobbersPredReg(*DefIt, PredReg, TRI)) {
        DefMI = &*DefIt;
        FoundClobberInMBB = true;
        break;
      }
    }

    // Cross-MBB single-predecessor compare: if PredReg is live-in to MBB from
    // a unique predecessor block whose defining dual-complement compare still
    // has a dead/p0 complement output, expose a clean scratch complement and
    // record it live-in to MBB so IfConverter can form dual-predicate diamonds.
    bool IsCrossMBB = false;
    if (!FoundClobberInMBB && MBB.pred_size() == 1 && MBB.isLiveIn(PredReg)) {
      MachineBasicBlock *PredMBB = *MBB.pred_begin();
      if (PredMBB && PredMBB != &MBB) {
        auto PIt = PredMBB->end();
        while (PIt != PredMBB->begin()) {
          --PIt;
          if (PIt->isDebugInstr() || PIt->isMetaInstruction())
            continue;
          if (IA64InstrInfo::instrClobbersPredReg(*PIt, PredReg, TRI)) {
            DefIt = PIt.getInstrIterator();
            DefMI = &*PIt;
            DefMBB = PredMBB;
            IsCrossMBB = true;
            break;
          }
        }
      }
    }
    bool IsPairedOrAndcm =
        DefMI && !IA64InstrInfo::isDualComplementCompare(*DefMI) &&
        IA64InstrInfo::isPairedOrAndcmCompare(*DefMI, TRI);
    if (!DefMI ||
        (!IA64InstrInfo::isDualComplementCompare(*DefMI) && !IsPairedOrAndcm))
      continue;

    MachineOperand &Op0 = DefMI->getOperand(0);
    MachineOperand &Op1 = DefMI->getOperand(1);
    if (!Op0.getReg().isPhysical() || !Op1.getReg().isPhysical())
      continue;

    MachineOperand *MainOp = nullptr;
    MachineOperand *OtherOp = nullptr;
    if (Op0.getReg() == PredReg) {
      MainOp = &Op0;
      OtherOp = &Op1;
    } else if (Op1.getReg() == PredReg) {
      MainOp = &Op1;
      OtherOp = &Op0;
    } else {
      continue;
    }

    if (MainOp->isDead())
      continue;

    MCRegister OtherReg = OtherOp->getReg().asMCReg();

    auto isPredCleanInMBB = [&](const MachineBasicBlock &Blk,
                                MCRegister PReg) -> bool {
      for (const MachineInstr &Cur : Blk) {
        if (Cur.isDebugInstr() || Cur.isMetaInstruction())
          continue;
        if (Cur.readsRegister(PReg, TRI) || Cur.killsRegister(PReg, TRI) ||
            IA64InstrInfo::instrClobbersPredReg(Cur, PReg, TRI))
          return false;
      }
      return true;
    };

    // If the complement output is already a live physical predicate register,
    // leave it untouched (for cross-MBB, ensure it is live-in to MBB if clean).
    if (OtherReg != IA64::P0 && OtherReg != PredReg && !OtherOp->isDead()) {
      if (IsCrossMBB && !MBB.isLiveIn(OtherReg) &&
          isPredCleanAfterDef(*DefMBB,
                              MachineBasicBlock::const_iterator(*DefIt),
                              OtherReg, TRI,
                              /*AllowSelfRead=*/IsPairedOrAndcm) &&
          isPredCleanInMBB(MBB, OtherReg)) {
        MBB.addLiveIn(OtherReg);
        ++NumDualPredsPreserved;
        Changed = true;
      }
      continue;
    }

    // Only modify dead or p0 complement outputs so live defs are never altered.
    if (OtherReg != IA64::P0 && !OtherOp->isDead())
      continue;

    LivePhysRegs LiveOut(*TRI);
    LiveOut.addLiveOuts(MBB);
    LivePhysRegs PredLiveOut(*TRI);
    if (IsCrossMBB)
      PredLiveOut.addLiveOuts(*DefMBB);

    auto isCandAvailable = [&](MCRegister Cand) -> bool {
      if (!LiveOut.available(MRI, Cand))
        return false;
      if (IsCrossMBB && !PredLiveOut.available(MRI, Cand))
        return false;
      if (!isPredCleanAfterDef(
              *DefMBB, MachineBasicBlock::const_iterator(*DefIt), Cand, TRI,
              /*AllowSelfRead=*/(IsPairedOrAndcm && Cand == OtherReg)))
        return false;
      if (IsCrossMBB && !isPredCleanInMBB(MBB, Cand))
        return false;
      return true;
    };

    // Case 1: Reuse the existing physical register if it is dead-marked,
    // non-reserved, not live-out, and untouched across its live range.
    if (OtherReg != IA64::P0 && OtherReg != PredReg && OtherOp->isDead() &&
        !MRI.isReserved(OtherReg) && isCandAvailable(OtherReg)) {
      OtherOp->setIsDead(false);
      if (IsCrossMBB && !MBB.isLiveIn(OtherReg))
        MBB.addLiveIn(OtherReg);
      ++NumDualPredsPreserved;
      Changed = true;
      continue;
    }

    // Never reallocate a fresh complement register for `or.andcm`: its second
    // output is tied to the initializing compare's complement predicate.
    if (IsPairedOrAndcm)
      continue;

    // Case 2: Allocate a free caller-saved scratch predicate in P6..P15.
    // Never touch callee-saved predicates P1..P5 / P16..P63 here.
    SmallSet<MCRegister, 10> SuccClobbered =
        collectSuccClobberedScratchPreds(MBB, TRI);
    MCRegister BestCand;
    MCRegister FallbackCand;
    for (unsigned P = IA64::P6; P <= IA64::P15; ++P) {
      MCRegister Cand(P);
      if (Cand == PredReg)
        continue;
      if (!isCandAvailable(Cand))
        continue;
      if (!SuccClobbered.contains(Cand)) {
        BestCand = Cand;
        break;
      }
      if (!FallbackCand)
        FallbackCand = Cand;
    }

    MCRegister Chosen = BestCand ? BestCand : FallbackCand;
    if (!Chosen)
      continue;

    OtherOp->setReg(Chosen);
    OtherOp->setIsDead(false);
    OtherOp->setIsRenamable(false);
    if (IsCrossMBB && !MBB.isLiveIn(Chosen))
      MBB.addLiveIn(Chosen);
    ++NumDualPredsAllocated;
    Changed = true;
  }

  return Changed;
}

namespace {

class IA64PrepareIfCvtLegacy : public MachineFunctionPass {
public:
  static char ID;

  IA64PrepareIfCvtLegacy() : MachineFunctionPass(ID) {
    initializeIA64PrepareIfCvtLegacyPass(*PassRegistry::getPassRegistry());
  }

  StringRef getPassName() const override {
    return "IA-64 Dual-Predicate If-Conversion Preparation";
  }

  MachineFunctionProperties getRequiredProperties() const override {
    return MachineFunctionProperties().setNoVRegs();
  }

  bool runOnMachineFunction(MachineFunction &MF) override {
    if (skipFunction(MF.getFunction()))
      return false;
    return runIA64PrepareIfCvt(MF);
  }
};

} // end anonymous namespace

char IA64PrepareIfCvtLegacy::ID = 0;

INITIALIZE_PASS(IA64PrepareIfCvtLegacy, "ia64-prepare-ifcvt",
                "IA-64 Dual-Predicate If-Conversion Preparation", false, false)

FunctionPass *llvm::createIA64PrepareIfCvtPass() {
  return new IA64PrepareIfCvtLegacy();
}

PreservedAnalyses
IA64PrepareIfCvtPass::run(MachineFunction &MF,
                          MachineFunctionAnalysisManager &MFAM) {
  MFPropsModifier _(*this, MF);
  if (!runIA64PrepareIfCvt(MF))
    return PreservedAnalyses::all();
  auto PA = getMachineFunctionPassPreservedAnalyses();
  PA.preserveSet<CFGAnalyses>();
  return PA;
}

//===----------------------------------------------------------------------===//
// Post-IfConverter Unused Compare Complement-Predicate Cleanup Pass
//===----------------------------------------------------------------------===//

static bool runIA64CleanupIfCvtPreds(MachineFunction &MF) {
  const MachineRegisterInfo &MRI = MF.getRegInfo();
  if (!MF.getProperties().hasNoVRegs() || !MRI.tracksLiveness())
    return false;

  const IA64Subtarget &STI = MF.getSubtarget<IA64Subtarget>();
  const IA64InstrInfo *TII = STI.getInstrInfo();
  const TargetRegisterInfo *TRI = STI.getRegisterInfo();
  bool Changed = false;

  for (MachineBasicBlock &MBB : MF) {
    LivePhysRegs LiveOut(*TRI);
    LiveOut.addLiveOuts(MBB);

    for (auto I = MBB.begin(), E = MBB.end(); I != E; ++I) {
      MachineInstr &MI = *I;
      if (!IA64InstrInfo::isDualComplementCompare(MI))
        continue;

      MachineOperand &P1 = MI.getOperand(0);
      MachineOperand &P2 = MI.getOperand(1);
      if (!P1.getReg().isPhysical() || !P2.getReg().isPhysical() ||
          P1.getReg() == IA64::P0 || P2.getReg() == IA64::P0)
        continue;

      auto isPredUnusedAfter = [&](MCRegister PReg) -> bool {
        for (auto Fwd = std::next(I); Fwd != E; ++Fwd) {
          if (Fwd->isDebugInstr() || Fwd->isMetaInstruction())
            continue;
          unsigned FwdOpc = Fwd->getOpcode();
          if (Fwd->isInlineAsm() || FwdOpc == IA64::MOV_FROM_PR ||
              FwdOpc == IA64::PSEUDO_PR_SAVE || FwdOpc == IA64::PSEUDO_GETREG)
            return false;
          if (Fwd->readsRegister(PReg, TRI))
            return false;
          if (IA64InstrInfo::isDualComplementCompare(*Fwd) &&
              (Fwd->getOperand(0).getReg() == PReg ||
               Fwd->getOperand(1).getReg() == PReg))
            return true;
          if (!TII->isPredicated(*Fwd)) {
            for (const MachineOperand &MO : Fwd->operands()) {
              if (MO.isRegMask() && MO.clobbersPhysReg(PReg))
                return true;
            }
          }
        }
        return !LiveOut.contains(PReg);
      };

      // Preserve IA-64's architectural invariant p1 != p2 by replacing at most
      // one unused predicate target with p0.
      if (P1.isDead() || isPredUnusedAfter(P1.getReg().asMCReg())) {
        P1.setReg(IA64::P0);
        P1.setIsDead(true);
        P1.setIsRenamable(false);
        ++NumUnusedPredsCleaned;
        Changed = true;
      } else if (P2.isDead() || isPredUnusedAfter(P2.getReg().asMCReg())) {
        P2.setReg(IA64::P0);
        P2.setIsDead(true);
        P2.setIsRenamable(false);
        ++NumUnusedPredsCleaned;
        Changed = true;
      }
    }
  }

  return Changed;
}

namespace {

class IA64CleanupIfCvtPredsLegacy : public MachineFunctionPass {
public:
  static char ID;

  IA64CleanupIfCvtPredsLegacy() : MachineFunctionPass(ID) {
    initializeIA64CleanupIfCvtPredsLegacyPass(
        *PassRegistry::getPassRegistry());
  }

  StringRef getPassName() const override {
    return "IA-64 Post-IfConverter Unused Predicate Cleanup";
  }

  MachineFunctionProperties getRequiredProperties() const override {
    return MachineFunctionProperties().setNoVRegs();
  }

  bool runOnMachineFunction(MachineFunction &MF) override {
    if (skipFunction(MF.getFunction()))
      return false;
    return runIA64CleanupIfCvtPreds(MF);
  }
};

} // end anonymous namespace

char IA64CleanupIfCvtPredsLegacy::ID = 0;

INITIALIZE_PASS(IA64CleanupIfCvtPredsLegacy, "ia64-cleanup-ifcvt-preds",
                "IA-64 Post-IfConverter Unused Predicate Cleanup", false, false)

FunctionPass *llvm::createIA64CleanupIfCvtPredsPass() {
  return new IA64CleanupIfCvtPredsLegacy();
}

PreservedAnalyses
IA64CleanupIfCvtPredsPass::run(MachineFunction &MF,
                               MachineFunctionAnalysisManager &MFAM) {
  MFPropsModifier _(*this, MF);
  if (!runIA64CleanupIfCvtPreds(MF))
    return PreservedAnalyses::all();
  auto PA = getMachineFunctionPassPreservedAnalyses();
  PA.preserveSet<CFGAnalyses>();
  return PA;
}
