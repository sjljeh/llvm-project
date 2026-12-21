//===-- IA64PipelinerExpander.cpp - IA-64 Rotating-Register SWP Expander --===//
//
// Part of the LLVM Project, under the Apache License v2.0 with LLVM Exceptions.
// See https://llvm.org/LICENSE.txt for license information.
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
//
//===----------------------------------------------------------------------===//
//
// Implements IA-64 (Intel Itanium) hardware rotating-register software
// pipelining plugged into LLVM's generic MachinePipeliner (Swing Modulo
// Scheduling) via TargetInstrInfo::PipelinerLoopInfo::expandModuloSchedule().
//
// Supports both:
//   - Counted single-BB loops lowered to `br.ctop.dptk.few` using `ar.lc`,
//     `ar.ec`, `pr.rot = 0x10000`, stage predicates `p(16 + s)`, and rotating
//     GRs `r32..r(32+sor-1)` / rotating FRs `f32..f127`.
//   - Data-dependent single-BB while-loops (`isWhileLoop() == true`) lowered
//     to `(p16) br.wtop.dptk.many` using `ar.ec`, `pr.rot = 0x20000`, stage
//     predicates `p(17 + s)`, and stage-0 loop-closing `.unc` compare writing
//     the continuation predicate `p16` (Intel Itanium SDM Vol. 1 §7.4).
//
//===----------------------------------------------------------------------===//

#include "IA64.h"
#include "IA64InstrInfo.h"
#include "IA64MachineFunctionInfo.h"
#include "IA64RegisterInfo.h"
#include "IA64Subtarget.h"
#include "MCTargetDesc/IA64BaseInfo.h"
#include "llvm/ADT/BitVector.h"
#include "llvm/ADT/DenseMap.h"
#include "llvm/ADT/DenseSet.h"
#include "llvm/ADT/STLExtras.h"
#include "llvm/ADT/SmallPtrSet.h"
#include "llvm/ADT/SmallVector.h"
#include "llvm/ADT/Statistic.h"
#include "llvm/CodeGen/LiveIntervals.h"
#include "llvm/CodeGen/MachineBasicBlock.h"
#include "llvm/CodeGen/MachineDomTreeUpdater.h"
#include "llvm/CodeGen/MachineDominators.h"
#include "llvm/CodeGen/MachineFrameInfo.h"
#include "llvm/CodeGen/MachineFunction.h"
#include "llvm/CodeGen/MachineInstr.h"
#include "llvm/CodeGen/MachineInstrBuilder.h"
#include "llvm/CodeGen/MachineLoopInfo.h"
#include "llvm/CodeGen/MachinePipeliner.h"
#include "llvm/CodeGen/MachineRegisterInfo.h"
#include "llvm/CodeGen/ModuloSchedule.h"
#include "llvm/CodeGen/TargetInstrInfo.h"
#include "llvm/CodeGen/TargetRegisterInfo.h"
#include "llvm/IR/Dominators.h"
#include "llvm/IR/Function.h"
#include "llvm/Support/CommandLine.h"
#include "llvm/Support/Debug.h"
#include "llvm/Support/MathExtras.h"
#include <algorithm>
#include <cstdint>
#include <limits>
#include <memory>
#include <optional>
#include <utility>

#define DEBUG_TYPE "ia64-pipeliner-expander"

STATISTIC(NumIA64CtopLoops,
          "Number of counted loops expanded to IA-64 br.ctop SWP");
STATISTIC(NumIA64WtopLoops,
          "Number of while-loops expanded to IA-64 br.wtop SWP");

using namespace llvm;

static cl::opt<bool> EnableIA64WtopSWP(
    "ia64-enable-wtop-swp", cl::init(true), cl::Hidden,
    cl::desc("Enable IA-64 br.wtop while-loop software pipelining"));

static cl::opt<unsigned> IA64MaxRotGRs(
    "ia64-max-rot-grs", cl::init(32), cl::Hidden,
    cl::desc("Default maximum rotating GRs (sor * 8) per IA-64 function"));

namespace {

//===----------------------------------------------------------------------===//
// Hardware Predicate & Compare Classification Helpers
//===----------------------------------------------------------------------===//

/// Map a normal or unconditional IA-64 compare opcode to its `.unc` variant so
/// loop-closing compares in br.wtop kernels unconditionally clear p16 to 0
/// during epilog drain when p17 == 0 (Intel SDM Vol. 1 §7.4.2).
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
  case IA64::FCMP_LT_S0:
  case IA64::FCMP_LT_UNC_S0:
    return IA64::FCMP_LT_UNC_S0;
  case IA64::FCMP_LE_S0:
  case IA64::FCMP_LE_UNC_S0:
    return IA64::FCMP_LE_UNC_S0;
  case IA64::FCMP_UNORD_S0:
  case IA64::FCMP_UNORD_UNC_S0:
    return IA64::FCMP_UNORD_UNC_S0;
  case IA64::FCLASS_M:
  case IA64::FCLASS_M_UNC:
    return IA64::FCLASS_M_UNC;
  default:
    return 0;
  }
}

enum class IntCmpKind : uint8_t {
  None,
  Eq,
  Lt,
  Ltu,
};

struct DecodedIntCmp {
  IntCmpKind Kind = IntCmpKind::None;
  bool Is32Bit = false;
  bool IsImmLHS = false;
  unsigned UncOpc = 0;
  unsigned RegRegUncOpc = 0;
};

static DecodedIntCmp decodeIntCmp(unsigned Opc) {
  switch (Opc) {
  case IA64::CMP_EQ:
  case IA64::CMP_EQ_UNC:
    return {IntCmpKind::Eq, false, false, IA64::CMP_EQ_UNC, IA64::CMP_EQ_UNC};
  case IA64::CMP_EQ_IMM:
  case IA64::CMP_EQ_UNC_IMM:
    return {IntCmpKind::Eq, false, true, IA64::CMP_EQ_UNC_IMM,
            IA64::CMP_EQ_UNC};
  case IA64::CMP_LT:
  case IA64::CMP_LT_UNC:
    return {IntCmpKind::Lt, false, false, IA64::CMP_LT_UNC, IA64::CMP_LT_UNC};
  case IA64::CMP_LT_IMM:
  case IA64::CMP_LT_UNC_IMM:
    return {IntCmpKind::Lt, false, true, IA64::CMP_LT_UNC_IMM,
            IA64::CMP_LT_UNC};
  case IA64::CMP_LTU:
  case IA64::CMP_LTU_UNC:
    return {IntCmpKind::Ltu, false, false, IA64::CMP_LTU_UNC,
            IA64::CMP_LTU_UNC};
  case IA64::CMP_LTU_IMM:
  case IA64::CMP_LTU_UNC_IMM:
    return {IntCmpKind::Ltu, false, true, IA64::CMP_LTU_UNC_IMM,
            IA64::CMP_LTU_UNC};
  case IA64::CMP4_EQ:
  case IA64::CMP4_EQ_UNC:
    return {IntCmpKind::Eq, true, false, IA64::CMP4_EQ_UNC, IA64::CMP4_EQ_UNC};
  case IA64::CMP4_EQ_IMM:
  case IA64::CMP4_EQ_UNC_IMM:
    return {IntCmpKind::Eq, true, true, IA64::CMP4_EQ_UNC_IMM,
            IA64::CMP4_EQ_UNC};
  case IA64::CMP4_LT:
  case IA64::CMP4_LT_UNC:
    return {IntCmpKind::Lt, true, false, IA64::CMP4_LT_UNC, IA64::CMP4_LT_UNC};
  case IA64::CMP4_LT_IMM:
  case IA64::CMP4_LT_UNC_IMM:
    return {IntCmpKind::Lt, true, true, IA64::CMP4_LT_UNC_IMM,
            IA64::CMP4_LT_UNC};
  case IA64::CMP4_LTU:
  case IA64::CMP4_LTU_UNC:
    return {IntCmpKind::Ltu, true, false, IA64::CMP4_LTU_UNC,
            IA64::CMP4_LTU_UNC};
  case IA64::CMP4_LTU_IMM:
  case IA64::CMP4_LTU_UNC_IMM:
    return {IntCmpKind::Ltu, true, true, IA64::CMP4_LTU_UNC_IMM,
            IA64::CMP4_LTU_UNC};
  default:
    return {};
  }
}

static unsigned getNonPostIncOpcode(unsigned Opc, bool &IsLoad) {
  switch (Opc) {
  case IA64::LD1_IMM:        IsLoad = true;  return IA64::LD1;
  case IA64::LD1_NT1_IMM:    IsLoad = true;  return IA64::LD1_NT1;
  case IA64::LD1_NTA_IMM:    IsLoad = true;  return IA64::LD1_NTA;
  case IA64::LD2_IMM:        IsLoad = true;  return IA64::LD2;
  case IA64::LD2_NT1_IMM:    IsLoad = true;  return IA64::LD2_NT1;
  case IA64::LD2_NTA_IMM:    IsLoad = true;  return IA64::LD2_NTA;
  case IA64::LD4_IMM:        IsLoad = true;  return IA64::LD4;
  case IA64::LD4_NT1_IMM:    IsLoad = true;  return IA64::LD4_NT1;
  case IA64::LD4_NTA_IMM:    IsLoad = true;  return IA64::LD4_NTA;
  case IA64::LD8_IMM:        IsLoad = true;  return IA64::LD8;
  case IA64::LD8_NT1_IMM:    IsLoad = true;  return IA64::LD8_NT1;
  case IA64::LD8_NTA_IMM:    IsLoad = true;  return IA64::LD8_NTA;
  case IA64::LDFS_IMM:       IsLoad = true;  return IA64::LDFS;
  case IA64::LDFS_NT1_IMM:   IsLoad = true;  return IA64::LDFS_NT1;
  case IA64::LDFS_NTA_IMM:   IsLoad = true;  return IA64::LDFS_NTA;
  case IA64::LDFD_IMM:       IsLoad = true;  return IA64::LDFD;
  case IA64::LDFD_NT1_IMM:   IsLoad = true;  return IA64::LDFD_NT1;
  case IA64::LDFD_NTA_IMM:   IsLoad = true;  return IA64::LDFD_NTA;
  case IA64::LDFE_IMM:       IsLoad = true;  return IA64::LDFE;
  case IA64::LDFE_NT1_IMM:   IsLoad = true;  return IA64::LDFE_NT1;
  case IA64::LDFE_NTA_IMM:   IsLoad = true;  return IA64::LDFE_NTA;
  case IA64::LDF8_IMM:       IsLoad = true;  return IA64::LDF8;
  case IA64::LDF8_NT1_IMM:   IsLoad = true;  return IA64::LDF8_NT1;
  case IA64::LDF8_NTA_IMM:   IsLoad = true;  return IA64::LDF8_NTA;
  case IA64::ST1_IMM:        IsLoad = false; return IA64::ST1;
  case IA64::ST1_NTA_IMM:    IsLoad = false; return IA64::ST1_NTA;
  case IA64::ST2_IMM:        IsLoad = false; return IA64::ST2;
  case IA64::ST2_NTA_IMM:    IsLoad = false; return IA64::ST2_NTA;
  case IA64::ST4_IMM:        IsLoad = false; return IA64::ST4;
  case IA64::ST4_NTA_IMM:    IsLoad = false; return IA64::ST4_NTA;
  case IA64::ST8_IMM:        IsLoad = false; return IA64::ST8;
  case IA64::ST8_NTA_IMM:    IsLoad = false; return IA64::ST8_NTA;
  case IA64::ST8_SPILL_IMM:  IsLoad = false; return IA64::ST8_SPILL;
  case IA64::ST8_SPILL_NTA_IMM: IsLoad = false; return IA64::ST8_SPILL_NTA;
  case IA64::STFS_IMM:       IsLoad = false; return IA64::STFS;
  case IA64::STFS_NTA_IMM:   IsLoad = false; return IA64::STFS_NTA;
  case IA64::STFD_IMM:       IsLoad = false; return IA64::STFD;
  case IA64::STFD_NTA_IMM:   IsLoad = false; return IA64::STFD_NTA;
  case IA64::STFE_IMM:       IsLoad = false; return IA64::STFE;
  case IA64::STFE_NTA_IMM:   IsLoad = false; return IA64::STFE_NTA;
  case IA64::STF8_IMM:       IsLoad = false; return IA64::STF8;
  case IA64::STF8_NTA_IMM:   IsLoad = false; return IA64::STF8_NTA;
  case IA64::STF_SPILL_IMM:  IsLoad = false; return IA64::STF_SPILL;
  case IA64::STF_SPILL_NTA_IMM: IsLoad = false; return IA64::STF_SPILL_NTA;
  default:
    return 0;
  }
}

/// Return true if MI is a pure, non-trapping, loop-invariant address/constant
/// materialization that can be hoisted cleanly into PreheaderBB during SWP
/// expansion (since LoopBB has no calls, allocas, or gp/sp/fp writes).
static bool isHoistableInvariantPseudo(const MachineInstr &MI) {
  unsigned Opc = MI.getOpcode();
  if (Opc == IA64::PSEUDO_LOAD_GLOBAL_ADDR)
    return MI.getNumOperands() >= 2 && MI.getOperand(0).isReg() &&
           MI.getOperand(0).getReg().isVirtual() &&
           MI.getOperand(0).getSubReg() == 0;
  if (Opc == IA64::PSEUDO_MOV_IMM64)
    return MI.getNumOperands() >= 2 && MI.getOperand(0).isReg() &&
           MI.getOperand(0).getReg().isVirtual() &&
           MI.getOperand(0).getSubReg() == 0 && MI.getOperand(1).isImm();
  if (Opc == IA64::PSEUDO_FI_ADDR)
    return MI.getNumOperands() >= 3 && MI.getOperand(0).isReg() &&
           MI.getOperand(0).getReg().isVirtual() &&
           MI.getOperand(0).getSubReg() == 0 && MI.getOperand(1).isFI();
  if ((Opc == IA64::ADDS || Opc == IA64::ADDL) && MI.getNumOperands() >= 4 &&
      MI.getOperand(0).isReg() && MI.getOperand(0).getReg().isVirtual() &&
      MI.getOperand(0).getSubReg() == 0 && MI.getOperand(1).isImm() &&
      MI.getOperand(2).isReg() && MI.getOperand(2).getReg() == IA64::R0 &&
      MI.getOperand(3).isReg() && MI.getOperand(3).getReg() == IA64::P0)
    return true;
  if (Opc == IA64::MOVL && MI.getNumOperands() >= 3 &&
      MI.getOperand(0).isReg() && MI.getOperand(0).getReg().isVirtual() &&
      MI.getOperand(0).getSubReg() == 0 && MI.getOperand(1).isImm() &&
      MI.getOperand(2).isReg() && MI.getOperand(2).getReg() == IA64::P0)
    return true;
  if (Opc == IA64::DEP_Z_IMM && MI.getNumOperands() >= 5 &&
      MI.getOperand(0).isReg() && MI.getOperand(0).getReg().isVirtual() &&
      MI.getOperand(0).getSubReg() == 0 && MI.getOperand(1).isImm() &&
      MI.getOperand(2).isImm() && MI.getOperand(3).isImm() &&
      MI.getOperand(4).isReg() && MI.getOperand(4).getReg() == IA64::P0)
    return true;
  return false;
}

static bool is32BitNoOpExt(const MachineInstr &MI, Register &SrcOut) {
  unsigned Opc = MI.getOpcode();
  if ((Opc == IA64::ZXT4 || Opc == IA64::SXT4) && MI.getNumOperands() >= 2 &&
      MI.getOperand(1).isReg() && !MI.getOperand(1).isUndef() &&
      MI.getOperand(1).getSubReg() == 0) {
    SrcOut = MI.getOperand(1).getReg();
    return true;
  }
  if (Opc == IA64::ADDP4 && MI.getNumOperands() >= 3 &&
      MI.getOperand(1).isReg() && !MI.getOperand(1).isUndef() &&
      MI.getOperand(1).getSubReg() == 0 && MI.getOperand(2).isReg() &&
      MI.getOperand(2).getReg() == IA64::R0) {
    SrcOut = MI.getOperand(1).getReg();
    return true;
  }
  return false;
}

static bool isConstantInvariantPhysReg(MCRegister Reg) {
  return Reg == IA64::R0 || Reg == IA64::R1 || Reg == IA64::R12 ||
         Reg == IA64::R13 || Reg == IA64::F0 || Reg == IA64::F1 ||
         Reg == IA64::P0;
}

static bool isLoopInvariantReg(Register Reg, const MachineBasicBlock &LoopBB,
                               const MachineRegisterInfo &MRI) {
  if (Reg.isPhysical())
    return isConstantInvariantPhysReg(Reg.asMCReg());
  MachineInstr *Def = MRI.getUniqueVRegDef(Reg);
  return Def && (Def->getParent() != &LoopBB || isHoistableInvariantPseudo(*Def));
}

static bool isUnpredicatedDef(const MachineInstr &MI) {
  int PIdx = MI.findFirstPredOperandIdx();
  if (PIdx == -1)
    return true;
  const MachineOperand &PMO = MI.getOperand(PIdx);
  return PMO.isReg() && PMO.getReg() == IA64::P0;
}

