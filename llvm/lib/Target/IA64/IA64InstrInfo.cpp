//===-- IA64InstrInfo.cpp - IA-64 Instruction Information -----------------===//
//
// Part of the LLVM Project, under the Apache License v2.0 with LLVM Exceptions.
// See https://llvm.org/LICENSE.txt for license information.
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
//
//===----------------------------------------------------------------------===//
//
// Implements the IA-64 (Intel Itanium) TargetInstrInfo hooks.
//
//===----------------------------------------------------------------------===//

#include "IA64InstrInfo.h"
#include "IA64.h"
#include "IA64MachineFunctionInfo.h"
#include "IA64Subtarget.h"
#include "MCTargetDesc/IA64BaseInfo.h"
#include "llvm/Analysis/AliasAnalysis.h"
#include "llvm/Analysis/Loads.h"
#include "llvm/Analysis/MemoryLocation.h"
#include "llvm/Analysis/SimplifyQuery.h"
#include "llvm/CodeGen/DFAPacketizer.h"
#include "llvm/CodeGen/MachineConstantPool.h"
#include "llvm/CodeGen/MachineFrameInfo.h"
#include "llvm/CodeGen/MachineFunction.h"
#include "llvm/CodeGen/MachineInstrBuilder.h"
#include "llvm/CodeGen/MachineMemOperand.h"
#include "llvm/CodeGen/MachineRegisterInfo.h"
#include "llvm/CodeGen/PseudoSourceValue.h"
#include "llvm/IR/DataLayout.h"
#include "llvm/IR/Function.h"
#include "llvm/IR/GlobalValue.h"
#include "llvm/IR/GlobalVariable.h"
#include "llvm/IR/Instructions.h"
#include "llvm/IR/IntrinsicsIA64.h"
#include "llvm/MC/MCInst.h"
#include "llvm/Support/CommandLine.h"
#include "llvm/Support/ErrorHandling.h"
#include "llvm/Support/MathExtras.h"
#include "llvm/Target/TargetMachine.h"
#include <cstdint>
#include <utility>

#define DEBUG_TYPE "ia64-instr-info"

static llvm::cl::opt<unsigned> IA64EarlyTailDupSize(
    "ia64-early-tail-dup-size", llvm::cl::init(4), llvm::cl::Hidden,
    llvm::cl::desc("Maximum instruction count for IA-64 pre-RA superblock tail "
                   "duplication (0 uses the generic -tail-dup-size default)"));

#define GET_INSTRINFO_CTOR_DTOR
#include "IA64GenInstrInfo.inc"

namespace llvm::IA64 {

struct SpecLoadEntry {
  uint16_t Base;
  uint16_t ControlSpec;
  uint16_t DataSpec;
  uint16_t ControlDataSpec;
  uint16_t CheckClr;
  uint16_t CheckNC;
};

#define GET_IA64SpecLoadMap_DECL
#define GET_IA64SpecLoadMap_IMPL
#include "IA64GenSearchableTables.inc"

} // namespace llvm::IA64

using namespace llvm;

static bool isChkSPseudoOpc(unsigned Opc) {
  switch (Opc) {
  case IA64::PSEUDO_CHK_S_GR:
  case IA64::PSEUDO_CHK_S_M:
  case IA64::PSEUDO_CHK_S_I:
  case IA64::PSEUDO_CHK_S_FR:
  case IA64::PSEUDO_CHK_S_CHAIN_IMM_GR:
  case IA64::PSEUDO_CHK_S_CHAIN_IMM_M:
  case IA64::PSEUDO_CHK_S_CHAIN_IMM_I:
  case IA64::PSEUDO_CHK_S_CHAIN_REG_GR:
  case IA64::PSEUDO_CHK_S_CHAIN_REG_M:
  case IA64::PSEUDO_CHK_S_CHAIN_REG_I:
    return true;
  default:
    return false;
  }
}

static bool isNaTPropagatingReplayALU(unsigned Opc) {
  switch (Opc) {
  case IA64::ADD:
  case IA64::SUB:
  case IA64::ADDP4:
  case IA64::AND:
  case IA64::ANDCM:
  case IA64::OR:
  case IA64::XOR:
  case IA64::SHLADD:
  case IA64::SUB_IMM:
  case IA64::AND_IMM:
  case IA64::ANDCM_IMM:
  case IA64::OR_IMM:
  case IA64::XOR_IMM:
  case IA64::ADDS:
  case IA64::ADDP4_IMM:
  case IA64::SHL:
  case IA64::SHR:
  case IA64::SHR_U:
  case IA64::MIX1_R:
  case IA64::MIX2_R:
  case IA64::MIX4_R:
  case IA64::PMPY2_R:
  case IA64::PMPY2_L:
  case IA64::PMPYSHR2:
  case IA64::PMPYSHR2_U:
  case IA64::MUX2:
  case IA64::EXTR:
  case IA64::EXTR_U:
  case IA64::DEP_Z:
  case IA64::DEP_IMM1:
  case IA64::DEP:
  case IA64::ZXT1:
  case IA64::ZXT2:
  case IA64::ZXT4:
  case IA64::SXT1:
  case IA64::SXT2:
  case IA64::SXT4:
    return true;
  default:
    return false;
  }
}

static bool isLdCPseudoOpc(unsigned Opc) {
  return Opc == IA64::PSEUDO_LD_C_GR || Opc == IA64::PSEUDO_LD_C_FR;
}

static bool isNaTSpecCheckPseudo(const MachineInstr &MI) {
  unsigned Opc = MI.getOpcode();
  if (isChkSPseudoOpc(Opc))
    return true;
  return Opc == IA64::PSEUDO_LD_C_GR && MI.getNumOperands() >= 5 &&
         MI.getOperand(4).isImm() && MI.getOperand(4).getImm() != 0;
}

static bool functionHasControlSpecGRLoad(const MachineFunction &MF) {
  if (const auto *IA64MFI = MF.getInfo<IA64MachineFunctionInfo>();
      IA64MFI && IA64MFI->getHasControlSpecGRLoads())
    return true;
  for (const MachineBasicBlock &MBB : MF) {
    for (const MachineInstr &MI : MBB) {
      IA64::SpecKind SK = IA64::getSpecKind(MI.getDesc().TSFlags);
      if ((SK == IA64::Spec_Control || SK == IA64::Spec_ControlData) &&
          !IA64::isFP(MI.getDesc().TSFlags))
        return true;
    }
  }
  return false;
}

/// Return true if virtual GR \p Reg feeds operand 1 ($val) of any NaT-checking
/// pseudo (PSEUDO_CHK_S_* or ld*.sa-backed PSEUDO_LD_C_GR) directly or
/// transitively through COPY/PHI/subreg chains.
static bool doesVRegFeedChkS(const MachineFunction &MF, Register Reg) {
  if (!Reg.isValid() || !Reg.isVirtual())
    return false;
  const MachineRegisterInfo &MRI = MF.getRegInfo();
  SmallPtrSet<const MachineInstr *, 16> VisitedMIs;
  SmallVector<Register, 8> Worklist;
  SmallDenseSet<Register, 16> VisitedRegs;
  Worklist.push_back(Reg);
  VisitedRegs.insert(Reg);

  while (!Worklist.empty()) {
    Register Cur = Worklist.pop_back_val();
    for (const MachineInstr &UseMI : MRI.use_nodbg_instructions(Cur)) {
      if (!VisitedMIs.insert(&UseMI).second)
        continue;
      if (isNaTSpecCheckPseudo(UseMI) && UseMI.getNumOperands() >= 2 &&
          UseMI.getOperand(1).isReg() && UseMI.getOperand(1).getReg() == Cur)
        return true;
      IA64::SpecKind SK = IA64::getSpecKind(UseMI.getDesc().TSFlags);
      bool IsSpecBaseUse =
          (SK == IA64::Spec_Control || SK == IA64::Spec_ControlData) &&
          UseMI.getNumOperands() >= 2 && UseMI.getOperand(1).isReg() &&
          UseMI.getOperand(1).getReg() == Cur;
      if (UseMI.isCopy() || UseMI.isPHI() || UseMI.isRegSequence() ||
          UseMI.isInsertSubreg() || UseMI.isExtractSubreg() ||
          UseMI.isSubregToReg() ||
          isNaTPropagatingReplayALU(UseMI.getOpcode()) || IsSpecBaseUse) {
        for (const MachineOperand &MO : UseMI.defs()) {
          if (!MO.isReg() || !MO.getReg().isVirtual())
            continue;
          Register DefReg = MO.getReg();
          if (VisitedRegs.insert(DefReg).second) {
            if (VisitedRegs.size() > 32)
              return true; // Conservative cap on deep copy/PHI chains.
            Worklist.push_back(DefReg);
          }
        }
      }
    }
  }
  return false;
}

/// Return true if GR \p Reg may hold a NaT bit from a control-speculative load
/// (ld*.s / ld*.sa) that has not yet been validated by PSEUDO_CHK_S_* or
/// PSEUDO_LD_C_*. Pure data-speculative loads (ld*.a) never set NaT.
static bool isPotentiallySpeculativeGR(const MachineFunction &MF,
                                       Register Reg) {
  if (!Reg.isValid())
    return false;
  if (Reg.isPhysical())
    return functionHasControlSpecGRLoad(MF);
  if (doesVRegFeedChkS(MF, Reg))
    return true;

  const MachineRegisterInfo &MRI = MF.getRegInfo();
  const auto *IA64MFI = MF.getInfo<IA64MachineFunctionInfo>();
  SmallPtrSet<const MachineInstr *, 16> VisitedMIs;
  SmallVector<Register, 8> Worklist;
  SmallDenseSet<Register, 16> VisitedRegs;
  Worklist.push_back(Reg);
  VisitedRegs.insert(Reg);

  while (!Worklist.empty()) {
    Register Cur = Worklist.pop_back_val();
    for (const MachineInstr &DefMI : MRI.def_instructions(Cur)) {
      if (!VisitedMIs.insert(&DefMI).second)
        continue;
      unsigned Opc = DefMI.getOpcode();
      if (isChkSPseudoOpc(Opc) || isLdCPseudoOpc(Opc))
        continue; // Post-check value is guaranteed non-NaT.
      IA64::SpecKind SK = IA64::getSpecKind(DefMI.getDesc().TSFlags);
      if (SK == IA64::Spec_Control || SK == IA64::Spec_ControlData)
        return true;
      if (Opc == IA64::PSEUDO_LD8_FILL_FI)
        return true;
      if (Opc == IA64::PSEUDO_LD8_FI && DefMI.getNumOperands() >= 2 &&
          DefMI.getOperand(1).isFI() &&
          IA64MFI->isSpeculativeSpillFI(DefMI.getOperand(1).getIndex()))
        return true;
      if (DefMI.isCopy() || DefMI.isPHI() || DefMI.isRegSequence() ||
          DefMI.isInsertSubreg() || DefMI.isExtractSubreg() ||
          DefMI.isSubregToReg() || isNaTPropagatingReplayALU(Opc)) {
        for (const MachineOperand &MO : DefMI.uses()) {
          if (!MO.isReg() || !MO.getReg().isVirtual() || MO.isUndef())
            continue;
          Register UseReg = MO.getReg();
          if (VisitedRegs.insert(UseReg).second) {
            if (VisitedRegs.size() > 32)
              return true; // Conservative cap on deep copy/PHI chains.
            Worklist.push_back(UseReg);
          }
        }
      }
    }
  }
  return false;
}

IA64InstrInfo::IA64InstrInfo(const IA64Subtarget &STI)
    : IA64GenInstrInfo(STI, RI, IA64::ADJCALLSTACKDOWN, IA64::ADJCALLSTACKUP,
                       IA64::CATCHRET),
      RI(), Subtarget(STI) {}

Register IA64InstrInfo::isLoadFromStackSlot(const MachineInstr &MI,
                                            int &FrameIndex) const {
  switch (MI.getOpcode()) {
  case IA64::PSEUDO_LD8_FI:
  case IA64::PSEUDO_LD8_FILL_FI:
  case IA64::PSEUDO_LDF_FILL_FI:
  case IA64::PSEUDO_LDBR_FI:
  case IA64::PSEUDO_LDPR_FI:
    if (MI.getOperand(1).isFI() && MI.getOperand(2).isImm() &&
        MI.getOperand(2).getImm() == 0) {
      FrameIndex = MI.getOperand(1).getIndex();
      return MI.getOperand(0).getReg();
    }
    break;
  default:
    break;
  }
  return Register();
}

Register IA64InstrInfo::isStoreToStackSlot(const MachineInstr &MI,
                                           int &FrameIndex) const {
  switch (MI.getOpcode()) {
  case IA64::PSEUDO_ST8_FI:
  case IA64::PSEUDO_ST8_SPILL_FI:
  case IA64::PSEUDO_STF_SPILL_FI:
  case IA64::PSEUDO_STBR_FI:
  case IA64::PSEUDO_STPR_FI:
    if (MI.getOperand(1).isFI() && MI.getOperand(2).isImm() &&
        MI.getOperand(2).getImm() == 0) {
      FrameIndex = MI.getOperand(1).getIndex();
      return MI.getOperand(0).getReg();
    }
    break;
  default:
    break;
  }
  return Register();
}

void IA64InstrInfo::copyPhysReg(MachineBasicBlock &MBB,
                                MachineBasicBlock::iterator MI,
                                const DebugLoc &DL, Register DestReg,
                                Register SrcReg, bool KillSrc,
                                bool RenamableDest, bool RenamableSrc) const {
  if (DestReg == SrcReg)
    return;

  RegState DestState = getRenamableRegState(RenamableDest);
  RegState SrcState =
      getKillRegState(KillSrc) | getRenamableRegState(RenamableSrc);

  // GR -> GR (includes virtual OUT0..OUT7 in GRRegClass).
  if (IA64::GRRegClass.contains(DestReg) && IA64::GRRegClass.contains(SrcReg)) {
    assert(DestReg != IA64::R0 && "Cannot copy into hardwired r0");
    BuildMI(MBB, MI, DL, get(IA64::ADDS))
        .addReg(DestReg, RegState::Define | DestState)
        .addImm(0)
        .addReg(SrcReg, SrcState)
        .addReg(IA64::P0);
    return;
  }

  // FR -> FR (fmerge.s f1 = f3, f3 preserves all 82 bits including NaTVal).
  if (IA64::FRRegClass.contains(DestReg) && IA64::FRRegClass.contains(SrcReg)) {
    assert(DestReg != IA64::F0 && DestReg != IA64::F1 &&
           "Cannot copy into hardwired f0/f1");
    BuildMI(MBB, MI, DL, get(IA64::FMERGE_S))
        .addReg(DestReg, RegState::Define | DestState)
        .addReg(SrcReg, getRenamableRegState(RenamableSrc))
        .addReg(SrcReg, SrcState)
        .addReg(IA64::P0);
    return;
  }

  // PR -> PR: (SrcReg) cmp.eq.unc DestReg, p0 = r0, r0.
  if (IA64::PRRegClass.contains(DestReg) && IA64::PRRegClass.contains(SrcReg)) {
    assert(DestReg != IA64::P0 && "Cannot copy into hardwired p0");
    BuildMI(MBB, MI, DL, get(IA64::CMP_EQ_UNC))
        .addReg(DestReg, RegState::Define | DestState)
        .addReg(IA64::P0, RegState::Define | RegState::Dead)
        .addReg(IA64::R0)
        .addReg(IA64::R0)
        .addReg(SrcReg, SrcState);
    return;
  }

  // BR -> BR: IA-64 has no architectural `mov b1 = b2`; emit a pseudo that
  // IA64ExpandPseudo expands via a dead volatile GR (or temporary stack save).
  if (IA64::BRRegClass.contains(DestReg) && IA64::BRRegClass.contains(SrcReg)) {
    BuildMI(MBB, MI, DL, get(IA64::PSEUDO_COPY_BR))
        .addReg(DestReg, RegState::Define | DestState)
        .addReg(SrcReg, SrcState);
    return;
  }

  // BR -> GR.
  if (IA64::GRRegClass.contains(DestReg) && IA64::BRRegClass.contains(SrcReg)) {
    BuildMI(MBB, MI, DL, get(IA64::MOV_FROM_BR))
        .addReg(DestReg, RegState::Define | DestState)
        .addReg(SrcReg, SrcState)
        .addReg(IA64::P0);
    return;
  }

  // GR -> BR.
  if (IA64::BRRegClass.contains(DestReg) && IA64::GRRegClass.contains(SrcReg)) {
    BuildMI(MBB, MI, DL, get(IA64::MOV_TO_BR))
        .addReg(DestReg, RegState::Define | DestState)
        .addReg(SrcReg, SrcState)
        .addImm(0)
        .addReg(IA64::P0);
    return;
  }

  // PR -> GR: mov dst = 0; (src) mov dst = 1.
  if (IA64::GRRegClass.contains(DestReg) && IA64::PRRegClass.contains(SrcReg)) {
    if (SrcReg == IA64::P0) {
      BuildMI(MBB, MI, DL, get(IA64::ADDS))
          .addReg(DestReg, RegState::Define | DestState)
          .addImm(1)
          .addReg(IA64::R0)
          .addReg(IA64::P0);
      return;
    }
    BuildMI(MBB, MI, DL, get(IA64::ADDS))
        .addReg(DestReg, RegState::Define | DestState)
        .addImm(0)
        .addReg(IA64::R0)
        .addReg(IA64::P0);
    BuildMI(MBB, MI, DL, get(IA64::ADDS))
        .addReg(DestReg, RegState::Define | DestState)
        .addImm(1)
        .addReg(IA64::R0)
        .addReg(SrcReg, SrcState)
        .addReg(DestReg, RegState::Implicit);
    return;
  }

  // GR -> PR: tbit.z.unc p0, DestReg = SrcReg, 0 (tests bit 0 only, safe even
  // with UndefinedBooleanContent; p0 != DestReg).
  if (IA64::PRRegClass.contains(DestReg) && IA64::GRRegClass.contains(SrcReg)) {
    assert(DestReg != IA64::P0 && "Cannot copy into hardwired p0");
    BuildMI(MBB, MI, DL, get(IA64::TBIT_Z_UNC))
        .addReg(IA64::P0, RegState::Define | RegState::Dead)
        .addReg(DestReg, RegState::Define | DestState)
        .addReg(SrcReg, SrcState)
        .addImm(0)
        .addReg(IA64::P0);
    return;
  }

  // GR <-> FR (64-bit IEEE double bit-preserving transfer).
  if (IA64::FRRegClass.contains(DestReg) && IA64::GRRegClass.contains(SrcReg)) {
    BuildMI(MBB, MI, DL, get(IA64::SETF_D))
        .addReg(DestReg, RegState::Define | DestState)
        .addReg(SrcReg, SrcState)
        .addReg(IA64::P0);
    return;
  }
  if (IA64::GRRegClass.contains(DestReg) && IA64::FRRegClass.contains(SrcReg)) {
    BuildMI(MBB, MI, DL, get(IA64::GETF_D))
        .addReg(DestReg, RegState::Define | DestState)
        .addReg(SrcReg, SrcState)
        .addReg(IA64::P0);
    return;
  }

  // GR <-> AR_M / AR_I.
  if (IA64::GRRegClass.contains(DestReg) &&
      IA64::AR_MRegClass.contains(SrcReg)) {
    BuildMI(MBB, MI, DL, get(IA64::MOV_FROM_AR_M))
        .addReg(DestReg, RegState::Define | DestState)
        .addReg(SrcReg, SrcState)
        .addReg(IA64::P0);
    return;
  }
  if (IA64::AR_MRegClass.contains(DestReg) &&
      IA64::GRRegClass.contains(SrcReg)) {
    BuildMI(MBB, MI, DL, get(IA64::MOV_TO_AR_M))
        .addReg(DestReg, RegState::Define | DestState)
        .addReg(SrcReg, SrcState)
        .addReg(IA64::P0);
    return;
  }
  if (IA64::GRRegClass.contains(DestReg) &&
      IA64::AR_IRegClass.contains(SrcReg)) {
    BuildMI(MBB, MI, DL, get(IA64::MOV_FROM_AR_I))
        .addReg(DestReg, RegState::Define | DestState)
        .addReg(SrcReg, SrcState)
        .addReg(IA64::P0);
    return;
  }
  if (IA64::AR_IRegClass.contains(DestReg) &&
      IA64::GRRegClass.contains(SrcReg)) {
    BuildMI(MBB, MI, DL, get(IA64::MOV_TO_AR_I))
        .addReg(DestReg, RegState::Define | DestState)
        .addReg(SrcReg, SrcState)
        .addReg(IA64::P0);
    return;
  }

  // GR <-> CR (Control Registers) and special system registers.
  if (IA64::GRRegClass.contains(DestReg) &&
      IA64::CRRegClass.contains(SrcReg)) {
    BuildMI(MBB, MI, DL, get(IA64::MOV_FROM_CR))
        .addReg(DestReg, RegState::Define | DestState)
        .addReg(SrcReg, SrcState)
        .addReg(IA64::P0);
    return;
  }
  if (IA64::CRRegClass.contains(DestReg) &&
      IA64::GRRegClass.contains(SrcReg)) {
    BuildMI(MBB, MI, DL, get(IA64::MOV_TO_CR))
        .addReg(DestReg, RegState::Define | DestState)
        .addReg(SrcReg, SrcState)
        .addReg(IA64::P0);
    return;
  }
  if (IA64::GRRegClass.contains(DestReg) && SrcReg == IA64::IP) {
    BuildMI(MBB, MI, DL, get(IA64::MOV_FROM_IP))
        .addReg(DestReg, RegState::Define | DestState)
        .addReg(IA64::P0);
    return;
  }
  if (IA64::GRRegClass.contains(DestReg) && SrcReg == IA64::PSR) {
    BuildMI(MBB, MI, DL, get(IA64::MOV_FROM_PSR))
        .addReg(DestReg, RegState::Define | DestState)
        .addReg(IA64::P0);
    return;
  }
  if (IA64::GRRegClass.contains(DestReg) &&
      (SrcReg == IA64::PSR_UM || SrcReg == IA64::UM)) {
    BuildMI(MBB, MI, DL, get(IA64::MOV_FROM_PSR_UM))
        .addReg(DestReg, RegState::Define | DestState)
        .addReg(IA64::P0);
    return;
  }
  if (IA64::GRRegClass.contains(DestReg) && SrcReg == IA64::PR_REG) {
    BuildMI(MBB, MI, DL, get(IA64::MOV_FROM_PR))
        .addReg(DestReg, RegState::Define | DestState)
        .addReg(IA64::P0);
    return;
  }
  if ((DestReg == IA64::PSR || DestReg == IA64::PSR_L) &&
      IA64::GRRegClass.contains(SrcReg)) {
    BuildMI(MBB, MI, DL, get(IA64::MOV_TO_PSR_L))
        .addReg(SrcReg, SrcState)
        .addReg(IA64::P0);
    return;
  }
  if ((DestReg == IA64::PSR_UM || DestReg == IA64::UM) &&
      IA64::GRRegClass.contains(SrcReg)) {
    BuildMI(MBB, MI, DL, get(IA64::MOV_TO_PSR_UM))
        .addReg(SrcReg, SrcState)
        .addReg(IA64::P0);
    return;
  }
  if (DestReg == IA64::PR_REG && IA64::GRRegClass.contains(SrcReg)) {
    BuildMI(MBB, MI, DL, get(IA64::MOV_TO_PR))
        .addReg(SrcReg, SrcState)
        .addImm(-1)
        .addReg(IA64::P0);
    return;
  }

  report_fatal_error("Unsupported IA-64 physical register copy");
}

