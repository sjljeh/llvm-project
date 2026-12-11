//===-- IA64ControlSpec.cpp - IA-64 Hardware Control Speculation ----------===//
//
// Part of the LLVM Project, under the Apache License v2.0 with LLVM Exceptions.
// See https://llvm.org/LICENSE.txt for license information.
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
//
//===----------------------------------------------------------------------===//
//
// Implements Intel Itanium (IA-64) hardware control speculation:
//  1. IA64ControlSpecPass (post-RA, post-SuperblockHoist, post-LoadPairOpt /
//     pre-PostMachineScheduler): hoists potentially-faulting scalar loads
//     (`ld{1,2,4,8}`, `ldf{s,d,e,8}`, plus optional paired `adds` address
//     computation) across conditional side-exit branches as speculative loads
//     (`ld*.s` / `ldf*.s`) and inserts non-terminator `PSEUDO_CHK_S_INT` /
//     `PSEUDO_CHK_S_FP` checks at the original load sites while enforcing
//     strict dead-in-side-exit and base-address anti-overwrite invariants.
//  2. IA64SpecCheckDAGMutation (PostMachineScheduler DAG mutation): enforces
//     ordering from `PSEUDO_CHK_S_*` to consumers of the checked register with
//     0-cycle latency for pure ALU/compare/direct-branch consumers so `chk.s`
//     co-issues in the same instruction group as its first consumer.
//  3. IA64EmitRecoveryBlocksPass (post-IA64StopBitPass, pre-IA64BundlerPass):
//     lowers `PSEUDO_CHK_S_*` into real `chk.s.{m,i}` / `chk.s` targeting
//     out-of-line recovery blocks (`%bb.rec`), absorbs safe same-group trailing
//     consumers into `%bb.rec` for 0-cycle hot-path checking, inserts stop bits
//     inside `%bb.rec`, and assigns cold recovery blocks to
//     `MBBSectionID::ColdSectionID` (`.text$zy` on WinCOFF / `.text.split.<fn>`
//     on ELF) when `-ia64-cold-section-split` is enabled and eligible.
//
// Supports both Legacy Pass Manager and LLVM 24 New Pass Manager (NPM).
//
//===----------------------------------------------------------------------===//

#include "IA64.h"
#include "IA64InstrInfo.h"
#include "IA64MachineFunctionInfo.h"
#include "IA64Subtarget.h"
#include "MCTargetDesc/IA64BaseInfo.h"
#include "llvm/ADT/DenseMap.h"
#include "llvm/ADT/DenseSet.h"
#include "llvm/ADT/STLExtras.h"
#include "llvm/ADT/SmallPtrSet.h"
#include "llvm/ADT/SmallSet.h"
#include "llvm/ADT/SmallVector.h"
#include "llvm/ADT/Statistic.h"
#include "llvm/CodeGen/LivePhysRegs.h"
#include "llvm/CodeGen/MFPropsModifier.h"
#include "llvm/CodeGen/MachineBasicBlock.h"
#include "llvm/CodeGen/MachineFrameInfo.h"
#include "llvm/CodeGen/MachineFunction.h"
#include "llvm/CodeGen/MachineFunctionPass.h"
#include "llvm/CodeGen/MachineInstr.h"
#include "llvm/CodeGen/MachineInstrBuilder.h"
#include "llvm/CodeGen/MachineMemOperand.h"
#include "llvm/CodeGen/MachinePassManager.h"
#include "llvm/CodeGen/MachineRegisterInfo.h"
#include "llvm/CodeGen/PseudoSourceValue.h"
#include "llvm/CodeGen/ScheduleDAG.h"
#include "llvm/CodeGen/ScheduleDAGInstrs.h"
#include "llvm/CodeGen/ScheduleDAGMutation.h"
#include "llvm/IR/Function.h"
#include "llvm/PassRegistry.h"
#include "llvm/Support/BranchProbability.h"
#include "llvm/Support/CommandLine.h"
#include "llvm/Support/Debug.h"
#include "llvm/Support/MathExtras.h"
#include <algorithm>
#include <iterator>
#include <memory>

#define DEBUG_TYPE "ia64-control-spec"

STATISTIC(NumSpecLoadsHoisted,
          "Number of IA-64 scalar loads hoisted as speculative ld*.s/ldf*.s");
STATISTIC(NumSpecAddrAddsHoisted,
          "Number of IA-64 address ops hoisted alongside speculative loads");
STATISTIC(NumSpecPostIncHoisted,
          "Number of IA-64 post-increment speculative loads hoisted");
STATISTIC(NumSpecChainedHoisted,
          "Number of IA-64 chained 2-deep speculative loads hoisted");
STATISTIC(NumSpecSharedChkSElided,
          "Number of IA-64 depth-1 chk.s elided via NaT-propagating chained chk.s");
STATISTIC(NumSpecNatMerged,
          "Number of IA-64 speculative checks merged via NaT propagation");
STATISTIC(NumSpecDstRenamed,
          "Number of IA-64 speculative loads enabled via scratch DstReg renaming");
STATISTIC(NumChkSSunk,
          "Number of IA-64 PSEUDO_CHK_S instructions sunk toward consumers");
STATISTIC(NumPreAbsorptionSunk,
          "Number of independent ops moved before chk.s prior to absorption");
STATISTIC(NumRecoveryBlocksEmitted,
          "Number of IA-64 chk.s recovery blocks emitted");
STATISTIC(NumSameGroupConsumersAbsorbed,
          "Number of same-group consumers absorbed into chk.s recovery blocks");
STATISTIC(NumColdRecoveryBlocksSplit,
          "Number of IA-64 recovery blocks placed in cold .text$zy/.text.split");

using namespace llvm;

static cl::opt<bool> EnableIA64ControlSpec(
    "ia64-enable-control-spec", cl::init(true), cl::Hidden,
    cl::desc("Enable IA-64 hardware control speculation (ld*.s + chk.s)"));

static cl::opt<bool> EnableIA64ColdSectionSplit(
    "ia64-cold-section-split", cl::init(true), cl::Hidden,
    cl::desc("Place IA-64 cold chk.s recovery blocks in .text$zy (COFF) or "
             ".text.split.<fn> (ELF)"));

static cl::opt<unsigned> MaxSpecLoadsPerEdge(
    "ia64-max-spec-loads-per-edge", cl::init(6), cl::Hidden,
    cl::desc("Maximum speculative loads hoisted across a single branch edge"));

static cl::opt<unsigned> MaxHotSuccScanWindow(
    "ia64-control-spec-scan-window", cl::init(36), cl::Hidden,
    cl::desc("Maximum instructions scanned in hot successor for control spec"));

