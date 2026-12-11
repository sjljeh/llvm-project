//===-- IA64ParallelCompares.cpp - IA-64 SSA Parallel Compare Formation ---===//
//
// Part of the LLVM Project, under the Apache License v2.0 with LLVM Exceptions.
// See https://llvm.org/LICENSE.txt for license information.
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
//
//===----------------------------------------------------------------------===//
//
// Converts short-circuit `&&` and `||` branch diamonds in SSA MIR into IA-64
// O(1)-depth parallel compares (`cmp.*.unc` + `cmp.*.and` / `cmp.*.or` /
// `tbit.*.and` / `tbit.*.or`) or predicated unconditional compares (`(p)
// cmp.*.unc`) when the second compare has no native parallel opcode (such as
// general 2-register inequalities or floating-point compares).
//
// Parallel compares are represented in SSA MIR via tied-operand pseudos
// (`PSEUDO_CMP_PAR_{RR,IMM,Z}`, `PSEUDO_TBIT_PAR` with `$p_out = $p_in`) so
// SSA invariants remain strictly valid through MachineCombiner and RA coalesces
// chains onto a single physical predicate register that co-issues in one cycle.
//
// Runs in `addILPOpts()` before `MachineCombiner` in both Legacy PM and LLVM 24
// New Pass Manager (NPM).
//
//===----------------------------------------------------------------------===//

#include "IA64.h"
#include "IA64InstrInfo.h"
#include "IA64Subtarget.h"
#include "llvm/ADT/DepthFirstIterator.h"
#include "llvm/ADT/SmallPtrSet.h"
#include "llvm/ADT/SmallVector.h"
#include "llvm/ADT/Statistic.h"
#include "llvm/CodeGen/MFPropsModifier.h"
#include "llvm/CodeGen/MachineBasicBlock.h"
#include "llvm/CodeGen/MachineBranchProbabilityInfo.h"
#include "llvm/CodeGen/MachineDominators.h"
#include "llvm/CodeGen/MachineFunction.h"
#include "llvm/CodeGen/MachineFunctionPass.h"
#include "llvm/CodeGen/MachineInstrBuilder.h"
#include "llvm/CodeGen/MachineLoopInfo.h"
#include "llvm/CodeGen/MachinePassManager.h"
#include "llvm/CodeGen/MachineRegisterInfo.h"
#include "llvm/CodeGen/MachineTraceMetrics.h"
#include "llvm/InitializePasses.h"
#include "llvm/PassRegistry.h"
#include "llvm/Support/CommandLine.h"
#include "llvm/Support/Debug.h"
#include <optional>

#define DEBUG_TYPE "ia64-parallel-compares"

STATISTIC(NumParCmpConsidered,
          "Number of short-circuit compare diamonds considered");
STATISTIC(NumParCmpParallel,
          "Number of short-circuit diamonds lowered to parallel cmp.{and,or}");
STATISTIC(NumParCmpUnc,
          "Number of short-circuit diamonds lowered to predicated cmp.unc");
STATISTIC(NumIntraMBBPredFolded,
          "Number of intra-MBB PSEUDO_PRED_{OR,AND} folded to parallel cmp");
STATISTIC(NumIntraMBBOrAndcmFolded,
          "Number of intra-MBB compare pairs folded to dual-output cmp.or.andcm");
STATISTIC(NumPredNotFolded,
          "Number of SSA PSEUDO_PRED_NOT folded into compare complements");

using namespace llvm;

static cl::opt<bool> EnableIA64ParallelCompares(
    "ia64-enable-parallel-compares", cl::init(true), cl::Hidden,
    cl::desc("Enable IA-64 SSA parallel compare (cmp.{and,or,unc}) formation"));

