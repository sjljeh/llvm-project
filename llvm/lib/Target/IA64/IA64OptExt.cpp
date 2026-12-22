//===-- IA64OptExt.cpp - Pre-RA SSA Redundant Extension Elimination -------===//
//
// Part of the LLVM Project, under the Apache License v2.0 with LLVM Exceptions.
// See https://llvm.org/LICENSE.txt for license information.
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
//
//===----------------------------------------------------------------------===//
//
// Pure-SSA pre-RA pass performing:
//   1. Forward known leading zero/sign bit propagation across dominating SSA
//      defs, constants, narrow loads, extracts, deposits, bit/ALU ops,
//      addp4/shladdp4, selects, and PHIs to eliminate redundant extensions
//      (sxt1/sxt2/sxt4/zxt1/zxt2/zxt4 and zero-extending addp4 r, r0).
//   2. Sound 64-bit cmp.* -> 32-bit cmp4.* narrowing whenever both operands
//      satisfy the compare relation's exact 32-bit signed/unsigned invariant
//      (Intel SDM Vol. 3).
//   3. Backward demanded-bit analysis eliminating extensions whose non-debug
//      uses only inspect bits within the extension width (cmp4.*, st1/2/4,
//      addp4/shladdp4 r2, narrower ext, dep/dep.z/extr, and low-bit-preserving
//      ALU/copy/select/PHI chains).
//   4. Same-basic-block operand bypassing on remaining cmp4.* instructions to
//      break 1-cycle RAW barriers after surviving 32-bit extensions.
//
//===----------------------------------------------------------------------===//

#include "IA64.h"
#include "IA64InstrInfo.h"
#include "IA64Subtarget.h"
#include "MCTargetDesc/IA64BaseInfo.h"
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
          "Number of redundant sxt/zxt/addp4 extensions eliminated via known bits");
STATISTIC(NumRedundantExtElimDemanded,
          "Number of redundant sxt/zxt/addp4 extensions eliminated via demanded bits");
STATISTIC(NumComparesNarrowedToCmp4,
          "Number of 64-bit cmp.* instructions narrowed to 32-bit cmp4.*");
STATISTIC(NumSignBitSxtFoldedToTbit,
          "Number of sxt1/sxt2/extr sign-bit compares folded to tbit");
STATISTIC(NumCmp4ExtOperandsBypassed,
          "Number of same-BB 32-bit extension operands bypassed into cmp4.*");

static cl::opt<bool> EnableIA64OptExt(
    "ia64-enable-opt-ext", cl::init(true), cl::Hidden,
    cl::desc("Enable IA-64 pre-RA SSA redundant extension and cmp4 optimization"));

