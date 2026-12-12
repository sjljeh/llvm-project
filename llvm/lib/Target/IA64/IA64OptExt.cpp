//===-- IA64OptExt.cpp - Pre-RA SSA Redundant Extension Elimination -------===//
//
// Part of the LLVM Project, under the Apache License v2.0 with LLVM Exceptions.
// See https://llvm.org/LICENSE.txt for license information.
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
//
//===----------------------------------------------------------------------===//
//
// Pure-SSA pre-RA pass eliminating provably redundant IA-64 sign/zero
// extension instructions (sxt1/sxt2/sxt4/zxt1/zxt2/zxt4) across basic-block
// and PHI boundaries via:
//   1. Forward known leading zero/sign bit propagation across dominating SSA
//      defs, constants, narrow loads, extracts, selects, and acyclic PHIs
//      (including stripping intermediate wider-or-equal sxt/zxt ops).
//   2. Backward demanded-bit analysis when every non-debug use only inspects
//      bits within the extension width (cmp4.*, st1/2/4 value, narrower ext).
//
//===----------------------------------------------------------------------===//

#include "IA64.h"
#include "IA64InstrInfo.h"
#include "IA64Subtarget.h"
#include "llvm/ADT/SmallPtrSet.h"
#include "llvm/ADT/Statistic.h"
#include "llvm/CodeGen/MFPropsModifier.h"
#include "llvm/CodeGen/MachineBasicBlock.h"
#include "llvm/CodeGen/MachineBlockFrequencyInfo.h"
#include "llvm/CodeGen/MachineBranchProbabilityInfo.h"
#include "llvm/CodeGen/MachineDominators.h"
#include "llvm/CodeGen/MachineFunction.h"
#include "llvm/CodeGen/MachineFunctionPass.h"
#include "llvm/CodeGen/MachineInstr.h"
#include "llvm/CodeGen/MachineLoopInfo.h"
#include "llvm/CodeGen/MachineRegisterInfo.h"
#include "llvm/IR/Function.h"
#include "llvm/InitializePasses.h"
#include "llvm/Support/CommandLine.h"
#include "llvm/Support/MathExtras.h"
#include <algorithm>
#include <cstdint>

#define DEBUG_TYPE "ia64-opt-ext"

using namespace llvm;

STATISTIC(NumRedundantExtElimForward,
          "Number of redundant sxt/zxt instructions eliminated via known bits");
STATISTIC(NumRedundantExtElimDemanded,
          "Number of redundant sxt/zxt instructions eliminated via demanded bits");

static cl::opt<bool> EnableIA64OptExt(
    "ia64-enable-opt-ext", cl::init(true), cl::Hidden,
    cl::desc("Enable IA-64 pre-RA SSA redundant sxt/zxt elimination"));