namespace {

bool isConstantOrFixedReg(MCRegister Reg) {
  return Reg == IA64::R0 || Reg == IA64::R1 || Reg == IA64::R12 ||
         Reg == IA64::R13 || Reg == IA64::F0 || Reg == IA64::F1 ||
         Reg == IA64::P0;
}

unsigned getUncCompareOpc(unsigned Opc) {
  switch (Opc) {
  case IA64::CMP_EQ:          return IA64::CMP_EQ_UNC;
  case IA64::CMP_EQ_IMM:      return IA64::CMP_EQ_UNC_IMM;
  case IA64::CMP_LT:          return IA64::CMP_LT_UNC;
  case IA64::CMP_LT_IMM:      return IA64::CMP_LT_UNC_IMM;
  case IA64::CMP_LTU:         return IA64::CMP_LTU_UNC;
  case IA64::CMP_LTU_IMM:     return IA64::CMP_LTU_UNC_IMM;
  case IA64::CMP4_EQ:         return IA64::CMP4_EQ_UNC;
  case IA64::CMP4_EQ_IMM:     return IA64::CMP4_EQ_UNC_IMM;
  case IA64::CMP4_LT:         return IA64::CMP4_LT_UNC;
  case IA64::CMP4_LT_IMM:     return IA64::CMP4_LT_UNC_IMM;
  case IA64::CMP4_LTU:        return IA64::CMP4_LTU_UNC;
  case IA64::CMP4_LTU_IMM:    return IA64::CMP4_LTU_UNC_IMM;
  case IA64::FCMP_EQ_S0:      return IA64::FCMP_EQ_UNC_S0;
  case IA64::FCMP_EQ_S1:      return IA64::FCMP_EQ_UNC_S1;
  case IA64::FCMP_EQ_S2:      return IA64::FCMP_EQ_UNC_S2;
  case IA64::FCMP_EQ_S3:      return IA64::FCMP_EQ_UNC_S3;
  case IA64::FCMP_LT_S0:      return IA64::FCMP_LT_UNC_S0;
  case IA64::FCMP_LT_S1:      return IA64::FCMP_LT_UNC_S1;
  case IA64::FCMP_LT_S2:      return IA64::FCMP_LT_UNC_S2;
  case IA64::FCMP_LT_S3:      return IA64::FCMP_LT_UNC_S3;
  case IA64::FCMP_LE_S0:      return IA64::FCMP_LE_UNC_S0;
  case IA64::FCMP_LE_S1:      return IA64::FCMP_LE_UNC_S1;
  case IA64::FCMP_LE_S2:      return IA64::FCMP_LE_UNC_S2;
  case IA64::FCMP_LE_S3:      return IA64::FCMP_LE_UNC_S3;
  case IA64::FCMP_UNORD_S0:   return IA64::FCMP_UNORD_UNC_S0;
  case IA64::FCMP_UNORD_S1:   return IA64::FCMP_UNORD_UNC_S1;
  case IA64::FCMP_UNORD_S2:   return IA64::FCMP_UNORD_UNC_S2;
  case IA64::FCMP_UNORD_S3:   return IA64::FCMP_UNORD_UNC_S3;
  case IA64::FCLASS_M:        return IA64::FCLASS_M_UNC;
  case IA64::TBIT_Z:          return IA64::TBIT_Z_UNC;
  case IA64::TNAT_Z:          return IA64::TNAT_Z_UNC;
  case IA64::TF_Z:            return IA64::TF_Z_UNC;
  default:                    return 0;
  }
}

bool isAlreadyUncCompareOpc(unsigned Opc) {
  switch (Opc) {
  case IA64::CMP_EQ_UNC:
  case IA64::CMP_EQ_UNC_IMM:
  case IA64::CMP_LT_UNC:
  case IA64::CMP_LT_UNC_IMM:
  case IA64::CMP_LTU_UNC:
  case IA64::CMP_LTU_UNC_IMM:
  case IA64::CMP4_EQ_UNC:
  case IA64::CMP4_EQ_UNC_IMM:
  case IA64::CMP4_LT_UNC:
  case IA64::CMP4_LT_UNC_IMM:
  case IA64::CMP4_LTU_UNC:
  case IA64::CMP4_LTU_UNC_IMM:
  case IA64::FCMP_EQ_UNC_S0:
  case IA64::FCMP_EQ_UNC_S1:
  case IA64::FCMP_EQ_UNC_S2:
  case IA64::FCMP_EQ_UNC_S3:
  case IA64::FCMP_LT_UNC_S0:
  case IA64::FCMP_LT_UNC_S1:
  case IA64::FCMP_LT_UNC_S2:
  case IA64::FCMP_LT_UNC_S3:
  case IA64::FCMP_LE_UNC_S0:
  case IA64::FCMP_LE_UNC_S1:
  case IA64::FCMP_LE_UNC_S2:
  case IA64::FCMP_LE_UNC_S3:
  case IA64::FCMP_UNORD_UNC_S0:
  case IA64::FCMP_UNORD_UNC_S1:
  case IA64::FCMP_UNORD_UNC_S2:
  case IA64::FCMP_UNORD_UNC_S3:
  case IA64::FCLASS_M_UNC:
  case IA64::TBIT_Z_UNC:
  case IA64::TNAT_Z_UNC:
  case IA64::TF_Z_UNC:
    return true;
  default:
    return false;
  }
}

bool isParallelOrTargetOpc(unsigned Opc) {
  switch (Opc) {
  case IA64::CMP_EQ_OR:
  case IA64::CMP_NE_OR:
  case IA64::CMP_EQ_OR_IMM:
  case IA64::CMP_NE_OR_IMM:
  case IA64::CMP_GT_OR_Z:
  case IA64::CMP_LE_OR_Z:
  case IA64::CMP_GE_OR_Z:
  case IA64::CMP_LT_OR_Z:
  case IA64::CMP4_EQ_OR:
  case IA64::CMP4_NE_OR:
  case IA64::CMP4_EQ_OR_IMM:
  case IA64::CMP4_NE_OR_IMM:
  case IA64::CMP4_GT_OR_Z:
  case IA64::CMP4_LE_OR_Z:
  case IA64::CMP4_GE_OR_Z:
  case IA64::CMP4_LT_OR_Z:
  case IA64::TBIT_Z_OR:
  case IA64::TBIT_NZ_OR:
    return true;
  default:
    return false;
  }
}

bool isParallelAndTargetOpc(unsigned Opc) {
  switch (Opc) {
  case IA64::CMP_EQ_AND:
  case IA64::CMP_NE_AND:
  case IA64::CMP_EQ_AND_IMM:
  case IA64::CMP_NE_AND_IMM:
  case IA64::CMP_GT_AND_Z:
  case IA64::CMP_LE_AND_Z:
  case IA64::CMP_GE_AND_Z:
  case IA64::CMP_LT_AND_Z:
  case IA64::CMP4_EQ_AND:
  case IA64::CMP4_NE_AND:
  case IA64::CMP4_EQ_AND_IMM:
  case IA64::CMP4_NE_AND_IMM:
  case IA64::CMP4_GT_AND_Z:
  case IA64::CMP4_LE_AND_Z:
  case IA64::CMP4_GE_AND_Z:
  case IA64::CMP4_LT_AND_Z:
  case IA64::TBIT_Z_AND:
  case IA64::TBIT_NZ_AND:
    return true;
  default:
    return false;
  }
}

unsigned getOrAndcmTargetOpc(unsigned OrTargetOpc) {
  switch (OrTargetOpc) {
  case IA64::CMP_EQ_OR:      return IA64::CMP_EQ_OR_ANDCM;
  case IA64::CMP_NE_OR:      return IA64::CMP_NE_OR_ANDCM;
  case IA64::CMP_EQ_OR_IMM:  return IA64::CMP_EQ_OR_ANDCM_IMM;
  case IA64::CMP_NE_OR_IMM:  return IA64::CMP_NE_OR_ANDCM_IMM;
  case IA64::CMP_GT_OR_Z:    return IA64::CMP_GT_OR_ANDCM_Z;
  case IA64::CMP_LE_OR_Z:    return IA64::CMP_LE_OR_ANDCM_Z;
  case IA64::CMP_GE_OR_Z:    return IA64::CMP_GE_OR_ANDCM_Z;
  case IA64::CMP_LT_OR_Z:    return IA64::CMP_LT_OR_ANDCM_Z;
  case IA64::CMP4_EQ_OR:     return IA64::CMP4_EQ_OR_ANDCM;
  case IA64::CMP4_NE_OR:     return IA64::CMP4_NE_OR_ANDCM;
  case IA64::CMP4_EQ_OR_IMM: return IA64::CMP4_EQ_OR_ANDCM_IMM;
  case IA64::CMP4_NE_OR_IMM: return IA64::CMP4_NE_OR_ANDCM_IMM;
  case IA64::CMP4_GT_OR_Z:   return IA64::CMP4_GT_OR_ANDCM_Z;
  case IA64::CMP4_LE_OR_Z:   return IA64::CMP4_LE_OR_ANDCM_Z;
  case IA64::CMP4_GE_OR_Z:   return IA64::CMP4_GE_OR_ANDCM_Z;
  case IA64::CMP4_LT_OR_Z:   return IA64::CMP4_LT_OR_ANDCM_Z;
  case IA64::TBIT_Z_OR:      return IA64::TBIT_Z_OR_ANDCM;
  case IA64::TBIT_NZ_OR:     return IA64::TBIT_NZ_OR_ANDCM;
  default:                   return 0;
  }
}

bool hasSafeSSASourceOps(const MachineInstr &MI) {
  for (const MachineOperand &MO : MI.operands()) {
    if (!MO.isReg() || MO.isDef())
      continue;
    Register R = MO.getReg();
    if (!R || R.isVirtual())
      continue;
    if (!isConstantOrFixedReg(R.asMCReg()))
      return false;
  }
  return true;
}

bool isParallelPseudo(const MachineInstr &MI, bool &IsOrMode) {
  unsigned Opc = MI.getOpcode();
  if (Opc == IA64::PSEUDO_CMP_PAR_OR_ANDCM_RR ||
      Opc == IA64::PSEUDO_CMP_PAR_OR_ANDCM_IMM ||
      Opc == IA64::PSEUDO_CMP_PAR_OR_ANDCM_Z ||
      Opc == IA64::PSEUDO_TBIT_PAR_OR_ANDCM) {
    IsOrMode = true;
    return true;
  }
  unsigned TargetOpc = 0;
  if (Opc == IA64::PSEUDO_CMP_PAR_RR || Opc == IA64::PSEUDO_CMP_PAR_IMM ||
      Opc == IA64::PSEUDO_TBIT_PAR) {
    TargetOpc = static_cast<unsigned>(MI.getOperand(4).getImm());
  } else if (Opc == IA64::PSEUDO_CMP_PAR_Z) {
    TargetOpc = static_cast<unsigned>(MI.getOperand(3).getImm());
  } else {
    return false;
  }
  if (isParallelOrTargetOpc(TargetOpc)) {
    IsOrMode = true;
    return true;
  }
  if (isParallelAndTargetOpc(TargetOpc)) {
    IsOrMode = false;
    return true;
  }
  return false;
}

struct ParallelMatch {
  unsigned PseudoOpc = 0;
  unsigned TargetOpc = 0;
  Register SrcRegA;
  Register SrcRegB;
  int64_t Imm = 0;
  bool IsOrMode = false;
};

/// Map a dual-complement compare `C1` (evaluating `WantOp0 ? op0 : op1` as the
/// boolean predicate to combine via AND or OR) onto a native IA-64 parallel
/// compare instruction (`cmp.*.and` / `cmp.*.or` / `tbit.*.and` / `tbit.*.or`).
std::optional<ParallelMatch>
tryMatchNativeParallel(const MachineInstr &C1, bool WantOp0, bool IsOrMode) {
  unsigned Opc = C1.getOpcode();
  ParallelMatch M;
  M.IsOrMode = IsOrMode;

  switch (Opc) {
  case IA64::CMP_EQ:
  case IA64::CMP_EQ_UNC:
  case IA64::CMP4_EQ:
  case IA64::CMP4_EQ_UNC: {
    bool Is32 = (Opc == IA64::CMP4_EQ || Opc == IA64::CMP4_EQ_UNC);
    M.PseudoOpc = IA64::PSEUDO_CMP_PAR_RR;
    if (IsOrMode)
      M.TargetOpc = WantOp0 ? (Is32 ? IA64::CMP4_EQ_OR : IA64::CMP_EQ_OR)
                            : (Is32 ? IA64::CMP4_NE_OR : IA64::CMP_NE_OR);
    else
      M.TargetOpc = WantOp0 ? (Is32 ? IA64::CMP4_EQ_AND : IA64::CMP_EQ_AND)
                            : (Is32 ? IA64::CMP4_NE_AND : IA64::CMP_NE_AND);
    M.SrcRegA = C1.getOperand(2).getReg();
    M.SrcRegB = C1.getOperand(3).getReg();
    return M;
  }

  case IA64::CMP_EQ_IMM:
  case IA64::CMP_EQ_UNC_IMM:
  case IA64::CMP4_EQ_IMM:
  case IA64::CMP4_EQ_UNC_IMM: {
    bool Is32 = (Opc == IA64::CMP4_EQ_IMM || Opc == IA64::CMP4_EQ_UNC_IMM);
    M.PseudoOpc = IA64::PSEUDO_CMP_PAR_IMM;
    if (IsOrMode)
      M.TargetOpc =
          WantOp0 ? (Is32 ? IA64::CMP4_EQ_OR_IMM : IA64::CMP_EQ_OR_IMM)
                  : (Is32 ? IA64::CMP4_NE_OR_IMM : IA64::CMP_NE_OR_IMM);
    else
      M.TargetOpc =
          WantOp0 ? (Is32 ? IA64::CMP4_EQ_AND_IMM : IA64::CMP_EQ_AND_IMM)
                  : (Is32 ? IA64::CMP4_NE_AND_IMM : IA64::CMP_NE_AND_IMM);
    M.Imm = C1.getOperand(2).getImm();
    M.SrcRegA = C1.getOperand(3).getReg();
    return M;
  }

  case IA64::TBIT_Z:
  case IA64::TBIT_Z_UNC: {
    M.PseudoOpc = IA64::PSEUDO_TBIT_PAR;
    if (IsOrMode)
      M.TargetOpc = WantOp0 ? IA64::TBIT_Z_OR : IA64::TBIT_NZ_OR;
    else
      M.TargetOpc = WantOp0 ? IA64::TBIT_Z_AND : IA64::TBIT_NZ_AND;
    M.SrcRegA = C1.getOperand(2).getReg();
    M.Imm = C1.getOperand(3).getImm();
    return M;
  }

  case IA64::CMP_LT:
  case IA64::CMP_LT_UNC:
  case IA64::CMP4_LT:
  case IA64::CMP4_LT_UNC: {
    // Format A7 supports parallel signed compares against r0 (`r0 <rel> r3`).
    bool Is32 = (Opc == IA64::CMP4_LT || Opc == IA64::CMP4_LT_UNC);
    Register R2 = C1.getOperand(2).getReg();
    Register R3 = C1.getOperand(3).getReg();
    if (R2 == IA64::R0) {
      // op0 is (0 < r3), op1 is (0 >= r3).
      M.PseudoOpc = IA64::PSEUDO_CMP_PAR_Z;
      M.SrcRegA = R3;
      if (IsOrMode)
        M.TargetOpc = WantOp0 ? (Is32 ? IA64::CMP4_LT_OR_Z : IA64::CMP_LT_OR_Z)
                              : (Is32 ? IA64::CMP4_GE_OR_Z : IA64::CMP_GE_OR_Z);
      else
        M.TargetOpc =
            WantOp0 ? (Is32 ? IA64::CMP4_LT_AND_Z : IA64::CMP_LT_AND_Z)
                    : (Is32 ? IA64::CMP4_GE_AND_Z : IA64::CMP_GE_AND_Z);
      return M;
    }
    if (R3 == IA64::R0) {
      // op0 is (r2 < 0) <=> (0 > r2); op1 is (r2 >= 0) <=> (0 <= r2).
      M.PseudoOpc = IA64::PSEUDO_CMP_PAR_Z;
      M.SrcRegA = R2;
      if (IsOrMode)
        M.TargetOpc = WantOp0 ? (Is32 ? IA64::CMP4_GT_OR_Z : IA64::CMP_GT_OR_Z)
                              : (Is32 ? IA64::CMP4_LE_OR_Z : IA64::CMP_LE_OR_Z);
      else
        M.TargetOpc =
            WantOp0 ? (Is32 ? IA64::CMP4_GT_AND_Z : IA64::CMP_GT_AND_Z)
                    : (Is32 ? IA64::CMP4_LE_AND_Z : IA64::CMP_LE_AND_Z);
      return M;
    }
    return std::nullopt;
  }

  case IA64::CMP_LT_IMM:
  case IA64::CMP_LT_UNC_IMM:
  case IA64::CMP4_LT_IMM:
  case IA64::CMP4_LT_UNC_IMM: {
    // `cmp.lt p1, p2 = 0, r3` is equivalent to Format A7 `0 < r3` / `0 >= r3`.
    if (C1.getOperand(2).getImm() != 0)
      return std::nullopt;
    bool Is32 = (Opc == IA64::CMP4_LT_IMM || Opc == IA64::CMP4_LT_UNC_IMM);
    M.PseudoOpc = IA64::PSEUDO_CMP_PAR_Z;
    M.SrcRegA = C1.getOperand(3).getReg();
    if (IsOrMode)
      M.TargetOpc = WantOp0 ? (Is32 ? IA64::CMP4_LT_OR_Z : IA64::CMP_LT_OR_Z)
                            : (Is32 ? IA64::CMP4_GE_OR_Z : IA64::CMP_GE_OR_Z);
    else
      M.TargetOpc = WantOp0 ? (Is32 ? IA64::CMP4_LT_AND_Z : IA64::CMP_LT_AND_Z)
                            : (Is32 ? IA64::CMP4_GE_AND_Z : IA64::CMP_GE_AND_Z);
    return M;
  }

  default:
    return std::nullopt;
  }
}

MachineBasicBlock *findFallthroughSucc(MachineBasicBlock *MBB,
                                              MachineBasicBlock *TBB) {
  for (MachineBasicBlock *Succ : MBB->successors()) {
    if (Succ != TBB)
      return Succ;
  }
  return nullptr;
}

class IA64ParallelComparesImpl {
  const MachineBranchProbabilityInfo *MBPI;
  MachineDominatorTree *DomTree;
  MachineLoopInfo *Loops;
  MachineTraceMetrics *Traces;

