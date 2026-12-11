//===- PredicatedPromotion.cpp - Post-IfCvt predicate promotion pass ------===//
//
// Part of the LLVM Project, under the Apache License v2.0 with LLVM Exceptions.
// See https://llvm.org/LICENSE.txt for license information.
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
//
//===----------------------------------------------------------------------===//
//
// Generic post-RA, post-IfConversion pass performing intra-MBB Type-1 predicate
// promotion and mutually-exclusive instruction merging to break compare-to-use
// dependences and unlock wider parallel issue.
//
// Strictly a no-op unless opted in via
// TargetInstrInfo::getHyperblockConfig(MF).EnablePredPromotion.
//
//===----------------------------------------------------------------------===//

#include "llvm/CodeGen/PredicatedPromotion.h"
#include "llvm/ADT/SmallVector.h"
#include "llvm/ADT/Statistic.h"
#include "llvm/CodeGen/LivePhysRegs.h"
#include "llvm/CodeGen/MFPropsModifier.h"
#include "llvm/CodeGen/MachineBasicBlock.h"
#include "llvm/CodeGen/MachineFunction.h"
#include "llvm/CodeGen/MachineFunctionPass.h"
#include "llvm/CodeGen/MachineInstr.h"
#include "llvm/CodeGen/MachineOperand.h"
#include "llvm/CodeGen/MachinePassManager.h"
#include "llvm/CodeGen/MachineRegisterInfo.h"
#include "llvm/CodeGen/Passes.h"
#include "llvm/CodeGen/TargetInstrInfo.h"
#include "llvm/CodeGen/TargetRegisterInfo.h"
#include "llvm/CodeGen/TargetSubtargetInfo.h"
#include "llvm/InitializePasses.h"
#include "llvm/Pass.h"
#include "llvm/Support/CommandLine.h"
#include "llvm/Support/Debug.h"
#include "llvm/Support/raw_ostream.h"

using namespace llvm;

#define DEBUG_TYPE "predicated-promotion"

STATISTIC(NumInstrsPromoted,
          "Number of predicated instructions promoted to parent/unconditional");
STATISTIC(NumInstrsMerged,
          "Number of mutually-exclusive duplicate instructions merged");

static cl::opt<bool> DisablePredicatedPromotion(
    "disable-predicated-promotion", cl::Hidden, cl::init(false),
    cl::desc("Disable generic post-IfConversion predicate promotion"));

static cl::opt<bool> ForcePredicatedPromotion(
    "force-predicated-promotion", cl::Hidden, cl::init(false),
    cl::desc("Force-enable generic post-IfConversion predicate promotion"));