/// Extract a constant 64-bit integer value if Reg is defined by a simple
/// loop-invariant constant materialization (r0, adds imm, r0, addl imm, r0,
/// movl imm, or PSEUDO_MOV_IMM64).
static std::optional<int64_t> getConstantRegValue(
    Register Reg, const MachineRegisterInfo &MRI, unsigned Depth = 0) {
  if (Depth > 4)
    return std::nullopt;
  if (Reg == IA64::R0)
    return 0;
  if (!Reg.isVirtual())
    return std::nullopt;
  const MachineInstr *Def = MRI.getUniqueVRegDef(Reg);
  if (!Def || !isUnpredicatedDef(*Def))
    return std::nullopt;
  unsigned Opc = Def->getOpcode();
  if (Def->isCopy() && Def->getOperand(1).isReg() &&
      !Def->getOperand(1).isUndef() && Def->getOperand(1).getSubReg() == 0)
    return getConstantRegValue(Def->getOperand(1).getReg(), MRI, Depth + 1);
  if ((Opc == IA64::ADDS || Opc == IA64::ADDL) && Def->getNumOperands() >= 3 &&
      Def->getOperand(1).isImm() && Def->getOperand(2).isReg() &&
      !Def->getOperand(2).isUndef() && Def->getOperand(2).getSubReg() == 0) {
    if (auto Base = getConstantRegValue(Def->getOperand(2).getReg(), MRI,
                                        Depth + 1)) {
      int64_t Sum = 0;
      if (!llvm::AddOverflow(*Base, Def->getOperand(1).getImm(), Sum))
        return Sum;
    }
  }
  if ((Opc == IA64::MOVL || Opc == IA64::PSEUDO_MOV_IMM64) &&
      Def->getNumOperands() >= 2 && Def->getOperand(1).isImm())
    return Def->getOperand(1).getImm();
  if (Opc == IA64::DEP_Z_IMM && Def->getNumOperands() >= 4 &&
      Def->getOperand(1).isImm() && Def->getOperand(2).isImm() &&
      Def->getOperand(3).isImm()) {
    int64_t Imm8 = Def->getOperand(1).getImm();
    int64_t Pos = Def->getOperand(2).getImm();
    int64_t Len = Def->getOperand(3).getImm();
    if (isInt<8>(Imm8) && Pos >= 0 && Pos < 64 && Len >= 1 && Len <= 64)
      return static_cast<int64_t>(IA64::evalDepZImm(
          Imm8, static_cast<unsigned>(Pos), static_cast<unsigned>(Len)));
  }
  return std::nullopt;
}

/// Return true if Reg is statically known to have its lowest K bits all zero.
/// Used to prove `(Bound - Init) % 2^K == 0` for wrap-exact power-of-2 counted
/// loops (e.g., runtime-unrolled 2x/4x loops whose step dropped nuw/nsw).
static bool hasKnownLowZeroBits(Register Reg, unsigned K,
                                const MachineRegisterInfo &MRI,
                                unsigned Depth = 0) {
  if (K == 0)
    return true;
  if (K > 64 || Depth > 6)
    return false;
  if (Reg == IA64::R0)
    return true;
  const uint64_t Mask = (K == 64) ? ~0ULL : ((1ULL << K) - 1ULL);
  if (auto C = getConstantRegValue(Reg, MRI))
    return (static_cast<uint64_t>(*C) & Mask) == 0;
  if (!Reg.isVirtual())
    return false;
  const MachineInstr *Def = MRI.getUniqueVRegDef(Reg);
  if (!Def || !isUnpredicatedDef(*Def))
    return false;
  auto isCleanRegOp = [](const MachineOperand &MO) {
    return MO.isReg() && !MO.isUndef() && MO.getSubReg() == 0;
  };
  unsigned Opc = Def->getOpcode();
  if (Def->isCopy() && isCleanRegOp(Def->getOperand(1)))
    return hasKnownLowZeroBits(Def->getOperand(1).getReg(), K, MRI, Depth + 1);
  if (Opc == IA64::AND_IMM && Def->getNumOperands() >= 3 &&
      Def->getOperand(1).isImm() && isCleanRegOp(Def->getOperand(2))) {
    if ((static_cast<uint64_t>(Def->getOperand(1).getImm()) & Mask) == 0)
      return true;
    return hasKnownLowZeroBits(Def->getOperand(2).getReg(), K, MRI, Depth + 1);
  }
  if (Opc == IA64::AND && Def->getNumOperands() >= 3 &&
      isCleanRegOp(Def->getOperand(1)) && isCleanRegOp(Def->getOperand(2))) {
    return hasKnownLowZeroBits(Def->getOperand(1).getReg(), K, MRI,
                               Depth + 1) ||
           hasKnownLowZeroBits(Def->getOperand(2).getReg(), K, MRI, Depth + 1);
  }
  if (Opc == IA64::DEP_Z && Def->getNumOperands() >= 4 &&
      Def->getOperand(2).isImm())
    return Def->getOperand(2).getImm() >= static_cast<int64_t>(K);
  if (Opc == IA64::SHLADD && Def->getNumOperands() >= 4 &&
      Def->getOperand(2).isImm() && isCleanRegOp(Def->getOperand(3))) {
    return Def->getOperand(2).getImm() >= static_cast<int64_t>(K) &&
           hasKnownLowZeroBits(Def->getOperand(3).getReg(), K, MRI, Depth + 1);
  }
  if ((Opc == IA64::ADD || Opc == IA64::SUB) && Def->getNumOperands() >= 3 &&
      isCleanRegOp(Def->getOperand(1)) && isCleanRegOp(Def->getOperand(2))) {
    return hasKnownLowZeroBits(Def->getOperand(1).getReg(), K, MRI,
                               Depth + 1) &&
           hasKnownLowZeroBits(Def->getOperand(2).getReg(), K, MRI, Depth + 1);
  }
  if ((Opc == IA64::ADDS || Opc == IA64::ADDL) && Def->getNumOperands() >= 3 &&
      Def->getOperand(1).isImm() && isCleanRegOp(Def->getOperand(2))) {
    return (static_cast<uint64_t>(Def->getOperand(1).getImm()) & Mask) == 0 &&
           hasKnownLowZeroBits(Def->getOperand(2).getReg(), K, MRI, Depth + 1);
  }
  Register ExtSrc;
  if (K <= 32 && is32BitNoOpExt(*Def, ExtSrc))
    return hasKnownLowZeroBits(ExtSrc, K, MRI, Depth + 1);
  return false;
}

/// Extract (InitReg, LoopReg) from a 2-incoming-edge PHI in LoopBB.
static bool getLoopPhiOperands(const MachineInstr &Phi,
                               const MachineBasicBlock *LoopBB,
                               const MachineBasicBlock *PreheaderBB,
                               Register &InitReg, Register &LoopReg) {
  if (!Phi.isPHI() || Phi.getNumOperands() != 5)
    return false;
  InitReg = Register();
  LoopReg = Register();
  for (unsigned I = 1; I < 5; I += 2) {
    if (!Phi.getOperand(I).isReg() || Phi.getOperand(I).isUndef() ||
        Phi.getOperand(I).getSubReg() != 0 || !Phi.getOperand(I + 1).isMBB())
      return false;
    MachineBasicBlock *Pred = Phi.getOperand(I + 1).getMBB();
    if (Pred == LoopBB)
      LoopReg = Phi.getOperand(I).getReg();
    else if (Pred == PreheaderBB)
      InitReg = Phi.getOperand(I).getReg();
    else
      return false;
  }
  return InitReg.isValid() && LoopReg.isValid();
}

/// Inspect a candidate IV step instruction (`NextReg = StepMI(PhiReg, Step)`).
/// Supports ADDS, ADDL, and immediate post-increment loads/stores.
static bool matchConstStepInst(const MachineInstr &MI, Register NextReg,
                               Register PhiReg, int64_t &StepOut) {
  unsigned Opc = MI.getOpcode();
  if ((Opc == IA64::ADDS || Opc == IA64::ADDL) && MI.getNumOperands() >= 3 &&
      MI.getOperand(0).isReg() && MI.getOperand(0).getReg() == NextReg &&
      MI.getOperand(1).isImm() && MI.getOperand(2).isReg() &&
      MI.getOperand(2).getReg() == PhiReg) {
    StepOut = MI.getOperand(1).getImm();
    return StepOut != 0;
  }
  // Immediate post-increment loads/stores (`$r3 = $r3_wb`, imm9 step).
  if (IA64::getPostIncKind(MI.getDesc().TSFlags) == IA64::PostInc_Imm) {
    for (unsigned DefIdx = 0, E = MI.getNumOperands(); DefIdx < E; ++DefIdx) {
      const MachineOperand &DMO = MI.getOperand(DefIdx);
      if (!DMO.isReg() || !DMO.isDef() || DMO.getReg() != NextReg)
        continue;
      unsigned TiedUseIdx = 0;
      if (!MI.isRegTiedToUseOperand(DefIdx, &TiedUseIdx))
        continue;
      if (!MI.getOperand(TiedUseIdx).isReg() ||
          MI.getOperand(TiedUseIdx).getReg() != PhiReg)
        continue;
      for (unsigned OpIdx = 0; OpIdx < E; ++OpIdx) {
        if (MI.getOperand(OpIdx).isImm()) {
          StepOut = MI.getOperand(OpIdx).getImm();
          return StepOut != 0;
        }
      }
    }
  }
  return false;
}

//===----------------------------------------------------------------------===//
// Counted Loop Trip-Count Descriptor (for br.ctop)
//===----------------------------------------------------------------------===//

struct CountedLoopDesc {
  enum class FormulaKind : uint8_t {
    None,
    /// `ar.lc = ((Init - Bound) >> StepShift) - 1` (or `zxt4(...)` for 32-bit).
    /// Used for `step == -2^StepShift`, `iv_next != Bound` (including `Bound == 0`).
    EqStepNeg1,
    /// `ar.lc = ((Bound - Init) >> StepShift) - 1` (or `zxt4(...)` for 32-bit).
    /// Used for `step == +2^StepShift`, `iv_next != Bound`.
    EqStepPos1,
    /// `ar.lc = (Bound - Init) >> StepShift` (or `zxt4(...)` for 32-bit).
    /// Used for pre-increment `iv != Bound` with `step == +2^StepShift`.
    PreEqStepPos1,
    /// `ar.lc = (Init - Bound) >> StepShift` (or `zxt4(...)` for 32-bit).
    /// Used for pre-increment `iv != Bound` with `step == -2^StepShift`.
    PreEqStepNeg1,
    /// `iv1 = Init + 1; if (iv1 < Bound) ar.lc = Bound - iv1 else ar.lc = 0`.
    /// Bit-exact for `step == +1`, `iv_next < Bound` (signed or unsigned,
    /// 32-bit or 64-bit).
    LtStepPos1,
    /// `iv1 = Init - 1; if (Bound < iv1) ar.lc = iv1 - Bound else ar.lc = 0`.
    /// Bit-exact for `step == -1`, `Bound < iv_next` (signed or unsigned,
    /// 32-bit or 64-bit).
    GtStepNeg1,
    /// Pre-increment `if (Init < Bound) ar.lc = Bound - Init else ar.lc = 0`.
    PreLtStepPos1,
    /// Pre-increment `if (Bound < Init) ar.lc = Init - Bound else ar.lc = 0`.
    PreGtStepNeg1,
    /// `ar.lc` is already initialized to `TripCount - 1` before LoopBB by
    /// HardwareLoops (`PSEUDO_SET_LC[_IMM]` + `BR_CLOOP_*`).
    PreloadedLC,
  };

  FormulaKind Formula = FormulaKind::None;
  bool Is32Bit = false;
  uint8_t StepShift = 0;        // log2(|Step|) for power-of-2 Eq step loops.
  unsigned CmpRegRegUncOpc = 0; // For LtStepPos1 / GtStepNeg1 preheader guard.
  Register InitReg;             // Loop-invariant IV initial value.
  Register BoundReg;            // Loop-invariant bound (or NoRegister if imm).
  int64_t BoundImm = 0;         // Bound immediate when BoundReg is invalid.
  MachineInstr *IVPhi = nullptr;
  MachineInstr *IVStep = nullptr;
  MachineInstr *LoopCmp = nullptr;
  std::optional<uint64_t> KnownConstTripCount;

  bool isValid() const { return Formula != FormulaKind::None; }
};

/// Estimate the constant trip count if both Init and Bound are statically known.
static std::optional<uint64_t>
computeKnownTripCount(const CountedLoopDesc &Desc,
                      const MachineRegisterInfo &MRI) {
  auto InitOpt = getConstantRegValue(Desc.InitReg, MRI);
  if (!InitOpt)
    return std::nullopt;
  std::optional<int64_t> BoundOpt =
      Desc.BoundReg.isValid() ? getConstantRegValue(Desc.BoundReg, MRI)
                              : std::optional<int64_t>(Desc.BoundImm);
  if (!BoundOpt)
    return std::nullopt;

  uint64_t InitU = static_cast<uint64_t>(*InitOpt);
  uint64_t BoundU = static_cast<uint64_t>(*BoundOpt);
  uint64_t Mask = Desc.Is32Bit ? 0xFFFFFFFFULL : ~0ULL;

  auto computeLtTrips = [&](uint64_t LHS, uint64_t RHS) -> std::optional<uint64_t> {
    bool IsSigned = (Desc.CmpRegRegUncOpc == IA64::CMP_LT_UNC ||
                     Desc.CmpRegRegUncOpc == IA64::CMP4_LT_UNC);
    if (Desc.Is32Bit) {
      uint32_t L = static_cast<uint32_t>(LHS);
      uint32_t R = static_cast<uint32_t>(RHS);
      bool Cont = IsSigned ? (static_cast<int32_t>(L) < static_cast<int32_t>(R))
                           : (L < R);
      if (!Cont)
        return 1ULL;
      uint64_t Rem = static_cast<uint64_t>(R - L);
      if (Desc.StepShift > 0)
        return 1ULL + (((Rem - 1ULL) >> Desc.StepShift) + 1ULL);
      return 1ULL + Rem;
    }
    bool Cont = IsSigned ? (static_cast<int64_t>(LHS) < static_cast<int64_t>(RHS))
                         : (LHS < RHS);
    if (!Cont)
      return 1ULL;
    uint64_t Rem = RHS - LHS;
    if (Desc.StepShift > 0) {
      uint64_t Extra = ((Rem - 1ULL) >> Desc.StepShift) + 1ULL;
      return (Extra == ~0ULL) ? std::nullopt : std::optional<uint64_t>(1ULL + Extra);
    }
    return (Rem == ~0ULL) ? std::nullopt : std::optional<uint64_t>(Rem + 1);
  };

  switch (Desc.Formula) {
  case CountedLoopDesc::FormulaKind::EqStepNeg1: {
    uint64_t D = (InitU - BoundU) & Mask;
    if (Desc.StepShift > 0) {
      if ((D & ((1ULL << Desc.StepShift) - 1)) != 0)
        return std::nullopt;
      D >>= Desc.StepShift;
    }
    return D == 0 ? std::nullopt : std::optional<uint64_t>(D);
  }
  case CountedLoopDesc::FormulaKind::EqStepPos1: {
    uint64_t D = (BoundU - InitU) & Mask;
    if (Desc.StepShift > 0) {
      if ((D & ((1ULL << Desc.StepShift) - 1)) != 0)
        return std::nullopt;
      D >>= Desc.StepShift;
    }
    return D == 0 ? std::nullopt : std::optional<uint64_t>(D);
  }
  case CountedLoopDesc::FormulaKind::PreEqStepPos1: {
    uint64_t D = (BoundU - InitU) & Mask;
    if (Desc.StepShift > 0) {
      if ((D & ((1ULL << Desc.StepShift) - 1)) != 0)
        return std::nullopt;
      D >>= Desc.StepShift;
    }
    return (D == Mask) ? std::nullopt : std::optional<uint64_t>(D + 1);
  }
  case CountedLoopDesc::FormulaKind::PreEqStepNeg1: {
    uint64_t D = (InitU - BoundU) & Mask;
    if (Desc.StepShift > 0) {
      if ((D & ((1ULL << Desc.StepShift) - 1)) != 0)
        return std::nullopt;
      D >>= Desc.StepShift;
    }
    return (D == Mask) ? std::nullopt : std::optional<uint64_t>(D + 1);
  }
  case CountedLoopDesc::FormulaKind::LtStepPos1:
    return computeLtTrips(InitU + (1ULL << Desc.StepShift), BoundU);
  case CountedLoopDesc::FormulaKind::GtStepNeg1:
    return computeLtTrips(BoundU, InitU - (1ULL << Desc.StepShift));
  case CountedLoopDesc::FormulaKind::PreLtStepPos1:
    return computeLtTrips(InitU, BoundU);
  case CountedLoopDesc::FormulaKind::PreGtStepNeg1:
    return computeLtTrips(BoundU, InitU);
  case CountedLoopDesc::FormulaKind::PreloadedLC:
    return Desc.KnownConstTripCount;
  case CountedLoopDesc::FormulaKind::None:
    return std::nullopt;
  }
  return std::nullopt;
}