  MachineFunction *MF = nullptr;
  const IA64Subtarget *STI = nullptr;
  const IA64InstrInfo *TII = nullptr;
  MachineRegisterInfo *MRI = nullptr;
  MachineTraceMetrics::Ensemble *MinInstr = nullptr;
  bool MinSize = false;

  struct Candidate {
    MachineBasicBlock *Head = nullptr;
    MachineBasicBlock *CmpBB = nullptr;
    MachineBasicBlock *Tail = nullptr;
    MachineBasicBlock *ExitBB = nullptr;

    MachineInstr *Def0 = nullptr;
    MachineInstr *Cmp1 = nullptr;
    Register P0BrReg;
    Register P1BrReg;
    bool HeadGoesToCmpBBOnTrue = false;
    bool CmpGoesToExitOnTrue = false;
    bool Cmp1BranchUsesOp0 = false;
    unsigned SpecInstrCount = 0;

    // Chosen rewrite mode: native parallel (ParMatch set) or predicated .unc.
    std::optional<ParallelMatch> ParMatch;
    Register ParInReg;
    bool ParBranchToTail = false;

    // Predicated .unc fallback state (always branches to ExitBB on true).
    Register UncGuardReg;
    unsigned UncOpc = 0;
  };

  bool isSafeToSpeculate(const MachineInstr &MI) const {
    if (MI.isDebugInstr())
      return true;
    if (MI.isPHI() || MI.isCall() || MI.isBranch() || MI.isReturn() ||
        MI.isTerminator() || MI.isInlineAsm() || MI.isPosition() ||
        MI.isLifetimeMarker() || MI.isPseudoProbe() || MI.isFakeUse() ||
        MI.isJumpTableDebugInfo() || MI.getDesc().isTrap() || MI.mayLoad() ||
        MI.mayStore() || MI.hasUnmodeledSideEffects() ||
        MI.mayRaiseFPException() || MI.isConvergent() || MI.isNotDuplicable())
      return false;
    if (MI.isMetaInstruction() && !MI.isImplicitDef() && !MI.isKill())
      return false;

    for (const MachineOperand &MO : MI.operands()) {
      if (!MO.isReg())
        continue;
      Register Reg = MO.getReg();
      if (!Reg || Reg.isVirtual())
        continue;
      MCRegister Phys = Reg.asMCReg();
      if (MO.isDef()) {
        if (Phys != IA64::P0 || !MO.isDead())
          return false;
      } else {
        if (!isConstantOrFixedReg(Phys))
          return false;
      }
    }
    return true;
  }

  bool trivialTailPHIs(const Candidate &C) const {
    for (const MachineInstr &MI : *C.Tail) {
      if (MI.isDebugInstr() || MI.isPosition())
        continue;
      if (!MI.isPHI())
        break;
      Register HeadReg, CmpReg;
      unsigned HeadSub = 0, CmpSub = 0;
      bool HeadUndef = false, CmpUndef = false;
      bool FoundHead = false, FoundCmp = false;
      for (unsigned I = 1, E = MI.getNumOperands(); I < E; I += 2) {
        const MachineOperand &ValOp = MI.getOperand(I);
        MachineBasicBlock *Pred = MI.getOperand(I + 1).getMBB();
        if (Pred == C.Head) {
          if (FoundHead &&
              (HeadReg != ValOp.getReg() || HeadSub != ValOp.getSubReg() ||
               HeadUndef != ValOp.isUndef()))
            return false;
          HeadReg = ValOp.getReg();
          HeadSub = ValOp.getSubReg();
          HeadUndef = ValOp.isUndef();
          FoundHead = true;
        } else if (Pred == C.CmpBB) {
          if (FoundCmp &&
              (CmpReg != ValOp.getReg() || CmpSub != ValOp.getSubReg() ||
               CmpUndef != ValOp.isUndef()))
            return false;
          CmpReg = ValOp.getReg();
          CmpSub = ValOp.getSubReg();
          CmpUndef = ValOp.isUndef();
          FoundCmp = true;
        }
      }
      if (!FoundHead || !FoundCmp || HeadReg != CmpReg || HeadSub != CmpSub ||
          HeadUndef != CmpUndef)
        return false;
    }
    return true;
  }

  bool validExitPHIs(const Candidate &C) const {
    for (const MachineInstr &MI : *C.ExitBB) {
      if (MI.isDebugInstr() || MI.isPosition())
        continue;
      if (!MI.isPHI())
        break;
      Register CmpReg;
      unsigned CmpSub = 0;
      bool CmpUndef = false;
      bool FoundCmp = false;
      for (unsigned I = 1, E = MI.getNumOperands(); I < E; I += 2) {
        const MachineOperand &ValOp = MI.getOperand(I);
        MachineBasicBlock *Pred = MI.getOperand(I + 1).getMBB();
        if (Pred == C.Head)
          return false;
        if (Pred == C.CmpBB) {
          if (FoundCmp &&
              (CmpReg != ValOp.getReg() || CmpSub != ValOp.getSubReg() ||
               CmpUndef != ValOp.isUndef()))
            return false;
          CmpReg = ValOp.getReg();
          CmpSub = ValOp.getSubReg();
          CmpUndef = ValOp.isUndef();
          FoundCmp = true;
        }
      }
    }
    return true;
  }

  bool hasExternalPHIRef(const Candidate &C) const {
    for (const MachineBasicBlock &MBB : *MF) {
      if (&MBB == C.Tail || &MBB == C.ExitBB)
        continue;
      for (const MachineInstr &MI : MBB) {
        if (MI.isDebugInstr() || MI.isPosition())
          continue;
        if (!MI.isPHI())
          break;
        for (unsigned I = 2, E = MI.getNumOperands(); I < E; I += 2) {
          if (MI.getOperand(I).getMBB() == C.CmpBB)
            return true;
        }
      }
    }
    return false;
  }

  /// Attempt to retrieve the virtual register holding `!P0BrReg` from `Def0`
  /// when `Def0` is an unpredicated dual-complement compare.
  Register getComplementVReg(MachineInstr *Def0, Register P0BrReg) const {
    if (!Def0 || !IA64InstrInfo::isDualComplementCompare(*Def0))
      return Register();
    MachineOperand &Op0 = Def0->getOperand(0);
    MachineOperand &Op1 = Def0->getOperand(1);
    if (!Op0.isReg() || !Op1.isReg())
      return Register();
    Register Other;
    if (Op0.getReg() == P0BrReg)
      Other = Op1.getReg();
    else if (Op1.getReg() == P0BrReg)
      Other = Op0.getReg();
    else
      return Register();
    if (!Other.isVirtual())
      return Register();
    return Other;
  }