static bool calleeMayClobberGPInIR(const Function &Callee,
                                   const IA64Subtarget &CallerSTI,
                                   const MachineFunction *CallerMF,
                                   DenseMap<const Function *, bool> *Cache) {
  if (Cache) {
    if (auto It = Cache->find(&Callee); It != Cache->end())
      return It->second;
  }

  bool Clobbers = false;
  // On ELF Itanium C++ EH (non-funclet landing pads), an invoke landing pad
  // may resume with a clobbered GP without restoring r1 before returning.
  if (CallerSTI.isTargetELF() && Callee.hasPersonalityFn()) {
    Clobbers = true;
  } else if (CallerMF) {
    // Reject callees compiled with per-function +constant-gp / +auto-pic that
    // skip restoring r1 after their own external calls.
    const auto &CalleeSTI =
        CallerMF->getTarget().getSubtarget<IA64Subtarget>(Callee);
    if (CalleeSTI.hasConstantGP() || CalleeSTI.hasAutoPIC())
      Clobbers = true;
  }

  if (!Clobbers) {
    for (const BasicBlock &BB : Callee) {
      for (const Instruction &I : BB) {
        if (const auto *CB = dyn_cast<CallBase>(&I)) {
          if (CB->isInlineAsm()) {
            Clobbers = true;
            break;
          }
          if (const Function *Intr = CB->getCalledFunction()) {
            if (Intr->getIntrinsicID() == Intrinsic::ia64_setreg) {
              Clobbers = true;
              break;
            }
          }
        }
      }
      if (Clobbers)
        break;
    }
  }

  if (Cache)
    (*Cache)[&Callee] = Clobbers;
  return Clobbers;
}

bool IA64InstrInfo::callClobbersGP(const MachineInstr &MI,
                                   const IA64Subtarget &STI,
                                   DenseMap<const Function *, bool> *Cache) {
  if (STI.hasConstantGP() || STI.hasAutoPIC())
    return false;
  unsigned Opc = MI.getOpcode();
  if (Opc == IA64::PSEUDO_CHKSTK || Opc == IA64::PSEUDO_CHKSTK_REG ||
      Opc == IA64::PSEUDO_TAIL_CALL || Opc == IA64::PSEUDO_TAIL_CALL_IND)
    return false;
  if (Opc == IA64::PSEUDO_CALL_INDIRECT)
    return true;
  if (Opc == IA64::PSEUDO_CALL_DIRECT || Opc == IA64::PSEUDO_CALL_LONG ||
      Opc == IA64::PSEUDO_CALL_DIRECT_PRED ||
      Opc == IA64::PSEUDO_CALL_LONG_PRED) {
    if (MI.getNumOperands() >= 1 && MI.getOperand(0).isGlobal() &&
        MI.getOperand(0).getOffset() == 0) {
      if (const auto *Callee =
              dyn_cast<Function>(MI.getOperand(0).getGlobal())) {
        // A strong, non-interposable, non-available_externally, non-naked
        // dso_local definition in this translation unit shares our module GP
        // and restores GP after any GP-clobbering call before returning.
        if (Callee->isStrongDefinitionForLinker() && Callee->isDSOLocal() &&
            !Callee->hasDLLImportStorageClass() &&
            !Callee->hasFnAttribute(Attribute::Naked) &&
            !calleeMayClobberGPInIR(*Callee, STI, MI.getMF(), Cache))
          return false;
      }
    }
    return true;
  }
  return true;
}

unsigned IA64InstrInfo::getCheckClrBaseOpcode(unsigned CheckClrOpc) {
  if (const IA64::SpecLoadEntry *E = IA64::lookupSpecLoadByCheckClr(CheckClrOpc))
    return E->Base;
  return 0;
}

unsigned IA64InstrInfo::getSpecLoadCheckClrOpcode(unsigned SpecLoadOpc) {
  if (const IA64::SpecLoadEntry *E = IA64::lookupSpecLoadByDataSpec(SpecLoadOpc))
    return E->CheckClr;
  if (const IA64::SpecLoadEntry *E =
          IA64::lookupSpecLoadByControlDataSpec(SpecLoadOpc))
    return E->CheckClr;
  return 0;
}

void IA64InstrInfo::storeRegToStackSlot(MachineBasicBlock &MBB,
                                        MachineBasicBlock::iterator MBBI,
                                        Register SrcReg, bool isKill,
                                        int FrameIndex,
                                        const TargetRegisterClass *RC,
                                        Register VReg,
                                        MachineInstr::MIFlag Flags) const {
  DebugLoc DL;
  if (MBBI != MBB.end())
    DL = MBBI->getDebugLoc();

  MachineFunction *MF = MBB.getParent();
  MachineFrameInfo &MFI = MF->getFrameInfo();
  MachineMemOperand *MMO = MF->getMachineMemOperand(
      MachinePointerInfo::getFixedStack(*MF, FrameIndex),
      MachineMemOperand::MOStore, MFI.getObjectSize(FrameIndex),
      MFI.getObjectAlign(FrameIndex));

  unsigned Opc = 0;
  if (IA64::GRRegClass.hasSubClassEq(RC)) {
    auto *IA64MFI = MF->getInfo<IA64MachineFunctionInfo>();
    bool IsSpec = IA64MFI->isSpeculativeSpillFI(FrameIndex) ||
                  isPotentiallySpeculativeGR(*MF, SrcReg) ||
                  (VReg.isValid() && isPotentiallySpeculativeGR(*MF, VReg));
    if (IsSpec) {
      Opc = IA64::PSEUDO_ST8_SPILL_FI;
      IA64MFI->markSpeculativeSpillFI(FrameIndex);
      IA64MFI->setNeedsUnatSave(true);
      IA64MFI->setHasBodyUnatSpill(true);
    } else {
      Opc = IA64::PSEUDO_ST8_FI;
    }
  } else if (IA64::FRRegClass.hasSubClassEq(RC))
    Opc = IA64::PSEUDO_STF_SPILL_FI;
  else if (IA64::BRRegClass.hasSubClassEq(RC))
    Opc = IA64::PSEUDO_STBR_FI;
  else if (IA64::PRRegClass.hasSubClassEq(RC))
    Opc = IA64::PSEUDO_STPR_FI;
  else
    llvm_unreachable("Unsupported register class in storeRegToStackSlot");

  BuildMI(MBB, MBBI, DL, get(Opc))
      .addReg(SrcReg, getKillRegState(isKill))
      .addFrameIndex(FrameIndex)
      .addImm(0)
      .addMemOperand(MMO)
      .setMIFlag(Flags);
}

void IA64InstrInfo::loadRegFromStackSlot(MachineBasicBlock &MBB,
                                         MachineBasicBlock::iterator MBBI,
                                         Register DestReg, int FrameIndex,
                                         const TargetRegisterClass *RC,
                                         Register VReg, unsigned SubReg,
                                         MachineInstr::MIFlag Flags) const {
  DebugLoc DL;
  if (MBBI != MBB.end())
    DL = MBBI->getDebugLoc();

  MachineFunction *MF = MBB.getParent();
  MachineFrameInfo &MFI = MF->getFrameInfo();
  MachineMemOperand *MMO = MF->getMachineMemOperand(
      MachinePointerInfo::getFixedStack(*MF, FrameIndex),
      MachineMemOperand::MOLoad, MFI.getObjectSize(FrameIndex),
      MFI.getObjectAlign(FrameIndex));

  unsigned Opc = 0;
  if (IA64::GRRegClass.hasSubClassEq(RC)) {
    auto *IA64MFI = MF->getInfo<IA64MachineFunctionInfo>();
    bool IsSpec = IA64MFI->isSpeculativeSpillFI(FrameIndex) ||
                  doesVRegFeedChkS(*MF, DestReg) ||
                  (VReg.isValid() && isPotentiallySpeculativeGR(*MF, VReg)) ||
                  (DestReg.isPhysical() && functionHasControlSpecGRLoad(*MF));
    if (IsSpec) {
      Opc = IA64::PSEUDO_LD8_FILL_FI;
      IA64MFI->markSpeculativeSpillFI(FrameIndex);
      IA64MFI->setNeedsUnatSave(true);
      IA64MFI->setHasBodyUnatSpill(true);
    } else {
      Opc = IA64::PSEUDO_LD8_FI;
    }
  } else if (IA64::FRRegClass.hasSubClassEq(RC))
    Opc = IA64::PSEUDO_LDF_FILL_FI;
  else if (IA64::BRRegClass.hasSubClassEq(RC))
    Opc = IA64::PSEUDO_LDBR_FI;
  else if (IA64::PRRegClass.hasSubClassEq(RC))
    Opc = IA64::PSEUDO_LDPR_FI;
  else
    llvm_unreachable("Unsupported register class in loadRegFromStackSlot");

  BuildMI(MBB, MBBI, DL, get(Opc), DestReg)
      .addFrameIndex(FrameIndex)
      .addImm(0)
      .addMemOperand(MMO)
      .setMIFlag(Flags);
}

static bool instrKillsPhysReg(const MachineInstr &MI, MCRegister Reg) {
  for (const MachineOperand &MO : MI.operands()) {
    if (MO.isReg() && MO.isUse() && MO.isKill() && MO.getReg() == Reg)
      return true;
  }
  return false;
}

static unsigned countNonDebugNonBranchInsts(const MachineBasicBlock &MBB) {
  unsigned Count = 0;
  for (const MachineInstr &MI : MBB) {
    if (!MI.isDebugInstr() && !MI.isMetaInstruction() && !MI.isBranch())
      ++Count;
  }
  return Count;
}

bool IA64InstrInfo::isDualComplementCompare(const MachineInstr &MI) {
  if (!IA64::isDualComplementCompare(MI.getDesc().TSFlags))
    return false;
  if (MI.getDesc().getNumDefs() < 2 || MI.getNumOperands() < 2)
    return false;
  // Require unconditional execution (qp == p0): a predicated .unc compare
  // writes (0, 0) when qp == 0, so its outputs are mutex but not logical
  // complements.
  int PIdx = MI.findFirstPredOperandIdx();
  if (PIdx == -1 || !MI.getOperand(PIdx).isReg() ||
      MI.getOperand(PIdx).getReg() != IA64::P0)
    return false;
  const MachineOperand &Op0 = MI.getOperand(0);
  const MachineOperand &Op1 = MI.getOperand(1);
  return Op0.isReg() && Op0.isDef() && Op1.isReg() && Op1.isDef();
}

bool IA64InstrInfo::instrClobbersPredReg(const MachineInstr &MI,
                                         MCRegister PReg,
                                         const TargetRegisterInfo *TRI) {
  if (PReg < IA64::P1 || PReg > IA64::P63)
    return false;
  if (MI.isInlineAsm())
    return true;

  unsigned Opc = MI.getOpcode();
  if (Opc == IA64::MOV_TO_PR) {
    if (MI.getNumOperands() < 2 || !MI.getOperand(1).isImm())
      return true;
    uint64_t Mask = static_cast<uint64_t>(MI.getOperand(1).getImm()) & 0x1FFFFULL;
    unsigned Idx = PReg - IA64::P0;
    return (Idx <= 15) ? ((Mask & (1ULL << Idx)) != 0)
                       : ((Mask & (1ULL << 16)) != 0);
  }
  if (Opc == IA64::MOV_TO_PR_ROT ||
      IA64::isModSchedBranch(MI.getDesc().TSFlags) ||
      Opc == IA64::CLRRRB || Opc == IA64::CLRRRB_PR)
    return PReg >= IA64::P16 && PReg <= IA64::P63;
  if (Opc == IA64::RFI)
    return true;
  if (Opc == IA64::PSEUDO_PR_RESTORE)
    return (PReg >= IA64::P1 && PReg <= IA64::P5) ||
           (PReg >= IA64::P16 && PReg <= IA64::P63);
  if (Opc == IA64::PSEUDO_SETREG && MI.getNumOperands() >= 1 &&
      MI.getOperand(0).isImm() && MI.getOperand(0).getImm() == 768)
    return true;

  for (const MachineOperand &MO : MI.operands()) {
    if (MO.isReg() && MO.isDef() && MO.getReg().isPhysical() &&
        TRI->regsOverlap(MO.getReg(), PReg))
      return true;
    if (MO.isRegMask() && MO.clobbersPhysReg(PReg))
      return true;
  }
  return false;
}

static bool parseAnalyzableBranch(const MachineInstr &MI,
                                  MachineBasicBlock *&Target,
                                  Register &PredReg, bool &IsCounted) {
  IsCounted = false;
  unsigned Opc = MI.getOpcode();
  if (Opc == IA64::PSEUDO_BR) {
    if (!MI.getOperand(0).isMBB())
      return false;
    Target = MI.getOperand(0).getMBB();
    PredReg = IA64::P0;
    return true;
  }
  if (Opc == IA64::PSEUDO_BR_COND) {
    if (!MI.getOperand(0).isReg() || !MI.getOperand(1).isMBB())
      return false;
    PredReg = MI.getOperand(0).getReg();
    Target = MI.getOperand(1).getMBB();
    return true;
  }
  if (Opc == IA64::BR_UNCOND_SPTK_FEW || Opc == IA64::BR_UNCOND_SPTK_MANY) {
    if (!MI.getOperand(0).isMBB())
      return false;
    Target = MI.getOperand(0).getMBB();
    PredReg = IA64::P0;
    return true;
  }
  if (IA64::isDirectBrCond(MI.getDesc().TSFlags)) {
    if (!MI.getOperand(0).isMBB() || !MI.getOperand(1).isReg())
      return false;
    Target = MI.getOperand(0).getMBB();
    PredReg = MI.getOperand(1).getReg();
    return true;
  }
  if (IA64::isCountedBranch(MI.getDesc().TSFlags)) {
    if (MI.getNumOperands() < 1 || !MI.getOperand(0).isMBB())
      return false;
    Target = MI.getOperand(0).getMBB();
    PredReg = Register();
    IsCounted = true;
    return true;
  }
  return false;
}

bool IA64InstrInfo::analyzeBranch(MachineBasicBlock &MBB,
                                  MachineBasicBlock *&TBB,
                                  MachineBasicBlock *&FBB,
                                  SmallVectorImpl<MachineOperand> &Cond,
                                  bool AllowModify) const {
  TBB = nullptr;
  FBB = nullptr;
  Cond.clear();

  MachineBasicBlock::iterator I = MBB.getLastNonDebugInstr();
  if (I == MBB.end() || !isUnpredicatedTerminator(*I)) {
    // Could still end in a predicated direct branch (which is not an
    // unpredicated terminator). Check if the last non-debug instr is a
    // terminator at all.
    if (I == MBB.end() || !I->isTerminator())
      return false;
  }

  // Collect all trailing terminators in reverse order.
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

  // Process terminators in program order.
  std::reverse(Terms.begin(), Terms.end());

  MachineInstr *UncondBr = nullptr;
  MachineInstr *CondBr = nullptr;

  for (unsigned Idx = 0, E = Terms.size(); Idx < E; ++Idx) {
    MachineInstr *MI = Terms[Idx];
    MachineBasicBlock *Target = nullptr;
    Register PredReg;
    bool IsCounted = false;
    if (!parseAnalyzableBranch(*MI, Target, PredReg, IsCounted))
      return true;

    if (IsCounted) {
      // Expose single-block counted loops to MachinePipeliner. Their backedge
      // cannot become a layout fallthrough, so generic branch folding cannot
      // discard the ar.lc decrement. Keep other counted branches opaque,
      // independently of layout: testing isLayoutSuccessor here makes branch
      // analysis inconsistent when MachineBlockPlacement reorders blocks.
      if (CondBr || Target != &MBB || MBB.succ_size() != 2)
        return true;
      CondBr = MI;
      TBB = Target;
      Cond.push_back(MachineOperand::CreateImm(MI->getOpcode()));
      Cond.push_back(MachineOperand::CreateReg(IA64::AR65, /*isDef=*/false));
      continue;
    }

    bool IsUncond = (PredReg == IA64::P0);
    if (IsUncond) {
      if (AllowModify && Idx + 1 < E) {
        // Delete dead instructions following an unconditional branch.
        for (unsigned J = Idx + 1; J < E; ++J)
          Terms[J]->eraseFromParent();
        Terms.resize(Idx + 1);
        E = Terms.size();
      } else if (Idx + 1 < E) {
        return true;
      }

      if (AllowModify && MBB.isLayoutSuccessor(Target)) {
        MI->eraseFromParent();
        return false;
      }

      UncondBr = MI;
      if (CondBr)
        FBB = Target;
      else
        TBB = Target;
      break;
    }

    // Conditional branch.
    if (CondBr)
      return true; // Multiple conditional branches.
    CondBr = MI;
    TBB = Target;

    // Post-RA, discover a live, unmodified complementary predicate pF from the
    // defining unconditional dual-predicate compare in MBB so
    // reverseBranchCondition() can invert branches and IfConverter can form
    // zero-overhead dual-predicate diamonds.
    // Always emit a fixed-arity 2-operand condition `{pT, pF_or_P0}` (where P0
    // denotes no known complement) so iterative IfConverter predicate
    // concatenation (`BBI.Predicate.append(Cond)`) is never ambiguous.
    Register CompPredReg = IA64::P0;
    if (PredReg.isPhysical() && MBB.getParent()->getProperties().hasNoVRegs()) {
      MCRegister PReg = PredReg.asMCReg();
      auto It = CondBr->getIterator();
      MCRegister ChainComp;
      SmallPtrSet<const MachineInstr *, 4> ChainParCmps;
      while (It != MBB.begin()) {
        --It;
        if (It->isDebugInstr() || It->isMetaInstruction())
          continue;
        if (!instrClobbersPredReg(*It, PReg, &RI))
          continue;
        // Recognize a parallel `.or.andcm` reduction chain updating (PReg,
        // Comp) or (Comp, PReg) anchored by an unpredicated dual-complement
        // compare: because `.or.andcm` (even when predicated) sets Op0=1,
        // Op1=0 when active+true and leaves both unchanged otherwise,
        // {Op0, Op1} remains an exact complement pair regardless of which
        // output the branch tests.
        if (IA64::getParallelCmpKind(It->getDesc().TSFlags) ==
                IA64::ParCmpOrAndCm &&
            It->getNumOperands() >= 2 &&
            It->getOperand(0).isReg() && It->getOperand(1).isReg() &&
            It->getOperand(0).getReg().isPhysical() &&
            It->getOperand(1).getReg().isPhysical()) {
          MCRegister Op0Reg = It->getOperand(0).getReg().asMCReg();
          MCRegister Op1Reg = It->getOperand(1).getReg().asMCReg();
          MCRegister Comp;
          bool MainDead = false;
          bool CompDead = false;
          if (Op0Reg == PReg) {
            Comp = Op1Reg;
            MainDead = It->getOperand(0).isDead();
            CompDead = It->getOperand(1).isDead();
          } else if (Op1Reg == PReg) {
            Comp = Op0Reg;
            MainDead = It->getOperand(1).isDead();
            CompDead = It->getOperand(0).isDead();
          }
          if (!MainDead && !CompDead && Comp >= IA64::P1 && Comp <= IA64::P63 &&
              Comp != PReg && (!ChainComp || ChainComp == Comp)) {
            ChainComp = Comp;
            ChainParCmps.insert(&*It);
            continue;
          }
          break;
        }
        if (isDualComplementCompare(*It)) {
          const MachineOperand &Op0 = It->getOperand(0);
          const MachineOperand &Op1 = It->getOperand(1);
          const MachineOperand *MainOp = nullptr;
          const MachineOperand *CompOp = nullptr;
          if (Op0.getReg() == PReg) {
            MainOp = &Op0;
            CompOp = &Op1;
          } else if (Op1.getReg() == PReg) {
            MainOp = &Op1;
            CompOp = &Op0;
          }
          if (MainOp && !MainOp->isDead() && CompOp && !CompOp->isDead() &&
              CompOp->getReg().isPhysical()) {
            MCRegister CompReg = CompOp->getReg().asMCReg();
            if (CompReg >= IA64::P1 && CompReg <= IA64::P63 &&
                CompReg != PReg && (!ChainComp || ChainComp == CompReg)) {
              bool CompClean = true;
              for (auto Fwd = std::next(MachineBasicBlock::iterator(*It)),
                        End = MBB.end();
                   Fwd != End; ++Fwd) {
                if (Fwd->isKill() && Fwd->readsRegister(CompReg, &RI)) {
                  CompClean = false;
                  break;
                }
                if (Fwd->isDebugInstr() || Fwd->isMetaInstruction())
                  continue;
                if (ChainParCmps.contains(&*Fwd))
                  continue;
                if (instrClobbersPredReg(*Fwd, CompReg, &RI) ||
                    instrKillsPhysReg(*Fwd, CompReg)) {
                  CompClean = false;
                  break;
                }
              }
              if (CompClean)
                CompPredReg = CompReg;
            }
          }
        }
        break;
      }
    }
    Cond.push_back(MachineOperand::CreateReg(PredReg, /*isDef=*/false));
    Cond.push_back(MachineOperand::CreateReg(CompPredReg, /*isDef=*/false));
  }

  (void)UncondBr;
  return false;
}