namespace {

struct ExtInfo {
  bool IsSigned = false;
  uint8_t Width = 0; // 8, 16, or 32
};

struct BitProps {
  uint8_t ZeroBits = 0; // Guaranteed leading zero bits in [63:0] (0..64)
  uint8_t SignBits = 0; // Guaranteed identical top sign bits in [63:0] (0..64)
};

static bool getExtInfo(unsigned Opc, ExtInfo &Out) {
  switch (Opc) {
  case IA64::SXT1:
    Out = {true, 8};
    return true;
  case IA64::SXT2:
    Out = {true, 16};
    return true;
  case IA64::SXT4:
    Out = {true, 32};
    return true;
  case IA64::ZXT1:
    Out = {false, 8};
    return true;
  case IA64::ZXT2:
    Out = {false, 16};
    return true;
  case IA64::ZXT4:
    Out = {false, 32};
    return true;
  default:
    return false;
  }
}

static bool isUnpredicated(const MachineInstr &MI) {
  int PIdx = MI.findFirstPredOperandIdx();
  if (PIdx == -1)
    return true;
  const MachineOperand &P = MI.getOperand(PIdx);
  return P.isReg() && P.getReg() == IA64::P0;
}

static BitProps propsFromImm(int64_t Val) {
  uint64_t U = static_cast<uint64_t>(Val);
  uint8_t Z = static_cast<uint8_t>(llvm::countl_zero(U));
  uint8_t S = (Val < 0) ? static_cast<uint8_t>(llvm::countl_one(U)) : Z;
  return {Z, S};
}

static BitProps meetProps(BitProps A, BitProps B) {
  return {std::min(A.ZeroBits, B.ZeroBits), std::min(A.SignBits, B.SignBits)};
}

static bool satisfiesExt(BitProps P, ExtInfo Ext) {
  if (Ext.IsSigned)
    return P.SignBits >= static_cast<uint8_t>(65 - Ext.Width);
  return P.ZeroBits >= static_cast<uint8_t>(64 - Ext.Width);
}

static BitProps computeRegBitProps(Register Reg, const MachineRegisterInfo &MRI,
                                   SmallPtrSetImpl<const MachineInstr *> &Visited,
                                   unsigned Depth) {
  if (!Reg.isValid() || Depth > 8)
    return {0, 0};
  if (Reg == IA64::R0)
    return {64, 64};
  if (!Reg.isVirtual())
    return {0, 0};

  const MachineInstr *DefMI = MRI.getUniqueVRegDef(Reg);
  if (!DefMI || !Visited.insert(DefMI).second)
    return {0, 0};

  unsigned Opc = DefMI->getOpcode();
  if (Opc == TargetOpcode::COPY) {
    const MachineOperand &Src = DefMI->getOperand(1);
    if (Src.isReg() && !Src.isUndef() && Src.getSubReg() == 0 &&
        DefMI->getOperand(0).getSubReg() == 0)
      return computeRegBitProps(Src.getReg(), MRI, Visited, Depth + 1);
    return {0, 0};
  }

  if (Opc == TargetOpcode::PHI) {
    if (DefMI->getNumOperands() < 3)
      return {0, 0};
    BitProps Acc = {64, 64};
    for (unsigned I = 1, E = DefMI->getNumOperands(); I + 1 < E; I += 2) {
      const MachineOperand &Op = DefMI->getOperand(I);
      if (!Op.isReg() || Op.isUndef() || Op.getSubReg() != 0)
        return {0, 0};
      SmallPtrSet<const MachineInstr *, 16> BranchVisited(Visited.begin(),
                                                          Visited.end());
      BitProps Sub =
          computeRegBitProps(Op.getReg(), MRI, BranchVisited, Depth + 1);
      Acc = meetProps(Acc, Sub);
      if (Acc.ZeroBits == 0 && Acc.SignBits == 0)
        return Acc;
    }
    return Acc;
  }

  if (Opc == IA64::PSEUDO_SELECT_GR && DefMI->getNumOperands() >= 4) {
    const MachineOperand &TOp = DefMI->getOperand(2);
    const MachineOperand &FOp = DefMI->getOperand(3);
    if (DefMI->getOperand(0).getSubReg() != 0 || !TOp.isReg() ||
        TOp.isUndef() || TOp.getSubReg() != 0 || !FOp.isReg() ||
        FOp.isUndef() || FOp.getSubReg() != 0)
      return {0, 0};
    SmallPtrSet<const MachineInstr *, 16> VisT(Visited.begin(), Visited.end());
    SmallPtrSet<const MachineInstr *, 16> VisF(Visited.begin(), Visited.end());
    return meetProps(computeRegBitProps(TOp.getReg(), MRI, VisT, Depth + 1),
                     computeRegBitProps(FOp.getReg(), MRI, VisF, Depth + 1));
  }

  if (!isUnpredicated(*DefMI))
    return {0, 0};

  // Only inspect primary result register (operand 0); post-inc loads also
  // define operand 1 ($r3_wb) which is a 64-bit pointer.
  if (DefMI->getNumOperands() < 1 || !DefMI->getOperand(0).isReg() ||
      DefMI->getOperand(0).getReg() != Reg)
    return {0, 0};

  switch (Opc) {
  case IA64::PSEUDO_MOV_IMM64:
  case IA64::MOVL:
    if (DefMI->getNumOperands() >= 2 && DefMI->getOperand(1).isImm())
      return propsFromImm(DefMI->getOperand(1).getImm());
    return {0, 0};
  case IA64::ADDS:
  case IA64::ADDL:
    if (DefMI->getNumOperands() >= 3 && DefMI->getOperand(1).isImm() &&
        DefMI->getOperand(2).isReg() && DefMI->getOperand(2).getReg() == IA64::R0)
      return propsFromImm(DefMI->getOperand(1).getImm());
    return {0, 0};
  case IA64::LD1:
  case IA64::LD1_ACQ:
  case IA64::LD1_BIAS:
  case IA64::LD1_S:
  case IA64::LD1_A:
  case IA64::LD1_SA:
  case IA64::LD1_IMM:
  case IA64::LD1_REG:
  case IA64::LD1_C_CLR:
  case IA64::LD1_C_NC:
  case IA64::ZXT1:
    return {56, 56};
  case IA64::LD2:
  case IA64::LD2_ACQ:
  case IA64::LD2_BIAS:
  case IA64::LD2_S:
  case IA64::LD2_A:
  case IA64::LD2_SA:
  case IA64::LD2_IMM:
  case IA64::LD2_REG:
  case IA64::LD2_C_CLR:
  case IA64::LD2_C_NC:
  case IA64::ZXT2:
    return {48, 48};
  case IA64::LD4:
  case IA64::LD4_ACQ:
  case IA64::LD4_BIAS:
  case IA64::LD4_S:
  case IA64::LD4_A:
  case IA64::LD4_SA:
  case IA64::LD4_IMM:
  case IA64::LD4_REG:
  case IA64::LD4_C_CLR:
  case IA64::LD4_C_NC:
  case IA64::ZXT4:
    return {32, 32};
  case IA64::SXT1:
    return {0, 57};
  case IA64::SXT2:
    return {0, 49};
  case IA64::SXT4:
    return {0, 33};
  case IA64::EXTR_U:
    if (DefMI->getNumOperands() >= 4 && DefMI->getOperand(3).isImm()) {
      int64_t Len = DefMI->getOperand(3).getImm();
      if (Len >= 1 && Len <= 64) {
        uint8_t Z = static_cast<uint8_t>(64 - Len);
        return {Z, Z};
      }
    }
    return {0, 0};
  case IA64::EXTR:
    if (DefMI->getNumOperands() >= 4 && DefMI->getOperand(3).isImm()) {
      int64_t Len = DefMI->getOperand(3).getImm();
      if (Len >= 1 && Len <= 64)
        return {0, static_cast<uint8_t>(65 - Len)};
    }
    return {0, 0};
  case IA64::AND_IMM:
    if (DefMI->getNumOperands() >= 2 && DefMI->getOperand(1).isImm()) {
      int64_t Imm = DefMI->getOperand(1).getImm();
      if (Imm >= 0) {
        uint8_t Z =
            static_cast<uint8_t>(llvm::countl_zero(static_cast<uint64_t>(Imm)));
        return {Z, Z};
      }
    }
    return {0, 0};
  case IA64::POPCNT:
  case IA64::CLZ:
    return {57, 57};
  default:
    return {0, 0};
  }
}

static bool isCmp4Opcode(unsigned Opc) {
  switch (Opc) {
  case IA64::CMP4_EQ:
  case IA64::CMP4_EQ_UNC:
  case IA64::CMP4_LT:
  case IA64::CMP4_LT_UNC:
  case IA64::CMP4_LTU:
  case IA64::CMP4_LTU_UNC:
  case IA64::CMP4_EQ_AND:
  case IA64::CMP4_NE_AND:
  case IA64::CMP4_EQ_OR:
  case IA64::CMP4_NE_OR:
  case IA64::CMP4_EQ_OR_ANDCM:
  case IA64::CMP4_NE_OR_ANDCM:
  case IA64::CMP4_GT_AND_Z:
  case IA64::CMP4_LE_AND_Z:
  case IA64::CMP4_GE_AND_Z:
  case IA64::CMP4_LT_AND_Z:
  case IA64::CMP4_GT_OR_Z:
  case IA64::CMP4_LE_OR_Z:
  case IA64::CMP4_GE_OR_Z:
  case IA64::CMP4_LT_OR_Z:
  case IA64::CMP4_GT_OR_ANDCM_Z:
  case IA64::CMP4_LE_OR_ANDCM_Z:
  case IA64::CMP4_GE_OR_ANDCM_Z:
  case IA64::CMP4_LT_OR_ANDCM_Z:
  case IA64::CMP4_EQ_IMM:
  case IA64::CMP4_EQ_UNC_IMM:
  case IA64::CMP4_LT_IMM:
  case IA64::CMP4_LT_UNC_IMM:
  case IA64::CMP4_LTU_IMM:
  case IA64::CMP4_LTU_UNC_IMM:
  case IA64::CMP4_EQ_AND_IMM:
  case IA64::CMP4_NE_AND_IMM:
  case IA64::CMP4_EQ_OR_IMM:
  case IA64::CMP4_NE_OR_IMM:
  case IA64::CMP4_EQ_OR_ANDCM_IMM:
  case IA64::CMP4_NE_OR_ANDCM_IMM:
    return true;
  default:
    return false;
  }
}

/// Return the maximum number of low bits (1..64) demanded by operand \p OpIdx
/// of \p UseMI (returns 64 conservatively for all other operands/instructions).
static uint8_t getOperandDemandedBits(const MachineInstr &UseMI,
                                      unsigned OpIdx) {
  unsigned Opc = UseMI.getOpcode();
  switch (Opc) {
  case IA64::ST1:
  case IA64::ST1_REL:
    return (OpIdx == 1) ? 8 : 64;
  case IA64::ST1_IMM:
    return (OpIdx == 2) ? 8 : 64;
  case IA64::ST2:
  case IA64::ST2_REL:
    return (OpIdx == 1) ? 16 : 64;
  case IA64::ST2_IMM:
    return (OpIdx == 2) ? 16 : 64;
  case IA64::ST4:
  case IA64::ST4_REL:
    return (OpIdx == 1) ? 32 : 64;
  case IA64::ST4_IMM:
    return (OpIdx == 2) ? 32 : 64;
  case IA64::SXT1:
  case IA64::ZXT1:
    return (OpIdx == 1) ? 8 : 64;
  case IA64::SXT2:
  case IA64::ZXT2:
    return (OpIdx == 1) ? 16 : 64;
  case IA64::SXT4:
  case IA64::ZXT4:
    return (OpIdx == 1) ? 32 : 64;
  case IA64::EXTR:
  case IA64::EXTR_U:
    if (OpIdx == 1 && UseMI.getNumOperands() >= 4 &&
        UseMI.getOperand(2).isImm() && UseMI.getOperand(3).isImm()) {
      int64_t Pos = UseMI.getOperand(2).getImm();
      int64_t Len = UseMI.getOperand(3).getImm();
      if (Pos >= 0 && Len >= 1 && Pos + Len <= 64)
        return static_cast<uint8_t>(Pos + Len);
    }
    return 64;
  case IA64::DEP_Z:
    if (OpIdx == 1 && UseMI.getNumOperands() >= 4 &&
        UseMI.getOperand(3).isImm()) {
      int64_t Len = UseMI.getOperand(3).getImm();
      if (Len >= 1 && Len <= 64)
        return static_cast<uint8_t>(Len);
    }
    return 64;
  default:
    break;
  }
  if (isCmp4Opcode(Opc)) {
    int PIdx = UseMI.findFirstPredOperandIdx();
    if (OpIdx >= 2 && OpIdx < UseMI.getDesc().getNumOperands() &&
        !UseMI.getOperand(OpIdx).isImplicit() && static_cast<int>(OpIdx) != PIdx)
      return 32;
  }
  return 64;
}

static bool runIA64OptExt(MachineFunction &MF) {
  if (!EnableIA64OptExt || MF.getFunction().hasOptNone())
    return false;
  if (!MF.getProperties().hasIsSSA())
    return false;

  MachineRegisterInfo &MRI = MF.getRegInfo();
  bool Changed = false;

  for (MachineBasicBlock &MBB : MF) {
    for (auto It = MBB.begin(), End = MBB.end(); It != End;) {
      MachineInstr &MI = *It++;
      ExtInfo Ext;
      if (!getExtInfo(MI.getOpcode(), Ext))
        continue;
      if (!isUnpredicated(MI) || MI.getNumOperands() < 3)
        continue;

      const MachineOperand &DstOp = MI.getOperand(0);
      const MachineOperand &SrcOp = MI.getOperand(1);
      if (!DstOp.isReg() || !DstOp.isDef() || !DstOp.getReg().isVirtual() ||
          DstOp.getSubReg() != 0 || DstOp.isDead())
        continue;
      if (!SrcOp.isReg() || SrcOp.isUndef() || !SrcOp.getReg().isVirtual() ||
          SrcOp.getSubReg() != 0)
        continue;

      Register DstReg = DstOp.getReg();
      Register SrcReg = SrcOp.getReg();
      if (MRI.use_nodbg_empty(DstReg))
        continue;

      // 1. Forward known sign/zero bits check, also stripping intermediate
      //    wider-or-equal extensions (e.g. zxt2(sxt2(ld2)) -> ld2).
      Register ForwardRepl;
      Register Cur = SrcReg;
      for (unsigned Step = 0; Step < 4 && Cur.isVirtual(); ++Step) {
        SmallPtrSet<const MachineInstr *, 16> Visited;
        BitProps Props = computeRegBitProps(Cur, MRI, Visited, 0);
        if (satisfiesExt(Props, Ext)) {
          ForwardRepl = Cur;
          break;
        }
        const MachineInstr *DefMI = MRI.getUniqueVRegDef(Cur);
        if (!DefMI)
          break;
        if (DefMI->isCopy() && DefMI->getNumOperands() >= 2 &&
            DefMI->getOperand(1).isReg() && !DefMI->getOperand(1).isUndef() &&
            DefMI->getOperand(1).getSubReg() == 0 &&
            DefMI->getOperand(0).getSubReg() == 0 &&
            DefMI->getOperand(1).getReg().isVirtual()) {
          Cur = DefMI->getOperand(1).getReg();
          continue;
        }
        ExtInfo DefExt;
        if (getExtInfo(DefMI->getOpcode(), DefExt) && DefExt.Width >= Ext.Width &&
            isUnpredicated(*DefMI) && DefMI->getNumOperands() >= 2 &&
            DefMI->getOperand(1).isReg() && !DefMI->getOperand(1).isUndef() &&
            DefMI->getOperand(1).getSubReg() == 0 &&
            DefMI->getOperand(1).getReg().isVirtual()) {
          Cur = DefMI->getOperand(1).getReg();
          continue;
        }
        break;
      }

      if (ForwardRepl.isValid()) {
        if (MRI.constrainRegClass(ForwardRepl, MRI.getRegClass(DstReg))) {
          MRI.replaceRegWith(DstReg, ForwardRepl);
          MRI.clearKillFlags(ForwardRepl);
          MI.eraseFromParent();
          ++NumRedundantExtElimForward;
          Changed = true;
          continue;
        }
      }

      // 2. Backward demanded-bits check: if every non-debug use only inspects
      //    bits within Ext.Width, replace non-debug uses with SrcReg directly.
      bool AllUsesNarrow = true;
      for (const MachineOperand &MO : MRI.use_nodbg_operands(DstReg)) {
        if (MO.isUndef() || MO.getSubReg() != 0) {
          AllUsesNarrow = false;
          break;
        }
        const MachineInstr &UseMI = *MO.getParent();
        unsigned OpIdx = UseMI.getOperandNo(&MO);
        if (getOperandDemandedBits(UseMI, OpIdx) > Ext.Width) {
          AllUsesNarrow = false;
          break;
        }
      }
      if (AllUsesNarrow &&
          MRI.constrainRegClass(SrcReg, MRI.getRegClass(DstReg))) {
        for (MachineOperand &MO :
             llvm::make_early_inc_range(MRI.use_operands(DstReg))) {
          if (MO.isDebug())
            MO.setReg(Register());
          else {
            MO.setReg(SrcReg);
            MO.setIsKill(false);
          }
        }
        MRI.clearKillFlags(SrcReg);
        MI.eraseFromParent();
        ++NumRedundantExtElimDemanded;
        Changed = true;
      }
    }
  }

  return Changed;
}

class IA64OptExtLegacy : public MachineFunctionPass {
public:
  static char ID;