namespace {

bool isRegOrAliasLive(const LivePhysRegs &LPR, MCRegister Reg,
                      const TargetRegisterInfo *TRI) {
  for (MCRegAliasIterator R(Reg, TRI, true); R.isValid(); ++R) {
    if (LPR.contains(*R))
      return true;
  }
  return false;
}

bool readsRegOtherThanPredTie(const MachineInstr &MI, MCRegister Reg,
                              const TargetRegisterInfo *TRI) {
  for (unsigned I = 0, E = MI.getNumExplicitOperands(); I < E; ++I) {
    const MachineOperand &MO = MI.getOperand(I);
    if (MO.isReg() && MO.isUse() && MO.getReg().isPhysical() &&
        TRI->regsOverlap(MO.getReg(), Reg))
      return true;
  }
  for (MCPhysReg ImpUse : MI.getDesc().implicit_uses()) {
    if (TRI->regsOverlap(ImpUse, Reg))
      return true;
  }
  return false;
}

bool modifiesAnyPredReg(const MachineInstr &MI, ArrayRef<MachineOperand> Pred,
                        const TargetRegisterInfo *TRI) {
  for (const MachineOperand &MO : Pred) {
    if (MO.isReg() && MO.getReg().isPhysical() &&
        !TRI->isConstantPhysReg(MO.getReg()) &&
        MI.modifiesRegister(MO.getReg(), TRI))
      return true;
  }
  return false;
}

/// Find the reaching intra-MBB instruction defining the guard predicate
/// register of \p CurPred, returning nullptr if live-in or clobbered opaquely.
MachineInstr *findReachingPredDef(MachineBasicBlock &MBB,
                                  MachineBasicBlock::iterator MI,
                                  ArrayRef<MachineOperand> CurPred,
                                  const TargetRegisterInfo *TRI) {
  MCRegister PredReg;
  for (const MachineOperand &MO : CurPred) {
    if (MO.isReg() && MO.getReg().isPhysical() &&
        !TRI->isConstantPhysReg(MO.getReg())) {
      PredReg = MO.getReg().asMCReg();
      break;
    }
  }
  if (!PredReg)
    return nullptr;

  auto It = MI;
  while (It != MBB.begin()) {
    --It;
    if (It->isDebugInstr() || It->isMetaInstruction() || It->isPosition())
      continue;
    if (It->definesRegister(PredReg, TRI))
      return &*It;
    if (It->modifiesRegister(PredReg, TRI))
      return nullptr;
  }
  return nullptr;
}

bool isEligibleCandidate(const MachineInstr &MI) {
  if (MI.isDebugInstr() || MI.isMetaInstruction() || MI.isPosition() ||
      MI.isBundle() || MI.isBranch() || MI.isCall() || MI.isReturn() ||
      MI.isTerminator() || MI.isInlineAsm() || MI.mayStore() ||
      MI.hasUnmodeledSideEffects() || MI.hasOrderedMemoryRef() ||
      MI.getFlag(MachineInstr::FrameSetup) ||
      MI.getFlag(MachineInstr::FrameDestroy))
    return false;
  return true;
}

/// Return true if MI1 and MI2 perform the exact same operation on identical
/// non-predicate explicit operands and compatible flags/memory operands.
bool haveIdenticalNonPredOps(const MachineInstr &MI1, const MachineInstr &MI2) {
  if (MI1.getOpcode() != MI2.getOpcode())
    return false;
  if (MI1.getFlags() != MI2.getFlags())
    return false;
  if (MI1.getNumExplicitOperands() != MI2.getNumExplicitOperands())
    return false;
  if (MI1.mayLoad() || MI2.mayLoad() || MI1.getNumMemOperands() != 0 ||
      MI2.getNumMemOperands() != 0)
    return false;
  const MCInstrDesc &Desc = MI1.getDesc();
  for (unsigned I = 0, E = MI1.getNumExplicitOperands(); I < E; ++I) {
    if (I < Desc.getNumOperands() && Desc.operands()[I].isPredicate())
      continue;
    const MachineOperand &O1 = MI1.getOperand(I);
    const MachineOperand &O2 = MI2.getOperand(I);
    if (!O1.isIdenticalTo(O2)) {
      if (O1.isReg() && O2.isReg() && O1.getReg() == O2.getReg() &&
          O1.getSubReg() == O2.getSubReg() && O1.isDef() == O2.isDef() &&
          O1.isUndef() == O2.isUndef())
        continue;
      return false;
    }
  }
  return true;
}

class PredicatedPromotionImpl {
  const TargetInstrInfo *TII = nullptr;
  const TargetRegisterInfo *TRI = nullptr;
  const MachineRegisterInfo *MRI = nullptr;

  bool hasPredicatedDefOfUseBefore(MachineBasicBlock &MBB,
                                   MachineBasicBlock::iterator MI,
                                   ArrayRef<MCRegister> Uses) const {
    if (Uses.empty())
      return false;
    for (auto It = MBB.begin(); It != MI; ++It) {
      if (It->isDebugInstr() || It->isMetaInstruction() || It->isPosition())
        continue;
      if (!TII->isPredicated(*It))
        continue;
      for (MCRegister U : Uses) {
        if (It->modifiesRegister(U, TRI))
          return true;
      }
    }
    return false;
  }