unsigned IA64InstrInfo::insertBranch(MachineBasicBlock &MBB,
                                     MachineBasicBlock *TBB,
                                     MachineBasicBlock *FBB,
                                     ArrayRef<MachineOperand> Cond,
                                     const DebugLoc &DL,
                                     int *BytesAdded) const {
  assert(TBB && "insertBranch must not be told to insert a fallthrough");
  assert(Cond.size() <= 2 && "IA-64 branch conditions have at most 2 operands");

  const IA64MachineFunctionInfo *IA64MFI =
      MBB.getParent()->getInfo<IA64MachineFunctionInfo>();
  bool PostExpand = IA64MFI && IA64MFI->getExpandedPseudos();

  unsigned Count = 0;
  if (Cond.empty()) {
    assert(!FBB && "Unconditional branch cannot have FBB");
    if (PostExpand)
      BuildMI(&MBB, DL, get(IA64::BR_UNCOND_SPTK_FEW)).addMBB(TBB);
    else
      BuildMI(&MBB, DL, get(IA64::PSEUDO_BR)).addMBB(TBB);
    Count = 1;
  } else if (Cond.size() == 2 && Cond[0].isImm() && Cond[1].isReg() &&
             Cond[1].getReg() == IA64::AR65) {
    BuildMI(&MBB, DL, get(static_cast<unsigned>(Cond[0].getImm()))).addMBB(TBB);
    Count = 1;
    if (FBB) {
      if (PostExpand)
        BuildMI(&MBB, DL, get(IA64::BR_UNCOND_SPTK_FEW)).addMBB(FBB);
      else
        BuildMI(&MBB, DL, get(IA64::PSEUDO_BR)).addMBB(FBB);
      Count = 2;
    }
  } else {
    Register CondReg = Cond[0].getReg();
    if (PostExpand)
      BuildMI(&MBB, DL, get(IA64::BR_COND_SPTK_FEW))
          .addMBB(TBB)
          .addReg(CondReg);
    else
      BuildMI(&MBB, DL, get(IA64::PSEUDO_BR_COND))
          .addReg(CondReg)
          .addMBB(TBB);
    // If a newly inserted conditional branch reads a physical predicate whose
    // defining instruction in MBB was previously marked dead (e.g., after
    // branch reversal on a `.or.andcm` pair), clear the dead flag so liveness
    // remains valid for MachineVerifier.
    if (CondReg.isPhysical() && CondReg != IA64::P0) {
      auto BrIt = std::prev(MBB.end());
      for (auto It = BrIt; It != MBB.begin();) {
        --It;
        if (It->isDebugInstr() || It->isMetaInstruction())
          continue;
        bool ClearedDef = false;
        for (MachineOperand &MO : It->operands()) {
          if (!MO.isReg() || MO.getReg() != CondReg)
            continue;
          if (MO.isDef()) {
            MO.setIsDead(false);
            ClearedDef = true;
          } else if (MO.isUse() && MO.isKill()) {
            MO.setIsKill(false);
          }
        }
        bool IsParUpdate =
            IA64::getParallelCmpKind(It->getDesc().TSFlags) != IA64::ParCmpNone;
        if (!IsParUpdate &&
            (ClearedDef || instrClobbersPredReg(*It, CondReg.asMCReg(), &RI)))
          break;
      }
    }
    Count = 1;
    if (FBB) {
      if (PostExpand)
        BuildMI(&MBB, DL, get(IA64::BR_UNCOND_SPTK_FEW)).addMBB(FBB);
      else
        BuildMI(&MBB, DL, get(IA64::PSEUDO_BR)).addMBB(FBB);
      Count = 2;
    }
  }

  if (BytesAdded)
    *BytesAdded = static_cast<int>(Count * 16);
  return Count;
}

unsigned IA64InstrInfo::removeBranch(MachineBasicBlock &MBB,
                                     int *BytesRemoved) const {
  MachineBasicBlock::iterator I = MBB.end();
  unsigned Count = 0;

  while (I != MBB.begin()) {
    --I;
    if (I->isDebugInstr())
      continue;
    MachineBasicBlock *Target = nullptr;
    Register PredReg;
    bool IsCounted = false;
    if (!parseAnalyzableBranch(*I, Target, PredReg, IsCounted))
      break;
    I->eraseFromParent();
    I = MBB.end();
    ++Count;
  }

  if (BytesRemoved)
    *BytesRemoved = static_cast<int>(Count * 16);
  return Count;
}

bool IA64InstrInfo::reverseBranchCondition(
    SmallVectorImpl<MachineOperand> &Cond) const {
  // When analyzeBranch() attached a live complementary predicate pair
  // {pT, pF} from an unconditional dual-predicate compare, reversing simply
  // swaps Cond[0] and Cond[1].
  if (Cond.size() == 2 && Cond[0].isReg() && Cond[1].isReg() &&
      Cond[0].getReg() != IA64::P0 && Cond[1].getReg() != IA64::P0 &&
      Cond[0].getReg() != Cond[1].getReg()) {
    std::swap(Cond[0], Cond[1]);
    return false;
  }
  return true;
}

bool IA64InstrInfo::isPredicated(const MachineInstr &MI) const {
  if (MI.isPseudo()) {
    unsigned Opc = MI.getOpcode();
    if (Opc == IA64::PSEUDO_BR_COND || Opc == IA64::PSEUDO_RET_PRED)
      return MI.getNumOperands() >= 1 && MI.getOperand(0).isReg() &&
             MI.getOperand(0).getReg() != IA64::P0;
    if (Opc == IA64::PSEUDO_CALL_DIRECT_PRED ||
        Opc == IA64::PSEUDO_CALL_LONG_PRED)
      return MI.getNumOperands() >= 2 && MI.getOperand(1).isReg() &&
             MI.getOperand(1).getReg() != IA64::P0;
    if (!isChkSPseudoOpc(Opc) && !isLdCPseudoOpc(Opc) &&
        Opc != IA64::PSEUDO_LDFP && Opc != IA64::PSEUDO_LDFP_INC)
      return false;
  }
  if (MI.isBundle() || MI.isInlineAsm() || MI.isMetaInstruction() ||
      MI.isDebugInstr())
    return false;
  if (!IA64::isPredicated(MI.getDesc().TSFlags))
    return false;
  int PIdx = MI.findFirstPredOperandIdx();
  if (PIdx == -1)
    return false;
  const MachineOperand &Op = MI.getOperand(PIdx);
  return Op.isReg() && Op.getReg() != IA64::P0;
}

bool IA64InstrInfo::isCallPredicable(const MachineInstr &MI) const {
  unsigned Opc = MI.getOpcode();
  if (Opc != IA64::PSEUDO_CALL_DIRECT && Opc != IA64::PSEUDO_CALL_LONG)
    return false;
  if (MI.getFlag(MachineInstr::FrameSetup) ||
      MI.getFlag(MachineInstr::FrameDestroy))
    return false;
  const MachineBasicBlock *MBB = MI.getParent();
  if (!MBB)
    return false;
  for (const MachineBasicBlock *Succ : MBB->successors()) {
    if (Succ->isEHPad())
      return false;
  }
  // Require a standard call-preserved regmask preserving sp and all
  // callee-saved predicates (p1..p5, p16..p63); reject noreturn / custom
  // regmasks that clobber preserved predicates.
  bool HasPreservingMask = false;
  for (const MachineOperand &MO : MI.operands()) {
    if (MO.isRegMask()) {
      if (MO.clobbersPhysReg(IA64::R12))
        return false;
      for (unsigned P = IA64::P1; P <= IA64::P5; ++P)
        if (MO.clobbersPhysReg(P))
          return false;
      for (unsigned P = IA64::P16; P <= IA64::P63; ++P)
        if (MO.clobbersPhysReg(P))
          return false;
      HasPreservingMask = true;
    }
  }
  return HasPreservingMask;
}

bool IA64InstrInfo::isPredRegCalleeSaved(const MachineFunction &MF,
                                         MCRegister PReg) const {
  if (!((PReg >= IA64::P1 && PReg <= IA64::P5) ||
        (PReg >= IA64::P16 && PReg <= IA64::P63)))
    return false;
  if (MF.getRegInfo().isReserved(PReg))
    return false;
  const MachineFrameInfo &MFI = MF.getFrameInfo();
  if (!MFI.isCalleeSavedInfoValid() || !MFI.getSavePoints().empty())
    return false;
  const auto *IA64MFI = MF.getInfo<IA64MachineFunctionInfo>();
  if (!IA64MFI || !IA64MFI->getNeedsPrSave())
    return false;
  // Require PReg to be explicitly recorded in CalleeSavedInfo so it is already
  // saved/restored by the function prologue/epilogue and non-pristine.
  return llvm::any_of(MFI.getCalleeSavedInfo(), [&](const CalleeSavedInfo &CS) {
    return CS.getReg() == PReg;
  });
}

ArrayRef<MCPhysReg> IA64InstrInfo::getScratchPredicatePool() const {
  static constexpr MCPhysReg ScratchPreds[] = {
      IA64::P6,  IA64::P7,  IA64::P8,  IA64::P9,  IA64::P10,
      IA64::P11, IA64::P12, IA64::P13, IA64::P14, IA64::P15};
  return ScratchPreds;
}

namespace {

struct ParOrAndCmSpec {
  unsigned NewOpc = 0;
  SmallVector<MachineOperand, 2> SrcOps;
};

static bool classifyParallelCmpSpec(const MachineInstr &CmpMI,
                                    MCRegister CondPred,
                                    IA64::ParallelCmpKind Kind,
                                    ParOrAndCmSpec &Out,
                                    bool InvertCond = false) {
  if (Kind != IA64::ParCmpOrAndCm && Kind != IA64::ParCmpOr &&
      Kind != IA64::ParCmpAnd)
    return false;
  if (CmpMI.isPseudo() || !CmpMI.isCompare() || CmpMI.getNumOperands() < 4)
    return false;
  if (!CmpMI.getOperand(0).isReg() || !CmpMI.getOperand(1).isReg())
    return false;
  Register P0Reg = CmpMI.getOperand(0).getReg();
  Register P1Reg = CmpMI.getOperand(1).getReg();
  bool BranchOnOp0 = false;
  if (P0Reg == CondPred)
    BranchOnOp0 = true;
  else if (P1Reg == CondPred)
    BranchOnOp0 = false;
  else
    return false;
  if (InvertCond)
    BranchOnOp0 = !BranchOnOp0;

  // Map {ParCmpAnd, ParCmpOr, ParCmpOrAndCm} to table column 0/1/2.
  const unsigned KCol =
      (Kind == IA64::ParCmpAnd) ? 0u : (Kind == IA64::ParCmpOr ? 1u : 2u);

  auto copyCleanOp = [](const MachineOperand &MO) -> MachineOperand {
    if (MO.isReg())
      return MachineOperand::CreateReg(MO.getReg(), /*isDef=*/false,
                                       /*isImp=*/false, /*isKill=*/false,
                                       /*isDead=*/false,
                                       /*isUndef=*/MO.isUndef(),
                                       /*isEarlyClobber=*/false,
                                       /*SubReg=*/0, /*isDebug=*/false,
                                       /*isInternalRead=*/false,
                                       /*isRenamable=*/MO.isRenamable());
    return MO;
  };

  unsigned Opc = CmpMI.getOpcode();
  switch (Opc) {
  case IA64::CMP_EQ:
  case IA64::CMP_EQ_UNC:
  case IA64::CMP4_EQ:
  case IA64::CMP4_EQ_UNC: {
    const bool Is32 = (Opc == IA64::CMP4_EQ || Opc == IA64::CMP4_EQ_UNC);
    if (!CmpMI.getOperand(2).isReg() || !CmpMI.getOperand(3).isReg())
      return false;
    static constexpr unsigned EqRR[2][2][3] = {
        {{IA64::CMP_NE_AND, IA64::CMP_NE_OR, IA64::CMP_NE_OR_ANDCM},
         {IA64::CMP_EQ_AND, IA64::CMP_EQ_OR, IA64::CMP_EQ_OR_ANDCM}},
        {{IA64::CMP4_NE_AND, IA64::CMP4_NE_OR, IA64::CMP4_NE_OR_ANDCM},
         {IA64::CMP4_EQ_AND, IA64::CMP4_EQ_OR, IA64::CMP4_EQ_OR_ANDCM}},
    };
    Out.NewOpc = EqRR[Is32][BranchOnOp0][KCol];
    Out.SrcOps.push_back(copyCleanOp(CmpMI.getOperand(2)));
    Out.SrcOps.push_back(copyCleanOp(CmpMI.getOperand(3)));
    return true;
  }
  case IA64::CMP_EQ_IMM:
  case IA64::CMP_EQ_UNC_IMM:
  case IA64::CMP4_EQ_IMM:
  case IA64::CMP4_EQ_UNC_IMM: {
    const bool Is32 =
        (Opc == IA64::CMP4_EQ_IMM || Opc == IA64::CMP4_EQ_UNC_IMM);
    if (!CmpMI.getOperand(2).isImm() || !CmpMI.getOperand(3).isReg())
      return false;
    static constexpr unsigned EqImm[2][2][3] = {
        {{IA64::CMP_NE_AND_IMM, IA64::CMP_NE_OR_IMM, IA64::CMP_NE_OR_ANDCM_IMM},
         {IA64::CMP_EQ_AND_IMM, IA64::CMP_EQ_OR_IMM, IA64::CMP_EQ_OR_ANDCM_IMM}},
        {{IA64::CMP4_NE_AND_IMM, IA64::CMP4_NE_OR_IMM,
          IA64::CMP4_NE_OR_ANDCM_IMM},
         {IA64::CMP4_EQ_AND_IMM, IA64::CMP4_EQ_OR_IMM,
          IA64::CMP4_EQ_OR_ANDCM_IMM}},
    };
    Out.NewOpc = EqImm[Is32][BranchOnOp0][KCol];
    Out.SrcOps.push_back(copyCleanOp(CmpMI.getOperand(2)));
    Out.SrcOps.push_back(copyCleanOp(CmpMI.getOperand(3)));
    return true;
  }
  case IA64::CMP_LT:
  case IA64::CMP_LT_UNC:
  case IA64::CMP4_LT:
  case IA64::CMP4_LT_UNC: {
    const bool Is32 = (Opc == IA64::CMP4_LT || Opc == IA64::CMP4_LT_UNC);
    if (!CmpMI.getOperand(2).isReg() || !CmpMI.getOperand(3).isReg())
      return false;
    // Rel: 0=LT (0<r), 1=GE (0>=r), 2=GT (0>r), 3=LE (0<=r).
    static constexpr unsigned ZOpcs[2][4][3] = {
        {{IA64::CMP_LT_AND_Z, IA64::CMP_LT_OR_Z, IA64::CMP_LT_OR_ANDCM_Z},
         {IA64::CMP_GE_AND_Z, IA64::CMP_GE_OR_Z, IA64::CMP_GE_OR_ANDCM_Z},
         {IA64::CMP_GT_AND_Z, IA64::CMP_GT_OR_Z, IA64::CMP_GT_OR_ANDCM_Z},
         {IA64::CMP_LE_AND_Z, IA64::CMP_LE_OR_Z, IA64::CMP_LE_OR_ANDCM_Z}},
        {{IA64::CMP4_LT_AND_Z, IA64::CMP4_LT_OR_Z, IA64::CMP4_LT_OR_ANDCM_Z},
         {IA64::CMP4_GE_AND_Z, IA64::CMP4_GE_OR_Z, IA64::CMP4_GE_OR_ANDCM_Z},
         {IA64::CMP4_GT_AND_Z, IA64::CMP4_GT_OR_Z, IA64::CMP4_GT_OR_ANDCM_Z},
         {IA64::CMP4_LE_AND_Z, IA64::CMP4_LE_OR_Z, IA64::CMP4_LE_OR_ANDCM_Z}},
    };
    if (CmpMI.getOperand(2).getReg() == IA64::R0) {
      // p0 = (0 < r3), p1 = (0 >= r3).
      Out.NewOpc = ZOpcs[Is32][BranchOnOp0 ? 0 : 1][KCol];
      Out.SrcOps.push_back(copyCleanOp(CmpMI.getOperand(3)));
      return true;
    }
    if (CmpMI.getOperand(3).getReg() == IA64::R0) {
      // p0 = (r2 < 0) = (0 > r2), p1 = (r2 >= 0) = (0 <= r2).
      Out.NewOpc = ZOpcs[Is32][BranchOnOp0 ? 2 : 3][KCol];
      Out.SrcOps.push_back(copyCleanOp(CmpMI.getOperand(2)));
      return true;
    }
    return false;
  }
  case IA64::CMP_LT_IMM:
  case IA64::CMP_LT_UNC_IMM:
  case IA64::CMP4_LT_IMM:
  case IA64::CMP4_LT_UNC_IMM: {
    const bool Is32 =
        (Opc == IA64::CMP4_LT_IMM || Opc == IA64::CMP4_LT_UNC_IMM);
    if (!CmpMI.getOperand(2).isImm() || !CmpMI.getOperand(3).isReg())
      return false;
    static constexpr unsigned ZOpcs[2][4][3] = {
        {{IA64::CMP_LT_AND_Z, IA64::CMP_LT_OR_Z, IA64::CMP_LT_OR_ANDCM_Z},
         {IA64::CMP_GE_AND_Z, IA64::CMP_GE_OR_Z, IA64::CMP_GE_OR_ANDCM_Z},
         {IA64::CMP_GT_AND_Z, IA64::CMP_GT_OR_Z, IA64::CMP_GT_OR_ANDCM_Z},
         {IA64::CMP_LE_AND_Z, IA64::CMP_LE_OR_Z, IA64::CMP_LE_OR_ANDCM_Z}},
        {{IA64::CMP4_LT_AND_Z, IA64::CMP4_LT_OR_Z, IA64::CMP4_LT_OR_ANDCM_Z},
         {IA64::CMP4_GE_AND_Z, IA64::CMP4_GE_OR_Z, IA64::CMP4_GE_OR_ANDCM_Z},
         {IA64::CMP4_GT_AND_Z, IA64::CMP4_GT_OR_Z, IA64::CMP4_GT_OR_ANDCM_Z},
         {IA64::CMP4_LE_AND_Z, IA64::CMP4_LE_OR_Z, IA64::CMP4_LE_OR_ANDCM_Z}},
    };
    int64_t Imm = CmpMI.getOperand(2).getImm();
    if (Imm == 0) {
      Out.NewOpc = ZOpcs[Is32][BranchOnOp0 ? 0 : 1][KCol];
      Out.SrcOps.push_back(copyCleanOp(CmpMI.getOperand(3)));
      return true;
    }
    if (Imm == -1) {
      // p0 = (-1 < r3) = (0 <= r3), p1 = (-1 >= r3) = (0 > r3).
      Out.NewOpc = ZOpcs[Is32][BranchOnOp0 ? 3 : 2][KCol];
      Out.SrcOps.push_back(copyCleanOp(CmpMI.getOperand(3)));
      return true;
    }
    return false;
  }
  case IA64::CMP_LTU:
  case IA64::CMP_LTU_UNC:
  case IA64::CMP4_LTU:
  case IA64::CMP4_LTU_UNC:
  case IA64::CMP_LTU_IMM:
  case IA64::CMP_LTU_UNC_IMM:
  case IA64::CMP4_LTU_IMM:
  case IA64::CMP4_LTU_UNC_IMM: {
    const bool Is32 = (Opc == IA64::CMP4_LTU || Opc == IA64::CMP4_LTU_UNC ||
                       Opc == IA64::CMP4_LTU_IMM ||
                       Opc == IA64::CMP4_LTU_UNC_IMM);
    bool Op2IsZero =
        (CmpMI.getOperand(2).isReg() &&
         CmpMI.getOperand(2).getReg() == IA64::R0) ||
        (CmpMI.getOperand(2).isImm() && CmpMI.getOperand(2).getImm() == 0);
    if (!Op2IsZero || !CmpMI.getOperand(3).isReg())
      return false;
    // 0 <_u r3 <=> r3 != 0; 0 >=_u r3 <=> r3 == 0.
    static constexpr unsigned EqRR[2][2][3] = {
        {{IA64::CMP_EQ_AND, IA64::CMP_EQ_OR, IA64::CMP_EQ_OR_ANDCM},
         {IA64::CMP_NE_AND, IA64::CMP_NE_OR, IA64::CMP_NE_OR_ANDCM}},
        {{IA64::CMP4_EQ_AND, IA64::CMP4_EQ_OR, IA64::CMP4_EQ_OR_ANDCM},
         {IA64::CMP4_NE_AND, IA64::CMP4_NE_OR, IA64::CMP4_NE_OR_ANDCM}},
    };
    Out.NewOpc = EqRR[Is32][BranchOnOp0][KCol];
    Out.SrcOps.push_back(MachineOperand::CreateReg(IA64::R0, /*isDef=*/false));
    Out.SrcOps.push_back(copyCleanOp(CmpMI.getOperand(3)));
    return true;
  }
  case IA64::TBIT_Z:
  case IA64::TBIT_Z_UNC: {
    if (!CmpMI.getOperand(2).isReg() || !CmpMI.getOperand(3).isImm())
      return false;
    static constexpr unsigned TBitOpcs[2][3] = {
        {IA64::TBIT_NZ_AND, IA64::TBIT_NZ_OR, IA64::TBIT_NZ_OR_ANDCM},
        {IA64::TBIT_Z_AND, IA64::TBIT_Z_OR, IA64::TBIT_Z_OR_ANDCM},
    };
    Out.NewOpc = TBitOpcs[BranchOnOp0][KCol];
    Out.SrcOps.push_back(copyCleanOp(CmpMI.getOperand(2)));
    Out.SrcOps.push_back(copyCleanOp(CmpMI.getOperand(3)));
    return true;
  }
  case IA64::TNAT_Z:
  case IA64::TNAT_Z_UNC: {
    if (!CmpMI.getOperand(2).isReg())
      return false;
    static constexpr unsigned TNatOpcs[2][3] = {
        {IA64::TNAT_NZ_AND, IA64::TNAT_NZ_OR, IA64::TNAT_NZ_OR_ANDCM},
        {IA64::TNAT_Z_AND, IA64::TNAT_Z_OR, IA64::TNAT_Z_OR_ANDCM},
    };
    Out.NewOpc = TNatOpcs[BranchOnOp0][KCol];
    Out.SrcOps.push_back(copyCleanOp(CmpMI.getOperand(2)));
    return true;
  }
  default:
    return false;
  }
}

} // end anonymous namespace