/// Attempt to recognize a bit-exact counted loop from the loop-closing compare.
static CountedLoopDesc analyzeCountedLoop(MachineBasicBlock &LoopBB,
                                          MachineBasicBlock &PreheaderBB,
                                          MachineInstr &CmpMI,
                                          bool ContinueOnTrue,
                                          const MachineRegisterInfo &MRI) {
  CountedLoopDesc Desc;
  DecodedIntCmp DC = decodeIntCmp(CmpMI.getOpcode());
  if (DC.Kind == IntCmpKind::None)
    return Desc;

  // Extract (LHS, RHS) of CmpMI. For FmtA8 (`*_IMM`), Op 2 is imm8 (LHS) and
  // Op 3 is GR (RHS). For FmtA6, Op 2 is GR (LHS) and Op 3 is GR (RHS).
  bool HasLHSImm = DC.IsImmLHS;
  int64_t LHSImm = HasLHSImm ? CmpMI.getOperand(2).getImm() : 0;
  Register LHSReg = HasLHSImm ? Register() : CmpMI.getOperand(2).getReg();
  Register RHSReg = CmpMI.getOperand(3).getReg();

  auto tryMatchIV = [&](Register CandReg, bool IVOnLHS, Register OtherReg,
                        bool OtherIsImm, int64_t OtherImm) -> bool {
    if (!CandReg.isVirtual())
      return false;
    if (!OtherIsImm && !isLoopInvariantReg(OtherReg, LoopBB, MRI))
      return false;

    MachineInstr *Def = MRI.getUniqueVRegDef(CandReg);
    if (!Def || Def->getParent() != &LoopBB)
      return false;

    bool IsPostIncCmp = false;
    MachineInstr *PhiMI = nullptr;
    MachineInstr *StepMI = nullptr;
    Register InitReg, LoopReg;
    int64_t Step = 0;

    if (Def->isPHI()) {
      PhiMI = Def;
      if (!getLoopPhiOperands(*PhiMI, &LoopBB, &PreheaderBB, InitReg, LoopReg))
        return false;
      if (!LoopReg.isVirtual())
        return false;
      StepMI = MRI.getUniqueVRegDef(LoopReg);
      if (!StepMI || StepMI->getParent() != &LoopBB)
        return false;
      Register UnwrappedLoopReg = LoopReg;
      if (DC.Is32Bit) {
        Register ExtSrc;
        if (is32BitNoOpExt(*StepMI, ExtSrc) && ExtSrc.isVirtual()) {
          MachineInstr *Inner = MRI.getUniqueVRegDef(ExtSrc);
          if (Inner && Inner->getParent() == &LoopBB) {
            StepMI = Inner;
            UnwrappedLoopReg = ExtSrc;
          }
        }
      }
      if (!matchConstStepInst(*StepMI, UnwrappedLoopReg,
                              PhiMI->getOperand(0).getReg(), Step))
        return false;
      IsPostIncCmp = false;
    } else {
      StepMI = Def;
      // Find the PHI in LoopBB whose backedge operand is CandReg (or, for
      // 32-bit CMP4, a 32-bit-identity SXT4/ZXT4/ADDP4(_,r0) of CandReg).
      for (MachineInstr &Phi : LoopBB.phis()) {
        Register PInit, PLoop;
        if (!getLoopPhiOperands(Phi, &LoopBB, &PreheaderBB, PInit, PLoop))
          continue;
        bool MatchesBackedge = (PLoop == CandReg);
        if (!MatchesBackedge && DC.Is32Bit && PLoop.isVirtual()) {
          if (const MachineInstr *ExtMI = MRI.getUniqueVRegDef(PLoop)) {
            Register ExtSrc;
            if (ExtMI->getParent() == &LoopBB &&
                is32BitNoOpExt(*ExtMI, ExtSrc) && ExtSrc == CandReg)
              MatchesBackedge = true;
          }
        }
        if (MatchesBackedge &&
            matchConstStepInst(*StepMI, CandReg, Phi.getOperand(0).getReg(),
                               Step)) {
          PhiMI = &Phi;
          InitReg = PInit;
          LoopReg = PLoop;
          IsPostIncCmp = true;
          break;
        }
      }
    }

    if (!PhiMI || !StepMI || !isLoopInvariantReg(InitReg, LoopBB, MRI))
      return false;

    // Match comparison polarity + step direction to exact formula.
    // `ContinueOnTrue` here means `ContinueWhenCmpTrue`: loop continues iff
    // the raw comparison relation (`==`, `<`, `<u`) evaluates to true.
    Desc.StepShift = 0;
    int64_t EffectiveBoundImm = OtherIsImm ? OtherImm : 0;
    if (DC.Kind == IntCmpKind::Eq) {
      // Loop continues while `IV != Bound`, i.e., ContinueWhenCmpTrue == false.
      if (ContinueOnTrue)
        return false;
      if (Step == -1) {
        Desc.Formula = IsPostIncCmp
                           ? CountedLoopDesc::FormulaKind::EqStepNeg1
                           : CountedLoopDesc::FormulaKind::PreEqStepNeg1;
      } else if (Step == 1) {
        Desc.Formula = IsPostIncCmp
                           ? CountedLoopDesc::FormulaKind::EqStepPos1
                           : CountedLoopDesc::FormulaKind::PreEqStepPos1;
      } else if (Step > 1 && isPowerOf2_64(static_cast<uint64_t>(Step))) {
        unsigned Shift =
            static_cast<unsigned>(llvm::countr_zero(static_cast<uint64_t>(Step)));
        if (Shift > (DC.Is32Bit ? 30U : 62U))
          return false;
        uint64_t AlignMask = (1ULL << Shift) - 1ULL;
        bool BoundAligned =
            OtherIsImm ? ((static_cast<uint64_t>(OtherImm) & AlignMask) == 0)
                       : hasKnownLowZeroBits(OtherReg, Shift, MRI);
        bool ProvenAligned =
            BoundAligned && hasKnownLowZeroBits(InitReg, Shift, MRI);
        bool HasNoWrap64 = !DC.Is32Bit &&
                           (StepMI->getFlag(MachineInstr::NoUWrap) ||
                            StepMI->getFlag(MachineInstr::NoSWrap));
        if (!ProvenAligned && !HasNoWrap64)
          return false;
        Desc.StepShift = static_cast<uint8_t>(Shift);
        Desc.Formula = IsPostIncCmp
                           ? CountedLoopDesc::FormulaKind::EqStepPos1
                           : CountedLoopDesc::FormulaKind::PreEqStepPos1;
      } else if (Step < -1 && Step != std::numeric_limits<int64_t>::min() &&
                 isPowerOf2_64(static_cast<uint64_t>(-Step))) {
        unsigned Shift = static_cast<unsigned>(
            llvm::countr_zero(static_cast<uint64_t>(-Step)));
        if (Shift > (DC.Is32Bit ? 30U : 62U))
          return false;
        uint64_t AlignMask = (1ULL << Shift) - 1ULL;
        bool BoundAligned =
            OtherIsImm ? ((static_cast<uint64_t>(OtherImm) & AlignMask) == 0)
                       : hasKnownLowZeroBits(OtherReg, Shift, MRI);
        bool ProvenAligned =
            BoundAligned && hasKnownLowZeroBits(InitReg, Shift, MRI);
        bool HasNoWrap64 = !DC.Is32Bit &&
                           (StepMI->getFlag(MachineInstr::NoUWrap) ||
                            StepMI->getFlag(MachineInstr::NoSWrap));
        if (!ProvenAligned && !HasNoWrap64)
          return false;
        Desc.StepShift = static_cast<uint8_t>(Shift);
        Desc.Formula = IsPostIncCmp
                           ? CountedLoopDesc::FormulaKind::EqStepNeg1
                           : CountedLoopDesc::FormulaKind::PreEqStepNeg1;
      } else {
        return false;
      }
    } else {
      // DC.Kind is Lt or Ltu: Cmp tests `LHS < RHS`.
      //  - ContinueOnTrue && IVOnLHS && Step == +2^k (k=0 or 64-bit nowrap):
      //    continues while `IV < Bound`.
      //  - ContinueOnTrue && !IVOnLHS && Step == -2^k (k=0 or 64-bit signed nsw):
      //    continues while `Bound < IV`.
      //  - !ContinueOnTrue && !IVOnLHS && OtherIsImm && Step == +1:
      //    Format A8 `!(imm8 < IV)` <=> `IV <= imm8` <=> `IV < (imm8 + 1)`
      //    (for unsigned, exclude imm8 == -1 where imm8 + 1 wraps to 0).
      if (ContinueOnTrue) {
        if (IVOnLHS && Step == 1) {
          Desc.Formula = IsPostIncCmp
                             ? CountedLoopDesc::FormulaKind::LtStepPos1
                             : CountedLoopDesc::FormulaKind::PreLtStepPos1;
        } else if (!IVOnLHS && Step == -1) {
          Desc.Formula = IsPostIncCmp
                             ? CountedLoopDesc::FormulaKind::GtStepNeg1
                             : CountedLoopDesc::FormulaKind::PreGtStepNeg1;
        } else if (!DC.Is32Bit && IVOnLHS && Step > 1 &&
                   isPowerOf2_64(static_cast<uint64_t>(Step))) {
          unsigned Shift = static_cast<unsigned>(
              llvm::countr_zero(static_cast<uint64_t>(Step)));
          bool HasExactNoWrap =
              (DC.Kind == IntCmpKind::Ltu)
                  ? StepMI->getFlag(MachineInstr::NoUWrap)
                  : StepMI->getFlag(MachineInstr::NoSWrap);
          if (Shift > 12 || !HasExactNoWrap)
            return false;
          Desc.StepShift = static_cast<uint8_t>(Shift);
          Desc.Formula = IsPostIncCmp
                             ? CountedLoopDesc::FormulaKind::LtStepPos1
                             : CountedLoopDesc::FormulaKind::PreLtStepPos1;
        } else if (!DC.Is32Bit && !IVOnLHS && Step < -1 &&
                   Step != std::numeric_limits<int64_t>::min() &&
                   isPowerOf2_64(static_cast<uint64_t>(-Step)) &&
                   DC.Kind == IntCmpKind::Lt &&
                   StepMI->getFlag(MachineInstr::NoSWrap)) {
          unsigned Shift = static_cast<unsigned>(
              llvm::countr_zero(static_cast<uint64_t>(-Step)));
          if (Shift > 12)
            return false;
          Desc.StepShift = static_cast<uint8_t>(Shift);
          Desc.Formula = IsPostIncCmp
                             ? CountedLoopDesc::FormulaKind::GtStepNeg1
                             : CountedLoopDesc::FormulaKind::PreGtStepNeg1;
        } else {
          return false;
        }
      } else if (!IVOnLHS && OtherIsImm && Step == 1 && isInt<8>(OtherImm) &&
                 (DC.Kind == IntCmpKind::Lt || OtherImm != -1)) {
        EffectiveBoundImm = OtherImm + 1;
        Desc.Formula = IsPostIncCmp
                           ? CountedLoopDesc::FormulaKind::LtStepPos1
                           : CountedLoopDesc::FormulaKind::PreLtStepPos1;
      } else {
        return false;
      }
    }

    Desc.Is32Bit = DC.Is32Bit;
    Desc.CmpRegRegUncOpc = DC.RegRegUncOpc;
    Desc.InitReg = InitReg;
    Desc.BoundReg = OtherIsImm ? Register() : OtherReg;
    Desc.BoundImm = EffectiveBoundImm;
    Desc.IVPhi = PhiMI;
    Desc.IVStep = StepMI;
    Desc.LoopCmp = &CmpMI;
    Desc.KnownConstTripCount = computeKnownTripCount(Desc, MRI);
    return true;
  };

  if (!HasLHSImm && tryMatchIV(LHSReg, /*IVOnLHS=*/true, RHSReg,
                               /*OtherIsImm=*/false, 0))
    return Desc;
  if (tryMatchIV(RHSReg, /*IVOnLHS=*/false, LHSReg, HasLHSImm, LHSImm))
    return Desc;

  return {};
}

//===----------------------------------------------------------------------===//
// Function & Loop Safety Validation
//===----------------------------------------------------------------------===//

static bool isFunctionSafeForRotatingSWP(const MachineFunction &MF) {
  const Function &F = MF.getFunction();
  if (F.hasOptNone() || F.hasOptSize() || F.hasMinSize())
    return false;
  if (MF.hasEHFunclets() || MF.getFrameInfo().hasVarSizedObjects())
    return false;

  const auto *IA64MFI = MF.getInfo<IA64MachineFunctionInfo>();
  const bool AlreadyHasSWP = IA64MFI && IA64MFI->getHasRotatingSWP();

  // Reject functions with manual ar.lc / ar.ec / pr.rot / clrrrb / getreg /
  // setreg usage so rotating GR assignment never conflicts with hand-written
  // architectural register numbering. (Allow instructions emitted by earlier
  // SWP loops in the same function once AlreadyHasSWP is set.)
  for (const MachineBasicBlock &MBB : MF) {
    if (MBB.isEHPad())
      return false;
    for (const MachineInstr &MI : MBB) {
      unsigned Opc = MI.getOpcode();
      if (Opc == IA64::PSEUDO_GETREG || Opc == IA64::PSEUDO_SETREG)
        return false;
      if (!AlreadyHasSWP &&
          (Opc == IA64::MOV_TO_PR_ROT || Opc == IA64::CLRRRB ||
           Opc == IA64::CLRRRB_PR))
        return false;
      if (MI.isInlineAsm())
        return false;
      const bool IsCompilerHWLoopOp =
          IA64::isCountedBranch(MI.getDesc().TSFlags) ||
          Opc == IA64::PSEUDO_SET_LC || Opc == IA64::PSEUDO_SET_LC_IMM;
      if (!IsCompilerHWLoopOp &&
          (!AlreadyHasSWP ||
           (!IA64::isModSchedBranch(MI.getDesc().TSFlags) &&
            Opc != IA64::MOV_TO_AR_I && Opc != IA64::MOV_IMM_TO_AR_I &&
            Opc != IA64::MOV_FROM_AR_I))) {
        if (MI.readsRegister(IA64::AR65, /*TRI=*/nullptr) ||
            MI.definesRegister(IA64::AR65, /*TRI=*/nullptr) ||
            MI.readsRegister(IA64::AR66, /*TRI=*/nullptr) ||
            MI.definesRegister(IA64::AR66, /*TRI=*/nullptr))
          return false;
      }
    }
  }
  return true;
}

/// Check if a virtual register defined in LoopBB has any use outside LoopBB.
static bool isLiveOutOfLoop(Register Reg, const MachineBasicBlock &LoopBB,
                            const MachineRegisterInfo &MRI) {
  for (const MachineInstr &UseMI : MRI.use_nodbg_instructions(Reg)) {
    if (UseMI.getParent() != &LoopBB)
      return true;
  }
  return false;
}

/// Check if an instruction inside LoopBB can be safely placed inside a
/// stage-predicated br.ctop / br.wtop kernel (or hoisted to PreheaderBB).
static bool isBodyInstSafeForSWP(const MachineInstr &MI,
                                 const MachineBasicBlock &LoopBB,
                                 const MachineInstr *LoopCmpMI,
                                 const IA64InstrInfo &TII,
                                 const MachineRegisterInfo &MRI) {
  if (MI.isDebugInstr() || MI.isMetaInstruction() || MI.isPHI())
    return true;
  if (MI.isTerminator())
    return true;
  if (MI.isCall() || MI.isReturn() || MI.isBranch() || MI.isIndirectBranch() ||
      MI.isInlineAsm() || MI.isEHLabel() || MI.getDesc().isTrap() ||
      MI.hasUnmodeledSideEffects() || MI.hasOrderedMemoryRef())
    return false;

  // Allow pure, non-trapping, loop-invariant materialization pseudos that
  // expandModuloSchedule() hoists cleanly into PreheaderBB.
  if (isHoistableInvariantPseudo(MI)) {
    Register Dst = MI.getOperand(0).getReg();
    return MRI.getRegClass(Dst) == &IA64::GRRegClass;
  }

  // Allow predicated selects (PSEUDO_SELECT_GR / PSEUDO_SELECT_FR) whose
  // condition predicate is produced by a non-loop-closing .unc compare inside
  // LoopBB.
  unsigned Opc = MI.getOpcode();
  if (Opc == IA64::PSEUDO_SELECT_GR || Opc == IA64::PSEUDO_SELECT_FR) {
    bool IsFP = (Opc == IA64::PSEUDO_SELECT_FR);
    if (MI.getNumOperands() < 4)
      return false;
    const MachineOperand &DstMO = MI.getOperand(0);
    const MachineOperand &PredMO = MI.getOperand(1);
    const MachineOperand &TrueMO = MI.getOperand(2);
    const MachineOperand &FalseMO = MI.getOperand(3);
    if (!DstMO.isReg() || !DstMO.getReg().isVirtual() || DstMO.getSubReg() != 0)
      return false;
    const TargetRegisterClass *ExpRC =
        IsFP ? &IA64::FRRegClass : &IA64::GRRegClass;
    if (MRI.getRegClass(DstMO.getReg()) != ExpRC)
      return false;
    if (!PredMO.isReg() || !PredMO.getReg().isVirtual() || PredMO.isUndef() ||
        PredMO.getSubReg() != 0)
      return false;
    Register PredReg = PredMO.getReg();
    if (!IA64::PRRegClass.hasSubClassEq(MRI.getRegClass(PredReg)))
      return false;
    const MachineInstr *CmpDef = MRI.getUniqueVRegDef(PredReg);
    if (!CmpDef || CmpDef->getParent() != &LoopBB || CmpDef == LoopCmpMI ||
        !CmpDef->isCompare() || getUncCompareOpcode(CmpDef->getOpcode()) == 0)
      return false;
    if (CmpDef->getNumOperands() < 2 ||
        (CmpDef->getOperand(0).getReg() != PredReg &&
         CmpDef->getOperand(1).getReg() != PredReg))
      return false;
    auto isValidSelectVal = [&](const MachineOperand &MO) -> bool {
      if (!MO.isReg() || MO.isUndef() || MO.getSubReg() != 0)
        return false;
      Register R = MO.getReg();
      if (R.isPhysical()) {
        MCRegister Phys = R.asMCReg();
        return isConstantInvariantPhysReg(Phys) && ExpRC->contains(Phys);
      }
      return MRI.getRegClass(R) == ExpRC;
    };
    return isValidSelectVal(TrueMO) && isValidSelectVal(FalseMO);
  }

  // Reject subregister operands, non-invariant physical registers, and narrow
  // GR subclasses (e.g. GR0_3 on ADDL) that cannot hold rotating R32.. registers.
  for (unsigned OpIdx = 0, E = MI.getNumOperands(); OpIdx < E; ++OpIdx) {
    const MachineOperand &MO = MI.getOperand(OpIdx);
    if (MO.isRegMask())
      return false;
    if (!MO.isReg())
      continue;
    if (MO.getSubReg() != 0)
      return false;
    Register Reg = MO.getReg();
    if (!Reg.isValid())
      continue;
    if (Reg.isPhysical()) {
      MCRegister Phys = Reg.asMCReg();
      if (MO.isDef()) {
        // Only allow dead P0 definitions (second dest of compares).
        if (Phys != IA64::P0)
          return false;
      } else {
        if (!isConstantInvariantPhysReg(Phys))
          return false;
      }
    } else {
      const TargetRegisterClass *RC = MRI.getRegClass(Reg);
      if (RC != &IA64::GRRegClass && RC != &IA64::FRRegClass &&
          !(IA64::PRRegClass.hasSubClassEq(RC) && MI.isCompare()))
        return false;
      const TargetRegisterClass *OpRC = TII.getRegClass(MI.getDesc(), OpIdx);
      if (OpRC && OpRC != &IA64::GRRegClass && OpRC != &IA64::FRRegClass &&
          !(IA64::PRRegClass.hasSubClassEq(OpRC) && MI.isCompare()))
        return false;
    }
  }

  // Handle TargetOpcode::COPY (expandable to predicated ADDS / FMERGE_S).
  if (MI.isCopy()) {
    if (MI.getOperand(1).isUndef())
      return false;
    Register Dst = MI.getOperand(0).getReg();
    Register Src = MI.getOperand(1).getReg();
    if (!Dst.isVirtual())
      return false;
    const TargetRegisterClass *RC = MRI.getRegClass(Dst);
    if (RC != &IA64::GRRegClass && RC != &IA64::FRRegClass)
      return false;
    if (Src.isPhysical() && !isConstantInvariantPhysReg(Src.asMCReg()))
      return false;
    return true;
  }

  // Reject other pseudos (they lack a hardware qualifying predicate operand).
  if (MI.isPseudo())
    return false;

  uint64_t TS = MI.getDesc().TSFlags;
  // Reject control/data speculation, ALAT non-store ops, checks, ldfp pairs,
  // and special slot/group-constrained instructions. Allow non-trapping
  // `nofpexcept` FMA/FMS/FNMA on status field s1 (used by integer ctlz).
  bool AllowS1FMA =
      (Opc == IA64::FMA_S1 || Opc == IA64::FMS_S1 || Opc == IA64::FNMA_S1) &&
      MI.getFlag(MachineInstr::NoFPExcept);
  if (IA64::getSpecKind(TS) != IA64::Spec_None ||
      IA64::getCheckKind(TS) != IA64::Check_None || IA64::isCheckLoad(TS) ||
      IA64::isLdfp(TS) || IA64::isModSchedBranch(TS) ||
      IA64::isCountedBranch(TS) || IA64::isPlaceFirst(TS) ||
      IA64::isPlaceLast(TS) || IA64::isPlaceSlot2(TS) ||
      (IA64::getPlacementFlags(TS) &
       (IA64::PlaceStopBefore | IA64::PlaceStopAfter)) != 0 ||
      (IA64::getFPSRStatusField(TS) == IA64::FPSR_S1 && !AllowS1FMA))
    return false;
  IA64::ALATKind AK = IA64::getALATKind(TS);
  if (AK != IA64::ALAT_None && AK != IA64::ALAT_Store)
    return false;

  // Must carry an explicit qualifying predicate currently set to P0.
  if (!IA64::isPredicated(TS) || TII.isPredicated(MI))
    return false;
  int PIdx = MI.findFirstPredOperandIdx();
  if (PIdx == -1 || !MI.getOperand(PIdx).isReg() ||
      MI.getOperand(PIdx).getReg() != IA64::P0)
    return false;

  // Allow the loop-closing compare itself, plus non-loop-closing compares
  // convertible to `.unc` whose virtual predicate defs are strictly consumed
  // by in-loop PSEUDO_SELECT_GR / PSEUDO_SELECT_FR instructions.
  if (MI.isCompare()) {
    if (&MI == LoopCmpMI)
      return true;
    if (getUncCompareOpcode(Opc) == 0 || MI.getNumOperands() < 2)
      return false;
    for (unsigned DIdx = 0; DIdx < 2; ++DIdx) {
      const MachineOperand &DMO = MI.getOperand(DIdx);
      if (!DMO.isReg() || !DMO.isDef())
        return false;
      Register PR = DMO.getReg();
      if (PR == IA64::P0)
        continue;
      if (!PR.isVirtual() || !IA64::PRRegClass.hasSubClassEq(MRI.getRegClass(PR)))
        return false;
      if (isLiveOutOfLoop(PR, LoopBB, MRI))
        return false;
      for (const MachineInstr &U : MRI.use_nodbg_instructions(PR)) {
        if (U.getParent() != &LoopBB)
          return false;
        unsigned UOpc = U.getOpcode();
        if (UOpc != IA64::PSEUDO_SELECT_GR && UOpc != IA64::PSEUDO_SELECT_FR)
          return false;
        if (U.getOperand(1).getReg() != PR)
          return false;
      }
    }
    return true;
  }
  if (!AllowS1FMA && !TII.isPredicable(MI))
    return false;

  return true;
}

