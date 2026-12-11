//===-- IA64RotatingSWP.cpp - IA-64 Rotating-Register br.ctop SWP ---------===//
//
// Part of the LLVM Project, under the Apache License v2.0 with LLVM Exceptions.
// See https://llvm.org/LICENSE.txt for license information.
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
//
//===----------------------------------------------------------------------===//
//
// Implements IA-64 (Intel Itanium) rotating-register software pipelining using
// hardware modulo-scheduled counted loops (`br.ctop`, `ar.ec`, `pr.rot`,
// `clrrrb`, and `alloc ... sor`).
//
// Architecture overview (Intel Itanium SDM Vol. 2 §4.5, Vol. 3 `br.ctop`):
//  - On IA-64, rotating GRs occupy `r32 .. r(32 + sor*8 - 1)`, rotating FRs
//    occupy `f32 .. f127` (always rotating on `br.ctop`), and rotating PRs
//    occupy `p16 .. p63` (always rotating on `br.ctop`).
//  - Pre-loop setup: `ar.lc` already holds `TripCount - 1` (>= 0); we emit
//    `clrrrb ;; mov pr.rot = 0x10000 ; mov.i ar.ec = NumStages` to clear RRB,
//    seed stage-0 predicate `p16 = 1` (`p17..p63 = 0`), and set epilog count.
//  - Kernel body: each instruction at stage `s` is predicated on `p(16 + s)`
//    (or a rotating `.unc` compare predicate derived from an earlier stage),
//    with cross-stage temporary values mapped to disjoint rotating register
//    slices so all pipeline stages execute in parallel without prolog/epilog
//    blocks or remainder loops.
//  - RSE coordination: `analyzeIA64RotatingSWPFunction` is queried by
//    `IA64RSEFrameFinalizer` before `alloc` emission so static stacked locals
//    and evacuated incoming arguments are placed at `>= r(32 + sor*8)` and
//    callee-saved `pr` is preserved across the function.
//
//===----------------------------------------------------------------------===//

#include "IA64.h"
#include "IA64InstrInfo.h"
#include "IA64MachineFunctionInfo.h"
#include "IA64RegisterInfo.h"
#include "IA64Subtarget.h"
#include "MCTargetDesc/IA64BaseInfo.h"
#include "llvm/ADT/DenseMap.h"
#include "llvm/ADT/DenseSet.h"
#include "llvm/ADT/STLExtras.h"
#include "llvm/ADT/SmallPtrSet.h"
#include "llvm/ADT/SmallVector.h"
#include "llvm/ADT/Statistic.h"
#include "llvm/Analysis/AliasAnalysis.h"
#include "llvm/Analysis/ValueTracking.h"
#include "llvm/CodeGen/LivePhysRegs.h"
#include "llvm/CodeGen/MFPropsModifier.h"
#include "llvm/CodeGen/MachineBasicBlock.h"
#include "llvm/CodeGen/MachineFunction.h"
#include "llvm/CodeGen/MachineFunctionPass.h"
#include "llvm/CodeGen/MachineInstrBuilder.h"
#include "llvm/CodeGen/MachineMemOperand.h"
#include "llvm/CodeGen/MachinePassManager.h"
#include "llvm/CodeGen/MachineRegisterInfo.h"
#include "llvm/IR/Attributes.h"
#include "llvm/IR/Function.h"
#include "llvm/PassRegistry.h"
#include "llvm/Support/Debug.h"
#include "llvm/Support/MathExtras.h"
#include <algorithm>
#include <numeric>

#define DEBUG_TYPE "ia64-rotating-swp"

STATISTIC(NumRotatingSWPLoops,
          "Number of loops converted to IA-64 rotating-register br.ctop SWP");

using namespace llvm;

