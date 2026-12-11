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
#include "llvm/CodeGen/LiveIntervals.h"
#include "llvm/CodeGen/LivePhysRegs.h"
#include "llvm/CodeGen/MachineBranchProbabilityInfo.h"
#include "llvm/CodeGen/MachineCombinerPattern.h"
#include "llvm/CodeGen/MachineFrameInfo.h"
#include "llvm/CodeGen/MachineFunction.h"
#include "llvm/CodeGen/MachineInstrBuilder.h"
#include "llvm/CodeGen/MachineMemOperand.h"
#include "llvm/CodeGen/MachinePipeliner.h"
#include "llvm/CodeGen/MachineRegisterInfo.h"
#include "llvm/CodeGen/PseudoSourceValue.h"
#include "llvm/IR/Function.h"
#include "llvm/IR/GlobalAlias.h"
#include "llvm/IR/GlobalValue.h"
#include "llvm/MC/MCInst.h"
#include "llvm/Support/CommandLine.h"
#include "llvm/Support/ErrorHandling.h"
#include "llvm/Support/MathExtras.h"
#include <cstdlib>
#include <utility>

#define DEBUG_TYPE "ia64-instr-info"

#define GET_INSTRINFO_CTOR_DTOR
#include "IA64GenInstrInfo.inc"

using namespace llvm;

static cl::opt<bool> EnableIA64Hyperblock(
    "ia64-enable-hyperblock", cl::init(true), cl::Hidden,
    cl::desc("Enable IA-64 generic post-RA hyperblock formation"));

static cl::opt<bool> EnableIA64HyperblockTailDup(
    "ia64-enable-hyperblock-tail-dup", cl::init(true), cl::Hidden,
    cl::desc("Enable IA-64 hyperblock side-entrance tail duplication"));

static cl::opt<bool> EnableIA64ColdExitDiamond(
    "ia64-enable-cold-exit-diamond", cl::init(true), cl::Hidden,
    cl::desc("Enable IA-64 1-cold-exit diamond IfConversion"));

static cl::opt<bool> EnableIA64PredPromotion(
    "ia64-enable-pred-promotion", cl::init(true), cl::Hidden,
    cl::desc("Enable IA-64 post-IfConversion predicate promotion"));

static cl::opt<bool> EnableIA64SuperblockHoist(
    "ia64-enable-superblock-hoist", cl::init(true), cl::Hidden,
    cl::desc("Enable IA-64 post-RA superblock hoisting"));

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

bool IA64InstrInfo::isIgnorableUse(const MachineInstr &MI,
                                   unsigned OpIdx) const {
  const MachineOperand &MO = MI.getOperand(OpIdx);
  if (!MO.isReg() || !MO.getReg().isPhysical() || !MO.readsReg())
    return false;
  MCRegister Reg = MO.getReg().asMCReg();
  if (Reg == IA64::R0 || Reg == IA64::P0 || Reg == IA64::F0 || Reg == IA64::F1)
    return true;
  const MachineFunction *MF = MI.getMF();
  if (!MF)
    return false;
  const TargetFrameLowering *TFI = MF->getSubtarget().getFrameLowering();
  if (Reg == IA64::R12 && !TFI->hasFP(*MF) && TFI->hasReservedCallFrame(*MF))
    return true;
  if (Reg == IA64::R7 && TFI->hasFP(*MF))
    return true;
  if (Reg == IA64::R1 && Subtarget.hasConstantGP())
    return true;
  return false;
}

bool IA64InstrInfo::isReMaterializableImpl(const MachineInstr &MI) const {
  if (isPredicated(MI))
    return false;

  const MachineFunction &MF = *MI.getMF();
  const MachineRegisterInfo &MRI = MF.getRegInfo();

  switch (MI.getOpcode()) {
  case IA64::PSEUDO_FI_ADDR:
  case IA64::PSEUDO_MOV_IMM64:
  case IA64::DEP_Z_IMM:
  case IA64::MOVL:
  case IA64::ADDS:
  case IA64::ADDL:
  case IA64::PSEUDO_LOAD_GLOBAL_ADDR:
  case IA64::PSEUDO_LOAD_FPTR: {
    if (MI.isNotDuplicable() || MI.mayStore() || MI.mayLoad() ||
        MI.hasUnmodeledSideEffects())
      return false;
    if ((MI.getOpcode() == IA64::PSEUDO_LOAD_GLOBAL_ADDR ||
         MI.getOpcode() == IA64::PSEUDO_LOAD_FPTR) &&
        !Subtarget.hasConstantGP())
      return false;
    Register DefReg;
    for (unsigned I = 0, E = MI.getNumOperands(); I != E; ++I) {
      const MachineOperand &MO = MI.getOperand(I);
      if (!MO.isReg())
        continue;
      Register Reg = MO.getReg();
      if (!Reg)
        continue;
      if (MO.isDef()) {
        if (!Reg.isVirtual())
          return false;
        if (DefReg && DefReg != Reg)
          return false;
        DefReg = Reg;
      } else if (Reg.isPhysical()) {
        MCRegister PReg = Reg.asMCReg();
        if (PReg == IA64::R12 || PReg == IA64::R7 || PReg == IA64::R1) {
          if (!isIgnorableUse(MI, I))
            return false;
        } else if (!MRI.isConstantPhysReg(PReg)) {
          return false;
        }
      }
    }
    return DefReg.isValid();
  }
  default:
    return TargetInstrInfo::isReMaterializableImpl(MI);
  }
}