  bool isDefDeadOnAltPath(MachineBasicBlock &MBB,
                          MachineBasicBlock::iterator MI, MCRegister DefReg,
                          ArrayRef<MachineOperand> CurPred,
                          bool HasUncondIntraMBBDefP,
                          const LivePhysRegs &LiveIn,
                          const LivePhysRegs &LiveOut) const {
    // Fast path: if DefReg is not live-in to MBB and not modified anywhere
    // before MI in MBB, it carries no architectural value prior to MI.
    if (!isRegOrAliasLive(LiveIn, DefReg, TRI)) {
      bool ModBefore = false;
      for (auto Back = MI; Back != MBB.begin();) {
        --Back;
        if (Back->isDebugInstr() || Back->isMetaInstruction() ||
            Back->isPosition())
          continue;
        if (Back->modifiesRegister(DefReg, TRI)) {
          ModBefore = true;
          break;
        }
      }
      if (!ModBefore)
        return true;
    }

    // Forward proof: verify no path with !CurPred can ever observe the pre-MI
    // value of DefReg after MI.
    bool PredClobbered = false;
    for (auto Fwd = std::next(MI), E = MBB.end(); Fwd != E; ++Fwd) {
      if (Fwd->isDebugInstr() || Fwd->isMetaInstruction() || Fwd->isPosition())
        continue;

      // Control-flow / opaque barriers (especially predicated returns, which
      // implicitly preserve callee-saved registers without listing them as
      // operands) stop forward deadness proofs conservatively.
      if (Fwd->isReturn() || Fwd->isBranch() || Fwd->isTerminator() ||
          Fwd->isCall() || Fwd->isInlineAsm())
        return false;

      SmallVector<MachineOperand, 4> FwdPred;
      bool FwdIsPred = TII->extractInstrPredicate(*Fwd, FwdPred);

      // If a complementary predicated instruction (from the same unconditional
      // dual-complement predicate def so CurPred || FwdPred == true)
      // overwrites DefReg without reading it, the pre-MI value is killed on
      // the !CurPred path.
      if (!PredClobbered && HasUncondIntraMBBDefP && FwdIsPred &&
          Fwd->definesRegister(DefReg, TRI) &&
          !readsRegOtherThanPredTie(*Fwd, DefReg, TRI) &&
          TII->arePredicatesMutuallyExclusive(CurPred, FwdPred, MBB, Fwd)) {
        return true;
      }

      if (Fwd->readsRegister(DefReg, TRI)) {
        // Reads guarded by a predicate subsumed by CurPred only execute when
        // CurPred is true (so they observe MI's new value, never the old one).
        if (!PredClobbered && FwdIsPred &&
            TII->SubsumesPredicate(CurPred, FwdPred)) {
          // Safe read on the CurPred path.
        } else {
          return false;
        }
      }

      if (!FwdIsPred && !TII->isPredicated(*Fwd) &&
          Fwd->definesRegister(DefReg, TRI) &&
          !Fwd->readsRegister(DefReg, TRI))
        return true;

      if (modifiesAnyPredReg(*Fwd, CurPred, TRI))
        PredClobbered = true;
    }

    return !isRegOrAliasLive(LiveOut, DefReg, TRI);
  }

  bool promoteInBlock(MachineBasicBlock &MBB) {
    LivePhysRegs LiveIn(*TRI);
    LiveIn.addLiveIns(MBB);
    LivePhysRegs LiveOut(*TRI);
    LiveOut.addLiveOuts(MBB);

    bool Changed = false;
    for (auto It = MBB.begin(), E = MBB.end(); It != E; ++It) {
      MachineInstr &MI = *It;
      if (!isEligibleCandidate(MI))
        continue;

      SmallVector<MachineOperand, 4> CurPred;
      if (!TII->extractInstrPredicate(MI, CurPred))
        continue;

      SmallVector<MCRegister, 4> Defs;
      SmallVector<MCRegister, 4> Uses;
      bool HasBadOp = false;
      const MCInstrDesc &Desc = MI.getDesc();
      for (unsigned OpI = 0, OpE = MI.getNumOperands(); OpI < OpE; ++OpI) {
        const MachineOperand &MO = MI.getOperand(OpI);
        if (MO.isRegMask()) {
          HasBadOp = true;
          break;
        }
        if (!MO.isReg())
          continue;
        Register Reg = MO.getReg();
        if (!Reg || !Reg.isPhysical())
          continue;
        bool IsPredOp =
            OpI < Desc.getNumOperands() && Desc.operands()[OpI].isPredicate();
        if (MO.isDef()) {
          if (TRI->isConstantPhysReg(Reg))
            continue;
          if (MRI->isReserved(Reg)) {
            HasBadOp = true;
            break;
          }
          Defs.push_back(Reg.asMCReg());
        } else if (!IsPredOp) {
          if (MO.isUndef()) {
            HasBadOp = true;
            break;
          }
          if (!TRI->isConstantPhysReg(Reg))
            Uses.push_back(Reg.asMCReg());
        }
      }
      if (Defs.empty() || HasBadOp)
        continue;

      // Never promote a load whose address/source register was conditionally
      // computed by a predicated instruction in this block.
      if (MI.mayLoad() && hasPredicatedDefOfUseBefore(MBB, It, Uses))
        continue;

      // Reject if MI reads any of its own defined registers (including
      // implicit-use ties inserted for values live on the alternate path).
      bool ReadsOwnDef = false;
      for (MCRegister D : Defs) {
        if (MI.readsRegister(D, TRI)) {
          ReadsOwnDef = true;
          break;
        }
      }
      if (ReadsOwnDef)
        continue;

      // Promote strictly to unpredicated execution (`NewPred = {}`) so we
      // never risk dropping execution under a non-`.unc` predicated compare.
      // Only treat intra-MBB mutually-exclusive complements as exhaustive
      // (`CurPred || FwdPred == true`) when DefP itself is unpredicated.
      MachineInstr *DefP = findReachingPredDef(MBB, It, CurPred, TRI);
      bool HasUncondDefP = (DefP != nullptr && !TII->isPredicated(*DefP));

      SmallVector<MachineOperand, 4> EmptyPred;
      if (!TII->canPromotePredicatedInstr(MI, CurPred, EmptyPred))
        continue;

      bool AllDefsSafe = true;
      for (MCRegister D : Defs) {
        if (!isDefDeadOnAltPath(MBB, It, D, CurPred, HasUncondDefP, LiveIn,
                                LiveOut)) {
          AllDefsSafe = false;
          break;
        }
      }
      if (!AllDefsSafe)
        continue;

      LLVM_DEBUG(dbgs() << "PredicatedPromotion: promoting " << MI);
      if (TII->promotePredicatedInstr(MI, EmptyPred)) {
        ++NumInstrsPromoted;
        Changed = true;
      }
    }
    return Changed;
  }