  bool findCandidate(MachineBasicBlock *Head, Candidate &C) const {
    if (Head->succ_size() != 2)
      return false;

    MachineBasicBlock *TBB_H = nullptr;
    MachineBasicBlock *FBB_H = nullptr;
    SmallVector<MachineOperand, 4> CondH;
    if (TII->analyzeBranch(*Head, TBB_H, FBB_H, CondH, /*AllowModify=*/false))
      return false;
    if (CondH.empty() || !TBB_H || !CondH[0].isReg())
      return false;
    if (!FBB_H)
      FBB_H = findFallthroughSucc(Head, TBB_H);
    if (!FBB_H || TBB_H == FBB_H)
      return false;
    if (!Head->isSuccessor(TBB_H) || !Head->isSuccessor(FBB_H))
      return false;

    Register P0BrReg = CondH[0].getReg();
    if (!P0BrReg.isVirtual())
      return false;

    // Try both successors as CmpBB (most commonly FBB_H is CmpBB, TBB_H is
    // Tail, or vice versa).
    for (bool TryTBBAsCmp : {false, true}) {
      MachineBasicBlock *CmpBB = TryTBBAsCmp ? TBB_H : FBB_H;
      MachineBasicBlock *Tail = TryTBBAsCmp ? FBB_H : TBB_H;
      if (CmpBB == Head || Tail == Head || CmpBB == Tail)
        continue;
      if (CmpBB->pred_size() != 1 || *CmpBB->pred_begin() != Head)
        continue;
      if (CmpBB->hasAddressTaken() || CmpBB->isEHPad() ||
          CmpBB->isEHFuncletEntry() || Tail->isEHPad() ||
          Tail->isEHFuncletEntry())
        continue;
      bool CmpHasPHI = false;
      for (const MachineInstr &MI : *CmpBB) {
        if (MI.isDebugInstr() || MI.isPosition())
          continue;
        CmpHasPHI = MI.isPHI();
        break;
      }
      if (CmpHasPHI)
        continue;
      if (CmpBB->succ_size() != 2)
        continue;

      MachineBasicBlock *TBB_C = nullptr;
      MachineBasicBlock *FBB_C = nullptr;
      SmallVector<MachineOperand, 4> CondC;
      if (TII->analyzeBranch(*CmpBB, TBB_C, FBB_C, CondC,
                             /*AllowModify=*/false))
        continue;
      if (CondC.empty() || !TBB_C || !CondC[0].isReg())
        continue;
      if (!FBB_C)
        FBB_C = findFallthroughSucc(CmpBB, TBB_C);
      if (!FBB_C || TBB_C == FBB_C)
        continue;
      if (!CmpBB->isSuccessor(TBB_C) || !CmpBB->isSuccessor(FBB_C))
        continue;

      bool CmpGoesToExitOnTrue = false;
      MachineBasicBlock *ExitBB = nullptr;
      if (TBB_C == Tail) {
        ExitBB = FBB_C;
        CmpGoesToExitOnTrue = false;
      } else if (FBB_C == Tail) {
        ExitBB = TBB_C;
        CmpGoesToExitOnTrue = true;
      } else {
        continue;
      }
      if (ExitBB == Head || ExitBB == CmpBB || ExitBB == Tail ||
          Head->isSuccessor(ExitBB) || ExitBB->isEHPad() ||
          ExitBB->isEHFuncletEntry())
        continue;

      Register P1BrReg = CondC[0].getReg();
      if (!P1BrReg.isVirtual())
        continue;

      MachineInstr *Cmp1 = MRI->getUniqueVRegDef(P1BrReg);
      if (!Cmp1 || Cmp1->getParent() != CmpBB)
        continue;
      if (!IA64InstrInfo::isDualComplementCompare(*Cmp1))
        continue;

      bool Cmp1UsesOp0 = false;
      Register Cmp1OtherReg;
      if (Cmp1->getOperand(0).getReg() == P1BrReg) {
        Cmp1UsesOp0 = true;
        Cmp1OtherReg = Cmp1->getOperand(1).getReg();
      } else if (Cmp1->getOperand(1).getReg() == P1BrReg) {
        Cmp1UsesOp0 = false;
        Cmp1OtherReg = Cmp1->getOperand(0).getReg();
      } else {
        continue;
      }

      // Ensure Cmp1's outputs have no uses outside CmpBB's conditional branch
      // so rewriting/erasing Cmp1 never corrupts live-out values or DBG_VALUEs.
      if (!MRI->hasOneUse(P1BrReg))
        continue;
      if (Cmp1OtherReg.isVirtual() && !MRI->use_empty(Cmp1OtherReg))
        continue;

      // Verify all non-terminator instructions in CmpBB are cheap and safe to
      // speculate into Head.
      unsigned SpecCount = 0;
      bool AllSafe = true;
      for (const MachineInstr &MI : *CmpBB) {
        if (MI.isTerminator())
          break;
        if (&MI == Cmp1)
          continue;
        if (!isSafeToSpeculate(MI)) {
          AllSafe = false;
          break;
        }
        if (!MI.isDebugInstr() && !MI.isMetaInstruction()) {
          ++SpecCount;
          if (SpecCount > 4) {
            AllSafe = false;
            break;
          }
        }
      }
      if (!AllSafe)
        continue;

      Candidate Cand;
      Cand.Head = Head;
      Cand.CmpBB = CmpBB;
      Cand.Tail = Tail;
      Cand.ExitBB = ExitBB;
      Cand.Def0 = MRI->getUniqueVRegDef(P0BrReg);
      Cand.Cmp1 = Cmp1;
      Cand.P0BrReg = P0BrReg;
      Cand.P1BrReg = P1BrReg;
      Cand.HeadGoesToCmpBBOnTrue = TryTBBAsCmp;
      Cand.CmpGoesToExitOnTrue = CmpGoesToExitOnTrue;
      Cand.Cmp1BranchUsesOp0 = Cmp1UsesOp0;
      Cand.SpecInstrCount = SpecCount;

      if (!trivialTailPHIs(Cand) || !validExitPHIs(Cand) ||
          hasExternalPHIRef(Cand))
        continue;

      ++NumParCmpConsidered;

      // Determine whether Cmp1's op0 or op1 corresponds to `P1_to_Exit` and
      // `!P1_to_Exit`.
      bool WantOp0ForExit =
          CmpGoesToExitOnTrue ? Cmp1UsesOp0 : !Cmp1UsesOp0;
      bool WantOp0ForTail = !WantOp0ForExit;

      // Mode 1: Prefer native IA-64 parallel compare (`cmp.*.and` / `cmp.*.or`
      // / `tbit.*.and` / `tbit.*.or`).
      //   - OR mode computes GoToTail = (!P0_to_CmpBB) || (!P1_to_Exit).
      //     When !HeadGoesToCmpBBOnTrue, P0BrReg IS (!P0_to_CmpBB)!
      //   - AND mode computes GoToExit = P0_to_CmpBB && P1_to_Exit.
      //     When HeadGoesToCmpBBOnTrue, P0BrReg IS P0_to_CmpBB!
      bool ExistingParIsOr = false;
      bool Def0IsPar =
          Cand.Def0 && isParallelPseudo(*Cand.Def0, ExistingParIsOr);

      if (!Cand.HeadGoesToCmpBBOnTrue) {
        // Direct OR mode on P0BrReg (zero complement needed; chains `||` and
        // negated-early-exit `&&` onto one physical predicate register).
        if (!Def0IsPar || ExistingParIsOr) {
          if (auto PM = tryMatchNativeParallel(*Cmp1, WantOp0ForTail,
                                               /*IsOrMode=*/true)) {
            Cand.ParMatch = PM;
            Cand.ParInReg = P0BrReg;
            Cand.ParBranchToTail = true;
            C = std::move(Cand);
            return true;
          }
        }
      } else {
        // Direct AND mode on P0BrReg (chains `&&` onto one predicate reg).
        if (!Def0IsPar || !ExistingParIsOr) {
          if (auto PM = tryMatchNativeParallel(*Cmp1, WantOp0ForExit,
                                               /*IsOrMode=*/false)) {
            Cand.ParMatch = PM;
            Cand.ParInReg = P0BrReg;
            Cand.ParBranchToTail = false;
            C = std::move(Cand);
            return true;
          }
        }
      }

      // Mode 2: Predicated `.unc` compare fallback (handles general 2-reg
      // cmp.lt / cmp.ltu / fcmp.* with 100% pure SSA and zero extra ops).
      unsigned UncOpc = getUncCompareOpc(Cmp1->getOpcode());
      if (UncOpc == 0 && isAlreadyUncCompareOpc(Cmp1->getOpcode()))
        UncOpc = Cmp1->getOpcode();
      if (UncOpc != 0) {
        Register GuardReg = Cand.HeadGoesToCmpBBOnTrue
                                ? P0BrReg
                                : getComplementVReg(Cand.Def0, P0BrReg);
        if (GuardReg.isVirtual()) {
          // Ensure the final branch predicate operand on Cmp1 is a virtual reg.
          Register FinalPred = WantOp0ForExit ? Cmp1->getOperand(0).getReg()
                                              : Cmp1->getOperand(1).getReg();
          if (FinalPred.isVirtual()) {
            Cand.UncGuardReg = GuardReg;
            Cand.UncOpc = UncOpc;
            C = std::move(Cand);
            return true;
          }
        }
      }
    }

    return false;
  }