//===----------------------------------------------------------------------===//
// Rotating Register Allocation Plan
//===----------------------------------------------------------------------===//

enum class ValueKind : uint8_t {
  /// Eliminated dead loop-control instruction (counted loop compare / dead IV).
  Eliminated,
  /// Pure loop-invariant pseudo hoisted into PreheaderBB before kernel entry.
  HoistedInvariant,
  /// Same-stage temporary: remains a normal non-rotating SSA virtual register.
  SameStageTemp,
  /// Tied-operand post-increment base PHI: remains a static SSA PHI.
  StaticTiedPhi,
  /// Non-PHI value carried across stages and/or live-out: rotating reg slice.
  RotatingTemp,
  /// Loop-carried PHI (and its backedge def): rotating reg slice.
  RotatingPhi,
};

struct CmpPredSlice {
  int DefStage = 0;
  MCRegister BaseTrue;  // P0 if Op0 is unused and not needed for rotating select
  MCRegister BaseFalse; // P0 if Op1 is unused and not needed for rotating select
  unsigned Span = 0;
};

struct RotatingSlice {
  ValueKind Kind = ValueKind::SameStageTemp;
  bool IsFP = false;
  int DefStage = 0;
  /// Base physical rotating register (R32 + k or F32 + k).
  MCRegister BaseReg;
  /// For RotatingPhi: Offset = (DefStage == 0) ? 1 : 0.
  ///   InitReg    = BaseReg + Offset
  ///   WriteReg   = BaseReg + DefStage + Offset - 1
  ///   PhiUse(s)  = BaseReg + s + Offset
  ///   NextUse(s) = BaseReg + s + Offset - 1
  ///   NextOut    = BaseReg + NumStages + Offset - 1
  ///   PhiOut     = BaseReg + NumStages + Offset
  /// For RotatingTemp:
  ///   WriteReg   = BaseReg
  ///   Use(s)     = BaseReg + (s - DefStage)
  ///   LiveOut    = BaseReg + (NumStages - DefStage)
  int PhiOffset = 0;
  unsigned Span = 0;
  Register PhiReg;     // For RotatingPhi / StaticTiedPhi
  Register InitReg;    // For RotatingPhi / StaticTiedPhi
  Register NextReg;    // For RotatingPhi / StaticTiedPhi / RotatingTemp
  bool PhiLiveOut = false;
  bool NextLiveOut = false;
};

struct RotatingPlan {
  bool Valid = false;
  int NumStages = 0;
  unsigned II = 0;
  unsigned NeedRotGR = 0;
  unsigned SorGRs = 0;
  unsigned NeedRotFR = 0;
  unsigned NextRotPR = 0;
  SmallPtrSet<const MachineInstr *, 4> DeadControlInsts;
  SmallPtrSet<const MachineInstr *, 8> HoistedInsts;
  SmallPtrSet<const MachineInstr *, 8> SplitPostIncInsts;
  DenseMap<const MachineInstr *, CmpPredSlice> CmpPredSlices;
  DenseMap<Register, RotatingSlice> RegToSlice;
  SmallVector<RotatingSlice, 16> AllSlices;
};

/// Compute peak simultaneous live virtual GR pressure outside LoopBB using
/// exact iterative BitVector liveness on SSA virtual GRs. Guards rotating GR
/// reservation (`sor`) against causing spills in surrounding code without
/// falsely rejecting large functions with low simultaneous register pressure.
static unsigned estimateNonLoopLiveGRs(const MachineFunction &MF,
                                       const MachineBasicBlock &LoopBB) {
  const MachineRegisterInfo &MRI = MF.getRegInfo();
  DenseMap<Register, unsigned> GRToIdx;
  auto getGRIdx = [&](Register R) -> int {
    if (!R.isVirtual() || !IA64::GRRegClass.hasSubClassEq(MRI.getRegClass(R)))
      return -1;
    auto [It, Inserted] = GRToIdx.try_emplace(R, static_cast<unsigned>(GRToIdx.size()));
    return static_cast<int>(It->second);
  };

  for (const MachineBasicBlock &MBB : MF) {
    for (const MachineInstr &MI : MBB) {
      if (MI.isDebugInstr())
        continue;
      for (const MachineOperand &MO : MI.operands())
        if (MO.isReg())
          getGRIdx(MO.getReg());
    }
  }
  unsigned NumGRs = static_cast<unsigned>(GRToIdx.size());
  if (NumGRs <= 32)
    return NumGRs;

  unsigned MaxBBNum = MF.getNumBlockIDs();
  std::vector<BitVector> Use(MaxBBNum, BitVector(NumGRs));
  std::vector<BitVector> Def(MaxBBNum, BitVector(NumGRs));
  std::vector<BitVector> PhiOut(MaxBBNum, BitVector(NumGRs));
  std::vector<BitVector> LiveIn(MaxBBNum, BitVector(NumGRs));
  std::vector<BitVector> LiveOut(MaxBBNum, BitVector(NumGRs));

  for (const MachineBasicBlock &MBB : MF) {
    unsigned B = static_cast<unsigned>(MBB.getNumber());
    for (const MachineInstr &MI : MBB) {
      if (MI.isDebugInstr())
        continue;
      if (MI.isPHI()) {
        int DefIdx = getGRIdx(MI.getOperand(0).getReg());
        if (DefIdx >= 0)
          Def[B].set(DefIdx);
        for (unsigned I = 1, E = MI.getNumOperands(); I < E; I += 2) {
          if (!MI.getOperand(I).isReg() || !MI.getOperand(I + 1).isMBB())
            continue;
          int UseIdx = getGRIdx(MI.getOperand(I).getReg());
          if (UseIdx >= 0) {
            unsigned PredB =
                static_cast<unsigned>(MI.getOperand(I + 1).getMBB()->getNumber());
            PhiOut[PredB].set(UseIdx);
          }
        }
        continue;
      }
      for (const MachineOperand &MO : MI.operands()) {
        if (!MO.isReg() || !MO.isUse() || MO.isUndef())
          continue;
        int Idx = getGRIdx(MO.getReg());
        if (Idx >= 0 && !Def[B].test(Idx))
          Use[B].set(Idx);
      }
      for (const MachineOperand &MO : MI.operands()) {
        if (!MO.isReg() || !MO.isDef())
          continue;
        int Idx = getGRIdx(MO.getReg());
        if (Idx >= 0)
          Def[B].set(Idx);
      }
    }
  }

  BitVector NewOut(NumGRs), NewIn(NumGRs);
  bool Changed = true;
  for (unsigned Iter = 0; Changed && Iter < 16; ++Iter) {
    Changed = false;
    for (auto It = MF.rbegin(), End = MF.rend(); It != End; ++It) {
      const MachineBasicBlock &MBB = *It;
      unsigned B = static_cast<unsigned>(MBB.getNumber());
      NewOut = PhiOut[B];
      for (const MachineBasicBlock *Succ : MBB.successors())
        NewOut |= LiveIn[static_cast<unsigned>(Succ->getNumber())];
      if (NewOut != LiveOut[B]) {
        LiveOut[B] = NewOut;
        Changed = true;
      }
      NewIn = LiveOut[B];
      NewIn.reset(Def[B]);
      NewIn |= Use[B];
      if (NewIn != LiveIn[B]) {
        LiveIn[B] = NewIn;
        Changed = true;
      }
    }
  }

  unsigned Peak = LiveIn[static_cast<unsigned>(LoopBB.getNumber())].count();
  BitVector Cur(NumGRs);
  for (const MachineBasicBlock &MBB : MF) {
    if (&MBB == &LoopBB)
      continue;
    unsigned B = static_cast<unsigned>(MBB.getNumber());
    Cur = LiveOut[B];
    Peak = std::max(Peak, static_cast<unsigned>(Cur.count()));
    for (auto It = MBB.rbegin(), End = MBB.rend(); It != End; ++It) {
      const MachineInstr &MI = *It;
      if (MI.isDebugInstr() || MI.isPHI())
        continue;
      for (const MachineOperand &MO : MI.operands()) {
        if (!MO.isReg() || !MO.isDef())
          continue;
        int Idx = getGRIdx(MO.getReg());
        if (Idx >= 0)
          Cur.reset(Idx);
      }
      for (const MachineOperand &MO : MI.operands()) {
        if (!MO.isReg() || !MO.isUse() || MO.isUndef())
          continue;
        int Idx = getGRIdx(MO.getReg());
        if (Idx >= 0)
          Cur.set(Idx);
      }
      Peak = std::max(Peak, static_cast<unsigned>(Cur.count()));
    }
  }
  return Peak;
}

//===----------------------------------------------------------------------===//
// IA64PipelinerLoopInfo — Pluggable Target Hook for Generic MachinePipeliner
//===----------------------------------------------------------------------===//

class IA64PipelinerLoopInfo final : public TargetInstrInfo::PipelinerLoopInfo {
  MachineBasicBlock &LoopBB;
  MachineBasicBlock &PreheaderBB;
  MachineBasicBlock &ExitBB;
  const IA64InstrInfo &TII;
  MachineInstr *LoopCmpMI = nullptr;
  Register CondPredReg;
  bool ContinueOnTrue = true;
  bool IsWhile = false;
  CountedLoopDesc Counted;
  SmallPtrSet<const MachineInstr *, 4> DeadControlInsts;
  RotatingPlan CachedPlan;

  /// Compute which counted-loop IV instructions become completely dead once
  /// loop control is transferred to `ar.lc` + `br.ctop`.
  void computeDeadControlInsts(const MachineRegisterInfo &MRI) {
    DeadControlInsts.clear();
    if (IsWhile || !Counted.isValid() ||
        Counted.Formula == CountedLoopDesc::FormulaKind::PreloadedLC)
      return;
    DeadControlInsts.insert(Counted.LoopCmp);

    // Check if the IV step and IV PHI are ONLY used for loop counting.
    // Restrict strictly to pure side-effect-free arithmetic steps (ADDS/ADDL)
    // so post-increment stores (ST*_IMM) or loads/fetches are NEVER deleted!
    if (Counted.IVStep && Counted.IVPhi &&
        (Counted.IVStep->getOpcode() == IA64::ADDS ||
         Counted.IVStep->getOpcode() == IA64::ADDL) &&
        Counted.IVStep->getNumDefs() == 1) {
      Register StepReg = Counted.IVStep->getOperand(0).getReg();
      Register PhiReg = Counted.IVPhi->getOperand(0).getReg();
      auto onlyUsedBy = [&](Register R,
                            ArrayRef<const MachineInstr *> Allowed) -> bool {
        for (const MachineInstr &U : MRI.use_nodbg_instructions(R)) {
          if (!llvm::is_contained(Allowed, &U))
            return false;
        }
        return true;
      };
      if (onlyUsedBy(StepReg, {Counted.LoopCmp, Counted.IVPhi}) &&
          onlyUsedBy(PhiReg, {Counted.LoopCmp, Counted.IVStep})) {
        DeadControlInsts.insert(Counted.IVStep);
        DeadControlInsts.insert(Counted.IVPhi);
      }
    }
  }

