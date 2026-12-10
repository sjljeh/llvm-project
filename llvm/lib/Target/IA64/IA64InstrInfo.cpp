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
#include "llvm/CodeGen/MachineBranchProbabilityInfo.h"
#include "llvm/CodeGen/MachineFrameInfo.h"
#include "llvm/CodeGen/MachineFunction.h"
#include "llvm/CodeGen/MachineInstrBuilder.h"
#include "llvm/CodeGen/MachineMemOperand.h"
#include "llvm/CodeGen/MachineRegisterInfo.h"
#include "llvm/MC/MCInst.h"
#include "llvm/Support/ErrorHandling.h"
#include <utility>

#define DEBUG_TYPE "ia64-instr-info"

#define GET_INSTRINFO_CTOR_DTOR
#include "IA64GenInstrInfo.inc"

using namespace llvm;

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

  // GR -> PR: tbit.z p0, DestReg = SrcReg, 0 (tests bit 0 only, safe even
  // with UndefinedBooleanContent; p0 != DestReg).
  if (IA64::PRRegClass.contains(DestReg) && IA64::GRRegClass.contains(SrcReg)) {
    assert(DestReg != IA64::P0 && "Cannot copy into hardwired p0");
    BuildMI(MBB, MI, DL, get(IA64::TBIT_Z))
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
  if (IA64::GRRegClass.hasSubClassEq(RC))
    Opc = IA64::PSEUDO_ST8_FI;
  else if (IA64::FRRegClass.hasSubClassEq(RC))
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
  if (IA64::GRRegClass.hasSubClassEq(RC))
    Opc = IA64::PSEUDO_LD8_FI;
  else if (IA64::FRRegClass.hasSubClassEq(RC))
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

static bool isModSchedBranchOpcode(unsigned Opc) {
  switch (Opc) {
  case IA64::BR_CTOP_SPTK_FEW:
  case IA64::BR_CTOP_SPTK_FEW_CLR:
  case IA64::BR_CTOP_SPTK_MANY:
  case IA64::BR_CTOP_SPTK_MANY_CLR:
  case IA64::BR_CTOP_SPNT_FEW:
  case IA64::BR_CTOP_SPNT_FEW_CLR:
  case IA64::BR_CTOP_SPNT_MANY:
  case IA64::BR_CTOP_SPNT_MANY_CLR:
  case IA64::BR_CTOP_DPTK_FEW:
  case IA64::BR_CTOP_DPTK_FEW_CLR:
  case IA64::BR_CTOP_DPTK_MANY:
  case IA64::BR_CTOP_DPTK_MANY_CLR:
  case IA64::BR_CTOP_DPNT_FEW:
  case IA64::BR_CTOP_DPNT_FEW_CLR:
  case IA64::BR_CTOP_DPNT_MANY:
  case IA64::BR_CTOP_DPNT_MANY_CLR:
  case IA64::BR_CEXIT_SPTK_FEW:
  case IA64::BR_CEXIT_SPTK_FEW_CLR:
  case IA64::BR_CEXIT_SPTK_MANY:
  case IA64::BR_CEXIT_SPTK_MANY_CLR:
  case IA64::BR_CEXIT_SPNT_FEW:
  case IA64::BR_CEXIT_SPNT_FEW_CLR:
  case IA64::BR_CEXIT_SPNT_MANY:
  case IA64::BR_CEXIT_SPNT_MANY_CLR:
  case IA64::BR_CEXIT_DPTK_FEW:
  case IA64::BR_CEXIT_DPTK_FEW_CLR:
  case IA64::BR_CEXIT_DPTK_MANY:
  case IA64::BR_CEXIT_DPTK_MANY_CLR:
  case IA64::BR_CEXIT_DPNT_FEW:
  case IA64::BR_CEXIT_DPNT_FEW_CLR:
  case IA64::BR_CEXIT_DPNT_MANY:
  case IA64::BR_CEXIT_DPNT_MANY_CLR:
  case IA64::BR_WTOP_SPTK_FEW:
  case IA64::BR_WTOP_SPTK_FEW_CLR:
  case IA64::BR_WTOP_SPTK_MANY:
  case IA64::BR_WTOP_SPTK_MANY_CLR:
  case IA64::BR_WTOP_SPNT_FEW:
  case IA64::BR_WTOP_SPNT_FEW_CLR:
  case IA64::BR_WTOP_SPNT_MANY:
  case IA64::BR_WTOP_SPNT_MANY_CLR:
  case IA64::BR_WTOP_DPTK_FEW:
  case IA64::BR_WTOP_DPTK_FEW_CLR:
  case IA64::BR_WTOP_DPTK_MANY:
  case IA64::BR_WTOP_DPTK_MANY_CLR:
  case IA64::BR_WTOP_DPNT_FEW:
  case IA64::BR_WTOP_DPNT_FEW_CLR:
  case IA64::BR_WTOP_DPNT_MANY:
  case IA64::BR_WTOP_DPNT_MANY_CLR:
  case IA64::BR_WEXIT_SPTK_FEW:
  case IA64::BR_WEXIT_SPTK_FEW_CLR:
  case IA64::BR_WEXIT_SPTK_MANY:
  case IA64::BR_WEXIT_SPTK_MANY_CLR:
  case IA64::BR_WEXIT_SPNT_FEW:
  case IA64::BR_WEXIT_SPNT_FEW_CLR:
  case IA64::BR_WEXIT_SPNT_MANY:
  case IA64::BR_WEXIT_SPNT_MANY_CLR:
  case IA64::BR_WEXIT_DPTK_FEW:
  case IA64::BR_WEXIT_DPTK_FEW_CLR:
  case IA64::BR_WEXIT_DPTK_MANY:
  case IA64::BR_WEXIT_DPTK_MANY_CLR:
  case IA64::BR_WEXIT_DPNT_FEW:
  case IA64::BR_WEXIT_DPNT_FEW_CLR:
  case IA64::BR_WEXIT_DPNT_MANY:
  case IA64::BR_WEXIT_DPNT_MANY_CLR:
    return true;
  default:
    return false;
  }
}

static bool isDualComplementCompareOpcode(unsigned Opc) {
  switch (Opc) {
  case IA64::CMP_EQ:
  case IA64::CMP_EQ_UNC:
  case IA64::CMP_EQ_IMM:
  case IA64::CMP_EQ_UNC_IMM:
  case IA64::CMP_LT:
  case IA64::CMP_LT_UNC:
  case IA64::CMP_LT_IMM:
  case IA64::CMP_LT_UNC_IMM:
  case IA64::CMP_LTU:
  case IA64::CMP_LTU_UNC:
  case IA64::CMP_LTU_IMM:
  case IA64::CMP_LTU_UNC_IMM:
  case IA64::CMP4_EQ:
  case IA64::CMP4_EQ_UNC:
  case IA64::CMP4_EQ_IMM:
  case IA64::CMP4_EQ_UNC_IMM:
  case IA64::CMP4_LT:
  case IA64::CMP4_LT_UNC:
  case IA64::CMP4_LT_IMM:
  case IA64::CMP4_LT_UNC_IMM:
  case IA64::CMP4_LTU:
  case IA64::CMP4_LTU_UNC:
  case IA64::CMP4_LTU_IMM:
  case IA64::CMP4_LTU_UNC_IMM:
  case IA64::FCMP_EQ_S0:
  case IA64::FCMP_EQ_S1:
  case IA64::FCMP_EQ_S2:
  case IA64::FCMP_EQ_S3:
  case IA64::FCMP_EQ_UNC_S0:
  case IA64::FCMP_EQ_UNC_S1:
  case IA64::FCMP_EQ_UNC_S2:
  case IA64::FCMP_EQ_UNC_S3:
  case IA64::FCMP_LT_S0:
  case IA64::FCMP_LT_S1:
  case IA64::FCMP_LT_S2:
  case IA64::FCMP_LT_S3:
  case IA64::FCMP_LT_UNC_S0:
  case IA64::FCMP_LT_UNC_S1:
  case IA64::FCMP_LT_UNC_S2:
  case IA64::FCMP_LT_UNC_S3:
  case IA64::FCMP_LE_S0:
  case IA64::FCMP_LE_S1:
  case IA64::FCMP_LE_S2:
  case IA64::FCMP_LE_S3:
  case IA64::FCMP_LE_UNC_S0:
  case IA64::FCMP_LE_UNC_S1:
  case IA64::FCMP_LE_UNC_S2:
  case IA64::FCMP_LE_UNC_S3:
  case IA64::FCMP_UNORD_S0:
  case IA64::FCMP_UNORD_S1:
  case IA64::FCMP_UNORD_S2:
  case IA64::FCMP_UNORD_S3:
  case IA64::FCMP_UNORD_UNC_S0:
  case IA64::FCMP_UNORD_UNC_S1:
  case IA64::FCMP_UNORD_UNC_S2:
  case IA64::FCMP_UNORD_UNC_S3:
  case IA64::FCLASS_M:
  case IA64::FCLASS_M_UNC:
  case IA64::TBIT_Z:
  case IA64::TBIT_Z_UNC:
  case IA64::TNAT_Z:
  case IA64::TNAT_Z_UNC:
  case IA64::TF_Z:
  case IA64::TF_Z_UNC:
    return true;
  default:
    return false;
  }
}

static bool isNopOpcode(unsigned Opc) {
  switch (Opc) {
  case IA64::NOP_M:
  case IA64::NOP_I:
  case IA64::NOP_F:
  case IA64::NOP_B:
  case IA64::NOP_X:
    return true;
  default:
    return false;
  }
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
  if (!isDualComplementCompareOpcode(MI.getOpcode()))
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
  if (Opc == IA64::MOV_TO_PR_ROT || isModSchedBranchOpcode(Opc) ||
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

static bool isDirectUncondBrOpcode(unsigned Opc) {
  return Opc == IA64::BR_UNCOND_SPTK_FEW || Opc == IA64::BR_UNCOND_SPTK_MANY;
}

static bool isManyTargetBlock(const MachineBasicBlock *TargetMBB) {
  if (!TargetMBB)
    return false;
  unsigned RealInsts = 0;
  for (const MachineInstr &MI : *TargetMBB) {
    if (MI.isDebugInstr() || MI.isMetaInstruction() || MI.isPosition() ||
        MI.isCFIInstruction() || MI.isImplicitDef() || MI.isKill() ||
        MI.getOpcode() == IA64::STOP)
      continue;
    RealInsts += MI.isBundle() ? 3U : 1U;
    // Intel Itanium 2/9300/9500 SDM: `.many` prefetch hint for targets >= 8
    // bundles (~24 instructions).
    if (RealInsts >= 24)
      return true;
  }
  return false;
}

static bool parseAnalyzableBranch(const MachineInstr &MI,
                                  MachineBasicBlock *&Target,
                                  Register &PredReg) {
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
  if (isDirectUncondBrOpcode(Opc)) {
    if (!MI.getOperand(0).isMBB())
      return false;
    Target = MI.getOperand(0).getMBB();
    PredReg = IA64::P0;
    return true;
  }
  if (isDirectBrCondOpcode(Opc)) {
    if (!MI.getOperand(0).isMBB() || !MI.getOperand(1).isReg())
      return false;
    Target = MI.getOperand(0).getMBB();
    PredReg = MI.getOperand(1).getReg();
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
    if (!parseAnalyzableBranch(*MI, Target, PredReg))
      return true;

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
      while (It != MBB.begin()) {
        --It;
        if (It->isDebugInstr() || It->isMetaInstruction())
          continue;
        if (!instrClobbersPredReg(*It, PReg, &RI))
          continue;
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
                CompReg != PReg) {
              bool CompClean = true;
              for (auto Fwd = std::next(MachineBasicBlock::iterator(*It)),
                        End = MBB.end();
                   Fwd != End; ++Fwd) {
                if (Fwd->isDebugInstr() || Fwd->isMetaInstruction())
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

unsigned IA64InstrInfo::selectUncondBranchOpcode(
    const MachineBasicBlock *TargetMBB) const {
  return isManyTargetBlock(TargetMBB) ? IA64::BR_UNCOND_SPTK_MANY
                                      : IA64::BR_UNCOND_SPTK_FEW;
}

unsigned IA64InstrInfo::selectCondBranchOpcode(
    const MachineBasicBlock &SrcMBB, const MachineBasicBlock *TargetMBB,
    const MachineBranchProbabilityInfo *MBPI) const {
  const bool Many = isManyTargetBlock(TargetMBB);
  const bool IsPoulson = Subtarget.isPoulson();
  const bool IsItanium1 = Subtarget.isItanium1();

  BranchProbability TakenProb = BranchProbability::getUnknown();
  if (TargetMBB && SrcMBB.isSuccessor(TargetMBB)) {
    if (MBPI) {
      TakenProb = MBPI->getEdgeProbability(&SrcMBB, TargetMBB);
    } else {
      MachineBranchProbabilityInfo LocalMBPI;
      TakenProb = LocalMBPI.getEdgeProbability(&SrcMBB, TargetMBB);
    }
  }

  if (TakenProb.isUnknown()) {
    if (IsItanium1)
      return Many ? IA64::BR_COND_SPTK_MANY : IA64::BR_COND_SPTK_FEW;
    return Many ? IA64::BR_COND_DPTK_MANY : IA64::BR_COND_DPTK_FEW;
  }

  const BranchProbability StaticTakenThresh(95, 100);
  const BranchProbability StaticNotTakenThresh(5, 100);
  const BranchProbability Half(1, 2);

  // Detect backward edges (loop backedges) in layout order.
  bool IsBackedge = false;
  if (TargetMBB) {
    if (TargetMBB == &SrcMBB) {
      IsBackedge = true;
    } else if (const MachineFunction *MF = SrcMBB.getParent()) {
      for (auto It = MF->begin(), End = SrcMBB.getIterator(); It != End; ++It) {
        if (&*It == TargetMBB) {
          IsBackedge = true;
          break;
        }
      }
    }
  }

  if (IsPoulson) {
    // Itanium 9500 (Poulson) SDM: prefer dynamic prediction (.dptk/.dpnt) on
    // conditional branches; reserve static (.sptk/.spnt) for extreme static
    // bias (>= 95% or <= 5%).
    if (TakenProb >= StaticTakenThresh)
      return Many ? IA64::BR_COND_SPTK_MANY : IA64::BR_COND_SPTK_FEW;
    if (TakenProb <= StaticNotTakenThresh)
      return Many ? IA64::BR_COND_SPNT_MANY : IA64::BR_COND_SPNT_FEW;
    if (TakenProb >= Half)
      return Many ? IA64::BR_COND_DPTK_MANY : IA64::BR_COND_DPTK_FEW;
    return Many ? IA64::BR_COND_DPNT_MANY : IA64::BR_COND_DPNT_FEW;
  }

  if (IsItanium1) {
    if (TakenProb >= BranchProbability(80, 100) ||
        (IsBackedge && TakenProb >= Half))
      return Many ? IA64::BR_COND_SPTK_MANY : IA64::BR_COND_SPTK_FEW;
    if (TakenProb <= BranchProbability(20, 100))
      return Many ? IA64::BR_COND_SPNT_MANY : IA64::BR_COND_SPNT_FEW;
    if (TakenProb >= Half)
      return Many ? IA64::BR_COND_DPTK_MANY : IA64::BR_COND_DPTK_FEW;
    return Many ? IA64::BR_COND_DPNT_MANY : IA64::BR_COND_DPNT_FEW;
  }

  // Itanium 2 / Montecito / Tukwila: static hint for extreme bias (>= 95% or
  // <= 5%) or taken loop backedges (>= 80%); dynamic (.dptk/.dpnt) otherwise.
  if (TakenProb >= StaticTakenThresh ||
      (IsBackedge && TakenProb >= BranchProbability(80, 100)))
    return Many ? IA64::BR_COND_SPTK_MANY : IA64::BR_COND_SPTK_FEW;
  if (TakenProb <= StaticNotTakenThresh)
    return Many ? IA64::BR_COND_SPNT_MANY : IA64::BR_COND_SPNT_FEW;
  if (TakenProb >= Half)
    return Many ? IA64::BR_COND_DPTK_MANY : IA64::BR_COND_DPTK_FEW;
  return Many ? IA64::BR_COND_DPNT_MANY : IA64::BR_COND_DPNT_FEW;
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
      BuildMI(&MBB, DL, get(selectUncondBranchOpcode(TBB))).addMBB(TBB);
    else
      BuildMI(&MBB, DL, get(IA64::PSEUDO_BR)).addMBB(TBB);
    Count = 1;
  } else {
    if (PostExpand)
      BuildMI(&MBB, DL, get(selectCondBranchOpcode(MBB, TBB)))
          .addMBB(TBB)
          .addReg(Cond[0].getReg());
    else
      BuildMI(&MBB, DL, get(IA64::PSEUDO_BR_COND))
          .addReg(Cond[0].getReg())
          .addMBB(TBB);
    Count = 1;
    if (FBB) {
      if (PostExpand)
        BuildMI(&MBB, DL, get(selectUncondBranchOpcode(FBB))).addMBB(FBB);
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
    if (!parseAnalyzableBranch(*I, Target, PredReg))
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
    if (MI.getOpcode() == IA64::PSEUDO_BR_COND)
      return MI.getNumOperands() >= 1 && MI.getOperand(0).isReg() &&
             MI.getOperand(0).getReg() != IA64::P0;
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
  if (Opc == IA64::PSEUDO_BR || isDirectUncondBrOpcode(Opc))
    return MI.getNumOperands() >= 1 && MI.getOperand(0).isMBB();

  if (MI.isPseudo() || MI.isBranch())
    return false;
  if (MI.isCall() || MI.isReturn() || MI.isIndirectBranch() || MI.isCompare())
    return false;
  if (MI.getDesc().isTrap() || MI.hasUnmodeledSideEffects() ||
      MI.hasOrderedMemoryRef())
    return false;
  if (isNopOpcode(Opc) || Opc == IA64::MOV_TO_PR ||
      Opc == IA64::MOV_TO_PR_ROT || isModSchedBranchOpcode(Opc))
    return false;

  uint64_t Flags = MI.getDesc().TSFlags;
  // Unconditional predicate writers (.unc, frcpa, frsqrta) and special group-
  // or slot-constrained instructions cannot be safely predicated here.
  if (!IA64::isPredicated(Flags) || IA64::isUncondPredWriter(Flags) ||
      IA64::isPlaceFirst(Flags) || IA64::isPlaceLast(Flags) ||
      IA64::isPlaceSlot2(Flags))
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

bool IA64InstrInfo::PredicateInstruction(MachineInstr &MI,
                                         ArrayRef<MachineOperand> Pred) const {
  if (Pred.size() != 2 || !Pred[0].isReg())
    return false;
  Register PredReg = Pred[0].getReg();
  if (!PredReg.isPhysical() || !IA64::PRRegClass.contains(PredReg) ||
      PredReg == IA64::P0)
    return false;
  if (!isPredicable(MI) || isPredicated(MI))
    return false;

  if (MI.getOpcode() == IA64::PSEUDO_BR) {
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
  if (isDirectUncondBrOpcode(MI.getOpcode())) {
    MachineOperand Target = MI.getOperand(0);
    unsigned CondOpc =
        selectCondBranchOpcode(*MI.getParent(), Target.getMBB());
    SmallVector<MachineOperand, 2> ImpOps;
    for (unsigned I = 1, E = MI.getNumOperands(); I < E; ++I)
      ImpOps.push_back(MI.getOperand(I));
    for (unsigned I = MI.getNumOperands(); I > 0; --I)
      MI.removeOperand(I - 1);
    MI.setDesc(get(CondOpc));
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
      isModSchedBranchOpcode(Opc) ||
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
  return NumInsts <= 12 && (NumCycles + ExtraPredCycles) <= 24;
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
  return NumInsts <= 16 &&
         (NumTCycles + NumFCycles + ExtraTCycles + ExtraFCycles) <= 32;
}

bool IA64InstrInfo::isProfitableToDupForIfCvt(
    MachineBasicBlock &MBB, unsigned NumCycles,
    BranchProbability Probability) const {
  return countNonDebugNonBranchInsts(MBB) <= 4 && NumCycles <= 8;
}

std::unique_ptr<TargetInstrInfo::PipelinerLoopInfo>
IA64InstrInfo::analyzeLoopForPipelining(MachineBasicBlock * /*LoopBB*/) const {
  // Swing Modulo Scheduling requires a counted-loop (br.cloop / ar.lc or
  // induction-bound) PipelinerLoopInfo that synthesizes trip-count guards and
  // adjusts the kernel trip count. Return nullptr until counted-loop
  // lowering is wired so -ia64-enable-pipeliner never miscompiles general loops.
  return nullptr;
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

unsigned IA64InstrInfo::getInstSizeInBytes(const MachineInstr &MI) const {
  if (MI.isMetaInstruction() || MI.getOpcode() == IA64::STOP)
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
      return 16;
    case IA64::CATCHRET:
      return 32;
    case IA64::PSEUDO_CALL_INDIRECT:
      return 64;
    case IA64::PSEUDO_MUL64:
    case IA64::PSEUDO_MULH64:
    case IA64::PSEUDO_MULHU64:
      return 64;
    case IA64::PSEUDO_SDIV64:
    case IA64::PSEUDO_UDIV64:
    case IA64::PSEUDO_SREM64:
    case IA64::PSEUDO_UREM64:
    case IA64::PSEUDO_FDIV_S:
    case IA64::PSEUDO_FDIV_D:
    case IA64::PSEUDO_FSQRT_S:
    case IA64::PSEUDO_FSQRT_D:
      return 256;
    default:
      return 32;
    }
  }
  return 16;
}

bool IA64InstrInfo::isSchedulingBoundary(const MachineInstr &MI,
                                         const MachineBasicBlock *MBB,
                                         const MachineFunction &MF) const {
  if (MI.getOpcode() == IA64::STOP || MI.getOpcode() == IA64::ALLOC)
    return true;
  return TargetInstrInfo::isSchedulingBoundary(MI, MBB, MF);
}