  bool shouldConvert(const Candidate &C) {
    // Reject speculating extra instructions when Head almost always short-
    // circuits straight to Tail (>= 98%).
    if (C.SpecInstrCount > 0 && MBPI) {
      BranchProbability TailProb = MBPI->getEdgeProbability(C.Head, C.Tail);
      if (!TailProb.isUnknown() && TailProb >= BranchProbability(98, 100))
        return false;
    }

    // Check whether Head's post-merge successors (Tail and ExitBB) form a
    // compact diamond or triangle eligible for downstream IfConverter so we
    // preserve a live complement predicate via dual-output `cmp.*.or.andcm`.
    auto isDiamondOrTriangleEligible = [](const MachineBasicBlock *A,
                                          const MachineBasicBlock *B) -> bool {
      auto isCompactArm = [](const MachineBasicBlock *Arm) {
        if (!Arm || Arm->isEHPad() || Arm->isEHFuncletEntry())
          return false;
        unsigned N = 0;
        for (const MachineInstr &MI : *Arm) {
          if (MI.isDebugInstr() || MI.isMetaInstruction() || MI.isPHI())
            continue;
          if (++N > 14)
            return false;
        }
        return true;
      };
      if (isCompactArm(A) && A->isSuccessor(B))
        return true;
      if (isCompactArm(B) && B->isSuccessor(A))
        return true;
      if (isCompactArm(A) && isCompactArm(B)) {
        for (const MachineBasicBlock *SA : A->successors())
          if (B->isSuccessor(SA))
            return true;
      }
      return false;
    };

    // Pure compare elimination (0 extra speculated instructions) usually
    // reduces both dynamic branches and bundle count. However, when the head
    // compare lives in Head, Tail is an overwhelmingly likely short-circuit
    // exit (>= 90%), and the resulting branches are not diamond-eligible, keep
    // the 2-branch sequence so the hot short-circuit exits without paying the
    // forced `cmp.unc ;; cmp.or` stop cycle.
    if (C.SpecInstrCount == 0) {
      if (C.ParMatch && C.Def0 && C.Def0->getParent() == C.Head && MBPI &&
          !isDiamondOrTriangleEligible(C.Tail, C.ExitBB)) {
        BranchProbability TailProb = MBPI->getEdgeProbability(C.Head, C.Tail);
        if (!TailProb.isUnknown() && TailProb >= BranchProbability(90, 100))
          return false;
      }
      return true;
    }

    if (MinSize)
      return C.SpecInstrCount <= 1;

    if (!Traces)
      return C.SpecInstrCount <= 2;

    if (!MinInstr)
      MinInstr = Traces->getEnsemble(MachineTraceStrategy::TS_MinInstrCount);

    MachineTraceMetrics::Trace Trace = MinInstr->getTrace(C.CmpBB);
    unsigned MispredictPenalty = STI->getSchedModel().MispredictPenalty;
    unsigned DelayLimit = std::max(3U, (MispredictPenalty * 3U) / 4U);

    MachineBasicBlock::iterator HeadTerm = C.Head->getFirstTerminator();
    MachineBasicBlock::iterator CmpTerm = C.CmpBB->getFirstTerminator();
    if (HeadTerm == C.Head->end() || CmpTerm == C.CmpBB->end())
      return false;

    unsigned HeadDepth = Trace.getInstrCycles(*HeadTerm).Depth;
    unsigned CmpDepth = Trace.getInstrCycles(*CmpTerm).Depth;
    if (CmpDepth > HeadDepth + DelayLimit)
      return false;

    return true;
  }

  void updateTailPHIs(const Candidate &C) {
    for (MachineInstr &MI : *C.Tail) {
      if (MI.isDebugInstr() || MI.isPosition())
        continue;
      if (!MI.isPHI())
        break;
      for (unsigned I = MI.getNumOperands(); I > 1; I -= 2) {
        if (MI.getOperand(I - 1).getMBB() == C.CmpBB) {
          MI.removeOperand(I - 1);
          MI.removeOperand(I - 2);
        }
      }
    }
  }

  void updateExitPHIs(const Candidate &C) {
    for (MachineInstr &MI : *C.ExitBB) {
      if (MI.isDebugInstr() || MI.isPosition())
        continue;
      if (!MI.isPHI())
        break;
      bool ReplacedFirst = false;
      for (unsigned I = MI.getNumOperands(); I > 1; I -= 2) {
        if (MI.getOperand(I - 1).getMBB() == C.CmpBB) {
          if (!ReplacedFirst) {
            MI.getOperand(I - 1).setMBB(C.Head);
            ReplacedFirst = true;
          } else {
            MI.removeOperand(I - 1);
            MI.removeOperand(I - 2);
          }
        }
      }
    }
  }