namespace {

static bool isTrackableGR(MCRegister Reg) {
  return Reg >= IA64::R2 && Reg <= IA64::R127 && Reg != IA64::R12 &&
         Reg != IA64::R13;
}

static bool isTrackableFR(MCRegister Reg) {
  return Reg >= IA64::F2 && Reg <= IA64::F127;
}

static bool isTrackablePR(MCRegister Reg) {
  return Reg >= IA64::P1 && Reg <= IA64::P63;
}

static bool isRotatingFR(MCRegister Reg) {
  return Reg >= IA64::F32 && Reg <= IA64::F127;
}

static bool isRotatingPR(MCRegister Reg) {
  return Reg >= IA64::P16 && Reg <= IA64::P63;
}

static bool isVolatilePR(MCRegister Reg) {
  return Reg >= IA64::P6 && Reg <= IA64::P15;
}

static bool isTrackableReg(MCRegister Reg) {
  return isTrackableGR(Reg) || isTrackableFR(Reg) || isTrackablePR(Reg);
}

static bool isAllowedNonTrackableUse(MCRegister Reg) {
  return Reg == IA64::R0 || Reg == IA64::R1 || Reg == IA64::R12 ||
         Reg == IA64::R13 || Reg == IA64::F0 || Reg == IA64::F1 ||
         Reg == IA64::P0;
}

static bool isLdfpOpcode(unsigned Opc) {
  switch (Opc) {
  case IA64::LDFPS:
  case IA64::LDFPS_NT1:
  case IA64::LDFPS_NTA:
  case IA64::LDFPS_INC:
  case IA64::LDFPS_NT1_INC:
  case IA64::LDFPS_NTA_INC:
  case IA64::LDFPD:
  case IA64::LDFPD_NT1:
  case IA64::LDFPD_NTA:
  case IA64::LDFPD_INC:
  case IA64::LDFPD_NT1_INC:
  case IA64::LDFPD_NTA_INC:
  case IA64::LDFP8:
  case IA64::LDFP8_NT1:
  case IA64::LDFP8_NTA:
  case IA64::LDFP8_INC:
  case IA64::LDFP8_NT1_INC:
  case IA64::LDFP8_NTA_INC:
    return true;
  default:
    return false;
  }
}

/// Map a normal or unconditional IA-64 compare instruction to its `.unc`
/// variant so predicates written when the stage predicate is 0 are
/// unconditionally cleared to 0 during prolog/epilog.
static unsigned getUncCompareOpcode(unsigned Opc) {
  switch (Opc) {
  case IA64::CMP_EQ:
  case IA64::CMP_EQ_UNC:
    return IA64::CMP_EQ_UNC;
  case IA64::CMP_LT:
  case IA64::CMP_LT_UNC:
    return IA64::CMP_LT_UNC;
  case IA64::CMP_LTU:
  case IA64::CMP_LTU_UNC:
    return IA64::CMP_LTU_UNC;
  case IA64::CMP_EQ_IMM:
  case IA64::CMP_EQ_UNC_IMM:
    return IA64::CMP_EQ_UNC_IMM;
  case IA64::CMP_LT_IMM:
  case IA64::CMP_LT_UNC_IMM:
    return IA64::CMP_LT_UNC_IMM;
  case IA64::CMP_LTU_IMM:
  case IA64::CMP_LTU_UNC_IMM:
    return IA64::CMP_LTU_UNC_IMM;
  case IA64::CMP4_EQ:
  case IA64::CMP4_EQ_UNC:
    return IA64::CMP4_EQ_UNC;
  case IA64::CMP4_LT:
  case IA64::CMP4_LT_UNC:
    return IA64::CMP4_LT_UNC;
  case IA64::CMP4_LTU:
  case IA64::CMP4_LTU_UNC:
    return IA64::CMP4_LTU_UNC;
  case IA64::CMP4_EQ_IMM:
  case IA64::CMP4_EQ_UNC_IMM:
    return IA64::CMP4_EQ_UNC_IMM;
  case IA64::CMP4_LT_IMM:
  case IA64::CMP4_LT_UNC_IMM:
    return IA64::CMP4_LT_UNC_IMM;
  case IA64::CMP4_LTU_IMM:
  case IA64::CMP4_LTU_UNC_IMM:
    return IA64::CMP4_LTU_UNC_IMM;
  case IA64::TBIT_Z:
  case IA64::TBIT_Z_UNC:
    return IA64::TBIT_Z_UNC;
  case IA64::TNAT_Z:
  case IA64::TNAT_Z_UNC:
    return IA64::TNAT_Z_UNC;
  case IA64::FCMP_EQ_S0:
  case IA64::FCMP_EQ_UNC_S0:
    return IA64::FCMP_EQ_UNC_S0;
  case IA64::FCMP_EQ_S1:
  case IA64::FCMP_EQ_UNC_S1:
    return IA64::FCMP_EQ_UNC_S1;
  case IA64::FCMP_EQ_S2:
  case IA64::FCMP_EQ_UNC_S2:
    return IA64::FCMP_EQ_UNC_S2;
  case IA64::FCMP_EQ_S3:
  case IA64::FCMP_EQ_UNC_S3:
    return IA64::FCMP_EQ_UNC_S3;
  case IA64::FCMP_LT_S0:
  case IA64::FCMP_LT_UNC_S0:
    return IA64::FCMP_LT_UNC_S0;
  case IA64::FCMP_LT_S1:
  case IA64::FCMP_LT_UNC_S1:
    return IA64::FCMP_LT_UNC_S1;
  case IA64::FCMP_LT_S2:
  case IA64::FCMP_LT_UNC_S2:
    return IA64::FCMP_LT_UNC_S2;
  case IA64::FCMP_LT_S3:
  case IA64::FCMP_LT_UNC_S3:
    return IA64::FCMP_LT_UNC_S3;
  case IA64::FCMP_LE_S0:
  case IA64::FCMP_LE_UNC_S0:
    return IA64::FCMP_LE_UNC_S0;
  case IA64::FCMP_LE_S1:
  case IA64::FCMP_LE_UNC_S1:
    return IA64::FCMP_LE_UNC_S1;
  case IA64::FCMP_LE_S2:
  case IA64::FCMP_LE_UNC_S2:
    return IA64::FCMP_LE_UNC_S2;
  case IA64::FCMP_LE_S3:
  case IA64::FCMP_LE_UNC_S3:
    return IA64::FCMP_LE_UNC_S3;
  case IA64::FCMP_UNORD_S0:
  case IA64::FCMP_UNORD_UNC_S0:
    return IA64::FCMP_UNORD_UNC_S0;
  case IA64::FCMP_UNORD_S1:
  case IA64::FCMP_UNORD_UNC_S1:
    return IA64::FCMP_UNORD_UNC_S1;
  case IA64::FCMP_UNORD_S2:
  case IA64::FCMP_UNORD_UNC_S2:
    return IA64::FCMP_UNORD_UNC_S2;
  case IA64::FCMP_UNORD_S3:
  case IA64::FCMP_UNORD_UNC_S3:
    return IA64::FCMP_UNORD_UNC_S3;
  case IA64::FCLASS_M:
  case IA64::FCLASS_M_UNC:
    return IA64::FCLASS_M_UNC;
  default:
    return 0;
  }
}

/// Returns true iff memory instructions A and B can be proven disjoint across
/// arbitrary loop iterations using distinct identified underlying IR objects.
static bool areMemOpsDisjointAcrossIters(const MachineInstr &A,
                                         const MachineInstr &B) {
  if (!A.hasOneMemOperand() || !B.hasOneMemOperand())
    return false;
  const MachineMemOperand *MMOA = *A.memoperands_begin();
  const MachineMemOperand *MMOB = *B.memoperands_begin();
  if (!MMOA || !MMOB)
    return false;
  const Value *VA = MMOA->getValue();
  const Value *VB = MMOB->getValue();
  if (!VA || !VB)
    return false;
  const Value *ObjA = getUnderlyingObject(VA);
  const Value *ObjB = getUnderlyingObject(VB);
  if (!ObjA || !ObjB || ObjA == ObjB)
    return false;
  return isIdentifiedObject(ObjA) && isIdentifiedObject(ObjB);
}

static bool isFunctionEligibleForRotatingSWP(const MachineFunction &MF) {
  if (MF.empty() || !MF.getRegInfo().tracksLiveness())
    return false;
  const Function &F = MF.getFunction();
  if (F.hasMinSize() || F.hasFnAttribute(Attribute::Naked))
    return false;
  if (MF.hasEHFunclets() || !MF.front().pred_empty())
    return false;

  const IA64MachineFunctionInfo *IA64MFI =
      MF.getInfo<IA64MachineFunctionInfo>();
  bool HasPrSave = IA64MFI && IA64MFI->getSavePrReg().isValid();
  bool HasUnsafeCondRet = false;
  bool EntryHasFrameSetup = false;
  bool NonEntryHasFrameSetup = false;
  for (const MachineBasicBlock &MBB : MF) {
    auto FirstTerm = MBB.getFirstTerminator();
    for (auto It = MBB.begin(), E = MBB.end(); It != E; ++It) {
      const MachineInstr &MI = *It;
      if (MI.isInlineAsm())
        return false;
      if (MI.getFlag(MachineInstr::FrameSetup)) {
        if (&MBB == &MF.front())
          EntryHasFrameSetup = true;
        else
          NonEntryHasFrameSetup = true;
      }
      unsigned Opc = MI.getOpcode();
      if (Opc == IA64::PSEUDO_GETREG || Opc == IA64::PSEUDO_SETREG ||
          Opc == IA64::PSEUDO_TAIL_CALL)
        return false;
      if (Opc == IA64::PSEUDO_PR_SAVE)
        HasPrSave = true;
      if (Opc == IA64::PSEUDO_RET_COND) {
        if (It != FirstTerm || MI.getNumOperands() < 1 ||
            !MI.getOperand(0).isReg() ||
            !isVolatilePR(MI.getOperand(0).getReg().asMCReg()))
          HasUnsafeCondRet = true;
      }
    }
  }
  if (!EntryHasFrameSetup && NonEntryHasFrameSetup)
    return false;
  if (HasUnsafeCondRet && !HasPrSave)
    return false;
  return true;
}

enum class RegKind : uint8_t { GR, FR, PR };

static RegKind classifyRegKind(MCRegister Reg) {
  if (isTrackableGR(Reg))
    return RegKind::GR;
  if (isTrackableFR(Reg))
    return RegKind::FR;
  return RegKind::PR;
}

struct TempWeb {
  MCRegister OrigReg;
  RegKind Kind;
  unsigned DefInst = 0;
  unsigned DefOpIdx = 0;
  SmallVector<std::pair<unsigned, unsigned>, 4> Uses; // (InstIdx, OpIdx)
  bool UsedAsQP = false;
  bool UsesGR0_3 = false;
  bool NeedsRot = false;
  unsigned DefStage = 0;
  unsigned MaxUseStage = 0;
  unsigned Span = 1;
  MCRegister RotBase; // Valid iff NeedsRot is true.
};

struct RotatingLoopPlan {
  MachineBasicBlock *Preheader = nullptr;
  MachineBasicBlock *LoopBB = nullptr;
  MachineBasicBlock *ExitBB = nullptr;
  MachineInstr *EndLoop = nullptr;
  MachineInstr *ExitBr = nullptr;
  SmallVector<MachineInstr *, 16> BodyInsts;
  SmallVector<unsigned, 16> Stage;
  SmallVector<int, 16> QPWebIdx; // -1 if unpredicated (P0), else TempWeb index.
  SmallVector<TempWeb, 16> Webs;
  SmallDenseSet<MCRegister, 8> CarriedRegs;
  SmallDenseSet<MCRegister, 8> InvariantRegs;
  unsigned NumStages = 0;
  unsigned NumRotGRSlots = 0;
  unsigned SorGRs = 0; // Multiple of 8 (`sor * 8`).
  unsigned NumRotFRSlots = 0;
  unsigned NumRotPRSlots = 0; // Includes stage preds p16..p(16+NumStages-1).
};

struct UnionFind {
  SmallVector<unsigned, 16> Parent;
  explicit UnionFind(unsigned N) : Parent(N) {
    std::iota(Parent.begin(), Parent.end(), 0U);
  }
  unsigned find(unsigned X) {
    while (Parent[X] != X) {
      Parent[X] = Parent[Parent[X]];
      X = Parent[X];
    }
    return X;
  }
  void unite(unsigned A, unsigned B) {
    A = find(A);
    B = find(B);
    if (A != B)
      Parent[B] = A;
  }
};

static bool analyzeRotatingLoop(MachineBasicBlock &LoopBB,
                                const IA64InstrInfo &TII,
                                const TargetRegisterInfo &TRI,
                                RotatingLoopPlan &Plan) {
  Plan = RotatingLoopPlan();
  if (!LoopBB.isSuccessor(&LoopBB))
    return false;
  if (LoopBB.pred_size() != 2 || LoopBB.succ_size() != 2)
    return false;

  MachineBasicBlock *Preheader = nullptr;
  for (MachineBasicBlock *Pred : LoopBB.predecessors()) {
    if (Pred != &LoopBB) {
      Preheader = Pred;
      break;
    }
  }
  MachineBasicBlock *ExitBB = nullptr;
  for (MachineBasicBlock *Succ : LoopBB.successors()) {
    if (Succ != &LoopBB) {
      ExitBB = Succ;
      break;
    }
  }
  if (!Preheader || !ExitBB || Preheader == ExitBB ||
      Preheader->succ_size() != 1 || Preheader->isEHPad() ||
      Preheader->isEHFuncletEntry() || LoopBB.isEHPad() ||
      LoopBB.isEHFuncletEntry())
    return false;

  // Validate loop terminators: PSEUDO_BR_CLOOP backedge + optional PSEUDO_BR.
  MachineInstr *EndLoop = nullptr;
  MachineInstr *ExitBr = nullptr;
  for (auto I = LoopBB.getFirstTerminator(), E = LoopBB.end(); I != E; ++I) {
    if (I->isDebugInstr())
      continue;
    if (I->getOpcode() == IA64::PSEUDO_BR_CLOOP) {
      if (EndLoop || !I->getOperand(0).isMBB() ||
          I->getOperand(0).getMBB() != &LoopBB)
        return false;
      EndLoop = &*I;
    } else if (I->getOpcode() == IA64::PSEUDO_BR) {
      if (!EndLoop || ExitBr || !I->getOperand(0).isMBB() ||
          I->getOperand(0).getMBB() != ExitBB)
        return false;
      ExitBr = &*I;
    } else {
      return false;
    }
  }
  if (!EndLoop)
    return false;

  // On IA-64, `br.ctop` unconditionally rotates ALL f32..f127 and p16..p63,
  // and `mov pr.rot = 0x10000` overwrites p16..p63. Reject if any f32..f127
  // or p16..p63 is live-in to LoopBB or live-out into ExitBB.
  auto hasForbiddenRotLive = [](const MachineBasicBlock &MBB) {
    for (const auto &LI : MBB.liveins()) {
      if (isRotatingFR(LI.PhysReg) || isRotatingPR(LI.PhysReg))
        return true;
    }
    return false;
  };
  if (hasForbiddenRotLive(LoopBB) || hasForbiddenRotLive(*ExitBB))
    return false;

  LivePhysRegs ExitLiveIns(TRI);
  ExitLiveIns.addLiveInsNoPristines(*ExitBB);
  // Also check live-outs of LoopBB (union of ExitBB liveins and LoopBB liveins
  // along backedge, excluding non-rotating checks handled below).
  for (unsigned F = IA64::F32; F <= IA64::F127; ++F)
    if (ExitLiveIns.contains(F))
      return false;
  for (unsigned P = IA64::P16; P <= IA64::P63; ++P)
    if (ExitLiveIns.contains(P))
      return false;

  // Collect real body instructions and validate hardware predicability & safety.
  SmallVector<MachineInstr *, 16> BodyInsts;
  for (MachineInstr &MI : LoopBB) {
    if (MI.isDebugInstr() || MI.isMetaInstruction() || &MI == EndLoop ||
        &MI == ExitBr)
      continue;
    if (MI.isPseudo() || MI.isCall() || MI.isBranch() || MI.isReturn() ||
        MI.isTerminator() || MI.isInlineAsm() || MI.isPosition() ||
        MI.hasOrderedMemoryRef() || MI.hasUnmodeledSideEffects() ||
        MI.getDesc().isTrap())
      return false;

    const uint64_t TS = MI.getDesc().TSFlags;
    if (IA64::isCheckLoad(TS))
      return false;
    int QPIdx = MI.findFirstPredOperandIdx();
    if (!IA64::isPredicated(TS) || QPIdx < 0 ||
        !MI.getOperand(QPIdx).isReg() ||
        !MI.getOperand(QPIdx).getReg().isPhysical())
      return false;

    // Validate register operands: allow only GR/FR/PR (no AR/BR/CR/R1/R12/R13
    // writes, no P16..P63 references).
    for (unsigned OpIdx = 0, NumOps = MI.getNumOperands(); OpIdx < NumOps;
         ++OpIdx) {
      const MachineOperand &MO = MI.getOperand(OpIdx);
      if (MO.isRegMask())
        return false;
      if (!MO.isReg())
        continue;
      if (!MO.getReg().isPhysical())
        return false;
      MCRegister Reg = MO.getReg().asMCReg();
      if (isRotatingPR(Reg))
        return false;
      if (MO.isDef()) {
        if (Reg == IA64::P0)
          continue;
        if (!isTrackableReg(Reg))
          return false;
      } else {
        if (!isTrackableReg(Reg) && !isAllowedNonTrackableUse(Reg))
          return false;
      }
    }

    BodyInsts.push_back(&MI);
    if (BodyInsts.size() > 16)
      return false;
  }

  const unsigned N = BodyInsts.size();
  if (N < 2)
    return false;

  // Pass 1: Classify every trackable physical register into Invariant, Carried,
  // or Temp (and detect read-before-def, live-out, predicated-def, tied-op).
  SmallDenseSet<MCRegister, 16> DefinedRegs;
  SmallDenseSet<MCRegister, 16> ReadBeforeDef;
  SmallDenseSet<MCRegister, 16> PredDefRegs;
  SmallDenseSet<MCRegister, 16> TiedRegs;
  SmallDenseSet<MCRegister, 16> AllRegs;

  for (unsigned I = 0; I < N; ++I) {
    const MachineInstr &MI = *BodyInsts[I];
    int QPIdx = MI.findFirstPredOperandIdx();
    MCRegister OrigQP = MI.getOperand(QPIdx).getReg().asMCReg();
    const bool IsPred = (OrigQP != IA64::P0);

    // Record uses first (including QP).
    for (unsigned OpIdx = 0, NumOps = MI.getNumOperands(); OpIdx < NumOps;
         ++OpIdx) {
      const MachineOperand &MO = MI.getOperand(OpIdx);
      if (!MO.isReg() || !MO.isUse())
        continue;
      MCRegister Reg = MO.getReg().asMCReg();
      if (!isTrackableReg(Reg))
        continue;
      AllRegs.insert(Reg);
      if (!DefinedRegs.contains(Reg))
        ReadBeforeDef.insert(Reg);
      if (MI.isRegTiedToDefOperand(OpIdx))
        TiedRegs.insert(Reg);
    }

    // Record defs.
    for (unsigned OpIdx = 0, NumOps = MI.getNumOperands(); OpIdx < NumOps;
         ++OpIdx) {
      const MachineOperand &MO = MI.getOperand(OpIdx);
      if (!MO.isReg() || !MO.isDef())
        continue;
      MCRegister Reg = MO.getReg().asMCReg();
      if (!isTrackableReg(Reg))
        continue;
      AllRegs.insert(Reg);
      DefinedRegs.insert(Reg);
      if (IsPred)
        PredDefRegs.insert(Reg);
      if (MI.isRegTiedToUseOperand(OpIdx))
        TiedRegs.insert(Reg);
    }
  }

  SmallDenseSet<MCRegister, 8> CarriedRegs;
  SmallDenseSet<MCRegister, 8> InvariantRegs;
  for (MCRegister Reg : AllRegs) {
    if (!DefinedRegs.contains(Reg)) {
      // Loop-invariant value; must not live in rotating FR/PR banks.
      if (isRotatingFR(Reg) || isRotatingPR(Reg))
        return false;
      InvariantRegs.insert(Reg);
      continue;
    }
    bool IsCarried = ReadBeforeDef.contains(Reg) ||
                     ExitLiveIns.contains(Reg) || PredDefRegs.contains(Reg) ||
                     TiedRegs.contains(Reg);
    if (IsCarried) {
      // Carried registers stay static across iterations: never allow F32..F127
      // or P16..P63.
      if (isRotatingFR(Reg) || isRotatingPR(Reg))
        return false;
      CarriedRegs.insert(Reg);
    }
  }

  // Pass 2: Build SSA-like Def->Use webs for every non-Carried, non-Invariant
  // temporary register definition inside LoopBB.
  SmallVector<TempWeb, 16> Webs;
  DenseMap<MCRegister, int> ActiveWeb;
  SmallVector<int, 16> QPWebIdx(N, -1);

  for (unsigned I = 0; I < N; ++I) {
    const MachineInstr &MI = *BodyInsts[I];
    const MCInstrDesc &Desc = MI.getDesc();
    int QPIdx = MI.findFirstPredOperandIdx();
    MCRegister OrigQP = MI.getOperand(QPIdx).getReg().asMCReg();

    // Every originally predicated instruction must be guarded by a loop-local
    // compare TempWeb (not a loop-invariant or carried PR).
    if (OrigQP != IA64::P0) {
      auto It = ActiveWeb.find(OrigQP);
      if (It == ActiveWeb.end())
        return false;
      int WIdx = It->second;
      QPWebIdx[I] = WIdx;
      Webs[WIdx].UsedAsQP = true;
      Webs[WIdx].Uses.emplace_back(I, static_cast<unsigned>(QPIdx));
    }

    // Attach non-QP uses of Temp registers to their active web.
    for (unsigned OpIdx = 0, NumOps = MI.getNumOperands(); OpIdx < NumOps;
         ++OpIdx) {
      if (static_cast<int>(OpIdx) == QPIdx)
        continue;
      const MachineOperand &MO = MI.getOperand(OpIdx);
      if (!MO.isReg() || !MO.isUse())
        continue;
      MCRegister Reg = MO.getReg().asMCReg();
      if (!isTrackableReg(Reg) || CarriedRegs.contains(Reg) ||
          InvariantRegs.contains(Reg))
        continue;
      auto It = ActiveWeb.find(Reg);
      if (It == ActiveWeb.end())
        return false;
      int WIdx = It->second;
      Webs[WIdx].Uses.emplace_back(I, OpIdx);
      if (OpIdx < Desc.getNumOperands() &&
          Desc.operands()[OpIdx].RegClass == IA64::GR0_3RegClassID)
        Webs[WIdx].UsesGR0_3 = true;
    }

    // Start a new TempWeb for each Temp def.
    for (unsigned OpIdx = 0, NumOps = MI.getNumOperands(); OpIdx < NumOps;
         ++OpIdx) {
      const MachineOperand &MO = MI.getOperand(OpIdx);
      if (!MO.isReg() || !MO.isDef())
        continue;
      MCRegister Reg = MO.getReg().asMCReg();
      if (!isTrackableReg(Reg) || CarriedRegs.contains(Reg) ||
          InvariantRegs.contains(Reg))
        continue;
      if (MO.isImplicit())
        return false;
      TempWeb W;
      W.OrigReg = Reg;
      W.Kind = classifyRegKind(Reg);
      W.DefInst = I;
      W.DefOpIdx = OpIdx;
      if (W.Kind == RegKind::PR) {
        // Only unconditionalizable compares with QP == P0 can produce rotating
        // stage-gated predicates cleanly. Never convert a compare whose
        // sibling def operand is Carried/live-out (as `.unc` clears both
        // targets when stage predicate == 0).
        if (OrigQP != IA64::P0 || getUncCompareOpcode(MI.getOpcode()) == 0)
          return false;
        for (const MachineOperand &OtherMO : MI.operands()) {
          if (OtherMO.isReg() && OtherMO.isDef() &&
              CarriedRegs.contains(OtherMO.getReg().asMCReg()))
            return false;
        }
      }
      int WIdx = static_cast<int>(Webs.size());
      Webs.push_back(std::move(W));
      ActiveWeb[Reg] = WIdx;
    }
  }

  // Pass 3: Build same-stage equivalence groups (Union-Find).
  UnionFind UF(N);

  // 3a. All instructions reading or writing the same Carried register must
  // remain in the same pipeline stage so iteration order is preserved.
  DenseMap<MCRegister, unsigned> FirstCarriedUser;
  for (unsigned I = 0; I < N; ++I) {
    const MachineInstr &MI = *BodyInsts[I];
    for (const MachineOperand &MO : MI.operands()) {
      if (!MO.isReg())
        continue;
      MCRegister Reg = MO.getReg().asMCReg();
      if (!CarriedRegs.contains(Reg))
        continue;
      auto [It, Inserted] = FirstCarriedUser.try_emplace(Reg, I);
      if (!Inserted)
        UF.unite(It->second, I);
    }
  }

  // 3b. Potentially-aliasing memory operations across iterations (whenever at
  // least one is a store) must stay in the same pipeline stage.
  for (unsigned I = 0; I < N; ++I) {
    if (!BodyInsts[I]->mayLoadOrStore())
      continue;
    for (unsigned J = I + 1; J < N; ++J) {
      if (!BodyInsts[J]->mayLoadOrStore())
        continue;
      if (!BodyInsts[I]->mayStore() && !BodyInsts[J]->mayStore())
        continue;
      if (!areMemOpsDisjointAcrossIters(*BodyInsts[I], *BodyInsts[J]))
        UF.unite(I, J);
    }
  }

  // 3c. Any TempWeb consumed by a GR0_3 operand (addl r3) cannot move to r32+,
  // so keep its def and uses in the same stage.
  for (const TempWeb &W : Webs) {
    if (W.UsesGR0_3) {
      for (auto [UseInst, UseOp] : W.Uses)
        UF.unite(W.DefInst, UseInst);
    }
  }

  // Pass 4: Compute longest-path stage assignment across cross-group TempWebs.
  struct Edge {
    unsigned SrcG;
    unsigned DstG;
    unsigned Delta;
  };
  SmallVector<Edge, 32> Edges;
  for (const TempWeb &W : Webs) {
    unsigned SrcG = UF.find(W.DefInst);
    for (auto [UseInst, UseOp] : W.Uses) {
      unsigned DstG = UF.find(UseInst);
      if (SrcG != DstG)
        Edges.push_back({SrcG, DstG, 1U});
    }
  }

  SmallVector<unsigned, 16> GroupStage(N, 0);
  bool Changed = false;
  for (unsigned Iter = 0; Iter <= N; ++Iter) {
    Changed = false;
    for (const Edge &E : Edges) {
      if (GroupStage[E.DstG] < GroupStage[E.SrcG] + E.Delta) {
        GroupStage[E.DstG] = GroupStage[E.SrcG] + E.Delta;
        Changed = true;
      }
    }
    if (!Changed)
      break;
  }
  // Cycle in group dependence DAG -> cannot pipeline cleanly.
  if (Changed)
    return false;

  // Clamp stage depth to at most 4 stages (`ar.ec` in 2..4). Clamping
  // monotonically preserves `Stage[Src] <= Stage[Dst]` and all group equalities.
  unsigned MaxStage = 0;
  SmallVector<unsigned, 16> Stage(N, 0);
  for (unsigned I = 0; I < N; ++I) {
    Stage[I] = std::min(GroupStage[UF.find(I)], 3U);
    MaxStage = std::max(MaxStage, Stage[I]);
  }
  if (MaxStage < 1)
    return false;
  const unsigned NumStages = MaxStage + 1;

  // Pass 5: Determine which TempWebs need rotating slices and detect static
  // scratch register collisions across distinct stages.
  // Track which stages reference each static GR/FR outside rotating webs.
  for (TempWeb &W : Webs) {
    W.DefStage = Stage[W.DefInst];
    W.MaxUseStage = W.DefStage;
    for (auto [UseInst, UseOp] : W.Uses)
      W.MaxUseStage = std::max(W.MaxUseStage, Stage[UseInst]);
    W.Span = W.MaxUseStage - W.DefStage + 1;
    if (W.Kind == RegKind::PR) {
      // Every non-dead loop-local compare predicate rotates in p(16+NumStages)+.
      W.NeedsRot = !W.Uses.empty();
    } else if (W.Span >= 2) {
      W.NeedsRot = true;
    } else if (W.Kind == RegKind::FR && isRotatingFR(W.OrigReg)) {
      // Never leave a same-stage temp in unallocated f32..f127 where it could
      // overlap rotating slices.
      W.NeedsRot = true;
    }
  }

  // Check if any static (non-rotating) TempWeb shares OrigReg with an
  // instruction in a different stage; if so, promote it to a 1-slot rotating
  // register (unless GR0_3 constrains it).
  DenseMap<MCRegister, unsigned> StaticRegStageMask;
  for (unsigned I = 0; I < N; ++I) {
    const MachineInstr &MI = *BodyInsts[I];
    unsigned Bit = 1U << Stage[I];
    for (const MachineOperand &MO : MI.operands()) {
      if (!MO.isReg())
        continue;
      MCRegister Reg = MO.getReg().asMCReg();
      if (CarriedRegs.contains(Reg) || InvariantRegs.contains(Reg))
        StaticRegStageMask[Reg] |= Bit;
    }
  }
  for (const TempWeb &W : Webs) {
    if (!W.NeedsRot && W.Kind != RegKind::PR)
      StaticRegStageMask[W.OrigReg] |= (1U << W.DefStage);
  }
  for (TempWeb &W : Webs) {
    if (W.NeedsRot || W.Kind == RegKind::PR)
      continue;
    unsigned Mask = StaticRegStageMask.lookup(W.OrigReg);
    if (llvm::popcount(Mask) > 1) {
      if (W.UsesGR0_3)
        return false;
      W.NeedsRot = true;
    }
  }

  // Reject compares where all PR def targets are dead (no live uses) so we
  // never leave an unrotated static PR def on a `.unc` compare.
  DenseMap<unsigned, bool> CmpHasLivePRDef;
  for (const TempWeb &W : Webs) {
    if (W.Kind == RegKind::PR) {
      bool &HasLive = CmpHasLivePRDef[W.DefInst];
      HasLive |= W.NeedsRot;
    }
  }
  for (const auto &[InstIdx, HasLive] : CmpHasLivePRDef) {
    if (!HasLive)
      return false;
  }

  // Pass 6: Assign disjoint rotating register slices:
  //   GRs: r32 .. r(32 + sor*8 - 1)   (budget <= 16 -> sor in {0, 8, 16})
  //   FRs: f32 .. f63                 (budget <= 32, respecting ldfp parity)
  //   PRs: p16 .. p(16 + NumStages-1) for stage preds, then compare slices
  //        starting at p(16 + NumStages) (budget <= 32, leaving p63 for ctop).
  unsigned NextRotGR = 0;
  unsigned NextRotFR = 0;
  unsigned NextRotPR = NumStages;

  // Map LDFP* partner webs so opposite register parity is enforced.
  DenseMap<unsigned, SmallVector<unsigned, 2>> LdfpWebsByInst;
  for (unsigned WIdx = 0; WIdx < Webs.size(); ++WIdx) {
    const TempWeb &W = Webs[WIdx];
    if (W.Kind == RegKind::FR && isLdfpOpcode(BodyInsts[W.DefInst]->getOpcode()))
      LdfpWebsByInst[W.DefInst].push_back(WIdx);
  }

  for (unsigned WIdx = 0; WIdx < Webs.size(); ++WIdx) {
    TempWeb &W = Webs[WIdx];
    if (!W.NeedsRot)
      continue;
    switch (W.Kind) {
    case RegKind::GR:
      if (NextRotGR + W.Span > 16)
        return false;
      W.RotBase = IA64::R32 + NextRotGR;
      NextRotGR += W.Span;
      break;
    case RegKind::FR: {
      // Enforce ldfp* opposite parity between f1 and f2 whenever the partner
      // register is already fixed (either static/carried or already assigned a
      // rotating base).
      auto It = LdfpWebsByInst.find(W.DefInst);
      if (It != LdfpWebsByInst.end()) {
        const MachineInstr &DefMI = *BodyInsts[W.DefInst];
        unsigned PartnerOp = (W.DefOpIdx == 0) ? 1U : 0U;
        MCRegister PartnerReg;
        bool HasFixedPartner = false;
        if (It->second.size() == 2 && It->second[1] == WIdx) {
          const TempWeb &FirstW = Webs[It->second[0]];
          PartnerReg = FirstW.NeedsRot ? FirstW.RotBase : FirstW.OrigReg;
          HasFixedPartner = true;
        } else if (It->second.size() == 1 && PartnerOp < DefMI.getNumOperands() &&
                   DefMI.getOperand(PartnerOp).isReg()) {
          PartnerReg = DefMI.getOperand(PartnerOp).getReg().asMCReg();
          HasFixedPartner = true;
        }
        if (HasFixedPartner &&
            (((IA64::F32 + NextRotFR) - IA64::F0) & 1U) ==
                ((PartnerReg - IA64::F0) & 1U))
          ++NextRotFR;
      }
      if (NextRotFR + W.Span > 32)
        return false;
      W.RotBase = IA64::F32 + NextRotFR;
      NextRotFR += W.Span;
      break;
    }
    case RegKind::PR:
      if (NextRotPR + W.Span > 32)
        return false;
      W.RotBase = IA64::P16 + NextRotPR;
      NextRotPR += W.Span;
      break;
    }
  }

  // Verify parity when an ldfp* has one rotating and one static FR.
  for (const auto &[InstIdx, WIdxs] : LdfpWebsByInst) {
    const MachineInstr &MI = *BodyInsts[InstIdx];
    MCRegister F1 = MI.getOperand(0).getReg().asMCReg();
    MCRegister F2 = MI.getOperand(1).getReg().asMCReg();
    for (unsigned WIdx : WIdxs) {
      const TempWeb &W = Webs[WIdx];
      if (!W.NeedsRot)
        continue;
      if (W.DefOpIdx == 0)
        F1 = W.RotBase;
      else if (W.DefOpIdx == 1)
        F2 = W.RotBase;
    }
    if ((((F1 - IA64::F0) & 1U) == ((F2 - IA64::F0) & 1U)))
      return false;
  }

  // Require at least one cross-stage rotating web so we genuinely overlap work.
  bool HasCrossStageRot = llvm::any_of(
      Webs, [](const TempWeb &W) { return W.NeedsRot && W.Span >= 2; });
  if (!HasCrossStageRot)
    return false;

  const unsigned SorGRs =
      (NextRotGR == 0) ? 0U : static_cast<unsigned>(alignTo(NextRotGR, 8));

  // Profitability gate for rotating GR allocation (`sor >= 8`):
  // Allocating rotating GRs adds at least 8 stacked registers to `alloc`,
  // requires preserving callee-saved `pr`, evacuates incoming arguments, and
  // emits two `clrrrb` setup/teardown bundles. Restrict `sor >= 8` to loops
  // that either span >= 3 pipeline stages or save >= 2 cycles/iteration in II,
  // and skip loops with a tiny known constant trip count (< NumStages + 2).
  // FR/PR-only rotating loops (`SorGRs == 0`) remain unrestricted.
  if (SorGRs >= 8) {
    auto findKnownConstantTripCount =
        [](const MachineBasicBlock &PH) -> uint64_t {
      MCRegister LcSrcReg;
      for (auto It = PH.rbegin(), End = PH.rend(); It != End; ++It) {
        const MachineInstr &MI = *It;
        if (MI.isDebugInstr() || MI.isMetaInstruction())
          continue;
        unsigned Opc = MI.getOpcode();
        if (!LcSrcReg.isValid()) {
          if (Opc == IA64::MOV_IMM_TO_AR_I && MI.getNumOperands() >= 2 &&
              MI.getOperand(0).isReg() &&
              MI.getOperand(0).getReg() == IA64::AR65 &&
              MI.getOperand(1).isImm()) {
            int64_t LcVal = MI.getOperand(1).getImm();
            return (LcVal >= 0) ? (static_cast<uint64_t>(LcVal) + 1ULL) : 0ULL;
          }
          if (Opc == IA64::MOV_TO_AR_I && MI.getNumOperands() >= 2 &&
              MI.getOperand(0).isReg() &&
              MI.getOperand(0).getReg() == IA64::AR65 &&
              MI.getOperand(1).isReg() &&
              MI.getOperand(1).getReg().isPhysical()) {
            LcSrcReg = MI.getOperand(1).getReg().asMCReg();
            if (LcSrcReg == IA64::R0)
              return 1ULL;
            continue;
          }
          if (MI.modifiesRegister(IA64::AR65, /*TRI=*/nullptr))
            return 0ULL;
        } else if (MI.modifiesRegister(LcSrcReg, /*TRI=*/nullptr)) {
          if ((Opc == IA64::ADDS || Opc == IA64::ADDL) &&
              MI.getNumOperands() >= 3 && MI.getOperand(0).isReg() &&
              MI.getOperand(0).getReg() == LcSrcReg &&
              MI.getOperand(1).isImm() && MI.getOperand(2).isReg() &&
              MI.getOperand(2).getReg() == IA64::R0) {
            int64_t LcVal = MI.getOperand(1).getImm();
            return (LcVal >= 0) ? (static_cast<uint64_t>(LcVal) + 1ULL) : 0ULL;
          }
          if ((Opc == IA64::MOVL || Opc == IA64::PSEUDO_MOV_IMM64) &&
              MI.getNumOperands() >= 2 && MI.getOperand(0).isReg() &&
              MI.getOperand(0).getReg() == LcSrcReg &&
              MI.getOperand(1).isImm()) {
            int64_t LcVal = MI.getOperand(1).getImm();
            return (LcVal >= 0) ? (static_cast<uint64_t>(LcVal) + 1ULL) : 0ULL;
          }
          return 0ULL;
        }
      }
      return 0ULL;
    };

    uint64_t KnownTripCount = findKnownConstantTripCount(*Preheader);
    if (KnownTripCount > 0 && KnownTripCount < NumStages + 2)
      return false;

    const bool IsMerced =
        LoopBB.getParent()->getSubtarget<IA64Subtarget>().isItanium1();
    auto estimateInstLatency = [IsMerced](const MachineInstr &MI) -> unsigned {
      unsigned Opc = MI.getOpcode();
      if (Opc == IA64::SETF_SIG || Opc == IA64::SETF_EXP ||
          Opc == IA64::SETF_S || Opc == IA64::SETF_D)
        return 6U;
      if (Opc == IA64::GETF_SIG || Opc == IA64::GETF_EXP ||
          Opc == IA64::GETF_S || Opc == IA64::GETF_D)
        return 5U;
      if (MI.mayLoad()) {
        if (MI.getNumOperands() >= 1 && MI.getOperand(0).isReg() &&
            IA64::FRRegClass.contains(MI.getOperand(0).getReg()))
          return 6U;
        return IsMerced ? 2U : 1U;
      }
      if (IA64::getUnitKind(MI.getDesc().TSFlags) == IA64::UnitF) {
        if (MI.getNumOperands() >= 1 && MI.getOperand(0).isReg() &&
            IA64::PRRegClass.contains(MI.getOperand(0).getReg()))
          return 2U;
        return 4U;
      }
      return 1U;
    };

    auto hasRAWOrMemDep = [&](unsigned SrcIdx, unsigned DstIdx) -> bool {
      const MachineInstr &SrcMI = *BodyInsts[SrcIdx];
      const MachineInstr &DstMI = *BodyInsts[DstIdx];
      for (const MachineOperand &DefMO : SrcMI.operands()) {
        if (!DefMO.isReg() || !DefMO.isDef() || !DefMO.getReg().isPhysical())
          continue;
        MCRegister DefReg = DefMO.getReg().asMCReg();
        if (DefReg == IA64::P0 || DefReg == IA64::R0)
          continue;
        if (DstMI.readsRegister(DefReg, &TRI))
          return true;
      }
      if ((SrcMI.mayStore() || DstMI.mayStore()) && SrcMI.mayLoadOrStore() &&
          DstMI.mayLoadOrStore() &&
          !areMemOpsDisjointAcrossIters(SrcMI, DstMI))
        return true;
      return false;
    };

    unsigned TrueMOps = 0, TrueIOps = 0, FOps = 0;
    for (const MachineInstr *MI : BodyInsts) {
      IA64::UnitKind U = IA64::getUnitKind(MI->getDesc().TSFlags);
      if (U == IA64::UnitM)
        ++TrueMOps;
      else if (U == IA64::UnitI)
        ++TrueIOps;
      else if (U == IA64::UnitF)
        ++FOps;
    }
    unsigned ResMII = std::max({1U, (N + 1U + 5U) / 6U, (TrueMOps + 1U) / 2U,
                                (TrueIOps + 1U) / 2U, (FOps + 1U) / 2U});

    SmallVector<unsigned, 16> OrigReady(N, 0);
    SmallVector<unsigned, 16> PipeReady(N, 0);
    for (unsigned I = 0; I < N; ++I) {
      for (unsigned J = 0; J < I; ++J) {
        if (!hasRAWOrMemDep(J, I))
          continue;
        unsigned Lat = estimateInstLatency(*BodyInsts[J]);
        OrigReady[I] = std::max(OrigReady[I], OrigReady[J] + Lat);
        if (Stage[J] == Stage[I])
          PipeReady[I] = std::max(PipeReady[I], PipeReady[J] + Lat);
      }
    }

    unsigned OrigKernelCycles = ResMII;
    unsigned PipelinedII = ResMII;
    for (unsigned I = 0; I < N; ++I) {
      OrigKernelCycles = std::max(OrigKernelCycles, OrigReady[I] + 1U);
      PipelinedII = std::max(PipelinedII, PipeReady[I] + 1U);
    }
    for (unsigned I = 0; I < N; ++I) {
      for (unsigned J = I; J < N; ++J) {
        if (Stage[I] != Stage[J])
          continue;
        bool CarriedEdge = false;
        for (const MachineOperand &DefMO : BodyInsts[J]->operands()) {
          if (DefMO.isReg() && DefMO.isDef() && DefMO.getReg().isPhysical() &&
              CarriedRegs.contains(DefMO.getReg().asMCReg()) &&
              BodyInsts[I]->readsRegister(DefMO.getReg(), &TRI)) {
            CarriedEdge = true;
            break;
          }
        }
        if (CarriedEdge) {
          unsigned Lat = estimateInstLatency(*BodyInsts[J]);
          if (PipeReady[J] + Lat > PipeReady[I])
            PipelinedII =
                std::max(PipelinedII, PipeReady[J] + Lat - PipeReady[I]);
          if (OrigReady[J] + Lat > OrigReady[I])
            OrigKernelCycles =
                std::max(OrigKernelCycles, OrigReady[J] + Lat - OrigReady[I]);
        }
      }
    }

    unsigned DeltaII = (OrigKernelCycles > PipelinedII)
                           ? (OrigKernelCycles - PipelinedII)
                           : 0U;
    if (NumStages < 3 && DeltaII < 2)
      return false;
  }

  Plan.Preheader = Preheader;
  Plan.LoopBB = &LoopBB;
  Plan.ExitBB = ExitBB;
  Plan.EndLoop = EndLoop;
  Plan.ExitBr = ExitBr;
  Plan.BodyInsts = std::move(BodyInsts);
  Plan.Stage = std::move(Stage);
  Plan.QPWebIdx = std::move(QPWebIdx);
  Plan.Webs = std::move(Webs);
  Plan.CarriedRegs = std::move(CarriedRegs);
  Plan.InvariantRegs = std::move(InvariantRegs);
  Plan.NumStages = NumStages;
  Plan.NumRotGRSlots = NextRotGR;
  Plan.SorGRs = SorGRs;
  Plan.NumRotFRSlots = NextRotFR;
  Plan.NumRotPRSlots = NextRotPR;
  return true;
}

static bool
transformRotatingLoop(MachineFunction &MF, const IA64InstrInfo &TII,
                      RotatingLoopPlan &Plan,
                      SmallPtrSetImpl<MachineBasicBlock *> &ClearedExitBBs) {
  const IA64MachineFunctionInfo *IA64MFI =
      MF.getInfo<IA64MachineFunctionInfo>();
  if (!IA64MFI || !IA64MFI->getHasRotatingSWP())
    return false;
  const unsigned AllocRotGRs = IA64MFI->getNumRotGRs();
  if (Plan.SorGRs > AllocRotGRs)
    return false;

  // Post-RSE sanity verification: ensure no invariant, carried, or exit-live
  // GR lies inside the function-wide rotating bank r32..r(32+AllocRotGRs-1),
  // because `br.ctop` rotates the full `alloc.sor` bank regardless of how many
  // GR slots this particular loop uses.
  if (AllocRotGRs > 0) {
    auto inRotGRBank = [&](MCRegister R) {
      return R >= IA64::R32 && R < IA64::R32 + AllocRotGRs;
    };
    for (MCRegister R : Plan.CarriedRegs)
      if (inRotGRBank(R))
        return false;
    for (MCRegister R : Plan.InvariantRegs)
      if (inRotGRBank(R))
        return false;
    for (const auto &LI : Plan.ExitBB->liveins())
      if (inRotGRBank(LI.PhysReg))
        return false;
    for (const TempWeb &W : Plan.Webs)
      if (!W.NeedsRot && W.Kind == RegKind::GR && inRotGRBank(W.OrigReg))
        return false;
  }

  MachineBasicBlock &Preheader = *Plan.Preheader;
  MachineBasicBlock &LoopBB = *Plan.LoopBB;
  DebugLoc LoopDL = Plan.EndLoop->getDebugLoc();

  // Collect all active rotating physical registers for liveness/verifier book-
  // keeping on Preheader setup, LoopBB live-ins, and BR_CTOP.
  SmallVector<MCRegister, 32> RotGRList;
  SmallVector<MCRegister, 32> RotFRList;
  SmallVector<MCRegister, 32> RotPRList;
  for (unsigned K = 0; K < Plan.NumRotGRSlots; ++K)
    RotGRList.push_back(IA64::R32 + K);
  for (unsigned K = 0; K < Plan.NumRotFRSlots; ++K)
    RotFRList.push_back(IA64::F32 + K);
  for (unsigned K = 0; K < Plan.NumRotPRSlots; ++K)
    RotPRList.push_back(IA64::P16 + K);

  // 1. Preheader setup: `clrrrb ;; mov pr.rot = 0x10000 ; mov.i ar.ec = N`.
  //    `clrrrb` MUST precede `mov pr.rot` so RRB is 0 when writing p16=1.
  MachineBasicBlock::iterator PreInsert = Preheader.getFirstTerminator();
  DebugLoc PreDL = (PreInsert != Preheader.end()) ? PreInsert->getDebugLoc()
                                                  : LoopDL;

  auto ClrMI = BuildMI(Preheader, PreInsert, PreDL, TII.get(IA64::CLRRRB));
  for (MCRegister R : RotGRList)
    ClrMI.addReg(R, RegState::ImplicitDefine);
  for (MCRegister F : RotFRList)
    ClrMI.addReg(F, RegState::ImplicitDefine);

  auto PrRotMI =
      BuildMI(Preheader, PreInsert, PreDL, TII.get(IA64::MOV_TO_PR_ROT))
          .addImm(0x10000)
          .addReg(IA64::P0);
  for (MCRegister P : RotPRList)
    PrRotMI.addReg(P, RegState::ImplicitDefine);

  BuildMI(Preheader, PreInsert, PreDL, TII.get(IA64::MOV_IMM_TO_AR_I),
          IA64::AR66)
      .addImm(static_cast<int64_t>(Plan.NumStages))
      .addReg(IA64::P0);

  // 2. Record active rotating registers as live-in to LoopBB.
  for (MCRegister R : RotGRList)
    if (!LoopBB.isLiveIn(R))
      LoopBB.addLiveIn(R);
  for (MCRegister F : RotFRList)
    if (!LoopBB.isLiveIn(F))
      LoopBB.addLiveIn(F);
  for (MCRegister P : RotPRList)
    if (!LoopBB.isLiveIn(P))
      LoopBB.addLiveIn(P);

  // 3. Rewrite body instructions: clear stale Kill/Dead flags, substitute
  //    rotating register slices, convert compares to `.unc`, and attach stage
  //    (or rotating compare) qualifying predicates.
  for (MachineInstr *MI : Plan.BodyInsts) {
    for (MachineOperand &MO : MI->operands()) {
      if (!MO.isReg())
        continue;
      if (MO.isUse())
        MO.setIsKill(false);
      else if (MO.isDef() && MO.getReg() != IA64::P0)
        MO.setIsDead(false);
    }
  }

  // Track which compare instructions need `.unc` conversion.
  SmallDenseSet<unsigned, 8> ConvertToUnc;
  for (const TempWeb &W : Plan.Webs) {
    if (W.Kind == RegKind::PR && W.NeedsRot)
      ConvertToUnc.insert(W.DefInst);
  }

  for (const TempWeb &W : Plan.Webs) {
    if (W.Kind == RegKind::PR && !W.NeedsRot) {
      // Unused secondary compare target: sink to P0 (preserving p1 != p2).
      MachineInstr &DefMI = *Plan.BodyInsts[W.DefInst];
      MachineOperand &DefMO = DefMI.getOperand(W.DefOpIdx);
      unsigned OtherOp = (W.DefOpIdx == 0) ? 1U : 0U;
      if (OtherOp < DefMI.getNumOperands() &&
          DefMI.getOperand(OtherOp).isReg() &&
          DefMI.getOperand(OtherOp).getReg() != IA64::P0) {
        DefMO.setReg(IA64::P0);
        DefMO.setIsDead(true);
        DefMO.setIsRenamable(false);
      }
      continue;
    }
    if (!W.NeedsRot)
      continue;

    // Rewrite uses first, then def.
    for (auto [UseInst, UseOp] : W.Uses) {
      unsigned Delta = Plan.Stage[UseInst] - W.DefStage;
      MCRegister RotReg = W.RotBase + Delta;
      MachineOperand &MO = Plan.BodyInsts[UseInst]->getOperand(UseOp);
      MO.setReg(RotReg);
      MO.setIsKill(false);
      MO.setIsRenamable(false);
    }
    MachineOperand &DefMO = Plan.BodyInsts[W.DefInst]->getOperand(W.DefOpIdx);
    DefMO.setReg(W.RotBase);
    DefMO.setIsDead(false);
    DefMO.setIsRenamable(false);
  }

  // Convert loop-local compare instructions to `.unc` and predicate all
  // unpredicated body instructions on their stage predicate `p(16 + Stage[I])`.
  for (unsigned I = 0, N = Plan.BodyInsts.size(); I < N; ++I) {
    MachineInstr &MI = *Plan.BodyInsts[I];
    if (ConvertToUnc.contains(I)) {
      unsigned UncOpc = getUncCompareOpcode(MI.getOpcode());
      assert(UncOpc != 0 && "Expected valid .unc compare opcode");
      MI.setDesc(TII.get(UncOpc));
    }
    if (Plan.QPWebIdx[I] < 0) {
      int QPIdx = MI.findFirstPredOperandIdx();
      assert(QPIdx >= 0 && "Body instruction must have predicate operand");
      MachineOperand &QPMO = MI.getOperand(QPIdx);
      QPMO.setReg(IA64::P16 + Plan.Stage[I]);
      QPMO.setIsKill(false);
      QPMO.setIsRenamable(false);
    }
  }

  // 4. Reorder body instructions in ascending stage order (preserving program
  //    order within each stage) immediately before EndLoop.
  SmallVector<unsigned, 16> Order(Plan.BodyInsts.size());
  std::iota(Order.begin(), Order.end(), 0U);
  std::stable_sort(Order.begin(), Order.end(), [&](unsigned A, unsigned B) {
    return Plan.Stage[A] < Plan.Stage[B];
  });
  MachineBasicBlock::iterator TermPos = Plan.EndLoop->getIterator();
  for (unsigned Idx : Order) {
    MachineInstr *MI = Plan.BodyInsts[Idx];
    LoopBB.splice(TermPos, &LoopBB, MI->getIterator());
  }

  // 5. Replace `PSEUDO_BR_CLOOP` with `BR_CTOP_SPTK_{FEW,MANY}` carrying
  //    implicit uses and defs of all active rotating registers.
  unsigned CtopOpc = TII.selectCtopBranchOpcode(&LoopBB);
  auto CtopMI = BuildMI(LoopBB, TermPos, LoopDL, TII.get(CtopOpc))
                    .addMBB(&LoopBB)
                    .setMIFlags(Plan.EndLoop->getFlags());
  for (MCRegister R : RotGRList) {
    CtopMI.addReg(R, RegState::Implicit);
    CtopMI.addReg(R, RegState::ImplicitDefine);
  }
  for (MCRegister F : RotFRList) {
    CtopMI.addReg(F, RegState::Implicit);
    CtopMI.addReg(F, RegState::ImplicitDefine);
  }
  for (MCRegister P : RotPRList) {
    CtopMI.addReg(P, RegState::Implicit);
    CtopMI.addReg(P, RegState::ImplicitDefine);
  }
  Plan.EndLoop->eraseFromParent();

  // 6. Reset `cfm.rrb.{gr,fr,pr} = 0` on loop exit (`ExitBB.begin()`).
  //    Per Intel Itanium SDM Vol. 3 (`mov to pr`, Format I23), epilogue
  //    `mov pr = SavePrReg, 0x1003E` indexes p16..p63 through `cfm.rrb.pr`, so
  //    leaving `cfm.rrb.pr != 0` after `br.ctop` would rotate the caller's
  //    restored predicates. Clearing RRB on ExitBB entry restores `rrb == 0`
  //    before any epilogue `mov pr`, subsequent call, or post-loop code (and
  //    is a harmless no-op on any non-loop edge already at `rrb == 0`).
  if (ClearedExitBBs.insert(Plan.ExitBB).second) {
    MachineBasicBlock::iterator ExitIns = Plan.ExitBB->getFirstNonPHI();
    while (ExitIns != Plan.ExitBB->end() &&
           (ExitIns->isDebugInstr() || ExitIns->isPosition()))
      ++ExitIns;
    DebugLoc ExitDL = (ExitIns != Plan.ExitBB->end()) ? ExitIns->getDebugLoc()
                                                      : LoopDL;
    BuildMI(*Plan.ExitBB, ExitIns, ExitDL, TII.get(IA64::CLRRRB));
  }

  LLVM_DEBUG(dbgs() << "IA64RotatingSWP: pipelined " << LoopBB.getName()
                    << " into " << Plan.NumStages << "-stage br.ctop (sor="
                    << Plan.SorGRs << ", rotFR=" << Plan.NumRotFRSlots
                    << ", rotPR=" << Plan.NumRotPRSlots << ")\n");
  ++NumRotatingSWPLoops;
  return true;
}

static bool runIA64RotatingSWP(MachineFunction &MF) {
  if (!isIA64RotatingSWPEnabled())
    return false;
  const IA64MachineFunctionInfo *IA64MFI =
      MF.getInfo<IA64MachineFunctionInfo>();
  if (!IA64MFI || !IA64MFI->getHasRotatingSWP())
    return false;
  if (!isFunctionEligibleForRotatingSWP(MF))
    return false;

  const IA64Subtarget &STI = MF.getSubtarget<IA64Subtarget>();
  const IA64InstrInfo &TII = *STI.getInstrInfo();
  const TargetRegisterInfo &TRI = *STI.getRegisterInfo();

  bool Changed = false;
  SmallPtrSet<MachineBasicBlock *, 4> ClearedExitBBs;
  for (MachineBasicBlock &MBB : MF) {
    RotatingLoopPlan Plan;
    if (!analyzeRotatingLoop(MBB, TII, TRI, Plan))
      continue;
    if (transformRotatingLoop(MF, TII, Plan, ClearedExitBBs))
      Changed = true;
  }
  return Changed;
}

class IA64RotatingSWPLegacy : public MachineFunctionPass {
public:
  static char ID;