bool IA64InstrInfo::expandPostRAPseudo(MachineInstr &MI) const {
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
        // Windows IA-64 CRT places __security_cookie in .sdata: 1-insn
        // @gprel22 address formation + plain non-volatile ld8.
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
    // ELF64 IA-64: linker-relaxable @ltoffx + ld8.mov + plain non-volatile ld8.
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

static bool isOrAndcmCompareOpcode(unsigned Opc) {
  switch (Opc) {
  case IA64::CMP_EQ_OR_ANDCM:
  case IA64::CMP_NE_OR_ANDCM:
  case IA64::CMP_EQ_OR_ANDCM_IMM:
  case IA64::CMP_NE_OR_ANDCM_IMM:
  case IA64::CMP_GT_OR_ANDCM_Z:
  case IA64::CMP_LE_OR_ANDCM_Z:
  case IA64::CMP_GE_OR_ANDCM_Z:
  case IA64::CMP_LT_OR_ANDCM_Z:
  case IA64::CMP4_EQ_OR_ANDCM:
  case IA64::CMP4_NE_OR_ANDCM:
  case IA64::CMP4_EQ_OR_ANDCM_IMM:
  case IA64::CMP4_NE_OR_ANDCM_IMM:
  case IA64::CMP4_GT_OR_ANDCM_Z:
  case IA64::CMP4_LE_OR_ANDCM_Z:
  case IA64::CMP4_GE_OR_ANDCM_Z:
  case IA64::CMP4_LT_OR_ANDCM_Z:
  case IA64::TBIT_Z_OR_ANDCM:
  case IA64::TBIT_NZ_OR_ANDCM:
    return true;
  default:
    return false;
  }
}

bool IA64InstrInfo::isPairedOrAndcmCompare(const MachineInstr &MI,
                                           const TargetRegisterInfo *TRI) {
  if (!isOrAndcmCompareOpcode(MI.getOpcode()))
    return false;
  if (MI.getDesc().getNumDefs() < 2 || MI.getNumOperands() < 2)
    return false;
  int PIdx = MI.findFirstPredOperandIdx();
  if (PIdx == -1 || !MI.getOperand(PIdx).isReg() ||
      MI.getOperand(PIdx).getReg() != IA64::P0)
    return false;
  const MachineOperand &Op0 = MI.getOperand(0);
  const MachineOperand &Op1 = MI.getOperand(1);
  if (!Op0.isReg() || !Op0.isDef() || !Op1.isReg() || !Op1.isDef() ||
      !Op0.getReg().isPhysical() || !Op1.getReg().isPhysical())
    return false;
  MCRegister P1 = Op0.getReg().asMCReg();
  MCRegister P2 = Op1.getReg().asMCReg();
  if (P1 < IA64::P1 || P1 > IA64::P63 || P2 < IA64::P1 || P2 > IA64::P63 ||
      P1 == P2)
    return false;
  const MachineBasicBlock *MBB = MI.getParent();
  if (!MBB)
    return false;
  auto It = MI.getIterator();
  while (It != MBB->begin()) {
    --It;
    if (It->isDebugInstr() || It->isMetaInstruction())
      continue;
    bool Clob1 = instrClobbersPredReg(*It, P1, TRI);
    bool Clob2 = instrClobbersPredReg(*It, P2, TRI);
    if (!Clob1 && !Clob2)
      continue;
    if (!Clob1 || !Clob2)
      return false;
    if (isDualComplementCompare(*It)) {
      Register R0 = It->getOperand(0).getReg();
      Register R1 = It->getOperand(1).getReg();
      return (R0 == P1 && R1 == P2) || (R0 == P2 && R1 == P1);
    }
    if (isOrAndcmCompareOpcode(It->getOpcode())) {
      int PrevPIdx = It->findFirstPredOperandIdx();
      if (PrevPIdx == -1 || !It->getOperand(PrevPIdx).isReg() ||
          It->getOperand(PrevPIdx).getReg() != IA64::P0)
        return false;
      if (It->getOperand(0).getReg() == P1 && It->getOperand(1).getReg() == P2)
        continue;
    }
    return false;
  }
  return false;
}

unsigned IA64InstrInfo::getUncCompareOpcode(unsigned Opc) {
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

static bool isDirectCloopBrOpcode(unsigned Opc) {
  switch (Opc) {
  case IA64::BR_CLOOP_SPTK_FEW:
  case IA64::BR_CLOOP_SPTK_FEW_CLR:
  case IA64::BR_CLOOP_SPTK_MANY:
  case IA64::BR_CLOOP_SPTK_MANY_CLR:
  case IA64::BR_CLOOP_SPNT_FEW:
  case IA64::BR_CLOOP_SPNT_FEW_CLR:
  case IA64::BR_CLOOP_SPNT_MANY:
  case IA64::BR_CLOOP_SPNT_MANY_CLR:
  case IA64::BR_CLOOP_DPTK_FEW:
  case IA64::BR_CLOOP_DPTK_FEW_CLR:
  case IA64::BR_CLOOP_DPTK_MANY:
  case IA64::BR_CLOOP_DPTK_MANY_CLR:
  case IA64::BR_CLOOP_DPNT_FEW:
  case IA64::BR_CLOOP_DPNT_FEW_CLR:
  case IA64::BR_CLOOP_DPNT_MANY:
  case IA64::BR_CLOOP_DPNT_MANY_CLR:
    return true;
  default:
    return false;
  }
}

static bool isDirectBrlCondOpcode(unsigned Opc) {
  switch (Opc) {
  case IA64::BRL_COND_SPTK_FEW:
  case IA64::BRL_COND_SPTK_FEW_CLR:
  case IA64::BRL_COND_SPTK_MANY:
  case IA64::BRL_COND_SPTK_MANY_CLR:
  case IA64::BRL_COND_SPNT_FEW:
  case IA64::BRL_COND_SPNT_FEW_CLR:
  case IA64::BRL_COND_SPNT_MANY:
  case IA64::BRL_COND_SPNT_MANY_CLR:
  case IA64::BRL_COND_DPTK_FEW:
  case IA64::BRL_COND_DPTK_FEW_CLR:
  case IA64::BRL_COND_DPTK_MANY:
  case IA64::BRL_COND_DPTK_MANY_CLR:
  case IA64::BRL_COND_DPNT_FEW:
  case IA64::BRL_COND_DPNT_FEW_CLR:
  case IA64::BRL_COND_DPNT_MANY:
  case IA64::BRL_COND_DPNT_MANY_CLR:
    return true;
  default:
    return false;
  }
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
                                  Register &PredReg, bool &IsCloop,
                                  bool AllowCloop) {
  IsCloop = false;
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
  if (AllowCloop &&
      (Opc == IA64::PSEUDO_BR_CLOOP || isDirectCloopBrOpcode(Opc))) {
    if (!MI.getOperand(0).isMBB())
      return false;
    Target = MI.getOperand(0).getMBB();
    PredReg = Register();
    IsCloop = true;
    return true;
  }
  if (isDirectUncondBrOpcode(Opc)) {
    if (!MI.getOperand(0).isMBB())
      return false;
    Target = MI.getOperand(0).getMBB();
    PredReg = IA64::P0;
    return true;
  }
  if (isDirectBrCondOpcode(Opc) || isDirectBrlCondOpcode(Opc)) {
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

  // Expose counted-loop branches (`PSEUDO_BR_CLOOP` / `BR_CLOOP_*`) to pre-RA
  // MachinePipeliner, post-RA BranchFolder, MachineBlockPlacement, and
  // BranchRelaxation, while keeping them unanalyzable only during post-RA
  // IfConverter so IfConverter never predicates instructions on br.cloop.
  const MachineFunction *MF = MBB.getParent();
  const IA64MachineFunctionInfo *IA64MFI =
      MF->getInfo<IA64MachineFunctionInfo>();
  const bool AllowCloop =
      !MF->getProperties().hasNoVRegs() ||
      (IA64MFI &&
       (!IA64MFI->isInIfConverter() || IA64MFI->getExpandedPseudos()));

  for (unsigned Idx = 0, E = Terms.size(); Idx < E; ++Idx) {
    MachineInstr *MI = Terms[Idx];
    MachineBasicBlock *Target = nullptr;
    Register PredReg;
    bool IsCloop = false;
    if (!parseAnalyzableBranch(*MI, Target, PredReg, IsCloop, AllowCloop))
      return true;

    bool IsUncond = (!IsCloop && PredReg == IA64::P0);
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

    // Conditional or counted-loop branch.
    if (CondBr)
      return true; // Multiple conditional branches.
    CondBr = MI;
    TBB = Target;

    if (IsCloop) {
      // Encode hardware counted-loop branches as a single immediate opcode
      // operand so MachinePipeliner / ModuloScheduleExpander / BranchRelaxation
      // can analyze and re-emit br.cloop while IfConverter safely ignores it.
      Cond.push_back(MachineOperand::CreateImm(MI->getOpcode()));
      continue;
    }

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
      auto isRangeClean = [&](MachineBasicBlock::iterator Begin,
                              MachineBasicBlock::iterator End,
                              MCRegister Reg) -> bool {
        for (auto Fwd = Begin; Fwd != End; ++Fwd) {
          if (Fwd->isDebugInstr() || Fwd->isMetaInstruction())
            continue;
          if (instrClobbersPredReg(*Fwd, Reg, &RI) ||
              instrKillsPhysReg(*Fwd, Reg))
            return false;
        }
        return true;
      };

      bool FoundClobberInMBB = false;
      auto It = CondBr->getIterator();
      while (It != MBB.begin()) {
        --It;
        if (It->isDebugInstr() || It->isMetaInstruction())
          continue;
        if (!instrClobbersPredReg(*It, PReg, &RI))
          continue;
        FoundClobberInMBB = true;
        if (isDualComplementCompare(*It) || isPairedOrAndcmCompare(*It, &RI)) {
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
                CompReg != PReg &&
                isRangeClean(std::next(MachineBasicBlock::iterator(*It)),
                             MBB.end(), CompReg))
              CompPredReg = CompReg;
          }
        }
        break;
      }

      // Cross-MBB single-predecessor discovery: if PReg is live-in to MBB from
      // a unique predecessor whose defining dual-complement compare also
      // supplies a live-in, unmodified complement predicate CompReg.
      if (!FoundClobberInMBB && MBB.pred_size() == 1 && MBB.isLiveIn(PReg)) {
        MachineBasicBlock *PredMBB = *MBB.pred_begin();
        if (PredMBB && PredMBB != &MBB) {
          for (auto PIt = PredMBB->end(); PIt != PredMBB->begin();) {
            --PIt;
            if (PIt->isDebugInstr() || PIt->isMetaInstruction())
              continue;
            if (!instrClobbersPredReg(*PIt, PReg, &RI))
              continue;
            if (isDualComplementCompare(*PIt) ||
                isPairedOrAndcmCompare(*PIt, &RI)) {
              const MachineOperand &Op0 = PIt->getOperand(0);
              const MachineOperand &Op1 = PIt->getOperand(1);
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
                    CompReg != PReg && MBB.isLiveIn(CompReg) &&
                    isRangeClean(std::next(PIt), PredMBB->end(), CompReg) &&
                    isRangeClean(MBB.begin(), MBB.end(), CompReg))
                  CompPredReg = CompReg;
              }
            }
            break;
          }
        }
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

unsigned IA64InstrInfo::selectCloopBranchOpcode(
    const MachineBasicBlock *TargetMBB) const {
  return isManyTargetBlock(TargetMBB) ? IA64::BR_CLOOP_SPTK_MANY
                                      : IA64::BR_CLOOP_SPTK_FEW;
}

unsigned IA64InstrInfo::selectCtopBranchOpcode(
    const MachineBasicBlock *TargetMBB) const {
  return isManyTargetBlock(TargetMBB) ? IA64::BR_CTOP_SPTK_MANY
                                      : IA64::BR_CTOP_SPTK_FEW;
}

MachineBasicBlock *
IA64InstrInfo::getBranchDestBlock(const MachineInstr &MI) const {
  unsigned Opc = MI.getOpcode();
  if (Opc == IA64::PSEUDO_BR_COND)
    return MI.getOperand(1).isMBB() ? MI.getOperand(1).getMBB() : nullptr;
  if (Opc == IA64::PSEUDO_BR || Opc == IA64::PSEUDO_BR_CLOOP ||
      isDirectUncondBrOpcode(Opc) || isDirectBrCondOpcode(Opc) ||
      isDirectCloopBrOpcode(Opc) || isDirectBrlCondOpcode(Opc) ||
      isModSchedBranchOpcode(Opc))
    return MI.getOperand(0).isMBB() ? MI.getOperand(0).getMBB() : nullptr;
  return nullptr;
}

bool IA64InstrInfo::isBranchOffsetInRange(unsigned BranchOpc,
                                          int64_t BrOffset) const {
  if (isDirectBrlCondOpcode(BranchOpc))
    return true; // X3 brl.cond encodes a 64-bit signed IP-relative target.
  // B1/B2 IP-relative branches encode a 21-bit signed bundle offset
  // (25-bit signed byte offset: [-16777216, +16777215]).
  return isInt<25>(BrOffset);
}

void IA64InstrInfo::insertIndirectBranch(MachineBasicBlock &MBB,
                                         MachineBasicBlock &NewDestBB,
                                         MachineBasicBlock & /*RestoreBB*/,
                                         const DebugLoc &DL,
                                         int64_t /*BrOffset*/,
                                         RegScavenger * /*RS*/) const {
  if (!Subtarget.hasBrLong())
    report_fatal_error(
        "Branch displacement exceeds 25-bit range on Itanium 1 (brl unavailable)");
  unsigned Opc = isManyTargetBlock(&NewDestBB) ? IA64::BRL_COND_SPTK_MANY
                                               : IA64::BRL_COND_SPTK_FEW;
  BuildMI(&MBB, DL, get(Opc)).addMBB(&NewDestBB).addReg(IA64::P0);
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
  } else if (Cond.size() == 1 && Cond[0].isImm()) {
    // Hardware counted-loop branch (`br.cloop`).
    if (PostExpand)
      BuildMI(&MBB, DL, get(selectCloopBranchOpcode(TBB))).addMBB(TBB);
    else
      BuildMI(&MBB, DL, get(IA64::PSEUDO_BR_CLOOP)).addMBB(TBB);
    Count = 1;
    if (FBB) {
      if (PostExpand)
        BuildMI(&MBB, DL, get(selectUncondBranchOpcode(FBB))).addMBB(FBB);
      else
        BuildMI(&MBB, DL, get(IA64::PSEUDO_BR)).addMBB(FBB);
      Count = 2;
    }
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

  const MachineFunction *MF = MBB.getParent();
  const IA64MachineFunctionInfo *IA64MFI =
      MF->getInfo<IA64MachineFunctionInfo>();
  const bool AllowCloop =
      !MF->getProperties().hasNoVRegs() ||
      (IA64MFI &&
       (!IA64MFI->isInIfConverter() || IA64MFI->getExpandedPseudos()));

  while (I != MBB.begin()) {
    --I;
    if (I->isDebugInstr())
      continue;
    MachineBasicBlock *Target = nullptr;
    Register PredReg;
    bool IsCloop = false;
    if (!parseAnalyzableBranch(*I, Target, PredReg, IsCloop, AllowCloop))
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
    if (Opc == IA64::PSEUDO_BR_COND || Opc == IA64::PSEUDO_RET_COND)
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

static bool isDirectBrRetOpcode(unsigned Opc) {
  switch (Opc) {
  case IA64::BR_RET_SPTK_FEW:
  case IA64::BR_RET_SPTK_FEW_CLR:
  case IA64::BR_RET_SPTK_MANY:
  case IA64::BR_RET_SPTK_MANY_CLR:
  case IA64::BR_RET_SPNT_FEW:
  case IA64::BR_RET_SPNT_FEW_CLR:
  case IA64::BR_RET_SPNT_MANY:
  case IA64::BR_RET_SPNT_MANY_CLR:
  case IA64::BR_RET_DPTK_FEW:
  case IA64::BR_RET_DPTK_FEW_CLR:
  case IA64::BR_RET_DPTK_MANY:
  case IA64::BR_RET_DPTK_MANY_CLR:
  case IA64::BR_RET_DPNT_FEW:
  case IA64::BR_RET_DPNT_FEW_CLR:
  case IA64::BR_RET_DPNT_MANY:
  case IA64::BR_RET_DPNT_MANY_CLR:
    return true;
  default:
    return false;
  }
}

static bool blockHasFrameDestroy(const MachineBasicBlock &MBB) {
  for (const MachineInstr &MI : MBB)
    if (MI.getFlag(MachineInstr::FrameDestroy))
      return true;
  return false;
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

  // Leaf returns without epilogue restores can be predicated cleanly into
  // `(p) br.ret.sptk.many b0` (via PSEUDO_RET_COND pre-expansion).
  if (Opc == IA64::PSEUDO_RET || isDirectBrRetOpcode(Opc)) {
    const MachineBasicBlock *MBB = MI.getParent();
    if (!MBB || !MBB->getParent() || MBB->getParent()->hasEHFunclets())
      return false;
    if (blockHasFrameDestroy(*MBB))
      return false;
    if (isDirectBrRetOpcode(Opc)) {
      int PIdx = MI.findFirstPredOperandIdx();
      return PIdx != -1 && MI.getOperand(PIdx).isReg() &&
             MI.getOperand(PIdx).getReg() == IA64::P0;
    }
    return true;
  }

  // Allow predicating unpredicated normal dual-complement compares by
  // converting them to their `.unc` form when both output predicates are
  // strictly local to MI's block (never live-in to MI's block, its successors,
  // or a sibling successor of its predecessor), preventing `.unc` from zeroing
  // a live predicate on the false path.
  if (getUncCompareOpcode(Opc) != 0) {
    const MachineBasicBlock *MBB = MI.getParent();
    if (!MBB || MBB->succ_empty())
      return false;
    int PIdx = MI.findFirstPredOperandIdx();
    if (PIdx == -1 || !MI.getOperand(PIdx).isReg() ||
        MI.getOperand(PIdx).getReg() != IA64::P0)
      return false;
    if (MI.getNumOperands() < 2 || !MI.getOperand(0).isReg() ||
        !MI.getOperand(1).isReg() || !MI.getOperand(0).isDef() ||
        !MI.getOperand(1).isDef())
      return false;
    Register P1 = MI.getOperand(0).getReg();
    Register P2 = MI.getOperand(1).getReg();
    if (!P1.isPhysical() || !P2.isPhysical())
      return false;
    auto isStrictlyLocalPred = [&](Register PReg) -> bool {
      if (PReg == IA64::P0)
        return true;
      MCRegister Phys = PReg.asMCReg();
      if (MBB->isLiveIn(Phys))
        return false;
      for (const MachineBasicBlock *Succ : MBB->successors())
        if (Succ->isLiveIn(Phys))
          return false;
      if (MBB->pred_empty())
        return false;
      for (const MachineBasicBlock *Pred : MBB->predecessors())
        for (const MachineBasicBlock *Sib : Pred->successors())
          if (Sib != MBB && Sib->isLiveIn(Phys))
            return false;
      return true;
    };
    return isStrictlyLocalPred(P1) && isStrictlyLocalPred(P2);
  }

  // Speculation checks (chk.s.{m,i}, chk.s FP) and advanced load checks
  // (chk.a.{nc,clr}) carry hasSideEffects=1 to preserve ordering, yet they are
  // architecturally predicable in IA-64 Formats M20/M22/I20.
  switch (Opc) {
  case IA64::CHK_S_M:
  case IA64::CHK_S_I:
  case IA64::CHK_S_FP:
  case IA64::CHK_A_NC_R:
  case IA64::CHK_A_CLR_R:
  case IA64::CHK_A_NC_F:
  case IA64::CHK_A_CLR_F: {
    int PIdx = MI.findFirstPredOperandIdx();
    return PIdx != -1 && MI.getOperand(PIdx).isReg();
  }
  default:
    break;
  }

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
  if (MI.getOpcode() == IA64::PSEUDO_RET) {
    SmallVector<MachineOperand, 4> ImpOps;
    for (unsigned I = 0, E = MI.getNumOperands(); I < E; ++I)
      ImpOps.push_back(MI.getOperand(I));
    for (unsigned I = MI.getNumOperands(); I > 0; --I)
      MI.removeOperand(I - 1);
    MI.setDesc(get(IA64::PSEUDO_RET_COND));
    MI.addOperand(MachineOperand::CreateReg(PredReg, /*isDef=*/false));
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

  // Upgrade normal dual-complement compares to their `.unc` opcode so both
  // output predicates are cleared to 0 when PredReg is false.
  if (unsigned UncOpc = getUncCompareOpcode(MI.getOpcode()))
    MI.setDesc(get(UncOpc));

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
  unsigned TotalCycles = NumCycles + ExtraPredCycles;
  if (MBB.getParent()->getFunction().hasOptSize())
    return NumInsts <= 8 && TotalCycles <= 16;

  const MCSchedModel &SM = Subtarget.getSchedModel();
  const bool IsWide = SM.IssueWidth >= 12; // Poulson 12-wide vs 6-wide.
  const unsigned MispredictPenalty = SM.MispredictPenalty;

  if (!Probability.isUnknown()) {
    const BranchProbability ColdThresh(3, 100);
    const BranchProbability HotThresh(97, 100);
    const BranchProbability UnpredLo(30, 100);
    const BranchProbability UnpredHi(70, 100);

    // Reject heavily biased cold blocks (> 4 insts taken < 3% of the time):
    // branch prediction is nearly perfect, while speculating wastes issue width
    // and bundle density on the hot path.
    if (Probability < ColdThresh && NumInsts > 4)
      return false;
    if (Probability > HotThresh)
      return NumInsts <= (IsWide ? 8U : 6U) &&
             TotalCycles <= (MispredictPenalty + 4U);

    // Aggressively predicate unpredictable 30%..70% blocks to eliminate 6-10
    // cycle branch misprediction flushes.
    if (Probability >= UnpredLo && Probability <= UnpredHi) {
      unsigned MaxInsts = IsWide ? 18U : 14U;
      unsigned MaxCycles = IsWide ? 32U : (MispredictPenalty >= 9 ? 28U : 24U);
      return NumInsts <= MaxInsts && TotalCycles <= MaxCycles;
    }

    // Moderately biased paths (3%..30% or 70%..97%).
    unsigned MaxInsts = IsWide ? 12U : 10U;
    unsigned MaxCycles = IsWide ? 24U : 18U;
    return NumInsts <= MaxInsts && TotalCycles <= MaxCycles;
  }

  unsigned MaxInsts = IsWide ? 16U : 12U;
  unsigned MaxCycles = IsWide ? 28U : 24U;
  return NumInsts <= MaxInsts && TotalCycles <= MaxCycles;
}

bool IA64InstrInfo::isProfitableToIfCvt(MachineBasicBlock &TMBB,
                                        unsigned NumTCycles,
                                        unsigned ExtraTCycles,
                                        MachineBasicBlock &FMBB,
                                        unsigned NumFCycles,
                                        unsigned ExtraFCycles,
                                        BranchProbability Probability) const {
  unsigned TInsts = countNonDebugNonBranchInsts(TMBB);
  unsigned FInsts = countNonDebugNonBranchInsts(FMBB);
  unsigned TotalInsts = TInsts + FInsts;
  unsigned TotalCycles =
      NumTCycles + NumFCycles + ExtraTCycles + ExtraFCycles;

  if (TMBB.getParent()->getFunction().hasOptSize())
    return TotalInsts <= 10 && TotalCycles <= 20;

  const MCSchedModel &SM = Subtarget.getSchedModel();
  const bool IsWide = SM.IssueWidth >= 12;
  const unsigned MispredictPenalty = SM.MispredictPenalty;

  if (!Probability.isUnknown()) {
    const BranchProbability ColdThresh(3, 100);
    const BranchProbability HotThresh(97, 100);
    const BranchProbability UnpredLo(30, 100);
    const BranchProbability UnpredHi(70, 100);

    // Keep diamonds branched when one arm is a non-trivial cold path (< 3%).
    if ((Probability < ColdThresh && TInsts > 4) ||
        (Probability > HotThresh && FInsts > 4))
      return false;

    // Unpredictable 30%..70% diamonds benefit maximally from mutex co-issue.
    if (Probability >= UnpredLo && Probability <= UnpredHi) {
      unsigned MaxInsts = IsWide ? 24U : 18U;
      unsigned MaxCycles = IsWide ? 40U : (MispredictPenalty >= 9 ? 36U : 32U);
      return TotalInsts <= MaxInsts && TotalCycles <= MaxCycles;
    }

    unsigned MaxInsts = IsWide ? 16U : 12U;
    unsigned MaxCycles = IsWide ? 28U : 22U;
    return TotalInsts <= MaxInsts && TotalCycles <= MaxCycles;
  }

  unsigned MaxInsts = IsWide ? 20U : 16U;
  unsigned MaxCycles = IsWide ? 36U : 32U;
  return TotalInsts <= MaxInsts && TotalCycles <= MaxCycles;
}

bool IA64InstrInfo::isProfitableToDupForIfCvt(
    MachineBasicBlock &MBB, unsigned NumCycles,
    BranchProbability Probability) const {
  unsigned NumInsts = countNonDebugNonBranchInsts(MBB);
  // Allow duplicating tiny clean-b0 return blocks (<= 2 non-branch ops plus
  // br.ret, <= 3 ops total, no FrameDestroy) so conditional branches to shared
  // epilogues predicate directly into `(p) ...; (p) br.ret` and pack into
  // .mib/.mbb bundles without extra jumps.
  unsigned MaxTinyRetOps =
      MBB.getParent()->getFunction().hasMinSize() ? 1U : 2U;
  if (NumInsts <= MaxTinyRetOps && MBB.isReturnBlock() &&
      !blockHasFrameDestroy(MBB)) {
    bool AllPredicable = true;
    for (const MachineInstr &MI : MBB) {
      if (MI.isDebugInstr() || MI.isMetaInstruction() || MI.isPosition())
        continue;
      if (!isPredicable(MI)) {
        AllPredicable = false;
        break;
      }
    }
    if (AllPredicable)
      return true;
  }
  if (MBB.getParent()->getFunction().hasOptSize())
    return NumInsts <= 2 && NumCycles <= 4;
  if (!Probability.isUnknown() && Probability < BranchProbability(3, 100))
    return false;
  const unsigned MispredictPenalty =
      Subtarget.getSchedModel().MispredictPenalty;
  unsigned MaxInsts = (MispredictPenalty >= 9) ? 6U : 4U;
  unsigned MaxCycles = (MispredictPenalty >= 9) ? 12U : 8U;
  return NumInsts <= MaxInsts && NumCycles <= MaxCycles;
}

unsigned
IA64InstrInfo::getTailDuplicateSize(CodeGenOptLevel OptLevel) const {
  // Permit tail-duplicating tiny <= 3-op epilogues (`[adds r12] +
  // [mov.i ar.pfs] + br.ret`) during MachineBlockPlacement at -O2 instead of
  // jumping unconditionally to a shared epilogue block.
  return OptLevel >= CodeGenOptLevel::Aggressive ? 4U : 3U;
}

//===----------------------------------------------------------------------===//
// Memory Addressing, Disjointness & Load Clustering
//===----------------------------------------------------------------------===//

namespace {

struct IA64MemOpDesc {
  unsigned BaseOpIdx = 0;
  unsigned WidthBytes = 0;
  bool IsPostInc = false;
  bool IsFIPseudo = false;
};

static std::optional<IA64MemOpDesc> classifyIA64MemOp(unsigned Opc) {
  switch (Opc) {
  // Frame-index spill/reload pseudos.
  case IA64::PSEUDO_ST8_FI:
  case IA64::PSEUDO_ST8_SPILL_FI:
  case IA64::PSEUDO_STBR_FI:
    return IA64MemOpDesc{1, 8, false, true};
  case IA64::PSEUDO_STF_SPILL_FI:
    return IA64MemOpDesc{1, 16, false, true};
  case IA64::PSEUDO_STPR_FI:
    return IA64MemOpDesc{1, 1, false, true};
  case IA64::PSEUDO_LD8_FI:
  case IA64::PSEUDO_LD8_FILL_FI:
  case IA64::PSEUDO_LDBR_FI:
    return IA64MemOpDesc{1, 8, false, true};
  case IA64::PSEUDO_LDF_FILL_FI:
    return IA64MemOpDesc{1, 16, false, true};
  case IA64::PSEUDO_LDPR_FI:
    return IA64MemOpDesc{1, 1, false, true};

  // M1 integer loads: $r1 = [$r3], $qp (base at op 1).
#define IA64_M1_LD_CASES(BASE)                                                 \
  case IA64::BASE:                                                             \
  case IA64::BASE##_NT1:                                                       \
  case IA64::BASE##_NTA:

  IA64_M1_LD_CASES(LD1)
  IA64_M1_LD_CASES(LD1_S)
  IA64_M1_LD_CASES(LD1_A)
  IA64_M1_LD_CASES(LD1_SA)
  IA64_M1_LD_CASES(LD1_BIAS)
  IA64_M1_LD_CASES(LD1_ACQ)
  IA64_M1_LD_CASES(LD1_C_CLR)
  IA64_M1_LD_CASES(LD1_C_NC)
  IA64_M1_LD_CASES(LD1_C_CLR_ACQ)
    return IA64MemOpDesc{1, 1, false, false};

  IA64_M1_LD_CASES(LD2)
  IA64_M1_LD_CASES(LD2_S)
  IA64_M1_LD_CASES(LD2_A)
  IA64_M1_LD_CASES(LD2_SA)
  IA64_M1_LD_CASES(LD2_BIAS)
  IA64_M1_LD_CASES(LD2_ACQ)
  IA64_M1_LD_CASES(LD2_C_CLR)
  IA64_M1_LD_CASES(LD2_C_NC)
  IA64_M1_LD_CASES(LD2_C_CLR_ACQ)
    return IA64MemOpDesc{1, 2, false, false};

  IA64_M1_LD_CASES(LD4)
  IA64_M1_LD_CASES(LD4_S)
  IA64_M1_LD_CASES(LD4_A)
  IA64_M1_LD_CASES(LD4_SA)
  IA64_M1_LD_CASES(LD4_BIAS)
  IA64_M1_LD_CASES(LD4_ACQ)
  IA64_M1_LD_CASES(LD4_C_CLR)
  IA64_M1_LD_CASES(LD4_C_NC)
  IA64_M1_LD_CASES(LD4_C_CLR_ACQ)
    return IA64MemOpDesc{1, 4, false, false};

  IA64_M1_LD_CASES(LD8)
  IA64_M1_LD_CASES(LD8_S)
  IA64_M1_LD_CASES(LD8_A)
  IA64_M1_LD_CASES(LD8_SA)
  IA64_M1_LD_CASES(LD8_BIAS)
  IA64_M1_LD_CASES(LD8_ACQ)
  IA64_M1_LD_CASES(LD8_FILL)
  IA64_M1_LD_CASES(LD8_C_CLR)
  IA64_M1_LD_CASES(LD8_C_NC)
  IA64_M1_LD_CASES(LD8_C_CLR_ACQ)
  case IA64::LD8_MOV:
    return IA64MemOpDesc{1, 8, false, false};

  case IA64::LD16:
  case IA64::LD16_NT1:
  case IA64::LD16_NTA:
  case IA64::LD16_ACQ:
  case IA64::LD16_ACQ_NT1:
  case IA64::LD16_ACQ_NTA:
    return IA64MemOpDesc{1, 16, false, false};

  // M2/M3 post-increment integer loads: $r1, $r3_wb = [$r3], $inc, $qp (base op 2).
#define IA64_M23_LD_CASES(BASE)                                                \
  case IA64::BASE##_REG:                                                       \
  case IA64::BASE##_NT1_REG:                                                   \
  case IA64::BASE##_NTA_REG:                                                   \
  case IA64::BASE##_IMM:                                                       \
  case IA64::BASE##_NT1_IMM:                                                   \
  case IA64::BASE##_NTA_IMM:

  IA64_M23_LD_CASES(LD1)
  IA64_M23_LD_CASES(LD1_S)
  IA64_M23_LD_CASES(LD1_A)
  IA64_M23_LD_CASES(LD1_SA)
  IA64_M23_LD_CASES(LD1_BIAS)
  IA64_M23_LD_CASES(LD1_ACQ)
  IA64_M23_LD_CASES(LD1_C_CLR)
  IA64_M23_LD_CASES(LD1_C_NC)
  IA64_M23_LD_CASES(LD1_C_CLR_ACQ)
    return IA64MemOpDesc{2, 1, true, false};

  IA64_M23_LD_CASES(LD2)
  IA64_M23_LD_CASES(LD2_S)
  IA64_M23_LD_CASES(LD2_A)
  IA64_M23_LD_CASES(LD2_SA)
  IA64_M23_LD_CASES(LD2_BIAS)
  IA64_M23_LD_CASES(LD2_ACQ)
  IA64_M23_LD_CASES(LD2_C_CLR)
  IA64_M23_LD_CASES(LD2_C_NC)
  IA64_M23_LD_CASES(LD2_C_CLR_ACQ)
    return IA64MemOpDesc{2, 2, true, false};

  IA64_M23_LD_CASES(LD4)
  IA64_M23_LD_CASES(LD4_S)
  IA64_M23_LD_CASES(LD4_A)
  IA64_M23_LD_CASES(LD4_SA)
  IA64_M23_LD_CASES(LD4_BIAS)
  IA64_M23_LD_CASES(LD4_ACQ)
  IA64_M23_LD_CASES(LD4_C_CLR)
  IA64_M23_LD_CASES(LD4_C_NC)
  IA64_M23_LD_CASES(LD4_C_CLR_ACQ)
    return IA64MemOpDesc{2, 4, true, false};

  IA64_M23_LD_CASES(LD8)
  IA64_M23_LD_CASES(LD8_S)
  IA64_M23_LD_CASES(LD8_A)
  IA64_M23_LD_CASES(LD8_SA)
  IA64_M23_LD_CASES(LD8_BIAS)
  IA64_M23_LD_CASES(LD8_ACQ)
  IA64_M23_LD_CASES(LD8_FILL)
  IA64_M23_LD_CASES(LD8_C_CLR)
  IA64_M23_LD_CASES(LD8_C_NC)
  IA64_M23_LD_CASES(LD8_C_CLR_ACQ)
    return IA64MemOpDesc{2, 8, true, false};

  // M4 integer stores: [$r3] = $r2, $qp (base at op 0).
  case IA64::ST1:
  case IA64::ST1_NTA:
  case IA64::ST1_REL:
  case IA64::ST1_REL_NTA:
    return IA64MemOpDesc{0, 1, false, false};
  case IA64::ST2:
  case IA64::ST2_NTA:
  case IA64::ST2_REL:
  case IA64::ST2_REL_NTA:
    return IA64MemOpDesc{0, 2, false, false};
  case IA64::ST4:
  case IA64::ST4_NTA:
  case IA64::ST4_REL:
  case IA64::ST4_REL_NTA:
    return IA64MemOpDesc{0, 4, false, false};
  case IA64::ST8:
  case IA64::ST8_NTA:
  case IA64::ST8_REL:
  case IA64::ST8_REL_NTA:
  case IA64::ST8_SPILL:
  case IA64::ST8_SPILL_NTA:
    return IA64MemOpDesc{0, 8, false, false};
  case IA64::ST16:
  case IA64::ST16_NTA:
  case IA64::ST16_REL:
  case IA64::ST16_REL_NTA:
    return IA64MemOpDesc{0, 16, false, false};

  // M5 post-inc integer stores: $r3_wb = [$r3], $r2, $imm9, $qp (base at op 1).
  case IA64::ST1_IMM:
  case IA64::ST1_NTA_IMM:
  case IA64::ST1_REL_IMM:
  case IA64::ST1_REL_NTA_IMM:
    return IA64MemOpDesc{1, 1, true, false};
  case IA64::ST2_IMM:
  case IA64::ST2_NTA_IMM:
  case IA64::ST2_REL_IMM:
  case IA64::ST2_REL_NTA_IMM:
    return IA64MemOpDesc{1, 2, true, false};
  case IA64::ST4_IMM:
  case IA64::ST4_NTA_IMM:
  case IA64::ST4_REL_IMM:
  case IA64::ST4_REL_NTA_IMM:
    return IA64MemOpDesc{1, 4, true, false};
  case IA64::ST8_IMM:
  case IA64::ST8_NTA_IMM:
  case IA64::ST8_REL_IMM:
  case IA64::ST8_REL_NTA_IMM:
  case IA64::ST8_SPILL_IMM:
  case IA64::ST8_SPILL_NTA_IMM:
    return IA64MemOpDesc{1, 8, true, false};

  // M6 FP loads: $f1 = [$r3], $qp (base at op 1).
  IA64_M1_LD_CASES(LDFS)
  IA64_M1_LD_CASES(LDFS_S)
  IA64_M1_LD_CASES(LDFS_A)
  IA64_M1_LD_CASES(LDFS_SA)
  IA64_M1_LD_CASES(LDFS_C_CLR)
  IA64_M1_LD_CASES(LDFS_C_NC)
    return IA64MemOpDesc{1, 4, false, false};

  IA64_M1_LD_CASES(LDFD)
  IA64_M1_LD_CASES(LDFD_S)
  IA64_M1_LD_CASES(LDFD_A)
  IA64_M1_LD_CASES(LDFD_SA)
  IA64_M1_LD_CASES(LDFD_C_CLR)
  IA64_M1_LD_CASES(LDFD_C_NC)
  IA64_M1_LD_CASES(LDF8)
  IA64_M1_LD_CASES(LDF8_S)
  IA64_M1_LD_CASES(LDF8_A)
  IA64_M1_LD_CASES(LDF8_SA)
  IA64_M1_LD_CASES(LDF8_C_CLR)
  IA64_M1_LD_CASES(LDF8_C_NC)
    return IA64MemOpDesc{1, 8, false, false};

  IA64_M1_LD_CASES(LDFE)
  IA64_M1_LD_CASES(LDFE_S)
  IA64_M1_LD_CASES(LDFE_A)
  IA64_M1_LD_CASES(LDFE_SA)
  IA64_M1_LD_CASES(LDFE_C_CLR)
  IA64_M1_LD_CASES(LDFE_C_NC)
  IA64_M1_LD_CASES(LDF_FILL)
    return IA64MemOpDesc{1, 16, false, false};

  // M7/M8 post-inc FP loads: $f1, $r3_wb = [$r3], $inc, $qp (base at op 2).
  IA64_M23_LD_CASES(LDFS)
  IA64_M23_LD_CASES(LDFS_S)
  IA64_M23_LD_CASES(LDFS_A)
  IA64_M23_LD_CASES(LDFS_SA)
  IA64_M23_LD_CASES(LDFS_C_CLR)
  IA64_M23_LD_CASES(LDFS_C_NC)
    return IA64MemOpDesc{2, 4, true, false};

  IA64_M23_LD_CASES(LDFD)
  IA64_M23_LD_CASES(LDFD_S)
  IA64_M23_LD_CASES(LDFD_A)
  IA64_M23_LD_CASES(LDFD_SA)
  IA64_M23_LD_CASES(LDFD_C_CLR)
  IA64_M23_LD_CASES(LDFD_C_NC)
  IA64_M23_LD_CASES(LDF8)
  IA64_M23_LD_CASES(LDF8_S)
  IA64_M23_LD_CASES(LDF8_A)
  IA64_M23_LD_CASES(LDF8_SA)
  IA64_M23_LD_CASES(LDF8_C_CLR)
  IA64_M23_LD_CASES(LDF8_C_NC)
    return IA64MemOpDesc{2, 8, true, false};

  IA64_M23_LD_CASES(LDFE)
  IA64_M23_LD_CASES(LDFE_S)
  IA64_M23_LD_CASES(LDFE_A)
  IA64_M23_LD_CASES(LDFE_SA)
  IA64_M23_LD_CASES(LDFE_C_CLR)
  IA64_M23_LD_CASES(LDFE_C_NC)
  IA64_M23_LD_CASES(LDF_FILL)
    return IA64MemOpDesc{2, 16, true, false};

#undef IA64_M1_LD_CASES
#undef IA64_M23_LD_CASES

  // M9 FP stores: [$r3] = $f2, $qp (base at op 0).
  case IA64::STFS:
  case IA64::STFS_NTA:
    return IA64MemOpDesc{0, 4, false, false};
  case IA64::STFD:
  case IA64::STFD_NTA:
  case IA64::STF8:
  case IA64::STF8_NTA:
    return IA64MemOpDesc{0, 8, false, false};
  case IA64::STFE:
  case IA64::STFE_NTA:
  case IA64::STF_SPILL:
  case IA64::STF_SPILL_NTA:
    return IA64MemOpDesc{0, 16, false, false};

  // M10 post-inc FP stores: $r3_wb = [$r3], $f2, $imm9, $qp (base at op 1).
  case IA64::STFS_IMM:
  case IA64::STFS_NTA_IMM:
    return IA64MemOpDesc{1, 4, true, false};
  case IA64::STFD_IMM:
  case IA64::STFD_NTA_IMM:
  case IA64::STF8_IMM:
  case IA64::STF8_NTA_IMM:
    return IA64MemOpDesc{1, 8, true, false};
  case IA64::STFE_IMM:
  case IA64::STFE_NTA_IMM:
  case IA64::STF_SPILL_IMM:
  case IA64::STF_SPILL_NTA_IMM:
    return IA64MemOpDesc{1, 16, true, false};

  // M11/M12 FP load pairs.
#define IA64_M11_LDFP_CASES(BASE)                                              \
  case IA64::BASE:                                                             \
  case IA64::BASE##_NT1:                                                       \
  case IA64::BASE##_NTA:
#define IA64_M12_LDFP_CASES(BASE)                                              \
  case IA64::BASE##_INC:                                                       \
  case IA64::BASE##_NT1_INC:                                                   \
  case IA64::BASE##_NTA_INC:

  IA64_M11_LDFP_CASES(LDFPS)
  IA64_M11_LDFP_CASES(LDFPS_S)
  IA64_M11_LDFP_CASES(LDFPS_A)
  IA64_M11_LDFP_CASES(LDFPS_SA)
  IA64_M11_LDFP_CASES(LDFPS_C_CLR)
  IA64_M11_LDFP_CASES(LDFPS_C_NC)
    return IA64MemOpDesc{2, 8, false, false};

  IA64_M11_LDFP_CASES(LDFPD)
  IA64_M11_LDFP_CASES(LDFPD_S)
  IA64_M11_LDFP_CASES(LDFPD_A)
  IA64_M11_LDFP_CASES(LDFPD_SA)
  IA64_M11_LDFP_CASES(LDFPD_C_CLR)
  IA64_M11_LDFP_CASES(LDFPD_C_NC)
  IA64_M11_LDFP_CASES(LDFP8)
  IA64_M11_LDFP_CASES(LDFP8_S)
  IA64_M11_LDFP_CASES(LDFP8_A)
  IA64_M11_LDFP_CASES(LDFP8_SA)
  IA64_M11_LDFP_CASES(LDFP8_C_CLR)
  IA64_M11_LDFP_CASES(LDFP8_C_NC)
    return IA64MemOpDesc{2, 16, false, false};

  IA64_M12_LDFP_CASES(LDFPS)
  IA64_M12_LDFP_CASES(LDFPS_S)
  IA64_M12_LDFP_CASES(LDFPS_A)
  IA64_M12_LDFP_CASES(LDFPS_SA)
  IA64_M12_LDFP_CASES(LDFPS_C_CLR)
  IA64_M12_LDFP_CASES(LDFPS_C_NC)
    return IA64MemOpDesc{3, 8, true, false};

  IA64_M12_LDFP_CASES(LDFPD)
  IA64_M12_LDFP_CASES(LDFPD_S)
  IA64_M12_LDFP_CASES(LDFPD_A)
  IA64_M12_LDFP_CASES(LDFPD_SA)
  IA64_M12_LDFP_CASES(LDFPD_C_CLR)
  IA64_M12_LDFP_CASES(LDFPD_C_NC)
  IA64_M12_LDFP_CASES(LDFP8)
  IA64_M12_LDFP_CASES(LDFP8_S)
  IA64_M12_LDFP_CASES(LDFP8_A)
  IA64_M12_LDFP_CASES(LDFP8_SA)
  IA64_M12_LDFP_CASES(LDFP8_C_CLR)
  IA64_M12_LDFP_CASES(LDFP8_C_NC)
    return IA64MemOpDesc{3, 16, true, false};

#undef IA64_M11_LDFP_CASES
#undef IA64_M12_LDFP_CASES

  default:
    return std::nullopt;
  }
}

/// Trace a physical address register backward within a small window in `MBB`
/// to see if it was computed by an unpredicated `ADDS $Reg = imm14, $Base`
/// with no intervening redefinition of `$Base` between `DefMI` and `StopMI`.
static bool tracePhysBaseOffsetInMBB(const MachineInstr &MI, Register AddrReg,
                                     const TargetRegisterInfo &TRI,
                                     Register &OutBase, int64_t &OutOff,
                                     const MachineInstr *&OutDefMI) {
  OutBase = AddrReg;
  OutOff = 0;
  OutDefMI = nullptr;
  if (!AddrReg.isPhysical() || !MI.getParent())
    return false;

  const MachineBasicBlock &MBB = *MI.getParent();
  auto It = MI.getIterator();
  unsigned Steps = 0;
  while (It != MBB.begin() && Steps < 16) {
    --It;
    if (It->isDebugInstr() || It->isMetaInstruction())
      continue;
    ++Steps;
    if (It->modifiesRegister(AddrReg, &TRI)) {
      if (It->getOpcode() == IA64::ADDS && It->getNumOperands() >= 4 &&
          It->getOperand(0).isReg() && It->getOperand(0).getReg() == AddrReg &&
          It->getOperand(1).isImm() && It->getOperand(2).isReg() &&
          It->getOperand(3).isReg() && It->getOperand(3).getReg() == IA64::P0) {
        Register Base = It->getOperand(2).getReg();
        if (Base.isPhysical() && Base != IA64::R0) {
          // Verify Base is not modified between It and MI.
          bool Clean = true;
          for (auto Fwd = std::next(It); Fwd != MI.getIterator(); ++Fwd) {
            if (Fwd->modifiesRegister(Base, &TRI)) {
              Clean = false;
              break;
            }
          }
          if (Clean) {
            OutBase = Base;
            OutOff = It->getOperand(1).getImm();
            OutDefMI = &*It;
            return true;
          }
        }
      }
      return false;
    }
  }
  return false;
}

} // end anonymous namespace

unsigned IA64InstrInfo::getSpeculativeLoadOpcode(unsigned Opc) {
  switch (Opc) {
#define IA64_SPEC_PAIR(NONSPEC, SPEC)                                          \
  case IA64::NONSPEC:                                                          \
    return IA64::SPEC;                                                         \
  case IA64::NONSPEC##_NT1:                                                    \
    return IA64::SPEC##_NT1;                                                   \
  case IA64::NONSPEC##_NTA:                                                    \
    return IA64::SPEC##_NTA;                                                   \
  case IA64::NONSPEC##_IMM:                                                    \
    return IA64::SPEC##_IMM;                                                   \
  case IA64::NONSPEC##_NT1_IMM:                                                \
    return IA64::SPEC##_NT1_IMM;                                               \
  case IA64::NONSPEC##_NTA_IMM:                                                \
    return IA64::SPEC##_NTA_IMM;

  IA64_SPEC_PAIR(LD1, LD1_S)
  IA64_SPEC_PAIR(LD2, LD2_S)
  IA64_SPEC_PAIR(LD4, LD4_S)
  IA64_SPEC_PAIR(LD8, LD8_S)
  IA64_SPEC_PAIR(LDFS, LDFS_S)
  IA64_SPEC_PAIR(LDFD, LDFD_S)
  IA64_SPEC_PAIR(LDFE, LDFE_S)
  IA64_SPEC_PAIR(LDF8, LDF8_S)
#undef IA64_SPEC_PAIR
  default:
    return 0;
  }
}

unsigned IA64InstrInfo::getNonSpeculativeLoadOpcode(unsigned Opc) {
  switch (Opc) {
#define IA64_UNSPEC_PAIR(SPEC, NONSPEC)                                        \
  case IA64::SPEC:                                                             \
    return IA64::NONSPEC;                                                      \
  case IA64::SPEC##_NT1:                                                       \
    return IA64::NONSPEC##_NT1;                                                \
  case IA64::SPEC##_NTA:                                                       \
    return IA64::NONSPEC##_NTA;                                                \
  case IA64::SPEC##_IMM:                                                       \
    return IA64::NONSPEC##_IMM;                                                \
  case IA64::SPEC##_NT1_IMM:                                                   \
    return IA64::NONSPEC##_NT1_IMM;                                            \
  case IA64::SPEC##_NTA_IMM:                                                   \
    return IA64::NONSPEC##_NTA_IMM;

  IA64_UNSPEC_PAIR(LD1_S, LD1)
  IA64_UNSPEC_PAIR(LD2_S, LD2)
  IA64_UNSPEC_PAIR(LD4_S, LD4)
  IA64_UNSPEC_PAIR(LD8_S, LD8)
  IA64_UNSPEC_PAIR(LDFS_S, LDFS)
  IA64_UNSPEC_PAIR(LDFD_S, LDFD)
  IA64_UNSPEC_PAIR(LDFE_S, LDFE)
  IA64_UNSPEC_PAIR(LDF8_S, LDF8)
#undef IA64_UNSPEC_PAIR
  default:
    return 0;
  }
}

bool IA64InstrInfo::isPostIncrement(const MachineInstr &MI) const {
  auto Desc = classifyIA64MemOp(MI.getOpcode());
  return Desc && Desc->IsPostInc;
}

bool IA64InstrInfo::getMemOperandsWithOffsetWidth(
    const MachineInstr &MI, SmallVectorImpl<const MachineOperand *> &BaseOps,
    int64_t &Offset, bool &OffsetIsScalable, LocationSize &Width) const {
  if (!MI.mayLoadOrStore() || MI.hasUnmodeledSideEffects() ||
      MI.hasOrderedMemoryRef())
    return false;

  auto Desc = classifyIA64MemOp(MI.getOpcode());
  if (!Desc || Desc->BaseOpIdx >= MI.getNumOperands())
    return false;

  OffsetIsScalable = false;
  Width = LocationSize::precise(Desc->WidthBytes);

  if (Desc->IsFIPseudo) {
    const MachineOperand &FIOp = MI.getOperand(Desc->BaseOpIdx);
    if (!FIOp.isFI())
      return false;
    BaseOps.push_back(&FIOp);
    Offset = (Desc->BaseOpIdx + 1 < MI.getNumOperands() &&
              MI.getOperand(Desc->BaseOpIdx + 1).isImm())
                 ? MI.getOperand(Desc->BaseOpIdx + 1).getImm()
                 : 0;
    return true;
  }

  const MachineOperand &BaseOp = MI.getOperand(Desc->BaseOpIdx);
  if (!BaseOp.isReg())
    return false;

  // On IA-64, memory ops take only a single base register (displacement 0).
  // In SSA (Pre-RA), look through a single unpredicated `ADDS` or
  // `PSEUDO_FI_ADDR` defining a virtual base register so LoadClusterDAGMutation
  // groups adjacent loads `[base]`, `[base+8]`, `[base+16]` together.
  Register BaseReg = BaseOp.getReg();
  Offset = 0;
  if (BaseReg.isVirtual() && MI.getParent() && MI.getParent()->getParent()) {
    const MachineRegisterInfo &MRI = MI.getParent()->getParent()->getRegInfo();
    if (const MachineInstr *Def = MRI.getUniqueVRegDef(BaseReg)) {
      if (Def->getOpcode() == IA64::ADDS && Def->getNumOperands() >= 4 &&
          Def->getOperand(1).isImm() && Def->getOperand(2).isReg() &&
          Def->getOperand(2).getReg() != IA64::R0 &&
          Def->getOperand(3).isReg() &&
          Def->getOperand(3).getReg() == IA64::P0) {
        BaseOps.push_back(&Def->getOperand(2));
        Offset = Def->getOperand(1).getImm();
        return true;
      }
      if (Def->getOpcode() == IA64::PSEUDO_FI_ADDR &&
          Def->getNumOperands() >= 3 && Def->getOperand(1).isFI() &&
          Def->getOperand(2).isImm()) {
        BaseOps.push_back(&Def->getOperand(1));
        Offset = Def->getOperand(2).getImm();
        return true;
      }
    }
  }

  BaseOps.push_back(&BaseOp);
  return true;
}

bool IA64InstrInfo::areMemAccessesTriviallyDisjoint(
    const MachineInstr &MIa, const MachineInstr &MIb) const {
  assert(MIa.mayLoadOrStore() &&
         "MIa must load from or modify a memory location");
  assert(MIb.mayLoadOrStore() &&
         "MIb must load from or modify a memory location");
  if (MIa.hasUnmodeledSideEffects() || MIb.hasUnmodeledSideEffects() ||
      MIa.hasOrderedMemoryRef() || MIb.hasOrderedMemoryRef())
    return false;

  // 1. Check base+offset+width directly (handles SSA ADDS / PSEUDO_FI_ADDR and
  // frame-index spill/fill pseudos).
  SmallVector<const MachineOperand *, 2> BaseOpsA, BaseOpsB;
  int64_t OffA = 0, OffB = 0;
  bool ScalA = false, ScalB = false;
  LocationSize WidthA = LocationSize::beforeOrAfterPointer();
  LocationSize WidthB = LocationSize::beforeOrAfterPointer();
  if (getMemOperandsWithOffsetWidth(MIa, BaseOpsA, OffA, ScalA, WidthA) &&
      getMemOperandsWithOffsetWidth(MIb, BaseOpsB, OffB, ScalB, WidthB) &&
      !ScalA && !ScalB && WidthA.hasValue() && WidthB.hasValue() &&
      BaseOpsA.size() == 1 && BaseOpsB.size() == 1) {
    if (BaseOpsA[0]->isIdenticalTo(*BaseOpsB[0])) {
      int64_t SizeA = static_cast<int64_t>(WidthA.getValue());
      int64_t SizeB = static_cast<int64_t>(WidthB.getValue());
      if (OffA + SizeA <= OffB || OffB + SizeB <= OffA)
        return true;
    } else if (BaseOpsA[0]->isFI() && BaseOpsB[0]->isFI() &&
               BaseOpsA[0]->getIndex() != BaseOpsB[0]->getIndex()) {
      return true;
    }
  }

  // 2. Check MachineMemOperands pointing to distinct FixedStack slots.
  if (MIa.hasOneMemOperand() && MIb.hasOneMemOperand()) {
    const MachineMemOperand *MMOa = *MIa.memoperands_begin();
    const MachineMemOperand *MMOb = *MIb.memoperands_begin();
    const auto *PSVa =
        dyn_cast_or_null<FixedStackPseudoSourceValue>(MMOa->getPseudoValue());
    const auto *PSVb =
        dyn_cast_or_null<FixedStackPseudoSourceValue>(MMOb->getPseudoValue());
    if (PSVa && PSVb) {
      if (PSVa->getFrameIndex() != PSVb->getFrameIndex())
        return true;
      if (MMOa->getSize().hasValue() && MMOb->getSize().hasValue()) {
        int64_t A0 = MMOa->getOffset();
        int64_t B0 = MMOb->getOffset();
        int64_t A1 = A0 + static_cast<int64_t>(MMOa->getSize().getValue());
        int64_t B1 = B0 + static_cast<int64_t>(MMOb->getSize().getValue());
        if (A1 <= B0 || B1 <= A0)
          return true;
      }
    }
  }

  // 3. Post-RA same-MBB physical base+ADDS offset comparison: if both address
  // registers derive from the same unmodified physical base register with
  // non-overlapping byte ranges, they are trivially disjoint.
  if (MIa.getParent() && MIa.getParent() == MIb.getParent() &&
      WidthA.hasValue() && WidthB.hasValue() && BaseOpsA.size() == 1 &&
      BaseOpsB.size() == 1 && BaseOpsA[0]->isReg() && BaseOpsB[0]->isReg() &&
      BaseOpsA[0]->getReg().isPhysical() &&
      BaseOpsB[0]->getReg().isPhysical()) {
    Register PhysA = BaseOpsA[0]->getReg();
    Register PhysB = BaseOpsB[0]->getReg();
    if (PhysA != PhysB) {
      Register TracedBaseA, TracedBaseB;
      int64_t TracedOffA = 0, TracedOffB = 0;
      const MachineInstr *DefA = nullptr, *DefB = nullptr;
      bool HasA = tracePhysBaseOffsetInMBB(MIa, PhysA, RI, TracedBaseA,
                                           TracedOffA, DefA);
      bool HasB = tracePhysBaseOffsetInMBB(MIb, PhysB, RI, TracedBaseB,
                                           TracedOffB, DefB);
      if ((HasA || HasB) && TracedBaseA == TracedBaseB) {
        // Verify TracedBaseA is not modified anywhere between the two
        // instructions (in either program order).
        const MachineBasicBlock &MBB = *MIa.getParent();
        const MachineInstr *First = nullptr;
        const MachineInstr *Second = nullptr;
        for (const MachineInstr &Cur : MBB) {
          if (&Cur == &MIa) {
            First = &MIa;
            Second = &MIb;
            break;
          }
          if (&Cur == &MIb) {
            First = &MIb;
            Second = &MIa;
            break;
          }
        }
        if (First && Second) {
          bool BaseClean = true;
          for (auto It = First->getIterator(), End = Second->getIterator();
               It != End; ++It) {
            if (It->modifiesRegister(TracedBaseA, &RI)) {
              BaseClean = false;
              break;
            }
          }
          if (BaseClean) {
            int64_t SizeA = static_cast<int64_t>(WidthA.getValue());
            int64_t SizeB = static_cast<int64_t>(WidthB.getValue());
            if (TracedOffA + SizeA <= TracedOffB ||
                TracedOffB + SizeB <= TracedOffA)
              return true;
          }
        }
      }
    }
  }

  return false;
}

bool IA64InstrInfo::shouldClusterMemOps(
    ArrayRef<const MachineOperand *> BaseOps1, int64_t Offset1,
    bool OffsetIsScalable1, ArrayRef<const MachineOperand *> BaseOps2,
    int64_t Offset2, bool OffsetIsScalable2, unsigned ClusterSize,
    unsigned NumBytes) const {
  if (OffsetIsScalable1 || OffsetIsScalable2)
    return false;
  if (BaseOps1.size() != 1 || BaseOps2.size() != 1 ||
      !BaseOps1[0]->isIdenticalTo(*BaseOps2[0]))
    return false;
  // Cluster up to 4 independent loads within a 64-byte cache line on Itanium
  // 2/9100/9300 (2 load ports x 2 cycles) and up to 3 on Poulson (2 unified
  // M ports, Doc 327132-001 §C.2).
  unsigned MaxCluster = Subtarget.isPoulson() ? 3U : 4U;
  if (ClusterSize > MaxCluster || NumBytes > 64)
    return false;
  return std::abs(Offset2 - Offset1) < 64;
}

namespace {

class IA64PipelinerLoopInfo final : public TargetInstrInfo::PipelinerLoopInfo {
  MachineInstr *LoopSetup;
  MachineInstr *EndLoop;
  MachineInstr *ExitBr;
  MachineFunction *MF;
  const IA64InstrInfo *TII;
  int64_t TripCount = -1;
  Register LoopCount;
  DebugLoc DL;

public:
  IA64PipelinerLoopInfo(MachineInstr *LoopSetup, MachineInstr *EndLoop,
                        MachineInstr *ExitBr)
      : LoopSetup(LoopSetup), EndLoop(EndLoop), ExitBr(ExitBr),
        MF(LoopSetup->getParent()->getParent()),
        TII(MF->getSubtarget<IA64Subtarget>().getInstrInfo()),
        DL(LoopSetup->getDebugLoc()) {
    if (LoopSetup->getOpcode() == IA64::PSEUDO_LOOP_SETUP_IMM) {
      TripCount = LoopSetup->getOperand(1).getImm();
    } else {
      assert(LoopSetup->getOpcode() == IA64::PSEUDO_LOOP_SETUP_REG);
      LoopCount = LoopSetup->getOperand(1).getReg();
      MF->getRegInfo().clearKillFlags(LoopCount);
    }
  }

  bool shouldIgnoreForPipelining(const MachineInstr *MI) const override {
    return MI == EndLoop || (ExitBr && MI == ExitBr);
  }

  bool shouldUseSchedule(SwingSchedulerDAG & /*SSD*/,
                         SMSchedule &SMS) override {
    unsigned MaxStage = SMS.getMaxStageCount();
    // Require real multi-stage overlap (at least 2 stages) and cap stage depth
    // at 4 (5 stages) so prolog/epilog expansion stays compact and within
    // IA-64's RSE/FR pressure budget.
    if (MaxStage < 1 || MaxStage > 4)
      return false;
    if (TripCount != -1 && TripCount <= static_cast<int64_t>(MaxStage) + 1)
      return false;
    return true;
  }

  std::optional<bool> createTripCountGreaterCondition(
      int TC, MachineBasicBlock &MBB,
      SmallVectorImpl<MachineOperand> &Cond) override {
    if (TripCount != -1)
      return TripCount > TC;

    // ModuloScheduleExpander branches to the epilog when Cond is TRUE, i.e.,
    // when TripCount <=u TC (equivalently !(TC <u LoopCount)).
    MachineRegisterInfo &MRI = MF->getRegInfo();
    Register GtPred = MRI.createVirtualRegister(&IA64::PR_NO0RegClass);
    Register LePred = MRI.createVirtualRegister(&IA64::PR_NO0RegClass);
    if (isInt<8>(TC)) {
      BuildMI(&MBB, DL, TII->get(IA64::CMP_LTU_IMM))
          .addReg(GtPred, RegState::Define | RegState::Dead)
          .addReg(LePred, RegState::Define)
          .addImm(TC)
          .addReg(LoopCount)
          .addReg(IA64::P0);
    } else {
      Register TCReg = MRI.createVirtualRegister(&IA64::GRRegClass);
      BuildMI(&MBB, DL, TII->get(IA64::ADDS), TCReg)
          .addImm(TC)
          .addReg(IA64::R0)
          .addReg(IA64::P0);
      BuildMI(&MBB, DL, TII->get(IA64::CMP_LTU))
          .addReg(GtPred, RegState::Define | RegState::Dead)
          .addReg(LePred, RegState::Define)
          .addReg(TCReg)
          .addReg(LoopCount)
          .addReg(IA64::P0);
    }
    Cond.push_back(MachineOperand::CreateReg(LePred, /*isDef=*/false));
    return std::nullopt;
  }

  void setPreheader(MachineBasicBlock *NewPreheader) override {
    NewPreheader->splice(NewPreheader->getFirstTerminator(),
                         LoopSetup->getParent(), LoopSetup);
  }

  void adjustTripCount(int TripCountAdjust) override {
    if (LoopSetup->getOpcode() == IA64::PSEUDO_LOOP_SETUP_IMM) {
      int64_t NewTC = LoopSetup->getOperand(1).getImm() + TripCountAdjust;
      assert(NewTC > 0 && "Adjusted pipelined loop trip count must be > 0");
      LoopSetup->getOperand(1).setImm(NewTC);
      return;
    }

    assert(isInt<14>(TripCountAdjust) &&
           "Expected small stage adjustment for pipelined trip count");
    MachineRegisterInfo &MRI = MF->getRegInfo();
    Register CurCount = LoopSetup->getOperand(1).getReg();
    Register NewCount = MRI.createVirtualRegister(&IA64::GRRegClass);
    BuildMI(*LoopSetup->getParent(), LoopSetup, DL, TII->get(IA64::ADDS),
            NewCount)
        .addImm(TripCountAdjust)
        .addReg(CurCount)
        .addReg(IA64::P0);
    LoopSetup->getOperand(1).setReg(NewCount);
    LoopSetup->getOperand(1).setIsKill(false);
  }

  void disposed(LiveIntervals *LIS) override {
    if (LIS)
      LIS->RemoveMachineInstrFromMaps(*LoopSetup);
    LoopSetup->eraseFromParent();
  }
};

} // end anonymous namespace

std::unique_ptr<TargetInstrInfo::PipelinerLoopInfo>
IA64InstrInfo::analyzeLoopForPipelining(MachineBasicBlock *LoopBB) const {
  if (!LoopBB || !LoopBB->isSuccessor(LoopBB))
    return nullptr;

  // Require a single-BB counted loop with a unique preheader and single exit.
  if (LoopBB->pred_size() != 2 || LoopBB->succ_size() != 2)
    return nullptr;

  MachineBasicBlock *Preheader = nullptr;
  for (MachineBasicBlock *Pred : LoopBB->predecessors()) {
    if (Pred != LoopBB) {
      Preheader = Pred;
      break;
    }
  }
  if (!Preheader || Preheader->succ_size() != 1)
    return nullptr;

  // Locate the PSEUDO_BR_CLOOP backedge terminator and optional trailing
  // unconditional exit branch.
  MachineInstr *EndLoop = nullptr;
  MachineInstr *ExitBr = nullptr;
  for (MachineBasicBlock::iterator I = LoopBB->getFirstTerminator(),
                                   E = LoopBB->end();
       I != E; ++I) {
    if (I->isDebugInstr())
      continue;
    if (I->getOpcode() == IA64::PSEUDO_BR_CLOOP) {
      if (EndLoop || !I->getOperand(0).isMBB() ||
          I->getOperand(0).getMBB() != LoopBB)
        return nullptr;
      EndLoop = &*I;
    } else if (I->getOpcode() == IA64::PSEUDO_BR) {
      if (!EndLoop || ExitBr || !I->getOperand(0).isMBB() ||
          I->getOperand(0).getMBB() == LoopBB)
        return nullptr;
      ExitBr = &*I;
    } else {
      return nullptr;
    }
  }
  if (!EndLoop)
    return nullptr;

  // Validate loop body safety: no calls, inline asm, volatile/atomic ops,
  // unmodeled side effects, fixed physical register defs, or oversized body.
  const MachineFunction &MF = *LoopBB->getParent();
  const MachineRegisterInfo &MRI = MF.getRegInfo();
  unsigned BodyInsts = 0;
  unsigned NumPhis = 0;
  bool HasLoadOrFP = false;
  bool HasUnsafeForRotSWP = false;
  for (const MachineInstr &MI : *LoopBB) {
    if (MI.isDebugInstr() || MI.isMetaInstruction() || &MI == EndLoop ||
        &MI == ExitBr)
      continue;
    if (MI.isPHI()) {
      Register Dst = MI.getOperand(0).getReg();
      if (!Dst.isVirtual())
        return nullptr;
      const TargetRegisterClass *RC = MRI.getRegClass(Dst);
      if (RC != &IA64::GRRegClass && RC != &IA64::FRRegClass &&
          RC != &IA64::PRRegClass && RC != &IA64::PR_NO0RegClass)
        return nullptr;
      ++NumPhis;
      continue;
    }
    if (MI.isCall() || MI.isInlineAsm() || MI.isPosition() ||
        MI.hasOrderedMemoryRef() || MI.hasUnmodeledSideEffects() ||
        MI.getDesc().isTrap())
      return nullptr;
    unsigned Opc = MI.getOpcode();
    if (Opc == IA64::PSEUDO_LOOP_SETUP_REG ||
        Opc == IA64::PSEUDO_LOOP_SETUP_IMM || Opc == IA64::PSEUDO_LOOP_DEC ||
        Opc == IA64::PSEUDO_GETREG || Opc == IA64::PSEUDO_SETREG)
      return nullptr;
    if (MI.mayLoad() || IA64::getUnitKind(MI.getDesc().TSFlags) == IA64::UnitF)
      HasLoadOrFP = true;
    if (MI.isPseudo() && Opc != IA64::PSEUDO_SELECT_GR &&
        Opc != IA64::PSEUDO_SELECT_FR)
      HasUnsafeForRotSWP = true;
    for (const MachineOperand &MO : MI.operands()) {
      if (MO.isFI())
        HasUnsafeForRotSWP = true;
      if (!MO.isReg() || !MO.getReg().isPhysical())
        continue;
      MCRegister Reg = MO.getReg().asMCReg();
      if (MO.isDef()) {
        if (Reg != IA64::P0)
          return nullptr;
      } else {
        if (Reg != IA64::R0 && Reg != IA64::R1 && Reg != IA64::R12 &&
            Reg != IA64::R13 && Reg != IA64::F0 && Reg != IA64::F1 &&
            Reg != IA64::P0)
          return nullptr;
      }
    }
    if (++BodyInsts > 64)
      return nullptr;
  }
  if (BodyInsts < 2)
    return nullptr;

  // Defer compact single-BB counted loops to IA64RotatingSWPPass so they form
  // zero-prolog/zero-epilog rotating-register `br.ctop` kernels instead of
  // explicit prolog/epilog `br.cloop` expansions.
  if (isIA64RotatingSWPEnabled() && HasLoadOrFP && !HasUnsafeForRotSWP &&
      BodyInsts <= 14 && NumPhis <= 6 && !MF.getFunction().hasMinSize() &&
      !MF.getFunction().hasFnAttribute(Attribute::Naked) &&
      !MF.hasEHFunclets() && MF.front().pred_empty()) {
    bool FnHasBlockedOp = false;
    for (const MachineBasicBlock &MBB : MF) {
      for (const MachineInstr &FMI : MBB) {
        if (FMI.isInlineAsm() || FMI.getOpcode() == IA64::PSEUDO_GETREG ||
            FMI.getOpcode() == IA64::PSEUDO_SETREG ||
            FMI.getOpcode() == IA64::PSEUDO_TAIL_CALL) {
          FnHasBlockedOp = true;
          break;
        }
      }
      if (FnHasBlockedOp)
        break;
    }
    if (!FnHasBlockedOp)
      return nullptr;
  }

  // Find the matching PSEUDO_LOOP_SETUP_{REG,IMM} in Preheader with no
  // intervening AR65 clobber or call.
  MachineInstr *LoopSetup = nullptr;
  for (MachineInstr &MI : llvm::reverse(*Preheader)) {
    unsigned Opc = MI.getOpcode();
    if (Opc == IA64::PSEUDO_LOOP_SETUP_IMM) {
      if (MI.getOperand(1).getImm() < 2)
        return nullptr;
      LoopSetup = &MI;
      break;
    }
    if (Opc == IA64::PSEUDO_LOOP_SETUP_REG) {
      if (!MI.getOperand(1).isReg() || !MI.getOperand(1).getReg().isVirtual())
        return nullptr;
      LoopSetup = &MI;
      break;
    }
    if (MI.isCall() || MI.modifiesRegister(IA64::AR65, &RI))
      return nullptr;
  }
  if (!LoopSetup)
    return nullptr;

  return std::make_unique<IA64PipelinerLoopInfo>(LoopSetup, EndLoop, ExitBr);
}

//===----------------------------------------------------------------------===//
// Commutation & SSA MachineCombiner (Tree-Height Reduction, FMA Chains, Fusion)
//===----------------------------------------------------------------------===//

namespace {

enum IA64MachineCombinerPattern : unsigned {
  IA64_SHLADD = MachineCombinerPattern::TARGET_PATTERN_START,
  IA64_FMUL_FADD_TO_FMA,
  IA64_FMUL_FSUB_TO_FMS,
  IA64_FADD_REASSOC_AX_BY,
  IA64_FADD_REASSOC_XA_BY,
  IA64_FADD_REASSOC_AX_YB,
  IA64_FADD_REASSOC_XA_YB,
  IA64_FMA_CHAIN,
};

static bool isIA64FmaS0Opcode(unsigned Opc) {
  return Opc == IA64::FMA_S_S0 || Opc == IA64::FMA_D_S0 || Opc == IA64::FMA_S0;
}

static bool isIA64FmsS0Opcode(unsigned Opc) {
  return Opc == IA64::FMS_S_S0 || Opc == IA64::FMS_D_S0 || Opc == IA64::FMS_S0;
}

static unsigned getMatchingFmaS0FromFms(unsigned FmsOpc) {
  switch (FmsOpc) {
  case IA64::FMS_S_S0:
    return IA64::FMA_S_S0;
  case IA64::FMS_D_S0:
    return IA64::FMA_D_S0;
  case IA64::FMS_S0:
    return IA64::FMA_S0;
  default:
    return 0;
  }
}

static unsigned getMatchingFnmaS0FromFms(unsigned FmsOpc) {
  switch (FmsOpc) {
  case IA64::FMS_S_S0:
    return IA64::FNMA_S_S0;
  case IA64::FMS_D_S0:
    return IA64::FNMA_D_S0;
  case IA64::FMS_S0:
    return IA64::FNMA_S0;
  default:
    return 0;
  }
}

static bool isUnpredicatedFPInst(const MachineInstr &MI) {
  int PIdx = MI.findFirstPredOperandIdx();
  return PIdx != -1 && MI.getOperand(PIdx).isReg() &&
         MI.getOperand(PIdx).getReg() == IA64::P0;
}

static bool isIA64FAddS0(const MachineInstr &MI) {
  return isIA64FmaS0Opcode(MI.getOpcode()) && isUnpredicatedFPInst(MI) &&
         MI.getOperand(2).isReg() && MI.getOperand(2).getReg() == IA64::F1 &&
         MI.getOperand(1).isReg() && MI.getOperand(3).isReg();
}

static bool isIA64FSubS0(const MachineInstr &MI) {
  return isIA64FmsS0Opcode(MI.getOpcode()) && isUnpredicatedFPInst(MI) &&
         MI.getOperand(2).isReg() && MI.getOperand(2).getReg() == IA64::F1 &&
         MI.getOperand(1).isReg() && MI.getOperand(3).isReg();
}

static bool isIA64FMulS0(const MachineInstr &MI) {
  return isIA64FmaS0Opcode(MI.getOpcode()) && isUnpredicatedFPInst(MI) &&
         MI.getOperand(3).isReg() && MI.getOperand(3).getReg() == IA64::F0 &&
         MI.getOperand(1).isReg() && MI.getOperand(2).isReg() &&
         MI.getOperand(1).getReg() != IA64::F1 &&
         MI.getOperand(2).getReg() != IA64::F1;
}

static bool isPlainVReg(const MachineOperand &MO) {
  return MO.isReg() && MO.getReg().isVirtual() && !MO.getSubReg() &&
         !MO.isUndef();
}

/// Match `DEP_Z $tmp = $val, $ct2, (64 - $ct2), P0` with ct2 in 1..4 (a pure
/// left shift eligible to fold into `SHLADD`).
static bool isShlAddDepZ(const MachineInstr &MI, unsigned &ShiftAmt) {
  if (MI.getOpcode() != IA64::DEP_Z || !isUnpredicatedFPInst(MI))
    return false;
  if (!isPlainVReg(MI.getOperand(0)) || !isPlainVReg(MI.getOperand(1)) ||
      !MI.getOperand(2).isImm() || !MI.getOperand(3).isImm())
    return false;
  int64_t Pos = MI.getOperand(2).getImm();
  int64_t Len = MI.getOperand(3).getImm();
  if (Pos >= 1 && Pos <= 4 && Len == 64 - Pos) {
    ShiftAmt = static_cast<unsigned>(Pos);
    return true;
  }
  return false;
}

/// Collect an IA-64 FP accumulation chain of >= 4 links ending at Root (leaf
/// first, Root last) where every link is an unpredicated FMA_{S,D,}_S0 with
/// FmReassoc && FmNsz and identical opcode.
static SmallVector<MachineInstr *, 8>
collectIA64FMAChain(MachineInstr &Root, const MachineRegisterInfo &MRI) {
  unsigned Opc = Root.getOpcode();
  if (!isIA64FmaS0Opcode(Opc) || !isUnpredicatedFPInst(Root) ||
      !Root.getFlag(MachineInstr::FmReassoc) ||
      !Root.getFlag(MachineInstr::FmNsz) || Root.mayRaiseFPException())
    return {};
  if (!isPlainVReg(Root.getOperand(0)) || Root.getOperand(0).isDead())
    return {};
  Register RootReg = Root.getOperand(0).getReg();
  if (MRI.use_nodbg_empty(RootReg))
    return {};

  MachineBasicBlock *MBB = Root.getParent();

  auto isChainLink = [&](const MachineInstr &MI) -> bool {
    if (MI.getOpcode() != Opc || !isUnpredicatedFPInst(MI) || MI.isBundled() ||
        !MI.getFlag(MachineInstr::FmReassoc) ||
        !MI.getFlag(MachineInstr::FmNsz) || MI.mayRaiseFPException())
      return false;
    if (!isPlainVReg(MI.getOperand(0)))
      return false;
    // Reject pure fmul (acc == F0) as a chain link unless it is the leaf.
    return true;
  };

  auto getLinkDef = [&](const MachineOperand &MO) -> MachineInstr * {
    if (!isPlainVReg(MO) || !MRI.hasOneNonDBGUse(MO.getReg()))
      return nullptr;
    MachineInstr *Def = MRI.getUniqueVRegDef(MO.getReg());
    if (!Def || Def->getParent() != MBB || !isChainLink(*Def))
      return nullptr;
    return Def;
  };

  auto getPrevLink = [&](const MachineInstr &MI) -> MachineInstr * {
    if (isIA64FMulS0(MI))
      return nullptr;
    if (isIA64FAddS0(MI)) {
      if (!isPlainVReg(MI.getOperand(1)) || !isPlainVReg(MI.getOperand(3)))
        return nullptr;
      if (MachineInstr *Def = getLinkDef(MI.getOperand(3)))
        return Def;
      return getLinkDef(MI.getOperand(1));
    }
    // Fused FMA: operand 3 is the accumulator ($f2), operands 1 and 2 are the
    // multiplied sources ($f3, $f4).
    if (!isPlainVReg(MI.getOperand(1)) || !isPlainVReg(MI.getOperand(2)))
      return nullptr;
    return getLinkDef(MI.getOperand(3));
  };

  // Only split at the end of a chain so we split the longest possible chain.
  if (MachineOperand *Use = MRI.getOneNonDBGUse(RootReg)) {
    MachineInstr &User = *Use->getParent();
    if (User.getParent() == MBB && isChainLink(User) &&
        getPrevLink(User) == &Root)
      return {};
  }

  SmallVector<MachineInstr *, 8> Chain = {&Root};
  for (MachineInstr *Link = getPrevLink(Root); Link; Link = getPrevLink(*Link))
    Chain.push_back(Link);
  std::reverse(Chain.begin(), Chain.end());

  // Require at least 4 links (2 per parallel FMAC pipe) and at least one fused
  // FMA link (pure fadd chains are handled by IA64_FADD_REASSOC_*).
  if (Chain.size() < 4)
    return {};
  bool HasFusedLink = false;
  for (unsigned I = 1, E = Chain.size(); I < E; ++I) {
    if (!isIA64FAddS0(*Chain[I])) {
      HasFusedLink = true;
      break;
    }
  }
  if (!HasFusedLink)
    return {};
  return Chain;
}

} // end anonymous namespace

bool IA64InstrInfo::findCommutedOpIndices(const MachineInstr &MI,
                                          unsigned &SrcOpIdx1,
                                          unsigned &SrcOpIdx2) const {
  const MCInstrDesc &MCID = MI.getDesc();
  if (!MCID.isCommutable())
    return false;

  // For IA-64 fadd (`fma f1 = f3, f1_const, f2`), operands 1 ($f3) and 3 ($f2)
  // are the commutable addends when operand 2 is hardwired F1.
  if (isIA64FmaS0Opcode(MI.getOpcode()) && MI.getOperand(2).isReg() &&
      MI.getOperand(2).getReg() == IA64::F1) {
    unsigned Op1 = SrcOpIdx1;
    unsigned Op2 = SrcOpIdx2;
    if (fixCommutedOpIndices(Op1, Op2, 1, 3) && MI.getOperand(Op1).isReg() &&
        MI.getOperand(Op2).isReg()) {
      SrcOpIdx1 = Op1;
      SrcOpIdx2 = Op2;
      return true;
    }
  }

  return TargetInstrInfo::findCommutedOpIndices(MI, SrcOpIdx1, SrcOpIdx2);
}

MachineInstr *IA64InstrInfo::commuteInstructionImpl(MachineInstr &MI,
                                                    bool NewMI, unsigned OpIdx1,
                                                    unsigned OpIdx2) const {
  return TargetInstrInfo::commuteInstructionImpl(MI, NewMI, OpIdx1, OpIdx2);
}

bool IA64InstrInfo::isAssociativeAndCommutative(const MachineInstr &Inst,
                                                bool Invert) const {
  if (isPredicated(Inst))
    return false;
  unsigned Opc = Inst.getOpcode();
  if (Invert)
    return Opc == IA64::SUB;
  switch (Opc) {
  case IA64::ADD:
  case IA64::AND:
  case IA64::OR:
  case IA64::XOR:
    return true;
  case IA64::FMA_S_S0:
  case IA64::FMA_D_S0:
  case IA64::FMA_S0:
    // Pure FP multiply (`fma f1 = f3, f4, f0`) has its two multiplied operands
    // at indices 1 and 2, matching generic REASSOC_* (preserving F0 and P0).
    return isIA64FMulS0(Inst) && Inst.getFlag(MachineInstr::FmReassoc) &&
           Inst.getFlag(MachineInstr::FmNsz) && !Inst.mayRaiseFPException();
  default:
    return false;
  }
}

std::optional<unsigned>
IA64InstrInfo::getInverseOpcode(unsigned Opcode) const {
  switch (Opcode) {
  case IA64::ADD:
    return IA64::SUB;
  case IA64::SUB:
    return IA64::ADD;
  default:
    return std::nullopt;
  }
}

CombinerObjective
IA64InstrInfo::getCombinerObjective(unsigned Pattern) const {
  switch (Pattern) {
  case IA64_FMA_CHAIN:
  case IA64_FADD_REASSOC_AX_BY:
  case IA64_FADD_REASSOC_XA_BY:
  case IA64_FADD_REASSOC_AX_YB:
  case IA64_FADD_REASSOC_XA_YB:
    return CombinerObjective::MustReduceDepth;
  default:
    return TargetInstrInfo::getCombinerObjective(Pattern);
  }
}

bool IA64InstrInfo::getMachineCombinerPatterns(
    MachineInstr &Root, SmallVectorImpl<unsigned> &Patterns,
    bool DoRegPressureReduce) const {
  MachineBasicBlock *MBB = Root.getParent();
  const MachineFunction &MF = *MBB->getParent();
  const MachineRegisterInfo &MRI = MF.getRegInfo();
  unsigned Opc = Root.getOpcode();

  // 1. shl (1..4 via dep.z) + add -> single-cycle shladd.
  if (Opc == IA64::ADD && isUnpredicatedFPInst(Root) &&
      isPlainVReg(Root.getOperand(1)) && isPlainVReg(Root.getOperand(2))) {
    for (unsigned OpIdx : {1U, 2U}) {
      Register Reg = Root.getOperand(OpIdx).getReg();
      if (!MRI.hasOneNonDBGUse(Reg))
        continue;
      MachineInstr *Def = MRI.getUniqueVRegDef(Reg);
      unsigned ShiftAmt = 0;
      if (Def && Def->getParent() == MBB && isShlAddDepZ(*Def, ShiftAmt)) {
        Patterns.push_back(IA64_SHLADD);
        return true;
      }
    }
  }

  // 2. Contract fmul + fadd -> fma and fmul + fsub -> fms / fnma if not
  // already fused during ISel.
  if (isIA64FAddS0(Root) && Root.getFlag(MachineInstr::FmContract)) {
    for (unsigned OpIdx : {1U, 3U}) {
      if (!isPlainVReg(Root.getOperand(OpIdx)))
        continue;
      Register Reg = Root.getOperand(OpIdx).getReg();
      if (!MRI.hasOneNonDBGUse(Reg))
        continue;
      MachineInstr *Def = MRI.getUniqueVRegDef(Reg);
      if (Def && Def->getParent() == MBB && Def->getOpcode() == Opc &&
          isIA64FMulS0(*Def) && Def->getFlag(MachineInstr::FmContract)) {
        Patterns.push_back(IA64_FMUL_FADD_TO_FMA);
        return true;
      }
    }
  }
  if (isIA64FSubS0(Root) && Root.getFlag(MachineInstr::FmContract)) {
    unsigned MatchFmaOpc = getMatchingFmaS0FromFms(Opc);
    for (unsigned OpIdx : {1U, 3U}) {
      if (!isPlainVReg(Root.getOperand(OpIdx)))
        continue;
      Register Reg = Root.getOperand(OpIdx).getReg();
      if (!MRI.hasOneNonDBGUse(Reg))
        continue;
      MachineInstr *Def = MRI.getUniqueVRegDef(Reg);
      if (Def && Def->getParent() == MBB && Def->getOpcode() == MatchFmaOpc &&
          isIA64FMulS0(*Def) && Def->getFlag(MachineInstr::FmContract)) {
        Patterns.push_back(IA64_FMUL_FSUB_TO_FMS);
        return true;
      }
    }
  }

  // 3. Split long FMA accumulation chains across IA-64's two FMAC pipes.
  if (!DoRegPressureReduce && !MF.getFunction().hasOptSize() &&
      isIA64FmaS0Opcode(Opc)) {
    if (!collectIA64FMAChain(Root, MRI).empty()) {
      Patterns.push_back(IA64_FMA_CHAIN);
      return true;
    }
  }

  // 4. Tree-height reassociation for IA-64 fadd (`fma f1 = f3, f1_const, f2`),
  // whose addends sit at operands 1 and 3 rather than 1 and 2.
  if (isIA64FAddS0(Root) && Root.getFlag(MachineInstr::FmReassoc) &&
      Root.getFlag(MachineInstr::FmNsz) && !Root.mayRaiseFPException() &&
      isPlainVReg(Root.getOperand(1)) && isPlainVReg(Root.getOperand(3))) {
    MachineInstr *MI1 = MRI.getUniqueVRegDef(Root.getOperand(1).getReg());
    MachineInstr *MI3 = MRI.getUniqueVRegDef(Root.getOperand(3).getReg());
    if (MI1 && MI3 && (MI1->getParent() == MBB || MI3->getParent() == MBB)) {
      auto isReassocFAdd = [&](const MachineInstr *Prev) -> bool {
        if (!Prev || Prev->getParent() != MBB || Prev->getOpcode() != Opc ||
            !isIA64FAddS0(*Prev) || !Prev->getFlag(MachineInstr::FmReassoc) ||
            !Prev->getFlag(MachineInstr::FmNsz) ||
            Prev->mayRaiseFPException() ||
            !MRI.hasOneNonDBGUse(Prev->getOperand(0).getReg()) ||
            !isPlainVReg(Prev->getOperand(1)) ||
            !isPlainVReg(Prev->getOperand(3)))
          return false;
        MachineInstr *P1 = MRI.getUniqueVRegDef(Prev->getOperand(1).getReg());
        MachineInstr *P3 = MRI.getUniqueVRegDef(Prev->getOperand(3).getReg());
        return P1 && P3 && (P1->getParent() == MBB || P3->getParent() == MBB);
      };
      if (isReassocFAdd(MI1)) {
        Patterns.push_back(IA64_FADD_REASSOC_AX_BY);
        Patterns.push_back(IA64_FADD_REASSOC_XA_BY);
        return true;
      }
      if (isReassocFAdd(MI3)) {
        Patterns.push_back(IA64_FADD_REASSOC_AX_YB);
        Patterns.push_back(IA64_FADD_REASSOC_XA_YB);
        return true;
      }
    }
  }

  return TargetInstrInfo::getMachineCombinerPatterns(Root, Patterns,
                                                     DoRegPressureReduce);
}

void IA64InstrInfo::genAlternativeCodeSequence(
    MachineInstr &Root, unsigned Pattern,
    SmallVectorImpl<MachineInstr *> &InsInstrs,
    SmallVectorImpl<MachineInstr *> &DelInstrs,
    DenseMap<Register, unsigned> &InstIdxForVirtReg) const {
  MachineFunction *MF = Root.getMF();
  MachineRegisterInfo &MRI = MF->getRegInfo();
  MachineBasicBlock *MBB = Root.getParent();

  switch (Pattern) {
  case IA64_SHLADD: {
    MachineInstr *ShiftMI = nullptr;
    unsigned ShiftAmt = 0;
    Register OtherReg;
    for (unsigned OpIdx : {1U, 2U}) {
      Register Reg = Root.getOperand(OpIdx).getReg();
      if (!MRI.hasOneNonDBGUse(Reg))
        continue;
      MachineInstr *Def = MRI.getUniqueVRegDef(Reg);
      if (Def && Def->getParent() == MBB && isShlAddDepZ(*Def, ShiftAmt)) {
        ShiftMI = Def;
        OtherReg = Root.getOperand(OpIdx == 1U ? 2U : 1U).getReg();
        break;
      }
    }
    if (!ShiftMI)
      return;
    MachineInstr *NewMI =
        BuildMI(*MF, MIMetadata(Root), get(IA64::SHLADD),
                Root.getOperand(0).getReg())
            .addReg(ShiftMI->getOperand(1).getReg())
            .addImm(ShiftAmt)
            .addReg(OtherReg)
            .addReg(IA64::P0);
    InsInstrs.push_back(NewMI);
    DelInstrs.push_back(ShiftMI);
    DelInstrs.push_back(&Root);
    return;
  }

  case IA64_FMUL_FADD_TO_FMA: {
    unsigned Opc = Root.getOpcode();
    MachineInstr *MulMI = nullptr;
    Register OtherReg;
    for (unsigned OpIdx : {1U, 3U}) {
      if (!isPlainVReg(Root.getOperand(OpIdx)))
        continue;
      Register Reg = Root.getOperand(OpIdx).getReg();
      if (!MRI.hasOneNonDBGUse(Reg))
        continue;
      MachineInstr *Def = MRI.getUniqueVRegDef(Reg);
      if (Def && Def->getParent() == MBB && Def->getOpcode() == Opc &&
          isIA64FMulS0(*Def) && Def->getFlag(MachineInstr::FmContract)) {
        MulMI = Def;
        OtherReg = Root.getOperand(OpIdx == 1U ? 3U : 1U).getReg();
        break;
      }
    }
    if (!MulMI)
      return;
    MachineInstr *NewMI =
        BuildMI(*MF, MIMetadata(Root), get(Opc), Root.getOperand(0).getReg())
            .addReg(MulMI->getOperand(1).getReg())
            .addReg(MulMI->getOperand(2).getReg())
            .addReg(OtherReg)
            .addReg(IA64::P0);
    NewMI->setFlags(Root.getFlags() & MulMI->getFlags());
    InsInstrs.push_back(NewMI);
    DelInstrs.push_back(MulMI);
    DelInstrs.push_back(&Root);
    return;
  }

  case IA64_FMUL_FSUB_TO_FMS: {
    unsigned Opc = Root.getOpcode();
    unsigned MatchFmaOpc = getMatchingFmaS0FromFms(Opc);
    MachineInstr *MulMI = nullptr;
    unsigned NewOpc = Opc;
    Register OtherReg;
    for (unsigned OpIdx : {1U, 3U}) {
      if (!isPlainVReg(Root.getOperand(OpIdx)))
        continue;
      Register Reg = Root.getOperand(OpIdx).getReg();
      if (!MRI.hasOneNonDBGUse(Reg))
        continue;
      MachineInstr *Def = MRI.getUniqueVRegDef(Reg);
      if (Def && Def->getParent() == MBB && Def->getOpcode() == MatchFmaOpc &&
          isIA64FMulS0(*Def) && Def->getFlag(MachineInstr::FmContract)) {
        MulMI = Def;
        // (a * b) - c -> fms a, b, c; c - (a * b) -> fnma a, b, c.
        NewOpc = (OpIdx == 1U) ? Opc : getMatchingFnmaS0FromFms(Opc);
        OtherReg = Root.getOperand(OpIdx == 1U ? 3U : 1U).getReg();
        break;
      }
    }
    if (!MulMI)
      return;
    MachineInstr *NewMI =
        BuildMI(*MF, MIMetadata(Root), get(NewOpc), Root.getOperand(0).getReg())
            .addReg(MulMI->getOperand(1).getReg())
            .addReg(MulMI->getOperand(2).getReg())
            .addReg(OtherReg)
            .addReg(IA64::P0);
    NewMI->setFlags(Root.getFlags() & MulMI->getFlags());
    InsInstrs.push_back(NewMI);
    DelInstrs.push_back(MulMI);
    DelInstrs.push_back(&Root);
    return;
  }

  case IA64_FADD_REASSOC_AX_BY:
  case IA64_FADD_REASSOC_XA_BY:
  case IA64_FADD_REASSOC_AX_YB:
  case IA64_FADD_REASSOC_XA_YB: {
    bool PrevOnRight = (Pattern == IA64_FADD_REASSOC_AX_YB ||
                        Pattern == IA64_FADD_REASSOC_XA_YB);
    bool KeepRightOfPrev = (Pattern == IA64_FADD_REASSOC_XA_BY ||
                            Pattern == IA64_FADD_REASSOC_XA_YB);
    Register PrevReg = Root.getOperand(PrevOnRight ? 3 : 1).getReg();
    Register RegY = Root.getOperand(PrevOnRight ? 1 : 3).getReg();
    MachineInstr *Prev = MRI.getUniqueVRegDef(PrevReg);
    if (!Prev)
      return;
    Register RegA = Prev->getOperand(KeepRightOfPrev ? 3 : 1).getReg();
    Register RegX = Prev->getOperand(KeepRightOfPrev ? 1 : 3).getReg();
    unsigned Opc = Root.getOpcode();
    uint32_t Flags = Root.getFlags() & Prev->getFlags();
    Register NewVR = MRI.createVirtualRegister(&IA64::FRRegClass);
    InstIdxForVirtReg.try_emplace(NewVR, 0);

    MachineInstr *NewPrev =
        BuildMI(*MF, MIMetadata(*Prev), get(Opc), NewVR)
            .addReg(RegX)
            .addReg(IA64::F1)
            .addReg(RegY)
            .addReg(IA64::P0);
    NewPrev->setFlags(Flags);
    MachineInstr *NewRoot =
        BuildMI(*MF, MIMetadata(Root), get(Opc), Root.getOperand(0).getReg())
            .addReg(RegA)
            .addReg(IA64::F1)
            .addReg(NewVR)
            .addReg(IA64::P0);
    NewRoot->setFlags(Flags);

    InsInstrs.push_back(NewPrev);
    InsInstrs.push_back(NewRoot);
    DelInstrs.push_back(Prev);
    DelInstrs.push_back(&Root);
    return;
  }

  case IA64_FMA_CHAIN: {
    SmallVector<MachineInstr *, 8> Chain = collectIA64FMAChain(Root, MRI);
    if (Chain.size() < 4)
      return;
    unsigned SplitIdx = Chain.size() / 2;
    uint32_t Flags = ~0U;
    for (unsigned I = SplitIdx, E = Chain.size(); I < E; ++I)
      Flags &= Chain[I]->getFlags();

    DelInstrs.append(Chain.begin() + SplitIdx, Chain.end());

    // Start the upper half in parallel with the lower half: an unfused fadd
    // starts from its non-chain addend, while a fused FMA starts with F0 as
    // its addend (turning `a * b + lower` into `a * b + f0`).
    Register UpperAcc;
    for (unsigned I = SplitIdx, E = Chain.size(); I < E; ++I) {
      MachineInstr *Link = Chain[I];
      Register PrevOut = Chain[I - 1]->getOperand(0).getReg();
      int AccOpIdx =
          (isIA64FAddS0(*Link) && Link->getOperand(1).getReg() == PrevOut) ? 1
                                                                           : 3;
      if (!UpperAcc && isIA64FAddS0(*Link)) {
        UpperAcc = Link->getOperand(AccOpIdx == 1 ? 3 : 1).getReg();
        continue;
      }

      Register NewDst = MRI.createVirtualRegister(&IA64::FRRegClass);
      MachineInstr *NewLink = MF->CloneMachineInstr(Link);
      NewLink->clearKillInfo();
      NewLink->getOperand(0).setReg(NewDst);
      NewLink->getOperand(AccOpIdx).setReg(UpperAcc ? UpperAcc
                                                    : Register(IA64::F0));
      NewLink->setFlags(Flags);
      InstIdxForVirtReg.try_emplace(NewDst, InsInstrs.size());
      InsInstrs.push_back(NewLink);
      UpperAcc = NewDst;
    }

    Register LowerReg = Chain[SplitIdx - 1]->getOperand(0).getReg();
    MachineInstr *JoinAdd =
        BuildMI(*MF, MIMetadata(Root), get(Root.getOpcode()),
                Root.getOperand(0).getReg())
            .addReg(LowerReg)
            .addReg(IA64::F1)
            .addReg(UpperAcc)
            .addReg(IA64::P0);
    JoinAdd->setFlags(Flags);
    if (unsigned OldRootNum = Root.peekDebugInstrNum())
      JoinAdd->setDebugInstrNum(OldRootNum);
    InsInstrs.push_back(JoinAdd);
    return;
  }

  default:
    TargetInstrInfo::genAlternativeCodeSequence(Root, Pattern, InsInstrs,
                                                DelInstrs, InstIdxForVirtReg);
    return;
  }
}

void IA64InstrInfo::finalizeInsInstrs(
    MachineInstr &Root, unsigned &Pattern,
    SmallVectorImpl<MachineInstr *> &InsInstrs) const {
  if (Pattern < MachineCombinerPattern::TARGET_PATTERN_START)
    return;
  MachineRegisterInfo &MRI = Root.getMF()->getRegInfo();
  for (MachineInstr *MI : InsInstrs) {
    for (const MachineOperand &MO : MI->uses()) {
      if (MO.isReg() && MO.getReg().isVirtual())
        MRI.clearKillFlags(MO.getReg());
    }
  }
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
    case IA64::PSEUDO_CHK_S_INT:
    case IA64::PSEUDO_CHK_S_FP:
    case IA64::PSEUDO_CHK_S_CHAIN2_INT:
    case IA64::PSEUDO_CHK_S_CHAIN2_FP:
    case IA64::PSEUDO_CHK_S_GROUP_INT:
    case IA64::PSEUDO_CHK_S_GROUP_FP:
      return 16;
    case IA64::CATCHRET:
      return 32;
    case IA64::PSEUDO_CALL_INDIRECT:
      return 64;
    case IA64::PSEUDO_MUL64:
    case IA64::PSEUDO_MULH64:
    case IA64::PSEUDO_MULHU64:
      return 64;
    case IA64::PSEUDO_SMUL_LOHI64:
    case IA64::PSEUDO_UMUL_LOHI64:
      return 96;
    case IA64::PSEUDO_PRED_NOT:
    case IA64::PSEUDO_PRED_OR:
    case IA64::PSEUDO_PRED_AND:
    case IA64::PSEUDO_PRED_XOR:
      return 48;
    case IA64::PSEUDO_DIV_CORE32:
      return 112;
    case IA64::PSEUDO_DIV_CORE64:
      return 176;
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

static bool isIA64LoadGuaranteedDereferenceable(const IA64InstrInfo &TII,
                                                const MachineInstr &MI,
                                                bool AllowGeneralDerefMMO) {
  if (MI.hasOrderedMemoryRef() || TII.isPostIncrement(MI))
    return false;
  int FI = 0;
  if (TII.isLoadFromStackSlot(MI, FI))
    return true;
  if (MI.memoperands_empty())
    return false;
  for (const MachineMemOperand *MMO : MI.memoperands()) {
    if (MMO->isVolatile() || MMO->isAtomic())
      return false;
    const PseudoSourceValue *PSV = MMO->getPseudoValue();
    if (PSV && (PSV->isGOT() || PSV->isConstantPool() ||
                PSV->kind() == PseudoSourceValue::FixedStack))
      continue;
    if (AllowGeneralDerefMMO && MMO->isDereferenceable())
      continue;
    return false;
  }
  return true;
}

TargetInstrInfo::HyperblockConfig
IA64InstrInfo::getHyperblockConfig(const MachineFunction &MF) const {
  HyperblockConfig Cfg;
  if (!EnableIA64Hyperblock ||
      MF.getTarget().getOptLevel() == CodeGenOptLevel::None ||
      MF.hasEHFunclets())
    return Cfg;

  bool OptSize = MF.getFunction().hasOptSize();
  bool MinSize = MF.getFunction().hasMinSize();
  bool IsPoulson = Subtarget.isPoulson();
  bool IsMerced = Subtarget.isItanium1();

  Cfg.Enabled = true;
  Cfg.EnableTailDup = EnableIA64HyperblockTailDup && !OptSize;
  Cfg.EnableSingleColdExitDiamond = EnableIA64ColdExitDiamond && !MinSize;
  Cfg.EnablePredPromotion = EnableIA64PredPromotion;
  Cfg.ArchWidthScale = IsPoulson ? 2.2f : (IsMerced ? 1.0f : 1.5f);
  Cfg.MaxTailDupSize = IsPoulson ? 10U : 8U;
  Cfg.MaxCodeGrowthPct = 8U;
  Cfg.MaxExitsPerHyperblock = 6U;
  Cfg.MaxHyperblockInsts = IsPoulson ? 32U : 24U;
  Cfg.ColdExitNumerator = 5U;
  Cfg.NodeSplitFSVRatio = 3.0f;
  return Cfg;
}

TargetInstrInfo::SuperblockHoistConfig
IA64InstrInfo::getSuperblockHoistConfig(const MachineFunction &MF) const {
  SuperblockHoistConfig Cfg;
  if (!EnableIA64SuperblockHoist ||
      MF.getTarget().getOptLevel() == CodeGenOptLevel::None ||
      MF.hasEHFunclets())
    return Cfg;

  Cfg.Enabled = true;
  Cfg.AllowPredicatedHoist = true;
  Cfg.AllowRegScavenging = false;
  Cfg.RequirePacketHeadroom = false;
  Cfg.MinFallthroughProbPct = 38U;
  Cfg.RequireHeadroomBelowProbPct = 65U;
  Cfg.MaxTraceLength = 4U;
  Cfg.MaxHoistsPerEdge = Subtarget.isPoulson() ? 8U : 6U;
  Cfg.AllowScratchRename = true;
  Cfg.AllowTargetReservedDefs = true;
  Cfg.PreferUnpredicatedOverPredicated = true;
  return Cfg;
}

unsigned IA64InstrInfo::estimateBlockResourceCycles(
    const MachineBasicBlock &MBB,
    ArrayRef<const MachineInstr *> ExtraInsts) const {
  unsigned TotalSlots = 0;
  unsigned NumM = 0;
  unsigned NumMem = 0;
  unsigned NumI = 0;
  unsigned NumA = 0;
  unsigned NumF = 0;
  unsigned NumB = 0;
  unsigned NumX = 0;

  auto AccountMI = [&](const MachineInstr &MI) {
    if (MI.isDebugInstr() || MI.isMetaInstruction() || MI.isPosition() ||
        MI.getOpcode() == IA64::STOP)
      return;
    if (MI.isBundle()) {
      TotalSlots += MI.getBundleSize();
      return;
    }
    uint64_t Flags = MI.getDesc().TSFlags;
    if (IA64::isMLX(Flags)) {
      TotalSlots += 2;
      ++NumX;
      return;
    }
    ++TotalSlots;
    switch (IA64::getUnitKind(Flags)) {
    case IA64::UnitM:
      ++NumM;
      if (MI.mayLoad() || MI.mayStore())
        ++NumMem;
      break;
    case IA64::UnitI:
      ++NumI;
      break;
    case IA64::UnitA:
      ++NumA;
      break;
    case IA64::UnitF:
      ++NumF;
      break;
    case IA64::UnitB:
      ++NumB;
      break;
    case IA64::UnitL:
    case IA64::UnitX:
      ++NumX;
      break;
    case IA64::UnitNone:
      ++NumA;
      break;
    }
  };

  for (const MachineInstr &MI : MBB)
    AccountMI(MI);
  for (const MachineInstr *MI : ExtraInsts) {
    if (MI)
      AccountMI(*MI);
  }

  if (TotalSlots == 0)
    return 0;

  bool IsPoulson = Subtarget.isPoulson();
  bool IsMerced = Subtarget.isItanium1();
  unsigned IssueWidth = IsPoulson ? 12U : 6U;
  unsigned MaxM = IsMerced ? 2U : 4U;
  unsigned MaxMem = IsMerced ? 2U : 4U;
  unsigned MaxI = IsPoulson ? 4U : 2U;
  unsigned MaxMIA = IsPoulson ? 8U : (IsMerced ? 4U : 6U);
  unsigned MaxF = 2U;
  unsigned MaxB = 3U;

  auto CeilDiv = [](unsigned Num, unsigned Den) {
    return (Num + Den - 1U) / Den;
  };

  unsigned Cyc = CeilDiv(TotalSlots, IssueWidth);
  Cyc = std::max(Cyc, CeilDiv(NumM, MaxM));
  Cyc = std::max(Cyc, CeilDiv(NumMem, MaxMem));
  Cyc = std::max(Cyc, CeilDiv(NumI, MaxI));
  Cyc = std::max(Cyc, CeilDiv(NumM + NumI + NumA + NumX, MaxMIA));
  Cyc = std::max(Cyc, CeilDiv(NumF, MaxF));
  Cyc = std::max(Cyc, CeilDiv(NumB, MaxB));
  return Cyc;
}

bool IA64InstrInfo::hasAvailablePredicateReg(const MachineBasicBlock & /*MBB*/,
                                             const LivePhysRegs &LiveAtEnd,
                                             unsigned NeededPreds) const {
  unsigned FreeCount = 0;
  for (unsigned P = IA64::P6; P <= IA64::P15; ++P) {
    if (!LiveAtEnd.contains(MCRegister(P)))
      ++FreeCount;
  }
  return FreeCount >= NeededPreds;
}

bool IA64InstrInfo::extractInstrPredicate(
    const MachineInstr &MI, SmallVectorImpl<MachineOperand> &Pred) const {
  if (!isPredicated(MI))
    return false;
  Register PredReg;
  unsigned Opc = MI.getOpcode();
  if (Opc == IA64::PSEUDO_BR_COND || Opc == IA64::PSEUDO_RET_COND) {
    if (MI.getNumOperands() < 1 || !MI.getOperand(0).isReg())
      return false;
    PredReg = MI.getOperand(0).getReg();
  } else {
    int PIdx = MI.findFirstPredOperandIdx();
    if (PIdx == -1 || !MI.getOperand(PIdx).isReg())
      return false;
    PredReg = MI.getOperand(PIdx).getReg();
  }
  if (!PredReg.isPhysical() || PredReg == IA64::P0 ||
      !IA64::PRRegClass.contains(PredReg))
    return false;
  Pred.clear();
  Pred.push_back(MachineOperand::CreateReg(PredReg, /*isDef=*/false));
  Pred.push_back(MachineOperand::CreateReg(IA64::P0, /*isDef=*/false));
  return true;
}

bool IA64InstrInfo::arePredicatesMutuallyExclusive(
    ArrayRef<MachineOperand> Pred1, ArrayRef<MachineOperand> Pred2,
    const MachineBasicBlock &MBB,
    MachineBasicBlock::const_iterator BeforeIt) const {
  if (Pred1.size() != 2 || Pred2.size() != 2 || !Pred1[0].isReg() ||
      !Pred2[0].isReg())
    return false;
  Register R1 = Pred1[0].getReg();
  Register R2 = Pred2[0].getReg();
  if (!R1.isPhysical() || !R2.isPhysical() || R1 == IA64::P0 ||
      R2 == IA64::P0 || R1 == R2)
    return false;
  MCRegister P1 = R1.asMCReg();
  MCRegister P2 = R2.asMCReg();
  if (!IA64::PRRegClass.contains(P1) || !IA64::PRRegClass.contains(P2))
    return false;

  auto It = BeforeIt;
  while (It != MBB.begin()) {
    --It;
    if (It->isDebugInstr() || It->isMetaInstruction() || It->isPosition())
      continue;
    bool IsDualCmp =
        isDualComplementCompare(*It) ||
        (IA64::isUncondPredWriter(It->getDesc().TSFlags) &&
         It->getDesc().getNumDefs() >= 2 && It->getNumOperands() >= 2 &&
         It->getOperand(0).isReg() && It->getOperand(0).isDef() &&
         It->getOperand(1).isReg() && It->getOperand(1).isDef());
    if (IsDualCmp) {
      Register D0 = It->getOperand(0).getReg();
      Register D1 = It->getOperand(1).getReg();
      if ((D0 == P1 && D1 == P2) || (D0 == P2 && D1 == P1))
        return true;
    }
    if (instrClobbersPredReg(*It, P1, &RI) ||
        instrClobbersPredReg(*It, P2, &RI))
      return false;
  }
  return false;
}

bool IA64InstrInfo::canPromotePredicatedInstr(
    const MachineInstr &MI, ArrayRef<MachineOperand> /*CurPred*/,
    ArrayRef<MachineOperand> NewPred) const {
  if (!isPredicated(MI))
    return false;
  if (MI.isPseudo() || MI.isBundle() || MI.isInlineAsm() ||
      MI.isMetaInstruction() || MI.isDebugInstr() || MI.isBranch() ||
      MI.isCall() || MI.isReturn() || MI.isTerminator() || MI.isCompare() ||
      MI.mayStore() || MI.getDesc().isTrap() || MI.hasUnmodeledSideEffects() ||
      MI.hasOrderedMemoryRef() || MI.getFlag(MachineInstr::FrameSetup) ||
      MI.getFlag(MachineInstr::FrameDestroy) || isPostIncrement(MI))
    return false;

  unsigned Opc = MI.getOpcode();
  if (isNopOpcode(Opc) || Opc == IA64::STOP || Opc == IA64::ALLOC ||
      Opc == IA64::MOV_TO_PR || Opc == IA64::MOV_TO_PR_ROT ||
      Opc == IA64::MOV_FROM_PR || Opc == IA64::MOV_TO_AR_M ||
      Opc == IA64::MOV_TO_AR_I || Opc == IA64::MOV_FROM_AR_M ||
      Opc == IA64::MOV_FROM_AR_I || isModSchedBranchOpcode(Opc))
    return false;

  uint64_t Flags = MI.getDesc().TSFlags;
  if (!IA64::isPredicated(Flags) || IA64::isUncondPredWriter(Flags) ||
      IA64::isPlaceFirst(Flags) || IA64::isPlaceLast(Flags) ||
      IA64::isPlaceSlot2(Flags) || IA64::isCheckLoad(Flags))
    return false;

  if (MI.mayRaiseFPException())
    return false;

  // Reject floating-point arithmetic/status ops even when TableGen lacks
  // mayRaiseFPException: promoting a predicated sf1/sf0 FP instruction (such
  // as Newton-Raphson `(p6) fnma.s1`) executes it unconditionally on special
  // inputs, polluting ar.fpsr status flags and risking FP SWA traps.
  if (IA64::getUnitKind(Flags) == IA64::UnitF || IA64::isFP(Flags)) {
    switch (Opc) {
    case IA64::FMERGE_S:
    case IA64::FMERGE_NS:
    case IA64::FMERGE_SE:
    case IA64::FAND:
    case IA64::FANDCM:
    case IA64::FOR:
    case IA64::FXOR:
    case IA64::FSELECT:
    case IA64::XMA_L:
    case IA64::XMA_H:
    case IA64::XMA_HU:
      break;
    default:
      return false;
    }
  }

  if (MI.mayLoad() &&
      !isIA64LoadGuaranteedDereferenceable(*this, MI,
                                           /*AllowGeneralDerefMMO=*/false))
    return false;

  // Only allow promoting instructions whose physical defs are non-reserved
  // GR/FR data registers (never PR, AR, BR, CR, SP, FP, TP, or GP).
  const MachineFunction *MF = MI.getMF();
  if (!MF)
    return false;
  const MachineRegisterInfo &MRI = MF->getRegInfo();
  for (const MachineOperand &MO : MI.operands()) {
    if (MO.isReg() && MO.isDef() && MO.getReg().isPhysical()) {
      Register R = MO.getReg();
      if (RI.isConstantPhysReg(R))
        continue;
      if (MRI.isReserved(R) ||
          (!IA64::GRRegClass.contains(R) && !IA64::FRRegClass.contains(R)))
        return false;
    }
  }

  if (!NewPred.empty()) {
    if (NewPred.size() != 2 || !NewPred[0].isReg() ||
        !NewPred[0].getReg().isPhysical() ||
        !IA64::PRRegClass.contains(NewPred[0].getReg()))
      return false;
  }

  int PIdx = MI.findFirstPredOperandIdx();
  return PIdx != -1 && MI.getOperand(PIdx).isReg();
}

bool IA64InstrInfo::promotePredicatedInstr(
    MachineInstr &MI, ArrayRef<MachineOperand> NewPred) const {
  if (!canPromotePredicatedInstr(MI, {}, NewPred))
    return false;
  int PIdx = MI.findFirstPredOperandIdx();
  if (PIdx == -1)
    return false;

  MCRegister NewPReg =
      NewPred.empty() ? IA64::P0 : NewPred[0].getReg().asMCReg();
  MachineOperand &QPOp = MI.getOperand(PIdx);
  Register OldPReg = QPOp.getReg();
  QPOp.setReg(NewPReg);
  QPOp.setIsKill(false);
  QPOp.setIsUndef(false);

  // Collect explicit defs so we can strip any implicit-use tie added solely
  // for predicated redef tracking when promoting to unconditional (P0).
  SmallVector<MCRegister, 4> ExplicitDefs;
  if (NewPReg == IA64::P0) {
    for (unsigned I = 0, E = MI.getNumExplicitOperands(); I < E; ++I) {
      const MachineOperand &MO = MI.getOperand(I);
      if (MO.isReg() && MO.isDef() && MO.getReg().isPhysical())
        ExplicitDefs.push_back(MO.getReg().asMCReg());
    }
  }

  for (unsigned I = MI.getNumOperands(); I > MI.getNumExplicitOperands(); --I) {
    const MachineOperand &MO = MI.getOperand(I - 1);
    if (!MO.isReg() || !MO.isImplicit() || !MO.isUse())
      continue;
    Register R = MO.getReg();
    if (OldPReg != NewPReg && R == OldPReg) {
      MI.removeOperand(I - 1);
      continue;
    }
    if (NewPReg == IA64::P0 && R.isPhysical()) {
      bool MatchesExplicitDef = false;
      for (MCRegister D : ExplicitDefs) {
        if (RI.regsOverlap(R, D)) {
          MatchesExplicitDef = true;
          break;
        }
      }
      if (MatchesExplicitDef)
        MI.removeOperand(I - 1);
    }
  }
  return true;
}

bool IA64InstrInfo::canCombineExitCondition(
    const MachineBasicBlock & /*HeadMBB*/, const MachineBasicBlock &ArmMBB,
    ArrayRef<MachineOperand> ArmCond, ArrayRef<MachineOperand> ExitCond,
    const LivePhysRegs & /*LiveAtHeadEnd*/) const {
  if (ArmCond.size() != 2 || ExitCond.size() != 2 || !ArmCond[0].isReg() ||
      !ExitCond[0].isReg())
    return false;
  Register ArmR = ArmCond[0].getReg();
  Register ExitR = ExitCond[0].getReg();
  if (!ArmR.isPhysical() || !ExitR.isPhysical() || ArmR == IA64::P0 ||
      ExitR == IA64::P0)
    return false;
  MCRegister ArmP = ArmR.asMCReg();
  MCRegister ExitP = ExitR.asMCReg();
  if (!IA64::PRRegClass.contains(ArmP) || !IA64::PRRegClass.contains(ExitP))
    return false;

  // Verify ExitP is defined inside ArmMBB by an unpredicated dual-complement
  // compare upgradable to `.unc` via PredicateInstruction, with no subsequent
  // clobber of ExitP and no clobber of ArmP before the compare. If the compare
  // itself writes ArmP (e.g. `(p6) cmp.*.unc p6, p7 = ...`), it must be the
  // last non-meta instruction before the terminator so no later instruction
  // in ArmMBB is predicated on the overwritten ArmP.
  MachineBasicBlock::const_iterator TermIt = ArmMBB.getFirstTerminator();
  bool FoundDef = false;
  bool SawInstrAfterDef = false;
  for (auto It = TermIt; It != ArmMBB.begin();) {
    --It;
    if (It->isDebugInstr() || It->isMetaInstruction() || It->isPosition())
      continue;
    if (!FoundDef) {
      if (getUncCompareOpcode(It->getOpcode()) != 0 && isPredicable(*It) &&
          It->getNumOperands() >= 2 && It->getOperand(0).isReg() &&
          It->getOperand(1).isReg()) {
        const MachineOperand &Op0 = It->getOperand(0);
        const MachineOperand &Op1 = It->getOperand(1);
        if ((Op0.getReg() == ExitP && !Op0.isDead()) ||
            (Op1.getReg() == ExitP && !Op1.isDead())) {
          if (SawInstrAfterDef && instrClobbersPredReg(*It, ArmP, &RI))
            return false;
          FoundDef = true;
          continue;
        }
      }
      if (instrClobbersPredReg(*It, ExitP, &RI) ||
          instrClobbersPredReg(*It, ArmP, &RI))
        return false;
      SawInstrAfterDef = true;
      continue;
    }
    if (instrClobbersPredReg(*It, ArmP, &RI))
      return false;
  }
  return FoundDef;
}

bool IA64InstrInfo::materializeCombinedExitCondition(
    MachineBasicBlock & /*HeadMBB*/, ArrayRef<MachineOperand> /*ArmCond*/,
    ArrayRef<MachineOperand> ExitCond,
    SmallVectorImpl<MachineOperand> &CombinedExitCond,
    const DebugLoc & /*DL*/) const {
  if (ExitCond.size() != 2 || !ExitCond[0].isReg() ||
      !ExitCond[0].getReg().isPhysical() || ExitCond[0].getReg() == IA64::P0)
    return false;
  // PredicateBlock upgraded ArmMBB's defining compare to `(ArmP) cmp.*.unc`,
  // which already computes ExitP = (ArmP && ExitCond) in zero extra ops.
  CombinedExitCond.clear();
  CombinedExitCond.push_back(
      MachineOperand::CreateReg(ExitCond[0].getReg(), /*isDef=*/false));
  CombinedExitCond.push_back(
      MachineOperand::CreateReg(IA64::P0, /*isDef=*/false));
  return true;
}

static bool isIA64ActiveFrameForOutRegHoist(const MachineFunction &MF,
                                            const MachineBasicBlock &DstMBB,
                                            const MachineBasicBlock &SrcMBB) {
  if (MF.empty() || MF.hasEHFunclets() ||
      MF.getFunction().hasFnAttribute(Attribute::Naked))
    return false;
  // Require a non-shrink-wrapped entry prologue (`FrameSetup` in entry block
  // only, and never inside SrcMBB or after DstMBB's insert point) so stacked
  // OUT0..OUT7 registers are guaranteed allocated in DstMBB.
  bool EntryHasFrameSetup = false;
  for (const MachineInstr &MI : MF.front()) {
    if (MI.getFlag(MachineInstr::FrameSetup)) {
      EntryHasFrameSetup = true;
      break;
    }
  }
  if (!EntryHasFrameSetup)
    return false;
  for (const MachineInstr &MI : SrcMBB) {
    if (MI.getFlag(MachineInstr::FrameSetup) ||
        MI.getFlag(MachineInstr::FrameDestroy))
      return false;
  }
  for (const MachineInstr &MI : DstMBB) {
    if (MI.getFlag(MachineInstr::FrameDestroy))
      return false;
  }
  for (auto It = DstMBB.getFirstTerminator(), End = DstMBB.end(); It != End;
       ++It) {
    if (It->getFlag(MachineInstr::FrameSetup))
      return false;
  }
  return true;
}

const TargetRegisterClass *
IA64InstrInfo::getSuperblockHoistScratchRC(const MachineFunction &MF,
                                           const MachineInstr &MI,
                                           MCRegister OrigReg) const {
  if (MF.hasEHFunclets() || MF.getFunction().hasFnAttribute(Attribute::Naked))
    return nullptr;
  if (IA64::GRRegClass.contains(OrigReg))
    return &IA64::GR_SCRATCHRegClass;
  return nullptr;
}

bool IA64InstrInfo::isSafeReservedDefForSuperblockHoist(
    MCRegister Reg, const MachineInstr &MI, const MachineBasicBlock &SrcMBB,
    const MachineBasicBlock &DstMBB,
    const MachineBasicBlock &SideExitMBB) const {
  if (Reg < IA64::OUT0 || Reg > IA64::OUT7)
    return false;
  if (MI.isPseudo() || MI.isCall() || MI.mayStore() ||
      MI.hasUnmodeledSideEffects() || MI.hasOrderedMemoryRef() ||
      isPostIncrement(MI))
    return false;
  const MachineFunction *MF = MI.getMF();
  if (!MF || !isIA64ActiveFrameForOutRegHoist(*MF, DstMBB, SrcMBB))
    return false;
  if (DstMBB.isLiveIn(Reg) || SideExitMBB.isLiveIn(Reg))
    return false;
  for (const MachineInstr &DMI : DstMBB) {
    if (DMI.isDebugInstr() || DMI.isMetaInstruction() || DMI.isPosition())
      continue;
    if (DMI.readsRegister(Reg, &RI) || DMI.modifiesRegister(Reg, &RI))
      return false;
  }
  // Prove Reg is dead/unobserved along all paths reachable from SideExitMBB
  // (handling predicated defs and multi-BB trampolines via bounded BFS).
  constexpr unsigned MaxSideExitVisit = 16;
  SmallPtrSet<const MachineBasicBlock *, 16> Visited;
  SmallVector<const MachineBasicBlock *, 16> Worklist;
  Visited.insert(&SideExitMBB);
  Worklist.push_back(&SideExitMBB);
  while (!Worklist.empty()) {
    const MachineBasicBlock *Cur = Worklist.pop_back_val();
    if (Cur->isLiveIn(Reg))
      return false;
    bool KilledOnPath = false;
    for (const MachineInstr &EMI : *Cur) {
      if (EMI.isDebugInstr() || EMI.isMetaInstruction() || EMI.isPosition())
        continue;
      if (EMI.readsRegister(Reg, &RI))
        return false;
      if (!isPredicated(EMI) &&
          (EMI.definesRegister(Reg, &RI) || EMI.isCall() || EMI.isReturn())) {
        KilledOnPath = true;
        break;
      }
    }
    if (KilledOnPath)
      continue;
    for (const MachineBasicBlock *Succ : Cur->successors()) {
      if (Visited.contains(Succ))
        continue;
      if (Visited.size() >= MaxSideExitVisit)
        return false;
      Visited.insert(Succ);
      Worklist.push_back(Succ);
    }
  }
  // Require that SrcMBB actually consumes Reg at a call inside SrcMBB.
  bool ConsumedByCallInSrc = false;
  for (const MachineInstr &SMI : SrcMBB) {
    if (SMI.isCall() && SMI.readsRegister(Reg, &RI)) {
      ConsumedByCallInSrc = true;
      break;
    }
  }
  return ConsumedByCallInSrc;
}

bool IA64InstrInfo::isSafeToHoistAcrossBranch(
    const MachineInstr &MI, const MachineBasicBlock &SrcMBB,
    const MachineBasicBlock &DstMBB, bool WillPredicate,
    ArrayRef<MachineOperand> Cond) const {
  // Never hoist across counted-loop (`br.cloop`) branches encoded as a single
  // immediate opcode condition.
  if (Cond.size() == 1 && Cond[0].isImm())
    return false;

  if (MI.isPseudo() || MI.isBundle() || MI.isInlineAsm() ||
      MI.isMetaInstruction() || MI.isDebugInstr() || MI.isTerminator() ||
      MI.isBranch() || MI.isCall() || MI.isReturn() || MI.mayStore() ||
      MI.getDesc().isTrap() || MI.hasUnmodeledSideEffects() ||
      MI.hasOrderedMemoryRef() || MI.getFlag(MachineInstr::FrameSetup) ||
      MI.getFlag(MachineInstr::FrameDestroy) || isPostIncrement(MI))
    return false;

  unsigned Opc = MI.getOpcode();
  if (isNopOpcode(Opc) || Opc == IA64::STOP || Opc == IA64::ALLOC ||
      Opc == IA64::MOV_TO_PR || Opc == IA64::MOV_TO_PR_ROT ||
      Opc == IA64::MOV_FROM_PR || Opc == IA64::MOV_TO_AR_M ||
      Opc == IA64::MOV_TO_AR_I || Opc == IA64::MOV_FROM_AR_M ||
      Opc == IA64::MOV_FROM_AR_I || isModSchedBranchOpcode(Opc))
    return false;

  // Only allow hoisting instructions whose physical defs are non-reserved
  // GR/FR/PR registers, or unpredicated outgoing call-arg registers OUT0..OUT7
  // inside an active non-shrink-wrapped frame.
  const MachineFunction *MF = MI.getMF();
  if (!MF)
    return false;
  const MachineRegisterInfo &MRI = MF->getRegInfo();
  for (const MachineOperand &MO : MI.operands()) {
    if (MO.isReg() && MO.isDef() && MO.getReg().isPhysical()) {
      Register R = MO.getReg();
      if (RI.isConstantPhysReg(R))
        continue;
      if (MRI.isReserved(R)) {
        if (!WillPredicate && R >= IA64::OUT0 && R <= IA64::OUT7 &&
            isIA64ActiveFrameForOutRegHoist(*MF, DstMBB, SrcMBB))
          continue;
        return false;
      }
      if (!IA64::GRRegClass.contains(R) && !IA64::FRRegClass.contains(R) &&
          !IA64::PRRegClass.contains(R))
        return false;
    }
  }

  uint64_t Flags = MI.getDesc().TSFlags;
  if (IA64::isPlaceFirst(Flags) || IA64::isPlaceLast(Flags) ||
      IA64::isPlaceSlot2(Flags) || IA64::isCheckLoad(Flags) ||
      IA64::isUncondPredWriter(Flags))
    return false;

  if (MI.mayRaiseFPException())
    return false;

  if (!WillPredicate &&
      (IA64::getUnitKind(Flags) == IA64::UnitF || IA64::isFP(Flags))) {
    switch (Opc) {
    case IA64::FMERGE_S:
    case IA64::FMERGE_NS:
    case IA64::FMERGE_SE:
    case IA64::FAND:
    case IA64::FANDCM:
    case IA64::FOR:
    case IA64::FXOR:
    case IA64::FSELECT:
    case IA64::XMA_L:
    case IA64::XMA_H:
    case IA64::XMA_HU:
      break;
    default:
      return false;
    }
  }

  // Avoid hoisting compares in predicated mode (would upgrade to .unc).
  if (WillPredicate && (MI.isCompare() || !isPredicable(MI) || isPredicated(MI)))
    return false;

  // Protect IA-64's 0-cycle integer `cmp -> (p) br` bypass: hoisting a
  // predicated instruction `(pNotTaken) op` between an integer compare/tbit
  // and its trailing conditional branch introduces a 1-cycle predicate RAW
  // stop and splits `cmp` into a standalone 2-NOP bundle.
  if (WillPredicate && !Cond.empty() && Cond[0].isReg() &&
      Cond[0].getReg().isPhysical() && Cond[0].getReg() != IA64::P0) {
    MCRegister PredReg = Cond[0].getReg().asMCReg();
    SmallVector<const MachineInstr *, 8> AfterCmpOps;
    const MachineInstr *DefMI = nullptr;
    for (auto It = DstMBB.getFirstTerminator(); It != DstMBB.begin();) {
      --It;
      if (It->isDebugInstr() || It->isMetaInstruction() || It->isPosition())
        continue;
      if (instrClobbersPredReg(*It, PredReg, &RI)) {
        DefMI = &*It;
        break;
      }
      AfterCmpOps.push_back(&*It);
    }
    if (DefMI && !IA64::isFP(DefMI->getDesc().TSFlags) &&
        (DefMI->isCompare() || isDualComplementCompareOpcode(DefMI->getOpcode()))) {
      SmallVector<MCRegister, 2> DefPreds;
      for (const MachineOperand &MO : DefMI->operands()) {
        if (MO.isReg() && MO.isDef() && MO.getReg().isPhysical() &&
            MO.getReg() != IA64::P0 && IA64::PRRegClass.contains(MO.getReg()))
          DefPreds.push_back(MO.getReg().asMCReg());
      }
      bool AlreadyHasNonBranchPredReader = false;
      for (const MachineInstr *Op : AfterCmpOps) {
        for (MCRegister DP : DefPreds) {
          if (Op->readsRegister(DP, &RI)) {
            AlreadyHasNonBranchPredReader = true;
            break;
          }
        }
        if (AlreadyHasNonBranchPredReader)
          break;
      }
      if (!AlreadyHasNonBranchPredReader)
        return false;
    }
  }

  // Allow loads only when guaranteed non-faulting (fixed-stack/GOT/
  // constant-pool or explicit dereferenceable MMO). Speculative pointer loads
  // require hardware `ld.s`/`chk.s`.
  if (MI.mayLoad() &&
      !isIA64LoadGuaranteedDereferenceable(*this, MI,
                                           /*AllowGeneralDerefMMO=*/true))
    return false;

  return true;
}

bool IA64InstrInfo::callClobbersGP(const MachineInstr &MI,
                                   const IA64Subtarget &STI) {
  if (STI.hasConstantGP() || STI.hasAutoPIC())
    return false;
  unsigned Opc = MI.getOpcode();
  if (Opc == IA64::PSEUDO_CHKSTK || Opc == IA64::PSEUDO_CHKSTK_REG ||
      Opc == IA64::PSEUDO_TAIL_CALL)
    return false;
  if (!MI.isCall())
    return false;
  if (Opc != IA64::PSEUDO_CALL_DIRECT && Opc != IA64::PSEUDO_CALL_LONG)
    return true;
  if (MI.getNumOperands() < 1 || !MI.getOperand(0).isGlobal())
    return true;
  const GlobalValue *GV = MI.getOperand(0).getGlobal();
  if (!GV)
    return true;

  // Peel non-interposable same-module GlobalAlias chains; reject GlobalIFunc,
  // GlobalVariable, declarations, interposable symbols, and cross-DSO calls.
  for (unsigned Depth = 0; Depth < 8; ++Depth) {
    bool SameModuleNonInterposable =
        !GV->isDeclarationForLinker() &&
        (GV->hasLocalLinkage() ||
         (GV->isDSOLocal() && !GV->isInterposable()));
    if (!SameModuleNonInterposable)
      return true;
    const auto *GA = dyn_cast<GlobalAlias>(GV);
    if (!GA)
      break;
    const Constant *Aliasee = GA->getAliasee();
    if (!Aliasee)
      return true;
    GV = dyn_cast<GlobalValue>(Aliasee->stripPointerCasts());
    if (!GV)
      return true;
  }

  const auto *CalleeFn = dyn_cast<Function>(GV);
  if (!CalleeFn || CalleeFn->isDeclarationForLinker() ||
      CalleeFn->hasFnAttribute(Attribute::Naked))
    return true;

  // Reject same-module callees whose target-features enable +constant-gp or
  // +auto-pic, since such callees omit their own gp save/restore around
  // external calls while this caller does not assume constant GP.
  if (CalleeFn->hasFnAttribute("target-features")) {
    StringRef Features =
        CalleeFn->getFnAttribute("target-features").getValueAsString();
    bool CalleeConstGP = false;
    bool CalleeAutoPIC = false;
    SmallVector<StringRef, 8> FeatList;
    Features.split(FeatList, ',', -1, /*KeepEmpty=*/false);
    for (StringRef F : FeatList) {
      if (F == "+constant-gp")
        CalleeConstGP = true;
      else if (F == "-constant-gp")
        CalleeConstGP = false;
      else if (F == "+auto-pic")
        CalleeAutoPIC = true;
      else if (F == "-auto-pic")
        CalleeAutoPIC = false;
    }
    if (CalleeConstGP || CalleeAutoPIC)
      return true;
  }
  return false;
}
