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
#include "MCTargetDesc/IA64BaseInfo.h"
#include "llvm/ADT/SmallSet.h"
#include "llvm/ADT/SmallVector.h"
#include "llvm/ADT/Statistic.h"
#include "llvm/CodeGen/LivePhysRegs.h"
#include "llvm/CodeGen/MFPropsModifier.h"
#include "llvm/CodeGen/MachineBasicBlock.h"
#include "llvm/CodeGen/MachineFrameInfo.h"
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

using namespace llvm;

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
  } else if (IA64::isDirectBrCond(MI.getDesc().TSFlags)) {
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
  return (Opc == IA64::PSEUDO_BR || Opc == IA64::BR_UNCOND_SPTK_FEW) &&
         MI.getNumOperands() >= 1 && MI.getOperand(0).isMBB();
}

/// Return true if no instruction in `(DefIt, MBB.end())` reads, kills, or
/// clobbers \p PReg, and \p DefMI itself does not read \p PReg.
static bool isPredCleanAfterDef(const MachineBasicBlock &MBB,
                                MachineBasicBlock::const_iterator DefIt,
                                MCRegister PReg, const IA64InstrInfo &TII,
                                const TargetRegisterInfo *TRI) {
  if (DefIt->readsRegister(PReg, TRI))
    return false;
  for (auto It = std::next(DefIt), End = MBB.end(); It != End; ++It) {
    if (It->isDebugInstr() || It->isMetaInstruction())
      continue;
    if (TII.isPredicateBarrier(*It) || It->readsRegister(PReg, TRI) ||
        It->killsRegister(PReg, TRI) ||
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

/// Return true if any immediate successor of \p MBB contains a predicable call.
static bool succHasPredicableCall(const MachineBasicBlock &MBB,
                                  const IA64InstrInfo &TII) {
  for (const MachineBasicBlock *Succ : MBB.successors()) {
    for (const MachineInstr &MI : *Succ) {
      if (TII.isCallPredicable(MI))
        return true;
    }
  }
  return false;
}

/// Collect callee-saved predicate registers that are already saved in \p MF's
/// prologue/epilogue CalleeSavedInfo (never returns unsaved CSR predicates).
static SmallVector<MCRegister, 8>
collectSavedCSRPreds(const MachineFunction &MF, const IA64InstrInfo &TII) {
  SmallVector<MCRegister, 8> Saved;
  const MachineFrameInfo &MFI = MF.getFrameInfo();
  if (!MFI.isCalleeSavedInfoValid())
    return Saved;
  const auto *IA64MFI = MF.getInfo<IA64MachineFunctionInfo>();
  if (!IA64MFI || !IA64MFI->getNeedsPrSave())
    return Saved;
  for (const CalleeSavedInfo &CS : MFI.getCalleeSavedInfo()) {
    MCRegister Reg = CS.getReg();
    if (TII.isPredRegCalleeSaved(MF, Reg) && !llvm::is_contained(Saved, Reg))
      Saved.push_back(Reg);
  }
  return Saved;
}

static bool isPredUsedOrClobberedInSuccs(const MachineBasicBlock &MBB,
                                         MCRegister PReg,
                                         const IA64InstrInfo &TII,
                                         const TargetRegisterInfo *TRI) {
  for (const MachineBasicBlock *Succ : MBB.successors()) {
    if (Succ->isLiveIn(PReg))
      return true;
    for (const MachineInstr &MI : *Succ) {
      if (MI.isDebugInstr() || MI.isMetaInstruction())
        continue;
      if (TII.isPredicateBarrier(MI) || MI.readsRegister(PReg, TRI) ||
          IA64InstrInfo::instrClobbersPredReg(MI, PReg, TRI))
        return true;
    }
  }
  return false;
}

static bool runIA64PrepareIfCvt(MachineFunction &MF) {
  const MachineRegisterInfo &MRI = MF.getRegInfo();
  if (!MF.getProperties().hasNoVRegs() || !MRI.tracksLiveness())
    return false;

  const IA64Subtarget &STI = MF.getSubtarget<IA64Subtarget>();
  const IA64InstrInfo &TII = *STI.getInstrInfo();
  const TargetRegisterInfo *TRI = STI.getRegisterInfo();
  const SmallVector<MCRegister, 8> SavedCSRPreds =
      collectSavedCSRPreds(MF, TII);
  bool Changed = false;

  // Step 0: Expand SSA-safe single-target parallel compare pseudos into native
  // `cmp.*.or` / `cmp.*.and` / `tbit.*.or` / `tbit.*.and` so IfConverter,
  // MachinePredicateAnalysis, and MachinePredicateRenamer see real hardware
  // parallel compares.
  for (MachineBasicBlock &MBB : MF) {
    for (auto It = MBB.begin(), End = MBB.end(); It != End;) {
      MachineInstr &MI = *It++;
      if (IA64InstrInfo::isParallelCmpPseudo(MI.getOpcode()))
        Changed |= TII.expandParallelCmpPseudo(MI);
    }
  }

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
    // Also recognize a pure ParCmpOr / ParCmpAnd chain `(PredReg, p0)` anchored
    // by a dual-complement compare when MBB has a small diamond/triangle
    // successor so IfConverter can form dual-predicate diamonds on compound
    // `&&` / `||` conditions.
    auto DefIt = CondBr->getIterator();
    MachineInstr *DefMI = nullptr;
    SmallVector<MachineInstr *, 8> ParChain;
    IA64::ParallelCmpKind ChainKind = IA64::ParCmpNone;
    auto isSmallDiamondCandidate = [&]() -> bool {
      for (const MachineBasicBlock *Succ : MBB.successors()) {
        if (Succ->pred_size() == 1 && Succ->size() <= 16 && !Succ->isEHPad())
          return true;
      }
      return false;
    };
    while (DefIt != MBB.begin()) {
      --DefIt;
      if (DefIt->isDebugInstr() || DefIt->isMetaInstruction())
        continue;
      if (!IA64InstrInfo::instrClobbersPredReg(*DefIt, PredReg, TRI))
        continue;
      IA64::ParallelCmpKind PK =
          IA64::getParallelCmpKind(DefIt->getDesc().TSFlags);
      if ((PK == IA64::ParCmpOr || PK == IA64::ParCmpAnd) &&
          DefIt->getNumOperands() >= 4 && DefIt->getOperand(0).isReg() &&
          DefIt->getOperand(1).isReg() &&
          DefIt->getOperand(0).getReg() == PredReg &&
          DefIt->getOperand(1).getReg() == IA64::P0 &&
          (ChainKind == IA64::ParCmpNone || ChainKind == PK)) {
        if (ChainKind == IA64::ParCmpNone && !isSmallDiamondCandidate())
          break;
        ChainKind = PK;
        ParChain.push_back(&*DefIt);
        continue;
      }
      DefMI = &*DefIt;
      break;
    }
    if (!DefMI || !IA64InstrInfo::isDualComplementCompare(*DefMI))
      continue;
    if (!ParChain.empty()) {
      // Ensure every step in the parallel chain can upgrade cleanly to
      // `.or.andcm` BEFORE any mutation (atomic all-or-nothing), and under
      // control speculation reject upgrading `ParCmpAnd` ops reading non-r0
      // GRs because `.and` clears on NaT whereas `.or.andcm` leaves targets
      // unchanged (Intel SDM Vol. 3 Table 2-15).
      if (DefMI->getOperand(0).isDead() && DefMI->getOperand(0).getReg() == PredReg)
        continue;
      if (DefMI->getOperand(1).isDead() && DefMI->getOperand(1).getReg() == PredReg)
        continue;
      const auto *IA64MFI = MF.getInfo<IA64MachineFunctionInfo>();
      const bool HasSpecGR = IA64MFI && IA64MFI->getHasControlSpecGRLoads();
      bool CanUpgradeAll = true;
      for (const MachineInstr *ParMI : ParChain) {
        if (!TII.canUpgradeSinglePredParCmpToOrAndCm(*ParMI, PredReg)) {
          CanUpgradeAll = false;
          break;
        }
        if (HasSpecGR && ChainKind == IA64::ParCmpAnd) {
          unsigned POpc = ParMI->getOpcode();
          if (POpc != IA64::TNAT_Z_AND && POpc != IA64::TNAT_NZ_AND &&
              POpc != IA64::TF_Z_AND && POpc != IA64::TF_NZ_AND) {
            for (unsigned I = 2, E = ParMI->getNumOperands(); I < E; ++I) {
              const MachineOperand &MO = ParMI->getOperand(I);
              if (MO.isReg() && !MO.isDef() && !MO.isImplicit() &&
                  MO.getReg().isPhysical() &&
                  IA64::GRRegClass.contains(MO.getReg()) &&
                  MO.getReg() != IA64::R0) {
                CanUpgradeAll = false;
                break;
              }
            }
          }
          if (!CanUpgradeAll)
            break;
        }
      }
      if (!CanUpgradeAll)
        continue;
    }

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

    // If the complement output is already a live physical predicate register,
    // leave it untouched (for non-parallel chains; parallel chains cannot share
    // an already-live complement without upgrading every step).
    if (OtherReg != IA64::P0 && OtherReg != PredReg && !OtherOp->isDead())
      continue;

    // Only modify dead or p0 complement outputs so live defs are never altered.
    if (OtherReg != IA64::P0 && !OtherOp->isDead())
      continue;

    auto commitUpgradeParChain = [&](MCRegister Comp) -> bool {
      if (ParChain.empty())
        return true;
      for (const MachineInstr *ParMI : ParChain) {
        if (!TII.canUpgradeSinglePredParCmpToOrAndCm(*ParMI, PredReg))
          return false;
      }
      for (MachineInstr *ParMI : ParChain) {
        bool OK = TII.upgradeSinglePredParCmpToOrAndCm(*ParMI, PredReg, Comp);
        assert(OK && "Pre-validated parallel compare upgrade must succeed");
        (void)OK;
      }
      return true;
    };

    LivePhysRegs LiveOut(*TRI);
    LiveOut.addLiveOuts(MBB);

    // When a successor contains a predicable call and this function already
    // saves callee-saved predicates in CSI, prefer an already-saved free CSR
    // predicate for the complement so it survives a predicated call across
    // arms. Never touch unsaved CSR predicates.
    const bool SuccHasCall =
        !SavedCSRPreds.empty() && succHasPredicableCall(MBB, TII);
    if (SuccHasCall) {
      MCRegister ChosenCSR;
      for (MCRegister Cand : SavedCSRPreds) {
        if (Cand == PredReg)
          continue;
        if (!LiveOut.available(MRI, Cand))
          continue;
        if (!isPredCleanAfterDef(MBB, MachineBasicBlock::const_iterator(*DefIt),
                                 Cand, TII, TRI))
          continue;
        if (isPredUsedOrClobberedInSuccs(MBB, Cand, TII, TRI))
          continue;
        ChosenCSR = Cand;
        break;
      }
      if (ChosenCSR && commitUpgradeParChain(ChosenCSR)) {
        OtherOp->setReg(ChosenCSR);
        OtherOp->setIsDead(false);
        OtherOp->setIsRenamable(false);
        ++NumDualPredsAllocated;
        Changed = true;
        continue;
      }
    }

    // Case 1: Reuse the existing physical register if it is dead-marked,
    // non-reserved, not live-out, and untouched in (DefMI, MBB.end()).
    if (OtherReg != IA64::P0 && OtherReg != PredReg && OtherOp->isDead() &&
        !MRI.isReserved(OtherReg) && !LiveOut.contains(OtherReg) &&
        isPredCleanAfterDef(MBB, MachineBasicBlock::const_iterator(*DefIt),
                            OtherReg, TII, TRI) &&
        commitUpgradeParChain(OtherReg)) {
      OtherOp->setIsDead(false);
      ++NumDualPredsPreserved;
      Changed = true;
      continue;
    }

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
      if (!LiveOut.available(MRI, Cand))
        continue;
      if (!isPredCleanAfterDef(MBB, MachineBasicBlock::const_iterator(*DefIt),
                               Cand, TII, TRI))
        continue;
      if (!SuccClobbered.contains(Cand)) {
        BestCand = Cand;
        break;
      }
      if (!FallbackCand)
        FallbackCand = Cand;
    }

    MCRegister Chosen = BestCand ? BestCand : FallbackCand;
    if (!Chosen || !commitUpgradeParChain(Chosen))
      continue;

    OtherOp->setReg(Chosen);
    OtherOp->setIsDead(false);
    OtherOp->setIsRenamable(false);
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

  void getAnalysisUsage(AnalysisUsage &AU) const override {
    AU.setPreservesCFG();
    MachineFunctionPass::getAnalysisUsage(AU);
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