  /// Build the exact rotating-register assignment plan for a candidate schedule
  /// (invoked by both shouldUseSchedule and expandModuloSchedule).
  RotatingPlan
  buildPlan(int NumStages, unsigned II,
            function_ref<int(const MachineInstr *)> GetStage,
            function_ref<int(const MachineInstr *)> GetModCycle) const {
    RotatingPlan Plan;
    Plan.NumStages = NumStages;
    Plan.II = II;
    Plan.DeadControlInsts = DeadControlInsts;

    const MachineFunction &MF = *LoopBB.getParent();
    const MachineRegisterInfo &MRI = MF.getRegInfo();

    // Stage predicates occupy p16..p(15+S) for br.ctop or p17..p(16+S) for
    // br.wtop. Cap stages <= 16 to keep rotating pressure and drain compact.
    if (NumStages < 2 || NumStages > 16)
      return Plan;

    if (IsWhile) {
      if (!LoopCmpMI || GetStage(LoopCmpMI) != 0)
        return Plan;
    }

    // Collect loop-carried PHIs and map LoopVal -> PhiMI.
    DenseMap<Register, MachineInstr *> LoopValToPhi;
    SmallVector<MachineInstr *, 8> LivePhis;
    for (MachineInstr &Phi : LoopBB.phis()) {
      if (DeadControlInsts.contains(&Phi))
        continue;
      Register PhiReg = Phi.getOperand(0).getReg();
      if (IA64::PRRegClass.hasSubClassEq(MRI.getRegClass(PhiReg)))
        return Plan; // Reject predicate PHIs.
      Register InitReg, LoopReg;
      if (!getLoopPhiOperands(Phi, &LoopBB, &PreheaderBB, InitReg, LoopReg))
        return Plan;
      if (!isLoopInvariantReg(InitReg, LoopBB, MRI) || !LoopReg.isVirtual())
        return Plan;
      MachineInstr *DefMI = MRI.getUniqueVRegDef(LoopReg);
      if (!DefMI || DefMI->getParent() != &LoopBB || DefMI->isPHI() ||
          isHoistableInvariantPseudo(*DefMI))
        return Plan; // Reject PHI-to-PHI delay lines and invariant PHIs.
      if (LoopValToPhi.count(LoopReg))
        return Plan; // Two PHIs sharing one loop def.
      LoopValToPhi[LoopReg] = &Phi;
      LivePhis.push_back(&Phi);
    }

    const auto *TRI = static_cast<const IA64RegisterInfo *>(
        MF.getSubtarget().getRegisterInfo());
    BitVector ExtReserved = TRI->getExternalFixedReservedRegs(MF);
    unsigned NextGR = 0;
    unsigned NextFR = 0;

    auto allocRotSlice = [&](bool IsFP, unsigned Span) -> MCRegister {
      if (IsFP) {
        if (NextFR + Span > 96)
          return MCRegister();
        MCRegister Base = IA64::F32 + NextFR;
        for (unsigned K = 0; K < Span; ++K) {
          if (ExtReserved.test(Base + K))
            return MCRegister();
        }
        NextFR += Span;
        return Base;
      }
      if (NextGR + Span > 96)
        return MCRegister();
      MCRegister Base = IA64::R32 + NextGR;
      for (unsigned K = 0; K < Span; ++K) {
        if (ExtReserved.test(Base + K))
          return MCRegister();
      }
      NextGR += Span;
      return Base;
    };

    // 1. Classify every live loop-carried PHI.
    for (MachineInstr *Phi : LivePhis) {
      Register PhiReg = Phi->getOperand(0).getReg();
      Register InitReg, NextReg;
      getLoopPhiOperands(*Phi, &LoopBB, &PreheaderBB, InitReg, NextReg);
      MachineInstr *NextMI = MRI.getUniqueVRegDef(NextReg);
      int DefStage = GetStage(NextMI);
      if (DefStage < 0)
        return Plan;

      bool PhiOut = isLiveOutOfLoop(PhiReg, LoopBB, MRI);
      bool NextOut = isLiveOutOfLoop(NextReg, LoopBB, MRI);
      bool IsFP = IA64::FRRegClass.hasSubClassEq(MRI.getRegClass(PhiReg));

      // Check if NextMI has a tied use operand referencing PhiReg (e.g.
      // post-increment LD*_INC / ST*_INC where `$r3 = $r3_wb`).
      bool IsTiedDef = false;
      for (unsigned I = 0, E = NextMI->getNumOperands(); I < E; ++I) {
        const MachineOperand &MO = NextMI->getOperand(I);
        if (MO.isReg() && MO.isDef() && MO.getReg() == NextReg) {
          unsigned TiedUse = 0;
          if (NextMI->isRegTiedToUseOperand(I, &TiedUse)) {
            if (!NextMI->getOperand(TiedUse).isReg() ||
                NextMI->getOperand(TiedUse).getReg() != PhiReg)
              return Plan; // Tied to some other register.
            IsTiedDef = true;
          }
        }
      }

      if (IsTiedDef) {
        // Category 2: Static tied-def SSA PHI (zero rotating GRs!).
        // Sound iff PhiReg is NOT live-out, every loop use of PhiReg is in
        // DefStage at or before NextMI, and every non-PHI loop use of NextReg
        // is in DefStage after NextMI.
        bool CanUseStaticTied = !PhiOut;
        int NextCyc = GetModCycle(NextMI);
        if (CanUseStaticTied) {
          for (const MachineInstr &U : MRI.use_nodbg_instructions(PhiReg)) {
            if (DeadControlInsts.contains(&U))
              continue;
            if (U.getParent() != &LoopBB) {
              CanUseStaticTied = false;
              break;
            }
            if (&U == NextMI)
              continue;
            if (GetStage(&U) != DefStage || GetModCycle(&U) >= NextCyc) {
              CanUseStaticTied = false;
              break;
            }
          }
        }
        if (CanUseStaticTied) {
          for (const MachineInstr &U : MRI.use_nodbg_instructions(NextReg)) {
            if (&U == Phi || DeadControlInsts.contains(&U))
              continue;
            if (U.getParent() != &LoopBB)
              continue; // Live-out of NextReg is valid!
            if (GetStage(&U) != DefStage || GetModCycle(&U) <= NextCyc) {
              CanUseStaticTied = false;
              break;
            }
          }
        }
        if (CanUseStaticTied) {
          RotatingSlice S;
          S.Kind = ValueKind::StaticTiedPhi;
          S.IsFP = IsFP;
          S.DefStage = DefStage;
          S.PhiReg = PhiReg;
          S.InitReg = InitReg;
          S.NextReg = NextReg;
          S.PhiLiveOut = false;
          S.NextLiveOut = NextOut;
          Plan.RegToSlice[PhiReg] = S;
          Plan.RegToSlice[NextReg] = S;
          Plan.AllSlices.push_back(S);
          continue;
        }
        // Fallback: untie immediate post-increment load/store into plain
        // load/store + ADDS so this PHI can use a general RotatingPhi slice.
        bool IsPostLoad = false;
        if (getNonPostIncOpcode(NextMI->getOpcode(), IsPostLoad) == 0)
          return Plan;
        Plan.SplitPostIncInsts.insert(NextMI);
      }

      // Category 3b: General loop-carried PHI via rotating register slice.
      int Offset = (DefStage == 0) ? 1 : 0;
      int WriteOff = DefStage + Offset - 1;
      int InitOff = Offset;
      int MaxOff = std::max(WriteOff, InitOff);

      for (const MachineInstr &U : MRI.use_nodbg_instructions(PhiReg)) {
        if (DeadControlInsts.contains(&U) || U.getParent() != &LoopBB)
          continue;
        int UseStage = GetStage(&U);
        if (UseStage < 0)
          return Plan;
        // Verify ordering when DefStage == UseStage + 1 (0 rotations between
        // write of Next and read of Phi in the same kernel iteration).
        if (DefStage > UseStage + 1)
          return Plan;
        if (DefStage == UseStage + 1 &&
            GetModCycle(NextMI) >= GetModCycle(&U))
          return Plan;
        MaxOff = std::max(MaxOff, UseStage + Offset);
      }

      for (const MachineInstr &U : MRI.use_nodbg_instructions(NextReg)) {
        if (&U == Phi || DeadControlInsts.contains(&U) ||
            U.getParent() != &LoopBB)
          continue;
        int UseStage = GetStage(&U);
        if (UseStage < DefStage)
          return Plan;
        MaxOff = std::max(MaxOff, UseStage + Offset - 1);
      }

      if (NextOut)
        MaxOff = std::max(MaxOff, NumStages + Offset - 1);
      if (PhiOut)
        MaxOff = std::max(MaxOff, NumStages + Offset);

      unsigned Span = static_cast<unsigned>(MaxOff + 1);
      MCRegister Base = allocRotSlice(IsFP, Span);
      if (!Base.isValid())
        return Plan;

      RotatingSlice S;
      S.Kind = ValueKind::RotatingPhi;
      S.IsFP = IsFP;
      S.DefStage = DefStage;
      S.BaseReg = Base;
      S.PhiOffset = Offset;
      S.Span = Span;
      S.PhiReg = PhiReg;
      S.InitReg = InitReg;
      S.NextReg = NextReg;
      S.PhiLiveOut = PhiOut;
      S.NextLiveOut = NextOut;
      Plan.RegToSlice[PhiReg] = S;
      Plan.RegToSlice[NextReg] = S;
      Plan.AllSlices.push_back(S);
    }

    // 2. Classify every non-PHI virtual register defined in LoopBB.
    for (const MachineInstr &MI : LoopBB) {
      if (MI.isPHI() || MI.isDebugInstr() || MI.isMetaInstruction() ||
          MI.isTerminator() || DeadControlInsts.contains(&MI))
        continue;
      if (IsWhile && &MI == LoopCmpMI)
        continue; // LoopCmpMI writes hardware p16 directly.
      if (MI.isCompare())
        continue; // Non-loop-closing compares are assigned rotating PRs in #3.

      if (isHoistableInvariantPseudo(MI)) {
        Plan.HoistedInsts.insert(&MI);
        Register DefReg = MI.getOperand(0).getReg();
        RotatingSlice S;
        S.Kind = ValueKind::HoistedInvariant;
        S.NextReg = DefReg;
        Plan.RegToSlice[DefReg] = S;
        continue;
      }

      int DefStage = GetStage(&MI);
      if (DefStage < 0)
        return Plan;

      for (unsigned OpIdx = 0, E = MI.getNumOperands(); OpIdx < E; ++OpIdx) {
        const MachineOperand &MO = MI.getOperand(OpIdx);
        if (!MO.isReg() || !MO.isDef() || !MO.getReg().isVirtual())
          continue;
        Register DefReg = MO.getReg();
        if (Plan.RegToSlice.count(DefReg))
          continue; // Already classified as PHI loop value.

        // Tied defs outside Category 2 cannot use rotating registers directly;
        // untie immediate post-increment loads/stores into plain LD/ST + ADDS.
        unsigned TiedUse = 0;
        if (MI.isRegTiedToUseOperand(OpIdx, &TiedUse)) {
          bool IsPostLoad = false;
          if (getNonPostIncOpcode(MI.getOpcode(), IsPostLoad) == 0)
            return Plan;
          Plan.SplitPostIncInsts.insert(&MI);
        }

        bool LiveOut = isLiveOutOfLoop(DefReg, LoopBB, MRI);
        int MaxUseStage = DefStage;
        bool CrossStage = false;
        for (const MachineInstr &U : MRI.use_nodbg_instructions(DefReg)) {
          if (DeadControlInsts.contains(&U) || U.getParent() != &LoopBB)
            continue;
          int UseStage = GetStage(&U);
          if (UseStage < DefStage)
            return Plan;
          if (UseStage > DefStage)
            CrossStage = true;
          MaxUseStage = std::max(MaxUseStage, UseStage);
        }

        if (!CrossStage && !LiveOut) {
          RotatingSlice S;
          S.Kind = ValueKind::SameStageTemp;
          S.IsFP = IA64::FRRegClass.hasSubClassEq(MRI.getRegClass(DefReg));
          S.DefStage = DefStage;
          S.NextReg = DefReg;
          Plan.RegToSlice[DefReg] = S;
          continue;
        }

        bool IsFP = IA64::FRRegClass.hasSubClassEq(MRI.getRegClass(DefReg));
        int LastStage = LiveOut ? std::max(MaxUseStage, NumStages) : MaxUseStage;
        unsigned Span = static_cast<unsigned>(LastStage - DefStage + 1);
        MCRegister Base = allocRotSlice(IsFP, Span);
        if (!Base.isValid())
          return Plan;

        RotatingSlice S;
        S.Kind = ValueKind::RotatingTemp;
        S.IsFP = IsFP;
        S.DefStage = DefStage;
        S.BaseReg = Base;
        S.Span = Span;
        S.NextReg = DefReg;
        S.NextLiveOut = LiveOut;
        Plan.RegToSlice[DefReg] = S;
        Plan.AllSlices.push_back(S);
      }
    }

    // 3. Allocate rotating predicate slices in p(StagePredBase+NumStages)..p62
    //    for non-loop-closing compares consumed by PSEUDO_SELECT_GR/FR.
    //    Never allocate p63 because br.ctop/br.wtop unconditionally writes p63
    //    (Intel SDM Vol. 3).
    unsigned NextPR =
        (IsWhile ? IA64::P17 : IA64::P16) + static_cast<unsigned>(NumStages);
    for (const MachineInstr &MI : LoopBB) {
      if (!MI.isCompare() || &MI == LoopCmpMI || DeadControlInsts.contains(&MI))
        continue;
      int DefStage = GetStage(&MI);
      if (DefStage < 0)
        return Plan;
      int MaxUseStage = DefStage;
      bool Op0Used = false;
      bool Op1Used = false;
      bool NeedBothPreds = false;
      for (unsigned DIdx = 0; DIdx < 2; ++DIdx) {
        Register PR = MI.getOperand(DIdx).getReg();
        if (!PR.isVirtual())
          continue;
        for (const MachineInstr &U : MRI.use_nodbg_instructions(PR)) {
          if (DeadControlInsts.contains(&U) || U.getParent() != &LoopBB)
            continue;
          int UseStage = GetStage(&U);
          if (UseStage < DefStage)
            return Plan;
          MaxUseStage = std::max(MaxUseStage, UseStage);
          if (DIdx == 0)
            Op0Used = true;
          else
            Op1Used = true;
          Register SelDst = U.getOperand(0).getReg();
          auto It = Plan.RegToSlice.find(SelDst);
          if (It != Plan.RegToSlice.end() &&
              (It->second.Kind == ValueKind::RotatingTemp ||
               It->second.Kind == ValueKind::RotatingPhi))
            NeedBothPreds = true;
        }
      }
      unsigned Span = static_cast<unsigned>(MaxUseStage - DefStage + 1);
      bool NeedTrue = Op0Used || NeedBothPreds;
      bool NeedFalse = Op1Used || NeedBothPreds;
      MCRegister BaseTrue = IA64::P0;
      MCRegister BaseFalse = IA64::P0;
      if (NeedTrue) {
        if (NextPR + Span > IA64::P63)
          return Plan;
        BaseTrue = NextPR;
        NextPR += Span;
      }
      if (NeedFalse) {
        if (NextPR + Span > IA64::P63)
          return Plan;
        BaseFalse = NextPR;
        NextPR += Span;
      }
      Plan.CmpPredSlices[&MI] = {DefStage, BaseTrue, BaseFalse, Span};
    }

    Plan.NeedRotGR = NextGR;
    Plan.SorGRs = (NextGR == 0) ? 0U : static_cast<unsigned>(alignTo(NextGR, 8));
    Plan.NeedRotFR = NextFR;
    Plan.NextRotPR = NextPR;

    // br.ctop/br.wtop unconditionally rotates p16..p63 and r32..r(32+sor-1);
    // reject if any register in those rotating windows is externally reserved.
    for (unsigned P = IA64::P16; P <= IA64::P63; ++P) {
      if (ExtReserved.test(P))
        return Plan;
    }
    for (unsigned K = 0; K < Plan.SorGRs; ++K) {
      if (ExtReserved.test(IA64::R32 + K))
        return Plan;
    }

    // Enforce rotating GR cap vs non-loop register pressure (Section 6.4).
    const auto *IA64MFI = MF.getInfo<IA64MachineFunctionInfo>();
    unsigned ExistingRot = IA64MFI ? IA64MFI->getRotatingGRs() : 0U;
    unsigned EffectiveSor = std::max(ExistingRot, Plan.SorGRs);
    unsigned NonLoopGRs = estimateNonLoopLiveGRs(MF, LoopBB);
    bool HasCalls = llvm::any_of(MF, [](const MachineBasicBlock &B) {
      return llvm::any_of(B, [](const MachineInstr &I) { return I.isCall(); });
    });
    unsigned MaxAllowedSor =
        IA64MaxRotGRs.getNumOccurrences() > 0
            ? IA64MaxRotGRs.getValue()
            : ((!HasCalls && NonLoopGRs <= 40) ? 40U
                                               : IA64MaxRotGRs.getValue());
    if (EffectiveSor > MaxAllowedSor)
      return Plan;
    if (EffectiveSor > 0 && EffectiveSor + NonLoopGRs > 80)
      return Plan;

    Plan.Valid = true;
    return Plan;
  }

  /// Compute unpipelined critical-path cycle length of the loop body (excluding
  /// dead counted-loop control instructions) to gate profitability.
  unsigned computeUnpipelinedCycles(SwingSchedulerDAG &SSD) const {
    DenseMap<const SUnit *, unsigned> Depth;
    unsigned MaxCrit = 0;
    unsigned LiveInsts = 0;
    for (const SUnit &SU : SSD.SUnits) {
      const MachineInstr *MI = SU.getInstr();
      if (!MI || MI->isPHI() || DeadControlInsts.contains(MI) ||
          isHoistableInvariantPseudo(*MI))
        continue;
      ++LiveInsts;
      unsigned D = 0;
      for (const SDep &P : SU.Preds) {
        if (P.isArtificial() || P.isCtrl())
          continue;
        if (P.getKind() == SDep::Anti || P.getKind() == SDep::Output)
          continue;
        const SUnit *PredSU = P.getSUnit();
        if (!PredSU || PredSU->isBoundaryNode())
          continue;
        const MachineInstr *PMI = PredSU->getInstr();
        if (!PMI || PMI->isPHI() || DeadControlInsts.contains(PMI) ||
            isHoistableInvariantPseudo(*PMI))
          continue;
        D = std::max(D, Depth.lookup(PredSU) + std::max(1U, P.getLatency()));
      }
      Depth[&SU] = D;
      MaxCrit = std::max(MaxCrit, D + 1);
    }
    unsigned ResFloor = (LiveInsts + 5) / 6;
    return std::max(MaxCrit, ResFloor);
  }

  /// Emit a loop-invariant integer constant into a fresh virtual GR in MBB.
  Register emitConstGR(MachineBasicBlock &MBB,
                       MachineBasicBlock::iterator Pos, const DebugLoc &DL,
                       int64_t Val, MachineRegisterInfo &MRI,
                       SmallVectorImpl<MachineInstr *> &NewInsts) const {
    if (Val == 0)
      return IA64::R0;
    Register Reg = MRI.createVirtualRegister(&IA64::GRRegClass);
    MachineInstr *MI = nullptr;
    if (isInt<14>(Val)) {
      MI = BuildMI(MBB, Pos, DL, TII.get(IA64::ADDS), Reg)
               .addImm(Val)
               .addReg(IA64::R0)
               .addReg(IA64::P0);
    } else if (isInt<22>(Val)) {
      MI = BuildMI(MBB, Pos, DL, TII.get(IA64::ADDL), Reg)
               .addImm(Val)
               .addReg(IA64::R0)
               .addReg(IA64::P0);
    } else {
      MI = BuildMI(MBB, Pos, DL, TII.get(IA64::MOVL), Reg)
               .addImm(Val)
               .addReg(IA64::P0);
    }
    NewInsts.push_back(MI);
    return Reg;
  }