  void convert(const Candidate &C) {
    LLVM_DEBUG(dbgs() << "IA64ParallelCompares: merging "
                      << printMBBReference(*C.CmpBB) << " into "
                      << printMBBReference(*C.Head) << " (Tail="
                      << printMBBReference(*C.Tail) << ", Exit="
                      << printMBBReference(*C.ExitBB) << ")\n");

    if (Traces) {
      Traces->invalidate(C.Head);
      Traces->invalidate(C.CmpBB);
    }

    // Compute combined branch probabilities before mutating CFG edges.
    BranchProbability PH_Cmp = MBPI->getEdgeProbability(C.Head, C.CmpBB);
    BranchProbability PH_Tail = MBPI->getEdgeProbability(C.Head, C.Tail);
    BranchProbability PC_Exit = MBPI->getEdgeProbability(C.CmpBB, C.ExitBB);
    BranchProbability NewExitProb = PH_Cmp * PC_Exit;
    BranchProbability NewTailProb =
        PH_Tail + PH_Cmp * MBPI->getEdgeProbability(C.CmpBB, C.Tail);

    DebugLoc DL;
    if (auto TermIt = C.Head->getFirstTerminator(); TermIt != C.Head->end())
      DL = TermIt->getDebugLoc();

    // Remove branches from both Head and CmpBB.
    TII->removeBranch(*C.Head);
    TII->removeBranch(*C.CmpBB);

    // Upgrade C0 to its explicit `.unc` form when initializing a parallel
    // compare chain in Head.
    if (C.ParMatch && C.Def0 && C.Def0->getParent() == C.Head &&
        IA64InstrInfo::isDualComplementCompare(*C.Def0)) {
      if (unsigned Unc0 = getUncCompareOpc(C.Def0->getOpcode()))
        C.Def0->setDesc(TII->get(Unc0));
    }

    // Splice all remaining (speculated) instructions from CmpBB to the end of
    // Head.
    C.Head->splice(C.Head->end(), C.CmpBB, C.CmpBB->begin(), C.CmpBB->end());

    Register FinalBranchPred;
    MachineBasicBlock *BranchTBB = nullptr;
    MachineBasicBlock *BranchFBB = nullptr;

    if (C.ParMatch) {
      const ParallelMatch &PM = *C.ParMatch;
      MRI->constrainRegClass(C.ParInReg, &IA64::PR_NO0RegClass);
      MRI->clearKillFlags(C.ParInReg);
      if (PM.SrcRegA.isVirtual())
        MRI->clearKillFlags(PM.SrcRegA);
      if (PM.SrcRegB && PM.SrcRegB.isVirtual())
        MRI->clearKillFlags(PM.SrcRegB);

      // When lowering a diamond/triangle-eligible OR-mode short-circuit branch
      // whose initializing compare in Head is an unpredicated dual-complement
      // compare, emit dual-output `or.andcm` (writing both pT and pF = !pT) so
      // downstream IfConverter retains CanRevCond = true.
      Register Comp0;
      unsigned OrAndcmOpc = 0;
      auto isCompactArm = [](const MachineBasicBlock *Arm) {
        if (!Arm || Arm->isEHPad() || Arm->isEHFuncletEntry())
          return false;
        unsigned N = 0;
        for (const MachineInstr &MI : *Arm) {
          if (MI.isDebugInstr() || MI.isMetaInstruction() || MI.isPHI())
            continue;
          if (++N > 14)
            return false;
        }
        return true;
      };
      bool DiamondEligible =
          (isCompactArm(C.Tail) && C.Tail->isSuccessor(C.ExitBB)) ||
          (isCompactArm(C.ExitBB) && C.ExitBB->isSuccessor(C.Tail));
      if (!DiamondEligible && isCompactArm(C.Tail) && isCompactArm(C.ExitBB)) {
        for (const MachineBasicBlock *S : C.Tail->successors())
          if (C.ExitBB->isSuccessor(S)) {
            DiamondEligible = true;
            break;
          }
      }
      if (PM.IsOrMode && DiamondEligible && C.Def0 &&
          C.Def0->getParent() == C.Head &&
          IA64InstrInfo::isDualComplementCompare(*C.Def0)) {
        Comp0 = getComplementVReg(C.Def0, C.ParInReg);
        if (Comp0.isVirtual() && MRI->use_empty(Comp0))
          OrAndcmOpc = getOrAndcmTargetOpc(PM.TargetOpc);
      }

      FinalBranchPred = MRI->createVirtualRegister(&IA64::PR_NO0RegClass);
      DebugLoc CmpDL = C.Cmp1->getDebugLoc();

      if (OrAndcmOpc != 0) {
        for (MachineOperand &MO : C.Def0->defs()) {
          if (MO.isReg() && (MO.getReg() == C.ParInReg || MO.getReg() == Comp0))
            MO.setIsDead(false);
        }
        MRI->constrainRegClass(Comp0, &IA64::PR_NO0RegClass);
        MRI->clearKillFlags(Comp0);
        Register NewAndcm = MRI->createVirtualRegister(&IA64::PR_NO0RegClass);
        if (PM.PseudoOpc == IA64::PSEUDO_CMP_PAR_RR) {
          BuildMI(*C.Head, C.Cmp1, CmpDL,
                  TII->get(IA64::PSEUDO_CMP_PAR_OR_ANDCM_RR))
              .addReg(FinalBranchPred, RegState::Define)
              .addReg(NewAndcm, RegState::Define)
              .addReg(C.ParInReg)
              .addReg(Comp0)
              .addReg(PM.SrcRegA)
              .addReg(PM.SrcRegB)
              .addImm(OrAndcmOpc);
        } else if (PM.PseudoOpc == IA64::PSEUDO_CMP_PAR_IMM) {
          BuildMI(*C.Head, C.Cmp1, CmpDL,
                  TII->get(IA64::PSEUDO_CMP_PAR_OR_ANDCM_IMM))
              .addReg(FinalBranchPred, RegState::Define)
              .addReg(NewAndcm, RegState::Define)
              .addReg(C.ParInReg)
              .addReg(Comp0)
              .addImm(PM.Imm)
              .addReg(PM.SrcRegA)
              .addImm(OrAndcmOpc);
        } else if (PM.PseudoOpc == IA64::PSEUDO_CMP_PAR_Z) {
          BuildMI(*C.Head, C.Cmp1, CmpDL,
                  TII->get(IA64::PSEUDO_CMP_PAR_OR_ANDCM_Z))
              .addReg(FinalBranchPred, RegState::Define)
              .addReg(NewAndcm, RegState::Define)
              .addReg(C.ParInReg)
              .addReg(Comp0)
              .addReg(PM.SrcRegA)
              .addImm(OrAndcmOpc);
        } else {
          assert(PM.PseudoOpc == IA64::PSEUDO_TBIT_PAR &&
                 "Unexpected parallel compare pseudo");
          BuildMI(*C.Head, C.Cmp1, CmpDL,
                  TII->get(IA64::PSEUDO_TBIT_PAR_OR_ANDCM))
              .addReg(FinalBranchPred, RegState::Define)
              .addReg(NewAndcm, RegState::Define)
              .addReg(C.ParInReg)
              .addReg(Comp0)
              .addReg(PM.SrcRegA)
              .addImm(PM.Imm)
              .addImm(OrAndcmOpc);
        }
      } else if (PM.PseudoOpc == IA64::PSEUDO_CMP_PAR_RR) {
        BuildMI(*C.Head, C.Cmp1, CmpDL, TII->get(IA64::PSEUDO_CMP_PAR_RR),
                FinalBranchPred)
            .addReg(C.ParInReg)
            .addReg(PM.SrcRegA)
            .addReg(PM.SrcRegB)
            .addImm(PM.TargetOpc);
      } else if (PM.PseudoOpc == IA64::PSEUDO_CMP_PAR_IMM) {
        BuildMI(*C.Head, C.Cmp1, CmpDL, TII->get(IA64::PSEUDO_CMP_PAR_IMM),
                FinalBranchPred)
            .addReg(C.ParInReg)
            .addImm(PM.Imm)
            .addReg(PM.SrcRegA)
            .addImm(PM.TargetOpc);
      } else if (PM.PseudoOpc == IA64::PSEUDO_CMP_PAR_Z) {
        BuildMI(*C.Head, C.Cmp1, CmpDL, TII->get(IA64::PSEUDO_CMP_PAR_Z),
                FinalBranchPred)
            .addReg(C.ParInReg)
            .addReg(PM.SrcRegA)
            .addImm(PM.TargetOpc);
      } else {
        assert(PM.PseudoOpc == IA64::PSEUDO_TBIT_PAR &&
               "Unexpected parallel compare pseudo");
        BuildMI(*C.Head, C.Cmp1, CmpDL, TII->get(IA64::PSEUDO_TBIT_PAR),
                FinalBranchPred)
            .addReg(C.ParInReg)
            .addReg(PM.SrcRegA)
            .addImm(PM.Imm)
            .addImm(PM.TargetOpc);
      }

      C.Cmp1->eraseFromParent();
      if (C.ParBranchToTail) {
        BranchTBB = C.Tail;
        BranchFBB = C.ExitBB;
      } else {
        BranchTBB = C.ExitBB;
        BranchFBB = C.Tail;
      }
      ++NumParCmpParallel;
    } else {
      // Predicated `.unc` compare: `(UncGuardReg) cmp.*.unc pT, pF = ...`.
      MRI->clearKillFlags(C.UncGuardReg);
      if (C.Def0) {
        for (MachineOperand &MO : C.Def0->defs()) {
          if (MO.isReg() && MO.getReg() == C.UncGuardReg)
            MO.setIsDead(false);
        }
      }

      C.Cmp1->setDesc(TII->get(C.UncOpc));
      int PIdx = C.Cmp1->findFirstPredOperandIdx();
      assert(PIdx != -1 && "Compare must have qualifying predicate operand");
      MachineOperand &QPOp = C.Cmp1->getOperand(PIdx);
      QPOp.setReg(C.UncGuardReg);
      QPOp.setIsKill(false);
      QPOp.setIsUndef(false);

      bool WantOp0ForExit =
          C.CmpGoesToExitOnTrue ? C.Cmp1BranchUsesOp0 : !C.Cmp1BranchUsesOp0;
      MachineOperand &OutOp = C.Cmp1->getOperand(WantOp0ForExit ? 0 : 1);
      OutOp.setIsDead(false);
      FinalBranchPred = OutOp.getReg();
      MRI->constrainRegClass(FinalBranchPred, &IA64::PR_NO0RegClass);
      MRI->clearKillFlags(FinalBranchPred);

      BranchTBB = C.ExitBB;
      BranchFBB = C.Tail;
      ++NumParCmpUnc;
    }

    // Update PHIs in Tail and ExitBB.
    updateTailPHIs(C);
    updateExitPHIs(C);

    // Update CFG edges and probabilities.
    C.CmpBB->removeSuccessor(C.Tail);
    C.CmpBB->removeSuccessor(C.ExitBB);
    C.Head->removeSuccessor(C.CmpBB);
    auto TailIt = llvm::find(C.Head->successors(), C.Tail);
    if (TailIt != C.Head->succ_end())
      C.Head->setSuccProbability(TailIt, NewTailProb);
    C.Head->addSuccessor(C.ExitBB, NewExitProb);
    C.Head->normalizeSuccProbs();

    // Update DomTree and LoopInfo before erasing CmpBB.
    if (DomTree) {
      MachineDomTreeNode *HeadNode = DomTree->getNode(C.Head);
      MachineDomTreeNode *CmpNode = DomTree->getNode(C.CmpBB);
      assert(CmpNode && HeadNode && CmpNode->getIDom() == HeadNode &&
             "CmpBB must be immediately dominated by Head");
      while (!CmpNode->isLeaf())
        DomTree->changeImmediateDominator(*CmpNode->begin(), HeadNode);
      DomTree->eraseNode(C.CmpBB);
    }
    if (Loops)
      Loops->removeBlock(C.CmpBB);

    C.CmpBB->eraseFromParent();

    // Insert the combined conditional branch (omitting redundant fallthrough
    // unconditional jump when BranchFBB is now Head's layout successor).
    SmallVector<MachineOperand, 2> NewCond;
    NewCond.push_back(
        MachineOperand::CreateReg(FinalBranchPred, /*isDef=*/false));
    NewCond.push_back(MachineOperand::CreateReg(IA64::P0, /*isDef=*/false));
    if (C.Head->isLayoutSuccessor(BranchFBB))
      BranchFBB = nullptr;
    TII->insertBranch(*C.Head, BranchTBB, BranchFBB, NewCond, DL);
  }