  IA64OptExtLegacy() : MachineFunctionPass(ID) {
    initializeIA64OptExtLegacyPass(*PassRegistry::getPassRegistry());
  }

  StringRef getPassName() const override {
    return "IA-64 SSA Redundant Extension Elimination";
  }

  void getAnalysisUsage(AnalysisUsage &AU) const override {
    AU.setPreservesCFG();
    AU.addPreserved<MachineDominatorTreeWrapperPass>();
    AU.addPreserved<MachineLoopInfoWrapperPass>();
    AU.addPreserved<MachineBranchProbabilityInfoWrapperPass>();
    AU.addPreserved<MachineBlockFrequencyInfoWrapperPass>();
    MachineFunctionPass::getAnalysisUsage(AU);
  }

  MachineFunctionProperties getRequiredProperties() const override {
    return MachineFunctionProperties().setIsSSA();
  }

  bool runOnMachineFunction(MachineFunction &MF) override {
    if (skipFunction(MF.getFunction()))
      return false;
    return runIA64OptExt(MF);
  }
};

} // end anonymous namespace

char IA64OptExtLegacy::ID = 0;

INITIALIZE_PASS(IA64OptExtLegacy, DEBUG_TYPE,
                "IA-64 SSA Redundant Extension Elimination", false, false)

FunctionPass *llvm::createIA64OptExtPass() { return new IA64OptExtLegacy(); }

PreservedAnalyses IA64OptExtPass::run(MachineFunction &MF,
                                      MachineFunctionAnalysisManager &MFAM) {
  MFPropsModifier _(*this, MF);
  if (!runIA64OptExt(MF))
    return PreservedAnalyses::all();
  auto PA = getMachineFunctionPassPreservedAnalyses();
  PA.preserveSet<CFGAnalyses>();
  PA.preserve<MachineDominatorTreeAnalysis>();
  PA.preserve<MachineLoopAnalysis>();
  PA.preserve<MachineBranchProbabilityAnalysis>();
  PA.preserve<MachineBlockFrequencyAnalysis>();
  return PA;
}