  /// Materialize `ar.lc = TripCount - 1` into a GR (or direct imm8) in
  /// PreheaderBB right before Pos.
  void emitLoopCountSetup(MachineBasicBlock &MBB,
                          MachineBasicBlock::iterator Pos, const DebugLoc &DL,
                          MachineRegisterInfo &MRI,
                          SmallVectorImpl<MachineInstr *> &NewInsts) const {
    // HardwareLoops already emitted `PSEUDO_SET_LC[_IMM]` before PreIns.
    if (Counted.Formula == CountedLoopDesc::FormulaKind::PreloadedLC)
      return;

    // Fast path: statically known constant trip count!
    if (Counted.KnownConstTripCount && *Counted.KnownConstTripCount >= 1) {
      int64_t LCVal = static_cast<int64_t>(*Counted.KnownConstTripCount - 1);
      if (isInt<8>(LCVal)) {
        NewInsts.push_back(
            BuildMI(MBB, Pos, DL, TII.get(IA64::MOV_IMM_TO_AR_I), IA64::AR65)
                .addImm(LCVal)
                .addReg(IA64::P0));
      } else {
        Register LCReg = emitConstGR(MBB, Pos, DL, LCVal, MRI, NewInsts);
        NewInsts.push_back(
            BuildMI(MBB, Pos, DL, TII.get(IA64::MOV_TO_AR_I), IA64::AR65)
                .addReg(LCReg)
                .addReg(IA64::P0));
      }
      return;
    }

    auto getBoundGR = [&]() -> Register {
      if (Counted.BoundReg.isValid())
        return Counted.BoundReg;
      return emitConstGR(MBB, Pos, DL, Counted.BoundImm, MRI, NewInsts);
    };

    auto maybeZxt4 = [&](Register R) -> Register {
      if (!Counted.Is32Bit)
        return R;
      Register Z = MRI.createVirtualRegister(&IA64::GRRegClass);
      NewInsts.push_back(BuildMI(MBB, Pos, DL, TII.get(IA64::ZXT4), Z)
                             .addReg(R)
                             .addReg(IA64::P0));
      return Z;
    };

    auto emitSub = [&](Register A, Register B) -> Register {
      if (B == IA64::R0)
        return A;
      Register Diff = MRI.createVirtualRegister(&IA64::GRRegClass);
      NewInsts.push_back(BuildMI(MBB, Pos, DL, TII.get(IA64::SUB), Diff)
                             .addReg(A)
                             .addReg(B)
                             .addReg(IA64::P0));
      return Diff;
    };

    auto emitAdds = [&](Register A, int64_t Imm) -> Register {
      Register Res = MRI.createVirtualRegister(&IA64::GRRegClass);
      NewInsts.push_back(BuildMI(MBB, Pos, DL, TII.get(IA64::ADDS), Res)
                             .addImm(Imm)
                             .addReg(A)
                             .addReg(IA64::P0));
      return Res;
    };

    auto shiftRightU = [&](Register R, unsigned Shift,
                           unsigned Width) -> Register {
      if (Shift == 0)
        return R;
      Register Sh = MRI.createVirtualRegister(&IA64::GRRegClass);
      NewInsts.push_back(BuildMI(MBB, Pos, DL, TII.get(IA64::EXTR_U), Sh)
                             .addReg(R)
                             .addImm(Shift)
                             .addImm(Width - Shift)
                             .addReg(IA64::P0));
      return Sh;
    };

    auto emitSubStep = [&](Register Diff, uint8_t Shift) -> Register {
      int64_t StepVal = 1LL << Shift;
      if (isInt<14>(-StepVal))
        return emitAdds(Diff, -StepVal);
      return emitSub(Diff, emitConstGR(MBB, Pos, DL, StepVal, MRI, NewInsts));
    };

    const unsigned Width = Counted.Is32Bit ? 32U : 64U;
    Register LCReg;
    switch (Counted.Formula) {
    case CountedLoopDesc::FormulaKind::EqStepNeg1: {
      Register Diff = emitSub(Counted.InitReg, getBoundGR());
      Register SubStep = emitSubStep(Diff, Counted.StepShift);
      LCReg = shiftRightU(maybeZxt4(SubStep), Counted.StepShift, Width);
      break;
    }
    case CountedLoopDesc::FormulaKind::EqStepPos1: {
      Register Diff = emitSub(getBoundGR(), Counted.InitReg);
      Register SubStep = emitSubStep(Diff, Counted.StepShift);
      LCReg = shiftRightU(maybeZxt4(SubStep), Counted.StepShift, Width);
      break;
    }
    case CountedLoopDesc::FormulaKind::PreEqStepPos1: {
      Register Diff = maybeZxt4(emitSub(getBoundGR(), Counted.InitReg));
      LCReg = shiftRightU(Diff, Counted.StepShift, Width);
      break;
    }
    case CountedLoopDesc::FormulaKind::PreEqStepNeg1: {
      Register Diff = maybeZxt4(emitSub(Counted.InitReg, getBoundGR()));
      LCReg = shiftRightU(Diff, Counted.StepShift, Width);
      break;
    }
    case CountedLoopDesc::FormulaKind::LtStepPos1:
    case CountedLoopDesc::FormulaKind::GtStepNeg1:
    case CountedLoopDesc::FormulaKind::PreLtStepPos1:
    case CountedLoopDesc::FormulaKind::PreGtStepNeg1: {
      bool IsUp =
          (Counted.Formula == CountedLoopDesc::FormulaKind::LtStepPos1 ||
           Counted.Formula == CountedLoopDesc::FormulaKind::PreLtStepPos1);
      bool IsPost =
          (Counted.Formula == CountedLoopDesc::FormulaKind::LtStepPos1 ||
           Counted.Formula == CountedLoopDesc::FormulaKind::GtStepNeg1);
      int64_t StepVal = 1LL << Counted.StepShift;
      Register IvCheck =
          IsPost ? emitAdds(Counted.InitReg, IsUp ? StepVal : -StepVal)
                 : Counted.InitReg;
      Register BndReg = getBoundGR();
      Register PCont = MRI.createVirtualRegister(&IA64::PR_NO0RegClass);
      NewInsts.push_back(
          BuildMI(MBB, Pos, DL, TII.get(Counted.CmpRegRegUncOpc), PCont)
              .addReg(IA64::P0, RegState::Define | RegState::Dead)
              .addReg(IsUp ? IvCheck : BndReg)
              .addReg(IsUp ? BndReg : IvCheck)
              .addReg(IA64::P0));
      Register RawDiff =
          maybeZxt4(IsUp ? emitSub(BndReg, IvCheck) : emitSub(IvCheck, BndReg));
      Register RawRem = RawDiff;
      if (Counted.StepShift > 0) {
        // ceil(RawDiff / 2^k) = ((RawDiff - 1) >> k) + 1; valid when PCont==1
        // since RawDiff >= 1 (so RawDiff - 1 never underflows).
        Register DiffM1 = emitAdds(RawDiff, -1);
        Register Sh = shiftRightU(DiffM1, Counted.StepShift, Width);
        RawRem = emitAdds(Sh, 1);
      }
      // Use PSEUDO_SELECT_GR so SSA form remains 100% pure (zero partial
      // predicated vreg definitions!).
      LCReg = MRI.createVirtualRegister(&IA64::GRRegClass);
      NewInsts.push_back(
          BuildMI(MBB, Pos, DL, TII.get(IA64::PSEUDO_SELECT_GR), LCReg)
              .addReg(PCont)
              .addReg(RawRem)
              .addReg(IA64::R0));
      break;
    }
    case CountedLoopDesc::FormulaKind::PreloadedLC:
    case CountedLoopDesc::FormulaKind::None:
      llvm_unreachable("Invalid counted loop formula");
    }

    NewInsts.push_back(
        BuildMI(MBB, Pos, DL, TII.get(IA64::MOV_TO_AR_I), IA64::AR65)
            .addReg(LCReg)
            .addReg(IA64::P0));
  }

  /// Emit a hardware GR/FR move (`ADDS 0` or `FMERGE_S src, src`) with optional
  /// stage predicate. Avoids TargetOpcode::COPY on reserved rotating physregs
  /// so RegisterCoalescer / MachineCopyPropagation never folds across clrrrb.
  MachineInstr *buildPredMove(MachineFunction &MF, const DebugLoc &DL,
                              Register Dst, Register Src, bool IsFP,
                              MCRegister QP) const {
    if (IsFP) {
      return BuildMI(MF, DL, TII.get(IA64::FMERGE_S), Dst)
          .addReg(Src)
          .addReg(Src)
          .addReg(QP);
    }
    return BuildMI(MF, DL, TII.get(IA64::ADDS), Dst)
        .addImm(0)
        .addReg(Src)
        .addReg(QP);
  }

public:
  IA64PipelinerLoopInfo(MachineBasicBlock &LoopBB,
                        MachineBasicBlock &PreheaderBB,
                        MachineBasicBlock &ExitBB, const IA64InstrInfo &TII,
                        MachineInstr *LoopCmpMI, Register CondPredReg,
                        bool ContinueOnTrue, bool IsWhile,
                        CountedLoopDesc Counted)
      : LoopBB(LoopBB), PreheaderBB(PreheaderBB), ExitBB(ExitBB), TII(TII),
        LoopCmpMI(LoopCmpMI), CondPredReg(CondPredReg),
        ContinueOnTrue(ContinueOnTrue), IsWhile(IsWhile), Counted(Counted) {
    computeDeadControlInsts(LoopBB.getParent()->getRegInfo());
  }

  bool isWhileLoop() const override { return IsWhile; }

  bool shouldIgnoreForPipelining(const MachineInstr *MI) const override {
    // For while-loops, mark ONLY LoopCmpMI so MachinePipeliner requires it to
    // schedule in Stage 0 (zero speculative iterations past exit) while keeping
    // its full dependencies and RecMII in the DAG.
    if (IsWhile)
      return MI == LoopCmpMI;
    return false;
  }

  bool shouldUseSchedule(SwingSchedulerDAG &SSD, SMSchedule &SMS) override {
    int NumStages = static_cast<int>(SMS.getMaxStageCount()) + 1;
    unsigned II = static_cast<unsigned>(SMS.getInitiationInterval());
    if (NumStages < 2 || NumStages > 16 || II == 0)
      return false;

    // For counted loops with a tiny known constant trip count, skip when
    // rotating GR setup overhead outweighs pipelining.
    if (!IsWhile && Counted.KnownConstTripCount &&
        *Counted.KnownConstTripCount < static_cast<uint64_t>(NumStages) + 1ULL)
      return false;

    // Build stage and modulo-cycle maps from SMS across ALL stages 0..LastStage.
    // Note: SMS.getFinalCycle() == SMS.getFirstCycle() + II - 1 (stage-0 span),
    // so later stages live at C + Stage * II.
    DenseMap<const MachineInstr *, int> StageMap;
    DenseMap<const MachineInstr *, int> ModCycleMap;
    int FirstCyc = SMS.getFirstCycle();
    int FinalCyc = SMS.getFinalCycle();
    int LastStage = static_cast<int>(SMS.getMaxStageCount());
    for (int C = FirstCyc; C <= FinalCyc; ++C) {
      for (int Stage = LastStage; Stage >= 0; --Stage) {
        for (SUnit *SU :
             SMS.getInstructions(C + Stage * static_cast<int>(II))) {
          if (SU && SU->isInstr()) {
            StageMap[SU->getInstr()] = SMS.stageScheduled(SU);
            ModCycleMap[SU->getInstr()] = C;
          }
        }
      }
    }

    RotatingPlan Plan = buildPlan(
        NumStages, II,
        [&](const MachineInstr *MI) {
          auto It = StageMap.find(MI);
          return It != StageMap.end() ? It->second : -1;
        },
        [&](const MachineInstr *MI) {
          auto It = ModCycleMap.find(MI);
          return It != ModCycleMap.end() ? It->second : 0;
        });
    if (!Plan.Valid)
      return false;

    // Require meaningful throughput speedup (>= 20% II reduction, i.e.,
    // OrigCycles / II >= 1.25) to amortize preheader/exit pr.rot/ar.ec/clrrrb
    // setup and rotating register pressure.
    unsigned OrigCycles = computeUnpipelinedCycles(SSD);
    if (II >= OrigCycles || OrigCycles * 4 < II * 5)
      return false;

    CachedPlan = std::move(Plan);
    LLVM_DEBUG(dbgs() << "IA64Pipeliner: accepting "
                      << (IsWhile ? "br.wtop" : "br.ctop") << " schedule for "
                      << LoopBB.getName() << " (II=" << II
                      << ", Orig=" << OrigCycles << ", Stages=" << NumStages
                      << ", sor=" << CachedPlan.SorGRs
                      << ", rotFR=" << CachedPlan.NeedRotFR << ")\n");
    return true;
  }

  std::optional<bool>
  createTripCountGreaterCondition(int /*TC*/, MachineBasicBlock & /*MBB*/,
                                  SmallVectorImpl<MachineOperand> & /*Cond*/)
      override {
    return std::nullopt;
  }

  void adjustTripCount(int /*TripCountAdjust*/) override {}
  void setPreheader(MachineBasicBlock * /*NewPreheader*/) override {}