  bool foldIntraMBBPredLogic() {
    bool Changed = false;

    for (MachineBasicBlock &MBB : *MF) {
      bool MBBChanged = false;
      for (auto I = MBB.begin(), E = MBB.end(); I != E;) {
        MachineInstr &MI = *I++;
        unsigned Opc = MI.getOpcode();

        // Fold SSA `PSEUDO_PRED_NOT pOut = pIn` directly into the producing
        // unpredicated dual-complement compare's complement output (zero ops,
        // works across dominating blocks).
        if (Opc == IA64::PSEUDO_PRED_NOT) {
          Register DstReg = MI.getOperand(0).getReg();
          const MachineOperand &SrcOp = MI.getOperand(1);
          if (DstReg.isVirtual() && !SrcOp.isUndef() &&
              SrcOp.getReg().isVirtual()) {
            MachineInstr *DefMI = MRI->getUniqueVRegDef(SrcOp.getReg());
            if (DefMI && IA64InstrInfo::isDualComplementCompare(*DefMI)) {
              MachineOperand &Op0 = DefMI->getOperand(0);
              MachineOperand &Op1 = DefMI->getOperand(1);
              MachineOperand *OtherOp = nullptr;
              if (Op0.getReg() == SrcOp.getReg())
                OtherOp = &Op1;
              else if (Op1.getReg() == SrcOp.getReg())
                OtherOp = &Op0;
              if (OtherOp) {
                Register CompReg = OtherOp->getReg();
                if (CompReg == IA64::P0) {
                  CompReg = MRI->createVirtualRegister(&IA64::PR_NO0RegClass);
                  OtherOp->setReg(CompReg);
                  OtherOp->setIsDead(false);
                } else if (CompReg.isVirtual()) {
                  OtherOp->setIsDead(false);
                  MRI->constrainRegClass(CompReg, MRI->getRegClass(DstReg));
                } else {
                  CompReg = Register();
                }
                if (CompReg.isValid()) {
                  MRI->clearKillFlags(CompReg);
                  MI.eraseFromParent();
                  MRI->replaceRegWith(DstReg, CompReg);
                  ++NumPredNotFolded;
                  MBBChanged = true;
                  continue;
                }
              }
            }
          }
          continue;
        }

        if (Opc != IA64::PSEUDO_PRED_OR && Opc != IA64::PSEUDO_PRED_AND)
          continue;

        bool IsOrMode = (Opc == IA64::PSEUDO_PRED_OR);
        Register DstReg = MI.getOperand(0).getReg();
        unsigned LHSIdx = IsOrMode ? 1U : 2U;
        unsigned RHSIdx = IsOrMode ? 2U : 3U;
        if (!IsOrMode) {
          Register TmpReg = MI.getOperand(1).getReg();
          if (!TmpReg.isVirtual() || !MRI->use_empty(TmpReg))
            continue;
        }
        if (!DstReg.isVirtual())
          continue;

        const MachineOperand &LHSOp = MI.getOperand(LHSIdx);
        const MachineOperand &RHSOp = MI.getOperand(RHSIdx);
        if (LHSOp.isUndef() || RHSOp.isUndef())
          continue;
        Register LHSReg = LHSOp.getReg();
        Register RHSReg = RHSOp.getReg();
        if (!LHSReg.isVirtual() || !RHSReg.isVirtual() || LHSReg == RHSReg)
          continue;

        MachineInstr *DefL = MRI->getUniqueVRegDef(LHSReg);
        MachineInstr *DefR = MRI->getUniqueVRegDef(RHSReg);
        if (!DefL || !DefR || DefL == DefR || DefL->getParent() != &MBB ||
            DefR->getParent() != &MBB)
          continue;

        auto emitSinglePar = [&](MachineInstr *CmpA, Register RegA,
                                 MachineInstr *CmpB, const ParallelMatch &PM) {
          if (IA64InstrInfo::isDualComplementCompare(*CmpA)) {
            if (unsigned Unc0 = getUncCompareOpc(CmpA->getOpcode()))
              CmpA->setDesc(TII->get(Unc0));
          }
          MRI->constrainRegClass(RegA, &IA64::PR_NO0RegClass);
          MRI->clearKillFlags(RegA);
          if (PM.SrcRegA.isVirtual())
            MRI->clearKillFlags(PM.SrcRegA);
          if (PM.SrcRegB && PM.SrcRegB.isVirtual())
            MRI->clearKillFlags(PM.SrcRegB);

          Register NewPred = MRI->createVirtualRegister(&IA64::PR_NO0RegClass);
          DebugLoc DL = MI.getDebugLoc();
          if (PM.PseudoOpc == IA64::PSEUDO_CMP_PAR_RR) {
            BuildMI(MBB, MI, DL, TII->get(IA64::PSEUDO_CMP_PAR_RR), NewPred)
                .addReg(RegA)
                .addReg(PM.SrcRegA)
                .addReg(PM.SrcRegB)
                .addImm(PM.TargetOpc);
          } else if (PM.PseudoOpc == IA64::PSEUDO_CMP_PAR_IMM) {
            BuildMI(MBB, MI, DL, TII->get(IA64::PSEUDO_CMP_PAR_IMM), NewPred)
                .addReg(RegA)
                .addImm(PM.Imm)
                .addReg(PM.SrcRegA)
                .addImm(PM.TargetOpc);
          } else if (PM.PseudoOpc == IA64::PSEUDO_CMP_PAR_Z) {
            BuildMI(MBB, MI, DL, TII->get(IA64::PSEUDO_CMP_PAR_Z), NewPred)
                .addReg(RegA)
                .addReg(PM.SrcRegA)
                .addImm(PM.TargetOpc);
          } else {
            BuildMI(MBB, MI, DL, TII->get(IA64::PSEUDO_TBIT_PAR), NewPred)
                .addReg(RegA)
                .addReg(PM.SrcRegA)
                .addImm(PM.Imm)
                .addImm(PM.TargetOpc);
          }

          CmpB->eraseFromParent();
          MI.eraseFromParent();
          MRI->replaceRegWith(DstReg, NewPred);
          ++NumIntraMBBPredFolded;
          MBBChanged = true;
        };

        auto emitDualOrAndcm = [&](MachineInstr *CmpA, Register RegA,
                                   Register CompA, MachineInstr *CmpB,
                                   const ParallelMatch &PM, unsigned OrAndcmOpc,
                                   MachineInstr *ExtraMI, Register ExtraDst) {
          if (unsigned Unc0 = getUncCompareOpc(CmpA->getOpcode()))
            CmpA->setDesc(TII->get(Unc0));
          for (MachineOperand &MO : CmpA->defs()) {
            if (MO.isReg() && (MO.getReg() == RegA || MO.getReg() == CompA))
              MO.setIsDead(false);
          }
          MRI->constrainRegClass(RegA, &IA64::PR_NO0RegClass);
          MRI->constrainRegClass(CompA, &IA64::PR_NO0RegClass);
          MRI->clearKillFlags(RegA);
          MRI->clearKillFlags(CompA);
          if (PM.SrcRegA.isVirtual())
            MRI->clearKillFlags(PM.SrcRegA);
          if (PM.SrcRegB && PM.SrcRegB.isVirtual())
            MRI->clearKillFlags(PM.SrcRegB);

          Register NewOr = MRI->createVirtualRegister(&IA64::PR_NO0RegClass);
          Register NewAndcm = MRI->createVirtualRegister(&IA64::PR_NO0RegClass);
          DebugLoc DL = MI.getDebugLoc();
          if (PM.PseudoOpc == IA64::PSEUDO_CMP_PAR_RR) {
            BuildMI(MBB, MI, DL, TII->get(IA64::PSEUDO_CMP_PAR_OR_ANDCM_RR))
                .addReg(NewOr, RegState::Define)
                .addReg(NewAndcm, RegState::Define)
                .addReg(RegA)
                .addReg(CompA)
                .addReg(PM.SrcRegA)
                .addReg(PM.SrcRegB)
                .addImm(OrAndcmOpc);
          } else if (PM.PseudoOpc == IA64::PSEUDO_CMP_PAR_IMM) {
            BuildMI(MBB, MI, DL, TII->get(IA64::PSEUDO_CMP_PAR_OR_ANDCM_IMM))
                .addReg(NewOr, RegState::Define)
                .addReg(NewAndcm, RegState::Define)
                .addReg(RegA)
                .addReg(CompA)
                .addImm(PM.Imm)
                .addReg(PM.SrcRegA)
                .addImm(OrAndcmOpc);
          } else if (PM.PseudoOpc == IA64::PSEUDO_CMP_PAR_Z) {
            BuildMI(MBB, MI, DL, TII->get(IA64::PSEUDO_CMP_PAR_OR_ANDCM_Z))
                .addReg(NewOr, RegState::Define)
                .addReg(NewAndcm, RegState::Define)
                .addReg(RegA)
                .addReg(CompA)
                .addReg(PM.SrcRegA)
                .addImm(OrAndcmOpc);
          } else {
            BuildMI(MBB, MI, DL, TII->get(IA64::PSEUDO_TBIT_PAR_OR_ANDCM))
                .addReg(NewOr, RegState::Define)
                .addReg(NewAndcm, RegState::Define)
                .addReg(RegA)
                .addReg(CompA)
                .addReg(PM.SrcRegA)
                .addImm(PM.Imm)
                .addImm(OrAndcmOpc);
          }

          if (I == ExtraMI->getIterator())
            ++I;
          ExtraMI->eraseFromParent();
          CmpB->eraseFromParent();
          MI.eraseFromParent();
          MRI->replaceRegWith(DstReg, NewOr);
          MRI->replaceRegWith(ExtraDst, NewAndcm);
          ++NumIntraMBBOrAndcmFolded;
          MBBChanged = true;
        };

        // Try both operand orders so either side can serve as the parallel
        // compare CmpB while the other serves as CmpA.
        bool Folded = false;
        std::pair<std::pair<MachineInstr *, Register>,
                  std::pair<MachineInstr *, Register>>
            Orders[2] = {{{DefL, LHSReg}, {DefR, RHSReg}},
                         {{DefR, RHSReg}, {DefL, LHSReg}}};

        // Pass 1: Native parallel compare (including dual-output .or.andcm).
        for (const auto &Ord : Orders) {
          MachineInstr *CmpA = Ord.first.first;
          Register RegA = Ord.first.second;
          MachineInstr *CmpB = Ord.second.first;
          Register RegB = Ord.second.second;

          if (!IA64InstrInfo::isDualComplementCompare(*CmpB) ||
              !hasSafeSSASourceOps(*CmpB))
            continue;
          bool WantOp0B = false;
          Register CompB;
          if (CmpB->getOperand(0).getReg() == RegB) {
            WantOp0B = true;
            CompB = CmpB->getOperand(1).getReg();
          } else if (CmpB->getOperand(1).getReg() == RegB) {
            WantOp0B = false;
            CompB = CmpB->getOperand(0).getReg();
          } else {
            continue;
          }
          if (!MRI->hasOneUse(RegB))
            continue;

          auto PM = tryMatchNativeParallel(*CmpB, WantOp0B, IsOrMode);
          if (!PM)
            continue;

          // Check dual-output `cmp.*.or.andcm` when IsOrMode and CmpA is a
          // dual-complement compare with a virtual complement `CompA`.
          if (IsOrMode && IA64InstrInfo::isDualComplementCompare(*CmpA)) {
            Register CompA = getComplementVReg(CmpA, RegA);
            unsigned OrAndcmOpc = getOrAndcmTargetOpc(PM->TargetOpc);
            if (CompA.isVirtual() && OrAndcmOpc != 0) {
              // Subpattern 1a: `PSEUDO_PRED_OR(p1, p3)` + `PSEUDO_PRED_NOT(or)`
              if (!CompB.isVirtual() || MRI->use_empty(CompB)) {
                MachineInstr *NotMI = nullptr;
                for (auto Scan = I; Scan != E; ++Scan) {
                  if (Scan->getOpcode() == IA64::PSEUDO_PRED_NOT &&
                      Scan->getOperand(1).getReg() == DstReg &&
                      !Scan->getOperand(1).isUndef() &&
                      Scan->getOperand(0).getReg().isVirtual()) {
                    NotMI = &*Scan;
                    break;
                  }
                }
                if (NotMI) {
                  emitDualOrAndcm(CmpA, RegA, CompA, CmpB, *PM, OrAndcmOpc,
                                  NotMI, NotMI->getOperand(0).getReg());
                  Folded = true;
                  break;
                }
              }

              // Subpattern 1b: `PSEUDO_PRED_OR(p1, p3)` +
              //                `PSEUDO_PRED_AND(p2, p4)` on complements!
              if (CompB.isVirtual() && MRI->hasOneUse(CompB)) {
                MachineInstr *AndMI = nullptr;
                for (auto Scan = I; Scan != E; ++Scan) {
                  if (Scan->getOpcode() == IA64::PSEUDO_PRED_AND &&
                      Scan->getOperand(0).getReg().isVirtual() &&
                      Scan->getOperand(1).getReg().isVirtual() &&
                      MRI->use_empty(Scan->getOperand(1).getReg()) &&
                      !Scan->getOperand(2).isUndef() &&
                      !Scan->getOperand(3).isUndef()) {
                    Register AL = Scan->getOperand(2).getReg();
                    Register AR = Scan->getOperand(3).getReg();
                    if ((AL == CompA && AR == CompB) ||
                        (AL == CompB && AR == CompA)) {
                      AndMI = &*Scan;
                      break;
                    }
                  }
                }
                if (AndMI) {
                  emitDualOrAndcm(CmpA, RegA, CompA, CmpB, *PM, OrAndcmOpc,
                                  AndMI, AndMI->getOperand(0).getReg());
                  Folded = true;
                  break;
                }
              }
            }
          }

          // Single-output parallel compare: CmpB's complement must be unused.
          if (CompB.isVirtual() && !MRI->use_empty(CompB))
            continue;

          bool ExistingParIsOr = false;
          bool CmpAValid =
              IA64InstrInfo::isDualComplementCompare(*CmpA) ||
              (isParallelPseudo(*CmpA, ExistingParIsOr) &&
               ExistingParIsOr == IsOrMode);
          if (!CmpAValid)
            continue;

          emitSinglePar(CmpA, RegA, CmpB, *PM);
          Folded = true;
          break;
        }

        if (Folded)
          continue;

        // Pass 2: For `PSEUDO_PRED_AND` with a non-parallelizable compare
        // (e.g. 2-reg cmp.lt / cmp.ltu / fcmp), lower to `(RegA) cmpB.unc`.
        if (!IsOrMode) {
          for (const auto &Ord : Orders) {
            Register RegA = Ord.first.second;
            MachineInstr *CmpB = Ord.second.first;
            Register RegB = Ord.second.second;

            if (!IA64InstrInfo::isDualComplementCompare(*CmpB) ||
                !hasSafeSSASourceOps(*CmpB) || !MRI->hasOneUse(RegB))
              continue;
            Register CompB = (CmpB->getOperand(0).getReg() == RegB)
                                 ? CmpB->getOperand(1).getReg()
                                 : CmpB->getOperand(0).getReg();
            if (CompB.isVirtual() && !MRI->use_empty(CompB))
              continue;

            unsigned UncOpc = getUncCompareOpc(CmpB->getOpcode());
            if (UncOpc == 0 && isAlreadyUncCompareOpc(CmpB->getOpcode()))
              UncOpc = CmpB->getOpcode();
            if (UncOpc == 0)
              continue;

            MRI->constrainRegClass(RegA, &IA64::PR_NO0RegClass);
            MRI->clearKillFlags(RegA);
            for (const MachineOperand &MO : CmpB->uses()) {
              if (MO.isReg() && MO.getReg().isVirtual())
                MRI->clearKillFlags(MO.getReg());
            }

            MBB.splice(MI.getIterator(), &MBB, CmpB->getIterator());
            CmpB->setDesc(TII->get(UncOpc));
            int PIdx = CmpB->findFirstPredOperandIdx();
            assert(PIdx != -1 && "Compare must have qualifying predicate");
            MachineOperand &QPOp = CmpB->getOperand(PIdx);
            QPOp.setReg(RegA);
            QPOp.setIsKill(false);
            QPOp.setIsUndef(false);

            for (MachineOperand &MO : CmpB->defs()) {
              if (MO.isReg() && MO.getReg() == RegB)
                MO.setIsDead(false);
            }
            MRI->constrainRegClass(RegB, &IA64::PR_NO0RegClass);
            MI.eraseFromParent();
            MRI->replaceRegWith(DstReg, RegB);
            ++NumIntraMBBPredFolded;
            MBBChanged = true;
            break;
          }
        }
      }

      if (MBBChanged) {
        if (Traces)
          Traces->invalidate(&MBB);
        Changed = true;
      }
    }

    return Changed;
  }

public:
  IA64ParallelComparesImpl(const MachineBranchProbabilityInfo *MBPI,
                           MachineDominatorTree *DomTree,
                           MachineLoopInfo *Loops, MachineTraceMetrics *Traces)
      : MBPI(MBPI), DomTree(DomTree), Loops(Loops), Traces(Traces) {}