bool IA64InstrInfo::canFoldToParallelCmp(const MachineInstr &CmpMI,
                                         MCRegister CondPred, bool InvertCond,
                                         IA64::ParallelCmpKind Kind) const {
  if (isPredicated(CmpMI)) {
    // Predicated `.unc` compares clear both outputs when qp == 0, so
    // `CondPred == (qp && rel)`. Folding without inversion into
    // `(qp) cmp.rel.{or,or.andcm}` preserves `pT_new = pT_old || (qp && rel)`.
    // Both inverted folding (`!(qp && rel) == !qp || !rel`) and `ParCmpAnd`
    // (no-op on qp == 0 instead of clearing to 0) are unsound and rejected.
    if (InvertCond || Kind == IA64::ParCmpAnd ||
        !IA64::isUncondPredWriter(CmpMI.getDesc().TSFlags))
      return false;
  }
  if (CondPred < IA64::P1 || CondPred > IA64::P63)
    return false;
  ParOrAndCmSpec Spec;
  return classifyParallelCmpSpec(CmpMI, CondPred, Kind, Spec, InvertCond);
}

bool IA64InstrInfo::canFoldToParallelOrAndCm(const MachineInstr &CmpMI,
                                             MCRegister CondPred,
                                             bool InvertCond) const {
  return canFoldToParallelCmp(CmpMI, CondPred, InvertCond, IA64::ParCmpOrAndCm);
}

bool IA64InstrInfo::foldToParallelCmp(MachineInstr &CmpMI, MCRegister CondPred,
                                      IA64::ParallelCmpKind Kind,
                                      MCRegister TargetTruePred,
                                      MCRegister TargetFalsePred,
                                      MCRegister QualPred,
                                      bool InvertCond) const {
  MCRegister OrigQP = IA64::P0;
  if (isPredicated(CmpMI)) {
    if (InvertCond || Kind == IA64::ParCmpAnd ||
        !IA64::isUncondPredWriter(CmpMI.getDesc().TSFlags) ||
        (QualPred.isValid() && QualPred != IA64::P0))
      return false;
    bool IsInv = false;
    Register Q = extractPredicate(CmpMI, IsInv);
    if (IsInv || !Q.isValid() || !Q.isPhysical())
      return false;
    OrigQP = Q.asMCReg();
  }
  MCRegister TrueP = TargetTruePred.isValid() ? TargetTruePred : IA64::P0;
  MCRegister FalseP = TargetFalsePred.isValid() ? TargetFalsePred : IA64::P0;
  MCRegister QP =
      (QualPred.isValid() && QualPred != IA64::P0) ? QualPred : OrigQP;
  auto isWritablePred = [](MCRegister P) {
    return P >= IA64::P1 && P <= IA64::P63;
  };
  if (TrueP != IA64::P0 && !isWritablePred(TrueP))
    return false;
  if (FalseP != IA64::P0 && !isWritablePred(FalseP))
    return false;
  if (QP != IA64::P0 && !isWritablePred(QP))
    return false;
  if (TrueP == IA64::P0 && FalseP == IA64::P0)
    return false;
  if (TrueP == FalseP)
    return false;

  ParOrAndCmSpec Spec;
  if (!classifyParallelCmpSpec(CmpMI, CondPred, Kind, Spec, InvertCond))
    return false;

  for (unsigned I = CmpMI.getNumOperands(); I > 0; --I)
    CmpMI.removeOperand(I - 1);

  CmpMI.setDesc(get(Spec.NewOpc));
  CmpMI.addOperand(MachineOperand::CreateReg(
      TrueP, /*isDef=*/true, /*isImp=*/false, /*isKill=*/false,
      /*isDead=*/(TrueP == IA64::P0)));
  CmpMI.addOperand(MachineOperand::CreateReg(
      FalseP, /*isDef=*/true, /*isImp=*/false, /*isKill=*/false,
      /*isDead=*/(FalseP == IA64::P0)));
  for (const MachineOperand &Src : Spec.SrcOps)
    CmpMI.addOperand(Src);
  CmpMI.addOperand(MachineOperand::CreateReg(QP, /*isDef=*/false));
  // Record implicit preservation uses of live target predicate(s) so liveness,
  // MachineVerifier, and MachinePredicateRenamer know parallel compares
  // conditionally preserve prior predicate values.
  if (TrueP != IA64::P0 && TrueP != QP)
    CmpMI.addOperand(MachineOperand::CreateReg(TrueP, /*isDef=*/false,
                                               /*isImp=*/true));
  if (FalseP != IA64::P0 && FalseP != QP)
    CmpMI.addOperand(MachineOperand::CreateReg(FalseP, /*isDef=*/false,
                                               /*isImp=*/true));
  return true;
}

bool IA64InstrInfo::foldToParallelOrAndCm(MachineInstr &CmpMI,
                                          MCRegister CondPred,
                                          MCRegister TargetTruePred,
                                          MCRegister TargetFalsePred,
                                          MCRegister QualPred,
                                          bool InvertCond) const {
  return foldToParallelCmp(CmpMI, CondPred, IA64::ParCmpOrAndCm, TargetTruePred,
                           TargetFalsePred, QualPred, InvertCond);
}

bool IA64InstrInfo::isParallelCmpPseudo(unsigned Opc) {
  return Opc == IA64::PSEUDO_PAR_CMP_RR || Opc == IA64::PSEUDO_PAR_CMP_IR ||
         Opc == IA64::PSEUDO_PAR_CMP_Z || Opc == IA64::PSEUDO_PAR_TBIT ||
         Opc == IA64::PSEUDO_PAR_PRED;
}

bool IA64InstrInfo::expandParallelCmpPseudo(MachineInstr &MI) const {
  unsigned PseudoOpc = MI.getOpcode();
  if (!isParallelCmpPseudo(PseudoOpc))
    return false;

  MachineBasicBlock &MBB = *MI.getParent();
  DebugLoc DL = MI.getDebugLoc();
  uint32_t MIFlags = MI.getFlags();
  const MachineOperand &DstOp = MI.getOperand(0);
  const MachineOperand &InOp = MI.getOperand(1);
  Register PReg = DstOp.getReg();
  assert(PReg.isPhysical() && PReg >= IA64::P1 && PReg <= IA64::P63 &&
         PReg == InOp.getReg() &&
         "Expected tied physical writable predicate on PSEUDO_PAR_*");

  RegState DstState = RegState::Define | getDeadRegState(DstOp.isDead()) |
                      getRenamableRegState(DstOp.isRenamable());
  RegState PresUseState = RegState::Implicit |
                          getUndefRegState(InOp.isUndef()) |
                          getRenamableRegState(InOp.isRenamable());

  auto addUseOp = [](MachineInstrBuilder &MIB, const MachineOperand &MO) {
    MIB.addReg(MO.getReg(), getKillRegState(MO.isKill()) |
                                getUndefRegState(MO.isUndef()) |
                                getRenamableRegState(MO.isRenamable()));
  };

  switch (PseudoOpc) {
  case IA64::PSEUDO_PAR_CMP_RR: {
    unsigned Opc = static_cast<unsigned>(MI.getOperand(4).getImm());
    MachineInstrBuilder MIB = BuildMI(MBB, MI, DL, get(Opc))
                                  .addReg(PReg, DstState)
                                  .addReg(IA64::P0, RegState::Define |
                                                        RegState::Dead);
    addUseOp(MIB, MI.getOperand(2));
    addUseOp(MIB, MI.getOperand(3));
    MIB.addReg(IA64::P0).addReg(PReg, PresUseState).setMIFlags(MIFlags);
    break;
  }
  case IA64::PSEUDO_PAR_CMP_IR: {
    unsigned Opc = static_cast<unsigned>(MI.getOperand(4).getImm());
    MachineInstrBuilder MIB = BuildMI(MBB, MI, DL, get(Opc))
                                  .addReg(PReg, DstState)
                                  .addReg(IA64::P0, RegState::Define |
                                                        RegState::Dead)
                                  .addImm(MI.getOperand(2).getImm());
    addUseOp(MIB, MI.getOperand(3));
    MIB.addReg(IA64::P0).addReg(PReg, PresUseState).setMIFlags(MIFlags);
    break;
  }
  case IA64::PSEUDO_PAR_CMP_Z: {
    unsigned Opc = static_cast<unsigned>(MI.getOperand(3).getImm());
    MachineInstrBuilder MIB = BuildMI(MBB, MI, DL, get(Opc))
                                  .addReg(PReg, DstState)
                                  .addReg(IA64::P0, RegState::Define |
                                                        RegState::Dead);
    addUseOp(MIB, MI.getOperand(2));
    MIB.addReg(IA64::P0).addReg(PReg, PresUseState).setMIFlags(MIFlags);
    break;
  }
  case IA64::PSEUDO_PAR_TBIT: {
    unsigned Opc = static_cast<unsigned>(MI.getOperand(4).getImm());
    MachineInstrBuilder MIB = BuildMI(MBB, MI, DL, get(Opc))
                                  .addReg(PReg, DstState)
                                  .addReg(IA64::P0, RegState::Define |
                                                        RegState::Dead);
    addUseOp(MIB, MI.getOperand(2));
    MIB.addImm(MI.getOperand(3).getImm())
        .addReg(IA64::P0)
        .addReg(PReg, PresUseState)
        .setMIFlags(MIFlags);
    break;
  }
  case IA64::PSEUDO_PAR_PRED: {
    unsigned Opc = static_cast<unsigned>(MI.getOperand(3).getImm());
    const MachineOperand &QPOp = MI.getOperand(2);
    MachineInstrBuilder MIB = BuildMI(MBB, MI, DL, get(Opc))
                                  .addReg(PReg, DstState)
                                  .addReg(IA64::P0, RegState::Define |
                                                        RegState::Dead)
                                  .addReg(IA64::R0)
                                  .addReg(IA64::R0);
    addUseOp(MIB, QPOp);
    if (QPOp.getReg() != PReg)
      MIB.addReg(PReg, PresUseState);
    MIB.setMIFlags(MIFlags);
    break;
  }
  default:
    return false;
  }

  MI.eraseFromParent();
  return true;
}

static bool mapSinglePredParCmpToOrAndCm(unsigned Opc, unsigned &NewOpc,
                                         bool &SwapDests) {
  SwapDests = false;
  switch (Opc) {
  // ParCmpOr -> same-relation ParCmpOrAndCm (MainPred, CompPred).
  case IA64::CMP_EQ_OR:         NewOpc = IA64::CMP_EQ_OR_ANDCM; return true;
  case IA64::CMP_NE_OR:         NewOpc = IA64::CMP_NE_OR_ANDCM; return true;
  case IA64::CMP4_EQ_OR:        NewOpc = IA64::CMP4_EQ_OR_ANDCM; return true;
  case IA64::CMP4_NE_OR:        NewOpc = IA64::CMP4_NE_OR_ANDCM; return true;
  case IA64::CMP_EQ_OR_IMM:     NewOpc = IA64::CMP_EQ_OR_ANDCM_IMM; return true;
  case IA64::CMP_NE_OR_IMM:     NewOpc = IA64::CMP_NE_OR_ANDCM_IMM; return true;
  case IA64::CMP4_EQ_OR_IMM:    NewOpc = IA64::CMP4_EQ_OR_ANDCM_IMM; return true;
  case IA64::CMP4_NE_OR_IMM:    NewOpc = IA64::CMP4_NE_OR_ANDCM_IMM; return true;
  case IA64::CMP_GT_OR_Z:       NewOpc = IA64::CMP_GT_OR_ANDCM_Z; return true;
  case IA64::CMP_LE_OR_Z:       NewOpc = IA64::CMP_LE_OR_ANDCM_Z; return true;
  case IA64::CMP_GE_OR_Z:       NewOpc = IA64::CMP_GE_OR_ANDCM_Z; return true;
  case IA64::CMP_LT_OR_Z:       NewOpc = IA64::CMP_LT_OR_ANDCM_Z; return true;
  case IA64::CMP4_GT_OR_Z:      NewOpc = IA64::CMP4_GT_OR_ANDCM_Z; return true;
  case IA64::CMP4_LE_OR_Z:      NewOpc = IA64::CMP4_LE_OR_ANDCM_Z; return true;
  case IA64::CMP4_GE_OR_Z:      NewOpc = IA64::CMP4_GE_OR_ANDCM_Z; return true;
  case IA64::CMP4_LT_OR_Z:      NewOpc = IA64::CMP4_LT_OR_ANDCM_Z; return true;
  case IA64::TBIT_Z_OR:         NewOpc = IA64::TBIT_Z_OR_ANDCM; return true;
  case IA64::TBIT_NZ_OR:        NewOpc = IA64::TBIT_NZ_OR_ANDCM; return true;
  case IA64::TNAT_Z_OR:         NewOpc = IA64::TNAT_Z_OR_ANDCM; return true;
  case IA64::TNAT_NZ_OR:        NewOpc = IA64::TNAT_NZ_OR_ANDCM; return true;
  case IA64::TF_Z_OR:           NewOpc = IA64::TF_Z_OR_ANDCM; return true;
  case IA64::TF_NZ_OR:          NewOpc = IA64::TF_NZ_OR_ANDCM; return true;
  // ParCmpAnd -> inverted-relation ParCmpOrAndCm (CompPred, MainPred).
  case IA64::CMP_EQ_AND:        NewOpc = IA64::CMP_NE_OR_ANDCM; SwapDests = true; return true;
  case IA64::CMP_NE_AND:        NewOpc = IA64::CMP_EQ_OR_ANDCM; SwapDests = true; return true;
  case IA64::CMP4_EQ_AND:       NewOpc = IA64::CMP4_NE_OR_ANDCM; SwapDests = true; return true;
  case IA64::CMP4_NE_AND:       NewOpc = IA64::CMP4_EQ_OR_ANDCM; SwapDests = true; return true;
  case IA64::CMP_EQ_AND_IMM:    NewOpc = IA64::CMP_NE_OR_ANDCM_IMM; SwapDests = true; return true;
  case IA64::CMP_NE_AND_IMM:    NewOpc = IA64::CMP_EQ_OR_ANDCM_IMM; SwapDests = true; return true;
  case IA64::CMP4_EQ_AND_IMM:   NewOpc = IA64::CMP4_NE_OR_ANDCM_IMM; SwapDests = true; return true;
  case IA64::CMP4_NE_AND_IMM:   NewOpc = IA64::CMP4_EQ_OR_ANDCM_IMM; SwapDests = true; return true;
  case IA64::CMP_GT_AND_Z:      NewOpc = IA64::CMP_LE_OR_ANDCM_Z; SwapDests = true; return true;
  case IA64::CMP_LE_AND_Z:      NewOpc = IA64::CMP_GT_OR_ANDCM_Z; SwapDests = true; return true;
  case IA64::CMP_GE_AND_Z:      NewOpc = IA64::CMP_LT_OR_ANDCM_Z; SwapDests = true; return true;
  case IA64::CMP_LT_AND_Z:      NewOpc = IA64::CMP_GE_OR_ANDCM_Z; SwapDests = true; return true;
  case IA64::CMP4_GT_AND_Z:     NewOpc = IA64::CMP4_LE_OR_ANDCM_Z; SwapDests = true; return true;
  case IA64::CMP4_LE_AND_Z:     NewOpc = IA64::CMP4_GT_OR_ANDCM_Z; SwapDests = true; return true;
  case IA64::CMP4_GE_AND_Z:     NewOpc = IA64::CMP4_LT_OR_ANDCM_Z; SwapDests = true; return true;
  case IA64::CMP4_LT_AND_Z:     NewOpc = IA64::CMP4_GE_OR_ANDCM_Z; SwapDests = true; return true;
  case IA64::TBIT_Z_AND:        NewOpc = IA64::TBIT_NZ_OR_ANDCM; SwapDests = true; return true;
  case IA64::TBIT_NZ_AND:       NewOpc = IA64::TBIT_Z_OR_ANDCM; SwapDests = true; return true;
  case IA64::TNAT_Z_AND:        NewOpc = IA64::TNAT_NZ_OR_ANDCM; SwapDests = true; return true;
  case IA64::TNAT_NZ_AND:       NewOpc = IA64::TNAT_Z_OR_ANDCM; SwapDests = true; return true;
  case IA64::TF_Z_AND:          NewOpc = IA64::TF_NZ_OR_ANDCM; SwapDests = true; return true;
  case IA64::TF_NZ_AND:         NewOpc = IA64::TF_Z_OR_ANDCM; SwapDests = true; return true;
  default:
    return false;
  }
}

bool IA64InstrInfo::canUpgradeSinglePredParCmpToOrAndCm(
    const MachineInstr &MI, MCRegister MainPred) const {
  if (MI.isPseudo() || !MI.isCompare() || MI.getNumOperands() < 4)
    return false;
  if (!MI.getOperand(0).isReg() || !MI.getOperand(1).isReg() ||
      MI.getOperand(0).getReg() != MainPred ||
      MI.getOperand(1).getReg() != IA64::P0)
    return false;
  unsigned NewOpc = 0;
  bool SwapDests = false;
  return mapSinglePredParCmpToOrAndCm(MI.getOpcode(), NewOpc, SwapDests);
}

bool IA64InstrInfo::upgradeSinglePredParCmpToOrAndCm(MachineInstr &MI,
                                                     MCRegister MainPred,
                                                     MCRegister CompPred) const {
  if (!canUpgradeSinglePredParCmpToOrAndCm(MI, MainPred))
    return false;
  if (CompPred < IA64::P1 || CompPred > IA64::P63 || CompPred == MainPred)
    return false;

  unsigned NewOpc = 0;
  bool SwapDests = false;
  if (!mapSinglePredParCmpToOrAndCm(MI.getOpcode(), NewOpc, SwapDests))
    return false;

  MI.setDesc(get(NewOpc));
  if (SwapDests) {
    bool MainDead = MI.getOperand(0).isDead();
    bool MainRenamable = MI.getOperand(0).isRenamable();
    MI.getOperand(0).setReg(CompPred);
    MI.getOperand(0).setIsDead(false);
    MI.getOperand(0).setIsRenamable(false);
    MI.getOperand(1).setReg(MainPred);
    MI.getOperand(1).setIsDead(MainDead);
    MI.getOperand(1).setIsRenamable(MainRenamable);
  } else {
    MI.getOperand(1).setReg(CompPred);
    MI.getOperand(1).setIsDead(false);
    MI.getOperand(1).setIsRenamable(false);
  }
  MI.addOperand(
      MachineOperand::CreateReg(CompPred, /*isDef=*/false, /*isImp=*/true));
  return true;
}

Register IA64InstrInfo::extractPredicate(const MachineInstr &MI,
                                         bool &IsInverted) const {
  IsInverted = false;
  if (MI.isBundle() || MI.isInlineAsm() || MI.isMetaInstruction() ||
      MI.isDebugInstr())
    return Register();

  if (MI.isPseudo()) {
    unsigned Opc = MI.getOpcode();
    if ((Opc == IA64::PSEUDO_BR_COND || Opc == IA64::PSEUDO_RET_PRED) &&
        MI.getNumOperands() >= 1 && MI.getOperand(0).isReg()) {
      Register Reg = MI.getOperand(0).getReg();
      return (Reg.isValid() && Reg != IA64::P0) ? Reg : Register();
    }
    if ((Opc == IA64::PSEUDO_CALL_DIRECT_PRED ||
         Opc == IA64::PSEUDO_CALL_LONG_PRED) &&
        MI.getNumOperands() >= 2 && MI.getOperand(1).isReg()) {
      Register Reg = MI.getOperand(1).getReg();
      return (Reg.isValid() && Reg != IA64::P0) ? Reg : Register();
    }
    if (!isChkSPseudoOpc(Opc) && !isLdCPseudoOpc(Opc) &&
        Opc != IA64::PSEUDO_LDFP && Opc != IA64::PSEUDO_LDFP_INC)
      return Register();
  }

  if (!IA64::isPredicated(MI.getDesc().TSFlags))
    return Register();
  int PIdx = MI.findFirstPredOperandIdx();
  if (PIdx == -1 || !MI.getOperand(PIdx).isReg())
    return Register();
  Register Reg = MI.getOperand(PIdx).getReg();
  return (Reg.isValid() && Reg != IA64::P0) ? Reg : Register();
}