  IA64RotatingSWPLegacy() : MachineFunctionPass(ID) {
    initializeIA64RotatingSWPLegacyPass(*PassRegistry::getPassRegistry());
  }

  StringRef getPassName() const override {
    return "IA-64 rotating-register br.ctop software pipelining";
  }

  MachineFunctionProperties getRequiredProperties() const override {
    return MachineFunctionProperties().setNoVRegs();
  }

  bool runOnMachineFunction(MachineFunction &MF) override {
    return runIA64RotatingSWP(MF);
  }
};

} // end anonymous namespace

bool llvm::analyzeIA64RotatingSWPFunction(
    const MachineFunction &MF, unsigned &RequiredRotGRs, bool &NeedsPrSave,
    SmallPtrSetImpl<const MachineBasicBlock *> *RotLoopMBBs) {
  RequiredRotGRs = 0;
  NeedsPrSave = false;
  if (RotLoopMBBs)
    RotLoopMBBs->clear();

  if (!isIA64RotatingSWPEnabled() || !isFunctionEligibleForRotatingSWP(MF))
    return false;

  const IA64Subtarget &STI = MF.getSubtarget<IA64Subtarget>();
  const IA64InstrInfo &TII = *STI.getInstrInfo();
  const TargetRegisterInfo &TRI = *STI.getRegisterInfo();

  bool FoundAny = false;
  for (const MachineBasicBlock &MBB : MF) {
    RotatingLoopPlan Plan;
    if (!analyzeRotatingLoop(const_cast<MachineBasicBlock &>(MBB), TII, TRI,
                             Plan))
      continue;
    FoundAny = true;
    RequiredRotGRs = std::max(RequiredRotGRs, Plan.SorGRs);
    NeedsPrSave = true;
    if (RotLoopMBBs)
      RotLoopMBBs->insert(&MBB);
  }
  return FoundAny;
}

char IA64RotatingSWPLegacy::ID = 0;

INITIALIZE_PASS(IA64RotatingSWPLegacy, DEBUG_TYPE,
                "IA-64 rotating-register br.ctop software pipelining", false,
                false)

FunctionPass *llvm::createIA64RotatingSWPPass() {
  return new IA64RotatingSWPLegacy();
}

PreservedAnalyses
IA64RotatingSWPPass::run(MachineFunction &MF,
                         MachineFunctionAnalysisManager &MFAM) {
  MFPropsModifier _(*this, MF);
  if (!runIA64RotatingSWP(MF))
    return PreservedAnalyses::all();
  auto PA = getMachineFunctionPassPreservedAnalyses();
  PA.preserveSet<CFGAnalyses>();
  return PA;
}