  bool run(MachineFunction &MF) {
    if (!EnableIA64ParallelCompares)
      return false;
    if (!MF.getProperties().hasIsSSA() || !MF.getRegInfo().isSSA())
      return false;

    this->MF = &MF;
    STI = &MF.getSubtarget<IA64Subtarget>();
    TII = STI->getInstrInfo();
    MRI = &MF.getRegInfo();
    MinInstr = nullptr;
    MinSize = MF.getFunction().hasMinSize();

    bool Changed = false;
    // First fold intra-MBB PSEUDO_PRED_{OR,AND} compare trees into O(1)-depth
    // parallel compares (including dual-output `cmp.*.or.andcm`).
    Changed |= foldIntraMBBPredLogic();

    // Snapshot dominator tree pre-order before mutating CFG/DomTree so erasing
    // collapsed CmpBBs cannot invalidate DomTree traversal iterators.
    SmallVector<MachineBasicBlock *, 32> Blocks;
    for (MachineDomTreeNode *Node : depth_first(DomTree))
      Blocks.push_back(Node->getBlock());

    SmallPtrSet<MachineBasicBlock *, 16> ErasedBlocks;
    for (MachineBasicBlock *Head : Blocks) {
      if (ErasedBlocks.contains(Head))
        continue;
      Candidate C;
      while (findCandidate(Head, C) && shouldConvert(C)) {
        ErasedBlocks.insert(C.CmpBB);
        convert(C);
        Changed = true;
      }
    }
    return Changed;
  }
};

class IA64ParallelComparesLegacy : public MachineFunctionPass {
public:
  static char ID;

  IA64ParallelComparesLegacy() : MachineFunctionPass(ID) {
    initializeIA64ParallelComparesLegacyPass(*PassRegistry::getPassRegistry());
  }

  StringRef getPassName() const override {
    return "IA-64 SSA Parallel Compare Formation";
  }

  MachineFunctionProperties getRequiredProperties() const override {
    return MachineFunctionProperties().setIsSSA();
  }

  void getAnalysisUsage(AnalysisUsage &AU) const override {
    AU.addRequired<MachineBranchProbabilityInfoWrapperPass>();
    AU.addRequired<MachineDominatorTreeWrapperPass>();
    AU.addPreserved<MachineDominatorTreeWrapperPass>();
    AU.addRequired<MachineLoopInfoWrapperPass>();
    AU.addPreserved<MachineLoopInfoWrapperPass>();
    AU.addRequired<MachineTraceMetricsWrapperPass>();
    AU.addPreserved<MachineTraceMetricsWrapperPass>();
    MachineFunctionPass::getAnalysisUsage(AU);
  }

  bool runOnMachineFunction(MachineFunction &MF) override {
    if (skipFunction(MF.getFunction()))
      return false;
    const auto *MBPI =
        &getAnalysis<MachineBranchProbabilityInfoWrapperPass>().getMBPI();
    auto *DomTree =
        &getAnalysis<MachineDominatorTreeWrapperPass>().getDomTree();
    auto *Loops = &getAnalysis<MachineLoopInfoWrapperPass>().getLI();
    auto *Traces = &getAnalysis<MachineTraceMetricsWrapperPass>().getMTM();
    IA64ParallelComparesImpl Impl(MBPI, DomTree, Loops, Traces);
    return Impl.run(MF);
  }
};

} // end anonymous namespace

char IA64ParallelComparesLegacy::ID = 0;

INITIALIZE_PASS_BEGIN(IA64ParallelComparesLegacy, "ia64-parallel-compares",
                      "IA-64 SSA Parallel Compare Formation", false, false)
INITIALIZE_PASS_DEPENDENCY(MachineBranchProbabilityInfoWrapperPass)
INITIALIZE_PASS_DEPENDENCY(MachineDominatorTreeWrapperPass)
INITIALIZE_PASS_DEPENDENCY(MachineLoopInfoWrapperPass)
INITIALIZE_PASS_DEPENDENCY(MachineTraceMetricsWrapperPass)
INITIALIZE_PASS_END(IA64ParallelComparesLegacy, "ia64-parallel-compares",
                    "IA-64 SSA Parallel Compare Formation", false, false)

FunctionPass *llvm::createIA64ParallelComparesPass() {
  return new IA64ParallelComparesLegacy();
}

PreservedAnalyses
IA64ParallelComparesPass::run(MachineFunction &MF,
                              MachineFunctionAnalysisManager &MFAM) {
  MFPropsModifier _(*this, MF);
  const auto *MBPI = &MFAM.getResult<MachineBranchProbabilityAnalysis>(MF);
  auto *DomTree = &MFAM.getResult<MachineDominatorTreeAnalysis>(MF);
  auto *Loops = &MFAM.getResult<MachineLoopAnalysis>(MF);
  auto *Traces = &MFAM.getResult<MachineTraceMetricsAnalysis>(MF);

  IA64ParallelComparesImpl Impl(MBPI, DomTree, Loops, Traces);
  if (!Impl.run(MF))
    return PreservedAnalyses::all();

  PreservedAnalyses PA = getMachineFunctionPassPreservedAnalyses();
  PA.preserve<MachineDominatorTreeAnalysis>();
  PA.preserve<MachineLoopAnalysis>();
  PA.preserve<MachineTraceMetricsAnalysis>();
  return PA;
}
