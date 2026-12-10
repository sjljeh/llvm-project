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
#include "llvm/CodeGen/MachineFrameInfo.h"
#include "llvm/CodeGen/MachineFunction.h"
#include "llvm/CodeGen/MachineInstrBuilder.h"
#include "llvm/CodeGen/MachineMemOperand.h"
#include "llvm/CodeGen/MachineRegisterInfo.h"
#include "llvm/MC/MCInst.h"
#include "llvm/Support/ErrorHandling.h"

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
  if (Opc == IA64::BR_UNCOND_SPTK_FEW) {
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
    Cond.push_back(MachineOperand::CreateReg(PredReg, /*isDef=*/false));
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
  assert(Cond.size() <= 1 && "IA-64 branch conditions have at most 1 operand");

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
  } else {
    if (PostExpand)
      BuildMI(&MBB, DL, get(IA64::BR_COND_SPTK_FEW))
          .addMBB(TBB)
          .addReg(Cond[0].getReg());
    else
      BuildMI(&MBB, DL, get(IA64::PSEUDO_BR_COND))
          .addReg(Cond[0].getReg())
          .addMBB(TBB);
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
  // IA-64 instructions carry a positive qualifying predicate pN without an
  // inverted-sense bit; inverting requires the complementary predicate from
  // the defining compare, so report non-reversible here.
  return true;
}

bool IA64InstrInfo::isPredicated(const MachineInstr &MI) const {
  if (!IA64::isPredicated(MI.getDesc().TSFlags))
    return false;
  int PIdx = MI.findFirstPredOperandIdx();
  if (PIdx == -1)
    return false;
  const MachineOperand &Op = MI.getOperand(PIdx);
  return Op.isReg() && Op.getReg() != IA64::P0;
}

bool IA64InstrInfo::isPredicable(const MachineInstr &MI) const {
  if (MI.isPseudo() || MI.isBundle() || MI.isInlineAsm())
    return false;
  uint64_t Flags = MI.getDesc().TSFlags;
  // Unconditional predicate writers (.unc, frcpa, frsqrta) write their target
  // predicates even when qp == 0, so they cannot be safely predicated.
  if (!IA64::isPredicated(Flags) || IA64::isUncondPredWriter(Flags))
    return false;
  return MI.findFirstPredOperandIdx() != -1;
}

bool IA64InstrInfo::PredicateInstruction(MachineInstr &MI,
                                         ArrayRef<MachineOperand> Pred) const {
  if (Pred.size() != 1 || !Pred[0].isReg())
    return false;
  if (!isPredicable(MI) || isPredicated(MI))
    return false;
  int PIdx = MI.findFirstPredOperandIdx();
  if (PIdx == -1)
    return false;
  MI.getOperand(PIdx).setReg(Pred[0].getReg());
  MI.getOperand(PIdx).setIsKill(false);
  return true;
}

bool IA64InstrInfo::SubsumesPredicate(ArrayRef<MachineOperand> Pred1,
                                      ArrayRef<MachineOperand> Pred2) const {
  if (Pred1.empty())
    return true;
  if (Pred1.size() == 1 && Pred2.size() == 1 && Pred1[0].isReg() &&
      Pred2[0].isReg()) {
    return Pred1[0].getReg() == IA64::P0 ||
           Pred1[0].getReg() == Pred2[0].getReg();
  }
  return false;
}

bool IA64InstrInfo::ClobbersPredicate(MachineInstr &MI,
                                      std::vector<MachineOperand> &Pred,
                                      bool SkipDead) const {
  bool Found = false;
  for (const MachineOperand &MO : MI.operands()) {
    if (MO.isReg() && MO.isDef()) {
      Register Reg = MO.getReg();
      if (Reg.isPhysical() && Reg != IA64::P0 &&
          IA64::PRRegClass.contains(Reg)) {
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

bool IA64InstrInfo::isProfitableToIfCvt(MachineBasicBlock &MBB,
                                        unsigned NumCycles,
                                        unsigned ExtraPredCycles,
                                        BranchProbability Probability) const {
  return NumCycles <= 4 && ExtraPredCycles <= 2;
}

bool IA64InstrInfo::isProfitableToIfCvt(MachineBasicBlock &TMBB,
                                        unsigned NumTCycles,
                                        unsigned ExtraTCycles,
                                        MachineBasicBlock &FMBB,
                                        unsigned NumFCycles,
                                        unsigned ExtraFCycles,
                                        BranchProbability Probability) const {
  return (NumTCycles + NumFCycles) <= 6 && (ExtraTCycles + ExtraFCycles) <= 2;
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