  bool mergeMutuallyExclusiveInBlock(MachineBasicBlock &MBB) {
    bool Changed = false;
    constexpr unsigned LookaheadWindow = 16;

    for (auto It1 = MBB.begin(); It1 != MBB.end(); ++It1) {
      MachineInstr &MI1 = *It1;
      if (!isEligibleCandidate(MI1) || MI1.mayLoad())
        continue;

      SmallVector<MachineOperand, 4> Pred1;
      if (!TII->extractInstrPredicate(MI1, Pred1))
        continue;

      // Require an unconditional intra-MBB dual-complement predicate def so
      // Pred1 || Pred2 == true (safe to merge into a single unpredicated op).
      MachineInstr *DefP = findReachingPredDef(MBB, It1, Pred1, TRI);
      if (!DefP || TII->isPredicated(*DefP))
        continue;

      SmallVector<MachineOperand, 4> EmptyPred;
      if (!TII->canPromotePredicatedInstr(MI1, Pred1, EmptyPred))
        continue;

      SmallVector<MCRegister, 4> Defs;
      SmallVector<MCRegister, 4> Uses;
      bool HasBadOp = false;
      const MCInstrDesc &Desc1 = MI1.getDesc();
      for (unsigned I = 0, E = MI1.getNumOperands(); I < E; ++I) {
        const MachineOperand &MO = MI1.getOperand(I);
        if (MO.isRegMask()) {
          HasBadOp = true;
          break;
        }
        if (!MO.isReg() || !MO.getReg().isPhysical())
          continue;
        bool IsPredOp =
            I < Desc1.getNumOperands() && Desc1.operands()[I].isPredicate();
        if (IsPredOp)
          continue;
        Register R = MO.getReg();
        if (MO.isDef()) {
          if (TRI->isConstantPhysReg(R))
            continue;
          if (MRI->isReserved(R)) {
            HasBadOp = true;
            break;
          }
          Defs.push_back(R.asMCReg());
        } else if (!TRI->isConstantPhysReg(R)) {
          Uses.push_back(R.asMCReg());
        }
      }
      if (Defs.empty() || HasBadOp)
        continue;

      unsigned Steps = 0;
      auto It2 = std::next(It1);
      while (It2 != MBB.end() && Steps < LookaheadWindow) {
        MachineInstr &MI2 = *It2;
        if (MI2.isDebugInstr() || MI2.isMetaInstruction() || MI2.isPosition()) {
          ++It2;
          continue;
        }
        ++Steps;

        SmallVector<MachineOperand, 4> Pred2;
        if (isEligibleCandidate(MI2) && haveIdenticalNonPredOps(MI1, MI2) &&
            TII->extractInstrPredicate(MI2, Pred2) &&
            TII->canPromotePredicatedInstr(MI2, Pred2, EmptyPred) &&
            TII->arePredicatesMutuallyExclusive(Pred1, Pred2, MBB, It2)) {
          LLVM_DEBUG(dbgs() << "PredicatedPromotion: merging\n  " << MI1
                            << "  " << MI2);
          if (TII->promotePredicatedInstr(MI1, EmptyPred)) {
            MI2.eraseFromParent();
            ++NumInstrsMerged;
            Changed = true;
          }
          break;
        }

        // Stop scanning if an intervening instruction interferes with MI1's
        // operands, predicates, or control flow.
        bool Hazard = MI2.isCall() || MI2.isReturn() || MI2.isBranch() ||
                      MI2.isTerminator() || MI2.isInlineAsm() ||
                      MI2.hasUnmodeledSideEffects() ||
                      modifiesAnyPredReg(MI2, Pred1, TRI);
        for (MCRegister U : Uses) {
          if (Hazard || MI2.modifiesRegister(U, TRI)) {
            Hazard = true;
            break;
          }
        }
        for (MCRegister D : Defs) {
          if (Hazard || MI2.readsRegister(D, TRI) ||
              MI2.modifiesRegister(D, TRI)) {
            Hazard = true;
            break;
          }
        }
        if (Hazard)
          break;
        ++It2;
      }
    }

    return Changed;
  }

public:
  bool run(MachineFunction &MF) {
    if (DisablePredicatedPromotion || MF.empty())
      return false;
    if (!MF.getProperties().hasNoVRegs() || !MF.getRegInfo().tracksLiveness())
      return false;

    const TargetSubtargetInfo &ST = MF.getSubtarget();
    TII = ST.getInstrInfo();
    TRI = ST.getRegisterInfo();
    MRI = &MF.getRegInfo();
    if (!TII || !TRI)
      return false;

    TargetInstrInfo::HyperblockConfig Cfg = TII->getHyperblockConfig(MF);
    if (!ForcePredicatedPromotion && (!Cfg.Enabled || !Cfg.EnablePredPromotion))
      return false;

    bool Changed = false;
    for (MachineBasicBlock &MBB : MF) {
      if (MBB.empty())
        continue;
      bool MBBChanged = false;
      MBBChanged |= promoteInBlock(MBB);
      MBBChanged |= mergeMutuallyExclusiveInBlock(MBB);
      if (MBBChanged) {
        recomputeLivenessFlags(MBB);
        Changed = true;
      }
    }
    return Changed;
  }
};

class PredicatedPromotionLegacy : public MachineFunctionPass {
public:
  static char ID;