  bool expandModuloSchedule(MachineFunction &MF, ModuloSchedule &MS,
                            LiveIntervals &LIS,
                            MachineDominatorTree *MDT) override {
    MachineRegisterInfo &MRI = MF.getRegInfo();
    IA64MachineFunctionInfo *IA64MFI = MF.getInfo<IA64MachineFunctionInfo>();

    int NumStages = MS.getNumStages();
    if (!CachedPlan.Valid || NumStages != CachedPlan.NumStages)
      return false;
    const RotatingPlan &Plan = CachedPlan;

    const DebugLoc LoopDL =
        LoopBB.getFirstNonPHI() != LoopBB.end()
            ? LoopBB.getFirstNonPHI()->getDebugLoc()
            : DebugLoc();

    // ------------------------------------------------------------------
    // Step 1: Reserve rotating register windows in IA64MFI & MRI FIRST so
    // all subsequent LiveIntervals / Verifier queries see them as reserved.
    // ------------------------------------------------------------------
    unsigned OldRotGRs = IA64MFI->getRotatingGRs();
    IA64MFI->setHasRotatingSWP(true);
    if (Plan.SorGRs > 0)
      IA64MFI->setRotatingGRs(Plan.SorGRs);
    if (!IsWhile)
      IA64MFI->setNeedsLcSave(true);
    MRI.freezeReservedRegs();

    // If an earlier SWP loop in this function was expanded with a smaller sor,
    // extend its br.ctop/br.wtop implicit defs to cover the widened rotating
    // GR window so RegisterCoalescer never folds incoming args across it.
    unsigned NewRotGRs = IA64MFI->getRotatingGRs();
    if (NewRotGRs > OldRotGRs) {
      for (MachineBasicBlock &MBB : MF) {
        if (&MBB == &LoopBB)
          continue;
        for (MachineInstr &MI : MBB.terminators()) {
          if (!IA64::isModSchedBranch(MI.getDesc().TSFlags))
            continue;
          for (unsigned I = OldRotGRs; I < NewRotGRs; ++I)
            MI.addOperand(MF, MachineOperand::CreateReg(
                                  IA64::R32 + I, /*isDef=*/true,
                                  /*isImp=*/true, /*isKill=*/false,
                                  /*isDead=*/true));
        }
      }
    }

    // Track every virtual register whose interval must be recomputed or
    // removed in LIS at the end of expansion.
    DenseSet<Register> ModifiedVRegs;
    DenseSet<Register> DeadVRegs;

    auto recordVRegs = [&](const MachineInstr &MI, DenseSet<Register> &Set) {
      for (const MachineOperand &MO : MI.operands())
        if (MO.isReg() && MO.getReg().isVirtual())
          Set.insert(MO.getReg());
    };

    // ------------------------------------------------------------------
    // Step 2: Prepare exit block (split LoopBB -> ExitBB edge if ExitBB
    // has multiple predecessors so live-out extractions & clrrrb execute
    // strictly on the SWP loop exit path).
    // ------------------------------------------------------------------
    MachineBasicBlock *SwpExitBB = &ExitBB;
    bool SplitExitEdge = (ExitBB.pred_size() > 1);
    if (SplitExitEdge) {
      SwpExitBB = MF.CreateMachineBasicBlock(ExitBB.getBasicBlock());
      MF.insert(std::next(LoopBB.getIterator()), SwpExitBB);
      LoopBB.replaceSuccessor(&ExitBB, SwpExitBB);
      SwpExitBB->addSuccessor(&ExitBB);
      for (MachineInstr &ExitPhi : ExitBB.phis()) {
        for (unsigned I = 1, E = ExitPhi.getNumOperands(); I < E; I += 2) {
          if (ExitPhi.getOperand(I + 1).isMBB() &&
              ExitPhi.getOperand(I + 1).getMBB() == &LoopBB) {
            ExitPhi.getOperand(I + 1).setMBB(SwpExitBB);
            // Recompute LiveInterval for any virtual register flowing into
            // ExitPhi along the split edge: its PHI use sits at SwpExitBB's
            // end, not ExitBB's start, so liveAt(ExitStart) alone would miss it.
            if (ExitPhi.getOperand(I).isReg() &&
                ExitPhi.getOperand(I).getReg().isVirtual())
              ModifiedVRegs.insert(ExitPhi.getOperand(I).getReg());
          }
        }
      }
      LIS.insertMBBInMaps(SwpExitBB);
      if (MDT) {
        MachineDomTreeUpdater MDTU(MDT,
                                   MachineDomTreeUpdater::UpdateStrategy::Lazy);
        MDTU.applyUpdates({{DominatorTree::Delete, &LoopBB, &ExitBB},
                           {DominatorTree::Insert, &LoopBB, SwpExitBB},
                           {DominatorTree::Insert, SwpExitBB, &ExitBB}});
      }
    }

    // ------------------------------------------------------------------
    // Step 3: Emit Preheader setup (hoisted invariant pseudos, ar.lc setup,
    // clrrrb, rotating PHI initializations, mov pr.rot, mov.i ar.ec).
    // ------------------------------------------------------------------
    MachineBasicBlock::iterator PreIns = PreheaderBB.getFirstTerminator();
    DebugLoc PreDL =
        (PreIns != PreheaderBB.end()) ? PreIns->getDebugLoc() : LoopDL;
    SmallVector<MachineInstr *, 16> PreNewInsts;

    // Hoist pure loop-invariant materialization pseudos into PreheaderBB
    // BEFORE emitLoopCountSetup so any hoisted bound constant is defined first.
    SmallVector<MachineInstr *, 8> HoistedClones;
    if (!Plan.HoistedInsts.empty()) {
      for (const MachineInstr &MI : LoopBB) {
        if (!Plan.HoistedInsts.contains(&MI))
          continue;
        MachineInstr *Hoisted = MF.CloneMachineInstr(&MI);
        PreheaderBB.insert(PreIns, Hoisted);
        PreNewInsts.push_back(Hoisted);
        HoistedClones.push_back(Hoisted);
      }
    }

    if (!IsWhile) {
      if (Counted.InitReg.isVirtual())
        MRI.clearKillFlags(Counted.InitReg);
      if (Counted.BoundReg.isVirtual())
        MRI.clearKillFlags(Counted.BoundReg);
      emitLoopCountSetup(PreheaderBB, PreIns, PreDL, MRI, PreNewInsts);
    }

    // Hardware br.call zeroes cfm.rrb.{gr,fr,pr} on function entry, and every
    // SWP loop's SwpExitBB unconditionally resets cfm.rrb via `clrrrb` before
    // any subsequent code executes, so cfm.rrb == 0 holds unconditionally on
    // entry to PreheaderBB (no redundant preheader `clrrrb` needed).
    // Set epilog count `ar.ec = NumStages` (NumStages in [2..16], fits simm8).
    PreNewInsts.push_back(
        BuildMI(PreheaderBB, PreIns, PreDL, TII.get(IA64::MOV_IMM_TO_AR_I),
                IA64::AR66)
            .addImm(NumStages)
            .addReg(IA64::P0));

    // Initialize every rotating loop-carried PHI at `BaseReg + PhiOffset`.
    for (const RotatingSlice &S : Plan.AllSlices) {
      if (S.Kind != ValueKind::RotatingPhi)
        continue;
      if (S.InitReg.isVirtual())
        MRI.clearKillFlags(S.InitReg);
      MCRegister InitPhys = S.BaseReg + S.PhiOffset;
      MachineInstr *InitMI =
          buildPredMove(MF, PreDL, InitPhys, S.InitReg, S.IsFP, IA64::P0);
      PreheaderBB.insert(PreIns, InitMI);
      PreNewInsts.push_back(InitMI);
      if (S.InitReg.isVirtual())
        ModifiedVRegs.insert(S.InitReg);
    }

    // Seed stage-0 predicate:
    //   br.ctop: p16 = 1, p17..p63 = 0  (0x10000)
    //   br.wtop: p17 = 1, p16,p18..p63 = 0  (0x20000)
    PreNewInsts.push_back(
        BuildMI(PreheaderBB, PreIns, PreDL, TII.get(IA64::MOV_TO_PR_ROT))
            .addImm(IsWhile ? 0x20000LL : 0x10000LL)
            .addReg(IA64::P0));

    for (MachineInstr *MI : PreNewInsts) {
      LIS.InsertMachineInstrInMaps(*MI);
      recordVRegs(*MI, ModifiedVRegs);
    }

    // ------------------------------------------------------------------
    // Step 4: Build stage-predicated kernel instructions (unattached first,
    // then swapped cleanly into LoopBB to keep SlotIndexes monotonic).
    // ------------------------------------------------------------------
    const unsigned StagePredBase = IsWhile ? IA64::P17 : IA64::P16;

    auto mapUseOperand = [&](Register Reg, int UseStage) -> Register {
      auto It = Plan.RegToSlice.find(Reg);
      if (It == Plan.RegToSlice.end())
        return Reg; // Loop-invariant or non-rotating.
      const RotatingSlice &S = It->second;
      switch (S.Kind) {
      case ValueKind::RotatingTemp:
        return S.BaseReg + (UseStage - S.DefStage);
      case ValueKind::RotatingPhi:
        if (Reg == S.PhiReg)
          return S.BaseReg + UseStage + S.PhiOffset;
        return S.BaseReg + UseStage + S.PhiOffset - 1;
      case ValueKind::SameStageTemp:
      case ValueKind::StaticTiedPhi:
      case ValueKind::HoistedInvariant:
      case ValueKind::Eliminated:
        return Reg;
      }
      llvm_unreachable("Unhandled ValueKind");
    };

    auto mapDefOperand = [&](Register Reg) -> Register {
      auto It = Plan.RegToSlice.find(Reg);
      if (It == Plan.RegToSlice.end())
        return Reg;
      const RotatingSlice &S = It->second;
      switch (S.Kind) {
      case ValueKind::RotatingTemp:
        return S.BaseReg;
      case ValueKind::RotatingPhi:
        return S.BaseReg + S.DefStage + S.PhiOffset - 1;
      case ValueKind::SameStageTemp:
      case ValueKind::StaticTiedPhi:
      case ValueKind::HoistedInvariant:
      case ValueKind::Eliminated:
        return Reg;
      }
      llvm_unreachable("Unhandled ValueKind");
    };

    SmallVector<MachineInstr *, 32> NewKernelInsts;
    for (MachineInstr *OrigMI : MS.getInstructions()) {
      if (OrigMI->isPHI() || OrigMI->isDebugInstr() ||
          OrigMI->isMetaInstruction() || Plan.DeadControlInsts.contains(OrigMI) ||
          Plan.HoistedInsts.contains(OrigMI))
        continue;

      int Stage = MS.getStage(OrigMI);
      assert(Stage >= 0 && Stage < NumStages && "Invalid modulo stage");
      MCRegister StagePred = StagePredBase + Stage;
      const DebugLoc &DL = OrigMI->getDebugLoc();

      // Special case: while-loop closing compare -> `.unc` compare writing p16.
      if (IsWhile && OrigMI == LoopCmpMI) {
        unsigned UncOpc = getUncCompareOpcode(OrigMI->getOpcode());
        assert(UncOpc != 0 && "Missing .unc opcode for while-loop compare");
        MachineInstr *NewCmp = MF.CloneMachineInstr(OrigMI);
        NewCmp->setDesc(TII.get(UncOpc));
        Register Op0Reg = OrigMI->getOperand(0).getReg();
        Register Op1Reg = OrigMI->getOperand(1).getReg();
        bool ContInOp0 = (Op0Reg == CondPredReg && ContinueOnTrue) ||
                         (Op1Reg == CondPredReg && !ContinueOnTrue);
        NewCmp->getOperand(0).setReg(ContInOp0 ? IA64::P16 : IA64::P0);
        NewCmp->getOperand(0).setIsDead(!ContInOp0);
        NewCmp->getOperand(1).setReg(ContInOp0 ? IA64::P0 : IA64::P16);
        NewCmp->getOperand(1).setIsDead(ContInOp0);
        for (unsigned I = 2, E = NewCmp->getNumOperands(); I < E; ++I) {
          MachineOperand &MO = NewCmp->getOperand(I);
          if (!MO.isReg() || !MO.getReg().isVirtual())
            continue;
          MO.setReg(mapUseOperand(MO.getReg(), Stage));
          MO.setIsKill(false);
        }
        int PIdx = NewCmp->findFirstPredOperandIdx();
        assert(PIdx != -1 && "Compare must have qualifying predicate");
        NewCmp->getOperand(PIdx).setReg(StagePred);
        NewCmp->getOperand(PIdx).setIsKill(false);
        NewKernelInsts.push_back(NewCmp);
        continue;
      }

      // Special case: non-loop-closing compare -> `.unc` compare writing
      // rotating predicate slice (BaseTrue, BaseFalse) under StagePred.
      if (auto CmpIt = Plan.CmpPredSlices.find(OrigMI);
          CmpIt != Plan.CmpPredSlices.end()) {
        const CmpPredSlice &CS = CmpIt->second;
        if (CS.BaseTrue == IA64::P0 && CS.BaseFalse == IA64::P0)
          continue; // Dead compare.
        unsigned UncOpc = getUncCompareOpcode(OrigMI->getOpcode());
        assert(UncOpc != 0 && "Missing .unc opcode for in-loop compare");
        MachineInstr *NewCmp = MF.CloneMachineInstr(OrigMI);
        NewCmp->setDesc(TII.get(UncOpc));
        NewCmp->getOperand(0).setReg(CS.BaseTrue);
        NewCmp->getOperand(0).setIsDead(CS.BaseTrue == IA64::P0);
        NewCmp->getOperand(1).setReg(CS.BaseFalse);
        NewCmp->getOperand(1).setIsDead(CS.BaseFalse == IA64::P0);
        for (unsigned I = 2, E = NewCmp->getNumOperands(); I < E; ++I) {
          MachineOperand &MO = NewCmp->getOperand(I);
          if (!MO.isReg() || !MO.getReg().isVirtual())
            continue;
          MO.setReg(mapUseOperand(MO.getReg(), Stage));
          MO.setIsKill(false);
        }
        int PIdx = NewCmp->findFirstPredOperandIdx();
        assert(PIdx != -1 && "Compare must have qualifying predicate");
        NewCmp->getOperand(PIdx).setReg(StagePred);
        NewCmp->getOperand(PIdx).setIsKill(false);
        NewKernelInsts.push_back(NewCmp);
        continue;
      }

      // Special case: PSEUDO_SELECT_GR / PSEUDO_SELECT_FR using rotating
      // predicates produced by an in-loop `.unc` compare.
      unsigned OrigOpc = OrigMI->getOpcode();
      if (OrigOpc == IA64::PSEUDO_SELECT_GR ||
          OrigOpc == IA64::PSEUDO_SELECT_FR) {
        bool IsFP = (OrigOpc == IA64::PSEUDO_SELECT_FR);
        Register DstOrig = OrigMI->getOperand(0).getReg();
        Register CondPred = OrigMI->getOperand(1).getReg();
        Register TOrig = OrigMI->getOperand(2).getReg();
        Register FOrig = OrigMI->getOperand(3).getReg();
        const MachineInstr *CmpDef = MRI.getUniqueVRegDef(CondPred);
        assert(CmpDef && Plan.CmpPredSlices.count(CmpDef) &&
               "Missing CmpPredSlice for PSEUDO_SELECT");
        const CmpPredSlice &CS = Plan.CmpPredSlices.at(CmpDef);
        int Delta = Stage - CS.DefStage;
        assert(Delta >= 0 && static_cast<unsigned>(Delta) < CS.Span &&
               "Out-of-range predicate rotation delta");
        bool UseOp0 = (CmpDef->getOperand(0).getReg() == CondPred);
        MCRegister BaseT = UseOp0 ? CS.BaseTrue : CS.BaseFalse;
        MCRegister BaseF = UseOp0 ? CS.BaseFalse : CS.BaseTrue;
        MCRegister PT = BaseT + Delta;
        Register NewDst = mapDefOperand(DstOrig);
        Register NewT = TOrig.isVirtual() ? mapUseOperand(TOrig, Stage) : TOrig;
        Register NewF = FOrig.isVirtual() ? mapUseOperand(FOrig, Stage) : FOrig;
        if (NewDst.isVirtual()) {
          // SameStageTemp: keep SSA PSEUDO_SELECT with rotated predicate PT
          // (all consumers are in Stage predicated on StagePred).
          MachineInstr *NewSel =
              BuildMI(MF, DL, TII.get(OrigOpc))
                  .addReg(NewDst, RegState::Define | RegState::EarlyClobber)
                  .addReg(PT)
                  .addReg(NewT)
                  .addReg(NewF);
          NewKernelInsts.push_back(NewSel);
        } else {
          // RotatingTemp / RotatingPhi physical register: expand to mutually
          // exclusive (pT) / (pF) hardware moves so inactive stages (pT=pF=0)
          // never clobber rotating or live-out values.
          if (NewT == NewF) {
            NewKernelInsts.push_back(
                buildPredMove(MF, DL, NewDst, NewT, IsFP, StagePred));
          } else {
            assert(BaseT != IA64::P0 && BaseF != IA64::P0 &&
                   "Rotating select requires both complementary predicates");
            MCRegister PF = BaseF + Delta;
            NewKernelInsts.push_back(
                buildPredMove(MF, DL, NewDst, NewT, IsFP, PT));
            NewKernelInsts.push_back(
                buildPredMove(MF, DL, NewDst, NewF, IsFP, PF));
          }
        }
        continue;
      }

      // Special case: split untied immediate post-increment load/store into
      // plain load/store + predicated ADDS.
      if (Plan.SplitPostIncInsts.contains(OrigMI)) {
        bool IsLoad = false;
        unsigned PlainOpc = getNonPostIncOpcode(OrigOpc, IsLoad);
        assert(PlainOpc != 0 && "Expected immediate post-inc load/store");
        if (IsLoad) {
          Register ValDef = mapDefOperand(OrigMI->getOperand(0).getReg());
          Register BaseDef = mapDefOperand(OrigMI->getOperand(1).getReg());
          Register BaseUse = mapUseOperand(OrigMI->getOperand(2).getReg(), Stage);
          int64_t Imm = OrigMI->getOperand(3).getImm();
          MachineInstr *LdMI =
              BuildMI(MF, DL, TII.get(PlainOpc))
                  .addReg(ValDef,
                          RegState::Define |
                              getDeadRegState(ValDef.isVirtual() &&
                                              OrigMI->getOperand(0).isDead()))
                  .addReg(BaseUse)
                  .addReg(StagePred)
                  .setMIFlags(OrigMI->getFlags());
          LdMI->cloneMemRefs(MF, *OrigMI);
          NewKernelInsts.push_back(LdMI);
          MachineInstr *AddMI =
              BuildMI(MF, DL, TII.get(IA64::ADDS))
                  .addReg(BaseDef,
                          RegState::Define |
                              getDeadRegState(BaseDef.isVirtual() &&
                                              OrigMI->getOperand(1).isDead()))
                  .addImm(Imm)
                  .addReg(BaseUse)
                  .addReg(StagePred);
          NewKernelInsts.push_back(AddMI);
        } else {
          Register BaseDef = mapDefOperand(OrigMI->getOperand(0).getReg());
          Register BaseUse = mapUseOperand(OrigMI->getOperand(1).getReg(), Stage);
          Register ValOrig = OrigMI->getOperand(2).getReg();
          Register ValUse =
              ValOrig.isVirtual() ? mapUseOperand(ValOrig, Stage) : ValOrig;
          int64_t Imm = OrigMI->getOperand(3).getImm();
          MachineInstr *StMI = BuildMI(MF, DL, TII.get(PlainOpc))
                                   .addReg(BaseUse)
                                   .addReg(ValUse)
                                   .addReg(StagePred)
                                   .setMIFlags(OrigMI->getFlags());
          StMI->cloneMemRefs(MF, *OrigMI);
          NewKernelInsts.push_back(StMI);
          MachineInstr *AddMI =
              BuildMI(MF, DL, TII.get(IA64::ADDS))
                  .addReg(BaseDef,
                          RegState::Define |
                              getDeadRegState(BaseDef.isVirtual() &&
                                              OrigMI->getOperand(0).isDead()))
                  .addImm(Imm)
                  .addReg(BaseUse)
                  .addReg(StagePred);
          NewKernelInsts.push_back(AddMI);
        }
        continue;
      }

      // Special case: COPY -> predicated ADDS / FMERGE_S.
      if (OrigMI->isCopy()) {
        Register DstOrig = OrigMI->getOperand(0).getReg();
        Register SrcOrig = OrigMI->getOperand(1).getReg();
        bool IsFP = IA64::FRRegClass.hasSubClassEq(MRI.getRegClass(DstOrig));
        Register NewDst = mapDefOperand(DstOrig);
        Register NewSrc =
            SrcOrig.isVirtual() ? mapUseOperand(SrcOrig, Stage) : SrcOrig;
        NewKernelInsts.push_back(
            buildPredMove(MF, DL, NewDst, NewSrc, IsFP, StagePred));
        continue;
      }

      MachineInstr *NewMI = MF.CloneMachineInstr(OrigMI);
      for (unsigned I = 0, E = NewMI->getNumOperands(); I < E; ++I) {
        MachineOperand &MO = NewMI->getOperand(I);
        if (!MO.isReg())
          continue;
        Register R = MO.getReg();
        if (!R.isVirtual())
          continue;
        if (MO.isDef()) {
          Register NewR = mapDefOperand(R);
          MO.setReg(NewR);
          if (NewR.isPhysical())
            MO.setIsDead(false);
        } else {
          MO.setReg(mapUseOperand(R, Stage));
          MO.setIsKill(false);
        }
      }
      int PIdx = NewMI->findFirstPredOperandIdx();
      assert(PIdx != -1 && "Kernel instruction must carry qp_op");
      NewMI->getOperand(PIdx).setReg(StagePred);
      NewMI->getOperand(PIdx).setIsKill(false);
      NewKernelInsts.push_back(NewMI);
    }

    // Build closing modulo-scheduled branch (`br.ctop.dptk.few` or
    // `(p16) br.wtop.dptk.many`) plus layout-safe fallthrough `PSEUDO_BR`.
    MachineInstr *LoopBrMI = nullptr;
    if (IsWhile) {
      LoopBrMI = BuildMI(MF, LoopDL, TII.get(IA64::BR_WTOP_DPTK_MANY))
                     .addMBB(&LoopBB)
                     .addReg(IA64::P16)
                     .addReg(IA64::AR66, RegState::Implicit)
                     .addReg(IA64::AR66, RegState::ImplicitDefine)
                     .addReg(IA64::PR_REG, RegState::Implicit)
                     .addReg(IA64::PR_REG, RegState::ImplicitDefine);
    } else {
      LoopBrMI = BuildMI(MF, LoopDL, TII.get(IA64::BR_CTOP_DPTK_FEW))
                     .addMBB(&LoopBB)
                     .addReg(IA64::AR65, RegState::Implicit)
                     .addReg(IA64::AR65, RegState::ImplicitDefine)
                     .addReg(IA64::AR66, RegState::Implicit)
                     .addReg(IA64::AR66, RegState::ImplicitDefine)
                     .addReg(IA64::PR_REG, RegState::Implicit)
                     .addReg(IA64::PR_REG, RegState::ImplicitDefine);
    }
    // Model hardware rotation of the entire rotating GR window r32..r(32+sor-1)
    // via implicit defs on br.ctop/br.wtop so RegisterCoalescer never folds
    // live-across-loop copies of incoming arguments r32..r39 into the rotating
    // register range.
    unsigned FullRotGRs = IA64MFI->getRotatingGRs();
    for (unsigned I = 0; I < FullRotGRs; ++I)
      LoopBrMI->addOperand(MF, MachineOperand::CreateReg(
                                   IA64::R32 + I, /*isDef=*/true,
                                   /*isImp=*/true, /*isKill=*/false,
                                   /*isDead=*/true));
    for (unsigned I = 0; I < Plan.NeedRotFR; ++I)
      LoopBrMI->addOperand(MF, MachineOperand::CreateReg(
                                   IA64::F32 + I, /*isDef=*/true,
                                   /*isImp=*/true, /*isKill=*/false,
                                   /*isDead=*/true));
    unsigned RotPREnd = std::max(
        Plan.NextRotPR, StagePredBase + static_cast<unsigned>(NumStages));
    for (unsigned P = IA64::P16; P < RotPREnd; ++P)
      LoopBrMI->addOperand(MF, MachineOperand::CreateReg(
                                   P, /*isDef=*/true,
                                   /*isImp=*/true, /*isKill=*/false,
                                   /*isDead=*/true));
    NewKernelInsts.push_back(LoopBrMI);

    MachineInstr *ExitBrMI = BuildMI(MF, LoopDL, TII.get(IA64::PSEUDO_BR))
                                 .addMBB(SwpExitBB);
    NewKernelInsts.push_back(ExitBrMI);

    // ------------------------------------------------------------------
    // Step 5: Remove replaced PHIs and all old non-PHI instructions from
    // LoopBB (keeping Category 2 StaticTiedPhi PHIs intact), then insert the
    // new kernel instructions in finalized modulo order.
    // ------------------------------------------------------------------
    SmallVector<MachineInstr *, 32> ToErase;
    for (MachineInstr &MI : LoopBB) {
      if (MI.isDebugInstr() || MI.isPosition())
        continue;
      if (MI.isPHI()) {
        Register PhiReg = MI.getOperand(0).getReg();
        auto It = Plan.RegToSlice.find(PhiReg);
        if (It != Plan.RegToSlice.end() &&
            It->second.Kind == ValueKind::StaticTiedPhi) {
          recordVRegs(MI, ModifiedVRegs);
          continue;
        }
        DeadVRegs.insert(PhiReg);
        recordVRegs(MI, ModifiedVRegs);
        ToErase.push_back(&MI);
        continue;
      }
      recordVRegs(MI, ModifiedVRegs);
      for (const MachineOperand &MO : MI.all_defs()) {
        if (MO.getReg().isVirtual()) {
          auto It = Plan.RegToSlice.find(MO.getReg());
          if (It == Plan.RegToSlice.end() ||
              (It->second.Kind != ValueKind::SameStageTemp &&
               It->second.Kind != ValueKind::StaticTiedPhi &&
               It->second.Kind != ValueKind::HoistedInvariant))
            DeadVRegs.insert(MO.getReg());
        }
      }
      ToErase.push_back(&MI);
    }

    for (MachineInstr *MI : ToErase) {
      LIS.RemoveMachineInstrFromMaps(*MI);
      MI->eraseFromParent();
    }

    for (MachineInstr *NewMI : NewKernelInsts) {
      LoopBB.push_back(NewMI);
      LIS.InsertMachineInstrInMaps(*NewMI);
      recordVRegs(*NewMI, ModifiedVRegs);
    }

    // Prune any hoisted constant materialization that became dead after
    // DeadControlInsts erasure and KnownConstTripCount folding.
    for (MachineInstr *Hoisted : HoistedClones) {
      Register DefReg = Hoisted->getOperand(0).getReg();
      if (DefReg.isVirtual() && MRI.use_nodbg_empty(DefReg)) {
        DeadVRegs.insert(DefReg);
        LIS.RemoveMachineInstrFromMaps(*Hoisted);
        Hoisted->eraseFromParent();
      }
    }

    // ------------------------------------------------------------------
    // Step 6: Extract rotating live-out values in SwpExitBB BEFORE `clrrrb`,
    // rewrite all external uses, and reset RRB via `clrrrb`.
    // ------------------------------------------------------------------
    MachineBasicBlock::iterator ExitIns = SwpExitBB->getFirstNonPHI();
    while (ExitIns != SwpExitBB->end() && ExitIns->isPosition())
      ++ExitIns;
    DebugLoc ExitDL =
        (ExitIns != SwpExitBB->end()) ? ExitIns->getDebugLoc() : LoopDL;
    SmallVector<MachineInstr *, 16> ExitNewInsts;

    auto extractLiveOut = [&](Register OldVReg, MCRegister ExitPhys,
                              bool IsFP) {
      Register FreshVReg = MRI.createVirtualRegister(
          IsFP ? &IA64::FRRegClass : &IA64::GRRegClass);
      MRI.constrainRegClass(FreshVReg, MRI.getRegClass(OldVReg));
      MachineInstr *MovMI =
          buildPredMove(MF, ExitDL, FreshVReg, ExitPhys, IsFP, IA64::P0);
      SwpExitBB->insert(ExitIns, MovMI);
      ExitNewInsts.push_back(MovMI);
      ModifiedVRegs.insert(FreshVReg);

      // Rewrite all uses of OldVReg outside LoopBB (handling LCSSA PHIs in
      // single-predecessor ExitBB cleanly by replacing uses of the trivial PHI
      // and deleting it).
      SmallVector<MachineInstr *, 4> TrivialLCSSAPhis;
      for (MachineOperand &UseMO :
           llvm::make_early_inc_range(MRI.use_operands(OldVReg))) {
        MachineInstr *UseMI = UseMO.getParent();
        if (UseMI->getParent() == &LoopBB)
          continue;
        if (!SplitExitEdge && UseMI->isPHI() && UseMI->getParent() == &ExitBB &&
            UseMI->getNumOperands() == 3) {
          TrivialLCSSAPhis.push_back(UseMI);
          continue;
        }
        UseMO.setReg(FreshVReg);
        UseMO.setIsKill(false);
      }
      for (MachineInstr *LCSSAPhi : TrivialLCSSAPhis) {
        Register PhiDef = LCSSAPhi->getOperand(0).getReg();
        MRI.constrainRegClass(FreshVReg, MRI.getRegClass(PhiDef));
        MRI.replaceRegWith(PhiDef, FreshVReg);
        DeadVRegs.insert(PhiDef);
        LIS.RemoveMachineInstrFromMaps(*LCSSAPhi);
        LCSSAPhi->eraseFromParent();
      }
    };

    for (const RotatingSlice &S : Plan.AllSlices) {
      if (S.Kind == ValueKind::RotatingTemp && S.NextLiveOut) {
        MCRegister ExitPhys = S.BaseReg + (NumStages - S.DefStage);
        extractLiveOut(S.NextReg, ExitPhys, S.IsFP);
      } else if (S.Kind == ValueKind::RotatingPhi) {
        if (S.NextLiveOut) {
          MCRegister ExitPhys = S.BaseReg + NumStages + S.PhiOffset - 1;
          extractLiveOut(S.NextReg, ExitPhys, S.IsFP);
        }
        if (S.PhiLiveOut) {
          MCRegister ExitPhys = S.BaseReg + NumStages + S.PhiOffset;
          extractLiveOut(S.PhiReg, ExitPhys, S.IsFP);
        }
      }
    }

    // Reset cfm.rrb.{gr,fr,pr} = 0 on loop exit so epilogue `mov pr = ...,
    // 0x1003e` and subsequent code observe rrb == 0 (Intel SDM Vol. 3).
    ExitNewInsts.push_back(
        BuildMI(*SwpExitBB, ExitIns, ExitDL, TII.get(IA64::CLRRRB)));

    if (SplitExitEdge) {
      ExitNewInsts.push_back(
          BuildMI(*SwpExitBB, ExitIns, ExitDL, TII.get(IA64::PSEUDO_BR))
              .addMBB(&ExitBB));
    }

    for (MachineInstr *MI : ExitNewInsts) {
      LIS.InsertMachineInstrInMaps(*MI);
      recordVRegs(*MI, ModifiedVRegs);
    }

    // ------------------------------------------------------------------
    // Step 7: Refresh LiveIntervals for all created/modified/removed vregs,
    // plus any live-through vregs spanning a newly inserted SwpExitBB.
    // ------------------------------------------------------------------
    if (SplitExitEdge) {
      SlotIndex ExitStart = LIS.getMBBStartIdx(&ExitBB);
      for (unsigned I = 0, E = MRI.getNumVirtRegs(); I < E; ++I) {
        Register R = Register::index2VirtReg(I);
        if (DeadVRegs.count(R) || ModifiedVRegs.count(R) || !LIS.hasInterval(R))
          continue;
        if (LIS.getInterval(R).liveAt(ExitStart))
          ModifiedVRegs.insert(R);
      }
    }
    for (Register R : DeadVRegs) {
      MRI.markUsesInDebugValueAsUndef(R);
      if (LIS.hasInterval(R))
        LIS.removeInterval(R);
      ModifiedVRegs.erase(R);
    }
    for (Register R : ModifiedVRegs) {
      if (!R.isVirtual())
        continue;
      if (LIS.hasInterval(R))
        LIS.removeInterval(R);
      if (!MRI.reg_empty(R))
        LIS.createAndComputeVirtRegInterval(R);
    }

    // Invalidate cached physreg LiveRanges for every rotating/control physical
    // register we defined so RegisterCoalescer and RAGreedy recompute exact
    // interference against the new rotating defs.
    for (unsigned I = 0; I < FullRotGRs; ++I)
      LIS.removeAllRegUnitsForPhysReg(IA64::R32 + I);
    for (unsigned I = 0; I < Plan.NeedRotFR; ++I)
      LIS.removeAllRegUnitsForPhysReg(IA64::F32 + I);
    for (unsigned P = IA64::P16; P < RotPREnd; ++P)
      LIS.removeAllRegUnitsForPhysReg(P);
    LIS.removeAllRegUnitsForPhysReg(IA64::AR65);
    LIS.removeAllRegUnitsForPhysReg(IA64::AR66);
    LIS.removeAllRegUnitsForPhysReg(IA64::PR_REG);

    if (IsWhile)
      ++NumIA64WtopLoops;
    else
      ++NumIA64CtopLoops;

    LLVM_DEBUG(dbgs() << "IA64Pipeliner: expanded " << LoopBB.getName()
                      << " to " << (IsWhile ? "br.wtop" : "br.ctop")
                      << " (II=" << Plan.II << ", stages=" << NumStages
                      << ", sor=" << Plan.SorGRs
                      << ", rotFR=" << Plan.NeedRotFR << ")\n");
    return true;
  }
};

} // end anonymous namespace