TargetInstrInfo::PredicateDefInfo
IA64InstrInfo::analyzeComparePredicate(const MachineInstr &MI) const {
  PredicateDefInfo Info;
  if (MI.isPseudo() || MI.isBundle() || MI.isInlineAsm() ||
      MI.isMetaInstruction() || MI.isDebugInstr())
    return Info;

  uint64_t Flags = MI.getDesc().TSFlags;
  bool IsDual = IA64::isDualComplementCompare(Flags);
  IA64::ParallelCmpKind ParKind = IA64::getParallelCmpKind(Flags);
  bool IsUnc = IA64::isUncondPredWriter(Flags);
  if (!IsDual && ParKind == IA64::ParCmpNone && !IsUnc)
    return Info;

  bool IsInv = false;
  Info.QualPred = extractPredicate(MI, IsInv);
  Info.IsInverted = IsInv;

  auto filterDestPred = [](const MachineOperand &MO) -> Register {
    if (!MO.isReg() || !MO.isDef())
      return Register();
    Register R = MO.getReg();
    return (R.isValid() && R != IA64::P0) ? R : Register();
  };

  // frcpa / fprcpa / frsqrta / fprsqrta write (FR:$f1, PR:$p2) where $p2 is
  // unconditionally cleared when qp == 0.
  if (IsUnc && !IsDual && ParKind == IA64::ParCmpNone) {
    if (MI.getNumOperands() >= 2) {
      Info.Kind = PredicateDefKind::Unconditional;
      Info.TruePred = filterDestPred(MI.getOperand(1));
    }
    return Info;
  }

  if (MI.getNumOperands() < 2 || !MI.getOperand(0).isReg() ||
      !MI.getOperand(0).isDef() || !MI.getOperand(1).isReg() ||
      !MI.getOperand(1).isDef())
    return PredicateDefInfo();

  Info.TruePred = filterDestPred(MI.getOperand(0));
  Info.FalsePred = filterDestPred(MI.getOperand(1));

  if (IsDual) {
    // Note: if either compare source is NaT / NaTVal (speculative load),
    // hardware clears both destinations to 0; mutual disjointness remains
    // sound, whereas partition completeness assumes non-NaT inputs.
    Info.Kind =
        IsUnc ? PredicateDefKind::Unconditional : PredicateDefKind::Normal;

    // Recognize constant comparisons against hardwired r0 (NaT bit is always 0
    // for r0, so `(qp) cmp.eq.unc pDest, p0 = r0, r0` is an exact predicate
    // copy and `cmp.eq.unc p0, pDest = r0, r0` clears pDest).
    if (MI.getNumOperands() >= 4) {
      const MachineOperand &Op2 = MI.getOperand(2);
      const MachineOperand &Op3 = MI.getOperand(3);
      unsigned Opc = MI.getOpcode();
      bool R3IsR0 = Op3.isReg() && Op3.getReg() == IA64::R0;
      if (R3IsR0 && Op2.isReg() && Op2.getReg() == IA64::R0) {
        switch (Opc) {
        case IA64::CMP_EQ:
        case IA64::CMP_EQ_UNC:
        case IA64::CMP4_EQ:
        case IA64::CMP4_EQ_UNC:
          Info.IsConstTrue = true;
          break;
        case IA64::CMP_LT:
        case IA64::CMP_LT_UNC:
        case IA64::CMP_LTU:
        case IA64::CMP_LTU_UNC:
        case IA64::CMP4_LT:
        case IA64::CMP4_LT_UNC:
        case IA64::CMP4_LTU:
        case IA64::CMP4_LTU_UNC:
          Info.IsConstFalse = true;
          break;
        default:
          break;
        }
      } else if (R3IsR0 && Op2.isImm()) {
        switch (Opc) {
        case IA64::CMP_EQ_IMM:
        case IA64::CMP_EQ_UNC_IMM:
        case IA64::CMP4_EQ_IMM:
        case IA64::CMP4_EQ_UNC_IMM:
          if (Op2.getImm() == 0)
            Info.IsConstTrue = true;
          else
            Info.IsConstFalse = true;
          break;
        default:
          break;
        }
      }
    }
    return Info;
  }

  switch (ParKind) {
  case IA64::ParCmpAnd:
  case IA64::ParCmpAndCm:
    Info.Kind = PredicateDefKind::ParallelAnd;
    break;
  case IA64::ParCmpOr:
  case IA64::ParCmpOrCm:
    Info.Kind = PredicateDefKind::ParallelOr;
    break;
  case IA64::ParCmpOrAndCm:
    Info.Kind = PredicateDefKind::ParallelOrAndCm;
    break;
  case IA64::ParCmpAndOrCm:
    Info.Kind = PredicateDefKind::ParallelOrAndCm;
    std::swap(Info.TruePred, Info.FalsePred);
    break;
  case IA64::ParCmpNone:
    break;
  }
  return Info;
}

bool IA64InstrInfo::isUncondPredicateDef(const MachineInstr &MI) const {
  return IA64::isUncondPredWriter(MI.getDesc().TSFlags);
}

bool IA64InstrInfo::isParallelPredicateDef(const MachineInstr &MI) const {
  return IA64::getParallelCmpKind(MI.getDesc().TSFlags) != IA64::ParCmpNone;
}

bool IA64InstrInfo::isPredicateBarrier(const MachineInstr &MI) const {
  if (IA64::getCheckKind(MI.getDesc().TSFlags) != IA64::Check_None ||
      IA64::isCheckLoad(MI.getDesc().TSFlags))
    return false;
  if (MI.isInlineAsm() || MI.hasUnmodeledSideEffects())
    return true;
  if (IA64::isModSchedBranch(MI.getDesc().TSFlags))
    return true;
  unsigned Opc = MI.getOpcode();
  return Opc == IA64::MOV_TO_PR || Opc == IA64::MOV_TO_PR_ROT ||
         Opc == IA64::MOV_FROM_PR || Opc == IA64::PSEUDO_PR_SAVE ||
         Opc == IA64::PSEUDO_PR_RESTORE || Opc == IA64::PSEUDO_GETREG ||
         Opc == IA64::PSEUDO_SETREG || Opc == IA64::CLRRRB ||
         Opc == IA64::CLRRRB_PR || Opc == IA64::RFI;
}

bool IA64InstrInfo::isPredicable(const MachineInstr &MI) const {
  if (MI.isBundle() || MI.isInlineAsm() || MI.isMetaInstruction() ||
      MI.isDebugInstr())
    return false;
  // Never predicate prologue/epilogue instructions (preserves SCRA unwind).
  if (MI.getFlag(MachineInstr::FrameSetup) ||
      MI.getFlag(MachineInstr::FrameDestroy))
    return false;

  unsigned Opc = MI.getOpcode();
  // Direct unconditional MBB branches are predicable into conditional branches
  // (needed by IfConverter for triangles ending in an unconditional jump).
  if (Opc == IA64::PSEUDO_BR || Opc == IA64::BR_UNCOND_SPTK_FEW ||
      Opc == IA64::BR_UNCOND_SPTK_MANY)
    return MI.getNumOperands() >= 1 && MI.getOperand(0).isMBB();

  // Direct calls are predicable when verified by hyperblock IfConversion.
  if (Opc == IA64::PSEUDO_CALL_DIRECT || Opc == IA64::PSEUDO_CALL_LONG)
    return isCallPredicable(MI);

  // Pure zero-epilogue returns (leaf functions or shrink-wrapped early returns
  // before prologue setup) are predicable into PSEUDO_RET_PRED -> `(qp) br.ret`.
  if (Opc == IA64::PSEUDO_RET) {
    const MachineBasicBlock *MBB = MI.getParent();
    if (!MBB || !MBB->getParent())
      return false;
    const MachineFunction &MF = *MBB->getParent();
    if (MF.hasEHFunclets())
      return false;
    auto hasFrameFlag = [](const MachineBasicBlock &B) {
      for (const MachineInstr &I : B) {
        if (I.getFlag(MachineInstr::FrameSetup) ||
            I.getFlag(MachineInstr::FrameDestroy) ||
            I.getOpcode() == IA64::ADJCALLSTACKDOWN ||
            I.getOpcode() == IA64::ADJCALLSTACKUP)
          return true;
      }
      return false;
    };
    if (hasFrameFlag(*MBB))
      return false;
    for (const MachineBasicBlock *Pred : MBB->predecessors()) {
      if (hasFrameFlag(*Pred))
        return false;
    }
    return true;
  }

  // Speculative check pseudos and paired FP load pseudos carry an explicit
  // qualifying predicate (Intel SDM supports predicated `(qp) chk.s.*`,
  // `(qp) ld*.c.clr`, and `(qp) ldfp*`).
  if (isChkSPseudoOpc(Opc) || isLdCPseudoOpc(Opc) ||
      Opc == IA64::PSEUDO_LDFP || Opc == IA64::PSEUDO_LDFP_INC)
    return !isPredicated(MI);

  if (MI.isPseudo() || MI.isBranch())
    return false;
  if (MI.isCall() || MI.isReturn() || MI.isIndirectBranch() || MI.isCompare())
    return false;
  if (MI.getDesc().isTrap() || MI.hasUnmodeledSideEffects() ||
      MI.hasOrderedMemoryRef())
    return false;
  uint64_t Flags = MI.getDesc().TSFlags;
  if (IA64::isNopOrHint(Flags) || Opc == IA64::MOV_TO_PR ||
      Opc == IA64::MOV_TO_PR_ROT || IA64::isModSchedBranch(Flags))
    return false;

  // Unconditional predicate writers (.unc, frcpa, frsqrta), special group- or
  // slot-constrained instructions, and sf1 Newton-Raphson FP ops cannot be
  // safely predicated or re-predicated here.
  if (!IA64::isPredicated(Flags) || !IA64::isPredicableTS(Flags) ||
      IA64::isUncondPredWriter(Flags) || IA64::isPlaceFirst(Flags) ||
      IA64::isPlaceLast(Flags) || IA64::isPlaceSlot2(Flags) ||
      IA64::getFPSRStatusField(Flags) == IA64::FPSR_S1)
    return false;

  // Reject any remaining instruction that defines a predicate register so
  // predicate-defining instructions never introduce subtle .unc hazards.
  for (const MachineOperand &MO : MI.operands()) {
    if (MO.isReg() && MO.isDef() && MO.getReg().isPhysical() &&
        IA64::PRRegClass.contains(MO.getReg()))
      return false;
  }

  int PIdx = MI.findFirstPredOperandIdx();
  return PIdx != -1 && MI.getOperand(PIdx).isReg();
}

bool IA64InstrInfo::canPredicateBranchCond(
    ArrayRef<MachineOperand> Cond) const {
  if (Cond.size() != 2 || !Cond[0].isReg())
    return false;
  Register PredReg = Cond[0].getReg();
  return PredReg.isPhysical() && IA64::PRRegClass.contains(PredReg) &&
         PredReg != IA64::P0;
}

bool IA64InstrInfo::PredicateInstruction(MachineInstr &MI,
                                         ArrayRef<MachineOperand> Pred) const {
  if (Pred.size() != 2 || !Pred[0].isReg())
    return false;
  Register PredReg = Pred[0].getReg();
  if (!PredReg.isPhysical() || !IA64::PRRegClass.contains(PredReg) ||
      PredReg == IA64::P0)
    return false;
  if (isPredicated(MI))
    return false;

  // Allow predicating verified unconditional compares (cmp*.unc) for nested
  // hyperblocks and cold-exit diamonds, in addition to isPredicable() ops.
  const bool IsVerifiedUncCmp =
      MI.isCompare() && !MI.isPseudo() &&
      IA64::isUncondPredWriter(MI.getDesc().TSFlags) &&
      IA64::isPredicated(MI.getDesc().TSFlags) &&
      !MI.getFlag(MachineInstr::FrameSetup) &&
      !MI.getFlag(MachineInstr::FrameDestroy);
  if (!IsVerifiedUncCmp && !isPredicable(MI))
    return false;

  unsigned Opc = MI.getOpcode();
  if (Opc == IA64::PSEUDO_CALL_DIRECT || Opc == IA64::PSEUDO_CALL_LONG) {
    unsigned NewOpc = (Opc == IA64::PSEUDO_CALL_LONG)
                          ? IA64::PSEUDO_CALL_LONG_PRED
                          : IA64::PSEUDO_CALL_DIRECT_PRED;
    MachineOperand Target = MI.getOperand(0);
    SmallVector<MachineOperand, 8> ImpOps;
    for (unsigned I = 1, E = MI.getNumOperands(); I < E; ++I)
      ImpOps.push_back(MI.getOperand(I));
    for (unsigned I = MI.getNumOperands(); I > 0; --I)
      MI.removeOperand(I - 1);
    MI.setDesc(get(NewOpc));
    MI.addOperand(Target);
    MI.addOperand(MachineOperand::CreateReg(PredReg, /*isDef=*/false));
    for (const MachineOperand &Imp : ImpOps)
      MI.addOperand(Imp);
    return true;
  }

  if (Opc == IA64::PSEUDO_RET) {
    SmallVector<MachineOperand, 8> ImpOps;
    for (unsigned I = 0, E = MI.getNumOperands(); I < E; ++I)
      ImpOps.push_back(MI.getOperand(I));
    for (unsigned I = MI.getNumOperands(); I > 0; --I)
      MI.removeOperand(I - 1);
    MI.setDesc(get(IA64::PSEUDO_RET_PRED));
    MI.addOperand(MachineOperand::CreateReg(PredReg, /*isDef=*/false));
    for (const MachineOperand &Imp : ImpOps)
      MI.addOperand(Imp);
    return true;
  }

  if (Opc == IA64::PSEUDO_BR) {
    MachineOperand Target = MI.getOperand(0);
    SmallVector<MachineOperand, 2> ImpOps;
    for (unsigned I = 1, E = MI.getNumOperands(); I < E; ++I)
      ImpOps.push_back(MI.getOperand(I));
    for (unsigned I = MI.getNumOperands(); I > 0; --I)
      MI.removeOperand(I - 1);
    MI.setDesc(get(IA64::PSEUDO_BR_COND));
    MI.addOperand(MachineOperand::CreateReg(PredReg, /*isDef=*/false));
    MI.addOperand(Target);
    for (const MachineOperand &Imp : ImpOps)
      MI.addOperand(Imp);
    return true;
  }
  if (MI.getOpcode() == IA64::BR_UNCOND_SPTK_FEW ||
      MI.getOpcode() == IA64::BR_UNCOND_SPTK_MANY) {
    unsigned NewOpc = (MI.getOpcode() == IA64::BR_UNCOND_SPTK_MANY)
                          ? IA64::BR_COND_SPTK_MANY
                          : IA64::BR_COND_SPTK_FEW;
    MachineOperand Target = MI.getOperand(0);
    SmallVector<MachineOperand, 2> ImpOps;
    for (unsigned I = 1, E = MI.getNumOperands(); I < E; ++I)
      ImpOps.push_back(MI.getOperand(I));
    for (unsigned I = MI.getNumOperands(); I > 0; --I)
      MI.removeOperand(I - 1);
    MI.setDesc(get(NewOpc));
    MI.addOperand(Target);
    MI.addOperand(MachineOperand::CreateReg(PredReg, /*isDef=*/false));
    for (const MachineOperand &Imp : ImpOps)
      MI.addOperand(Imp);
    return true;
  }

  int PIdx = MI.findFirstPredOperandIdx();
  if (PIdx == -1)
    return false;
  MachineOperand &QPOp = MI.getOperand(PIdx);
  QPOp.setReg(PredReg);
  QPOp.setIsKill(false);
  QPOp.setIsUndef(false);
  return true;
}

bool IA64InstrInfo::SubsumesPredicate(ArrayRef<MachineOperand> Pred1,
                                      ArrayRef<MachineOperand> Pred2) const {
  if (Pred1.empty())
    return true;
  // Every single IA-64 condition has fixed arity 2 `{pActive, pComp_or_P0}`.
  // Reject concatenated multi-condition predicates (size >= 4) so iterative
  // if-conversion never treats `{pA, compA}` as subsuming `{pA, compA, pB, ...}`.
  if (Pred1.size() == 2 && Pred2.size() == 2 && Pred1[0].isReg() &&
      Pred2[0].isReg()) {
    return Pred1[0].getReg() == IA64::P0 ||
           Pred1[0].getReg() == Pred2[0].getReg();
  }
  return false;
}

bool IA64InstrInfo::ClobbersPredicate(MachineInstr &MI,
                                      std::vector<MachineOperand> &Pred,
                                      bool SkipDead) const {
  unsigned Opc = MI.getOpcode();
  if (MI.isInlineAsm() || Opc == IA64::MOV_TO_PR ||
      Opc == IA64::MOV_TO_PR_ROT || Opc == IA64::PSEUDO_PR_RESTORE ||
      Opc == IA64::CLRRRB || Opc == IA64::CLRRRB_PR || Opc == IA64::RFI ||
      IA64::isModSchedBranch(MI.getDesc().TSFlags) ||
      (Opc == IA64::PSEUDO_SETREG && MI.getNumOperands() >= 1 &&
       MI.getOperand(0).isImm() && MI.getOperand(0).getImm() == 768)) {
    Pred.push_back(MachineOperand::CreateReg(IA64::PR_REG, /*isDef=*/true,
                                             /*isImp=*/true));
    return true;
  }

  bool Found = false;
  for (const MachineOperand &MO : MI.operands()) {
    if (MO.isReg() && MO.isDef()) {
      Register Reg = MO.getReg();
      if (Reg.isPhysical() &&
          ((Reg != IA64::P0 && IA64::PRRegClass.contains(Reg)) ||
           Reg == IA64::PR_REG || Reg == IA64::PR_ROT)) {
        if (SkipDead && MO.isDead())
          continue;
        Pred.push_back(MO);
        Found = true;
      }
    } else if (MO.isRegMask()) {
      for (unsigned P = IA64::P1; P <= IA64::P63; ++P) {
        if (MO.clobbersPhysReg(P)) {
          Pred.push_back(MO);
          Found = true;
          break;
        }
      }
    }
  }
  return Found;
}

unsigned IA64InstrInfo::getPredicationCost(const MachineInstr & /*MI*/) const {
  // Every IA-64 instruction already carries a 6-bit qualifying predicate field
  // with zero extra syllable or latency cost.
  return 0;
}

bool IA64InstrInfo::isProfitableToIfCvt(MachineBasicBlock &MBB,
                                        unsigned NumCycles,
                                        unsigned ExtraPredCycles,
                                        BranchProbability Probability) const {
  unsigned NumInsts = countNonDebugNonBranchInsts(MBB);
  return NumInsts <= 14 && (NumCycles + ExtraPredCycles) <= 28;
}

bool IA64InstrInfo::isProfitableToIfCvt(MachineBasicBlock &TMBB,
                                        unsigned NumTCycles,
                                        unsigned ExtraTCycles,
                                        MachineBasicBlock &FMBB,
                                        unsigned NumFCycles,
                                        unsigned ExtraFCycles,
                                        BranchProbability Probability) const {
  unsigned NumInsts =
      countNonDebugNonBranchInsts(TMBB) + countNonDebugNonBranchInsts(FMBB);
  return NumInsts <= 20 &&
         (NumTCycles + NumFCycles + ExtraTCycles + ExtraFCycles) <= 40;
}

bool IA64InstrInfo::isProfitableToDupForIfCvt(
    MachineBasicBlock &MBB, unsigned NumCycles,
    BranchProbability Probability) const {
  const Function &F = MBB.getParent()->getFunction();
  if (F.hasMinSize() || F.hasOptSize())
    return false;
  unsigned NumInsts = countNonDebugNonBranchInsts(MBB);
  if (NumInsts <= 4 && NumCycles <= 8)
    return true;
  // Selective small-block tail duplication inside hyperblocks for hot edges.
  return NumInsts <= 6 && NumCycles <= 12 &&
         Probability >= BranchProbability(60, 100);
}

std::unique_ptr<TargetInstrInfo::PipelinerLoopInfo>
IA64InstrInfo::analyzeLoopForPipelining(MachineBasicBlock *LoopBB) const {
  if (!LoopBB)
    return nullptr;
  return createIA64PipelinerLoopInfo(*LoopBB, *this, Subtarget);
}

DFAPacketizer *IA64InstrInfo::CreateTargetScheduleState(
    const TargetSubtargetInfo &STI) const {
  const InstrItineraryData *IID = STI.getInstrItineraryData();
  if (!IID || IID->isEmpty())
    return nullptr;
  return static_cast<const IA64Subtarget &>(STI).createDFAPacketizer(IID);
}

std::optional<unsigned> IA64InstrInfo::getOperandLatency(
    const InstrItineraryData *ItinData, const MachineInstr &DefMI,
    unsigned DefIdx, const MachineInstr &UseMI, unsigned UseIdx) const {
  const MCSchedModel &SM = Subtarget.getSchedModel();
  if (SM.hasInstrSchedModel()) {
    const MCSchedClassDesc *SCDesc =
        SM.getSchedClassDesc(DefMI.getDesc().getSchedClass());
    if (SCDesc && SCDesc->isValid()) {
      unsigned DefPos = 0;
      for (unsigned I = 0; I < DefIdx; ++I) {
        const MachineOperand &MO = DefMI.getOperand(I);
        if (MO.isReg() && MO.isDef())
          ++DefPos;
      }
      if (DefPos < SCDesc->NumWriteLatencyEntries) {
        const MCWriteLatencyEntry *WLE =
            Subtarget.getWriteLatencyEntry(SCDesc, DefPos);
        if (WLE && WLE->Cycles >= 0) {
          unsigned Latency = static_cast<unsigned>(WLE->Cycles);
          const MCSchedClassDesc *UseDesc =
              SM.getSchedClassDesc(UseMI.getDesc().getSchedClass());
          if (UseDesc && UseDesc->isValid() &&
              UseDesc->NumReadAdvanceEntries > 0) {
            unsigned UsePos = 0;
            for (unsigned I = 0; I < UseIdx; ++I) {
              const MachineOperand &MO = UseMI.getOperand(I);
              if (MO.isReg() && MO.readsReg() && !MO.isDef())
                ++UsePos;
            }
            int Advance = Subtarget.getReadAdvanceCycles(
                UseDesc, UsePos, WLE->WriteResourceID);
            // Table 2-6 of Intel Itanium 9300 SDM (and Itanium 2/Montecito):
            // Multimedia -> Multimedia bypass is 2 cycles (vs 3 to ALU), and
            // getf -> Multimedia is 6 cycles (vs 5 to ALU).
            if (Advance == 0 && !Subtarget.isItanium1() &&
                !Subtarget.isPoulson()) {
              int PredOpIdx = UseMI.findFirstPredOperandIdx();
              bool UseReadsMM =
                  PredOpIdx < 0 || UseIdx < static_cast<unsigned>(PredOpIdx);
              if (UseReadsMM) {
                // DefMI is a Multimedia producer (WriteMMALU/WriteMMI/WriteMul)
                // iff its scheduling class also uses ReadMM.
                if (SCDesc->NumReadAdvanceEntries > 0 && Latency == 3)
                  Advance = 1; // 3 -> 2 cycles (MM -> MM)
                else if (Latency == 5 &&
                         (DefMI.getOpcode() == IA64::GETF_SIG ||
                          DefMI.getOpcode() == IA64::GETF_EXP ||
                          DefMI.getOpcode() == IA64::GETF_S ||
                          DefMI.getOpcode() == IA64::GETF_D))
                  Advance = -1; // 5 -> 6 cycles (getf -> MM)
              }
            }
            if (Advance > 0 && static_cast<unsigned>(Advance) > Latency)
              return 0U;
            Latency =
                static_cast<unsigned>(static_cast<int>(Latency) - Advance);
          }
          return Latency;
        }
      }
    }
  }
  return TargetInstrInfo::getOperandLatency(ItinData, DefMI, DefIdx, UseMI,
                                            UseIdx);
}

void IA64InstrInfo::insertNoop(MachineBasicBlock &MBB,
                               MachineBasicBlock::iterator MI) const {
  DebugLoc DL;
  if (MI != MBB.end())
    DL = MI->getDebugLoc();
  BuildMI(MBB, MI, DL, get(IA64::NOP_M)).addImm(0).addReg(IA64::P0);
}

MCInst IA64InstrInfo::getNop() const {
  MCInst Nop;
  Nop.setOpcode(IA64::NOP_M);
  Nop.addOperand(MCOperand::createImm(0));
  Nop.addOperand(MCOperand::createReg(IA64::P0));
  return Nop;
}