  PredicatedPromotionLegacy() : MachineFunctionPass(ID) {
    initializePredicatedPromotionLegacyPass(*PassRegistry::getPassRegistry());
  }

  StringRef getPassName() const override {
    return "Post-IfConversion Predicate Promotion";
  }

  MachineFunctionProperties getRequiredProperties() const override {
    return MachineFunctionProperties().setNoVRegs();
  }

  void getAnalysisUsage(AnalysisUsage &AU) const override {
    AU.setPreservesCFG();
    MachineFunctionPass::getAnalysisUsage(AU);
  }

  bool runOnMachineFunction(MachineFunction &MF) override {
    if (skipFunction(MF.getFunction()))
      return false;
    PredicatedPromotionImpl Impl;
    return Impl.run(MF);
  }
};

} // end anonymous namespace

char PredicatedPromotionLegacy::ID = 0;
char &llvm::PredicatedPromotionLegacyID = PredicatedPromotionLegacy::ID;

INITIALIZE_PASS(PredicatedPromotionLegacy, DEBUG_TYPE,
                "Post-IfConversion Predicate Promotion", false, false)

PreservedAnalyses
PredicatedPromotionPass::run(MachineFunction &MF,
                             MachineFunctionAnalysisManager &MFAM) {
  MFPropsModifier _(*this, MF);
  PredicatedPromotionImpl Impl;
  if (!Impl.run(MF))
    return PreservedAnalyses::all();
  auto PA = getMachineFunctionPassPreservedAnalyses();
  PA.preserveSet<CFGAnalyses>();
  return PA;
}