namespace {

static bool isPseudoChkSChain2(unsigned Opc) {
  return Opc == IA64::PSEUDO_CHK_S_CHAIN2_INT ||
         Opc == IA64::PSEUDO_CHK_S_CHAIN2_FP;
}

static bool isPseudoChkSGroup(unsigned Opc) {
  return Opc == IA64::PSEUDO_CHK_S_GROUP_INT ||
         Opc == IA64::PSEUDO_CHK_S_GROUP_FP;
}

static bool isPseudoChkS(unsigned Opc) {
  return Opc == IA64::PSEUDO_CHK_S_INT || Opc == IA64::PSEUDO_CHK_S_FP ||
         isPseudoChkSChain2(Opc) || isPseudoChkSGroup(Opc);
}

static bool isPseudoChkSFP(unsigned Opc) {
  return Opc == IA64::PSEUDO_CHK_S_FP ||
         Opc == IA64::PSEUDO_CHK_S_CHAIN2_FP ||
         Opc == IA64::PSEUDO_CHK_S_GROUP_FP;
}

static bool isRealChkSOpcode(unsigned Opc) {
  return Opc == IA64::CHK_S_M || Opc == IA64::CHK_S_I || Opc == IA64::CHK_S_FP;
}

static MCRegister getPseudoChkSQP(const MachineInstr &MI) {
  unsigned Opc = MI.getOpcode();
  unsigned Idx =
      isPseudoChkSChain2(Opc) ? 12U : (isPseudoChkSGroup(Opc) ? 2U : 4U);
  return MI.getOperand(Idx).getReg().asMCReg();
}

static void
getPseudoChkSWatchRegs(const MachineInstr &MI,
                       SmallVectorImpl<MCRegister> &CheckedRegs,
                       SmallVectorImpl<MCRegister> &AddrBaseRegs) {
  CheckedRegs.clear();
  AddrBaseRegs.clear();
  MCRegister ChkReg = MI.getOperand(0).getReg().asMCReg();
  if (ChkReg != IA64::R0)
    CheckedRegs.push_back(ChkReg);

  if (isPseudoChkSGroup(MI.getOpcode())) {
    for (unsigned I = 3, E = MI.getNumOperands(); I < E; ++I) {
      const MachineOperand &MO = MI.getOperand(I);
      if (!MO.isReg() || !MO.getReg().isPhysical())
        continue;
      MCRegister R = MO.getReg().asMCReg();
      if (R == IA64::R0 || R == IA64::F0 || R == IA64::F1 || R == IA64::P0)
        continue;
      if (MO.isDef()) {
        if (!llvm::is_contained(CheckedRegs, R))
          CheckedRegs.push_back(R);
      } else if (MO.readsReg()) {
        if (!llvm::is_contained(AddrBaseRegs, R))
          AddrBaseRegs.push_back(R);
      }
    }
    return;
  }

  MCRegister AddrReg = MI.getOperand(1).getReg().asMCReg();
  if (AddrReg != IA64::R0)
    AddrBaseRegs.push_back(AddrReg);

  if (isPseudoChkSChain2(MI.getOpcode())) {
    MCRegister PDst = MI.getOperand(4).getReg().asMCReg();
    MCRegister PAddr = MI.getOperand(5).getReg().asMCReg();
    unsigned POrigOpc = static_cast<unsigned>(MI.getOperand(6).getImm());
    unsigned MidOpc = static_cast<unsigned>(MI.getOperand(7).getImm());
    MCRegister MidSrc1 = MI.getOperand(8).getReg().asMCReg();
    MCRegister MidSrc2 = MI.getOperand(9).getReg().asMCReg();
    if (POrigOpc != 0) {
      if (PDst != IA64::R0 && !llvm::is_contained(CheckedRegs, PDst))
        CheckedRegs.push_back(PDst);
      if (PAddr != IA64::R0 && !llvm::is_contained(AddrBaseRegs, PAddr))
        AddrBaseRegs.push_back(PAddr);
    }
    if (MidOpc != 0) {
      if (AddrReg != IA64::R0 && !llvm::is_contained(CheckedRegs, AddrReg))
        CheckedRegs.push_back(AddrReg);
      if (MidSrc1 != IA64::R0 && !llvm::is_contained(AddrBaseRegs, MidSrc1))
        AddrBaseRegs.push_back(MidSrc1);
      if (MidSrc2 != IA64::R0 && !llvm::is_contained(AddrBaseRegs, MidSrc2))
        AddrBaseRegs.push_back(MidSrc2);
    }
  }
}

struct MidAddrOpDesc {
  unsigned Opc = 0;
  MCRegister Src1 = IA64::R0;
  MCRegister Src2 = IA64::R0;
  int64_t Imm1 = 0;
  int64_t Imm2 = 0;
};

static bool extractMidAddrOpDesc(const MachineInstr &MI, MidAddrOpDesc &Out) {
  Out = MidAddrOpDesc{};
  unsigned Opc = MI.getOpcode();
  Out.Opc = Opc;
  switch (Opc) {
  case IA64::ADDS:
    if (MI.getNumOperands() < 4 || !MI.getOperand(1).isImm() ||
        !MI.getOperand(2).isReg() || !MI.getOperand(2).getReg().isPhysical())
      return false;
    Out.Imm1 = MI.getOperand(1).getImm();
    Out.Src1 = MI.getOperand(2).getReg().asMCReg();
    return true;
  case IA64::ADD:
  case IA64::ADDP4:
    if (MI.getNumOperands() < 4 || !MI.getOperand(1).isReg() ||
        !MI.getOperand(2).isReg() || !MI.getOperand(1).getReg().isPhysical() ||
        !MI.getOperand(2).getReg().isPhysical())
      return false;
    Out.Src1 = MI.getOperand(1).getReg().asMCReg();
    Out.Src2 = MI.getOperand(2).getReg().asMCReg();
    return true;
  case IA64::SHLADD:
    if (MI.getNumOperands() < 5 || !MI.getOperand(1).isReg() ||
        !MI.getOperand(2).isImm() || !MI.getOperand(3).isReg() ||
        !MI.getOperand(1).getReg().isPhysical() ||
        !MI.getOperand(3).getReg().isPhysical())
      return false;
    Out.Src1 = MI.getOperand(1).getReg().asMCReg();
    Out.Imm1 = MI.getOperand(2).getImm();
    Out.Src2 = MI.getOperand(3).getReg().asMCReg();
    return true;
  case IA64::ZXT1:
  case IA64::ZXT2:
  case IA64::ZXT4:
  case IA64::SXT1:
  case IA64::SXT2:
  case IA64::SXT4:
    if (MI.getNumOperands() < 3 || !MI.getOperand(1).isReg() ||
        !MI.getOperand(1).getReg().isPhysical())
      return false;
    Out.Src1 = MI.getOperand(1).getReg().asMCReg();
    return true;
  case IA64::EXTR:
  case IA64::EXTR_U:
  case IA64::DEP_Z:
    if (MI.getNumOperands() < 5 || !MI.getOperand(1).isReg() ||
        !MI.getOperand(2).isImm() || !MI.getOperand(3).isImm() ||
        !MI.getOperand(1).getReg().isPhysical())
      return false;
    Out.Src1 = MI.getOperand(1).getReg().asMCReg();
    Out.Imm1 = MI.getOperand(2).getImm();
    Out.Imm2 = MI.getOperand(3).getImm();
    return true;
  case IA64::DEP:
    if (MI.getNumOperands() < 6 || !MI.getOperand(1).isReg() ||
        !MI.getOperand(2).isReg() || !MI.getOperand(3).isImm() ||
        !MI.getOperand(4).isImm() || !MI.getOperand(1).getReg().isPhysical() ||
        !MI.getOperand(2).getReg().isPhysical())
      return false;
    Out.Src1 = MI.getOperand(1).getReg().asMCReg();
    Out.Src2 = MI.getOperand(2).getReg().asMCReg();
    Out.Imm1 = MI.getOperand(3).getImm();
    Out.Imm2 = MI.getOperand(4).getImm();
    return true;
  default:
    return false;
  }
}

static void emitMidAddrOp(MachineBasicBlock &BB,
                          MachineBasicBlock::iterator InsertPt,
                          const DebugLoc &DL, const MidAddrOpDesc &Desc,
                          MCRegister DstReg, MCRegister PredReg,
                          const IA64InstrInfo &TII) {
  switch (Desc.Opc) {
  case IA64::ADDS:
    BuildMI(BB, InsertPt, DL, TII.get(IA64::ADDS), DstReg)
        .addImm(Desc.Imm1)
        .addReg(Desc.Src1)
        .addReg(PredReg);
    return;
  case IA64::ADD:
  case IA64::ADDP4:
    BuildMI(BB, InsertPt, DL, TII.get(Desc.Opc), DstReg)
        .addReg(Desc.Src1)
        .addReg(Desc.Src2)
        .addReg(PredReg);
    return;
  case IA64::SHLADD:
    BuildMI(BB, InsertPt, DL, TII.get(IA64::SHLADD), DstReg)
        .addReg(Desc.Src1)
        .addImm(Desc.Imm1)
        .addReg(Desc.Src2)
        .addReg(PredReg);
    return;
  case IA64::ZXT1:
  case IA64::ZXT2:
  case IA64::ZXT4:
  case IA64::SXT1:
  case IA64::SXT2:
  case IA64::SXT4:
    BuildMI(BB, InsertPt, DL, TII.get(Desc.Opc), DstReg)
        .addReg(Desc.Src1)
        .addReg(PredReg);
    return;
  case IA64::EXTR:
  case IA64::EXTR_U:
  case IA64::DEP_Z:
    BuildMI(BB, InsertPt, DL, TII.get(Desc.Opc), DstReg)
        .addReg(Desc.Src1)
        .addImm(Desc.Imm1)
        .addImm(Desc.Imm2)
        .addReg(PredReg);
    return;
  case IA64::DEP:
    BuildMI(BB, InsertPt, DL, TII.get(IA64::DEP), DstReg)
        .addReg(Desc.Src1)
        .addReg(Desc.Src2)
        .addImm(Desc.Imm1)
        .addImm(Desc.Imm2)
        .addReg(PredReg);
    return;
  default:
    llvm_unreachable("Unsupported intermediate address opcode in recovery");
  }
}

static bool isDirectUncondBrOpcode(unsigned Opc) {
  return Opc == IA64::BR_UNCOND_SPTK_FEW || Opc == IA64::BR_UNCOND_SPTK_MANY;
}

static bool isDirectMbbBranchOpcode(unsigned Opc) {
  switch (Opc) {
  case IA64::PSEUDO_BR:
  case IA64::PSEUDO_BR_COND:
  case IA64::BR_UNCOND_SPTK_FEW:
  case IA64::BR_UNCOND_SPTK_MANY:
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

static bool isDirectPostExpandBranch(const MachineInstr &MI) {
  unsigned Opc = MI.getOpcode();
  if (!isDirectMbbBranchOpcode(Opc) || Opc == IA64::PSEUDO_BR ||
      Opc == IA64::PSEUDO_BR_COND)
    return false;
  if (isDirectUncondBrOpcode(Opc))
    return MI.getNumOperands() >= 1 && MI.getOperand(0).isMBB();
  return MI.getNumOperands() >= 2 && MI.getOperand(0).isMBB() &&
         MI.getOperand(1).isReg();
}

static bool isDirectUncondMbbBranch(const MachineInstr &MI) {
  unsigned Opc = MI.getOpcode();
  if (isDirectUncondBrOpcode(Opc))
    return MI.getNumOperands() >= 1 && MI.getOperand(0).isMBB();
  return isDirectPostExpandBranch(MI) &&
         MI.getOperand(1).getReg() == IA64::P0;
}

static bool isCallerSavedScratchSpecReg(MCRegister Reg, bool IsFP) {
  if (IsFP)
    return (Reg >= IA64::F6 && Reg <= IA64::F15) ||
           (Reg >= IA64::F32 && Reg <= IA64::F127);
  return (Reg >= IA64::R14 && Reg <= IA64::R31) ||
         (Reg >= IA64::R8 && Reg <= IA64::R11) ||
         Reg == IA64::R2 || Reg == IA64::R3;
}

static bool isWritableSpecDstReg(MCRegister Reg, bool IsFP,
                                 const MachineRegisterInfo &MRI,
                                 bool InPrePrologue = false) {
  if (!Reg.isValid() || MRI.isReserved(Reg))
    return false;
  if (InPrePrologue && !isCallerSavedScratchSpecReg(Reg, IsFP))
    return false;
  if (IsFP)
    return Reg >= IA64::F2 && Reg <= IA64::F127;
  // Reject R0 (zero), R1 (GP), R12 (SP), R13 (TP), and outgoing call args
  // OUT0..OUT7 (which are finalized into r(32+sol+k) later).
  if (Reg < IA64::R2 || Reg > IA64::R111)
    return false;
  if (Reg == IA64::R12 || Reg == IA64::R13)
    return false;
  if (Reg >= IA64::OUT0 && Reg <= IA64::OUT7)
    return false;
  return true;
}

static bool isGuaranteedSafeLoad(const MachineInstr &MI,
                                 const IA64InstrInfo &TII, MCRegister AddrReg,
                                 bool AllowConstantPool = true) {
  if (AddrReg == IA64::R12 || AddrReg == IA64::R1)
    return true;
  int FI = 0;
  if (TII.isLoadFromStackSlot(MI, FI))
    return true;
  if (!MI.memoperands_empty()) {
    bool AllSafePSV = true;
    for (const MachineMemOperand *MMO : MI.memoperands()) {
      const PseudoSourceValue *PSV = MMO->getPseudoValue();
      if (!PSV || (!PSV->isGOT() &&
                   !(AllowConstantPool && PSV->isConstantPool()) &&
                   PSV->kind() != PseudoSourceValue::FixedStack &&
                   PSV->kind() != PseudoSourceValue::Stack)) {
        AllSafePSV = false;
        break;
      }
    }
    if (AllSafePSV)
      return true;
  }
  return false;
}

static bool isDirectBrCallOpcode(unsigned Opc) {
  switch (Opc) {
  case IA64::BR_CALL_SPTK_FEW:
  case IA64::BR_CALL_SPTK_FEW_CLR:
  case IA64::BR_CALL_SPTK_MANY:
  case IA64::BR_CALL_SPTK_MANY_CLR:
  case IA64::BR_CALL_SPNT_FEW:
  case IA64::BR_CALL_SPNT_FEW_CLR:
  case IA64::BR_CALL_SPNT_MANY:
  case IA64::BR_CALL_SPNT_MANY_CLR:
  case IA64::BR_CALL_DPTK_FEW:
  case IA64::BR_CALL_DPTK_FEW_CLR:
  case IA64::BR_CALL_DPTK_MANY:
  case IA64::BR_CALL_DPTK_MANY_CLR:
  case IA64::BR_CALL_DPNT_FEW:
  case IA64::BR_CALL_DPNT_FEW_CLR:
  case IA64::BR_CALL_DPNT_MANY:
  case IA64::BR_CALL_DPNT_MANY_CLR:
    return true;
  default:
    return false;
  }
}

static bool isIndirectBrCallOpcode(unsigned Opc) {
  switch (Opc) {
  case IA64::BR_CALL_IND_SPTK_FEW:
  case IA64::BR_CALL_IND_SPTK_FEW_CLR:
  case IA64::BR_CALL_IND_SPTK_MANY:
  case IA64::BR_CALL_IND_SPTK_MANY_CLR:
  case IA64::BR_CALL_IND_SPNT_FEW:
  case IA64::BR_CALL_IND_SPNT_FEW_CLR:
  case IA64::BR_CALL_IND_SPNT_MANY:
  case IA64::BR_CALL_IND_SPNT_MANY_CLR:
  case IA64::BR_CALL_IND_DPTK_FEW:
  case IA64::BR_CALL_IND_DPTK_FEW_CLR:
  case IA64::BR_CALL_IND_DPTK_MANY:
  case IA64::BR_CALL_IND_DPTK_MANY_CLR:
  case IA64::BR_CALL_IND_DPNT_FEW:
  case IA64::BR_CALL_IND_DPNT_FEW_CLR:
  case IA64::BR_CALL_IND_DPNT_MANY:
  case IA64::BR_CALL_IND_DPNT_MANY_CLR:
    return true;
  default:
    return false;
  }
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

static bool isDirectUncondBrRet(const MachineInstr &MI) {
  if (!isDirectBrRetOpcode(MI.getOpcode()))
    return false;
  int PIdx = MI.findFirstPredOperandIdx();
  return PIdx >= 0 && MI.getOperand(PIdx).isReg() &&
         MI.getOperand(PIdx).getReg() == IA64::P0;
}

static bool clobbersViaRegMask(const MachineInstr &MI, MCRegister Reg) {
  for (const MachineOperand &MO : MI.operands()) {
    if (MO.isRegMask() && MO.clobbersPhysReg(Reg))
      return true;
  }
  return false;
}

static bool isHoistableAddrOp(const MachineInstr &MI, MCRegister &OutDst,
                              SmallVectorImpl<MCRegister> &OutSrcs) {
  OutSrcs.clear();
  if (MI.getFlag(MachineInstr::FrameSetup) ||
      MI.getFlag(MachineInstr::FrameDestroy))
    return false;
  int PIdx = MI.findFirstPredOperandIdx();
  if (PIdx < 0 || !MI.getOperand(PIdx).isReg() ||
      MI.getOperand(PIdx).getReg() != IA64::P0)
    return false;
  if (MI.getNumOperands() < 2 || !MI.getOperand(0).isReg() ||
      !MI.getOperand(0).isDef())
    return false;
  Register Dst = MI.getOperand(0).getReg();
  if (!Dst.isPhysical())
    return false;
  OutDst = Dst.asMCReg();

  unsigned Opc = MI.getOpcode();
  switch (Opc) {
  case IA64::ADDS:
  case IA64::ADD:
  case IA64::ADDP4:
  case IA64::SHLADD:
  case IA64::ZXT1:
  case IA64::ZXT2:
  case IA64::ZXT4:
  case IA64::SXT1:
  case IA64::SXT2:
  case IA64::SXT4:
  case IA64::EXTR:
  case IA64::EXTR_U:
  case IA64::DEP:
  case IA64::DEP_Z:
  case IA64::DEP_IMM1:
  case IA64::DEP_Z_IMM:
    break;
  default:
    return false;
  }

  for (unsigned I = 1, E = MI.getDesc().getNumOperands(); I < E; ++I) {
    if (static_cast<int>(I) == PIdx)
      continue;
    const MachineOperand &MO = MI.getOperand(I);
    if (!MO.isReg())
      continue;
    if (MO.isUndef())
      return false;
    Register R = MO.getReg();
    if (!R.isPhysical())
      return false;
    MCRegister Phys = R.asMCReg();
    if (Phys == IA64::R0)
      continue;
    if (Phys == OutDst)
      return false;
    if (Opc == IA64::ADDS && (Phys == IA64::R12 || Phys == IA64::R1))
      return false;
    OutSrcs.push_back(Phys);
  }
  return !OutSrcs.empty();
}

static bool isHoistableAddrAdds(const MachineInstr &MI, MCRegister &OutDst,
                                MCRegister &OutBase) {
  if (MI.getOpcode() != IA64::ADDS || MI.getNumOperands() < 4)
    return false;
  SmallVector<MCRegister, 2> Srcs;
  if (!isHoistableAddrOp(MI, OutDst, Srcs) || Srcs.size() != 1)
    return false;
  OutBase = Srcs[0];
  return true;
}

static void populateEarlyReturnSideExitLive(const MachineFunction &MF,
                                            const MachineBasicBlock &DstMBB,
                                            MachineBasicBlock::const_iterator TermBegin,
                                            const TargetRegisterInfo *TRI,
                                            LivePhysRegs &SideExitLive) {
  // ABI integer/FP return registers.
  for (unsigned R = IA64::R8; R <= IA64::R11; ++R)
    SideExitLive.addReg(MCRegister(R));
  for (unsigned F = IA64::F8; F <= IA64::F15; ++F)
    SideExitLive.addReg(MCRegister(F));
  // Callee-saved registers (R4..R7, F2..F5, F16..F31, B1..B5, P1..P5, P16..P63).
  if (const MCPhysReg *CSRs = TRI->getCalleeSavedRegs(&MF)) {
    for (const MCPhysReg *I = CSRs; *I; ++I)
      SideExitLive.addReg(*I);
  }
  // Fixed ABI/frame/special registers.
  for (MCRegister R :
       {MCRegister(IA64::R1), MCRegister(IA64::R12), MCRegister(IA64::R13),
        MCRegister(IA64::B0), MCRegister(IA64::AR64), MCRegister(IA64::AR65),
        MCRegister(IA64::AR36), MCRegister(IA64::AR40),
        MCRegister(IA64::PR_REG)})
    SideExitLive.addReg(R);
  // Any explicit or implicit register read by DstMBB's terminators.
  for (auto TI = TermBegin, TE = DstMBB.end(); TI != TE; ++TI) {
    for (const MachineOperand &MO : TI->operands()) {
      if (MO.isReg() && MO.getReg().isPhysical() && MO.readsReg())
        SideExitLive.addReg(MO.getReg().asMCReg());
    }
  }
}

static bool sinkPseudoChkS(MachineFunction &MF, const TargetRegisterInfo *TRI) {
  bool Changed = false;
  for (MachineBasicBlock &MBB : MF) {
    SmallVector<MachineInstr *, 8> Chks;
    for (MachineInstr &MI : MBB) {
      if (isPseudoChkS(MI.getOpcode()))
        Chks.push_back(&MI);
    }
    if (Chks.empty())
      continue;

    bool MBBChanged = false;
    // Sink bottom-up so later checks clear the path for earlier checks.
    for (MachineInstr *ChkMI : llvm::reverse(Chks)) {
      SmallVector<MCRegister, 4> CheckedRegs, AddrBaseRegs;
      getPseudoChkSWatchRegs(*ChkMI, CheckedRegs, AddrBaseRegs);
      MCRegister QP = getPseudoChkSQP(*ChkMI);

      auto NextIt = std::next(ChkMI->getIterator());
      auto InsertPt = NextIt;
      for (auto It = NextIt, End = MBB.instr_end(); It != End; ++It) {
        if (It->isDebugInstr() || It->isMetaInstruction())
          continue;
        if (It->isTerminator() || It->isBranch() || It->isReturn() ||
            It->isCall() || It->isInlineAsm() || It->isPosition() ||
            It->hasUnmodeledSideEffects() || It->hasOrderedMemoryRef() ||
            It->mayStore() || It->getDesc().isTrap() ||
            It->getFlag(MachineInstr::FrameSetup) ||
            It->getFlag(MachineInstr::FrameDestroy)) {
          InsertPt = It;
          break;
        }
        bool HasVolOrAtom = false;
        for (const MachineMemOperand *MMO : It->memoperands()) {
          if (MMO && (MMO->isVolatile() || MMO->isAtomic())) {
            HasVolOrAtom = true;
            break;
          }
        }
        if (HasVolOrAtom) {
          InsertPt = It;
          break;
        }
        bool Conflict = (QP != IA64::P0 && It->modifiesRegister(QP, TRI));
        for (MCRegister R : CheckedRegs) {
          if (It->readsRegister(R, TRI) || It->modifiesRegister(R, TRI)) {
            Conflict = true;
            break;
          }
        }
        if (!Conflict) {
          for (MCRegister R : AddrBaseRegs) {
            if (It->modifiesRegister(R, TRI)) {
              Conflict = true;
              break;
            }
          }
        }
        if (Conflict) {
          InsertPt = It;
          break;
        }
        InsertPt = std::next(It);
      }

      if (InsertPt != NextIt) {
        MBB.splice(InsertPt, &MBB, ChkMI->getIterator());
        ++NumChkSSunk;
        MBBChanged = true;
      }
    }

    if (MBBChanged) {
      recomputeLivenessFlags(MBB);
      Changed = true;
    }
  }
  return Changed;
}

/// Identify blocks that execute outside a shrink-wrapped frame (both
/// pre-prologue blocks reachable from entry without crossing PrologueMBB and
/// post-epilogue blocks reachable after FrameDestroy restores), matching
/// IA64AsmPrinter's unwind state tracking.
static void computeShrinkWrapOutsideFrameMBBs(
    const MachineFunction &MF,
    SmallPtrSetImpl<const MachineBasicBlock *> &OutsideFrameMBBs,
    const MachineBasicBlock **OutPrologueMBB = nullptr,
    bool *OutMultiplePrologues = nullptr) {
  if (OutPrologueMBB)
    *OutPrologueMBB = nullptr;
  if (OutMultiplePrologues)
    *OutMultiplePrologues = false;
  if (MF.empty())
    return;

  const MachineInstr *FirstRealMI = nullptr;
  const MachineBasicBlock *PrologueMBB = nullptr;
  SmallVector<const MachineBasicBlock *, 4> RestoreMBBs;
  for (const MachineBasicBlock &MBB : MF) {
    bool HasSetup = false;
    bool HasDestroy = false;
    for (const MachineInstr &MI : MBB) {
      if (!FirstRealMI && MI.getOpcode() != IA64::STOP &&
          !MI.isMetaInstruction() && !MI.isDebugInstr() && !MI.isInlineAsm())
        FirstRealMI = &MI;
      if (MI.getFlag(MachineInstr::FrameSetup))
        HasSetup = true;
      if (MI.getFlag(MachineInstr::FrameDestroy))
        HasDestroy = true;
    }
    if (HasSetup) {
      if (!PrologueMBB)
        PrologueMBB = &MBB;
      else if (PrologueMBB != &MBB && OutMultiplePrologues)
        *OutMultiplePrologues = true;
    }
    if (HasDestroy)
      RestoreMBBs.push_back(&MBB);
  }
  if (OutPrologueMBB)
    *OutPrologueMBB = PrologueMBB;
  if (!PrologueMBB || PrologueMBB == &MF.front() || !FirstRealMI ||
      FirstRealMI->getFlag(MachineInstr::FrameSetup))
    return;

  SmallVector<const MachineBasicBlock *, 16> Worklist;
  Worklist.push_back(&MF.front());
  OutsideFrameMBBs.insert(&MF.front());
  while (!Worklist.empty()) {
    const MachineBasicBlock *Cur = Worklist.pop_back_val();
    for (const MachineBasicBlock *Succ : Cur->successors()) {
      if (Succ == PrologueMBB)
        continue;
      if (OutsideFrameMBBs.insert(Succ).second)
        Worklist.push_back(Succ);
    }
  }
  for (const MachineBasicBlock *RMBB : RestoreMBBs) {
    for (const MachineBasicBlock *Succ : RMBB->successors()) {
      if (Succ != PrologueMBB && OutsideFrameMBBs.insert(Succ).second)
        Worklist.push_back(Succ);
    }
  }
  while (!Worklist.empty()) {
    const MachineBasicBlock *Cur = Worklist.pop_back_val();
    for (const MachineBasicBlock *Succ : Cur->successors()) {
      if (Succ != PrologueMBB && OutsideFrameMBBs.insert(Succ).second)
        Worklist.push_back(Succ);
    }
  }
}

static bool blockHasFlag(const MachineBasicBlock &MBB,
                         MachineInstr::MIFlag Flag) {
  for (const MachineInstr &MI : MBB)
    if (MI.getFlag(Flag))
      return true;
  return false;
}

static void recordRegAccesses(const MachineInstr &MI,
                              SmallSet<MCRegister, 16> &Clobbered,
                              SmallSet<MCRegister, 16> &Read) {
  for (const MachineOperand &MO : MI.operands()) {
    if (!MO.isReg() || !MO.getReg().isPhysical())
      continue;
    MCRegister R = MO.getReg().asMCReg();
    if (MO.isDef())
      Clobbered.insert(R);
    else if (MO.readsReg())
      Read.insert(R);
  }
}

static bool mergeNatPropagatingChecks(MachineFunction &MF,
                                      const IA64InstrInfo &TII,
                                      const TargetRegisterInfo *TRI);

static bool runIA64ControlSpec(MachineFunction &MF) {
  if (!EnableIA64ControlSpec)
    return false;
  const Function &F = MF.getFunction();
  if (F.hasOptNone() || F.hasOptSize() || F.hasFnAttribute(Attribute::Naked))
    return false;
  if (MF.size() < 2)
    return false;

  const IA64Subtarget &STI = MF.getSubtarget<IA64Subtarget>();
  const IA64InstrInfo &TII = *STI.getInstrInfo();
  const TargetRegisterInfo *TRI = STI.getRegisterInfo();
  const MachineRegisterInfo &MRI = MF.getRegInfo();
  if (!MRI.tracksLiveness())
    return false;

  SmallPtrSet<const MachineBasicBlock *, 16> PrePrologueMBBs;
  computeShrinkWrapOutsideFrameMBBs(MF, PrePrologueMBBs);

  SmallPtrSet<const MachineInstr *, 32> HoistedSpecLoads;
  DenseMap<const MachineBasicBlock *, unsigned> TotalHoistedToDst;
  bool Changed = false;

  // 3-pass reverse-layout multi-hop hoisting (BB3 -> BB2 -> BB1 -> BB0) so a
  // load hoisted as `ld.s` into an intermediate block can be hoisted another
  // hop when the earlier block has resource headroom while its `PSEUDO_CHK_S`
  // remains at the original load site.
  for (unsigned Pass = 0; Pass < 3; ++Pass) {
    bool PassChanged = false;

    for (MachineBasicBlock &DstMBB : llvm::reverse(MF)) {
      bool InPrePrologue = PrePrologueMBBs.contains(&DstMBB);
      if (blockHasFlag(DstMBB, MachineInstr::FrameDestroy))
        continue;
      unsigned &DstHoistedTotal = TotalHoistedToDst[&DstMBB];
      if (DstHoistedTotal >= MaxSpecLoadsPerEdge)
        continue;

      bool IsEarlyReturnGuard = false;
      if (DstMBB.succ_size() == 1) {
        IsEarlyReturnGuard = true;
      } else if (DstMBB.succ_size() != 2) {
        continue;
      }

      auto TermBegin = DstMBB.getFirstTerminator();
      if (TermBegin == DstMBB.end())
        continue;

      // Validate terminators: either direct MBB branches (succ_size == 2) or
      // predicated early return (`PSEUDO_RET_COND`, optionally followed by
      // direct `PSEUDO_BR` to the sole fallthrough successor).
      bool ValidTerms = true;
      bool SawCondRet = false;
      SmallSet<MCRegister, 8> TermUses;
      for (auto TI = TermBegin, TE = DstMBB.end(); TI != TE; ++TI) {
        if (TI->isDebugInstr() || TI->isMetaInstruction())
          continue;
        if (TI->getFlag(MachineInstr::FrameSetup) ||
            TI->getFlag(MachineInstr::FrameDestroy)) {
          ValidTerms = false;
          break;
        }
        unsigned TOpc = TI->getOpcode();
        if (IsEarlyReturnGuard) {
          if (TOpc == IA64::PSEUDO_RET_COND) {
            SawCondRet = true;
          } else if (!isDirectMbbBranchOpcode(TOpc)) {
            ValidTerms = false;
            break;
          }
        } else if (!isDirectMbbBranchOpcode(TOpc)) {
          ValidTerms = false;
          break;
        }
        for (const MachineOperand &MO : TI->operands()) {
          if (MO.isReg() && MO.getReg().isPhysical() && MO.readsReg())
            TermUses.insert(MO.getReg().asMCReg());
        }
      }
      if (!ValidTerms || (IsEarlyReturnGuard && !SawCondRet))
        continue;

      auto isEligibleHotSucc = [&](const MachineBasicBlock *S) -> bool {
        if (S->pred_size() != 1 || S->isEHPad() || S->isEHFuncletEntry())
          return false;
        if (blockHasFlag(*S, MachineInstr::FrameSetup))
          return false;
        return true;
      };

      MachineBasicBlock *HotSucc = nullptr;
      MachineBasicBlock *SideExit = nullptr;
      LivePhysRegs SideExitLive(*TRI);
      BranchProbability HotProb = BranchProbability(3, 4);
      bool LowProbEdge = false;

      if (IsEarlyReturnGuard) {
        HotSucc = *DstMBB.succ_begin();
        if (!HotSucc || HotSucc == &DstMBB || !isEligibleHotSucc(HotSucc))
          continue;
        populateEarlyReturnSideExitLive(MF, DstMBB, TermBegin, TRI,
                                        SideExitLive);
      } else {
        auto SuccIt0 = DstMBB.succ_begin();
        auto SuccIt1 = std::next(SuccIt0);
        MachineBasicBlock *S0 = *SuccIt0;
        MachineBasicBlock *S1 = *SuccIt1;
        if (!S0 || !S1 || S0 == S1 || S0 == &DstMBB || S1 == &DstMBB)
          continue;

        bool Elig0 = isEligibleHotSucc(S0);
        bool Elig1 = isEligibleHotSucc(S1);
        if (!Elig0 && !Elig1)
          continue;

        auto getProb = [&](MachineBasicBlock::const_succ_iterator It) {
          return DstMBB.hasSuccessorProbabilities()
                     ? DstMBB.getSuccProbability(It)
                     : BranchProbability(1, 2);
        };
        BranchProbability P0 = getProb(SuccIt0);
        BranchProbability P1 = getProb(SuccIt1);

        HotProb = BranchProbability::getZero();
        if (Elig0 && Elig1) {
          if (P0 > P1 || (P0 == P1 && DstMBB.isLayoutSuccessor(S0))) {
            HotSucc = S0;
            SideExit = S1;
            HotProb = P0;
          } else {
            HotSucc = S1;
            SideExit = S0;
            HotProb = P1;
          }
        } else if (Elig0) {
          HotSucc = S0;
          SideExit = S1;
          HotProb = P0;
        } else {
          HotSucc = S1;
          SideExit = S0;
          HotProb = P1;
        }

        if (HotProb < BranchProbability(3, 8))
          continue;
        LowProbEdge = (HotProb < BranchProbability(1, 2));

        // ORC Dead-in-SideExit liveness set (includes pristine CSRs).
        SideExitLive.addLiveIns(*SideExit);
      }

      // Compute registers live at TermBegin in DstMBB so we verify base
      // registers are genuinely live at the insertion point.
      LivePhysRegs LiveAtTerm(*TRI);
      LiveAtTerm.addLiveOuts(DstMBB);
      for (auto RI = DstMBB.rbegin(), RE = DstMBB.rend(); RI != RE; ++RI) {
        if (&*RI == &*TermBegin) {
          LiveAtTerm.stepBackward(*RI);
          break;
        }
        LiveAtTerm.stepBackward(*RI);
      }

      struct ElidableParentInfo {
        MachineInstr *ChkMI = nullptr;
        MachineInstr *LoadMI = nullptr;
        unsigned OrigOpc = 0;
        MCRegister AddrReg;
        MCRegister QP;
      };

      SmallVector<MachineInstr *, 8> InterveningStores;
      SmallSet<MCRegister, 16> ClobberedInHotSucc;
      SmallSet<MCRegister, 16> ClobberedAfterSpec;
      SmallSet<MCRegister, 16> ReadInHotSucc;
      SmallSet<MCRegister, 8> HoistedSpecRegs;
      SmallSet<MCRegister, 4> PostIncAddrAvail;
      DenseMap<MCRegister, unsigned> HoistedSpecDepth;
      DenseMap<MCRegister, MachineInstr *> HoistableAddrOps;
      DenseMap<MCRegister, MCRegister> AddrOpSpecParent;
      DenseMap<MCRegister, ElidableParentInfo> ElidableParentChks;

      unsigned Scanned = 0;
      unsigned HoistedCount = DstHoistedTotal;
      unsigned EdgeLimit =
          LowProbEdge ? std::min<unsigned>(MaxSpecLoadsPerEdge, 2U)
                      : static_cast<unsigned>(MaxSpecLoadsPerEdge);
      bool ModifiedPair = false;

      for (auto It = HotSucc->begin(), End = HotSucc->end();
           It != End && Scanned < MaxHotSuccScanWindow &&
           HoistedCount < EdgeLimit;) {
        MachineInstr &MI = *It++;
        if (MI.isDebugInstr() || MI.isMetaInstruction())
          continue;
        ++Scanned;

        // Stop scanning at control flow, calls, inline asm, barriers, or
        // ordered memory operations.
        if (MI.isCall() || MI.isBranch() || MI.isReturn() ||
            MI.isTerminator() || MI.isInlineAsm() || MI.isPosition() ||
            MI.hasUnmodeledSideEffects() || MI.hasOrderedMemoryRef() ||
            MI.getDesc().isTrap() ||
            MI.getFlag(MachineInstr::FrameSetup) ||
            MI.getFlag(MachineInstr::FrameDestroy))
          break;

        // Track non-ordered stores for pairwise disjointness checks; bail out
        // on volatile/atomic memory accesses.
        bool HasVolOrAtom = false;
        for (const MachineMemOperand *MMO : MI.memoperands()) {
          if (MMO && (MMO->isVolatile() || MMO->isAtomic())) {
            HasVolOrAtom = true;
            break;
          }
        }
        if (HasVolOrAtom)
          break;

        auto markDefsClobbered = [&](const MachineInstr &Inst) {
          for (const MachineOperand &MO : Inst.operands()) {
            if (MO.isReg() && MO.isDef() && MO.getReg().isPhysical()) {
              MCRegister R = MO.getReg().asMCReg();
              HoistableAddrOps.erase(R);
              AddrOpSpecParent.erase(R);
              PostIncAddrAvail.erase(R);
              if (HoistedSpecRegs.contains(R))
                ClobberedAfterSpec.insert(R);
            }
          }
        };

        if (MI.mayStore()) {
          InterveningStores.push_back(&MI);
          recordRegAccesses(MI, ClobberedInHotSucc, ReadInHotSucc);
          markDefsClobbered(MI);
          continue;
        }

        // Record pure NaT-propagating GR ALU address computations
        // (`adds`/`add`/`shladd`/`zxt*`/`sxt*`/`extr*`/`dep*`) that can be
        // co-hoisted with a following speculative load, including depth-1
        // speculative load outputs (enabling chained `ld.s -> adds -> ld.s`).
        MCRegister AddrOpDst;
        SmallVector<MCRegister, 4> AddrOpSrcs;
        if (isHoistableAddrOp(MI, AddrOpDst, AddrOpSrcs)) {
          bool SrcsAvail = true;
          MCRegister SpecParent;
          unsigned NumSpecSrcs = 0;
          for (MCRegister S : AddrOpSrcs) {
            if (HoistedSpecDepth.lookup(S) == 1 &&
                !ClobberedAfterSpec.contains(S) && HotSucc->isLiveIn(S) &&
                LiveAtTerm.contains(S)) {
              SpecParent = S;
              ++NumSpecSrcs;
            } else if (ClobberedInHotSucc.contains(S) ||
                       HoistedSpecRegs.contains(S) || !HotSucc->isLiveIn(S) ||
                       !LiveAtTerm.contains(S)) {
              SrcsAvail = false;
              break;
            }
          }
          MidAddrOpDesc TmpDesc;
          if (NumSpecSrcs > 1 ||
              (NumSpecSrcs == 1 && !extractMidAddrOpDesc(MI, TmpDesc)))
            SrcsAvail = false;

          bool DstSafe = isWritableSpecDstReg(AddrOpDst, /*IsFP=*/false, MRI,
                                              InPrePrologue) &&
                         !SideExitLive.contains(AddrOpDst) &&
                         !TermUses.contains(AddrOpDst) &&
                         !HotSucc->isLiveIn(AddrOpDst) &&
                         !ClobberedInHotSucc.contains(AddrOpDst) &&
                         !ReadInHotSucc.contains(AddrOpDst) &&
                         !HoistedSpecRegs.contains(AddrOpDst);
          if (SrcsAvail && DstSafe) {
            HoistableAddrOps[AddrOpDst] = &MI;
            if (SpecParent.isValid())
              AddrOpSpecParent[AddrOpDst] = SpecParent;
            else
              AddrOpSpecParent.erase(AddrOpDst);
          } else {
            HoistableAddrOps.erase(AddrOpDst);
            AddrOpSpecParent.erase(AddrOpDst);
          }
          recordRegAccesses(MI, ClobberedInHotSucc, ReadInHotSucc);
          PostIncAddrAvail.erase(AddrOpDst);
          if (HoistedSpecRegs.contains(AddrOpDst))
            ClobberedAfterSpec.insert(AddrOpDst);
          continue;
        }

        unsigned OrigOpc = MI.getOpcode();
        unsigned SpecOpc = IA64InstrInfo::getSpeculativeLoadOpcode(OrigOpc);
        bool IsPostInc = TII.isPostIncrement(MI);
        bool IsAlreadySpec = false;
        if (SpecOpc == 0) {
          if (!IsPostInc &&
              IA64InstrInfo::getNonSpeculativeLoadOpcode(OrigOpc) != 0 &&
              HoistedSpecLoads.contains(&MI)) {
            IsAlreadySpec = true;
            SpecOpc = OrigOpc;
          }
        }

        auto skipAndRecord = [&]() {
          recordRegAccesses(MI, ClobberedInHotSucc, ReadInHotSucc);
          markDefsClobbered(MI);
        };

        if (SpecOpc == 0) {
          skipAndRecord();
          continue;
        }

        // Extract (DstReg, AddrReg, PostIncImm, QP) for regular vs post-inc.
        MCRegister DstReg, AddrReg, QP;
        int64_t PostIncImm = 0;
        if (IsPostInc) {
          if (MI.getNumOperands() < 5 || !MI.getOperand(0).isReg() ||
              !MI.getOperand(0).isDef() || !MI.getOperand(1).isReg() ||
              !MI.getOperand(1).isDef() || !MI.getOperand(2).isReg() ||
              !MI.getOperand(3).isImm() || !MI.getOperand(4).isReg() ||
              MI.getOperand(2).isUndef()) {
            skipAndRecord();
            continue;
          }
          Register D = MI.getOperand(0).getReg();
          Register AW = MI.getOperand(1).getReg();
          Register A = MI.getOperand(2).getReg();
          Register Q = MI.getOperand(4).getReg();
          PostIncImm = MI.getOperand(3).getImm();
          if (!D.isPhysical() || !AW.isPhysical() || !A.isPhysical() ||
              !Q.isPhysical() || AW != A || PostIncImm == 0 ||
              !isInt<9>(PostIncImm)) {
            skipAndRecord();
            continue;
          }
          DstReg = D.asMCReg();
          AddrReg = A.asMCReg();
          QP = Q.asMCReg();
        } else {
          if (MI.getNumOperands() < 3 || !MI.getOperand(0).isReg() ||
              !MI.getOperand(0).isDef() || !MI.getOperand(1).isReg() ||
              !MI.getOperand(2).isReg() || MI.getOperand(1).isUndef()) {
            skipAndRecord();
            continue;
          }
          Register D = MI.getOperand(0).getReg();
          Register A = MI.getOperand(1).getReg();
          Register Q = MI.getOperand(2).getReg();
          if (!D.isPhysical() || !A.isPhysical() || !Q.isPhysical()) {
            skipAndRecord();
            continue;
          }
          DstReg = D.asMCReg();
          AddrReg = A.asMCReg();
          QP = Q.asMCReg();
        }

        bool IsFP = IA64::FRRegClass.contains(DstReg);

        auto recordAndSkip = [&]() {
          recordRegAccesses(MI, ClobberedInHotSucc, ReadInHotSucc);
          HoistableAddrOps.erase(DstReg);
          AddrOpSpecParent.erase(DstReg);
          PostIncAddrAvail.erase(DstReg);
          if (HoistedSpecRegs.contains(DstReg))
            ClobberedAfterSpec.insert(DstReg);
          if (IsPostInc) {
            HoistableAddrOps.erase(AddrReg);
            AddrOpSpecParent.erase(AddrReg);
            PostIncAddrAvail.erase(AddrReg);
            if (HoistedSpecRegs.contains(AddrReg))
              ClobberedAfterSpec.insert(AddrReg);
          }
        };

        // Skip guaranteed non-faulting loads (stack/GOT/CP); SuperblockHoist
        // already handles non-speculative hoisting for those.
        if (!IsAlreadySpec && isGuaranteedSafeLoad(MI, TII, AddrReg)) {
          recordAndSkip();
          continue;
        }

        // Second-hop hoisting of an already-speculative load OR low-probability
        // edge hoisting ([3/8, 1/2)) requires zero extra resource cycles in
        // DstMBB (filling open issue slots such as `cmp+br` NOPs).
        if (IsAlreadySpec || LowProbEdge) {
          unsigned BaseCyc = TII.estimateBlockResourceCycles(DstMBB);
          unsigned NewCyc = TII.estimateBlockResourceCycles(DstMBB, {&MI});
          if (NewCyc > BaseCyc) {
            recordAndSkip();
            continue;
          }
        } else {
          // First-hop profitability check (HotProb >= 1/2): require either free
          // M-port headroom in DstMBB, or HotProb >= 5/8 (including early-ret
          // guards) with a near consumer within 5 non-debug ops so hoisting
          // hides real load-use latency rather than adding an extra cycle to an
          // M-saturated predecessor.
          unsigned BaseCyc = TII.estimateBlockResourceCycles(DstMBB);
          unsigned NewCyc = TII.estimateBlockResourceCycles(DstMBB, {&MI});
          if (NewCyc > BaseCyc) {
            bool Profitable = false;
            if (IsEarlyReturnGuard || HotProb >= BranchProbability(5, 8)) {
              unsigned Dist = 0;
              for (auto UIt = std::next(MI.getIterator()),
                        UEnd = HotSucc->instr_end();
                   UIt != UEnd && Dist < 5; ++UIt) {
                if (UIt->isDebugInstr() || UIt->isMetaInstruction())
                  continue;
                ++Dist;
                if (UIt->readsRegister(DstReg, TRI)) {
                  Profitable = true;
                  break;
                }
                if (!TII.isPredicated(*UIt) &&
                    UIt->modifiesRegister(DstReg, TRI))
                  break;
              }
            }
            if (!Profitable) {
              recordAndSkip();
              continue;
            }
          }
        }

        // Check qualifying predicate availability in DstMBB.
        if (QP != IA64::P0) {
          if (ClobberedInHotSucc.contains(QP) || !HotSucc->isLiveIn(QP) ||
              !LiveAtTerm.contains(QP)) {
            recordAndSkip();
            continue;
          }
        }

        // Post-inc `ld*.s` safety: AddrReg is updated even on a deferred NaT
        // fault, so AddrReg must be writable, dead in SideExit, unused by
        // DstMBB terminators, and either live-in & untouched OR produced by a
        // non-speculative HoistableAddrOp in HotSucc.
        bool PostIncUsesPairedAddr = false;
        if (IsPostInc) {
          if (DstReg == AddrReg ||
              !isWritableSpecDstReg(AddrReg, /*IsFP=*/false, MRI,
                                    InPrePrologue) ||
              SideExitLive.contains(AddrReg) || TermUses.contains(AddrReg) ||
              ReadInHotSucc.contains(AddrReg) ||
              HoistedSpecRegs.contains(AddrReg)) {
            recordAndSkip();
            continue;
          }
          if (HoistableAddrOps.contains(AddrReg) &&
              !AddrOpSpecParent.contains(AddrReg)) {
            PostIncUsesPairedAddr = true;
          } else if (ClobberedInHotSucc.contains(AddrReg) ||
                     !HotSucc->isLiveIn(AddrReg) ||
                     !LiveAtTerm.contains(AddrReg)) {
            recordAndSkip();
            continue;
          }
        }

        // If DstReg == AddrReg (non-post-inc, common when RA reuses a scratch
        // register for `adds r14 = off, base; ld r14 = [r14]`), try zero-cost
        // renaming of that `adds` destination to a free scratch GR so AddrReg
        // survives unmodified for recovery.
        MachineInstr *DstAddrDefToRename = nullptr;
        MachineInstr *HotAddrDefToRename = nullptr;
        MCRegister RenamedAddrReg;
        if (!IsPostInc && DstReg == AddrReg && !IsFP && QP == IA64::P0 &&
            isWritableSpecDstReg(DstReg, /*IsFP=*/false, MRI, InPrePrologue) &&
            !SideExitLive.contains(DstReg) && !TermUses.contains(DstReg) &&
            !HoistedSpecRegs.contains(DstReg)) {
          MachineInstr *FoundDstDef = nullptr;
          MachineInstr *FoundHotDef = nullptr;
          if (auto AIt = HoistableAddrOps.find(AddrReg);
              AIt != HoistableAddrOps.end() &&
              !AddrOpSpecParent.contains(AddrReg)) {
            MachineInstr *CandAdds = AIt->second;
            MCRegister CandDst, CandBase;
            if (isHoistableAddrAdds(*CandAdds, CandDst, CandBase) &&
                CandDst == AddrReg && CandBase != DstReg &&
                !HoistedSpecRegs.contains(CandBase) &&
                HotSucc->isLiveIn(CandBase) && LiveAtTerm.contains(CandBase)) {
              bool Clean = true;
              for (auto B = std::next(CandAdds->getIterator());
                   B != MI.getIterator(); ++B) {
                if (B->readsRegister(AddrReg, TRI) ||
                    B->modifiesRegister(AddrReg, TRI) ||
                    B->modifiesRegister(CandBase, TRI)) {
                  Clean = false;
                  break;
                }
              }
              if (Clean)
                FoundHotDef = CandAdds;
            }
          } else if (!ClobberedInHotSucc.contains(DstReg) &&
                     !ReadInHotSucc.contains(DstReg) &&
                     HotSucc->isLiveIn(DstReg) && LiveAtTerm.contains(DstReg)) {
            for (auto RI = TermBegin; RI != DstMBB.begin();) {
              --RI;
              if (RI->isDebugInstr() || RI->isMetaInstruction())
                continue;
              if (RI->isCall() || RI->isInlineAsm() ||
                  RI->getOpcode() == IA64::PSEUDO_GP_RESTORE)
                break;
              if (RI->readsRegister(AddrReg, TRI))
                break;
              if (RI->modifiesRegister(AddrReg, TRI)) {
                MCRegister AD, AB;
                if (isHoistableAddrAdds(*RI, AD, AB) && AD == AddrReg)
                  FoundDstDef = &*RI;
                break;
              }
            }
          }
          if (FoundDstDef || FoundHotDef) {
            for (unsigned R = IA64::R14; R <= IA64::R31; ++R) {
              MCRegister Cand(R);
              if (Cand == AddrReg || MRI.isReserved(Cand) ||
                  LiveAtTerm.contains(Cand) || SideExitLive.contains(Cand) ||
                  TermUses.contains(Cand) || HotSucc->isLiveIn(Cand) ||
                  ClobberedInHotSucc.contains(Cand) ||
                  ReadInHotSucc.contains(Cand) ||
                  HoistedSpecRegs.contains(Cand))
                continue;
              bool UsedInDstTail = false;
              if (FoundDstDef) {
                for (auto DI = FoundDstDef->getIterator();
                     DI != TermBegin.getInstrIterator(); ++DI) {
                  if (DI->readsRegister(Cand, TRI) ||
                      DI->modifiesRegister(Cand, TRI)) {
                    UsedInDstTail = true;
                    break;
                  }
                }
              }
              if (!UsedInDstTail) {
                DstAddrDefToRename = FoundDstDef;
                HotAddrDefToRename = FoundHotDef;
                RenamedAddrReg = Cand;
                break;
              }
            }
          }
        }

        bool RenamedSelfAddr = (DstAddrDefToRename != nullptr) ||
                               (HotAddrDefToRename != nullptr);

        // ORC Anti-Overwrite & Dead-in-SideExit Invariants.
        bool DstConflict =
            (DstReg == AddrReg && !RenamedSelfAddr) ||
            !isWritableSpecDstReg(DstReg, IsFP, MRI, InPrePrologue) ||
            SideExitLive.contains(DstReg) || TermUses.contains(DstReg) ||
            (!DstAddrDefToRename && HotSucc->isLiveIn(DstReg)) ||
            (!HotAddrDefToRename && ClobberedInHotSucc.contains(DstReg)) ||
            ReadInHotSucc.contains(DstReg) || HoistedSpecRegs.contains(DstReg);

        // General volatile scratch-register renaming for DstReg when a single-BB
        // local live range of DstReg conflicts with SideExit, TermUses, or
        // earlier HotSucc accesses (unlocks early-return r8 and r14/r15 loads).
        MCRegister RenamedDstReg;
        SmallVector<MachineInstr *, 8> DstUsesToRename;
        if (DstConflict && !IsPostInc && !IsAlreadySpec && !IsFP &&
            QP == IA64::P0 && !RenamedSelfAddr &&
            MI.getNumOperands() == MI.getDesc().getNumOperands()) {
          bool CanRename = true;
          bool EndedLocally = false;
          auto LiveRangeEnd = HotSucc->end();
          for (auto UIt = std::next(MI.getIterator()), UEnd = HotSucc->instr_end();
               UIt != UEnd; ++UIt) {
            MachineInstr &U = *UIt;
            if (U.isDebugInstr())
              continue;
            if (U.isMetaInstruction()) {
              for (const MachineOperand &MO : U.operands()) {
                if (MO.isReg() && MO.getReg().isPhysical() &&
                    TRI->regsOverlap(MO.getReg().asMCReg(), DstReg)) {
                  CanRename = false;
                  break;
                }
              }
              if (!CanRename)
                break;
              continue;
            }
            if (U.isInlineAsm() || U.isPosition() ||
                isPseudoChkS(U.getOpcode())) {
              if (U.readsRegister(DstReg, TRI) ||
                  U.modifiesRegister(DstReg, TRI)) {
                CanRename = false;
                break;
              }
              continue;
            }

            bool HasExplicitUse = false;
            bool HasExplicitDef = false;
            bool HasRegMaskClobber = false;
            for (const MachineOperand &MO : U.operands()) {
              if (MO.isRegMask()) {
                if (MO.clobbersPhysReg(DstReg))
                  HasRegMaskClobber = true;
                continue;
              }
              if (!MO.isReg() || !MO.getReg().isPhysical())
                continue;
              MCRegister R = MO.getReg().asMCReg();
              if (!TRI->regsOverlap(R, DstReg))
                continue;
              if (MO.isUse()) {
                if (MO.isImplicit() || MO.isTied() || R != DstReg) {
                  CanRename = false;
                  break;
                }
                HasExplicitUse = true;
              } else if (MO.isDef()) {
                if (MO.isImplicit() || MO.isTied() || R != DstReg) {
                  CanRename = false;
                  break;
                }
                HasExplicitDef = true;
              }
            }
            if (!CanRename)
              break;

            if (HasExplicitDef) {
              if (TII.isPredicated(U)) {
                CanRename = false;
                break;
              }
              if (HasExplicitUse)
                DstUsesToRename.push_back(&U);
              EndedLocally = true;
              LiveRangeEnd = std::next(UIt);
              break;
            }
            if (HasRegMaskClobber) {
              if (HasExplicitUse) {
                CanRename = false;
                break;
              }
              EndedLocally = true;
              LiveRangeEnd = UIt;
              break;
            }
            if (HasExplicitUse)
              DstUsesToRename.push_back(&U);
          }

          if (CanRename && !DstUsesToRename.empty()) {
            if (!EndedLocally) {
              LivePhysRegs HotLiveOut(*TRI);
              HotLiveOut.addLiveOuts(*HotSucc);
              if (HotLiveOut.contains(DstReg))
                CanRename = false;
              else
                LiveRangeEnd = std::next(DstUsesToRename.back()->getIterator());
            }
          } else {
            CanRename = false;
          }

          if (CanRename) {
            for (unsigned R = IA64::R14; R <= IA64::R31; ++R) {
              MCRegister Cand(R);
              if (Cand == DstReg || Cand == AddrReg ||
                  !isWritableSpecDstReg(Cand, /*IsFP=*/false, MRI,
                                        InPrePrologue) ||
                  LiveAtTerm.contains(Cand) || SideExitLive.contains(Cand) ||
                  TermUses.contains(Cand) || HotSucc->isLiveIn(Cand) ||
                  ClobberedInHotSucc.contains(Cand) ||
                  ReadInHotSucc.contains(Cand) ||
                  HoistedSpecRegs.contains(Cand))
                continue;
              bool BusyInRange = false;
              for (auto CIt = MI.getIterator(); CIt != LiveRangeEnd; ++CIt) {
                if (CIt->isDebugInstr())
                  continue;
                if (CIt->readsRegister(Cand, TRI) ||
                    CIt->modifiesRegister(Cand, TRI) ||
                    clobbersViaRegMask(*CIt, Cand)) {
                  BusyInRange = true;
                  break;
                }
              }
              if (!BusyInRange) {
                RenamedDstReg = Cand;
                break;
              }
            }
          }
        }

        if (DstConflict && !RenamedDstReg.isValid()) {
          recordAndSkip();
          continue;
        }

        MCRegister EffDstReg = RenamedDstReg.isValid() ? RenamedDstReg : DstReg;
        MCRegister EffAddrReg = RenamedSelfAddr ? RenamedAddrReg : AddrReg;

        // Verify EffAddrReg is either:
        //  (1) produced by a co-hoistable ALU op in HotSucc (whose sources are
        //      either non-spec live-ins or a depth-1 hoisted `ld*.s`),
        //  (2) already available in DstMBB (live-in to HotSucc & untouched, or
        //      produced by a prior hoisted post-inc `ld*.s` for non-post-inc),
        //  (3) produced directly by a depth-1 hoisted non-post-inc `ld*.s` in
        //      DstMBB (2-deep chained `ld.s -> ld.s`).
        MachineInstr *PairedAddrOp = nullptr;
        SmallVector<MCRegister, 4> PairedAddrSrcs;
        MCRegister ChainedParentReg;
        MidAddrOpDesc ChainedMidDesc;
        bool IsChainedDepth2 = false;

        if (!IsPostInc || PostIncUsesPairedAddr) {
          MachineInstr *CandOp = nullptr;
          MCRegister LookupKey = HotAddrDefToRename ? AddrReg : EffAddrReg;
          if (auto AIt = HoistableAddrOps.find(LookupKey);
              AIt != HoistableAddrOps.end())
            CandOp = AIt->second;

          if (CandOp) {
            MCRegister CandDst;
            SmallVector<MCRegister, 4> CandSrcs;
            if (isHoistableAddrOp(*CandOp, CandDst, CandSrcs) &&
                CandDst == LookupKey) {
              MCRegister FoundSpecParent;
              unsigned NumSpecSrcs = 0;
              bool SrcsClean = true;
              for (MCRegister S : CandSrcs) {
                if (S == EffDstReg) {
                  SrcsClean = false;
                  break;
                }
                if (!IsPostInc && !IsAlreadySpec &&
                    HoistedSpecDepth.lookup(S) == 1 &&
                    !ClobberedAfterSpec.contains(S) && HotSucc->isLiveIn(S) &&
                    LiveAtTerm.contains(S)) {
                  FoundSpecParent = S;
                  ++NumSpecSrcs;
                } else if (ClobberedInHotSucc.contains(S) ||
                           HoistedSpecRegs.contains(S) ||
                           !HotSucc->isLiveIn(S) || !LiveAtTerm.contains(S)) {
                  SrcsClean = false;
                  break;
                }
              }
              if (NumSpecSrcs > 1)
                SrcsClean = false;
              if (NumSpecSrcs == 1 &&
                  !extractMidAddrOpDesc(*CandOp, ChainedMidDesc))
                SrcsClean = false;

              if (SrcsClean) {
                bool AddrClean = true;
                for (auto Between = std::next(CandOp->getIterator());
                     Between != MI.getIterator(); ++Between) {
                  if (Between->isDebugInstr() || Between->isMetaInstruction())
                    continue;
                  if (Between->modifiesRegister(LookupKey, TRI) ||
                      (NumSpecSrcs > 0 &&
                       Between->readsRegister(LookupKey, TRI))) {
                    AddrClean = false;
                    break;
                  }
                  for (MCRegister S : CandSrcs) {
                    if (Between->modifiesRegister(S, TRI)) {
                      AddrClean = false;
                      break;
                    }
                  }
                  if (!AddrClean)
                    break;
                }
                if (AddrClean) {
                  PairedAddrOp = CandOp;
                  PairedAddrSrcs = std::move(CandSrcs);
                  if (FoundSpecParent.isValid()) {
                    IsChainedDepth2 = true;
                    ChainedParentReg = FoundSpecParent;
                  }
                }
              }
            }
          }
        }

        if (PostIncUsesPairedAddr && !PairedAddrOp) {
          recordAndSkip();
          continue;
        }

        if (!PairedAddrOp && !IsPostInc) {
          if (!IsAlreadySpec && HoistedSpecDepth.lookup(EffAddrReg) == 1 &&
              !ClobberedAfterSpec.contains(EffAddrReg) &&
              HotSucc->isLiveIn(EffAddrReg) &&
              LiveAtTerm.contains(EffAddrReg)) {
            IsChainedDepth2 = true;
            ChainedParentReg = EffAddrReg;
          } else if (PostIncAddrAvail.contains(EffAddrReg) &&
                     HotSucc->isLiveIn(EffAddrReg) &&
                     LiveAtTerm.contains(EffAddrReg)) {
            // Post-incremented address produced by an earlier hoisted post-inc
            // `ld*.s` in this scan is already available in DstMBB.
          } else if (!DstAddrDefToRename &&
                     (ClobberedInHotSucc.contains(EffAddrReg) ||
                      HoistedSpecRegs.contains(EffAddrReg) ||
                      !HotSucc->isLiveIn(EffAddrReg) ||
                      !LiveAtTerm.contains(EffAddrReg))) {
            recordAndSkip();
            continue;
          }
        }

        // Check memory aliasing against all intervening stores in HotSucc.
        bool AliasesStore = false;
        for (const MachineInstr *StoreMI : InterveningStores) {
          if (!TII.areMemAccessesTriviallyDisjoint(*StoreMI, MI)) {
            AliasesStore = true;
            break;
          }
        }
        if (AliasesStore) {
          recordAndSkip();
          continue;
        }

        // Commit any deferred self-address or scratch-DstReg renames now that
        // every legality and aliasing invariant has passed.
        if (DstAddrDefToRename) {
          DstAddrDefToRename->getOperand(0).setReg(RenamedAddrReg);
          DstAddrDefToRename->getOperand(0).setIsDead(false);
          MI.getOperand(1).setReg(RenamedAddrReg);
          AddrReg = RenamedAddrReg;
          LiveAtTerm.addReg(RenamedAddrReg);
          HotSucc->addLiveIn(RenamedAddrReg);
        } else if (HotAddrDefToRename) {
          HotAddrDefToRename->getOperand(0).setReg(RenamedAddrReg);
          HotAddrDefToRename->getOperand(0).setIsDead(false);
          MI.getOperand(1).setReg(RenamedAddrReg);
          HoistableAddrOps.erase(AddrReg);
          AddrOpSpecParent.erase(AddrReg);
          HoistableAddrOps[RenamedAddrReg] = HotAddrDefToRename;
          AddrReg = RenamedAddrReg;
        }

        if (RenamedDstReg.isValid()) {
          MCRegister OrigDst = DstReg;
          MI.getOperand(0).setReg(RenamedDstReg);
          MI.getOperand(0).setIsDead(false);
          for (MachineInstr *UseMI : DstUsesToRename) {
            for (MachineOperand &MO : UseMI->operands()) {
              if (MO.isReg() && MO.isUse() && !MO.isImplicit() &&
                  MO.getReg() == OrigDst) {
                MO.setReg(RenamedDstReg);
                MO.setIsKill(false);
              }
            }
          }
          DstReg = RenamedDstReg;
          ++NumSpecDstRenamed;
        }

        // Check whether a depth-2 chained load can elide its parent's depth-1
        // PSEUDO_CHK_S via NaT propagation (emitting a single shared chained
        // recovery block that reloads parent -> [mid_op] -> child).
        bool ElideParentChk = false;
        ElidableParentInfo ParentInfo;
        if (IsChainedDepth2 && !IsAlreadySpec && ChainedParentReg.isValid()) {
          auto PIt = ElidableParentChks.find(ChainedParentReg);
          if (PIt != ElidableParentChks.end() && PIt->second.QP == QP &&
              PIt->second.AddrReg != DstReg &&
              PIt->second.AddrReg != AddrReg) {
            bool CleanBetween = true;
            for (auto B = std::next(PIt->second.ChkMI->getIterator());
                 B != MI.getIterator(); ++B) {
              if (B->isDebugInstr() || B->isMetaInstruction() ||
                  &*B == PairedAddrOp)
                continue;
              if (B->readsRegister(ChainedParentReg, TRI) ||
                  B->modifiesRegister(ChainedParentReg, TRI) ||
                  B->modifiesRegister(PIt->second.AddrReg, TRI) ||
                  (PIt->second.QP != IA64::P0 &&
                   B->modifiesRegister(PIt->second.QP, TRI))) {
                CleanBetween = false;
                break;
              }
              if (B->mayStore() &&
                  !TII.areMemAccessesTriviallyDisjoint(*B,
                                                       *PIt->second.LoadMI)) {
                CleanBetween = false;
                break;
              }
              if (PairedAddrOp) {
                for (MCRegister S : PairedAddrSrcs) {
                  if (S != ChainedParentReg && B->modifiesRegister(S, TRI)) {
                    CleanBetween = false;
                    break;
                  }
                }
                if (!CleanBetween)
                  break;
              }
            }
            if (CleanBetween) {
              ElideParentChk = true;
              ParentInfo = PIt->second;
            }
          }
        }

        // All safety invariants satisfied: hoist paired address op (if any) +
        // convert load to `.s` and splice into DstMBB before TermBegin; leave a
        // non-terminator PSEUDO_CHK_S_* at the original load position (unless
        // IsAlreadySpec, whose check already lives in a later block).
        if (PairedAddrOp) {
          for (MachineOperand &MO : PairedAddrOp->operands()) {
            if (!MO.isReg())
              continue;
            if (MO.isDef())
              MO.setIsDead(false);
            else
              MO.setIsKill(false);
          }
          DstMBB.splice(TermBegin, HotSucc, PairedAddrOp->getIterator());
          if (!HotSucc->isLiveIn(AddrReg) && !MRI.isReserved(AddrReg))
            HotSucc->addLiveIn(AddrReg);
          LiveAtTerm.addReg(AddrReg);
          HoistableAddrOps.erase(AddrReg);
          AddrOpSpecParent.erase(AddrReg);
          ++NumSpecAddrAddsHoisted;
        }

        MachineInstr *NewChkMI = nullptr;
        if (!IsAlreadySpec) {
          bool NeedsChain2Pseudo =
              ElideParentChk || (IsChainedDepth2 && PairedAddrOp != nullptr);
          if (NeedsChain2Pseudo) {
            unsigned ChkOpc = IsFP ? IA64::PSEUDO_CHK_S_CHAIN2_FP
                                   : IA64::PSEUDO_CHK_S_CHAIN2_INT;
            MCRegister PDst =
                ElideParentChk ? ChainedParentReg : MCRegister(IA64::R0);
            MCRegister PAddr =
                ElideParentChk ? ParentInfo.AddrReg : MCRegister(IA64::R0);
            unsigned POrigOpc = ElideParentChk ? ParentInfo.OrigOpc : 0U;
            unsigned MidOpc = PairedAddrOp ? ChainedMidDesc.Opc : 0U;
            MCRegister MidSrc1 =
                PairedAddrOp ? ChainedMidDesc.Src1 : MCRegister(IA64::R0);
            MCRegister MidSrc2 =
                PairedAddrOp ? ChainedMidDesc.Src2 : MCRegister(IA64::R0);
            int64_t MidImm1 = PairedAddrOp ? ChainedMidDesc.Imm1 : 0;
            int64_t MidImm2 = PairedAddrOp ? ChainedMidDesc.Imm2 : 0;

            auto ChkMI =
                BuildMI(*HotSucc, MI, MI.getDebugLoc(), TII.get(ChkOpc))
                    .addReg(DstReg)
                    .addReg(AddrReg)
                    .addImm(OrigOpc)
                    .addImm(PostIncImm)
                    .addReg(PDst)
                    .addReg(PAddr)
                    .addImm(POrigOpc)
                    .addImm(MidOpc)
                    .addReg(MidSrc1)
                    .addReg(MidSrc2)
                    .addImm(MidImm1)
                    .addImm(MidImm2)
                    .addReg(QP);
            ChkMI.cloneMemRefs(MI);
            if (ElideParentChk) {
              for (MachineMemOperand *PMMO : ParentInfo.ChkMI->memoperands())
                ChkMI.addMemOperand(PMMO);
              ParentInfo.ChkMI->eraseFromParent();
              ElidableParentChks.erase(ChainedParentReg);
              ++NumSpecSharedChkSElided;
            }
            NewChkMI = ChkMI.getInstr();
          } else {
            unsigned ChkOpc =
                IsFP ? IA64::PSEUDO_CHK_S_FP : IA64::PSEUDO_CHK_S_INT;
            auto ChkMI =
                BuildMI(*HotSucc, MI, MI.getDebugLoc(), TII.get(ChkOpc))
                    .addReg(DstReg)
                    .addReg(AddrReg)
                    .addImm(OrigOpc)
                    .addImm(PostIncImm)
                    .addReg(QP);
            ChkMI.cloneMemRefs(MI);
            NewChkMI = ChkMI.getInstr();
          }
          MI.setDesc(TII.get(SpecOpc));
        }

        for (MachineOperand &MO : MI.operands()) {
          if (!MO.isReg())
            continue;
          if (MO.isDef())
            MO.setIsDead(false);
          else
            MO.setIsKill(false);
        }
        DstMBB.splice(TermBegin, HotSucc, MI.getIterator());
        HoistedSpecLoads.insert(&MI);

        if (!HotSucc->isLiveIn(DstReg) && !MRI.isReserved(DstReg))
          HotSucc->addLiveIn(DstReg);
        if (!HotSucc->isLiveIn(AddrReg) && !MRI.isReserved(AddrReg))
          HotSucc->addLiveIn(AddrReg);
        LiveAtTerm.addReg(DstReg);
        if (IsPostInc) {
          LiveAtTerm.addReg(AddrReg);
          PostIncAddrAvail.insert(AddrReg);
        }

        HoistedSpecRegs.insert(DstReg);
        if (!IsPostInc && !IsFP && !IsAlreadySpec) {
          HoistedSpecDepth[DstReg] = IsChainedDepth2 ? 2U : 1U;
          if (!IsChainedDepth2 && NewChkMI) {
            ElidableParentChks[DstReg] = {NewChkMI, &MI, OrigOpc, AddrReg, QP};
          }
        }
        if (DstAddrDefToRename)
          HoistedSpecRegs.insert(RenamedAddrReg);
        ClobberedInHotSucc.insert(DstReg);
        if (IsPostInc)
          ClobberedInHotSucc.insert(AddrReg);
        ReadInHotSucc.insert(AddrReg);
        for (MCRegister S : PairedAddrSrcs)
          ReadInHotSucc.insert(S);

        ++HoistedCount;
        if (!IsAlreadySpec)
          ++NumSpecLoadsHoisted;
        if (IsPostInc)
          ++NumSpecPostIncHoisted;
        if (IsChainedDepth2)
          ++NumSpecChainedHoisted;
        ModifiedPair = true;
        PassChanged = true;
        Changed = true;

        LLVM_DEBUG(dbgs() << "IA64ControlSpec: hoisted speculative load to bb."
                          << DstMBB.getNumber() << " from bb."
                          << HotSucc->getNumber() << "\n");
      }

      if (ModifiedPair) {
        DstHoistedTotal = HoistedCount;
        HotSucc->sortUniqueLiveIns();
        recomputeLivenessFlags(DstMBB);
        recomputeLivenessFlags(*HotSucc);
      }
    }

    if (!PassChanged)
      break;
  }

  if (Changed) {
    mergeNatPropagatingChecks(MF, TII, TRI);
    sinkPseudoChkS(MF, TRI);
  }

  return Changed;
}

//===----------------------------------------------------------------------===//
// PostMachineScheduler DAG Mutation: 0-Cycle `chk.s` Consumer Co-Scheduling
//===----------------------------------------------------------------------===//

struct NatCombineOpDesc {
  uint16_t Opc = 0;
  bool IsFP = false;
  MCRegister Dst;
  MCRegister Srcs[3] = {};
  uint8_t NumSrcs = 0;
  int64_t Imms[3] = {0, 0, 0};
  uint8_t NumImms = 0;
};

static bool isHardwiredSpecConstReg(MCRegister R) {
  return R == IA64::R0 || R == IA64::F0 || R == IA64::F1 || R == IA64::P0;
}

static uint8_t encodeGroupOpReg(
    MCRegister R, const DenseMap<MCRegister, uint8_t> &RegToOpIdx) {
  if (R == IA64::R0)
    return IA64MachineFunctionInfo::ChkSOpR0;
  if (R == IA64::F0)
    return IA64MachineFunctionInfo::ChkSOpF0;
  if (R == IA64::F1)
    return IA64MachineFunctionInfo::ChkSOpF1;
  auto It = RegToOpIdx.find(R);
  assert(It != RegToOpIdx.end() && "Missing operand index for ChkSGroup reg");
  return It->second;
}

static MCRegister decodeGroupOpReg(const MachineInstr &ChkPseudo,
                                   uint8_t OpIdx) {
  if (OpIdx == IA64MachineFunctionInfo::ChkSOpR0)
    return IA64::R0;
  if (OpIdx == IA64MachineFunctionInfo::ChkSOpF0)
    return IA64::F0;
  if (OpIdx == IA64MachineFunctionInfo::ChkSOpF1)
    return IA64::F1;
  assert(OpIdx < ChkPseudo.getNumOperands() &&
         ChkPseudo.getOperand(OpIdx).isReg() &&
         "Invalid ChkSGroup operand index");
  return ChkPseudo.getOperand(OpIdx).getReg().asMCReg();
}

/// Match an unpredicated pure NaT-propagating integer or FP combine instruction
/// per Intel Itanium SDM Vol. 1 §5.5 & Vol. 3.
static bool extractNatCombineOp(const MachineInstr &MI,
                                const IA64InstrInfo &TII, bool AllowFP,
                                NatCombineOpDesc &Out) {
  Out = NatCombineOpDesc{};
  if (MI.getFlag(MachineInstr::FrameSetup) ||
      MI.getFlag(MachineInstr::FrameDestroy) || TII.isPredicated(MI))
    return false;
  if (MI.getNumOperands() < 3 || !MI.getOperand(0).isReg() ||
      !MI.getOperand(0).isDef() || !MI.getOperand(0).getReg().isPhysical())
    return false;
  int PIdx = MI.findFirstPredOperandIdx();
  if (PIdx < 0 || !MI.getOperand(PIdx).isReg() ||
      MI.getOperand(PIdx).getReg() != IA64::P0)
    return false;

  MCRegister Dst = MI.getOperand(0).getReg().asMCReg();
  if (isHardwiredSpecConstReg(Dst))
    return false;

  auto getPhysSrc = [&](unsigned Idx, MCRegister &RegOut) -> bool {
    if (Idx >= MI.getNumOperands())
      return false;
    const MachineOperand &MO = MI.getOperand(Idx);
    if (!MO.isReg() || MO.isUndef() || !MO.getReg().isPhysical())
      return false;
    RegOut = MO.getReg().asMCReg();
    return true;
  };

  unsigned Opc = MI.getOpcode();
  Out.Opc = static_cast<uint16_t>(Opc);
  Out.Dst = Dst;

  switch (Opc) {
  // Binary RR integer ALU / shift / mix: (dst, r2, r3, qp).
  case IA64::ADD:
  case IA64::ADD_1:
  case IA64::SUB:
  case IA64::SUB_1:
  case IA64::ADDP4:
  case IA64::AND:
  case IA64::OR:
  case IA64::XOR:
  case IA64::ANDCM:
  case IA64::SHL:
  case IA64::SHR:
  case IA64::SHR_U:
  case IA64::MIX1_L:
  case IA64::MIX1_R:
  case IA64::MIX2_L:
  case IA64::MIX2_R:
  case IA64::MIX4_L:
  case IA64::MIX4_R:
    if (!getPhysSrc(1, Out.Srcs[0]) || !getPhysSrc(2, Out.Srcs[1]))
      return false;
    Out.NumSrcs = 2;
    return true;

  // Binary Imm-Reg integer ALU: (dst, imm, r3, qp).
  case IA64::ADDS:
  case IA64::ADDP4_IMM:
  case IA64::SUB_IMM:
  case IA64::AND_IMM:
  case IA64::ANDCM_IMM:
  case IA64::OR_IMM:
  case IA64::XOR_IMM:
    if (!MI.getOperand(1).isImm() || !getPhysSrc(2, Out.Srcs[0]))
      return false;
    // Reject pure constant moves (`adds r = imm, r0`) which do not propagate NaT.
    if (Out.Srcs[0] == IA64::R0)
      return false;
    Out.Imms[0] = MI.getOperand(1).getImm();
    Out.NumSrcs = 1;
    Out.NumImms = 1;
    return true;

  // Unary sign/zero extend: (dst, r3, qp).
  case IA64::ZXT1:
  case IA64::ZXT2:
  case IA64::ZXT4:
  case IA64::SXT1:
  case IA64::SXT2:
  case IA64::SXT4:
    if (!getPhysSrc(1, Out.Srcs[0]) || Out.Srcs[0] == IA64::R0)
      return false;
    Out.NumSrcs = 1;
    return true;

  // Shift-left-and-add: (dst, r2, ct2, r3, qp).
  case IA64::SHLADD:
  case IA64::SHLADDP4:
    if (!getPhysSrc(1, Out.Srcs[0]) || !MI.getOperand(2).isImm() ||
        !getPhysSrc(3, Out.Srcs[1]))
      return false;
    Out.Imms[0] = MI.getOperand(2).getImm();
    Out.NumSrcs = 2;
    Out.NumImms = 1;
    return true;

  // Deposit reg-reg: (dst, r2, r3, pos6, len4, qp).
  case IA64::DEP:
    if (!getPhysSrc(1, Out.Srcs[0]) || !getPhysSrc(2, Out.Srcs[1]) ||
        !MI.getOperand(3).isImm() || !MI.getOperand(4).isImm())
      return false;
    Out.Imms[0] = MI.getOperand(3).getImm();
    Out.Imms[1] = MI.getOperand(4).getImm();
    Out.NumSrcs = 2;
    Out.NumImms = 2;
    return true;

  // Zero-deposit / extract: (dst, r2/r3, pos6, len6, qp).
  case IA64::DEP_Z:
  case IA64::EXTR:
  case IA64::EXTR_U:
    if (!getPhysSrc(1, Out.Srcs[0]) || !MI.getOperand(2).isImm() ||
        !MI.getOperand(3).isImm() || Out.Srcs[0] == IA64::R0)
      return false;
    Out.Imms[0] = MI.getOperand(2).getImm();
    Out.Imms[1] = MI.getOperand(3).getImm();
    Out.NumSrcs = 1;
    Out.NumImms = 2;
    return true;

  // Shift right pair: (dst, r2, r3, count6, qp).
  case IA64::SHRP:
    if (!getPhysSrc(1, Out.Srcs[0]) || !getPhysSrc(2, Out.Srcs[1]) ||
        !MI.getOperand(3).isImm())
      return false;
    Out.Imms[0] = MI.getOperand(3).getImm();
    Out.NumSrcs = 2;
    Out.NumImms = 1;
    return true;

  // Deposit imm1: (dst, imm1, r3, pos6, len6, qp).
  case IA64::DEP_IMM1:
    if (!MI.getOperand(1).isImm() || !getPhysSrc(2, Out.Srcs[0]) ||
        !MI.getOperand(3).isImm() || !MI.getOperand(4).isImm() ||
        Out.Srcs[0] == IA64::R0)
      return false;
    Out.Imms[0] = MI.getOperand(1).getImm();
    Out.Imms[1] = MI.getOperand(3).getImm();
    Out.Imms[2] = MI.getOperand(4).getImm();
    Out.NumSrcs = 1;
    Out.NumImms = 3;
    return true;

  // FP FMA/FMS/FNMA (NaTVal propagation): (dst, f3, f4, f2, qp).
  case IA64::FMA_S0:
  case IA64::FMA_S1:
  case IA64::FMA_S2:
  case IA64::FMA_S3:
  case IA64::FMA_S_S0:
  case IA64::FMA_S_S1:
  case IA64::FMA_S_S2:
  case IA64::FMA_S_S3:
  case IA64::FMA_D_S0:
  case IA64::FMA_D_S1:
  case IA64::FMA_D_S2:
  case IA64::FMA_D_S3:
  case IA64::FMS_S0:
  case IA64::FMS_S1:
  case IA64::FMS_S2:
  case IA64::FMS_S3:
  case IA64::FMS_S_S0:
  case IA64::FMS_S_S1:
  case IA64::FMS_S_S2:
  case IA64::FMS_S_S3:
  case IA64::FMS_D_S0:
  case IA64::FMS_D_S1:
  case IA64::FMS_D_S2:
  case IA64::FMS_D_S3:
  case IA64::FNMA_S0:
  case IA64::FNMA_S1:
  case IA64::FNMA_S2:
  case IA64::FNMA_S3:
  case IA64::FNMA_S_S0:
  case IA64::FNMA_S_S1:
  case IA64::FNMA_S_S2:
  case IA64::FNMA_S_S3:
  case IA64::FNMA_D_S0:
  case IA64::FNMA_D_S1:
  case IA64::FNMA_D_S2:
  case IA64::FNMA_D_S3:
    if (!AllowFP)
      return false;
    if (!getPhysSrc(1, Out.Srcs[0]) || !getPhysSrc(2, Out.Srcs[1]) ||
        !getPhysSrc(3, Out.Srcs[2]))
      return false;
    Out.IsFP = true;
    Out.NumSrcs = 3;
    return true;

  default:
    return false;
  }
}

static void emitGroupCombineStep(MachineBasicBlock &BB,
                                 MachineBasicBlock::iterator InsertPt,
                                 const DebugLoc &DL,
                                 const IA64MachineFunctionInfo::ChkSGroupStep &S,
                                 const MachineInstr &ChkPseudo,
                                 MCRegister PredReg, const IA64InstrInfo &TII) {
  MCRegister Dst = decodeGroupOpReg(ChkPseudo, S.DstOpIdx);
  unsigned Opc = S.Opc;
  switch (Opc) {
  case IA64::ADD:
  case IA64::ADD_1:
  case IA64::SUB:
  case IA64::SUB_1:
  case IA64::ADDP4:
  case IA64::AND:
  case IA64::OR:
  case IA64::XOR:
  case IA64::ANDCM:
  case IA64::SHL:
  case IA64::SHR:
  case IA64::SHR_U:
  case IA64::MIX1_L:
  case IA64::MIX1_R:
  case IA64::MIX2_L:
  case IA64::MIX2_R:
  case IA64::MIX4_L:
  case IA64::MIX4_R:
    BuildMI(BB, InsertPt, DL, TII.get(Opc), Dst)
        .addReg(decodeGroupOpReg(ChkPseudo, S.SrcOpIdx[0]))
        .addReg(decodeGroupOpReg(ChkPseudo, S.SrcOpIdx[1]))
        .addReg(PredReg);
    return;

  case IA64::ADDS:
  case IA64::ADDP4_IMM:
  case IA64::SUB_IMM:
  case IA64::AND_IMM:
  case IA64::ANDCM_IMM:
  case IA64::OR_IMM:
  case IA64::XOR_IMM:
    BuildMI(BB, InsertPt, DL, TII.get(Opc), Dst)
        .addImm(S.Imms[0])
        .addReg(decodeGroupOpReg(ChkPseudo, S.SrcOpIdx[0]))
        .addReg(PredReg);
    return;

  case IA64::ZXT1:
  case IA64::ZXT2:
  case IA64::ZXT4:
  case IA64::SXT1:
  case IA64::SXT2:
  case IA64::SXT4:
    BuildMI(BB, InsertPt, DL, TII.get(Opc), Dst)
        .addReg(decodeGroupOpReg(ChkPseudo, S.SrcOpIdx[0]))
        .addReg(PredReg);
    return;

  case IA64::SHLADD:
  case IA64::SHLADDP4:
    BuildMI(BB, InsertPt, DL, TII.get(Opc), Dst)
        .addReg(decodeGroupOpReg(ChkPseudo, S.SrcOpIdx[0]))
        .addImm(S.Imms[0])
        .addReg(decodeGroupOpReg(ChkPseudo, S.SrcOpIdx[1]))
        .addReg(PredReg);
    return;

  case IA64::DEP:
    BuildMI(BB, InsertPt, DL, TII.get(Opc), Dst)
        .addReg(decodeGroupOpReg(ChkPseudo, S.SrcOpIdx[0]))
        .addReg(decodeGroupOpReg(ChkPseudo, S.SrcOpIdx[1]))
        .addImm(S.Imms[0])
        .addImm(S.Imms[1])
        .addReg(PredReg);
    return;

  case IA64::DEP_Z:
  case IA64::EXTR:
  case IA64::EXTR_U:
    BuildMI(BB, InsertPt, DL, TII.get(Opc), Dst)
        .addReg(decodeGroupOpReg(ChkPseudo, S.SrcOpIdx[0]))
        .addImm(S.Imms[0])
        .addImm(S.Imms[1])
        .addReg(PredReg);
    return;

  case IA64::SHRP:
    BuildMI(BB, InsertPt, DL, TII.get(Opc), Dst)
        .addReg(decodeGroupOpReg(ChkPseudo, S.SrcOpIdx[0]))
        .addReg(decodeGroupOpReg(ChkPseudo, S.SrcOpIdx[1]))
        .addImm(S.Imms[0])
        .addReg(PredReg);
    return;

  case IA64::DEP_IMM1:
    BuildMI(BB, InsertPt, DL, TII.get(Opc), Dst)
        .addImm(S.Imms[0])
        .addReg(decodeGroupOpReg(ChkPseudo, S.SrcOpIdx[0]))
        .addImm(S.Imms[1])
        .addImm(S.Imms[2])
        .addReg(PredReg);
    return;

  default:
    // FP FMA/FMS/FNMA ternary forms.
    BuildMI(BB, InsertPt, DL, TII.get(Opc), Dst)
        .addReg(decodeGroupOpReg(ChkPseudo, S.SrcOpIdx[0]))
        .addReg(decodeGroupOpReg(ChkPseudo, S.SrcOpIdx[1]))
        .addReg(decodeGroupOpReg(ChkPseudo, S.SrcOpIdx[2]))
        .addReg(PredReg);
    return;
  }
}

/// Merge 2..4 unpredicated non-post-inc `PSEUDO_CHK_S_{INT,FP}` checks whose
/// values feed a single pure NaT-propagating combine tree (e.g. 4-byte
/// unaligned `ld1.s + dep` assembly or `ld.s + ld.s + add`) into ONE shared
/// `PSEUDO_CHK_S_GROUP_{INT,FP}` on the combined result register, replaying
/// the loads and combine ops in a single cold recovery block.
static bool mergeNatPropagatingChecks(MachineFunction &MF,
                                      const IA64InstrInfo &TII,
                                      const TargetRegisterInfo *TRI) {
  auto *IA64MFI = MF.getInfo<IA64MachineFunctionInfo>();
  if (!IA64MFI)
    return false;
  const MachineRegisterInfo &MRI = MF.getRegInfo();
  const bool AllowFP = !MF.getFunction().hasFnAttribute(Attribute::StrictFP);

  struct ReplayStepLocal {
    bool IsLoad = false;
    uint16_t Opc = 0;
    MCRegister Dst;
    MCRegister Srcs[3] = {};
    uint8_t NumSrcs = 0;
    int64_t Imms[3] = {0, 0, 0};
    uint8_t NumImms = 0;
    MachineInstr *OrigChkMI = nullptr;
  };

  struct ReplayTree {
    bool IsFP = false;
    MCRegister CurReg;
    unsigned LoadCount = 0;
    unsigned OpCount = 0;
    MachineInstr *LastAnchorMI = nullptr;
    SmallVector<ReplayStepLocal, 11> Steps;
    SmallSet<MCRegister, 8> RequiredLiveInputs;
    SmallSet<MCRegister, 8> WrittenRegs;
  };

  bool Changed = false;
  for (MachineBasicBlock &MBB : MF) {
    unsigned ChkCount = 0;
    for (const MachineInstr &MI : MBB) {
      unsigned Opc = MI.getOpcode();
      if ((Opc == IA64::PSEUDO_CHK_S_INT || Opc == IA64::PSEUDO_CHK_S_FP) &&
          MI.getOperand(3).getImm() == 0 &&
          MI.getOperand(4).getReg() == IA64::P0)
        ++ChkCount;
    }
    if (ChkCount < 2)
      continue;

    LivePhysRegs MBBLiveOut(*TRI);
    MBBLiveOut.addLiveOuts(MBB);

    auto isRegLiveAfter = [&](const MachineInstr &AfterMI,
                              MCRegister R) -> bool {
      for (MachineBasicBlock::const_instr_iterator
               Fwd = std::next(AfterMI.getIterator()),
               End = MBB.instr_end();
           Fwd != End; ++Fwd) {
        if (Fwd->isDebugInstr() || Fwd->isMetaInstruction())
          continue;
        if (Fwd->readsRegister(R, TRI))
          return true;
        if (Fwd->modifiesRegister(R, TRI) && !TII.isPredicated(*Fwd))
          return false;
      }
      return MBBLiveOut.contains(R);
    };

    bool MBBChanged = false;
    DenseMap<MCRegister, ReplayTree> ActiveTrees;

    auto commitTree = [&](const ReplayTree &T) {
      if (T.LoadCount < 2 || !T.LastAnchorMI)
        return;

      unsigned GroupOpc = T.IsFP ? IA64::PSEUDO_CHK_S_GROUP_FP
                                 : IA64::PSEUDO_CHK_S_GROUP_INT;
      auto InsertPt = std::next(T.LastAnchorMI->getIterator());
      auto ChkMIB = BuildMI(MBB, InsertPt, T.LastAnchorMI->getDebugLoc(),
                            TII.get(GroupOpc))
                        .addReg(T.CurReg)
                        .addImm(0)
                        .addReg(IA64::P0);

      DenseMap<MCRegister, uint8_t> RegToOpIdx;
      RegToOpIdx[T.CurReg] = 0;
      uint8_t NextOpIdx = 3;

      for (MCRegister InR : T.RequiredLiveInputs) {
        if (isHardwiredSpecConstReg(InR) || RegToOpIdx.count(InR))
          continue;
        ChkMIB.addReg(InR, RegState::Implicit);
        RegToOpIdx[InR] = NextOpIdx++;
      }
      for (MCRegister WrR : T.WrittenRegs) {
        if (WrR == T.CurReg || isHardwiredSpecConstReg(WrR) ||
            RegToOpIdx.count(WrR))
          continue;
        ChkMIB.addReg(WrR, RegState::ImplicitDefine | RegState::Dead |
                               RegState::EarlyClobber);
        RegToOpIdx[WrR] = NextOpIdx++;
      }

      IA64MachineFunctionInfo::ChkSGroupDesc Desc;
      uint8_t CurMMOIdx = 0;
      SmallVector<MachineInstr *, 4> ChksToErase;
      for (const ReplayStepLocal &LS : T.Steps) {
        IA64MachineFunctionInfo::ChkSGroupStep S;
        S.IsLoad = LS.IsLoad;
        S.Opc = LS.Opc;
        S.DstOpIdx = encodeGroupOpReg(LS.Dst, RegToOpIdx);
        S.NumSrcs = LS.NumSrcs;
        for (unsigned K = 0; K < LS.NumSrcs; ++K)
          S.SrcOpIdx[K] = encodeGroupOpReg(LS.Srcs[K], RegToOpIdx);
        S.NumImms = LS.NumImms;
        for (unsigned K = 0; K < LS.NumImms; ++K)
          S.Imms[K] = LS.Imms[K];
        if (LS.IsLoad && LS.OrigChkMI) {
          S.FirstMMO = CurMMOIdx;
          uint8_t Count = 0;
          for (MachineMemOperand *MMO : LS.OrigChkMI->memoperands()) {
            ChkMIB.addMemOperand(MMO);
            ++Count;
          }
          S.NumMMOs = Count;
          CurMMOIdx = static_cast<uint8_t>(CurMMOIdx + Count);
          ChksToErase.push_back(LS.OrigChkMI);
        }
        Desc.Steps.push_back(S);
      }

      unsigned GroupID = IA64MFI->addChkSGroup(std::move(Desc));
      ChkMIB.getInstr()->getOperand(1).setImm(static_cast<int64_t>(GroupID));

      for (MachineInstr *OldChk : ChksToErase)
        OldChk->eraseFromParent();

      NumSpecNatMerged += (T.LoadCount - 1);
      MBBChanged = true;
    };

    auto commitAndClearAll = [&]() {
      SmallVector<MCRegister, 8> Keys;
      for (const auto &KV : ActiveTrees)
        Keys.push_back(KV.first);
      for (MCRegister K : Keys) {
        commitTree(ActiveTrees[K]);
        ActiveTrees.erase(K);
      }
    };

    auto invalidateAffectedTrees = [&](const MachineInstr &Inst,
                                       MCRegister SkipRoot = MCRegister()) {
      SmallVector<MCRegister, 8> ToEvict;
      for (const auto &KV : ActiveTrees) {
        MCRegister Root = KV.first;
        if (Root == SkipRoot)
          continue;
        const ReplayTree &T = KV.second;
        bool Conflict = Inst.readsRegister(Root, TRI) ||
                        Inst.modifiesRegister(Root, TRI) ||
                        clobbersViaRegMask(Inst, Root);
        if (!Conflict) {
          for (MCRegister InR : T.RequiredLiveInputs) {
            if (Inst.modifiesRegister(InR, TRI) ||
                clobbersViaRegMask(Inst, InR)) {
              Conflict = true;
              break;
            }
          }
        }
        if (!Conflict && Inst.mayStore()) {
          for (const ReplayStepLocal &S : T.Steps) {
            if (S.IsLoad && S.OrigChkMI &&
                !TII.areMemAccessesTriviallyDisjoint(Inst, *S.OrigChkMI)) {
              Conflict = true;
              break;
            }
          }
        }
        if (Conflict)
          ToEvict.push_back(Root);
      }
      for (MCRegister K : ToEvict) {
        commitTree(ActiveTrees[K]);
        ActiveTrees.erase(K);
      }
    };

    for (auto It = MBB.begin(), End = MBB.end(); It != End;) {
      MachineInstr &MI = *It++;
      if (MI.isDebugInstr() || MI.isMetaInstruction())
        continue;

      unsigned Opc = MI.getOpcode();
      // Start a singleton replay tree for each unpredicated non-post-inc
      // PSEUDO_CHK_S_{INT,FP}.
      if ((Opc == IA64::PSEUDO_CHK_S_INT || Opc == IA64::PSEUDO_CHK_S_FP) &&
          MI.getOperand(3).getImm() == 0 &&
          MI.getOperand(4).getReg() == IA64::P0) {
        MCRegister Dst = MI.getOperand(0).getReg().asMCReg();
        MCRegister Addr = MI.getOperand(1).getReg().asMCReg();
        unsigned OrigOpc = static_cast<unsigned>(MI.getOperand(2).getImm());
        invalidateAffectedTrees(MI);
        if (Dst != Addr && !isHardwiredSpecConstReg(Dst) &&
            !MRI.isReserved(Dst)) {
          ReplayTree T;
          T.IsFP = (Opc == IA64::PSEUDO_CHK_S_FP);
          T.CurReg = Dst;
          T.LoadCount = 1;
          T.OpCount = 0;
          T.LastAnchorMI = &MI;
          ReplayStepLocal Step;
          Step.IsLoad = true;
          Step.Opc = static_cast<uint16_t>(OrigOpc);
          Step.Dst = Dst;
          Step.Srcs[0] = Addr;
          Step.NumSrcs = 1;
          Step.OrigChkMI = &MI;
          T.Steps.push_back(Step);
          if (!isHardwiredSpecConstReg(Addr))
            T.RequiredLiveInputs.insert(Addr);
          T.WrittenRegs.insert(Dst);
          ActiveTrees[Dst] = std::move(T);
        }
        continue;
      }

      if (ActiveTrees.empty())
        continue;

      if (MI.isCall() || MI.isBranch() || MI.isReturn() || MI.isTerminator() ||
          MI.isInlineAsm() || MI.isPosition() || MI.hasUnmodeledSideEffects() ||
          MI.hasOrderedMemoryRef() || MI.getDesc().isTrap() ||
          MI.getFlag(MachineInstr::FrameSetup) ||
          MI.getFlag(MachineInstr::FrameDestroy) || isPseudoChkS(Opc)) {
        commitAndClearAll();
        continue;
      }

      bool HasVolOrAtom = false;
      for (const MachineMemOperand *MMO : MI.memoperands()) {
        if (MMO && (MMO->isVolatile() || MMO->isAtomic())) {
          HasVolOrAtom = true;
          break;
        }
      }
      if (HasVolOrAtom) {
        commitAndClearAll();
        continue;
      }

      // Attempt to extend/merge active tree(s) through a pure NaT-propagating
      // combine op (allowing OUT0..OUT7 as CDesc.Dst since IA64RSEFrameFinalizer
      // remaps all operands on PSEUDO_CHK_S_GROUP_*).
      NatCombineOpDesc CDesc;
      auto isAllowedNatDst = [&](MCRegister R, bool IsFP) {
        if (!R.isValid() || isHardwiredSpecConstReg(R))
          return false;
        if (!IsFP && R >= IA64::OUT0 && R <= IA64::OUT7)
          return true;
        return !MRI.isReserved(R);
      };
      if (extractNatCombineOp(MI, TII, AllowFP, CDesc) &&
          isAllowedNatDst(CDesc.Dst, CDesc.IsFP)) {
        SmallVector<MCRegister, 3> TreeSrcRoots;
        SmallVector<MCRegister, 3> ExtSrcs;
        bool TypeMismatch = false;
        for (unsigned K = 0; K < CDesc.NumSrcs; ++K) {
          MCRegister SR = CDesc.Srcs[K];
          if (isHardwiredSpecConstReg(SR))
            continue;
          auto TIt = ActiveTrees.find(SR);
          if (TIt != ActiveTrees.end()) {
            if (TIt->second.IsFP != CDesc.IsFP) {
              TypeMismatch = true;
              break;
            }
            if (!llvm::is_contained(TreeSrcRoots, SR))
              TreeSrcRoots.push_back(SR);
          } else if (!llvm::is_contained(ExtSrcs, SR)) {
            ExtSrcs.push_back(SR);
          }
        }

        if (!TypeMismatch && !TreeSrcRoots.empty()) {
          unsigned TotalLoads = 0;
          unsigned TotalOps = 1;
          for (MCRegister Root : TreeSrcRoots) {
            TotalLoads += ActiveTrees[Root].LoadCount;
            TotalOps += ActiveTrees[Root].OpCount;
          }

          bool Legal = (TotalLoads <= 4 && TotalOps <= 7);
          // Verify ordered replay interference across TreeSrcRoots[0..k-1] + MI.
          for (unsigned A = 0; Legal && A < TreeSrcRoots.size(); ++A) {
            const ReplayTree &TA = ActiveTrees[TreeSrcRoots[A]];
            for (MCRegister E : ExtSrcs) {
              if (TA.WrittenRegs.contains(E)) {
                Legal = false;
                break;
              }
            }
            for (unsigned B = A + 1; Legal && B < TreeSrcRoots.size(); ++B) {
              const ReplayTree &TB = ActiveTrees[TreeSrcRoots[B]];
              for (MCRegister InB : TB.RequiredLiveInputs) {
                if (TA.WrittenRegs.contains(InB)) {
                  Legal = false;
                  break;
                }
              }
              if (TB.WrittenRegs.contains(TA.CurReg))
                Legal = false;
            }
          }

          // Build candidate merged tree and verify RequiredLiveInputs are
          // preserved past Dst and no clobbered intermediate escapes live.
          ReplayTree Merged;
          if (Legal) {
            Merged.IsFP = CDesc.IsFP;
            Merged.CurReg = CDesc.Dst;
            Merged.LoadCount = TotalLoads;
            Merged.OpCount = TotalOps;
            Merged.LastAnchorMI = &MI;
            for (MCRegister Root : TreeSrcRoots) {
              const ReplayTree &T = ActiveTrees[Root];
              Merged.Steps.append(T.Steps.begin(), T.Steps.end());
              for (MCRegister InR : T.RequiredLiveInputs)
                Merged.RequiredLiveInputs.insert(InR);
              for (MCRegister WrR : T.WrittenRegs)
                Merged.WrittenRegs.insert(WrR);
            }
            for (MCRegister E : ExtSrcs)
              Merged.RequiredLiveInputs.insert(E);
            Merged.WrittenRegs.insert(CDesc.Dst);

            ReplayStepLocal CombStep;
            CombStep.IsLoad = false;
            CombStep.Opc = CDesc.Opc;
            CombStep.Dst = CDesc.Dst;
            CombStep.NumSrcs = CDesc.NumSrcs;
            for (unsigned K = 0; K < CDesc.NumSrcs; ++K)
              CombStep.Srcs[K] = CDesc.Srcs[K];
            CombStep.NumImms = CDesc.NumImms;
            for (unsigned K = 0; K < CDesc.NumImms; ++K)
              CombStep.Imms[K] = CDesc.Imms[K];
            Merged.Steps.push_back(CombStep);

            if (Merged.RequiredLiveInputs.contains(CDesc.Dst))
              Legal = false;
            for (MCRegister WrR : Merged.WrittenRegs) {
              if (WrR == CDesc.Dst)
                continue;
              if (MRI.isReserved(WrR) || isHardwiredSpecConstReg(WrR) ||
                  Merged.RequiredLiveInputs.contains(WrR) ||
                  isRegLiveAfter(MI, WrR)) {
                Legal = false;
                break;
              }
            }
          }

          if (Legal) {
            for (MCRegister Root : TreeSrcRoots)
              ActiveTrees.erase(Root);
            invalidateAffectedTrees(MI);
            ActiveTrees[CDesc.Dst] = std::move(Merged);
            continue;
          }
        }
      }

      invalidateAffectedTrees(MI);
    }

    commitAndClearAll();
    if (MBBChanged) {
      recomputeLivenessFlags(MBB);
      Changed = true;
    }
  }
  return Changed;
}

class IA64SpecCheckDAGMutation : public ScheduleDAGMutation {
public:
  void apply(ScheduleDAGInstrs *DAG) override {
    const TargetRegisterInfo *TRI = DAG->TRI;
    const unsigned NumSUs = DAG->SUnits.size();

    bool RegionHasFrameDestroy = false;
    for (unsigned I = 0; I < NumSUs; ++I) {
      const MachineInstr *MI = DAG->SUnits[I].getInstr();
      if (MI && MI->getFlag(MachineInstr::FrameDestroy)) {
        RegionHasFrameDestroy = true;
        break;
      }
    }

    for (unsigned I = 0; I < NumSUs; ++I) {
      SUnit &ChkSU = DAG->SUnits[I];
      const MachineInstr *ChkMI = ChkSU.getInstr();
      if (!ChkMI || !isPseudoChkS(ChkMI->getOpcode()))
        continue;
      if (ChkMI->getNumOperands() < 2 || !ChkMI->getOperand(0).isReg() ||
          (!isPseudoChkSGroup(ChkMI->getOpcode()) &&
           !ChkMI->getOperand(1).isReg()))
        continue;

      // Never allow PSEUDO_CHK_S_* to move ahead of earlier FrameSetup ops.
      for (unsigned J = 0; J < I; ++J) {
        SUnit &SetupSU = DAG->SUnits[J];
        const MachineInstr *SetupMI = SetupSU.getInstr();
        if (!SetupMI || !SetupMI->getFlag(MachineInstr::FrameSetup))
          continue;
        if (!DAG->IsReachable(&ChkSU, &SetupSU) &&
            !DAG->IsReachable(&SetupSU, &ChkSU)) {
          SDep Dep(&SetupSU, SDep::Artificial);
          Dep.setLatency(1);
          DAG->addEdge(&ChkSU, Dep);
        }
      }

      SmallVector<MCRegister, 4> CheckedRegs, AddrBaseRegs;
      getPseudoChkSWatchRegs(*ChkMI, CheckedRegs, AddrBaseRegs);
      MCRegister ChkReg = ChkMI->getOperand(0).getReg().asMCReg();
      bool ClusteredFirst = false;

      auto setZeroOrWantLat = [&](SUnit &UseSU, unsigned WantLat,
                                  bool CanCoIssue) {
        bool FoundExisting = false;
        for (SDep &SuccDep : ChkSU.Succs) {
          if (SuccDep.getSUnit() == &UseSU &&
              (SuccDep.getKind() == SDep::Order || SuccDep.isArtificial() ||
               SuccDep.getKind() == SDep::Anti)) {
            FoundExisting = true;
            if ((CanCoIssue && SuccDep.getLatency() > 0) ||
                (!CanCoIssue && SuccDep.getLatency() < WantLat)) {
              SuccDep.setLatency(WantLat);
              for (SDep &PredDep : UseSU.Preds) {
                if (PredDep.getSUnit() == &ChkSU &&
                    PredDep.getKind() == SuccDep.getKind())
                  PredDep.setLatency(WantLat);
              }
            }
          }
        }
        if (!FoundExisting && !DAG->IsReachable(&ChkSU, &UseSU) &&
            !DAG->IsReachable(&UseSU, &ChkSU)) {
          SDep Dep(&ChkSU, SDep::Artificial);
          Dep.setLatency(WantLat);
          DAG->addEdge(&UseSU, Dep);
        }
      };

      for (unsigned J = I + 1; J < NumSUs; ++J) {
        SUnit &UseSU = DAG->SUnits[J];
        const MachineInstr *UseMI = UseSU.getInstr();
        if (!UseMI || UseMI->isDebugInstr() || UseMI->isMetaInstruction())
          continue;

        bool TouchesChk = false;
        for (MCRegister R : CheckedRegs) {
          if (UseMI->readsRegister(R, TRI) || UseMI->modifiesRegister(R, TRI)) {
            TouchesChk = true;
            break;
          }
        }
        bool ModifiesAddr = false;
        for (MCRegister R : AddrBaseRegs) {
          if (UseMI->modifiesRegister(R, TRI) || clobbersViaRegMask(*UseMI, R)) {
            ModifiesAddr = true;
            break;
          }
        }

        // Never allow FrameDestroy epilogue ops (sp restore, CSR fills, mov
        // b0/ar.pfs) to schedule ahead of or co-issue with PSEUDO_CHK_S_*:
        // recovery blocks carry active-frame prologue unwind descriptors and
        // Windows IA-64 has no stack red zone.
        if (UseMI->getFlag(MachineInstr::FrameDestroy)) {
          setZeroOrWantLat(UseSU, /*WantLat=*/1U, /*CanCoIssue=*/false);
          continue;
        }

        // Allow direct br.call (and already-expanded direct/indirect br.call)
        // or direct non-epilogue br.ret to co-issue in the same instruction
        // group strictly after chk.s: on a NaT fault, hardware cancels the
        // trailing branch/call/ret and RecBB reloads ChkReg before executing it.
        unsigned UseOpc = UseMI->getOpcode();
        if (UseMI->isCall() && !UseMI->isReturn() &&
            !UseMI->isIndirectBranch() &&
            (UseOpc == IA64::PSEUDO_CALL_DIRECT ||
             isDirectBrCallOpcode(UseOpc) || isIndirectBrCallOpcode(UseOpc))) {
          setZeroOrWantLat(UseSU, /*WantLat=*/0U, /*CanCoIssue=*/true);
          continue;
        }
        if (UseMI->isReturn() && !RegionHasFrameDestroy &&
            !UseMI->getFlag(MachineInstr::FrameDestroy) &&
            (UseOpc == IA64::PSEUDO_RET || UseOpc == IA64::PSEUDO_RET_COND ||
             isDirectBrRetOpcode(UseOpc))) {
          setZeroOrWantLat(UseSU, /*WantLat=*/0U, /*CanCoIssue=*/true);
          continue;
        }

        // Allow consecutive distinct PSEUDO_CHK_S_* to co-issue in the same
        // instruction group (with ordering preserved ChkSU -> UseSU).
        if (isPseudoChkS(UseOpc)) {
          SmallVector<MCRegister, 4> NextChecked, NextAddr;
          getPseudoChkSWatchRegs(*UseMI, NextChecked, NextAddr);
          bool Distinct = true;
          for (MCRegister R : NextChecked) {
            if (llvm::is_contained(CheckedRegs, R)) {
              Distinct = false;
              break;
            }
          }
          if (Distinct) {
            setZeroOrWantLat(UseSU, /*WantLat=*/0U, /*CanCoIssue=*/true);
            continue;
          }
        }

        if (!TouchesChk && !ModifiesAddr)
          continue;

        // Pure ALU / compare / direct branch consumers can co-issue strictly
        // after `chk.s` in the same instruction group (0-cycle overhead), even
        // when they overwrite AddrReg (hardware cancels them on NaT so RecBB
        // observes the unmodified AddrReg). Stores, indirect calls/branches,
        // returns, and side-effecting ops require latency 1.
        bool CanCoIssue = !UseMI->mayLoadOrStore() && !UseMI->isCall() &&
                          !UseMI->isReturn() && !UseMI->isIndirectBranch() &&
                          !UseMI->hasUnmodeledSideEffects() &&
                          !isPseudoChkS(UseOpc);
        unsigned WantLat = CanCoIssue ? 0U : 1U;
        setZeroOrWantLat(UseSU, WantLat, CanCoIssue);

        // Strongly cluster chk.s with its first 0-cycle consumer so they
        // co-issue in the same instruction group without an intervening stop.
        if (!ClusteredFirst && CanCoIssue && UseMI->readsRegister(ChkReg, TRI) &&
            !DAG->IsReachable(&UseSU, &ChkSU)) {
          SDep ClusterDep(&ChkSU, SDep::Cluster);
          ClusterDep.setLatency(0);
          DAG->addEdge(&UseSU, ClusterDep);
          ClusteredFirst = true;
        }
      }
    }
  }
};

//===----------------------------------------------------------------------===//
// Post-StopBit Recovery Block Emission & Cold Section Splitting
//===----------------------------------------------------------------------===//

static unsigned chooseRealChkSOpcode(const MachineBasicBlock &MBB,
                                     const MachineInstr &ChkPseudo,
                                     bool IsFP) {
  if (IsFP)
    return IA64::CHK_S_FP;

  // Inspect the current stop group to balance M-slot vs I0-slot pressure.
  // IA64BundlerPass dynamically selects CHK_S_M vs CHK_S_I per bundle slot,
  // while choosing an accurate initial opcode keeps pre-bundle MIR clean.
  unsigned MOnlyCount = 0;
  unsigned IOnlyCount = 0;

  auto countUnit = [&](const MachineInstr &MI) {
    if (&MI == &ChkPseudo || MI.isDebugInstr() || MI.isMetaInstruction() ||
        MI.getOpcode() == IA64::STOP)
      return;
    IA64::UnitKind UK = IA64::getUnitKind(MI.getDesc().TSFlags);
    if (UK == IA64::UnitM)
      ++MOnlyCount;
    else if (UK == IA64::UnitI)
      ++IOnlyCount;
  };

  for (auto It = ChkPseudo.getIterator(); It != MBB.instr_begin();) {
    --It;
    if (It->getOpcode() == IA64::STOP)
      break;
    countUnit(*It);
  }
  for (auto It = std::next(ChkPseudo.getIterator()), End = MBB.instr_end();
       It != End && It->getOpcode() != IA64::STOP; ++It)
    countUnit(*It);

  if (MOnlyCount >= 2 && IOnlyCount == 0)
    return IA64::CHK_S_I;
  return IA64::CHK_S_M;
}

static bool isConstZeroReg(MCRegister Reg) {
  return Reg == IA64::R0 || Reg == IA64::F0 || Reg == IA64::F1 ||
         Reg == IA64::P0;
}

static bool canAbsorbIntoChkSGroup(
    const MachineInstr &MI,
    const SmallDenseSet<MCRegister, 16> &AbsorbedWrittenRegs,
    const SmallDenseSet<MCRegister, 8> &AbsorbedIntPredWritten,
    bool AllowCallAbsorption, bool AllowRetAbsorption) {
  unsigned Opc = MI.getOpcode();
  if (isPseudoChkS(Opc) || isRealChkSOpcode(Opc) || Opc == IA64::CHK_A_NC_R ||
      Opc == IA64::CHK_A_CLR_R || Opc == IA64::CHK_A_NC_F ||
      Opc == IA64::CHK_A_CLR_F)
    return false;
  if (MI.mayLoadOrStore() || (MI.isIndirectBranch() && !MI.isReturn()) ||
      MI.isInlineAsm() || MI.isPosition() || MI.getDesc().isTrap() ||
      MI.getFlag(MachineInstr::FrameSetup) ||
      MI.getFlag(MachineInstr::FrameDestroy))
    return false;

  // Direct `br.ret` (predicated or unpredicated, without FrameDestroy) may
  // co-issue strictly after `chk.s` and read a predicate written by an earlier
  // absorbed integer compare in the same stop group (0-cycle bypass).
  if (MI.isReturn()) {
    if (!AllowRetAbsorption || !isDirectBrRetOpcode(Opc))
      return false;
    for (const MachineOperand &MO : MI.operands()) {
      if (!MO.isReg() || !MO.readsReg() || !MO.getReg().isPhysical())
        continue;
      MCRegister R = MO.getReg().asMCReg();
      if (isConstZeroReg(R))
        continue;
      if (AbsorbedWrittenRegs.contains(R) &&
          !AbsorbedIntPredWritten.contains(R))
        return false;
    }
    return true;
  }

  if (MI.hasUnmodeledSideEffects())
    return false;

  // Direct and indirect `br.call` occupy a B-slot strictly after `chk.s` and
  // are cancelled by hardware if `chk.s` fires; RecBB reloads `ChkReg` before
  // executing the cloned `br.call` and branching to `ResumeBB`.
  if (MI.isCall()) {
    if (!AllowCallAbsorption)
      return false;
    bool IsDir = isDirectBrCallOpcode(Opc);
    bool IsInd = isIndirectBrCallOpcode(Opc);
    if (!IsDir && !IsInd)
      return false;
    for (const MachineOperand &MO : MI.operands()) {
      if (!MO.isReg() || !MO.readsReg() || !MO.getReg().isPhysical())
        continue;
      MCRegister R = MO.getReg().asMCReg();
      if (isConstZeroReg(R))
        continue;
      if (AbsorbedWrittenRegs.contains(R))
        return false;
    }
    return true;
  }

  // Direct post-expand branches may read a predicate written by an earlier
  // absorbed integer compare/test in the same instruction group (0-cycle bypass).
  if (MI.isBranch()) {
    if (!isDirectPostExpandBranch(MI))
      return false;
    for (const MachineOperand &MO : MI.operands()) {
      if (!MO.isReg() || !MO.readsReg() || !MO.getReg().isPhysical())
        continue;
      MCRegister R = MO.getReg().asMCReg();
      if (isConstZeroReg(R))
        continue;
      if (AbsorbedWrittenRegs.contains(R) &&
          !AbsorbedIntPredWritten.contains(R))
        return false;
    }
    return true;
  }

  if (MI.isTerminator())
    return false;

  // Non-branch trailing ops (including those overwriting AddrReg or QP!) are
  // cancelled by hardware when `chk.s` fires; only require they do not read
  // registers written by earlier absorbed ops in the same group.
  for (const MachineOperand &MO : MI.operands()) {
    if (!MO.isReg() || !MO.readsReg() || !MO.getReg().isPhysical())
      continue;
    MCRegister R = MO.getReg().asMCReg();
    if (isConstZeroReg(R))
      continue;
    if (AbsorbedWrittenRegs.contains(R))
      return false;
  }
  return true;
}

static void emitRecoveryLoad(MachineBasicBlock &BB,
                             MachineBasicBlock::iterator InsertPt,
                             const DebugLoc &DL, MCRegister PredReg,
                             const MachineInstr &ChkPseudo,
                             const IA64InstrInfo &TII,
                             const IA64MachineFunctionInfo *IA64MFI) {
  unsigned PseudoOpc = ChkPseudo.getOpcode();
  if (isPseudoChkSGroup(PseudoOpc)) {
    unsigned GroupID = static_cast<unsigned>(ChkPseudo.getOperand(1).getImm());
    const IA64MachineFunctionInfo::ChkSGroupDesc *Desc =
        IA64MFI ? IA64MFI->getChkSGroup(GroupID) : nullptr;
    assert(Desc && "Missing ChkSGroup descriptor for PSEUDO_CHK_S_GROUP");

#ifndef NDEBUG
    // Verify all non-constant operand slots (Op0 and implicit slots 3..N-1)
    // remain pairwise distinct (guards against post-RA aliasing/renaming bugs).
    {
      SmallDenseSet<MCRegister, 8> SeenOpRegs;
      auto checkUniqueOp = [&](unsigned Idx) {
        if (Idx >= ChkPseudo.getNumOperands())
          return;
        const MachineOperand &MO = ChkPseudo.getOperand(Idx);
        if (!MO.isReg() || !MO.getReg().isPhysical())
          return;
        MCRegister R = MO.getReg().asMCReg();
        if (isConstZeroReg(R))
          return;
        assert(SeenOpRegs.insert(R).second &&
               "PSEUDO_CHK_S_GROUP operand registers were aliased!");
      };
      checkUniqueOp(0);
      for (unsigned Idx = 3, E = ChkPseudo.getNumOperands(); Idx < E; ++Idx)
        checkUniqueOp(Idx);
    }
#endif

    SmallVector<MachineMemOperand *, 8> AllMMOs(ChkPseudo.memoperands().begin(),
                                                ChkPseudo.memoperands().end());
    SmallDenseSet<MCRegister, 8> WrittenInCurGroup;
    for (const IA64MachineFunctionInfo::ChkSGroupStep &S : Desc->Steps) {
      MCRegister Dst = decodeGroupOpReg(ChkPseudo, S.DstOpIdx);
      bool NeedsStop = WrittenInCurGroup.contains(Dst);
      for (unsigned K = 0; !NeedsStop && K < S.NumSrcs; ++K) {
        MCRegister SR = decodeGroupOpReg(ChkPseudo, S.SrcOpIdx[K]);
        if (!isConstZeroReg(SR) && WrittenInCurGroup.contains(SR))
          NeedsStop = true;
      }
      if (NeedsStop) {
        BuildMI(BB, InsertPt, DL, TII.get(IA64::STOP));
        WrittenInCurGroup.clear();
      }
      if (S.IsLoad) {
        MCRegister Addr = decodeGroupOpReg(ChkPseudo, S.SrcOpIdx[0]);
        auto LoadMI = BuildMI(BB, InsertPt, DL, TII.get(S.Opc), Dst)
                          .addReg(Addr)
                          .addReg(PredReg);
        if (S.NumMMOs > 0 && S.FirstMMO + S.NumMMOs <= AllMMOs.size()) {
          for (unsigned M = 0; M < S.NumMMOs; ++M)
            LoadMI.addMemOperand(AllMMOs[S.FirstMMO + M]);
        } else {
          LoadMI.cloneMemRefs(ChkPseudo);
        }
      } else {
        emitGroupCombineStep(BB, InsertPt, DL, S, ChkPseudo, PredReg, TII);
      }
      if (!isConstZeroReg(Dst))
        WrittenInCurGroup.insert(Dst);
    }
    return;
  }

  bool IsFP = isPseudoChkSFP(PseudoOpc);
  MCRegister ChkReg = ChkPseudo.getOperand(0).getReg().asMCReg();
  MCRegister AddrReg = ChkPseudo.getOperand(1).getReg().asMCReg();
  unsigned OrigLoadOpc = static_cast<unsigned>(ChkPseudo.getOperand(2).getImm());
  int64_t PostIncImm = ChkPseudo.getOperand(3).getImm();

  if (isPseudoChkSChain2(PseudoOpc)) {
    MCRegister PDst = ChkPseudo.getOperand(4).getReg().asMCReg();
    MCRegister PAddr = ChkPseudo.getOperand(5).getReg().asMCReg();
    unsigned POrigOpc = static_cast<unsigned>(ChkPseudo.getOperand(6).getImm());
    unsigned MidOpc = static_cast<unsigned>(ChkPseudo.getOperand(7).getImm());
    if (POrigOpc != 0) {
      auto PLoad = BuildMI(BB, InsertPt, DL, TII.get(POrigOpc), PDst)
                       .addReg(PAddr)
                       .addReg(PredReg);
      PLoad.cloneMemRefs(ChkPseudo);
      BuildMI(BB, InsertPt, DL, TII.get(IA64::STOP));
    }
    if (MidOpc != 0) {
      MidAddrOpDesc MidDesc;
      MidDesc.Opc = MidOpc;
      MidDesc.Src1 = ChkPseudo.getOperand(8).getReg().asMCReg();
      MidDesc.Src2 = ChkPseudo.getOperand(9).getReg().asMCReg();
      MidDesc.Imm1 = ChkPseudo.getOperand(10).getImm();
      MidDesc.Imm2 = ChkPseudo.getOperand(11).getImm();
      emitMidAddrOp(BB, InsertPt, DL, MidDesc, AddrReg, PredReg, TII);
      BuildMI(BB, InsertPt, DL, TII.get(IA64::STOP));
    }
  }

  if (PostIncImm != 0) {
    // Format M3/M8 `ld*.s` always applies its post-increment update to AddrReg
    // even when deferring a NaT fault; rewind AddrReg before re-executing the
    // non-speculative post-inc load so AddrReg exits RecBB with its exact
    // post-incremented value.
    BuildMI(BB, InsertPt, DL, TII.get(IA64::ADDS), AddrReg)
        .addImm(-PostIncImm)
        .addReg(AddrReg)
        .addReg(PredReg);
    BuildMI(BB, InsertPt, DL, TII.get(IA64::STOP));
    RegState AddrDefState =
        IsFP ? RegState::Define : (RegState::Define | RegState::EarlyClobber);
    auto LoadMI = BuildMI(BB, InsertPt, DL, TII.get(OrigLoadOpc), ChkReg)
                      .addReg(AddrReg, AddrDefState)
                      .addReg(AddrReg)
                      .addImm(PostIncImm)
                      .addReg(PredReg);
    LoadMI.cloneMemRefs(ChkPseudo);
  } else {
    auto LoadMI = BuildMI(BB, InsertPt, DL, TII.get(OrigLoadOpc), ChkReg)
                      .addReg(AddrReg)
                      .addReg(PredReg);
    LoadMI.cloneMemRefs(ChkPseudo);
  }
}

static bool hasRealInstFrom(MachineBasicBlock::iterator Start,
                            MachineBasicBlock::iterator End) {
  for (auto It = Start; It != End; ++It) {
    if (It->isDebugInstr() || It->isMetaInstruction() ||
        It->getOpcode() == IA64::STOP)
      continue;
    return true;
  }
  return false;
}

static void clearKillAndDeadFlags(MachineInstr &MI) {
  for (MachineOperand &MO : MI.operands()) {
    if (!MO.isReg())
      continue;
    if (MO.isDef())
      MO.setIsDead(false);
    else
      MO.setIsKill(false);
  }
}

static bool isEligibleForColdSectionSplit(const MachineFunction &MF,
                                          bool MultiplePrologues) {
  if (!EnableIA64ColdSectionSplit || MF.hasBBSections() || MF.hasEHFunclets() ||
      MultiplePrologues)
    return false;
  const Function &F = MF.getFunction();
  if (F.hasPersonalityFn() || F.hasFnAttribute(Attribute::Naked) ||
      F.hasSection())
    return false;

  // On /GS functions, verify the stack-protector cookie offset can be encoded
  // cleanly in Windows IA-64 .xdata (32-bit signed, 8-byte aligned, no dynamic
  // stack realignment); otherwise fall back to keeping recovery blocks inline.
  const MachineFrameInfo &MFI = MF.getFrameInfo();
  if (MFI.hasStackProtectorIndex()) {
    if (MF.getSubtarget().getRegisterInfo()->hasStackRealignment(MF))
      return false;
    int64_t Off = MFI.getObjectOffset(MFI.getStackProtectorIndex());
    if (!isInt<32>(Off) || (Off & 7) != 0)
      return false;
  }

  // Keep cold recovery blocks inside the ±16 MiB chk.s / br25 displacement
  // window and require a single prologue block so every split cold `.proc`
  // cleanly clones the parent function's prologue unwind state.
  unsigned TotalInsts = 0;
  const MachineBasicBlock *PrologueMBB = nullptr;
  for (const MachineBasicBlock &MBB : MF) {
    if (blockHasFlag(MBB, MachineInstr::FrameSetup)) {
      if (!PrologueMBB)
        PrologueMBB = &MBB;
      else if (PrologueMBB != &MBB)
        return false;
    }
    TotalInsts += MBB.size();
  }
  return MF.size() < 4096 && TotalInsts < 65536;
}

static bool hasFrameSetupAfter(MachineBasicBlock::iterator Start,
                               MachineBasicBlock::iterator End) {
  for (auto It = Start; It != End; ++It)
    if (It->getFlag(MachineInstr::FrameSetup))
      return true;
  return false;
}

static bool hasFrameDestroyBefore(MachineBasicBlock::iterator Start,
                                  MachineBasicBlock::iterator End) {
  for (auto It = Start; It != End; ++It)
    if (It->getFlag(MachineInstr::FrameDestroy))
      return true;
  return false;
}

static void materializeInlineRecovery(MachineBasicBlock &MBB,
                                      MachineInstr &ChkPseudo,
                                      const IA64InstrInfo &TII,
                                      const IA64MachineFunctionInfo *IA64MFI) {
  const DebugLoc DL = ChkPseudo.getDebugLoc();
  // Preserve post-IA64StopBitPass stop-bit invariants around inline replay.
  bool NeedLeadStop = false;
  for (auto Prev = ChkPseudo.getIterator(); Prev != MBB.instr_begin();) {
    --Prev;
    if (Prev->isDebugInstr() || Prev->isMetaInstruction())
      continue;
    NeedLeadStop = (Prev->getOpcode() != IA64::STOP);
    break;
  }
  if (NeedLeadStop)
    BuildMI(MBB, ChkPseudo.getIterator(), DL, TII.get(IA64::STOP));

  emitRecoveryLoad(MBB, ChkPseudo.getIterator(), DL, getPseudoChkSQP(ChkPseudo),
                   ChkPseudo, TII, IA64MFI);

  bool NeedTrailStop = false;
  for (auto Next = std::next(ChkPseudo.getIterator()), End = MBB.instr_end();
       Next != End; ++Next) {
    if (Next->isDebugInstr() || Next->isMetaInstruction())
      continue;
    NeedTrailStop = (Next->getOpcode() != IA64::STOP);
    break;
  }
  if (NeedTrailStop)
    BuildMI(MBB, ChkPseudo.getIterator(), DL, TII.get(IA64::STOP));

  ChkPseudo.eraseFromParent();
  recomputeLivenessFlags(MBB);
}

static bool runIA64EmitRecoveryBlocks(MachineFunction &MF) {
  const IA64Subtarget &STI = MF.getSubtarget<IA64Subtarget>();
  const IA64InstrInfo &TII = *STI.getInstrInfo();
  auto *IA64MFI = MF.getInfo<IA64MachineFunctionInfo>();

  SmallPtrSet<const MachineBasicBlock *, 16> OutsideFrameMBBs;
  const MachineBasicBlock *PrologueMBB = nullptr;
  bool MultiplePrologues = false;
  computeShrinkWrapOutsideFrameMBBs(MF, OutsideFrameMBBs, &PrologueMBB,
                                    &MultiplePrologues);
  const bool FuncAllowsCallAbsorption =
      !MF.hasEHFunclets() && !MF.getFunction().hasPersonalityFn();

  SmallVector<MachineBasicBlock *, 16> Worklist;
  for (MachineBasicBlock &MBB : MF) {
    for (const MachineInstr &MI : MBB) {
      if (isPseudoChkS(MI.getOpcode())) {
        Worklist.push_back(&MBB);
        break;
      }
    }
  }
  if (Worklist.empty())
    return false;

  SmallVector<MachineBasicBlock *, 16> ColdRecBBs;
  bool Changed = false;

  while (!Worklist.empty()) {
    MachineBasicBlock *MBB = Worklist.pop_back_val();

    // Find the first stop group in MBB containing a PSEUDO_CHK_S_*. All
    // compatible co-issued PSEUDO_CHK_S_* in this stop group are lowered
    // together as a single linear O(K) recovery chain (K-1 cold chk.s and 1
    // shared TailBB instead of O(K^2) nested cloning).
    auto FirstChkIt = MBB->end();
    for (auto It = MBB->begin(), End = MBB->end(); It != End; ++It) {
      if (isPseudoChkS(It->getOpcode())) {
        FirstChkIt = It;
        break;
      }
    }
    if (FirstChkIt == MBB->end())
      continue;

    bool InOutsideFrame = OutsideFrameMBBs.contains(MBB);
    bool IsFromMidPrologue =
        (MBB == PrologueMBB &&
         hasFrameSetupAfter(std::next(FirstChkIt), MBB->end()));
    bool IsPostFrameDestroy = hasFrameDestroyBefore(MBB->begin(), FirstChkIt);
    if (IsFromMidPrologue || IsPostFrameDestroy) {
      // Never split FrameSetup across two MBBs or emit an active-frame cold
      // RecBB after epilogue FrameDestroy; materialize recovery load inline.
      materializeInlineRecovery(*MBB, *FirstChkIt, TII, IA64MFI);
      Changed = true;
      for (const MachineInstr &RemMI : *MBB) {
        if (isPseudoChkS(RemMI.getOpcode())) {
          Worklist.push_back(MBB);
          break;
        }
      }
      continue;
    }

    // Group-level pre-absorption sink: move independent pure non-trapping
    // integer ALU/mov ops and guaranteed non-faulting stack/GOT/CP loads from
    // after FirstChkIt to immediately before FirstChkIt so they complete before
    // all co-issued `chk.s` and need zero cloning into cold recovery blocks.
    {
      auto GroupEndIt = MBB->end();
      SmallDenseSet<MCRegister, 16> GroupChkRegs;
      SmallDenseSet<MCRegister, 16> GroupAddrAndQPRegs;
      for (auto CIt = FirstChkIt, E = MBB->end(); CIt != E; ++CIt) {
        if (CIt->getOpcode() == IA64::STOP) {
          GroupEndIt = CIt;
          break;
        }
        if (isPseudoChkS(CIt->getOpcode())) {
          SmallVector<MCRegister, 4> CR, AR;
          getPseudoChkSWatchRegs(*CIt, CR, AR);
          for (MCRegister R : CR)
            GroupChkRegs.insert(R);
          for (MCRegister R : AR)
            GroupAddrAndQPRegs.insert(R);
          MCRegister CQP = getPseudoChkSQP(*CIt);
          if (CQP != IA64::P0)
            GroupAddrAndQPRegs.insert(CQP);
        }
      }

      SmallDenseSet<MCRegister, 16> SkippedReads;
      SmallDenseSet<MCRegister, 16> SkippedWrites;
      for (auto MoveIt = std::next(FirstChkIt); MoveIt != GroupEndIt;) {
        MachineInstr &Cand = *MoveIt++;
        if (Cand.isDebugInstr() || Cand.isMetaInstruction())
          continue;
        unsigned COpc = Cand.getOpcode();
        if (isPseudoChkS(COpc))
          continue;
        if (Cand.isTerminator() || Cand.isBranch() || Cand.isReturn() ||
            Cand.isCall() || Cand.mayStore() || Cand.isInlineAsm() ||
            Cand.isPosition() || Cand.hasUnmodeledSideEffects() ||
            Cand.hasOrderedMemoryRef() || Cand.getDesc().isTrap() ||
            isRealChkSOpcode(COpc) || COpc == IA64::CHK_A_NC_R ||
            COpc == IA64::CHK_A_CLR_R || COpc == IA64::CHK_A_NC_F ||
            COpc == IA64::CHK_A_CLR_F ||
            Cand.getFlag(MachineInstr::FrameSetup) ||
            Cand.getFlag(MachineInstr::FrameDestroy))
          break;

        const uint64_t CTS = Cand.getDesc().TSFlags;
        bool IsSafeNonFaultLoad = false;
        if (Cand.mayLoad()) {
          // Whitelist only plain non-post-inc, non-ALAT, non-acquire scalar
          // loads (`LD{1,2,4,8}` / `LDF{S,D,E,8}`) where Operand(1) is strictly
          // `$r3` and memory is guaranteed non-faulting (stack/GOT, never
          // variable-indexed ConstantPool).
          bool HasVolOrAtom = false;
          for (const MachineMemOperand *MMO : Cand.memoperands()) {
            if (MMO && (MMO->isVolatile() || MMO->isAtomic())) {
              HasVolOrAtom = true;
              break;
            }
          }
          if (HasVolOrAtom || TII.isPostIncrement(Cand) ||
              IA64::isCheckLoad(CTS) ||
              IA64InstrInfo::getSpeculativeLoadOpcode(COpc) == 0)
            break;
          MCRegister LdAddr;
          if (Cand.getNumOperands() >= 2 && Cand.getOperand(1).isReg() &&
              Cand.getOperand(1).getReg().isPhysical())
            LdAddr = Cand.getOperand(1).getReg().asMCReg();
          if (LdAddr.isValid() &&
              isGuaranteedSafeLoad(Cand, TII, LdAddr,
                                   /*AllowConstantPool=*/false))
            IsSafeNonFaultLoad = true;
          else
            break;
        }

        bool CanMoveBefore =
            !IA64::isPlaceFirst(CTS) && !IA64::isPlaceLast(CTS) &&
            !IA64::isPlaceSlot2(CTS) &&
            (IsSafeNonFaultLoad || !IA64::isFP(CTS));
        if (CanMoveBefore) {
          for (const MachineOperand &MO : Cand.operands()) {
            if (MO.isRegMask()) {
              CanMoveBefore = false;
              break;
            }
            if (!MO.isReg() || !MO.getReg().isPhysical())
              continue;
            MCRegister R = MO.getReg().asMCReg();
            if (isConstZeroReg(R))
              continue;
            if (MO.isDef()) {
              if (GroupChkRegs.contains(R) || GroupAddrAndQPRegs.contains(R) ||
                  SkippedReads.contains(R) || SkippedWrites.contains(R)) {
                CanMoveBefore = false;
                break;
              }
            } else if (MO.readsReg()) {
              if (GroupChkRegs.contains(R) || SkippedWrites.contains(R)) {
                CanMoveBefore = false;
                break;
              }
            }
          }
        }

        if (CanMoveBefore) {
          clearKillAndDeadFlags(Cand);
          MBB->splice(FirstChkIt, MBB, Cand.getIterator());
          ++NumPreAbsorptionSunk;
        } else {
          for (const MachineOperand &MO : Cand.operands()) {
            if (!MO.isReg() || !MO.getReg().isPhysical())
              continue;
            MCRegister R = MO.getReg().asMCReg();
            if (isConstZeroReg(R))
              continue;
            if (MO.isDef())
              SkippedWrites.insert(R);
            else if (MO.readsReg())
              SkippedReads.insert(R);
          }
        }
      }
    }

    bool AllowCallAbsorption = FuncAllowsCallAbsorption && !InOutsideFrame;
    bool AllowRetAbsorption =
        !MF.hasEHFunclets() && !blockHasFlag(*MBB, MachineInstr::FrameDestroy);

    struct ChainElem {
      MachineInstr *ChkMI = nullptr;
      DebugLoc DL;
      bool IsFP = false;
      MCRegister ChkReg;
      MCRegister QP;
      unsigned RealChkOpc = 0;
      SmallVector<MCRegister, 4> CheckedRegs;
      SmallVector<MCRegister, 4> AddrBaseRegs;
      SmallVector<MachineInstr *, 8> MidOps;
    };

    SmallVector<ChainElem, 6> Chain;
    SmallDenseSet<MCRegister, 16> AllCheckedRegs;
    SmallDenseSet<MCRegister, 16> AbsorbedWrittenRegs;
    SmallDenseSet<MCRegister, 8> AbsorbedIntPredWritten;

    auto initChainElem = [&](MachineInstr &MI) -> ChainElem {
      ChainElem E;
      E.ChkMI = &MI;
      E.DL = MI.getDebugLoc();
      E.IsFP = isPseudoChkSFP(MI.getOpcode());
      E.ChkReg = MI.getOperand(0).getReg().asMCReg();
      E.QP = getPseudoChkSQP(MI);
      E.RealChkOpc = chooseRealChkSOpcode(*MBB, MI, E.IsFP);
      getPseudoChkSWatchRegs(MI, E.CheckedRegs, E.AddrBaseRegs);
      return E;
    };

    Chain.push_back(initChainElem(*FirstChkIt));
    for (MCRegister R : Chain.back().CheckedRegs)
      AllCheckedRegs.insert(R);

    auto ScanIt = std::next(FirstChkIt);
    bool StoppedAtExplicitStop = false;

    for (; ScanIt != MBB->end(); ++ScanIt) {
      if (ScanIt->getOpcode() == IA64::STOP) {
        StoppedAtExplicitStop = true;
        break;
      }
      if (ScanIt->isDebugInstr() || ScanIt->isMetaInstruction())
        continue;

      // Co-issued subsequent PSEUDO_CHK_S_* in the same stop group: join the
      // linear O(K) recovery chain if its checked registers are disjoint from
      // earlier checks and none of its checked/address/QP registers were
      // written by an earlier absorbed op in this group.
      if (isPseudoChkS(ScanIt->getOpcode())) {
        SmallVector<MCRegister, 4> NextChecked, NextAddr;
        getPseudoChkSWatchRegs(*ScanIt, NextChecked, NextAddr);
        MCRegister NextQP = getPseudoChkSQP(*ScanIt);
        bool CanJoin = true;
        for (MCRegister R : NextChecked) {
          if (AllCheckedRegs.contains(R) || AbsorbedWrittenRegs.contains(R)) {
            CanJoin = false;
            break;
          }
        }
        for (MCRegister R : NextAddr) {
          if (AbsorbedWrittenRegs.contains(R)) {
            CanJoin = false;
            break;
          }
        }
        if (NextQP != IA64::P0 && AbsorbedWrittenRegs.contains(NextQP))
          CanJoin = false;
        if (!CanJoin)
          break;
        Chain.push_back(initChainElem(*ScanIt));
        for (MCRegister R : Chain.back().CheckedRegs)
          AllCheckedRegs.insert(R);
        continue;
      }

      if (!canAbsorbIntoChkSGroup(*ScanIt, AbsorbedWrittenRegs,
                                  AbsorbedIntPredWritten, AllowCallAbsorption,
                                  AllowRetAbsorption))
        break;

      Chain.back().MidOps.push_back(&*ScanIt);
      bool IsIntCmp =
          ScanIt->isCompare() && !IA64::isFP(ScanIt->getDesc().TSFlags);
      for (const MachineOperand &MO : ScanIt->operands()) {
        if (!MO.isReg() || !MO.isDef() || !MO.getReg().isPhysical())
          continue;
        MCRegister R = MO.getReg().asMCReg();
        if (isConstZeroReg(R))
          continue;
        AbsorbedWrittenRegs.insert(R);
        if (IsIntCmp && IA64::PRRegClass.contains(R))
          AbsorbedIntPredWritten.insert(R);
      }
      if (ScanIt->isCall() || isDirectUncondBrRet(*ScanIt)) {
        ++ScanIt;
        if (ScanIt != MBB->end() && ScanIt->getOpcode() == IA64::STOP)
          StoppedAtExplicitStop = true;
        break;
      }
    }

    // If any absorbed branch/return is followed by a non-absorbable
    // instruction, roll back trailing terminators so we never split inside
    // terminators.
    bool ReachedGroupEnd = StoppedAtExplicitStop || (ScanIt == MBB->end());
    if (!ReachedGroupEnd) {
      auto &TailOps = Chain.back().MidOps;
      while (!TailOps.empty() && TailOps.back()->isTerminator()) {
        ScanIt = TailOps.back()->getIterator();
        TailOps.pop_back();
      }
    }

    auto SplitPoint = StoppedAtExplicitStop ? std::next(ScanIt) : ScanIt;
    bool HasTail = hasRealInstFrom(SplitPoint, MBB->end());

    // Determine whether Case 2 (no split needed, absorbed through end of MBB)
    // has a valid resume/branch/return destination.
    auto &AbsTailRef = Chain.back().MidOps;
    bool AbsorbedEndsWithUncondExit =
        !AbsTailRef.empty() &&
        (isDirectUncondMbbBranch(*AbsTailRef.back()) ||
         isDirectUncondBrRet(*AbsTailRef.back()));
    MachineBasicBlock *FallthroughBB = nullptr;
    if (!HasTail && !AbsorbedEndsWithUncondExit) {
      auto NextIt = std::next(MBB->getIterator());
      if (NextIt != MF.end() && MBB->isSuccessor(&*NextIt))
        FallthroughBB = &*NextIt;
      else {
        // Rare defensive fallback: no valid fallthrough block (e.g. unreachable
        // tail or noreturn call). Stop absorbing and fall back to K=1 or inline.
        Chain.resize(1);
        Chain[0].MidOps.clear();
        ScanIt = std::next(FirstChkIt);
        StoppedAtExplicitStop =
            (ScanIt != MBB->end() && ScanIt->getOpcode() == IA64::STOP);
        SplitPoint = StoppedAtExplicitStop ? std::next(ScanIt) : ScanIt;
        HasTail = hasRealInstFrom(SplitPoint, MBB->end());
        if (!HasTail) {
          materializeInlineRecovery(*MBB, *FirstChkIt, TII, IA64MFI);
          Changed = true;
          for (const MachineInstr &RemMI : *MBB) {
            if (isPseudoChkS(RemMI.getOpcode())) {
              Worklist.push_back(MBB);
              break;
            }
          }
          continue;
        }
      }
    }

    const unsigned K = static_cast<unsigned>(Chain.size());
    const DebugLoc GroupDL = Chain[0].DL;
    MachineBasicBlock *ResumeBB = nullptr;
    if (HasTail) {
      // Split MBB right after the absorbed stop group into ResumeBB (placed
      // immediately after MBB so hot execution falls through with 0 branches).
      if (!StoppedAtExplicitStop)
        BuildMI(*MBB, SplitPoint, GroupDL, TII.get(IA64::STOP));

      ResumeBB = MF.CreateMachineBasicBlock(MBB->getBasicBlock());
      MF.insert(std::next(MBB->getIterator()), ResumeBB);
      ResumeBB->splice(ResumeBB->end(), MBB, SplitPoint, MBB->end());
      ResumeBB->transferSuccessorsAndUpdatePHIs(MBB);
      if (InOutsideFrame)
        OutsideFrameMBBs.insert(ResumeBB);

      MBB->addSuccessor(ResumeBB, BranchProbability::getOne());

      for (const MachineInstr &RMI : *ResumeBB) {
        if (isPseudoChkS(RMI.getOpcode())) {
          Worklist.push_back(ResumeBB);
          break;
        }
      }
    }

    MachineBasicBlock *ExitTarget = HasTail ? ResumeBB : FallthroughBB;
    const SmallVectorImpl<MachineInstr *> &AbsTail = Chain.back().MidOps;

    auto createColdRecBlock = [&]() -> MachineBasicBlock * {
      MachineBasicBlock *BB = MF.CreateMachineBasicBlock();
      MF.push_back(BB);
      BB->setLabelMustBeEmitted();
      if (InOutsideFrame) {
        if (IA64MFI)
          IA64MFI->addOutsideFrameRecMBB(BB);
      } else if (!MultiplePrologues) {
        ColdRecBBs.push_back(BB);
      }
      return BB;
    };

    auto cloneOpsIntoBB = [&](MachineBasicBlock *BB,
                              ArrayRef<MachineInstr *> Ops) -> bool {
      bool SawTerm = false;
      for (MachineInstr *AbsMI : Ops) {
        MachineInstr *Cloned = MF.CloneMachineInstr(AbsMI);
        clearKillAndDeadFlags(*Cloned);
        BB->push_back(Cloned);
        if (Cloned->isTerminator())
          SawTerm = true;
        if (Cloned->isBranch() && Cloned->getNumOperands() >= 1 &&
            Cloned->getOperand(0).isMBB()) {
          MachineBasicBlock *Tgt = Cloned->getOperand(0).getMBB();
          if (!BB->isSuccessor(Tgt))
            BB->addSuccessor(Tgt);
        }
      }
      return SawTerm;
    };

    auto emitTailAndExit = [&](MachineBasicBlock *BB, const DebugLoc &DL) {
      bool TailHasTerm = cloneOpsIntoBB(BB, AbsTail);
      if (HasTail) {
        if (!AbsTail.empty())
          BuildMI(BB, DL, TII.get(IA64::STOP));
        BuildMI(BB, DL, TII.get(IA64::BR_UNCOND_SPTK_FEW)).addMBB(ResumeBB);
        if (!BB->isSuccessor(ResumeBB))
          BB->addSuccessor(ResumeBB, BranchProbability::getOne());
      } else if (!AbsorbedEndsWithUncondExit) {
        assert(FallthroughBB && "Expected valid fallthrough block");
        if (!AbsTail.empty() && !TailHasTerm)
          BuildMI(BB, DL, TII.get(IA64::STOP));
        BuildMI(BB, DL, TII.get(IA64::BR_UNCOND_SPTK_FEW))
            .addMBB(FallthroughBB);
        if (!BB->isSuccessor(FallthroughBB))
          BB->addSuccessor(FallthroughBB);
      }
    };

    unsigned TotalAbsorbed = 0;
    for (const ChainElem &E : Chain)
      TotalAbsorbed += static_cast<unsigned>(E.MidOps.size());

    if (K == 1) {
      MachineBasicBlock *RecBB = createColdRecBlock();
      emitRecoveryLoad(*RecBB, RecBB->end(), Chain[0].DL, IA64::P0,
                       *Chain[0].ChkMI, TII, IA64MFI);
      BuildMI(RecBB, Chain[0].DL, TII.get(IA64::STOP));
      emitTailAndExit(RecBB, Chain[0].DL);

      BuildMI(*MBB, *Chain[0].ChkMI, Chain[0].DL, TII.get(Chain[0].RealChkOpc))
          .addReg(Chain[0].ChkReg)
          .addMBB(RecBB)
          .addReg(Chain[0].QP);
      Chain[0].ChkMI->eraseFromParent();

      if (ResumeBB) {
        recomputeLiveIns(*ResumeBB);
        recomputeLivenessFlags(*ResumeBB);
      }
      recomputeLiveIns(*RecBB);
      recomputeLivenessFlags(*RecBB);
      recomputeLivenessFlags(*MBB);

      ++NumRecoveryBlocksEmitted;
    } else {
      // Linear O(K) recovery chain for K >= 2 co-issued checks:
      // Layout order (strictly preserved across cold section splitting):
      //   Rec[0] -> (Check[2] -> ... -> Check[K-1] ->) [TailBB] ,
      //   Rec[1], Rec[2], ..., Rec[K-1]
      // - Rec[0]: reload(C_0) ;; [Mid_0 ;;] chk.s C_1, Rec[1] ;; [Mid_1 ;;]
      //           (falls through to Check[2] / TailBB, or br ExitTarget)
      // - Check[j] (j = 2..K-1): chk.s C_j, Rec[j] ;; [Mid_j ;;]
      //           (falls through to Check[j+1] / TailBB, or br ExitTarget)
      // - TailBB (if !AbsTail.empty()): AbsTail ;; [br ExitTarget]
      // - Rec[i] (i = 1..K-1): reload(C_i) ;; [Mid_i ;;] br Check[i+1]/TailBB
      // Total cold chk.s = K - 1; total AbsTail copies = 1.
      const bool NeedTailBB = !AbsTail.empty();

      SmallVector<MachineBasicBlock *, 6> RecBBs(K, nullptr);
      SmallVector<MachineBasicBlock *, 6> CheckBBs(K, nullptr);
      MachineBasicBlock *TailBB = nullptr;

      RecBBs[0] = createColdRecBlock();
      for (unsigned J = 2; J < K; ++J)
        CheckBBs[J] = createColdRecBlock();
      if (NeedTailBB)
        TailBB = createColdRecBlock();
      for (unsigned I = 1; I < K; ++I)
        RecBBs[I] = createColdRecBlock();

      // Populate Rec[0] (reloads C_0, runs Mid_0, checks C_1 -> Rec[1],
      // runs Mid_1 if K >= 3, then falls through to Check[2]/TailBB or exits).
      {
        MachineBasicBlock *BB = RecBBs[0];
        emitRecoveryLoad(*BB, BB->end(), Chain[0].DL, IA64::P0, *Chain[0].ChkMI,
                         TII, IA64MFI);
        BuildMI(BB, Chain[0].DL, TII.get(IA64::STOP));
        if (!Chain[0].MidOps.empty()) {
          cloneOpsIntoBB(BB, Chain[0].MidOps);
          BuildMI(BB, Chain[0].DL, TII.get(IA64::STOP));
        }
        unsigned ColdChk1Opc = Chain[1].IsFP ? IA64::CHK_S_FP : IA64::CHK_S_M;
        BuildMI(BB, Chain[1].DL, TII.get(ColdChk1Opc))
            .addReg(Chain[1].ChkReg)
            .addMBB(RecBBs[1])
            .addReg(Chain[1].QP);
        BuildMI(BB, Chain[1].DL, TII.get(IA64::STOP));
        if (K >= 3 && !Chain[1].MidOps.empty()) {
          cloneOpsIntoBB(BB, Chain[1].MidOps);
          BuildMI(BB, Chain[1].DL, TII.get(IA64::STOP));
        }
        if (K >= 3) {
          BB->addSuccessor(CheckBBs[2], BranchProbability::getOne());
        } else if (NeedTailBB) {
          BB->addSuccessor(TailBB, BranchProbability::getOne());
        } else {
          assert(ExitTarget && "Expected exit target when AbsTail is empty");
          BuildMI(BB, Chain[1].DL, TII.get(IA64::BR_UNCOND_SPTK_FEW))
              .addMBB(ExitTarget);
          BB->addSuccessor(ExitTarget, BranchProbability::getOne());
        }
      }

      // Populate Check[j] for j = 2..K-1.
      for (unsigned J = 2; J < K; ++J) {
        MachineBasicBlock *BB = CheckBBs[J];
        unsigned ColdChkOpc = Chain[J].IsFP ? IA64::CHK_S_FP : IA64::CHK_S_M;
        BuildMI(BB, Chain[J].DL, TII.get(ColdChkOpc))
            .addReg(Chain[J].ChkReg)
            .addMBB(RecBBs[J])
            .addReg(Chain[J].QP);
        BuildMI(BB, Chain[J].DL, TII.get(IA64::STOP));
        if (J + 1 < K && !Chain[J].MidOps.empty()) {
          cloneOpsIntoBB(BB, Chain[J].MidOps);
          BuildMI(BB, Chain[J].DL, TII.get(IA64::STOP));
        }
        if (J + 1 < K) {
          BB->addSuccessor(CheckBBs[J + 1], BranchProbability::getOne());
        } else if (NeedTailBB) {
          BB->addSuccessor(TailBB, BranchProbability::getOne());
        } else {
          assert(ExitTarget && "Expected exit target when AbsTail is empty");
          BuildMI(BB, Chain[J].DL, TII.get(IA64::BR_UNCOND_SPTK_FEW))
              .addMBB(ExitTarget);
          BB->addSuccessor(ExitTarget, BranchProbability::getOne());
        }
      }

      // Populate shared TailBB (single copy of AbsTail + exit branch).
      if (NeedTailBB)
        emitTailAndExit(TailBB, Chain.back().DL);

      // Populate Rec[i] for i = 1..K-1.
      for (unsigned I = 1; I < K; ++I) {
        MachineBasicBlock *BB = RecBBs[I];
        emitRecoveryLoad(*BB, BB->end(), Chain[I].DL, IA64::P0, *Chain[I].ChkMI,
                         TII, IA64MFI);
        BuildMI(BB, Chain[I].DL, TII.get(IA64::STOP));
        if (I + 1 < K && !Chain[I].MidOps.empty()) {
          cloneOpsIntoBB(BB, Chain[I].MidOps);
          BuildMI(BB, Chain[I].DL, TII.get(IA64::STOP));
        }
        MachineBasicBlock *NextTgt =
            (I + 1 < K) ? CheckBBs[I + 1] : (NeedTailBB ? TailBB : ExitTarget);
        assert(NextTgt && "Expected valid continuation target for Rec[i]");
        BuildMI(BB, Chain[I].DL, TII.get(IA64::BR_UNCOND_SPTK_FEW))
            .addMBB(NextTgt);
        BB->addSuccessor(NextTgt, BranchProbability::getOne());
      }

      // Replace all K PSEUDO_CHK_S_* in MBB with real CHK_S_M / CHK_S_I /
      // CHK_S_FP targeting RecBBs[0..K-1].
      for (unsigned I = 0; I < K; ++I) {
        BuildMI(*MBB, *Chain[I].ChkMI, Chain[I].DL,
                TII.get(Chain[I].RealChkOpc))
            .addReg(Chain[I].ChkReg)
            .addMBB(RecBBs[I])
            .addReg(Chain[I].QP);
        Chain[I].ChkMI->eraseFromParent();
      }

      // Recompute live-ins strictly in reverse CFG order (ResumeBB -> TailBB ->
      // Rec/Check[K-1] down to Rec[0] -> MBB) so MachineVerifier passes.
      if (ResumeBB) {
        recomputeLiveIns(*ResumeBB);
        recomputeLivenessFlags(*ResumeBB);
      }
      if (TailBB) {
        recomputeLiveIns(*TailBB);
        recomputeLivenessFlags(*TailBB);
      }
      for (unsigned I = K - 1; I >= 2; --I) {
        recomputeLiveIns(*RecBBs[I]);
        recomputeLivenessFlags(*RecBBs[I]);
        recomputeLiveIns(*CheckBBs[I]);
        recomputeLivenessFlags(*CheckBBs[I]);
      }
      recomputeLiveIns(*RecBBs[1]);
      recomputeLivenessFlags(*RecBBs[1]);
      recomputeLiveIns(*RecBBs[0]);
      recomputeLivenessFlags(*RecBBs[0]);
      recomputeLivenessFlags(*MBB);

      NumRecoveryBlocksEmitted += K;
    }

    // Re-queue MBB if another PSEUDO_CHK_S_* remains in a later stop group.
    for (const MachineInstr &RemMI : *MBB) {
      if (isPseudoChkS(RemMI.getOpcode())) {
        Worklist.push_back(MBB);
        break;
      }
    }

    NumSameGroupConsumersAbsorbed += TotalAbsorbed;
    Changed = true;
  }

  // Place all ColdRecBBs contiguously at the tail of MF (after hot blocks and
  // any InlineRecBBs), then assign ColdRecBBs to `.text$zy` (WinCOFF) or
  // `.text.split.<fn>` (ELF) when eligible.
  if (!ColdRecBBs.empty() &&
      isEligibleForColdSectionSplit(MF, MultiplePrologues)) {
    for (MachineBasicBlock *RecBB : ColdRecBBs)
      MF.splice(MF.end(), RecBB);
    ColdRecBBs.front()->setAlignment(Align(16));
    for (MachineBasicBlock *RecBB : ColdRecBBs) {
      RecBB->setSectionID(MBBSectionID::ColdSectionID);
      ++NumColdRecoveryBlocksSplit;
    }
    MF.setBBSectionsType(BasicBlockSection::Preset);
    MF.assignBeginEndSections();
  }

  return Changed;
}

//===----------------------------------------------------------------------===//
// Legacy Pass Manager Wrappers
//===----------------------------------------------------------------------===//

class IA64ControlSpecLegacy : public MachineFunctionPass {
public:
  static char ID;

  IA64ControlSpecLegacy() : MachineFunctionPass(ID) {
    initializeIA64ControlSpecLegacyPass(*PassRegistry::getPassRegistry());
  }

  StringRef getPassName() const override {
    return "IA-64 hardware control speculation pass";
  }

  MachineFunctionProperties getRequiredProperties() const override {
    return MachineFunctionProperties().setNoVRegs();
  }

  bool runOnMachineFunction(MachineFunction &MF) override {
    return runIA64ControlSpec(MF);
  }
};

class IA64EmitRecoveryBlocksLegacy : public MachineFunctionPass {
public:
  static char ID;

  IA64EmitRecoveryBlocksLegacy() : MachineFunctionPass(ID) {
    initializeIA64EmitRecoveryBlocksLegacyPass(
        *PassRegistry::getPassRegistry());
  }

  StringRef getPassName() const override {
    return "IA-64 control speculation recovery block emission pass";
  }

  MachineFunctionProperties getRequiredProperties() const override {
    return MachineFunctionProperties().setNoVRegs();
  }

  bool runOnMachineFunction(MachineFunction &MF) override {
    return runIA64EmitRecoveryBlocks(MF);
  }
};

} // end anonymous namespace

char IA64ControlSpecLegacy::ID = 0;
char IA64EmitRecoveryBlocksLegacy::ID = 0;

INITIALIZE_PASS(IA64ControlSpecLegacy, "ia64-control-spec",
                "IA-64 hardware control speculation pass", false, false)

INITIALIZE_PASS(IA64EmitRecoveryBlocksLegacy, "ia64-emit-recovery-blocks",
                "IA-64 control speculation recovery block emission pass", false,
                false)

FunctionPass *llvm::createIA64ControlSpecPass() {
  return new IA64ControlSpecLegacy();
}

FunctionPass *llvm::createIA64EmitRecoveryBlocksPass() {
  return new IA64EmitRecoveryBlocksLegacy();
}

std::unique_ptr<ScheduleDAGMutation>
IA64Subtarget::createSpecCheckDAGMutation() {
  return std::make_unique<IA64SpecCheckDAGMutation>();
}

PreservedAnalyses
IA64ControlSpecPass::run(MachineFunction &MF,
                         MachineFunctionAnalysisManager &MFAM) {
  MFPropsModifier _(*this, MF);
  if (!runIA64ControlSpec(MF))
    return PreservedAnalyses::all();
  auto PA = getMachineFunctionPassPreservedAnalyses();
  PA.preserveSet<CFGAnalyses>();
  return PA;
}

PreservedAnalyses
IA64EmitRecoveryBlocksPass::run(MachineFunction &MF,
                                MachineFunctionAnalysisManager &MFAM) {
  MFPropsModifier _(*this, MF);
  if (!runIA64EmitRecoveryBlocks(MF))
    return PreservedAnalyses::all();
  return PreservedAnalyses::none();
}