bool IA64InstrInfo::isReMaterializableImpl(const MachineInstr &MI) const {
  if (isPredicated(MI) || !MI.getNumOperands() || !MI.getOperand(0).isReg() ||
      !MI.getOperand(0).getReg().isVirtual())
    return false;

  unsigned Opc = MI.getOpcode();
  if (Opc == IA64::PSEUDO_FI_ADDR)
    return MI.getNumOperands() >= 2;

  const MachineFunction &MF = *MI.getMF();
  const MachineRegisterInfo &MRI = MF.getRegInfo();

  if (Opc == IA64::PSEUDO_LOAD_GLOBAL_ADDR) {
    if (MI.getNumOperands() < 2)
      return false;
    unsigned char Flags = MI.getOperand(1).getTargetFlags();
    // Only rematerialize direct single-op address forms, not 2-op GOT loads.
    if (Flags == IA64II::MO_SECREL || Flags == IA64II::MO_TPREL ||
        Flags == IA64II::MO_DTPREL)
      return true;
    if (Flags == IA64II::MO_GPREL)
      return RI.isCallerPreservedPhysReg(IA64::R1, MF);
    return false;
  }
  if (Opc == IA64::PSEUDO_LOAD_FPTR)
    return false;

  // Never rematerialize r1 (gp)-dependent ADDL/ADDS unless gp is invariant.
  if (MI.readsRegister(IA64::R1, &RI)) {
    if (!Subtarget.hasConstantGP() ||
        (Opc != IA64::ADDL && Opc != IA64::ADDS))
      return false;
    for (const MachineOperand &MO : MI.operands()) {
      if (MO.isReg() && MO.getReg().isPhysical() && MO.isUse() &&
          MO.getReg() != IA64::R1 && !MRI.isConstantPhysReg(MO.getReg()))
        return false;
    }
    return true;
  }

  return TargetInstrInfo::isReMaterializableImpl(MI);
}

bool IA64InstrInfo::isAsCheapAsAMove(const MachineInstr &MI) const {
  if (isPredicated(MI))
    return false;
  if (MI.getOpcode() == IA64::PSEUDO_LOAD_GLOBAL_ADDR)
    return MI.getNumOperands() >= 2 &&
           MI.getOperand(1).getTargetFlags() == IA64II::MO_GPREL;
  return MI.isAsCheapAsAMove();
}

bool IA64InstrInfo::isIgnorableUse(const MachineInstr &MI,
                                   unsigned OpIdx) const {
  const MachineOperand &MO = MI.getOperand(OpIdx);
  if (!MO.isReg() || !MO.isUse() || MO.getReg() != IA64::R1)
    return false;
  unsigned Opc = MI.getOpcode();
  if (Opc != IA64::PSEUDO_LOAD_GLOBAL_ADDR && Opc != IA64::PSEUDO_LOAD_FPTR)
    return false;
  const MachineFunction *MF = MI.getMF();
  return MF && RI.isCallerPreservedPhysReg(IA64::R1, *MF);
}

bool IA64InstrInfo::expandPostRAPseudo(MachineInstr &MI) const {
  if (expandIA64EarlyPseudo(MI, Subtarget, *this))
    return true;
  if (MI.getOpcode() != TargetOpcode::LOAD_STACK_GUARD)
    return false;

  MachineBasicBlock &MBB = *MI.getParent();
  const DebugLoc &DL = MI.getDebugLoc();
  uint32_t MIFlags = MI.getFlags();
  const MachineOperand &DstOp = MI.getOperand(0);
  Register DstReg = DstOp.getReg();
  RegState FinalDstState = RegState::Define | getDeadRegState(DstOp.isDead());

  const GlobalValue *GV = nullptr;
  MachineMemOperand *MMO = nullptr;
  if (!MI.memoperands_empty()) {
    MMO = *MI.memoperands_begin();
    if (MMO)
      GV = dyn_cast_or_null<GlobalValue>(MMO->getValue());
  }

  auto addGuardSym = [&](MachineInstrBuilder &MIB, unsigned char Flags) {
    if (GV)
      MIB.addGlobalAddress(GV, 0, Flags);
    else
      MIB.addExternalSymbol(
          Subtarget.isTargetCOFF() ? "__security_cookie" : "__stack_chk_guard",
          Flags);
  };

  auto makeGotMMO = [&]() -> MachineMemOperand * {
    MachineFunction &MF = *MBB.getParent();
    return MF.getMachineMemOperand(
        MachinePointerInfo::getGOT(MF),
        MachineMemOperand::MOLoad | MachineMemOperand::MOInvariant |
            MachineMemOperand::MODereferenceable,
        8, Align(8));
  };

  if (MMO) {
    MMO = MBB.getParent()->getMachineMemOperand(
        MMO, (MMO->getFlags() & ~MachineMemOperand::MOVolatile) |
                 MachineMemOperand::MOLoad | MachineMemOperand::MOInvariant |
                 MachineMemOperand::MODereferenceable);
  }

  if (Subtarget.isTargetCOFF()) {
    if (GV && GV->hasDLLImportStorageClass()) {
      auto Addl = BuildMI(MBB, MI, DL, get(IA64::ADDL), DstReg);
      addGuardSym(Addl, IA64II::MO_DLLIMPORT);
      Addl.addReg(IA64::R1).addReg(IA64::P0).setMIFlags(MIFlags);

      BuildMI(MBB, MI, DL, get(IA64::LD8), DstReg)
          .addReg(DstReg, RegState::Kill)
          .addReg(IA64::P0)
          .addMemOperand(makeGotMMO())
          .setMIFlags(MIFlags);
    } else {
      bool UseGPREL = true;
      if (GV && GV->hasSection()) {
        StringRef Sec = GV->getSection();
        UseGPREL = (Sec == ".sdata" || Sec == ".srdata" || Sec == ".sbss");
      }
      if (UseGPREL) {
        // Windows IA-64 places __security_cookie in .sdata: 1-insn @gprel22
        // address formation + non-volatile ld8.
        auto Addl = BuildMI(MBB, MI, DL, get(IA64::ADDL), DstReg);
        addGuardSym(Addl, IA64II::MO_GPREL);
        Addl.addReg(IA64::R1).addReg(IA64::P0).setMIFlags(MIFlags);
      } else {
        auto Addl = BuildMI(MBB, MI, DL, get(IA64::ADDL), DstReg);
        addGuardSym(Addl, IA64II::MO_LTOFF);
        Addl.addReg(IA64::R1).addReg(IA64::P0).setMIFlags(MIFlags);

        BuildMI(MBB, MI, DL, get(IA64::LD8), DstReg)
            .addReg(DstReg, RegState::Kill)
            .addReg(IA64::P0)
            .addMemOperand(makeGotMMO())
            .setMIFlags(MIFlags);
      }
    }

    auto Ld = BuildMI(MBB, MI, DL, get(IA64::LD8))
                  .addReg(DstReg, FinalDstState)
                  .addReg(DstReg, RegState::Kill)
                  .addReg(IA64::P0)
                  .setMIFlags(MIFlags);
    if (MMO)
      Ld.addMemOperand(MMO);
  } else {
    // ELF64 IA-64: linker-relaxable @ltoffx + ld8.mov + non-volatile ld8.
    auto Addl = BuildMI(MBB, MI, DL, get(IA64::ADDL), DstReg);
    addGuardSym(Addl, IA64II::MO_LTOFFX);
    Addl.addReg(IA64::R1).addReg(IA64::P0).setMIFlags(MIFlags);

    auto LdGot = BuildMI(MBB, MI, DL, get(IA64::LD8_MOV), DstReg)
                     .addReg(DstReg, RegState::Kill);
    addGuardSym(LdGot, IA64II::MO_NO_FLAG);
    LdGot.addReg(IA64::P0).addMemOperand(makeGotMMO()).setMIFlags(MIFlags);

    auto Ld = BuildMI(MBB, MI, DL, get(IA64::LD8))
                  .addReg(DstReg, FinalDstState)
                  .addReg(DstReg, RegState::Kill)
                  .addReg(IA64::P0)
                  .setMIFlags(MIFlags);
    if (MMO)
      Ld.addMemOperand(MMO);
  }

  MI.eraseFromParent();
  return true;
}

unsigned IA64InstrInfo::getInstSizeInBytes(const MachineInstr &MI) const {
  if (MI.isMetaInstruction() || MI.getOpcode() == IA64::STOP ||
      MI.getOpcode() == IA64::STOP_TERM)
    return 0;
  if (MI.isBundle())
    return 16;
  if (MI.isInlineAsm()) {
    const MachineFunction *MF = MI.getParent()->getParent();
    return getInlineAsmLength(MI.getOperand(0).getSymbolName(),
                              MF->getTarget().getMCAsmInfo());
  }
  if (MI.isPseudo()) {
    switch (MI.getOpcode()) {
    case IA64::ADJCALLSTACKDOWN:
    case IA64::ADJCALLSTACKUP:
    case IA64::PSEUDO_PFS_SAVE:
      return 0;
    case IA64::CLEANUPRET:
    case IA64::PSEUDO_RET_PRED:
    case IA64::PSEUDO_CHK_S_GR:
    case IA64::PSEUDO_CHK_S_M:
    case IA64::PSEUDO_CHK_S_I:
    case IA64::PSEUDO_CHK_S_FR:
    case IA64::PSEUDO_CHK_S_CHAIN_IMM_GR:
    case IA64::PSEUDO_CHK_S_CHAIN_IMM_M:
    case IA64::PSEUDO_CHK_S_CHAIN_IMM_I:
    case IA64::PSEUDO_CHK_S_CHAIN_REG_GR:
    case IA64::PSEUDO_CHK_S_CHAIN_REG_M:
    case IA64::PSEUDO_CHK_S_CHAIN_REG_I:
    case IA64::PSEUDO_LD_C_GR:
    case IA64::PSEUDO_LD_C_FR:
    case IA64::PSEUDO_LDFP:
    case IA64::PSEUDO_LDFP_INC:
    case IA64::PSEUDO_SET_LC:
    case IA64::PSEUDO_SET_LC_IMM:
      return 16;
    case IA64::CATCHRET:
    case IA64::PSEUDO_LOAD_BB_IMGREL:
    case IA64::PSEUDO_WINEH_PARENT_BSP:
      return 32;
    case IA64::PSEUDO_CALL_INDIRECT:
      return 64;
    case IA64::PSEUDO_SDIV32:
    case IA64::PSEUDO_UDIV32:
      return 256;
    case IA64::PSEUDO_SREM32:
    case IA64::PSEUDO_UREM32:
    case IA64::PSEUDO_SDIVREM32:
    case IA64::PSEUDO_UDIVREM32:
    case IA64::PSEUDO_FDIV_S:
    case IA64::PSEUDO_FDIV_D:
    case IA64::PSEUDO_FSQRT_S:
    case IA64::PSEUDO_FSQRT_D:
      return 288;
    case IA64::PSEUDO_SDIV64:
    case IA64::PSEUDO_UDIV64:
      return 320;
    case IA64::PSEUDO_SREM64:
    case IA64::PSEUDO_UREM64:
    case IA64::PSEUDO_SDIVREM64:
    case IA64::PSEUDO_UDIVREM64:
      return 368;
    default:
      return 32;
    }
  }
  return 16;
}

bool IA64InstrInfo::isSchedulingBoundary(const MachineInstr &MI,
                                         const MachineBasicBlock *MBB,
                                         const MachineFunction &MF) const {
  unsigned Opc = MI.getOpcode();
  if (Opc == IA64::STOP || Opc == IA64::STOP_TERM || Opc == IA64::ALLOC ||
      Opc == IA64::PSEUDO_SETREG || Opc == IA64::CLRRRB ||
      Opc == IA64::CLRRRB_PR || Opc == IA64::MOV_TO_PR_ROT)
    return true;
  return TargetInstrInfo::isSchedulingBoundary(MI, MBB, MF);
}

static bool getPlainIA64ScalarLoadLayout(unsigned Opc, uint64_t &HWSize,
                                         Align &HWAlign) {
  switch (Opc) {
  case IA64::LD1:
  case IA64::LD1_NT1:
  case IA64::LD1_NTA:
  case IA64::PSEUDO_LDPR_FI:
    HWSize = 1;
    HWAlign = Align(1);
    return true;
  case IA64::LD2:
  case IA64::LD2_NT1:
  case IA64::LD2_NTA:
    HWSize = 2;
    HWAlign = Align(2);
    return true;
  case IA64::LD4:
  case IA64::LD4_NT1:
  case IA64::LD4_NTA:
  case IA64::LDFS:
  case IA64::LDFS_NT1:
  case IA64::LDFS_NTA:
    HWSize = 4;
    HWAlign = Align(4);
    return true;
  case IA64::LD8:
  case IA64::LD8_NT1:
  case IA64::LD8_NTA:
  case IA64::LD8_MOV:
  case IA64::LDFD:
  case IA64::LDFD_NT1:
  case IA64::LDFD_NTA:
  case IA64::LDF8:
  case IA64::LDF8_NT1:
  case IA64::LDF8_NTA:
  case IA64::PSEUDO_LD8_FI:
  case IA64::PSEUDO_LDBR_FI:
    HWSize = 8;
    HWAlign = Align(8);
    return true;
  case IA64::LDFE:
  case IA64::LDFE_NT1:
  case IA64::LDFE_NTA:
    HWSize = 10;
    HWAlign = Align(16);
    return true;
  default:
    return false;
  }
}

static bool isDirectInBoundsConstPoolLoad(const MachineInstr &LoadMI,
                                          const MachineFunction &MF,
                                          int64_t Offset, uint64_t AccessSize,
                                          Align ReqAlign) {
  if (LoadMI.getNumOperands() < 2 || !LoadMI.getOperand(1).isReg())
    return false;
  Register BaseReg = LoadMI.getOperand(1).getReg();
  if (!BaseReg.isVirtual())
    return false;

  const MachineInstr *DefMI = MF.getRegInfo().getUniqueVRegDef(BaseReg);
  if (!DefMI || DefMI->getOpcode() != IA64::PSEUDO_LOAD_GLOBAL_ADDR ||
      DefMI->getNumOperands() < 2 || !DefMI->getOperand(1).isCPI())
    return false;

  int CPI = DefMI->getOperand(1).getIndex();
  const MachineConstantPool *MCP = MF.getConstantPool();
  if (!MCP || CPI < 0 || static_cast<size_t>(CPI) >= MCP->getConstants().size())
    return false;

  const MachineConstantPoolEntry &Entry = MCP->getConstants()[CPI];
  if (Entry.isMachineConstantPoolEntry() || Entry.getAlign() < ReqAlign)
    return false;

  int64_t OpOff = DefMI->getOperand(1).getOffset();
  if (OpOff < 0 || Offset < 0)
    return false;
  if (Offset != 0 && Offset != OpOff)
    return false;

  uint64_t UOff = static_cast<uint64_t>(OpOff);
  if ((UOff % ReqAlign.value()) != 0)
    return false;
  uint64_t EntrySize = Entry.getSizeInBytes(MF.getDataLayout());
  return UOff <= EntrySize && AccessSize <= EntrySize - UOff;
}

static bool isSafeIA64MemOperand(const MachineInstr &LoadMI,
                                 const MachineMemOperand *MMO,
                                 const MachineFunction &MF, uint64_t HWSize,
                                 Align HWAlign) {
  if (!MMO || !MMO->isLoad() || MMO->isStore() || !MMO->isUnordered())
    return false;

  LocationSize LocSize = MMO->getSize();
  if (!LocSize.hasValue() || LocSize.isScalable())
    return false;
  uint64_t MMOSize = LocSize.getValue();
  if (MMOSize == 0 || MMOSize > 16)
    return false;

  uint64_t AccessSize = std::max(MMOSize, HWSize);
  // IA-64 enforces natural alignment on scalar loads (misaligned loads raise
  // an Unaligned Data Reference fault on Windows IA-64).
  Align ReqAlign = std::max(
      HWAlign,
      Align(std::min<uint64_t>(llvm::bit_ceil(AccessSize), uint64_t(16))));
  if (MMO->getAlign() < ReqAlign)
    return false;

  int64_t Offset = MMO->getOffset();
  const MachineFrameInfo &MFI = MF.getFrameInfo();

  if (const PseudoSourceValue *PSV = MMO->getPseudoValue()) {
    switch (PSV->kind()) {
    case PseudoSourceValue::GOT:
    case PseudoSourceValue::GlobalValueCallEntry: {
      if (Offset < 0 || AccessSize > 8)
        return false;
      uint64_t UOff = static_cast<uint64_t>(Offset);
      return (UOff % ReqAlign.value()) == 0 && UOff <= 8 - AccessSize;
    }
    case PseudoSourceValue::ConstantPool:
      return isDirectInBoundsConstPoolLoad(LoadMI, MF, Offset, AccessSize,
                                           ReqAlign);
    case PseudoSourceValue::FixedStack: {
      const auto *FSV = cast<FixedStackPseudoSourceValue>(PSV);
      int FI = FSV->getFrameIndex();
      if (MFI.isVariableSizedObjectIndex(FI) || MFI.isDeadObjectIndex(FI))
        return false;
      if (MFI.getObjectAlign(FI) < ReqAlign)
        return false;
      int64_t ObjSize = MFI.getObjectSize(FI);
      if (ObjSize <= 0 || Offset < 0)
        return false;
      uint64_t UOff = static_cast<uint64_t>(Offset);
      uint64_t UObj = static_cast<uint64_t>(ObjSize);
      return (UOff % ReqAlign.value()) == 0 && UOff <= UObj &&
             AccessSize <= UObj - UOff;
    }
    default:
      // Conservatively reject JumpTable (may be indexed above range guard)
      // and any other pseudo source values.
      return false;
    }
  }

  const Value *V = MMO->getValue();
  if (!V || !V->getType()->isPointerTy() || Offset < 0)
    return false;
  if (V->getType()->getPointerAddressSpace() != 0)
    return false;

  uint64_t UOff = static_cast<uint64_t>(Offset);
  if ((UOff % ReqAlign.value()) != 0)
    return false;
  if (UOff > UINT64_MAX - AccessSize)
    return false;
  uint64_t EndOffset = UOff + AccessSize;

  const DataLayout &DL = MF.getDataLayout();
  unsigned PtrBits = DL.getPointerTypeSizeInBits(V->getType());
  if (PtrBits == 0 || !isUIntN(PtrBits, EndOffset))
    return false;

  // Use context-independent SimplifyQuery (CtxI == nullptr) so only globally
  // valid dereferenceability & alignment (static allocas, sized non-weak
  // globals, dereferenceable function arguments) are accepted.
  return isDereferenceableAndAlignedPointer(
      V, ReqAlign, APInt(PtrBits, EndOffset), SimplifyQuery(DL));
}

bool IA64InstrInfo::isSafeMemoryAddress(const MachineInstr &LoadMI,
                                        const MachineFunction &MF) const {
  if (isPredicated(LoadMI))
    return false;
  if (!LoadMI.mayLoad() || LoadMI.mayStore() || LoadMI.hasOrderedMemoryRef() ||
      LoadMI.hasUnmodeledSideEffects() || LoadMI.memoperands_empty())
    return false;

  uint64_t TS = LoadMI.getDesc().TSFlags;
  if (IA64::getPostIncKind(TS) != IA64::PostInc_None || IA64::isLdfp(TS) ||
      IA64::isCheckLoad(TS) || IA64::getSpecKind(TS) != IA64::Spec_None ||
      IA64::getALATKind(TS) != IA64::ALAT_None)
    return false;

  uint64_t HWSize = 0;
  Align HWAlign;
  unsigned Opc = LoadMI.getOpcode();
  if (!getPlainIA64ScalarLoadLayout(Opc, HWSize, HWAlign))
    return false;

  if (Opc == IA64::PSEUDO_LD8_FI || Opc == IA64::PSEUDO_LDBR_FI ||
      Opc == IA64::PSEUDO_LDPR_FI) {
    if (LoadMI.getNumOperands() < 3 || !LoadMI.getOperand(1).isFI() ||
        !LoadMI.getOperand(2).isImm() || LoadMI.getOperand(2).getImm() != 0)
      return false;
  }

  for (const MachineMemOperand *MMO : LoadMI.memoperands()) {
    if (!isSafeIA64MemOperand(LoadMI, MMO, MF, HWSize, HWAlign))
      return false;
  }
  return true;
}

bool IA64InstrInfo::canSpeculateLoad(const MachineInstr &LoadMI,
                                     SpecLoadKind Kind) const {
  if (Kind == SpecLoadKind::None)
    return false;
  if (isPredicated(LoadMI))
    return false;
  if (!LoadMI.mayLoad() || LoadMI.mayStore() || LoadMI.hasOrderedMemoryRef() ||
      LoadMI.hasUnmodeledSideEffects() || LoadMI.memoperands_empty())
    return false;

  for (const MachineMemOperand *MMO : LoadMI.memoperands()) {
    if (!MMO || !MMO->isLoad() || MMO->isStore() || !MMO->isUnordered() ||
        MMO->isVolatile())
      return false;
  }

  uint64_t TS = LoadMI.getDesc().TSFlags;
  if (IA64::getPostIncKind(TS) != IA64::PostInc_None || IA64::isLdfp(TS) ||
      IA64::isCheckLoad(TS) || IA64::getSpecKind(TS) != IA64::Spec_None ||
      IA64::getALATKind(TS) != IA64::ALAT_None)
    return false;

  const IA64::SpecLoadEntry *Entry =
      IA64::lookupSpecLoadByBase(LoadMI.getOpcode());
  if (!Entry)
    return false;
  if (Kind == SpecLoadKind::ControlSpec && Entry->ControlSpec == 0)
    return false;
  if (Kind == SpecLoadKind::DataSpec &&
      (Entry->DataSpec == 0 || Entry->CheckClr == 0))
    return false;
  if (Kind == SpecLoadKind::ControlDataSpec &&
      (Entry->ControlDataSpec == 0 || Entry->CheckClr == 0))
    return false;

  // Require standard single-def scalar load shape: (dst, base, qp=p0).
  if (LoadMI.getNumOperands() < 3)
    return false;
  const MachineOperand &DstOp = LoadMI.getOperand(0);
  const MachineOperand &BaseOp = LoadMI.getOperand(1);
  if (!DstOp.isReg() || !DstOp.isDef() || !DstOp.getReg().isVirtual() ||
      DstOp.isDead())
    return false;
  if (!BaseOp.isReg() || BaseOp.isDef() || BaseOp.isUndef() ||
      !BaseOp.getReg().isValid() || BaseOp.getReg() == IA64::R0)
    return false;
  if (const MachineBasicBlock *MBB = LoadMI.getParent()) {
    const MachineFunction *MF = MBB->getParent();
    // Respect the EH personality guard on deferred-fault speculative loads
    // (ld*.s / ld*.sa) inside personality-bearing EH/SEH functions.
    if ((Kind == SpecLoadKind::ControlSpec ||
         Kind == SpecLoadKind::ControlDataSpec) &&
        MF->getFunction().hasPersonalityFn())
      return false;
    const MachineRegisterInfo &MRI = MF->getRegInfo();
    const TargetRegisterClass *RC = MRI.getRegClass(DstOp.getReg());
    if (!IA64::GRRegClass.hasSubClassEq(RC) &&
        !IA64::FRRegClass.hasSubClassEq(RC))
      return false;
  }
  return true;
}