namespace {

struct ExtInfo {
  bool IsSigned = false;
  uint8_t Width = 0; // 8, 16, or 32
};

struct BitProps {
  uint8_t ZeroBits = 0; // Guaranteed leading zero bits in [63:0] (0..64)
  uint8_t SignBits = 0; // Guaranteed identical top sign bits in [63:0] (0..64)
};

static bool getExtInfo(const MachineInstr &MI, ExtInfo &Out) {
  switch (MI.getOpcode()) {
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
  case IA64::ADDP4:
    // addp4 r1 = r2, r0 zero-extends r2{31:0} and copies r0{31:30}=0 into
    // r1{62:61}, preserving NaT(r2): exact zxt4.
    if (MI.getNumOperands() >= 4 && MI.getOperand(2).isReg() &&
        !MI.getOperand(2).isUndef() && MI.getOperand(2).getSubReg() == 0 &&
        MI.getOperand(2).getReg() == IA64::R0) {
      Out = {false, 32};
      return true;
    }
    return false;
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

static BitProps addBitProps(BitProps A, BitProps B) {
  uint8_t Z = std::min(A.ZeroBits, B.ZeroBits);
  uint8_t S = std::min(A.SignBits, B.SignBits);
  uint8_t OutZ = (Z >= 1) ? static_cast<uint8_t>(Z - 1) : 0;
  uint8_t OutS = (S >= 2) ? static_cast<uint8_t>(S - 1) : 0;
  return {OutZ, std::max(OutZ, OutS)};
}

static BitProps subBitProps(BitProps A, BitProps B) {
  uint8_t S = std::min(A.SignBits, B.SignBits);
  uint8_t OutS = (S >= 2) ? static_cast<uint8_t>(S - 1) : 0;
  return {0, OutS};
}

static BitProps andBitProps(BitProps A, BitProps B) {
  uint8_t Z = std::max(A.ZeroBits, B.ZeroBits);
  uint8_t S = std::max(Z, std::min(A.SignBits, B.SignBits));
  return {Z, S};
}

static BitProps andcmBitProps(BitProps A, BitProps B) {
  // A & ~B: leading zeros of A stay zero; top min(S_A, S_B) bits are uniform.
  uint8_t Z = A.ZeroBits;
  uint8_t S = std::max(Z, std::min(A.SignBits, B.SignBits));
  return {Z, S};
}

static bool satisfiesExt(BitProps P, ExtInfo Ext) {
  if (Ext.IsSigned)
    return P.SignBits >= static_cast<uint8_t>(65 - Ext.Width);
  return P.ZeroBits >= static_cast<uint8_t>(64 - Ext.Width);
}

static BitProps computeRegBitProps(Register Reg, const MachineRegisterInfo &MRI,
                                   SmallPtrSetImpl<const MachineInstr *> &Visited,
                                   unsigned Depth, unsigned &Budget) {
  if (!Reg.isValid() || Depth > 8 || Budget == 0)
    return {0, 0};
  if (Reg == IA64::R0)
    return {64, 64};
  if (!Reg.isVirtual())
    return {0, 0};

  const MachineInstr *DefMI = MRI.getUniqueVRegDef(Reg);
  if (!DefMI || !Visited.insert(DefMI).second)
    return {0, 0};
  --Budget;

  auto queryOp = [&](const MachineOperand &MO) -> BitProps {
    if (!MO.isReg() || MO.isUndef() || MO.getSubReg() != 0)
      return {0, 0};
    SmallPtrSet<const MachineInstr *, 16> BranchVisited(Visited.begin(),
                                                        Visited.end());
    return computeRegBitProps(MO.getReg(), MRI, BranchVisited, Depth + 1,
                              Budget);
  };

  unsigned Opc = DefMI->getOpcode();
  if (Opc == TargetOpcode::COPY) {
    const MachineOperand &Src = DefMI->getOperand(1);
    if (Src.isReg() && !Src.isUndef() && Src.getSubReg() == 0 &&
        DefMI->getOperand(0).getSubReg() == 0)
      return computeRegBitProps(Src.getReg(), MRI, Visited, Depth + 1, Budget);
    return {0, 0};
  }

  if (Opc == TargetOpcode::PHI) {
    if (DefMI->getNumOperands() < 3)
      return {0, 0};
    BitProps Acc = {64, 64};
    unsigned NonSelfOps = 0;
    for (unsigned I = 1, E = DefMI->getNumOperands(); I + 1 < E; I += 2) {
      const MachineOperand &Op = DefMI->getOperand(I);
      if (!Op.isReg() || Op.isUndef() || Op.getSubReg() != 0)
        return {0, 0};
      if (Op.getReg() == Reg)
        continue;
      ++NonSelfOps;
      BitProps Sub = queryOp(Op);
      Acc = meetProps(Acc, Sub);
      if (Acc.ZeroBits == 0 && Acc.SignBits == 0)
        return Acc;
    }
    return NonSelfOps > 0 ? Acc : BitProps{0, 0};
  }

  if (Opc == IA64::PSEUDO_SELECT_GR && DefMI->getNumOperands() >= 4) {
    const MachineOperand &TOp = DefMI->getOperand(2);
    const MachineOperand &FOp = DefMI->getOperand(3);
    if (DefMI->getOperand(0).getSubReg() != 0 || !TOp.isReg() ||
        TOp.isUndef() || TOp.getSubReg() != 0 || !FOp.isReg() ||
        FOp.isUndef() || FOp.getSubReg() != 0)
      return {0, 0};
    return meetProps(queryOp(TOp), queryOp(FOp));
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
    if (DefMI->getNumOperands() >= 3 && DefMI->getOperand(1).isImm()) {
      int64_t Imm = DefMI->getOperand(1).getImm();
      if ((Opc == IA64::ADDS && !isInt<14>(Imm)) ||
          (Opc == IA64::ADDL && !isInt<22>(Imm)))
        return {0, 0};
      BitProps PImm = propsFromImm(Imm);
      const MachineOperand &R3 = DefMI->getOperand(2);
      if (R3.isReg() && !R3.isUndef() && R3.getSubReg() == 0) {
        if (R3.getReg() == IA64::R0)
          return PImm;
        return addBitProps(PImm, queryOp(R3));
      }
    }
    return {0, 0};
  case IA64::ADD:
    if (DefMI->getNumOperands() >= 3)
      return addBitProps(queryOp(DefMI->getOperand(1)),
                         queryOp(DefMI->getOperand(2)));
    return {0, 0};
  case IA64::SUB:
    if (DefMI->getNumOperands() >= 3)
      return subBitProps(queryOp(DefMI->getOperand(1)),
                         queryOp(DefMI->getOperand(2)));
    return {0, 0};
  case IA64::SUB_IMM:
    if (DefMI->getNumOperands() >= 3 && DefMI->getOperand(1).isImm() &&
        isInt<8>(DefMI->getOperand(1).getImm()))
      return subBitProps(propsFromImm(DefMI->getOperand(1).getImm()),
                         queryOp(DefMI->getOperand(2)));
    return {0, 0};
  case IA64::ADDP4:
  case IA64::ADDP4_IMM:
    // Zero-extends bits {31:0}, then copies r3{31:30} into r1{62:61}; when
    // r3{63:30} == 0 (ZeroBits >= 34, e.g. r0, ld1/ld2, zxt1/zxt2), upper 32
    // bits of the result are guaranteed zero.
    if (DefMI->getNumOperands() >= 3 && queryOp(DefMI->getOperand(2)).ZeroBits >= 34)
      return {32, 32};
    return {0, 0};
  case IA64::SHLADDP4:
    if (DefMI->getNumOperands() >= 4 && queryOp(DefMI->getOperand(3)).ZeroBits >= 34)
      return {32, 32};
    return {0, 0};
  case IA64::LD1:
  case IA64::LD1_NT1:
  case IA64::LD1_NTA:
  case IA64::LD1_ACQ:
  case IA64::LD1_BIAS:
  case IA64::LD1_S:
  case IA64::LD1_A:
  case IA64::LD1_SA:
  case IA64::LD1_IMM:
  case IA64::LD1_NT1_IMM:
  case IA64::LD1_NTA_IMM:
  case IA64::LD1_REG:
  case IA64::LD1_NT1_REG:
  case IA64::LD1_NTA_REG:
  case IA64::LD1_C_CLR:
  case IA64::LD1_C_NC:
  case IA64::ZXT1:
    return {56, 56};
  case IA64::LD2:
  case IA64::LD2_NT1:
  case IA64::LD2_NTA:
  case IA64::LD2_ACQ:
  case IA64::LD2_BIAS:
  case IA64::LD2_S:
  case IA64::LD2_A:
  case IA64::LD2_SA:
  case IA64::LD2_IMM:
  case IA64::LD2_NT1_IMM:
  case IA64::LD2_NTA_IMM:
  case IA64::LD2_REG:
  case IA64::LD2_NT1_REG:
  case IA64::LD2_NTA_REG:
  case IA64::LD2_C_CLR:
  case IA64::LD2_C_NC:
  case IA64::ZXT2:
    return {48, 48};
  case IA64::LD4:
  case IA64::LD4_NT1:
  case IA64::LD4_NTA:
  case IA64::LD4_ACQ:
  case IA64::LD4_BIAS:
  case IA64::LD4_S:
  case IA64::LD4_A:
  case IA64::LD4_SA:
  case IA64::LD4_IMM:
  case IA64::LD4_NT1_IMM:
  case IA64::LD4_NTA_IMM:
  case IA64::LD4_REG:
  case IA64::LD4_NT1_REG:
  case IA64::LD4_NTA_REG:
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
  case IA64::DEP_Z:
    if (DefMI->getNumOperands() >= 4 && DefMI->getOperand(2).isImm() &&
        DefMI->getOperand(3).isImm()) {
      int64_t Pos = DefMI->getOperand(2).getImm();
      int64_t Len = DefMI->getOperand(3).getImm();
      if (Pos >= 0 && Len >= 1 && Pos + Len <= 64) {
        uint8_t Z = static_cast<uint8_t>(64 - (Pos + Len));
        return {Z, Z};
      }
    }
    return {0, 0};
  case IA64::DEP_Z_IMM:
    if (DefMI->getNumOperands() >= 4 && DefMI->getOperand(1).isImm() &&
        DefMI->getOperand(2).isImm() && DefMI->getOperand(3).isImm()) {
      int64_t Imm8 = DefMI->getOperand(1).getImm();
      int64_t Pos = DefMI->getOperand(2).getImm();
      int64_t Len = DefMI->getOperand(3).getImm();
      if (isInt<8>(Imm8) && Pos >= 0 && Pos < 64 && Len >= 1 && Len <= 64) {
        uint64_t Val = IA64::evalDepZImm(Imm8, static_cast<unsigned>(Pos),
                                         static_cast<unsigned>(Len));
        return propsFromImm(static_cast<int64_t>(Val));
      }
    }
    return {0, 0};
  case IA64::DEP:
    // dep r1 = r2, r3, pos6, len4 preserves bits of r3 above pos+len-1.
    if (DefMI->getNumOperands() >= 5 && DefMI->getOperand(3).isImm() &&
        DefMI->getOperand(4).isImm()) {
      int64_t Pos = DefMI->getOperand(3).getImm();
      int64_t Len = DefMI->getOperand(4).getImm();
      if (Pos >= 0 && Len >= 1 && Len <= 16 && Pos + Len <= 64) {
        uint8_t AboveField = static_cast<uint8_t>(64 - (Pos + Len));
        BitProps P3 = queryOp(DefMI->getOperand(2));
        uint8_t Z = std::min(P3.ZeroBits, AboveField);
        uint8_t S = std::max(Z, std::min(P3.SignBits, AboveField));
        return {Z, S};
      }
    }
    return {0, 0};
  case IA64::DEP_IMM1:
    // dep r1 = imm1, r3, pos6, len6 sets bits [pos+len-1:pos] to imm1 (0/-1)
    // and preserves all other bits of r3.
    if (DefMI->getNumOperands() >= 5 && DefMI->getOperand(1).isImm() &&
        DefMI->getOperand(3).isImm() && DefMI->getOperand(4).isImm()) {
      int64_t Imm1 = DefMI->getOperand(1).getImm();
      int64_t Pos = DefMI->getOperand(3).getImm();
      int64_t Len = DefMI->getOperand(4).getImm();
      if ((Imm1 == 0 || Imm1 == -1) && Pos >= 0 && Len >= 1 && Pos + Len <= 64) {
        uint8_t AboveField = static_cast<uint8_t>(64 - (Pos + Len));
        BitProps P3 = queryOp(DefMI->getOperand(2));
        uint8_t Z = 0;
        if (Imm1 == 0) {
          Z = (P3.ZeroBits >= AboveField)
                  ? std::max(P3.ZeroBits, static_cast<uint8_t>(64 - Pos))
                  : P3.ZeroBits;
        } else {
          Z = std::min(P3.ZeroBits, AboveField);
        }
        uint8_t S = std::max(Z, std::min(P3.SignBits, AboveField));
        if (Imm1 == -1 && AboveField == 0)
          S = std::max(S, static_cast<uint8_t>(Len));
        return {Z, S};
      }
    }
    return {0, 0};
  case IA64::MIX1_R:
    // mix1.r r1 = r2, r3 interleaves even bytes [r2_b6, r3_b6, ..., r2_b0, r3_b0].
    // When both operands have bits [63:8] == 0, bits [63:16] of r1 are 0.
    if (DefMI->getNumOperands() >= 3) {
      BitProps P2 = queryOp(DefMI->getOperand(1));
      BitProps P3 = queryOp(DefMI->getOperand(2));
      if (P2.ZeroBits >= 56 && P3.ZeroBits >= 56)
        return {48, 48};
    }
    return {0, 0};
  case IA64::MIX2_R:
    // mix2.r r1 = r2, r3 interleaves even halfwords [r2_h2, r3_h2, r2_h0, r3_h0].
    // When both operands have bits [63:16] == 0, bits [63:32] of r1 are 0.
    if (DefMI->getNumOperands() >= 3) {
      BitProps P2 = queryOp(DefMI->getOperand(1));
      BitProps P3 = queryOp(DefMI->getOperand(2));
      if (P2.ZeroBits >= 48 && P3.ZeroBits >= 48)
        return {32, 32};
    }
    return {0, 0};
  case IA64::MIX4_R:
    // mix4.r r1 = r2, r3 sets r1[63:32] = r2[31:0], r1[31:0] = r3[31:0].
    if (DefMI->getNumOperands() >= 3) {
      BitProps P2 = queryOp(DefMI->getOperand(1));
      if (P2.ZeroBits == 64) {
        BitProps P3 = queryOp(DefMI->getOperand(2));
        uint8_t Z = (P3.ZeroBits > 32) ? P3.ZeroBits : 32;
        return {Z, Z};
      }
      if (P2.ZeroBits > 32) {
        uint8_t Z = static_cast<uint8_t>(P2.ZeroBits - 32);
        return {Z, Z};
      }
    }
    return {0, 0};
  case IA64::PMPY2_R:
    // pmpy2.r r1 = r2, r3 computes:
    //   r1[31:0]  = sext16(r2[15:0])  * sext16(r3[15:0])
    //   r1[63:32] = sext16(r2[47:32]) * sext16(r3[47:32])
    if (DefMI->getNumOperands() >= 3) {
      BitProps P2 = queryOp(DefMI->getOperand(1));
      BitProps P3 = queryOp(DefMI->getOperand(2));
      if (P2.ZeroBits >= 49 && P3.ZeroBits >= 49) {
        // Both operands are in [0, 32767]: r1[63:32] == 0 and the product fits
        // in (64 - P2.ZeroBits) + (64 - P3.ZeroBits) <= 30 bits.
        uint8_t Z = static_cast<uint8_t>(
            std::min<unsigned>(64u, unsigned(P2.ZeroBits) + P3.ZeroBits - 64u));
        return {Z, Z};
      }
      if (P2.ZeroBits >= 32 || P3.ZeroBits >= 32) {
        // At least one operand has bits [47:32] == 0, so r1[63:32] == 0.
        return {32, 32};
      }
    }
    return {0, 0};
  case IA64::PMPYSHR2_U:
    // pmpyshr2.u r1 = r2, r3, ct2 multiplies four unsigned 16-bit lanes and
    // extracts bits [(ct2+15):ct2] of each 32-bit product.
    if (DefMI->getNumOperands() >= 4 && DefMI->getOperand(3).isImm()) {
      int64_t Ct2 = DefMI->getOperand(3).getImm();
      if (Ct2 == 0 || Ct2 == 7 || Ct2 == 15 || Ct2 == 16) {
        BitProps P2 = queryOp(DefMI->getOperand(1));
        BitProps P3 = queryOp(DefMI->getOperand(2));
        if (P2.ZeroBits >= 48 && P3.ZeroBits >= 48) {
          unsigned Act = (64u - P2.ZeroBits) + (64u - P3.ZeroBits);
          unsigned Shift = static_cast<unsigned>(Ct2);
          unsigned ResAct =
              (Act <= Shift) ? 0u : std::min<unsigned>(16u, Act - Shift);
          uint8_t Z = static_cast<uint8_t>(64u - ResAct);
          return {Z, Z};
        }
        if (P2.ZeroBits >= 48 || P3.ZeroBits >= 48)
          return {48, 48};
      }
    }
    return {0, 0};
  case IA64::PMPYSHR2:
    // pmpyshr2 r1 = r2, r3, ct2 multiplies four signed 16-bit lanes and
    // extracts bits [(ct2+15):ct2] of each 32-bit product.
    if (DefMI->getNumOperands() >= 4 && DefMI->getOperand(3).isImm()) {
      int64_t Ct2 = DefMI->getOperand(3).getImm();
      if (Ct2 == 0 || Ct2 == 7 || Ct2 == 15 || Ct2 == 16) {
        BitProps P2 = queryOp(DefMI->getOperand(1));
        BitProps P3 = queryOp(DefMI->getOperand(2));
        if (P2.ZeroBits >= 49 && P3.ZeroBits >= 49) {
          unsigned Act = (64u - P2.ZeroBits) + (64u - P3.ZeroBits);
          unsigned Shift = static_cast<unsigned>(Ct2);
          unsigned ResAct =
              (Act <= Shift) ? 0u : std::min<unsigned>(16u, Act - Shift);
          uint8_t Z = static_cast<uint8_t>(64u - ResAct);
          return {Z, Z};
        }
        if (P2.ZeroBits >= 48 || P3.ZeroBits >= 48)
          return {48, 48};
        // When both operands are sign-extended i16, lanes 1..3 hold 0 or -1,
        // so their signed products are 0 or +1; any shift ct2 > 0 yields 0 in
        // all three upper lanes [63:16].
        if (Ct2 > 0 && P2.SignBits >= 49 && P3.SignBits >= 49)
          return {48, 48};
      }
    }
    return {0, 0};
  case IA64::MUX2:
    if (DefMI->getNumOperands() >= 3 && DefMI->getOperand(2).isImm()) {
      BitProps P2 = queryOp(DefMI->getOperand(1));
      if (P2.ZeroBits == 64)
        return {64, 64};
    }
    return {0, 0};
  case IA64::AND:
    if (DefMI->getNumOperands() >= 3)
      return andBitProps(queryOp(DefMI->getOperand(1)),
                         queryOp(DefMI->getOperand(2)));
    return {0, 0};
  case IA64::AND_IMM:
    if (DefMI->getNumOperands() >= 3 && DefMI->getOperand(1).isImm() &&
        isInt<8>(DefMI->getOperand(1).getImm()))
      return andBitProps(propsFromImm(DefMI->getOperand(1).getImm()),
                         queryOp(DefMI->getOperand(2)));
    return {0, 0};
  case IA64::ANDCM:
    if (DefMI->getNumOperands() >= 3)
      return andcmBitProps(queryOp(DefMI->getOperand(1)),
                           queryOp(DefMI->getOperand(2)));
    return {0, 0};
  case IA64::ANDCM_IMM:
    if (DefMI->getNumOperands() >= 3 && DefMI->getOperand(1).isImm() &&
        isInt<8>(DefMI->getOperand(1).getImm()))
      return andcmBitProps(propsFromImm(DefMI->getOperand(1).getImm()),
                           queryOp(DefMI->getOperand(2)));
    return {0, 0};
  case IA64::OR:
  case IA64::XOR:
    if (DefMI->getNumOperands() >= 3)
      return meetProps(queryOp(DefMI->getOperand(1)),
                       queryOp(DefMI->getOperand(2)));
    return {0, 0};
  case IA64::OR_IMM:
  case IA64::XOR_IMM:
    if (DefMI->getNumOperands() >= 3 && DefMI->getOperand(1).isImm() &&
        isInt<8>(DefMI->getOperand(1).getImm()))
      return meetProps(propsFromImm(DefMI->getOperand(1).getImm()),
                       queryOp(DefMI->getOperand(2)));
    return {0, 0};
  case IA64::SHR_U:
    // FmtI_Op7_RR: (ins GR:$r2 (count), GR:$r3 (value)).
    if (DefMI->getNumOperands() >= 3) {
      uint8_t Z = queryOp(DefMI->getOperand(2)).ZeroBits;
      return {Z, Z};
    }
    return {0, 0};
  case IA64::SHR:
    // FmtI_Op7_RR: (ins GR:$r2 (count), GR:$r3 (value)).
    if (DefMI->getNumOperands() >= 3)
      return queryOp(DefMI->getOperand(2));
    return {0, 0};
  case IA64::POPCNT:
  case IA64::CLZ:
    return {57, 57};
  default:
    return {0, 0};
  }
}

enum class CmpClass : uint8_t { Eq, Lt, Ltu };
enum class CmpForm : uint8_t { RegReg, ImmReg, ZeroReg };

struct CmpNarrowInfo {
  unsigned Cmp4Opc = 0;
  CmpClass Kind = CmpClass::Eq;
  CmpForm Form = CmpForm::RegReg;
};

static bool getCmp64NarrowInfo(unsigned Opc, CmpNarrowInfo &Out) {
  switch (Opc) {
  // Format A6: reg-reg.
  case IA64::CMP_EQ:
    Out = {IA64::CMP4_EQ, CmpClass::Eq, CmpForm::RegReg};
    return true;
  case IA64::CMP_EQ_UNC:
    Out = {IA64::CMP4_EQ_UNC, CmpClass::Eq, CmpForm::RegReg};
    return true;
  case IA64::CMP_EQ_AND:
    Out = {IA64::CMP4_EQ_AND, CmpClass::Eq, CmpForm::RegReg};
    return true;
  case IA64::CMP_NE_AND:
    Out = {IA64::CMP4_NE_AND, CmpClass::Eq, CmpForm::RegReg};
    return true;
  case IA64::CMP_EQ_OR:
    Out = {IA64::CMP4_EQ_OR, CmpClass::Eq, CmpForm::RegReg};
    return true;
  case IA64::CMP_NE_OR:
    Out = {IA64::CMP4_NE_OR, CmpClass::Eq, CmpForm::RegReg};
    return true;
  case IA64::CMP_EQ_OR_ANDCM:
    Out = {IA64::CMP4_EQ_OR_ANDCM, CmpClass::Eq, CmpForm::RegReg};
    return true;
  case IA64::CMP_NE_OR_ANDCM:
    Out = {IA64::CMP4_NE_OR_ANDCM, CmpClass::Eq, CmpForm::RegReg};
    return true;
  case IA64::CMP_LT:
    Out = {IA64::CMP4_LT, CmpClass::Lt, CmpForm::RegReg};
    return true;
  case IA64::CMP_LT_UNC:
    Out = {IA64::CMP4_LT_UNC, CmpClass::Lt, CmpForm::RegReg};
    return true;
  case IA64::CMP_LTU:
    Out = {IA64::CMP4_LTU, CmpClass::Ltu, CmpForm::RegReg};
    return true;
  case IA64::CMP_LTU_UNC:
    Out = {IA64::CMP4_LTU_UNC, CmpClass::Ltu, CmpForm::RegReg};
    return true;

  // Format A7: parallel signed compare against r0 (Op2 = r3).
  case IA64::CMP_GT_AND_Z:
    Out = {IA64::CMP4_GT_AND_Z, CmpClass::Lt, CmpForm::ZeroReg};
    return true;
  case IA64::CMP_LE_AND_Z:
    Out = {IA64::CMP4_LE_AND_Z, CmpClass::Lt, CmpForm::ZeroReg};
    return true;
  case IA64::CMP_GE_AND_Z:
    Out = {IA64::CMP4_GE_AND_Z, CmpClass::Lt, CmpForm::ZeroReg};
    return true;
  case IA64::CMP_LT_AND_Z:
    Out = {IA64::CMP4_LT_AND_Z, CmpClass::Lt, CmpForm::ZeroReg};
    return true;
  case IA64::CMP_GT_OR_Z:
    Out = {IA64::CMP4_GT_OR_Z, CmpClass::Lt, CmpForm::ZeroReg};
    return true;
  case IA64::CMP_LE_OR_Z:
    Out = {IA64::CMP4_LE_OR_Z, CmpClass::Lt, CmpForm::ZeroReg};
    return true;
  case IA64::CMP_GE_OR_Z:
    Out = {IA64::CMP4_GE_OR_Z, CmpClass::Lt, CmpForm::ZeroReg};
    return true;
  case IA64::CMP_LT_OR_Z:
    Out = {IA64::CMP4_LT_OR_Z, CmpClass::Lt, CmpForm::ZeroReg};
    return true;
  case IA64::CMP_GT_OR_ANDCM_Z:
    Out = {IA64::CMP4_GT_OR_ANDCM_Z, CmpClass::Lt, CmpForm::ZeroReg};
    return true;
  case IA64::CMP_LE_OR_ANDCM_Z:
    Out = {IA64::CMP4_LE_OR_ANDCM_Z, CmpClass::Lt, CmpForm::ZeroReg};
    return true;
  case IA64::CMP_GE_OR_ANDCM_Z:
    Out = {IA64::CMP4_GE_OR_ANDCM_Z, CmpClass::Lt, CmpForm::ZeroReg};
    return true;
  case IA64::CMP_LT_OR_ANDCM_Z:
    Out = {IA64::CMP4_LT_OR_ANDCM_Z, CmpClass::Lt, CmpForm::ZeroReg};
    return true;

  // Format A8: imm8-reg (Op2 = imm8, Op3 = r3).
  case IA64::CMP_EQ_IMM:
    Out = {IA64::CMP4_EQ_IMM, CmpClass::Eq, CmpForm::ImmReg};
    return true;
  case IA64::CMP_EQ_UNC_IMM:
    Out = {IA64::CMP4_EQ_UNC_IMM, CmpClass::Eq, CmpForm::ImmReg};
    return true;
  case IA64::CMP_EQ_AND_IMM:
    Out = {IA64::CMP4_EQ_AND_IMM, CmpClass::Eq, CmpForm::ImmReg};
    return true;
  case IA64::CMP_NE_AND_IMM:
    Out = {IA64::CMP4_NE_AND_IMM, CmpClass::Eq, CmpForm::ImmReg};
    return true;
  case IA64::CMP_EQ_OR_IMM:
    Out = {IA64::CMP4_EQ_OR_IMM, CmpClass::Eq, CmpForm::ImmReg};
    return true;
  case IA64::CMP_NE_OR_IMM:
    Out = {IA64::CMP4_NE_OR_IMM, CmpClass::Eq, CmpForm::ImmReg};
    return true;
  case IA64::CMP_EQ_OR_ANDCM_IMM:
    Out = {IA64::CMP4_EQ_OR_ANDCM_IMM, CmpClass::Eq, CmpForm::ImmReg};
    return true;
  case IA64::CMP_NE_OR_ANDCM_IMM:
    Out = {IA64::CMP4_NE_OR_ANDCM_IMM, CmpClass::Eq, CmpForm::ImmReg};
    return true;
  case IA64::CMP_LT_IMM:
    Out = {IA64::CMP4_LT_IMM, CmpClass::Lt, CmpForm::ImmReg};
    return true;
  case IA64::CMP_LT_UNC_IMM:
    Out = {IA64::CMP4_LT_UNC_IMM, CmpClass::Lt, CmpForm::ImmReg};
    return true;
  case IA64::CMP_LTU_IMM:
    Out = {IA64::CMP4_LTU_IMM, CmpClass::Ltu, CmpForm::ImmReg};
    return true;
  case IA64::CMP_LTU_UNC_IMM:
    Out = {IA64::CMP4_LTU_UNC_IMM, CmpClass::Ltu, CmpForm::ImmReg};
    return true;
  default:
    return false;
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

struct DemandedMemoEntry {
  uint8_t Bits = 64;
  SmallVector<MachineInstr *, 4> Touched;
};

static uint8_t getRegDemandedBits(
    Register Reg, const MachineRegisterInfo &MRI,
    SmallVectorImpl<std::pair<const MachineInstr *, bool>> &ActiveStack,
    unsigned Depth, unsigned &Budget,
    SmallVectorImpl<MachineInstr *> &TouchedMIs,
    DenseMap<Register, DemandedMemoEntry> &Memo, bool &HitCycle);

/// Return the maximum number of low bits (1..64) demanded by operand \p OpIdx
/// of \p UseMI (returns 64 conservatively for all other operands/instructions).
static uint8_t getOperandDemandedBits(
    MachineInstr &UseMI, unsigned OpIdx, const MachineRegisterInfo &MRI,
    SmallVectorImpl<std::pair<const MachineInstr *, bool>> &ActiveStack,
    unsigned Depth, unsigned &Budget,
    SmallVectorImpl<MachineInstr *> &TouchedMIs,
    DenseMap<Register, DemandedMemoEntry> &Memo, bool &HitCycle) {
  unsigned Opc = UseMI.getOpcode();
  switch (Opc) {
  case IA64::ST1:
  case IA64::ST1_NTA:
  case IA64::ST1_REL:
    return (OpIdx == 1) ? 8 : 64;
  case IA64::ST1_IMM:
  case IA64::ST1_NTA_IMM:
    return (OpIdx == 2) ? 8 : 64;
  case IA64::ST2:
  case IA64::ST2_NTA:
  case IA64::ST2_REL:
    return (OpIdx == 1) ? 16 : 64;
  case IA64::ST2_IMM:
  case IA64::ST2_NTA_IMM:
    return (OpIdx == 2) ? 16 : 64;
  case IA64::ST4:
  case IA64::ST4_NTA:
  case IA64::ST4_REL:
    return (OpIdx == 1) ? 32 : 64;
  case IA64::ST4_IMM:
  case IA64::ST4_NTA_IMM:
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
  case IA64::ADDP4:
    // Both r2 and r3 only contribute bits [31:0] (r1{62:61} copies r3{31:30}).
    return (OpIdx == 1 || OpIdx == 2) ? 32 : 64;
  case IA64::ADDP4_IMM:
    return (OpIdx == 2) ? 32 : 64;
  case IA64::SHLADDP4:
    return (OpIdx == 1 || OpIdx == 3) ? 32 : 64;
  case IA64::MIX4_R:
    // mix4.r r1 = r2, r3 only inspects bits [31:0] of both r2 and r3.
    return (OpIdx == 1 || OpIdx == 2) ? 32 : 64;
  case IA64::MUX2:
    // mux2 r1 = r2, 0 broadcasts lane 0 (r2[15:0]) to all four 16-bit lanes.
    if (OpIdx == 1 && UseMI.getNumOperands() >= 3 &&
        UseMI.getOperand(2).isImm() && UseMI.getOperand(2).getImm() == 0)
      return 16;
    return 64;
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
  case IA64::DEP:
    if (OpIdx == 1 && UseMI.getNumOperands() >= 5 &&
        UseMI.getOperand(4).isImm()) {
      int64_t Len = UseMI.getOperand(4).getImm();
      if (Len >= 1 && Len <= 16)
        return static_cast<uint8_t>(Len);
    }
    return 64;
  case IA64::TBIT_Z:
  case IA64::TBIT_Z_UNC:
  case IA64::TBIT_Z_AND:
  case IA64::TBIT_NZ_AND:
  case IA64::TBIT_Z_OR:
  case IA64::TBIT_NZ_OR:
  case IA64::TBIT_Z_OR_ANDCM:
  case IA64::TBIT_NZ_OR_ANDCM:
  case IA64::PSEUDO_PAR_TBIT:
    if (OpIdx == 2 && UseMI.getNumOperands() >= 4 &&
        UseMI.getOperand(3).isImm()) {
      int64_t Pos = UseMI.getOperand(3).getImm();
      if (Pos >= 0 && Pos < 64)
        return static_cast<uint8_t>(Pos + 1);
    }
    return 64;
  case IA64::PSEUDO_PAR_CMP_RR:
    if ((OpIdx == 2 || OpIdx == 3) && UseMI.getNumOperands() >= 5 &&
        UseMI.getOperand(4).isImm() &&
        isCmp4Opcode(static_cast<unsigned>(UseMI.getOperand(4).getImm())))
      return 32;
    return 64;
  case IA64::PSEUDO_PAR_CMP_IR:
    if (OpIdx == 3 && UseMI.getNumOperands() >= 5 &&
        UseMI.getOperand(4).isImm() &&
        isCmp4Opcode(static_cast<unsigned>(UseMI.getOperand(4).getImm())))
      return 32;
    return 64;
  case IA64::PSEUDO_PAR_CMP_Z:
    if (OpIdx == 2 && UseMI.getNumOperands() >= 4 &&
        UseMI.getOperand(3).isImm() &&
        isCmp4Opcode(static_cast<unsigned>(UseMI.getOperand(3).getImm())))
      return 32;
    return 64;
  default:
    break;
  }
  if (isCmp4Opcode(Opc)) {
    int PIdx = UseMI.findFirstPredOperandIdx();
    if (OpIdx >= 2 && OpIdx < UseMI.getDesc().getNumOperands() &&
        !UseMI.getOperand(OpIdx).isImplicit() && static_cast<int>(OpIdx) != PIdx)
      return 32;
    return 64;
  }

  // Low-bit-preserving ops: bit k of the output depends only on bits <= k of
  // the relevant value operand(s). Propagate demanded width with a tight bound.
  if (Depth >= 8 || Budget == 0 || UseMI.getNumOperands() < 2)
    return 64;
  auto lookupActiveCycle = [&](const MachineInstr *MI) -> int {
    for (unsigned I = 0, E = ActiveStack.size(); I < E; ++I)
      if (ActiveStack[I].first == MI)
        return static_cast<int>(I);
    return -1;
  };
  bool IsBitPreservingOp = false;
  switch (Opc) {
  case TargetOpcode::COPY:
    IsBitPreservingOp = (OpIdx == 1);
    break;
  case TargetOpcode::PHI:
    IsBitPreservingOp = (OpIdx >= 1 && (OpIdx & 1) == 1);
    break;
  case IA64::PSEUDO_SELECT_GR:
    IsBitPreservingOp = (OpIdx == 2 || OpIdx == 3);
    break;
  case IA64::ADD:
  case IA64::SUB:
  case IA64::AND:
  case IA64::ANDCM:
  case IA64::OR:
  case IA64::XOR:
    IsBitPreservingOp = (OpIdx == 1 || OpIdx == 2) && isUnpredicated(UseMI);
    break;
  case IA64::ADDS:
  case IA64::ADDL:
  case IA64::SUB_IMM:
  case IA64::AND_IMM:
  case IA64::ANDCM_IMM:
  case IA64::OR_IMM:
  case IA64::XOR_IMM:
    IsBitPreservingOp = (OpIdx == 2) && isUnpredicated(UseMI);
    break;
  case IA64::SHLADD:
    IsBitPreservingOp = (OpIdx == 1 || OpIdx == 3) && isUnpredicated(UseMI);
    break;
  case IA64::DEP:
    IsBitPreservingOp = (OpIdx == 2) && isUnpredicated(UseMI);
    break;
  case IA64::PMPY2_R:
    // pmpy2.r r1[31:0] depends only on r2[15:0] and r3[15:0].
    if ((OpIdx == 1 || OpIdx == 2) && isUnpredicated(UseMI)) {
      const MachineOperand &DstOp = UseMI.getOperand(0);
      if (DstOp.isReg() && DstOp.isDef() && DstOp.getReg().isVirtual() &&
          DstOp.getSubReg() == 0 && lookupActiveCycle(&UseMI) < 0) {
        --Budget;
        TouchedMIs.push_back(&UseMI);
        ActiveStack.push_back({&UseMI, false});
        uint8_t OutD = getRegDemandedBits(DstOp.getReg(), MRI, ActiveStack,
                                          Depth + 1, Budget, TouchedMIs, Memo,
                                          HitCycle);
        ActiveStack.pop_back();
        if (OutD == 0)
          return 0;
        if (OutD <= 32)
          return 16;
      }
    }
    return 64;
  case IA64::PMPYSHR2:
  case IA64::PMPYSHR2_U:
    // Each 16-bit lane i of pmpyshr2{.u} depends only on lane i of r2 and r3.
    if ((OpIdx == 1 || OpIdx == 2) && isUnpredicated(UseMI)) {
      const MachineOperand &DstOp = UseMI.getOperand(0);
      if (DstOp.isReg() && DstOp.isDef() && DstOp.getReg().isVirtual() &&
          DstOp.getSubReg() == 0 && lookupActiveCycle(&UseMI) < 0) {
        --Budget;
        TouchedMIs.push_back(&UseMI);
        ActiveStack.push_back({&UseMI, false});
        uint8_t OutD = getRegDemandedBits(DstOp.getReg(), MRI, ActiveStack,
                                          Depth + 1, Budget, TouchedMIs, Memo,
                                          HitCycle);
        ActiveStack.pop_back();
        if (OutD == 0)
          return 0;
        if (OutD <= 16)
          return 16;
        if (OutD <= 32)
          return 32;
        if (OutD <= 48)
          return 48;
      }
    }
    return 64;
  case IA64::DEP_IMM1:
    if (OpIdx == 2 && isUnpredicated(UseMI)) {
      if (UseMI.getNumOperands() >= 5 && UseMI.getOperand(3).isImm() &&
          UseMI.getOperand(4).isImm()) {
        int64_t Pos = UseMI.getOperand(3).getImm();
        int64_t Len = UseMI.getOperand(4).getImm();
        if (Pos >= 0 && Pos < 64 && Len >= 1 && Len <= 64 && Pos + Len >= 64) {
          uint8_t Cap = static_cast<uint8_t>(Pos);
          if (Cap == 0)
            return 0;
          const MachineOperand &DstOp = UseMI.getOperand(0);
          if (DstOp.isReg() && DstOp.isDef() && DstOp.getReg().isVirtual() &&
              DstOp.getSubReg() == 0) {
            int CycPos = lookupActiveCycle(&UseMI);
            if (CycPos >= 0) {
              HitCycle = true;
              for (unsigned K = static_cast<unsigned>(CycPos),
                            E = ActiveStack.size();
                   K < E; ++K)
                if (!ActiveStack[K].second)
                  return 64;
              return 0;
            }
            --Budget;
            TouchedMIs.push_back(&UseMI);
            ActiveStack.push_back({&UseMI, true});
            uint8_t OutD = getRegDemandedBits(DstOp.getReg(), MRI, ActiveStack,
                                              Depth + 1, Budget, TouchedMIs,
                                              Memo, HitCycle);
            ActiveStack.pop_back();
            return std::min(Cap, OutD);
          }
          return Cap;
        }
      }
      IsBitPreservingOp = true;
    }
    break;
  default:
    break;
  }
  if (!IsBitPreservingOp)
    return 64;

  const MachineOperand &DstOp = UseMI.getOperand(0);
  if (!DstOp.isReg() || !DstOp.isDef() || !DstOp.getReg().isVirtual() ||
      DstOp.getSubReg() != 0)
    return 64;
  // A cycle consisting solely of low-bit-preserving operations (e.g., an
  // accumulator ADD -> PHI -> ADD) adds no new bit demand beyond its exits.
  if (int CycPos = lookupActiveCycle(&UseMI); CycPos >= 0) {
    HitCycle = true;
    for (unsigned K = static_cast<unsigned>(CycPos), E = ActiveStack.size();
         K < E; ++K)
      if (!ActiveStack[K].second)
        return 64;
    return 0;
  }
  --Budget;
  TouchedMIs.push_back(&UseMI);
  ActiveStack.push_back({&UseMI, true});
  uint8_t Res = getRegDemandedBits(DstOp.getReg(), MRI, ActiveStack, Depth + 1,
                                   Budget, TouchedMIs, Memo, HitCycle);
  ActiveStack.pop_back();
  return Res;
}

static uint8_t getRegDemandedBits(
    Register Reg, const MachineRegisterInfo &MRI,
    SmallVectorImpl<std::pair<const MachineInstr *, bool>> &ActiveStack,
    unsigned Depth, unsigned &Budget,
    SmallVectorImpl<MachineInstr *> &TouchedMIs,
    DenseMap<Register, DemandedMemoEntry> &Memo, bool &HitCycle) {
  if (auto It = Memo.find(Reg); It != Memo.end()) {
    TouchedMIs.append(It->second.Touched.begin(), It->second.Touched.end());
    return It->second.Bits;
  }
  size_t TouchedStart = TouchedMIs.size();
  bool LocalHitCycle = false;
  uint8_t MaxDemanded = 0;
  for (const MachineOperand &MO : MRI.use_nodbg_operands(Reg)) {
    if (MO.isUndef() || MO.getSubReg() != 0)
      return 64;
    MachineInstr &UseMI = *const_cast<MachineInstr *>(MO.getParent());
    unsigned OpIdx = UseMI.getOperandNo(&MO);
    uint8_t D = getOperandDemandedBits(UseMI, OpIdx, MRI, ActiveStack, Depth,
                                       Budget, TouchedMIs, Memo, LocalHitCycle);
    if (D >= 64) {
      HitCycle |= LocalHitCycle;
      return 64;
    }
    MaxDemanded = std::max(MaxDemanded, D);
  }
  HitCycle |= LocalHitCycle;
  if (!LocalHitCycle && Budget > 0) {
    DemandedMemoEntry Entry;
    Entry.Bits = MaxDemanded;
    Entry.Touched.append(TouchedMIs.begin() + TouchedStart, TouchedMIs.end());
    Memo.try_emplace(Reg, std::move(Entry));
  }
  return MaxDemanded;
}

static bool eliminateForwardRedundantExts(MachineFunction &MF,
                                          MachineRegisterInfo &MRI) {
  bool Changed = false;
  for (MachineBasicBlock &MBB : MF) {
    for (auto It = MBB.begin(), End = MBB.end(); It != End;) {
      MachineInstr &MI = *It++;
      ExtInfo Ext;
      if (!getExtInfo(MI, Ext))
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

      // Strip intermediate copies and wider-or-equal extensions while checking
      // forward known leading sign/zero bits.
      Register ForwardRepl;
      Register Cur = SrcReg;
      for (unsigned Step = 0; Step < 4 && Cur.isVirtual(); ++Step) {
        SmallPtrSet<const MachineInstr *, 16> Visited;
        unsigned Budget = 64;
        BitProps Props = computeRegBitProps(Cur, MRI, Visited, 0, Budget);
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
        if (getExtInfo(*DefMI, DefExt) && DefExt.Width >= Ext.Width &&
            isUnpredicated(*DefMI) && DefMI->getNumOperands() >= 2 &&
            DefMI->getOperand(1).isReg() && !DefMI->getOperand(1).isUndef() &&
            DefMI->getOperand(1).getSubReg() == 0 &&
            DefMI->getOperand(1).getReg().isVirtual()) {
          Cur = DefMI->getOperand(1).getReg();
          continue;
        }
        break;
      }

      if (ForwardRepl.isValid() &&
          MRI.constrainRegClass(ForwardRepl, MRI.getRegClass(DstReg))) {
        MRI.replaceRegWith(DstReg, ForwardRepl);
        MRI.clearKillFlags(ForwardRepl);
        MI.eraseFromParent();
        ++NumRedundantExtElimForward;
        Changed = true;
      }
    }
  }
  return Changed;
}

static bool narrowComparesToCmp4(MachineFunction &MF,
                                 const TargetInstrInfo &TII,
                                 const MachineRegisterInfo &MRI) {
  auto isS32 = [](BitProps P) { return P.SignBits >= 33; };
  auto isU32 = [](BitProps P) { return P.ZeroBits >= 32; };
  bool Changed = false;

  for (MachineBasicBlock &MBB : MF) {
    for (MachineInstr &MI : MBB) {
      unsigned Opc = MI.getOpcode();
      bool IsParPseudo = (Opc == IA64::PSEUDO_PAR_CMP_RR ||
                          Opc == IA64::PSEUDO_PAR_CMP_IR ||
                          Opc == IA64::PSEUDO_PAR_CMP_Z);
      unsigned QueryOpc = Opc;
      unsigned PseudoOpcIdx = 0;
      if (IsParPseudo) {
        PseudoOpcIdx = (Opc == IA64::PSEUDO_PAR_CMP_Z) ? 3 : 4;
        if (MI.getNumOperands() <= PseudoOpcIdx ||
            !MI.getOperand(PseudoOpcIdx).isImm())
          continue;
        QueryOpc = static_cast<unsigned>(MI.getOperand(PseudoOpcIdx).getImm());
      }
      CmpNarrowInfo Info;
      if (!getCmp64NarrowInfo(QueryOpc, Info))
        continue;

      BitProps PropsA = {0, 0};
      BitProps PropsB = {0, 0};
      if (Info.Form == CmpForm::RegReg) {
        if (MI.getNumOperands() < 4)
          continue;
        const MachineOperand &OpA = MI.getOperand(2);
        const MachineOperand &OpB = MI.getOperand(3);
        if (!OpA.isReg() || OpA.isUndef() || OpA.getSubReg() != 0 ||
            !OpB.isReg() || OpB.isUndef() || OpB.getSubReg() != 0)
          continue;
        // Preserve canonical `cmp.eq.unc p1, p2 = r0, r0` predicate idioms.
        if (OpA.getReg() == IA64::R0 && OpB.getReg() == IA64::R0)
          continue;
        SmallPtrSet<const MachineInstr *, 16> VisA, VisB;
        unsigned BudgetA = 64, BudgetB = 64;
        PropsA = computeRegBitProps(OpA.getReg(), MRI, VisA, 0, BudgetA);
        PropsB = computeRegBitProps(OpB.getReg(), MRI, VisB, 0, BudgetB);
      } else if (Info.Form == CmpForm::ImmReg) {
        if (MI.getNumOperands() < 4)
          continue;
        const MachineOperand &OpImm = MI.getOperand(2);
        const MachineOperand &OpB = MI.getOperand(3);
        if (!OpImm.isImm() || !isInt<8>(OpImm.getImm()) || !OpB.isReg() ||
            OpB.isUndef() || OpB.getSubReg() != 0 || OpB.getReg() == IA64::R0)
          continue;
        // Format A8 sign-extends imm8 to 64 bits for cmp.* and to 32 bits for
        // cmp4.*. propsFromImm(imm8) has ZeroBits >= 32 iff imm8 >= 0 (so
        // negative imm8 is automatically rejected for unsigned cmp.ltu and
        // for cmp.eq against unsigned-only 32-bit operands), and SignBits >= 57
        // for all imm8 in [-128, 127].
        PropsA = propsFromImm(OpImm.getImm());
        SmallPtrSet<const MachineInstr *, 16> VisB;
        unsigned BudgetB = 64;
        PropsB = computeRegBitProps(OpB.getReg(), MRI, VisB, 0, BudgetB);
      } else {
        // Format A7: parallel signed compare r0 <rel> r3.
        if (MI.getNumOperands() < 3)
          continue;
        const MachineOperand &OpB = MI.getOperand(2);
        if (!OpB.isReg() || OpB.isUndef() || OpB.getSubReg() != 0 ||
            OpB.getReg() == IA64::R0)
          continue;
        PropsA = {64, 64};
        SmallPtrSet<const MachineInstr *, 16> VisB;
        unsigned BudgetB = 64;
        PropsB = computeRegBitProps(OpB.getReg(), MRI, VisB, 0, BudgetB);
      }

      bool CanNarrow = false;
      switch (Info.Kind) {
      case CmpClass::Lt:
        CanNarrow = isS32(PropsA) && isS32(PropsB);
        break;
      case CmpClass::Ltu:
        CanNarrow = isU32(PropsA) && isU32(PropsB);
        break;
      case CmpClass::Eq:
        // Both operands must agree on signed-32 or unsigned-32; mixed
        // (sxt4 a) == (zxt4 b) is rejected unless bit 31 is proven 0.
        CanNarrow = (isS32(PropsA) && isS32(PropsB)) ||
                    (isU32(PropsA) && isU32(PropsB));
        break;
      }

      if (CanNarrow) {
        if (IsParPseudo)
          MI.getOperand(PseudoOpcIdx).setImm(Info.Cmp4Opc);
        else
          MI.setDesc(TII.get(Info.Cmp4Opc));
        ++NumComparesNarrowedToCmp4;
        Changed = true;
      }
    }
  }
  return Changed;
}

/// Fold sign-bit comparisons against 0 or -1 on narrow sign-extensions
/// (`sxt1`, `sxt2`, `extr`) directly into single-cycle `tbit.z`/`tbit.nz` on
/// the pre-extended source register. NaT propagation is identical (Intel SDM
/// Vol. 3). `sxt4` is intentionally left for UnitA `cmp4.lt` (4 slots/cycle).
static bool foldSignBitSxtComparesToTbit(MachineFunction &MF,
                                         const TargetInstrInfo &TII,
                                         MachineRegisterInfo &MRI) {
  struct SignCmpMatch {
    Register ValReg;
    unsigned NewOpc = 0; // Hardware TBIT_* opcode (or inner opc for pseudo)
    bool IsCmp4 = false;
    bool SwapPredDests = false;
    bool IsParPseudo = false;
    bool IsFormatA7 = false;
  };

  auto isZeroGR = [&](const MachineOperand &MO) -> bool {
    if (!MO.isReg() || MO.isUndef() || MO.getSubReg() != 0)
      return false;
    Register R = MO.getReg();
    if (R == IA64::R0)
      return true;
    if (!R.isVirtual())
      return false;
    SmallPtrSet<const MachineInstr *, 16> Vis;
    unsigned Budget = 16;
    return computeRegBitProps(R, MRI, Vis, 0, Budget).ZeroBits == 64;
  };

  auto matchSignBitCmp = [&](const MachineInstr &MI, SignCmpMatch &Out) -> bool {
    unsigned Opc = MI.getOpcode();
    switch (Opc) {
    case IA64::CMP_LT:
    case IA64::CMP_LT_UNC:
    case IA64::CMP4_LT:
    case IA64::CMP4_LT_UNC: {
      if (MI.getNumOperands() < 5)
        return false;
      const MachineOperand &Op2 = MI.getOperand(2);
      const MachineOperand &Op3 = MI.getOperand(3);
      if (!Op2.isReg() || Op2.isUndef() || Op2.getSubReg() != 0 ||
          !Op2.getReg().isVirtual() || !isZeroGR(Op3))
        return false;
      // p0 = (r < 0) = (bit == 1), p1 = (r >= 0) = (bit == 0)
      // => tbit.z[.unc] p1, p0 = src, signBit.
      Out.ValReg = Op2.getReg();
      Out.IsCmp4 = (Opc == IA64::CMP4_LT || Opc == IA64::CMP4_LT_UNC);
      Out.NewOpc = (Opc == IA64::CMP_LT || Opc == IA64::CMP4_LT)
                       ? IA64::TBIT_Z
                       : IA64::TBIT_Z_UNC;
      Out.SwapPredDests = true;
      return true;
    }
    case IA64::CMP_LT_IMM:
    case IA64::CMP_LT_UNC_IMM:
    case IA64::CMP4_LT_IMM:
    case IA64::CMP4_LT_UNC_IMM: {
      if (MI.getNumOperands() < 5)
        return false;
      const MachineOperand &Op2 = MI.getOperand(2);
      const MachineOperand &Op3 = MI.getOperand(3);
      if (!Op2.isImm() || Op2.getImm() != -1 || !Op3.isReg() || Op3.isUndef() ||
          Op3.getSubReg() != 0 || !Op3.getReg().isVirtual())
        return false;
      // p0 = (-1 < r) = (r >= 0) = (bit == 0), p1 = (r < 0) = (bit == 1)
      // => tbit.z[.unc] p0, p1 = src, signBit.
      Out.ValReg = Op3.getReg();
      Out.IsCmp4 = (Opc == IA64::CMP4_LT_IMM || Opc == IA64::CMP4_LT_UNC_IMM);
      Out.NewOpc = (Opc == IA64::CMP_LT_IMM || Opc == IA64::CMP4_LT_IMM)
                       ? IA64::TBIT_Z
                       : IA64::TBIT_Z_UNC;
      Out.SwapPredDests = false;
      return true;
    }
    case IA64::CMP_GT_AND_Z:
    case IA64::CMP4_GT_AND_Z:
    case IA64::CMP_LE_AND_Z:
    case IA64::CMP4_LE_AND_Z:
    case IA64::CMP_GT_OR_Z:
    case IA64::CMP4_GT_OR_Z:
    case IA64::CMP_LE_OR_Z:
    case IA64::CMP4_LE_OR_Z:
    case IA64::CMP_GT_OR_ANDCM_Z:
    case IA64::CMP4_GT_OR_ANDCM_Z:
    case IA64::CMP_LE_OR_ANDCM_Z:
    case IA64::CMP4_LE_OR_ANDCM_Z: {
      if (MI.getNumOperands() < 4)
        return false;
      const MachineOperand &Op2 = MI.getOperand(2);
      if (!Op2.isReg() || Op2.isUndef() || Op2.getSubReg() != 0 ||
          !Op2.getReg().isVirtual())
        return false;
      Out.ValReg = Op2.getReg();
      Out.IsFormatA7 = true;
      switch (Opc) {
      case IA64::CMP_GT_AND_Z:
        Out.NewOpc = IA64::TBIT_NZ_AND;
        break;
      case IA64::CMP4_GT_AND_Z:
        Out.IsCmp4 = true;
        Out.NewOpc = IA64::TBIT_NZ_AND;
        break;
      case IA64::CMP_LE_AND_Z:
        Out.NewOpc = IA64::TBIT_Z_AND;
        break;
      case IA64::CMP4_LE_AND_Z:
        Out.IsCmp4 = true;
        Out.NewOpc = IA64::TBIT_Z_AND;
        break;
      case IA64::CMP_GT_OR_Z:
        Out.NewOpc = IA64::TBIT_NZ_OR;
        break;
      case IA64::CMP4_GT_OR_Z:
        Out.IsCmp4 = true;
        Out.NewOpc = IA64::TBIT_NZ_OR;
        break;
      case IA64::CMP_LE_OR_Z:
        Out.NewOpc = IA64::TBIT_Z_OR;
        break;
      case IA64::CMP4_LE_OR_Z:
        Out.IsCmp4 = true;
        Out.NewOpc = IA64::TBIT_Z_OR;
        break;
      case IA64::CMP_GT_OR_ANDCM_Z:
        Out.NewOpc = IA64::TBIT_NZ_OR_ANDCM;
        break;
      case IA64::CMP4_GT_OR_ANDCM_Z:
        Out.IsCmp4 = true;
        Out.NewOpc = IA64::TBIT_NZ_OR_ANDCM;
        break;
      case IA64::CMP_LE_OR_ANDCM_Z:
        Out.NewOpc = IA64::TBIT_Z_OR_ANDCM;
        break;
      case IA64::CMP4_LE_OR_ANDCM_Z:
        Out.IsCmp4 = true;
        Out.NewOpc = IA64::TBIT_Z_OR_ANDCM;
        break;
      default:
        return false;
      }
      return true;
    }
    case IA64::PSEUDO_PAR_CMP_Z: {
      if (MI.getNumOperands() < 4 || !MI.getOperand(3).isImm())
        return false;
      const MachineOperand &Op2 = MI.getOperand(2);
      if (!Op2.isReg() || Op2.isUndef() || Op2.getSubReg() != 0 ||
          !Op2.getReg().isVirtual())
        return false;
      unsigned InnerOpc = static_cast<unsigned>(MI.getOperand(3).getImm());
      Out.ValReg = Op2.getReg();
      Out.IsParPseudo = true;
      switch (InnerOpc) {
      case IA64::CMP_GT_AND_Z:
        Out.NewOpc = IA64::TBIT_NZ_AND;
        return true;
      case IA64::CMP4_GT_AND_Z:
        Out.IsCmp4 = true;
        Out.NewOpc = IA64::TBIT_NZ_AND;
        return true;
      case IA64::CMP_LE_AND_Z:
        Out.NewOpc = IA64::TBIT_Z_AND;
        return true;
      case IA64::CMP4_LE_AND_Z:
        Out.IsCmp4 = true;
        Out.NewOpc = IA64::TBIT_Z_AND;
        return true;
      case IA64::CMP_GT_OR_Z:
        Out.NewOpc = IA64::TBIT_NZ_OR;
        return true;
      case IA64::CMP4_GT_OR_Z:
        Out.IsCmp4 = true;
        Out.NewOpc = IA64::TBIT_NZ_OR;
        return true;
      case IA64::CMP_LE_OR_Z:
        Out.NewOpc = IA64::TBIT_Z_OR;
        return true;
      case IA64::CMP4_LE_OR_Z:
        Out.IsCmp4 = true;
        Out.NewOpc = IA64::TBIT_Z_OR;
        return true;
      default:
        return false;
      }
    }
    default:
      return false;
    }
  };

  bool Changed = false;
  for (MachineBasicBlock &MBB : MF) {
    for (auto It = MBB.begin(), End = MBB.end(); It != End;) {
      MachineInstr &MI = *It++;
      SignCmpMatch Match;
      if (!matchSignBitCmp(MI, Match))
        continue;

      // Strip intermediate copies to locate an unpredicated SXT1 / SXT2 / EXTR.
      Register CurReg = Match.ValReg;
      MachineInstr *DefMI = nullptr;
      for (unsigned Step = 0; Step < 4 && CurReg.isVirtual(); ++Step) {
        MachineInstr *Cand = MRI.getUniqueVRegDef(CurReg);
        if (!Cand)
          break;
        if (Cand->isCopy() && Cand->getNumOperands() >= 2 &&
            Cand->getOperand(0).getSubReg() == 0 &&
            Cand->getOperand(1).isReg() && !Cand->getOperand(1).isUndef() &&
            Cand->getOperand(1).getSubReg() == 0 &&
            Cand->getOperand(1).getReg().isVirtual()) {
          CurReg = Cand->getOperand(1).getReg();
          continue;
        }
        DefMI = Cand;
        break;
      }
      if (!DefMI || !isUnpredicated(*DefMI))
        continue;

      unsigned SignBit = 0;
      uint8_t ExtWidth = 0;
      unsigned DefOpc = DefMI->getOpcode();
      if (DefOpc == IA64::SXT1) {
        SignBit = 7;
        ExtWidth = 8;
      } else if (DefOpc == IA64::SXT2) {
        SignBit = 15;
        ExtWidth = 16;
      } else if (DefOpc == IA64::EXTR && DefMI->getNumOperands() >= 4 &&
                 DefMI->getOperand(2).isImm() && DefMI->getOperand(3).isImm()) {
        int64_t Pos = DefMI->getOperand(2).getImm();
        int64_t Len = DefMI->getOperand(3).getImm();
        if (Pos < 0 || Len < 1 || Pos + Len > 64)
          continue;
        unsigned EffLen =
            Match.IsCmp4 ? std::min<unsigned>(static_cast<unsigned>(Len), 32u)
                         : static_cast<unsigned>(Len);
        if (static_cast<unsigned>(Pos) + EffLen > 64u)
          continue;
        SignBit = static_cast<unsigned>(Pos) + EffLen - 1u;
      } else {
        continue;
      }

      if (DefMI->getNumOperands() < 2)
        continue;
      const MachineOperand &SrcOp = DefMI->getOperand(1);
      if (!SrcOp.isReg() || SrcOp.isUndef() || SrcOp.getSubReg() != 0)
        continue;
      Register SrcReg = SrcOp.getReg();
      if (!SrcReg.isVirtual() && SrcReg != IA64::R0)
        continue;
      if (SrcReg.isVirtual() &&
          !MRI.constrainRegClass(SrcReg, &IA64::GRRegClass))
        continue;

      Register DefDstReg = DefMI->getOperand(0).getReg();
      // Always rewrite within the same BB (breaks 1-cycle RAW stall even if
      // DefMI has other uses). Across BBs, rewrite only when DefMI will become
      // dead (either single-use or all non-debug uses are sign-bit compares or
      // demand <= ExtWidth bits) so we never gratuitously extend live ranges.
      if (DefMI->getParent() != &MBB) {
        bool AllUsesFoldable = true;
        for (const MachineOperand &UMO : MRI.use_nodbg_operands(DefDstReg)) {
          const MachineInstr &UseMI = *UMO.getParent();
          if (&UseMI == &MI)
            continue;
          SignCmpMatch OtherMatch;
          if (matchSignBitCmp(UseMI, OtherMatch) &&
              OtherMatch.ValReg == DefDstReg)
            continue;
          if (ExtWidth != 0) {
            SmallVector<std::pair<const MachineInstr *, bool>, 8> ActiveStack;
            unsigned Budget = 32;
            SmallVector<MachineInstr *, 4> Touched;
            DenseMap<Register, DemandedMemoEntry> Memo;
            bool HitCycle = false;
            unsigned UIdx = UseMI.getOperandNo(&UMO);
            if (getOperandDemandedBits(const_cast<MachineInstr &>(UseMI), UIdx,
                                       MRI, ActiveStack, 0, Budget, Touched,
                                       Memo, HitCycle) <= ExtWidth)
              continue;
          }
          AllUsesFoldable = false;
          break;
        }
        if (!AllUsesFoldable)
          continue;
      }

      DebugLoc DL = MI.getDebugLoc();
      uint32_t MIFlags = MI.getFlags();
      if (Match.IsParPseudo) {
        MachineInstrBuilder MIB =
            BuildMI(MBB, MI, DL, TII.get(IA64::PSEUDO_PAR_TBIT))
                .add(MI.getOperand(0))
                .add(MI.getOperand(1))
                .addReg(SrcReg)
                .addImm(SignBit)
                .addImm(Match.NewOpc)
                .setMIFlags(MIFlags);
        (void)MIB;
      } else {
        const MachineOperand &P0Op =
            Match.SwapPredDests ? MI.getOperand(1) : MI.getOperand(0);
        const MachineOperand &P1Op =
            Match.SwapPredDests ? MI.getOperand(0) : MI.getOperand(1);
        unsigned QPIdx = Match.IsFormatA7 ? 3u : 4u;
        MachineInstrBuilder MIB = BuildMI(MBB, MI, DL, TII.get(Match.NewOpc))
                                      .add(P0Op)
                                      .add(P1Op)
                                      .addReg(SrcReg)
                                      .addImm(SignBit)
                                      .add(MI.getOperand(QPIdx))
                                      .setMIFlags(MIFlags);
        for (unsigned Extra = QPIdx + 1, E = MI.getNumOperands(); Extra < E;
             ++Extra)
          MIB.add(MI.getOperand(Extra));
      }

      if (SrcReg.isVirtual())
        MRI.clearKillFlags(SrcReg);
      MI.eraseFromParent();
      ++NumSignBitSxtFoldedToTbit;
      Changed = true;

      if (DefDstReg.isVirtual() && MRI.use_nodbg_empty(DefDstReg)) {
        for (MachineOperand &DMO :
             llvm::make_early_inc_range(MRI.use_operands(DefDstReg))) {
          if (DMO.isDebug())
            DMO.setReg(Register());
        }
        if (It != End && &*It == DefMI)
          ++It;
        DefMI->eraseFromParent();
      }
    }
  }
  return Changed;
}

static bool eliminateDemandedDeadExts(MachineFunction &MF,
                                      MachineRegisterInfo &MRI) {
  bool Changed = false;
  for (unsigned Round = 0; Round < 2; ++Round) {
    bool RoundChanged = false;
    for (MachineBasicBlock &MBB : MF) {
      for (auto It = MBB.begin(), End = MBB.end(); It != End;) {
        MachineInstr &MI = *It++;
        ExtInfo Ext;
        if (!getExtInfo(MI, Ext))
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

        SmallVector<std::pair<const MachineInstr *, bool>, 8> ActiveStack;
        unsigned Budget = 64;
        SmallVector<MachineInstr *, 8> TouchedMIs;
        DenseMap<Register, DemandedMemoEntry> Memo;
        bool HitCycle = false;
        if (getRegDemandedBits(DstReg, MRI, ActiveStack, 0, Budget, TouchedMIs,
                               Memo, HitCycle) > Ext.Width)
          continue;
        if (!MRI.constrainRegClass(SrcReg, MRI.getRegClass(DstReg)))
          continue;

        // Removing the extension can alter upper bits observed by traversed
        // low-bit-preserving ops, so drop wrap/disjoint poison flags on them.
        for (MachineInstr *TouchedMI : TouchedMIs) {
          TouchedMI->clearFlag(MachineInstr::NoUWrap);
          TouchedMI->clearFlag(MachineInstr::NoSWrap);
          TouchedMI->clearFlag(MachineInstr::Disjoint);
        }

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
        RoundChanged = true;
        Changed = true;
      }
    }
    if (!RoundChanged)
      break;
  }
  return Changed;
}

static bool bypassSameBBCmp4Exts(MachineFunction &MF,
                                 const TargetInstrInfo &TII,
                                 MachineRegisterInfo &MRI) {
  bool Changed = false;
  for (MachineBasicBlock &MBB : MF) {
    for (MachineInstr &MI : MBB) {
      unsigned Opc = MI.getOpcode();
      bool IsCmp4 = isCmp4Opcode(Opc);
      if (!IsCmp4) {
        if ((Opc == IA64::PSEUDO_PAR_CMP_RR || Opc == IA64::PSEUDO_PAR_CMP_IR) &&
            MI.getNumOperands() >= 5 && MI.getOperand(4).isImm() &&
            isCmp4Opcode(static_cast<unsigned>(MI.getOperand(4).getImm())))
          IsCmp4 = true;
        else if (Opc == IA64::PSEUDO_PAR_CMP_Z && MI.getNumOperands() >= 4 &&
                 MI.getOperand(3).isImm() &&
                 isCmp4Opcode(static_cast<unsigned>(MI.getOperand(3).getImm())))
          IsCmp4 = true;
      }
      if (!IsCmp4)
        continue;
      int PIdx = MI.findFirstPredOperandIdx();
      for (unsigned OpIdx = 2, E = MI.getDesc().getNumOperands(); OpIdx < E;
           ++OpIdx) {
        if (static_cast<int>(OpIdx) == PIdx)
          continue;
        MachineOperand &MO = MI.getOperand(OpIdx);
        if (!MO.isReg() || MO.isImplicit() || MO.isUndef() ||
            MO.getSubReg() != 0 || !MO.getReg().isVirtual())
          continue;

        Register OrigReg = MO.getReg();
        Register CurReg = OrigReg;
        for (unsigned Step = 0; Step < 4 && CurReg.isVirtual(); ++Step) {
          const MachineInstr *DefMI = MRI.getUniqueVRegDef(CurReg);
          if (!DefMI || DefMI->getParent() != &MBB || !isUnpredicated(*DefMI))
            break;
          ExtInfo DefExt;
          // Only bypass 32-bit extensions (sxt4/zxt4/addp4 _, r0); narrower
          // extensions modify bits within [31:0] that cmp4 inspects.
          if (!getExtInfo(*DefMI, DefExt) || DefExt.Width != 32 ||
              DefMI->getNumOperands() < 2)
            break;
          const MachineOperand &SrcOp = DefMI->getOperand(1);
          if (!SrcOp.isReg() || SrcOp.isUndef() || SrcOp.getSubReg() != 0 ||
              !SrcOp.getReg().isVirtual())
            break;
          CurReg = SrcOp.getReg();
        }

        const TargetRegisterClass *OpRC = TII.getRegClass(MI.getDesc(), OpIdx);
        if (CurReg != OrigReg && OpRC && MRI.constrainRegClass(CurReg, OpRC)) {
          MO.setReg(CurReg);
          MO.setIsKill(false);
          MRI.clearKillFlags(CurReg);
          ++NumCmp4ExtOperandsBypassed;
          Changed = true;
        }
      }
    }
  }
  return Changed;
}

// Prevent RegisterCoalescer from folding a cross-BB COPY $f0 (+0.0) into the
// addend operand (f2) of fma/fnma (Intel SDM Vol. 3: f2 == f0 skips fp_add,
// breaking (-0.0) + (+0.0) -> +0.0). Plain multiplies use physical $f0 directly
// and are unaffected.
static bool materializeFmaAddendPosZero(MachineFunction &MF,
                                        const TargetInstrInfo &TII,
                                        MachineRegisterInfo &MRI) {
  auto isFmaOrFnmaS0 = [](unsigned Opc) {
    switch (Opc) {
    case IA64::FMA_S0:
    case IA64::FMA_S_S0:
    case IA64::FMA_D_S0:
    case IA64::FNMA_S0:
    case IA64::FNMA_S_S0:
    case IA64::FNMA_D_S0:
      return true;
    default:
      return false;
    }
  };
  bool Changed = false;
  for (MachineBasicBlock &MBB : MF) {
    for (MachineInstr &MI : MBB) {
      if (!isFmaOrFnmaS0(MI.getOpcode()) || MI.getNumOperands() < 4)
        continue;
      MachineOperand &AddendOp = MI.getOperand(3);
      if (!AddendOp.isReg() || !AddendOp.getReg().isVirtual() ||
          AddendOp.isUndef() || AddendOp.getSubReg() != 0)
        continue;
      Register Cur = AddendOp.getReg();
      bool IsCopyFromF0 = false;
      for (unsigned Step = 0; Step < 8 && Cur.isVirtual(); ++Step) {
        MachineInstr *DefMI = MRI.getUniqueVRegDef(Cur);
        if (!DefMI || !DefMI->isCopy() || DefMI->getNumOperands() < 2 ||
            !DefMI->getOperand(1).isReg() || DefMI->getOperand(1).isUndef() ||
            DefMI->getOperand(1).getSubReg() != 0)
          break;
        Register Src = DefMI->getOperand(1).getReg();
        if (Src == IA64::F0) {
          IsCopyFromF0 = true;
          break;
        }
        Cur = Src;
      }
      if (!IsCopyFromF0)
        continue;
      Register ZeroFR = MRI.createVirtualRegister(&IA64::FRRegClass);
      BuildMI(MBB, MI, MI.getDebugLoc(), TII.get(IA64::FMERGE_S), ZeroFR)
          .addReg(IA64::F0)
          .addReg(IA64::F0)
          .addReg(IA64::P0);
      AddendOp.setReg(ZeroFR);
      AddendOp.setIsKill(false);
      Changed = true;
    }
  }
  return Changed;
}

static bool runIA64OptExt(MachineFunction &MF) {
  if (!EnableIA64OptExt || MF.getFunction().hasOptNone())
    return false;
  if (!MF.getProperties().hasIsSSA())
    return false;

  const TargetInstrInfo &TII = *MF.getSubtarget().getInstrInfo();
  MachineRegisterInfo &MRI = MF.getRegInfo();
  bool Changed = false;
  Changed |= eliminateForwardRedundantExts(MF, MRI);
  Changed |= narrowComparesToCmp4(MF, TII, MRI);
  Changed |= foldSignBitSxtComparesToTbit(MF, TII, MRI);
  Changed |= eliminateDemandedDeadExts(MF, MRI);
  Changed |= bypassSameBBCmp4Exts(MF, TII, MRI);
  Changed |= materializeFmaAddendPosZero(MF, TII, MRI);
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