//===----------------------------------------------------------------------===//
// Entry Point Called by IA64InstrInfo::analyzeLoopForPipelining
//===----------------------------------------------------------------------===//

std::unique_ptr<TargetInstrInfo::PipelinerLoopInfo>
llvm::createIA64PipelinerLoopInfo(MachineBasicBlock &LoopBB,
                                  const IA64InstrInfo &TII,
                                  const IA64Subtarget &STI) {
  MachineFunction &MF = *LoopBB.getParent();
  const MachineRegisterInfo &MRI = MF.getRegInfo();

  if (!isFunctionSafeForRotatingSWP(MF))
    return nullptr;

  // Require single-BB loop with exactly 2 preds (Preheader + self) and 2 succs
  // (self + ExitBB).
  if (LoopBB.pred_size() != 2 || LoopBB.succ_size() != 2)
    return nullptr;

  MachineBasicBlock *PreheaderBB = nullptr;
  bool HasSelfPred = false;
  for (MachineBasicBlock *Pred : LoopBB.predecessors()) {
    if (Pred == &LoopBB)
      HasSelfPred = true;
    else
      PreheaderBB = Pred;
  }
  if (!HasSelfPred || !PreheaderBB || PreheaderBB->succ_size() != 1)
    return nullptr;

  MachineBasicBlock *ExitBB = nullptr;
  bool HasSelfSucc = false;
  for (MachineBasicBlock *Succ : LoopBB.successors()) {
    if (Succ == &LoopBB)
      HasSelfSucc = true;
    else
      ExitBB = Succ;
  }
  if (!HasSelfSucc || !ExitBB || ExitBB == PreheaderBB)
    return nullptr;

  // Analyze the backedge branch via IA64InstrInfo::analyzeBranch.
  MachineBasicBlock *TBB = nullptr;
  MachineBasicBlock *FBB = nullptr;
  SmallVector<MachineOperand, 4> Cond;
  if (TII.analyzeBranch(LoopBB, TBB, FBB, Cond, /*AllowModify=*/false))
    return nullptr;

  // Upgrade HardwareLoops counted loops (`PSEUDO_SET_LC[_IMM]` + `BR_CLOOP_*`)
  // directly to `br.ctop` rotating-register SWP whenever modulo scheduling is
  // profitable; `ar.lc` is already initialized to `TripCount - 1` before LoopBB.
  if (Cond.size() == 2 && Cond[0].isImm() && Cond[1].isReg() &&
      Cond[1].getReg() == IA64::AR65) {
    if (TBB != &LoopBB || (FBB != ExitBB && FBB != nullptr))
      return nullptr;
    unsigned NumBodyInsts = 0;
    for (const MachineInstr &MI : LoopBB) {
      if (!isBodyInstSafeForSWP(MI, LoopBB, /*LoopCmpMI=*/nullptr, TII, MRI))
        return nullptr;
      if (!MI.isPHI() && !MI.isDebugInstr() && !MI.isMetaInstruction() &&
          !MI.isTerminator())
        ++NumBodyInsts;
    }
    if (NumBodyInsts < 2 || NumBodyInsts > 96)
      return nullptr;

    CountedLoopDesc Counted;
    Counted.Formula = CountedLoopDesc::FormulaKind::PreloadedLC;
    bool FoundSetLC = false;
    const MachineBasicBlock *ScanBB = PreheaderBB;
    for (unsigned Hops = 0; Hops < 4 && ScanBB && !FoundSetLC; ++Hops) {
      for (auto It = ScanBB->rbegin(), End = ScanBB->rend(); It != End; ++It) {
        unsigned Opc = It->getOpcode();
        if (Opc == IA64::PSEUDO_SET_LC_IMM) {
          int64_t LCVal = It->getOperand(0).getImm();
          if (LCVal >= 0)
            Counted.KnownConstTripCount = static_cast<uint64_t>(LCVal) + 1ULL;
          FoundSetLC = true;
          break;
        }
        if (Opc == IA64::PSEUDO_SET_LC) {
          if (auto LCVal =
                  getConstantRegValue(It->getOperand(0).getReg(), MRI)) {
            if (*LCVal >= 0 && *LCVal < std::numeric_limits<int64_t>::max())
              Counted.KnownConstTripCount =
                  static_cast<uint64_t>(*LCVal) + 1ULL;
          }
          FoundSetLC = true;
          break;
        }
        if (It->definesRegister(IA64::AR65, /*TRI=*/nullptr) ||
            IA64::isCountedBranch(It->getDesc().TSFlags) ||
            IA64::isModSchedBranch(It->getDesc().TSFlags) ||
            It->isInlineAsm())
          return nullptr;
      }
      if (!FoundSetLC) {
        if (ScanBB->pred_size() == 1 && !ScanBB->isEHPad()) {
          const MachineBasicBlock *Pred = *ScanBB->pred_begin();
          if (Pred == ScanBB || Pred == &LoopBB)
            break;
          ScanBB = Pred;
        } else {
          break;
        }
      }
    }
    if (!FoundSetLC)
      return nullptr;
    return std::make_unique<IA64PipelinerLoopInfo>(
        LoopBB, *PreheaderBB, *ExitBB, TII, /*LoopCmpMI=*/nullptr, Register(),
        /*ContinueOnTrue=*/true, /*IsWhile=*/false, Counted);
  }

  if (Cond.empty() || !Cond[0].isReg() || !Cond[0].getReg().isVirtual())
    return nullptr;

  Register CondPredReg = Cond[0].getReg();
  bool ContinueOnTrue = false;
  if (TBB == &LoopBB && (FBB == ExitBB || FBB == nullptr)) {
    ContinueOnTrue = true;
  } else if (TBB == ExitBB && FBB == &LoopBB) {
    ContinueOnTrue = false;
  } else {
    return nullptr;
  }

  // Locate the loop-closing compare defining CondPredReg inside LoopBB.
  MachineInstr *LoopCmpMI = MRI.getUniqueVRegDef(CondPredReg);
  if (!LoopCmpMI || LoopCmpMI->getParent() != &LoopBB ||
      !LoopCmpMI->isCompare())
    return nullptr;
  if (getUncCompareOpcode(LoopCmpMI->getOpcode()) == 0)
    return nullptr;

  // Verify CondPredReg is ONLY used by the backedge branch, and the other
  // destination predicate of LoopCmpMI is unused (dead or P0).
  if (!MRI.hasOneNonDBGUse(CondPredReg))
    return nullptr;
  Register OtherPred = (LoopCmpMI->getOperand(0).getReg() == CondPredReg)
                           ? LoopCmpMI->getOperand(1).getReg()
                           : LoopCmpMI->getOperand(0).getReg();
  if (OtherPred != IA64::P0 &&
      (!OtherPred.isVirtual() || !MRI.use_nodbg_empty(OtherPred)))
    return nullptr;

  // Validate every instruction in LoopBB for hardware rotating-register SWP.
  unsigned NumBodyInsts = 0;
  for (const MachineInstr &MI : LoopBB) {
    if (!isBodyInstSafeForSWP(MI, LoopBB, LoopCmpMI, TII, MRI))
      return nullptr;
    if (!MI.isPHI() && !MI.isDebugInstr() && !MI.isMetaInstruction() &&
        !MI.isTerminator())
      ++NumBodyInsts;
  }
  if (NumBodyInsts < 2 || NumBodyInsts > 96)
    return nullptr;

  // 1. Try counted loop recognition first (br.ctop).
  // Normalize branch polarity against LoopCmpMI's two complementary output
  // predicates (Op0 = true predicate, Op1 = false predicate) so
  // `ContinueWhenCmpTrue` is true iff the loop continues when the raw compare
  // relation holds.
  bool ContinueWhenCmpTrue =
      (LoopCmpMI->getOperand(0).getReg() == CondPredReg && ContinueOnTrue) ||
      (LoopCmpMI->getOperand(1).getReg() == CondPredReg && !ContinueOnTrue);
  CountedLoopDesc Counted = analyzeCountedLoop(
      LoopBB, *PreheaderBB, *LoopCmpMI, ContinueWhenCmpTrue, MRI);
  if (Counted.isValid()) {
    return std::make_unique<IA64PipelinerLoopInfo>(
        LoopBB, *PreheaderBB, *ExitBB, TII, LoopCmpMI, CondPredReg,
        ContinueOnTrue, /*IsWhile=*/false, Counted);
  }

  // 2. Otherwise treat as a data-dependent while-loop (br.wtop).
  if (!EnableIA64WtopSWP)
    return nullptr;

  return std::make_unique<IA64PipelinerLoopInfo>(
      LoopBB, *PreheaderBB, *ExitBB, TII, LoopCmpMI, CondPredReg,
      ContinueOnTrue, /*IsWhile=*/true, CountedLoopDesc());
}