namespace {

struct DecomposedIA64Addr {
  Register RootReg;
  Register IndexReg;
  int64_t IndexShift = 0;
  int FrameIndex = std::numeric_limits<int>::min();
  int64_t ConstOffset = 0;
  bool HasFI = false;
  bool HasIndex = false;
  bool IsShlAddP4 = false;
  bool HasComplexIndex = false;
};

DecomposedIA64Addr decomposeIA64Address(Register AddrReg,
                                        const MachineRegisterInfo &MRI) {
  DecomposedIA64Addr Res;
  Res.RootReg = AddrReg;
  Register Cur = AddrReg;

  for (unsigned Depth = 0; Depth < 4 && Cur.isVirtual(); ++Depth) {
    const MachineInstr *DefMI = MRI.getUniqueVRegDef(Cur);
    if (!DefMI)
      break;
    unsigned Opc = DefMI->getOpcode();
    if (DefMI->isCopy() && DefMI->getNumOperands() >= 2 &&
        DefMI->getOperand(1).isReg()) {
      Cur = DefMI->getOperand(1).getReg();
      Res.RootReg = Cur;
      continue;
    }
    if ((Opc == IA64::ADDS || Opc == IA64::ADDL) &&
        DefMI->getNumOperands() >= 3 && DefMI->getOperand(1).isImm() &&
        DefMI->getOperand(2).isReg()) {
      int64_t NewOff = 0;
      if (llvm::AddOverflow(Res.ConstOffset, DefMI->getOperand(1).getImm(),
                            NewOff)) {
        Res.HasComplexIndex = true;
        break;
      }
      Res.ConstOffset = NewOff;
      Cur = DefMI->getOperand(2).getReg();
      Res.RootReg = Cur;
      continue;
    }
    if (Opc == IA64::PSEUDO_FI_ADDR && DefMI->getNumOperands() >= 3 &&
        DefMI->getOperand(1).isFI() && DefMI->getOperand(2).isImm()) {
      int64_t NewOff = 0;
      if (llvm::AddOverflow(Res.ConstOffset, DefMI->getOperand(2).getImm(),
                            NewOff)) {
        Res.HasComplexIndex = true;
        break;
      }
      Res.HasFI = true;
      Res.FrameIndex = DefMI->getOperand(1).getIndex();
      Res.ConstOffset = NewOff;
      Res.RootReg = Register();
      break;
    }
    if (Opc == IA64::AND_IMM && DefMI->getNumOperands() >= 3 &&
        DefMI->getOperand(1).isImm() && DefMI->getOperand(2).isReg()) {
      int64_t Mask = DefMI->getOperand(1).getImm();
      if (Mask < 0 && llvm::isPowerOf2_64(static_cast<uint64_t>(-Mask))) {
        // Alignment rounding (e.g., `and r = -8, base`) stays within the same
        // underlying base pointer; mark HasComplexIndex so same-base stores
        // conservatively block futile ALAT speculation.
        Res.HasComplexIndex = true;
        Cur = DefMI->getOperand(2).getReg();
        Res.RootReg = Cur;
        continue;
      }
    }
    if ((Opc == IA64::SHLADD || Opc == IA64::SHLADDP4) &&
        DefMI->getNumOperands() >= 4 && DefMI->getOperand(1).isReg() &&
        DefMI->getOperand(2).isImm() && DefMI->getOperand(3).isReg()) {
      // shladd r1 = r2, ct, r3: r3 is the base pointer, r2 << ct is the index.
      if (Res.HasIndex) {
        Res.HasComplexIndex = true;
      } else {
        Res.HasIndex = true;
        Res.IsShlAddP4 = (Opc == IA64::SHLADDP4);
        Res.IndexReg = DefMI->getOperand(1).getReg();
        Res.IndexShift = DefMI->getOperand(2).getImm();
      }
      Cur = DefMI->getOperand(3).getReg();
      Res.RootReg = Cur;
      continue;
    }
    break;
  }
  return Res;
}

bool rangesMayOverlap(int64_t OffA, uint64_t SizeA, int64_t OffB,
                      uint64_t SizeB) {
  if (SizeA == 0 || SizeB == 0)
    return true;
  if (OffA <= OffB)
    return (static_cast<uint64_t>(OffB) - static_cast<uint64_t>(OffA)) < SizeA;
  return (static_cast<uint64_t>(OffA) - static_cast<uint64_t>(OffB)) < SizeB;
}

bool mayDecomposedIndexCollide(const DecomposedIA64Addr &A, uint64_t SizeA,
                               const DecomposedIA64Addr &B, uint64_t SizeB) {
  if (A.HasComplexIndex || B.HasComplexIndex || A.HasIndex != B.HasIndex)
    return true;
  if (A.HasIndex && (A.IsShlAddP4 != B.IsShlAddP4 ||
                     A.IndexReg != B.IndexReg ||
                     A.IndexShift != B.IndexShift))
    return false;
  return rangesMayOverlap(A.ConstOffset, SizeA, B.ConstOffset, SizeB);
}

bool extractStoreBaseAndFI(const MachineInstr &StoreMI, Register &OutBaseReg,
                           int &OutFI, int64_t &OutFIOff) {
  unsigned Opc = StoreMI.getOpcode();
  if (Opc == IA64::PSEUDO_ST8_FI || Opc == IA64::PSEUDO_ST8_SPILL_FI ||
      Opc == IA64::PSEUDO_STF_SPILL_FI || Opc == IA64::PSEUDO_STBR_FI ||
      Opc == IA64::PSEUDO_STPR_FI) {
    if (StoreMI.getNumOperands() >= 3 && StoreMI.getOperand(1).isFI() &&
        StoreMI.getOperand(2).isImm()) {
      OutFI = StoreMI.getOperand(1).getIndex();
      OutFIOff = StoreMI.getOperand(2).getImm();
      return true;
    }
    return false;
  }

  uint64_t TS = StoreMI.getDesc().TSFlags;
  unsigned BaseOpIdx =
      (IA64::getPostIncKind(TS) != IA64::PostInc_None) ? 1U : 0U;
  if (StoreMI.getNumOperands() > BaseOpIdx &&
      StoreMI.getOperand(BaseOpIdx).isReg() &&
      !StoreMI.getOperand(BaseOpIdx).isDef()) {
    OutBaseReg = StoreMI.getOperand(BaseOpIdx).getReg();
    return OutBaseReg.isValid();
  }
  return false;
}

bool hasIdenticalAddOperands(Register RegA, Register RegB,
                             const MachineRegisterInfo &MRI) {
  if (!RegA.isVirtual() || !RegB.isVirtual())
    return false;
  const MachineInstr *DefA = MRI.getUniqueVRegDef(RegA);
  const MachineInstr *DefB = MRI.getUniqueVRegDef(RegB);
  if (!DefA || !DefB || DefA->getOpcode() != IA64::ADD ||
      DefB->getOpcode() != IA64::ADD || DefA->getNumOperands() < 3 ||
      DefB->getNumOperands() < 3)
    return false;
  Register A1 = DefA->getOperand(1).isReg() ? DefA->getOperand(1).getReg()
                                            : Register();
  Register A2 = DefA->getOperand(2).isReg() ? DefA->getOperand(2).getReg()
                                            : Register();
  Register B1 = DefB->getOperand(1).isReg() ? DefB->getOperand(1).getReg()
                                            : Register();
  Register B2 = DefB->getOperand(2).isReg() ? DefB->getOperand(2).getReg()
                                            : Register();
  if (!A1.isValid() || !A2.isValid() || !B1.isValid() || !B2.isValid())
    return false;
  return (A1 == B1 && A2 == B2) || (A1 == B2 && A2 == B1);
}

} // end anonymous namespace

bool IA64InstrInfo::canAdvanceLoadAcrossStore(const MachineInstr &LoadMI,
                                              const MachineInstr &StoreMI,
                                              AAResults *AA) const {
  if (!canSpeculateLoad(LoadMI, SpecLoadKind::DataSpec))
    return false;
  if (!StoreMI.mayStore() || StoreMI.mayLoad() ||
      StoreMI.hasOrderedMemoryRef() || StoreMI.hasUnmodeledSideEffects() ||
      StoreMI.isCall() || StoreMI.isInlineAsm() || StoreMI.memoperands_empty())
    return false;

  for (const MachineMemOperand *SMMO : StoreMI.memoperands()) {
    if (!SMMO || !SMMO->isStore() || !SMMO->isUnordered() || SMMO->isVolatile())
      return false;
  }

  const MachineBasicBlock *MBB = LoadMI.getParent();
  if (!MBB)
    return false;
  const MachineRegisterInfo &MRI = MBB->getParent()->getRegInfo();

  Register LoadBaseReg = LoadMI.getOperand(1).getReg();
  Register StoreBaseReg;
  int StoreFI = std::numeric_limits<int>::min();
  int64_t StoreFIOff = 0;
  bool HasStoreBase =
      extractStoreBaseAndFI(StoreMI, StoreBaseReg, StoreFI, StoreFIOff);
  if (!HasStoreBase)
    return false;

  // Reject identical base pointer register immediately (100% ALAT miss!).
  if (StoreBaseReg.isValid() && LoadBaseReg == StoreBaseReg)
    return false;

  uint64_t LoadSize = 0;
  if (LoadMI.hasOneMemOperand()) {
    LocationSize LS = (*LoadMI.memoperands_begin())->getSize();
    if (LS.hasValue() && !LS.isScalable())
      LoadSize = LS.getValue();
  }
  uint64_t StoreSize = 0;
  if (StoreMI.hasOneMemOperand()) {
    LocationSize SS = (*StoreMI.memoperands_begin())->getSize();
    if (SS.hasValue() && !SS.isScalable())
      StoreSize = SS.getValue();
  }

  DecomposedIA64Addr LoadAddr = decomposeIA64Address(LoadBaseReg, MRI);
  DecomposedIA64Addr StoreAddr;
  if (StoreBaseReg.isValid()) {
    StoreAddr = decomposeIA64Address(StoreBaseReg, MRI);
  } else {
    StoreAddr.HasFI = true;
    StoreAddr.FrameIndex = StoreFI;
    StoreAddr.ConstOffset = StoreFIOff;
  }

  // Reject same stack slot or same base pointer register with guaranteed
  // overlapping offset (100% ALAT invalidation / wasted cycles), while
  // permitting distinct pointers (e.g. a[i] vs b[i]), distinct struct fields
  // on the same indexed element (arr[i].x vs arr[i].y), and distinct indices
  // on the same array (arr[i] vs arr[j]).
  if (LoadAddr.HasFI && StoreAddr.HasFI &&
      LoadAddr.FrameIndex == StoreAddr.FrameIndex &&
      mayDecomposedIndexCollide(LoadAddr, LoadSize, StoreAddr, StoreSize))
    return false;
  if (LoadAddr.RootReg.isValid() && StoreAddr.RootReg.isValid()) {
    if ((LoadAddr.RootReg == StoreAddr.RootReg ||
         hasIdenticalAddOperands(LoadAddr.RootReg, StoreAddr.RootReg, MRI)) &&
        mayDecomposedIndexCollide(LoadAddr, LoadSize, StoreAddr, StoreSize))
      return false;
  }

  // MMO and AliasAnalysis MustAlias / PartialAlias / FixedStack guardrails.
  const DataLayout &DL = MBB->getParent()->getDataLayout();
  for (const MachineMemOperand *LMMO : LoadMI.memoperands()) {
    LocationSize LSize = LMMO->getSize();
    uint64_t LW =
        (LSize.hasValue() && !LSize.isScalable()) ? LSize.getValue() : 0;
    for (const MachineMemOperand *SMMO : StoreMI.memoperands()) {
      LocationSize SSize = SMMO->getSize();
      uint64_t SW =
          (SSize.hasValue() && !SSize.isScalable()) ? SSize.getValue() : 0;

      const PseudoSourceValue *LPSV = LMMO->getPseudoValue();
      const PseudoSourceValue *SPSV = SMMO->getPseudoValue();
      if (LPSV && SPSV) {
        const auto *LFS = dyn_cast<FixedStackPseudoSourceValue>(LPSV);
        const auto *SFS = dyn_cast<FixedStackPseudoSourceValue>(SPSV);
        if (LFS && SFS && LFS->getFrameIndex() == SFS->getFrameIndex())
          return false;
        if (LPSV == SPSV &&
            rangesMayOverlap(LMMO->getOffset(), LW, SMMO->getOffset(), SW))
          return false;
      }

      const Value *LV = LMMO->getValue();
      const Value *SV = SMMO->getValue();
      if (!LV || !SV)
        continue;
      if (!LV->getType()->isPointerTy() || !SV->getType()->isPointerTy())
        return false;
      if (LV->getType()->getPointerAddressSpace() !=
          SV->getType()->getPointerAddressSpace())
        return false;

      if (LV == SV) {
        if (rangesMayOverlap(LMMO->getOffset(), LW, SMMO->getOffset(), SW))
          return false;
        continue;
      }

      if (AA) {
        int64_t LOff = LMMO->getOffset();
        int64_t SOff = SMMO->getOffset();
        if (LOff == 0 && SOff == 0) {
          AliasResult AR =
              AA->alias(MemoryLocation(LV, LSize, LMMO->getAAInfo()),
                        MemoryLocation(SV, SSize, SMMO->getAAInfo()));
          if (AR == AliasResult::MustAlias || AR == AliasResult::PartialAlias)
            return false;
        } else {
          unsigned PtrBits = DL.getIndexTypeSizeInBits(LV->getType());
          APInt LAcc(PtrBits, 0, true), SAcc(PtrBits, 0, true);
          const Value *LBase = LV->stripAndAccumulateConstantOffsets(
              DL, LAcc, /*AllowNonInbounds=*/true);
          const Value *SBase = SV->stripAndAccumulateConstantOffsets(
              DL, SAcc, /*AllowNonInbounds=*/true);
          bool BaseMustAlias = (LBase == SBase);
          if (!BaseMustAlias) {
            AliasResult BaseAR =
                AA->alias(MemoryLocation(LBase, LocationSize::precise(1)),
                          MemoryLocation(SBase, LocationSize::precise(1)));
            BaseMustAlias = (BaseAR == AliasResult::MustAlias);
          }
          if (BaseMustAlias) {
            bool LOver = false, SOver = false;
            APInt LTot = LAcc.sextOrTrunc(64).sadd_ov(APInt(64, LOff, true), LOver);
            APInt STot = SAcc.sextOrTrunc(64).sadd_ov(APInt(64, SOff, true), SOver);
            if (LOver || SOver ||
                rangesMayOverlap(LTot.getSExtValue(), LW, STot.getSExtValue(),
                                 SW))
              return false;
          }
        }
      }
    }
  }

  return true;
}

bool IA64InstrInfo::convertToSpeculativeLoad(MachineInstr &LoadMI,
                                             SpecLoadKind Kind) const {
  if (Kind == SpecLoadKind::None)
    return false;
  const IA64::SpecLoadEntry *Entry =
      IA64::lookupSpecLoadByBase(LoadMI.getOpcode());
  if (!Entry)
    return false;

  unsigned NewOpc = 0;
  switch (Kind) {
  case SpecLoadKind::ControlSpec:
    NewOpc = Entry->ControlSpec;
    break;
  case SpecLoadKind::DataSpec:
    NewOpc = Entry->DataSpec;
    break;
  case SpecLoadKind::ControlDataSpec:
    NewOpc = Entry->ControlDataSpec;
    break;
  case SpecLoadKind::None:
    return false;
  }
  if (NewOpc == 0)
    return false;

  LoadMI.setDesc(get(NewOpc));
  if ((Kind == SpecLoadKind::ControlSpec ||
       Kind == SpecLoadKind::ControlDataSpec)) {
    if (MachineBasicBlock *MBB = LoadMI.getParent()) {
      MachineFunction &MF = *MBB->getParent();
      const MachineRegisterInfo &MRI = MF.getRegInfo();
      Register DstReg = LoadMI.getOperand(0).getReg();
      if (DstReg.isVirtual() &&
          IA64::GRRegClass.hasSubClassEq(MRI.getRegClass(DstReg))) {
        MF.getInfo<IA64MachineFunctionInfo>()->setHasControlSpecGRLoads(true);
      }
    }
  }
  return true;
}

Register IA64InstrInfo::getSpecLoadBaseReg(const MachineInstr &LoadMI) const {
  if (LoadMI.getNumOperands() < 3)
    return Register();
  const MachineOperand &BaseOp = LoadMI.getOperand(1);
  if (!BaseOp.isReg() || BaseOp.isDef() || BaseOp.isUndef() ||
      !BaseOp.getReg().isValid())
    return Register();
  return BaseOp.getReg();
}

bool IA64InstrInfo::rewriteSpecLoadBaseReg(MachineInstr &LoadMI,
                                           Register OldBase,
                                           Register NewBase) const {
  if (LoadMI.getNumOperands() < 3 || !OldBase.isValid() || !NewBase.isValid())
    return false;
  MachineOperand &BaseOp = LoadMI.getOperand(1);
  if (!BaseOp.isReg() || BaseOp.isDef() || BaseOp.getReg() != OldBase)
    return false;
  BaseOp.setReg(NewBase);
  BaseOp.setIsKill(false);
  return true;
}

TargetInstrInfo::SpeculativeCheckInfo IA64InstrInfo::createSpeculativeCheck(
    MachineBasicBlock &HomeBB, MachineBasicBlock::iterator HomePos,
    MachineInstr &SpecLoadMI, SpecLoadKind Kind,
    ArrayRef<Register> /*LiveSliceRegs*/) const {
  return createSpeculativeCheckWithBase(HomeBB, HomePos, SpecLoadMI, Kind,
                                        Register());
}

TargetInstrInfo::SpeculativeCheckInfo
IA64InstrInfo::createSpeculativeCheckWithBase(
    MachineBasicBlock &HomeBB, MachineBasicBlock::iterator HomePos,
    MachineInstr &SpecLoadMI, SpecLoadKind Kind, Register CheckBaseReg) const {
  if (Kind == SpecLoadKind::None)
    return {};

  const IA64::SpecLoadEntry *Entry = nullptr;
  switch (Kind) {
  case SpecLoadKind::ControlSpec:
    Entry = IA64::lookupSpecLoadByControlSpec(SpecLoadMI.getOpcode());
    break;
  case SpecLoadKind::DataSpec:
    Entry = IA64::lookupSpecLoadByDataSpec(SpecLoadMI.getOpcode());
    break;
  case SpecLoadKind::ControlDataSpec:
    Entry = IA64::lookupSpecLoadByControlDataSpec(SpecLoadMI.getOpcode());
    break;
  case SpecLoadKind::None:
    return {};
  }
  if (!Entry || Entry->Base == 0)
    return {};

  Register SpecVal = SpecLoadMI.getOperand(0).getReg();
  Register BaseReg =
      CheckBaseReg.isValid() ? CheckBaseReg : SpecLoadMI.getOperand(1).getReg();
  assert(SpecVal.isVirtual() && "Speculative load destination must be virtual");

  MachineFunction &MF = *HomeBB.getParent();
  MachineRegisterInfo &MRI = MF.getRegInfo();
  const TargetRegisterClass *RC = MRI.getRegClass(SpecVal);
  bool IsFR = IA64::FRRegClass.hasSubClassEq(RC);
  Register CheckedVal = MRI.createVirtualRegister(RC);

  // Rewrite all existing uses of SpecVal (including downstream PHIs and debug
  // uses — all dominated by HomePos in pure SSA) to CheckedVal before inserting
  // CheckMI so CheckMI becomes the sole user of SpecVal.
  for (MachineOperand &MO : llvm::make_early_inc_range(MRI.use_operands(SpecVal))) {
    MO.setReg(CheckedVal);
    if (!MO.isDebug())
      MO.setIsKill(false);
  }

  if (BaseReg.isVirtual())
    MRI.clearKillFlags(BaseReg);

  DebugLoc DL = SpecLoadMI.getDebugLoc();
  if (Kind == SpecLoadKind::ControlSpec) {
    unsigned CheckOpc = IsFR ? IA64::PSEUDO_CHK_S_FR : IA64::PSEUDO_CHK_S_GR;
    MachineInstrBuilder MIB =
        BuildMI(HomeBB, HomePos, DL, get(CheckOpc), CheckedVal)
            .addReg(SpecVal)
            .addReg(BaseReg)
            .addImm(Entry->Base)
            .addReg(IA64::P0);
    MIB.cloneMemRefs(SpecLoadMI);
    return {MIB.getInstr(), /*NeedsRecoveryBlock=*/true};
  }

  // DataSpec (ld*.a) and ControlDataSpec (ld*.sa): materialize inline
  // two-address tied PSEUDO_LD_C_{GR,FR} -> hardware ld*.c.clr (zero cold stub!).
  if (Entry->CheckClr == 0)
    return {};
  unsigned CheckPseudoOpc = IsFR ? IA64::PSEUDO_LD_C_FR : IA64::PSEUDO_LD_C_GR;
  int64_t IsNaTSpec = (Kind == SpecLoadKind::ControlDataSpec) ? 1 : 0;
  MachineInstrBuilder MIB =
      BuildMI(HomeBB, HomePos, DL, get(CheckPseudoOpc), CheckedVal)
          .addReg(SpecVal)
          .addReg(BaseReg)
          .addImm(Entry->CheckClr)
          .addImm(IsNaTSpec)
          .addReg(IA64::P0);
  MIB.cloneMemRefs(SpecLoadMI);
  return {MIB.getInstr(), /*NeedsRecoveryBlock=*/false};
}

namespace {

struct ReplayALUSpec {
  bool IsRegReg = false;
  Register OtherReg;
  int64_t Imm1 = 0;
  int64_t Imm2 = 0;
  int64_t RegPos = 0; // 0 = LoadDst in r2, 1 = LoadDst in r3
};

static bool analyzeNaTPropagatingReplayALU(const MachineInstr &AluMI,
                                           Register LoadDstReg,
                                           ReplayALUSpec &Out) {
  unsigned Opc = AluMI.getOpcode();
  if (!isNaTPropagatingReplayALU(Opc) || AluMI.getNumOperands() < 3)
    return false;
  if (!AluMI.getOperand(0).isReg() || !AluMI.getOperand(0).isDef() ||
      !AluMI.getOperand(0).getReg().isVirtual())
    return false;
  // Require unpredicated ALU instruction (QP == P0).
  int PIdx = AluMI.findFirstPredOperandIdx();
  if (PIdx == -1 || !AluMI.getOperand(PIdx).isReg() ||
      AluMI.getOperand(PIdx).getReg() != IA64::P0)
    return false;

  switch (Opc) {
  case IA64::ADDS:
  case IA64::ADDP4_IMM:
  case IA64::SUB_IMM:
  case IA64::AND_IMM:
  case IA64::ANDCM_IMM:
  case IA64::OR_IMM:
  case IA64::XOR_IMM: {
    if (!AluMI.getOperand(1).isImm() || !AluMI.getOperand(2).isReg() ||
        AluMI.getOperand(2).getReg() != LoadDstReg)
      return false;
    Out.IsRegReg = false;
    Out.Imm1 = AluMI.getOperand(1).getImm();
    return true;
  }
  case IA64::EXTR:
  case IA64::EXTR_U:
  case IA64::DEP_Z: {
    if (AluMI.getNumOperands() < 5 || !AluMI.getOperand(1).isReg() ||
        AluMI.getOperand(1).getReg() != LoadDstReg ||
        !AluMI.getOperand(2).isImm() || !AluMI.getOperand(3).isImm())
      return false;
    Out.IsRegReg = false;
    Out.Imm1 = AluMI.getOperand(2).getImm();
    Out.Imm2 = AluMI.getOperand(3).getImm();
    return true;
  }
  case IA64::ZXT1:
  case IA64::ZXT2:
  case IA64::ZXT4:
  case IA64::SXT1:
  case IA64::SXT2:
  case IA64::SXT4: {
    if (!AluMI.getOperand(1).isReg() ||
        AluMI.getOperand(1).getReg() != LoadDstReg)
      return false;
    Out.IsRegReg = false;
    return true;
  }
  case IA64::ADD:
  case IA64::SUB:
  case IA64::ADDP4:
  case IA64::AND:
  case IA64::ANDCM:
  case IA64::OR:
  case IA64::XOR:
  case IA64::SHL:
  case IA64::SHR:
  case IA64::SHR_U:
  case IA64::MIX1_R:
  case IA64::MIX2_R:
  case IA64::MIX4_R:
  case IA64::PMPY2_R:
  case IA64::PMPY2_L: {
    if (!AluMI.getOperand(1).isReg() || !AluMI.getOperand(2).isReg())
      return false;
    Register R2 = AluMI.getOperand(1).getReg();
    Register R3 = AluMI.getOperand(2).getReg();
    if (R2 == LoadDstReg && R3 != LoadDstReg) {
      Out.IsRegReg = true;
      Out.OtherReg = R3;
      Out.RegPos = 0;
      return true;
    }
    if (R3 == LoadDstReg && R2 != LoadDstReg) {
      Out.IsRegReg = true;
      Out.OtherReg = R2;
      Out.RegPos = 1;
      return true;
    }
    return false;
  }
  case IA64::PMPYSHR2:
  case IA64::PMPYSHR2_U: {
    if (AluMI.getNumOperands() < 5 || !AluMI.getOperand(1).isReg() ||
        !AluMI.getOperand(2).isReg() || !AluMI.getOperand(3).isImm())
      return false;
    Register R2 = AluMI.getOperand(1).getReg();
    Register R3 = AluMI.getOperand(2).getReg();
    Out.Imm1 = AluMI.getOperand(3).getImm();
    if (R2 == LoadDstReg && R3 != LoadDstReg) {
      Out.IsRegReg = true;
      Out.OtherReg = R3;
      Out.RegPos = 0;
      return true;
    }
    if (R3 == LoadDstReg && R2 != LoadDstReg) {
      Out.IsRegReg = true;
      Out.OtherReg = R2;
      Out.RegPos = 1;
      return true;
    }
    return false;
  }
  case IA64::MUX2: {
    if (AluMI.getNumOperands() < 4 || !AluMI.getOperand(1).isReg() ||
        AluMI.getOperand(1).getReg() != LoadDstReg ||
        !AluMI.getOperand(2).isImm())
      return false;
    Out.IsRegReg = false;
    Out.Imm1 = AluMI.getOperand(2).getImm();
    return true;
  }
  case IA64::SHLADD: {
    if (AluMI.getNumOperands() < 5 || !AluMI.getOperand(1).isReg() ||
        !AluMI.getOperand(2).isImm() || !AluMI.getOperand(3).isReg())
      return false;
    Register R2 = AluMI.getOperand(1).getReg();
    Register R3 = AluMI.getOperand(3).getReg();
    Out.Imm1 = AluMI.getOperand(2).getImm();
    if (R2 == LoadDstReg && R3 != LoadDstReg) {
      Out.IsRegReg = true;
      Out.OtherReg = R3;
      Out.RegPos = 0;
      return true;
    }
    if (R3 == LoadDstReg && R2 != LoadDstReg) {
      Out.IsRegReg = true;
      Out.OtherReg = R2;
      Out.RegPos = 1;
      return true;
    }
    return false;
  }
  default:
    return false;
  }
}

} // end anonymous namespace

bool IA64InstrInfo::canSpeculateDependentALU(const MachineInstr &AluMI,
                                             const MachineInstr &LoadMI,
                                             Register LoadDstReg) const {
  if (!LoadDstReg.isVirtual() || isPredicated(AluMI))
    return false;
  const MachineBasicBlock *MBB = LoadMI.getParent();
  if (!MBB || !MBB->getParent())
    return false;
  ReplayALUSpec Spec;
  if (!analyzeNaTPropagatingReplayALU(AluMI, LoadDstReg, Spec))
    return false;

  const MachineRegisterInfo &MRI = MBB->getParent()->getRegInfo();
  // Only GR control-speculative loads propagate integer NaT bits through GR
  // ALU ops (Intel SDM Vol. 1 §4.4.5).
  if (!IA64::GRRegClass.hasSubClassEq(MRI.getRegClass(LoadDstReg)))
    return false;
  if (!IA64::GRRegClass.hasSubClassEq(
          MRI.getRegClass(AluMI.getOperand(0).getReg())))
    return false;
  if (Spec.IsRegReg && Spec.OtherReg.isValid()) {
    if (Spec.OtherReg.isPhysical())
      return Spec.OtherReg == IA64::R0;
    if (!IA64::GRRegClass.hasSubClassEq(MRI.getRegClass(Spec.OtherReg)))
      return false;
  }
  return true;
}

TargetInstrInfo::SpeculativeCheckInfo
IA64InstrInfo::createSpeculativeChainCheck(MachineBasicBlock &HomeBB,
                                           MachineBasicBlock::iterator HomePos,
                                           MachineInstr &SpecLoadMI,
                                           MachineInstr &SpecAluMI,
                                           SpecLoadKind Kind) const {
  if (Kind != SpecLoadKind::ControlSpec)
    return {};
  const IA64::SpecLoadEntry *Entry =
      IA64::lookupSpecLoadByControlSpec(SpecLoadMI.getOpcode());
  if (!Entry || Entry->Base == 0)
    return {};

  Register LoadVal = SpecLoadMI.getOperand(0).getReg();
  Register BaseReg = SpecLoadMI.getOperand(1).getReg();
  Register AluVal = SpecAluMI.getOperand(0).getReg();
  assert(LoadVal.isVirtual() && AluVal.isVirtual() &&
         "Speculative chain load and ALU destinations must be virtual");

  ReplayALUSpec Spec;
  if (!analyzeNaTPropagatingReplayALU(SpecAluMI, LoadVal, Spec))
    return {};

  MachineFunction &MF = *HomeBB.getParent();
  MachineRegisterInfo &MRI = MF.getRegInfo();
  const TargetRegisterClass *RC = MRI.getRegClass(AluVal);
  Register CheckedVal = MRI.createVirtualRegister(RC);

  for (MachineOperand &MO : llvm::make_early_inc_range(MRI.use_operands(AluVal))) {
    MO.setReg(CheckedVal);
    if (!MO.isDebug())
      MO.setIsKill(false);
  }

  if (BaseReg.isVirtual())
    MRI.clearKillFlags(BaseReg);
  if (Spec.IsRegReg && Spec.OtherReg.isVirtual())
    MRI.clearKillFlags(Spec.OtherReg);

  DebugLoc DL = SpecAluMI.getDebugLoc();
  if (!DL)
    DL = SpecLoadMI.getDebugLoc();

  if (Spec.IsRegReg) {
    MachineInstrBuilder MIB =
        BuildMI(HomeBB, HomePos, DL, get(IA64::PSEUDO_CHK_S_CHAIN_REG_GR),
                CheckedVal)
            .addReg(AluVal)
            .addReg(BaseReg)
            .addReg(Spec.OtherReg)
            .addImm(Entry->Base)
            .addImm(SpecAluMI.getOpcode())
            .addImm(Spec.Imm1)
            .addImm(Spec.RegPos)
            .addImm(/*alu_first=*/0)
            .addReg(IA64::P0);
    MIB.cloneMemRefs(SpecLoadMI);
    return {MIB.getInstr(), /*NeedsRecoveryBlock=*/true};
  }

  MachineInstrBuilder MIB =
      BuildMI(HomeBB, HomePos, DL, get(IA64::PSEUDO_CHK_S_CHAIN_IMM_GR),
              CheckedVal)
          .addReg(AluVal)
          .addReg(BaseReg)
          .addImm(Entry->Base)
          .addImm(SpecAluMI.getOpcode())
          .addImm(Spec.Imm1)
          .addImm(Spec.Imm2)
          .addImm(/*alu_first=*/0)
          .addReg(IA64::P0);
  MIB.cloneMemRefs(SpecLoadMI);
  return {MIB.getInstr(), /*NeedsRecoveryBlock=*/true};
}

bool IA64InstrInfo::canSpeculateAddrLoadChain(const MachineInstr &AddrMI,
                                              const MachineInstr &LoadMI,
                                              Register CheckedBaseReg) const {
  if (!CheckedBaseReg.isVirtual() || isPredicated(AddrMI))
    return false;
  if (!canSpeculateLoad(LoadMI, SpecLoadKind::ControlSpec))
    return false;
  const MachineBasicBlock *MBB = LoadMI.getParent();
  if (!MBB || !MBB->getParent())
    return false;
  const MachineRegisterInfo &MRI = MBB->getParent()->getRegInfo();

  // Address-then-load recovery replays `AluOp DstReg = f(BaseReg, ...)` then
  // `ldX DstReg = [DstReg]`, which requires a GR load destination.
  Register LoadDstReg = LoadMI.getOperand(0).getReg();
  if (!LoadDstReg.isVirtual() ||
      !IA64::GRRegClass.hasSubClassEq(MRI.getRegClass(LoadDstReg)))
    return false;
  if (!IA64::GRRegClass.hasSubClassEq(MRI.getRegClass(CheckedBaseReg)))
    return false;

  ReplayALUSpec Spec;
  if (!analyzeNaTPropagatingReplayALU(AddrMI, CheckedBaseReg, Spec))
    return false;
  Register AddrDstReg = AddrMI.getOperand(0).getReg();
  if (AddrDstReg != LoadMI.getOperand(1).getReg() ||
      !IA64::GRRegClass.hasSubClassEq(MRI.getRegClass(AddrDstReg)))
    return false;
  if (Spec.IsRegReg && Spec.OtherReg.isValid()) {
    if (Spec.OtherReg.isPhysical())
      return Spec.OtherReg == IA64::R0;
    if (!IA64::GRRegClass.hasSubClassEq(MRI.getRegClass(Spec.OtherReg)))
      return false;
  }
  return true;
}

TargetInstrInfo::SpeculativeCheckInfo
IA64InstrInfo::createSpeculativeAddrLoadCheck(
    MachineBasicBlock &HomeBB, MachineBasicBlock::iterator HomePos,
    MachineInstr &SpecAddrMI, MachineInstr &SpecLoadMI, Register CheckedBaseReg,
    SpecLoadKind Kind) const {
  if (Kind != SpecLoadKind::ControlSpec || !CheckedBaseReg.isVirtual())
    return {};
  const IA64::SpecLoadEntry *Entry =
      IA64::lookupSpecLoadByControlSpec(SpecLoadMI.getOpcode());
  if (!Entry || Entry->Base == 0)
    return {};

  Register LoadVal = SpecLoadMI.getOperand(0).getReg();
  ReplayALUSpec Spec;
  if (!LoadVal.isVirtual() ||
      !analyzeNaTPropagatingReplayALU(SpecAddrMI, CheckedBaseReg, Spec))
    return {};

  MachineFunction &MF = *HomeBB.getParent();
  MachineRegisterInfo &MRI = MF.getRegInfo();
  const TargetRegisterClass *RC = MRI.getRegClass(LoadVal);
  if (!IA64::GRRegClass.hasSubClassEq(RC))
    return {};
  Register CheckedVal = MRI.createVirtualRegister(RC);

  for (MachineOperand &MO : llvm::make_early_inc_range(MRI.use_operands(LoadVal))) {
    MO.setReg(CheckedVal);
    if (!MO.isDebug())
      MO.setIsKill(false);
  }

  MRI.clearKillFlags(CheckedBaseReg);
  if (Spec.IsRegReg && Spec.OtherReg.isVirtual())
    MRI.clearKillFlags(Spec.OtherReg);

  DebugLoc DL = SpecLoadMI.getDebugLoc();
  if (!DL)
    DL = SpecAddrMI.getDebugLoc();

  if (Spec.IsRegReg) {
    MachineInstrBuilder MIB =
        BuildMI(HomeBB, HomePos, DL, get(IA64::PSEUDO_CHK_S_CHAIN_REG_GR),
                CheckedVal)
            .addReg(LoadVal)
            .addReg(CheckedBaseReg)
            .addReg(Spec.OtherReg)
            .addImm(Entry->Base)
            .addImm(SpecAddrMI.getOpcode())
            .addImm(Spec.Imm1)
            .addImm(Spec.RegPos)
            .addImm(/*alu_first=*/1)
            .addReg(IA64::P0);
    MIB.cloneMemRefs(SpecLoadMI);
    return {MIB.getInstr(), /*NeedsRecoveryBlock=*/true};
  }

  MachineInstrBuilder MIB =
      BuildMI(HomeBB, HomePos, DL, get(IA64::PSEUDO_CHK_S_CHAIN_IMM_GR),
              CheckedVal)
          .addReg(LoadVal)
          .addReg(CheckedBaseReg)
          .addImm(Entry->Base)
          .addImm(SpecAddrMI.getOpcode())
          .addImm(Spec.Imm1)
          .addImm(Spec.Imm2)
          .addImm(/*alu_first=*/1)
          .addReg(IA64::P0);
  MIB.cloneMemRefs(SpecLoadMI);
  return {MIB.getInstr(), /*NeedsRecoveryBlock=*/true};
}

bool IA64InstrInfo::isPureIUnitALU(unsigned Opc) {
  switch (Opc) {
  case IA64::SHL:
  case IA64::SHR:
  case IA64::SHR_U:
  case IA64::PSHR2_U:
  case IA64::PSHR2:
  case IA64::PSHL2:
  case IA64::PSHR4_U:
  case IA64::PSHR4:
  case IA64::PSHL4:
  case IA64::PSHR2_U_IMM:
  case IA64::PSHR2_IMM:
  case IA64::PSHR4_U_IMM:
  case IA64::PSHR4_IMM:
  case IA64::PSHL2_IMM:
  case IA64::PSHL4_IMM:
  case IA64::PMIN1_U:
  case IA64::PMAX1_U:
  case IA64::PSAD1:
  case IA64::PMIN2:
  case IA64::PMAX2:
  case IA64::POPCNT:
  case IA64::CLZ:
  case IA64::MPY4:
  case IA64::MPYSHL4:
  case IA64::PACK2_USS:
  case IA64::PACK2_SSS:
  case IA64::PACK4_SSS:
  case IA64::UNPACK1_H:
  case IA64::UNPACK1_L:
  case IA64::UNPACK2_H:
  case IA64::UNPACK2_L:
  case IA64::UNPACK4_H:
  case IA64::UNPACK4_L:
  case IA64::MIX1_R:
  case IA64::MIX1_L:
  case IA64::MIX2_R:
  case IA64::MIX2_L:
  case IA64::MIX4_R:
  case IA64::MIX4_L:
  case IA64::PMPY2_R:
  case IA64::PMPY2_L:
  case IA64::PMPYSHR2_U:
  case IA64::PMPYSHR2:
  case IA64::MUX1:
  case IA64::MUX2:
  case IA64::SHRP:
  case IA64::EXTR_U:
  case IA64::EXTR:
  case IA64::DEP_Z:
  case IA64::DEP_Z_IMM:
  case IA64::DEP_IMM1:
  case IA64::DEP:
  case IA64::TBIT_Z:
  case IA64::TBIT_Z_UNC:
  case IA64::ZXT1:
  case IA64::ZXT2:
  case IA64::ZXT4:
  case IA64::SXT1:
  case IA64::SXT2:
  case IA64::SXT4:
  case IA64::CZX1_L:
  case IA64::CZX2_L:
  case IA64::CZX1_R:
  case IA64::CZX2_R:
    return true;
  default:
    return false;
  }
}

unsigned IA64InstrInfo::getEarlyTailDupSize(const MachineFunction &MF) const {
  const Function &F = MF.getFunction();
  if (F.hasOptNone() || F.hasOptSize() || F.hasMinSize() ||
      MF.getTarget().getOptLevel() == CodeGenOptLevel::None)
    return 0;
  return IA64EarlyTailDupSize;
}

bool IA64InstrInfo::isSafeToSpeculateALU(const MachineInstr &MI) const {
  if (isPredicated(MI))
    return false;
  if (MI.mayLoad() || MI.mayStore() || MI.hasUnmodeledSideEffects() ||
      MI.isTerminator() || MI.isBranch() || MI.isCall() || MI.isReturn() ||
      MI.isBarrier() || MI.mayRaiseFPException() || MI.isInlineAsm() ||
      MI.isMetaInstruction() || MI.isCopy())
    return false;

  uint64_t TS = MI.getDesc().TSFlags;
  if (IA64::isNopOrHint(TS) || IA64::isPlaceFirst(TS) ||
      IA64::isPlaceLast(TS) || IA64::isFPArithFlagWriter(TS) ||
      IA64::getCheckKind(TS) != IA64::Check_None ||
      IA64::getALATKind(TS) != IA64::ALAT_None)
    return false;

  // Under exception handling (WinEH funclets or ELF landing pads without
  // constant-gp), GP (r1) may be clobbered or restored across EH boundaries.
  if (MI.readsRegister(IA64::R1, &RI) && !Subtarget.hasConstantGP()) {
    if (const MachineBasicBlock *MBB = MI.getParent()) {
      if (const MachineFunction *MF = MBB->getParent()) {
        if (MF->hasEHFunclets() ||
            (Subtarget.isTargetELF() && MF->getFunction().hasPersonalityFn()))
          return false;
      }
    }
  }

  unsigned Opc = MI.getOpcode();
  if (MI.isPseudo()) {
    switch (Opc) {
    // Avoid hoisting 2-slot MLX PSEUDO_MOV_IMM64 across branches: it occupies
    // an entire bundle and is rematerialized by RAGreedy under pressure.
    case IA64::PSEUDO_FI_ADDR:
    case IA64::PSEUDO_SELECT_GR:
    case IA64::PSEUDO_SELECT_FR:
      return true;
    case IA64::PSEUDO_LOAD_GLOBAL_ADDR: {
      if (MI.getNumOperands() < 2)
        return false;
      unsigned char Flags = MI.getOperand(1).getTargetFlags();
      return Flags == IA64II::MO_GPREL || Flags == IA64II::MO_LTOFF ||
             Flags == IA64II::MO_LTOFFX || Flags == IA64II::MO_SECREL ||
             Flags == IA64II::MO_DLLIMPORT;
    }
    default:
      return false;
    }
  }

  switch (IA64::getUnitKind(TS)) {
  case IA64::UnitA:
    return IA64::getParallelCmpKind(TS) == IA64::ParCmpNone;
  case IA64::UnitI:
    return isPureIUnitALU(Opc);
  case IA64::UnitM:
    return Opc == IA64::SETF_SIG || Opc == IA64::SETF_EXP ||
           Opc == IA64::SETF_S || Opc == IA64::SETF_D ||
           Opc == IA64::GETF_SIG || Opc == IA64::GETF_EXP ||
           Opc == IA64::GETF_S || Opc == IA64::GETF_D;
  case IA64::UnitF:
    return Opc == IA64::FMERGE_S || Opc == IA64::FMERGE_NS ||
           Opc == IA64::FMERGE_SE || Opc == IA64::FPMERGE_S ||
           Opc == IA64::FPMERGE_NS || Opc == IA64::FPMERGE_SE ||
           Opc == IA64::FAND || Opc == IA64::FANDCM || Opc == IA64::FOR ||
           Opc == IA64::FXOR || Opc == IA64::FSWAP || Opc == IA64::FSWAP_NL ||
           Opc == IA64::FSWAP_NR || Opc == IA64::FMIX_LR ||
           Opc == IA64::FMIX_R || Opc == IA64::FMIX_L || Opc == IA64::FSXT_R ||
           Opc == IA64::FSXT_L || Opc == IA64::FSELECT ||
           Opc == IA64::FCVT_XF || Opc == IA64::XMA_L || Opc == IA64::XMA_H ||
           Opc == IA64::XMA_HU;
  default:
    return false;
  }
}
