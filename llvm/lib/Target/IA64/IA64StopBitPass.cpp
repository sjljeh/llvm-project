//===-- IA64StopBitPass.cpp - IA-64 EPIC Stop-Bit Insertion Pass ----------===//
//
// Part of the LLVM Project, under the Apache License v2.0 with LLVM Exceptions.
// See https://llvm.org/LICENSE.txt for license information.
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
//
//===----------------------------------------------------------------------===//
//
// Post-RA pre-emit pass that enforces Intel Itanium (IA-64) instruction-group
// architectural legality by inserting explicit IA64::STOP (`;;`) markers using
// the shared clean-room IA64MCChecker dependency-violation engine.
//
// Supports both Legacy Pass Manager and LLVM 24 New Pass Manager (NPM).
//
//===----------------------------------------------------------------------===//

#include "IA64.h"
#include "IA64InstrInfo.h"
#include "IA64MCInstLower.h"
#include "IA64MachineFunctionInfo.h"
#include "IA64Subtarget.h"
#include "MCTargetDesc/IA64BaseInfo.h"
#include "MCTargetDesc/IA64MCChecker.h"
#include "llvm/ADT/DenseMap.h"
#include "llvm/ADT/SmallPtrSet.h"
#include "llvm/ADT/SmallVector.h"
#include "llvm/ADT/Statistic.h"
#include "llvm/CodeGen/MFPropsModifier.h"
#include "llvm/CodeGen/MachineBasicBlock.h"
#include "llvm/CodeGen/MachineFunction.h"
#include "llvm/CodeGen/MachineFunctionPass.h"
#include "llvm/CodeGen/MachineInstrBuilder.h"
#include "llvm/CodeGen/MachinePassManager.h"
#include "llvm/CodeGen/MachineRegisterInfo.h"
#include "llvm/IR/InlineAsm.h"
#include "llvm/MC/MCInst.h"
#include "llvm/PassRegistry.h"
#include <string>

#define DEBUG_TYPE "ia64-stop-bits"

STATISTIC(NumStopBitsInserted, "Number of IA-64 stop bits inserted");
STATISTIC(NumMutexCoIssues,
          "Number of mutex-predicated WAW/RAW hazards co-issued without stop bits");
STATISTIC(NumLinearFTMerged,
          "Number of linear non-branch fallthrough MBB pairs coalesced");
STATISTIC(NumGPRestoresSunk,
          "Number of standalone trailing GP restores sunk into successor Cycle 0");

using namespace llvm;

static bool isNonRealSkipInstr(const MachineInstr &MI) {
  return MI.isDebugInstr() || MI.isPosition() || MI.isImplicitDef() ||
         MI.isKill() || MI.isCFIInstruction() || MI.isMetaInstruction() ||
         MI.isTransient() || MI.isBundle();
}

/// Return true if \p MI is a predicated direct Format B1 conditional branch
/// (`(p) br.cond.* target25` with `p != p0`), which may legally co-issue with
/// a following direct B1 branch in an `.mbb` multi-way branch bundle on
/// Itanium 2 / Montecito / Tukwila / Poulson when no DV exists.
static bool isPredicatedDirectCondB1Branch(const MachineInstr &MI) {
  switch (MI.getOpcode()) {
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
    return MI.getNumOperands() >= 2 && MI.getOperand(1).isReg() &&
           MI.getOperand(1).getReg() != IA64::P0;
  default:
    return false;
  }
}

static bool isChkAOpcode(unsigned Opc) {
  switch (Opc) {
  case IA64::CHK_A_NC_R:
  case IA64::CHK_A_CLR_R:
  case IA64::CHK_A_NC_F:
  case IA64::CHK_A_CLR_F:
    return true;
  default:
    return false;
  }
}

/// Return true if \p MI is an advanced load (`ld*.a`, `ld*.sa`, `ldf*.a`,
/// `ldf*.sa`, `ldfp*.a`, `ldfp*.sa`) that allocates an ALAT entry.
static bool isAdvancedLoadInstr(const MachineInstr &MI) {
  if (!MI.mayLoad() || MI.mayStore())
    return false;
  const uint64_t TS = MI.getDesc().TSFlags;
  if (IA64::getUnitKind(TS) != IA64::UnitM || IA64::isCheckLoad(TS))
    return false;
  switch (MI.getOpcode()) {
  case IA64::LD1_A:
  case IA64::LD1_A_NT1:
  case IA64::LD1_A_NTA:
  case IA64::LD1_A_REG:
  case IA64::LD1_A_NT1_REG:
  case IA64::LD1_A_NTA_REG:
  case IA64::LD1_A_IMM:
  case IA64::LD1_A_NT1_IMM:
  case IA64::LD1_A_NTA_IMM:
  case IA64::LD2_A:
  case IA64::LD2_A_NT1:
  case IA64::LD2_A_NTA:
  case IA64::LD2_A_REG:
  case IA64::LD2_A_NT1_REG:
  case IA64::LD2_A_NTA_REG:
  case IA64::LD2_A_IMM:
  case IA64::LD2_A_NT1_IMM:
  case IA64::LD2_A_NTA_IMM:
  case IA64::LD4_A:
  case IA64::LD4_A_NT1:
  case IA64::LD4_A_NTA:
  case IA64::LD4_A_REG:
  case IA64::LD4_A_NT1_REG:
  case IA64::LD4_A_NTA_REG:
  case IA64::LD4_A_IMM:
  case IA64::LD4_A_NT1_IMM:
  case IA64::LD4_A_NTA_IMM:
  case IA64::LD8_A:
  case IA64::LD8_A_NT1:
  case IA64::LD8_A_NTA:
  case IA64::LD8_A_REG:
  case IA64::LD8_A_NT1_REG:
  case IA64::LD8_A_NTA_REG:
  case IA64::LD8_A_IMM:
  case IA64::LD8_A_NT1_IMM:
  case IA64::LD8_A_NTA_IMM:
  case IA64::LD1_SA:
  case IA64::LD1_SA_NT1:
  case IA64::LD1_SA_NTA:
  case IA64::LD1_SA_REG:
  case IA64::LD1_SA_NT1_REG:
  case IA64::LD1_SA_NTA_REG:
  case IA64::LD1_SA_IMM:
  case IA64::LD1_SA_NT1_IMM:
  case IA64::LD1_SA_NTA_IMM:
  case IA64::LD2_SA:
  case IA64::LD2_SA_NT1:
  case IA64::LD2_SA_NTA:
  case IA64::LD2_SA_REG:
  case IA64::LD2_SA_NT1_REG:
  case IA64::LD2_SA_NTA_REG:
  case IA64::LD2_SA_IMM:
  case IA64::LD2_SA_NT1_IMM:
  case IA64::LD2_SA_NTA_IMM:
  case IA64::LD4_SA:
  case IA64::LD4_SA_NT1:
  case IA64::LD4_SA_NTA:
  case IA64::LD4_SA_REG:
  case IA64::LD4_SA_NT1_REG:
  case IA64::LD4_SA_NTA_REG:
  case IA64::LD4_SA_IMM:
  case IA64::LD4_SA_NT1_IMM:
  case IA64::LD4_SA_NTA_IMM:
  case IA64::LD8_SA:
  case IA64::LD8_SA_NT1:
  case IA64::LD8_SA_NTA:
  case IA64::LD8_SA_REG:
  case IA64::LD8_SA_NT1_REG:
  case IA64::LD8_SA_NTA_REG:
  case IA64::LD8_SA_IMM:
  case IA64::LD8_SA_NT1_IMM:
  case IA64::LD8_SA_NTA_IMM:
  case IA64::LDFE_A:
  case IA64::LDFE_A_NT1:
  case IA64::LDFE_A_NTA:
  case IA64::LDFE_A_REG:
  case IA64::LDFE_A_NT1_REG:
  case IA64::LDFE_A_NTA_REG:
  case IA64::LDFE_A_IMM:
  case IA64::LDFE_A_NT1_IMM:
  case IA64::LDFE_A_NTA_IMM:
  case IA64::LDF8_A:
  case IA64::LDF8_A_NT1:
  case IA64::LDF8_A_NTA:
  case IA64::LDF8_A_REG:
  case IA64::LDF8_A_NT1_REG:
  case IA64::LDF8_A_NTA_REG:
  case IA64::LDF8_A_IMM:
  case IA64::LDF8_A_NT1_IMM:
  case IA64::LDF8_A_NTA_IMM:
  case IA64::LDFS_A:
  case IA64::LDFS_A_NT1:
  case IA64::LDFS_A_NTA:
  case IA64::LDFS_A_REG:
  case IA64::LDFS_A_NT1_REG:
  case IA64::LDFS_A_NTA_REG:
  case IA64::LDFS_A_IMM:
  case IA64::LDFS_A_NT1_IMM:
  case IA64::LDFS_A_NTA_IMM:
  case IA64::LDFD_A:
  case IA64::LDFD_A_NT1:
  case IA64::LDFD_A_NTA:
  case IA64::LDFD_A_REG:
  case IA64::LDFD_A_NT1_REG:
  case IA64::LDFD_A_NTA_REG:
  case IA64::LDFD_A_IMM:
  case IA64::LDFD_A_NT1_IMM:
  case IA64::LDFD_A_NTA_IMM:
  case IA64::LDFE_SA:
  case IA64::LDFE_SA_NT1:
  case IA64::LDFE_SA_NTA:
  case IA64::LDFE_SA_REG:
  case IA64::LDFE_SA_NT1_REG:
  case IA64::LDFE_SA_NTA_REG:
  case IA64::LDFE_SA_IMM:
  case IA64::LDFE_SA_NT1_IMM:
  case IA64::LDFE_SA_NTA_IMM:
  case IA64::LDF8_SA:
  case IA64::LDF8_SA_NT1:
  case IA64::LDF8_SA_NTA:
  case IA64::LDF8_SA_REG:
  case IA64::LDF8_SA_NT1_REG:
  case IA64::LDF8_SA_NTA_REG:
  case IA64::LDF8_SA_IMM:
  case IA64::LDF8_SA_NT1_IMM:
  case IA64::LDF8_SA_NTA_IMM:
  case IA64::LDFS_SA:
  case IA64::LDFS_SA_NT1:
  case IA64::LDFS_SA_NTA:
  case IA64::LDFS_SA_REG:
  case IA64::LDFS_SA_NT1_REG:
  case IA64::LDFS_SA_NTA_REG:
  case IA64::LDFS_SA_IMM:
  case IA64::LDFS_SA_NT1_IMM:
  case IA64::LDFS_SA_NTA_IMM:
  case IA64::LDFD_SA:
  case IA64::LDFD_SA_NT1:
  case IA64::LDFD_SA_NTA:
  case IA64::LDFD_SA_REG:
  case IA64::LDFD_SA_NT1_REG:
  case IA64::LDFD_SA_NTA_REG:
  case IA64::LDFD_SA_IMM:
  case IA64::LDFD_SA_NT1_IMM:
  case IA64::LDFD_SA_NTA_IMM:
  case IA64::LDFP8_A:
  case IA64::LDFP8_A_NT1:
  case IA64::LDFP8_A_NTA:
  case IA64::LDFP8_A_INC:
  case IA64::LDFP8_A_NT1_INC:
  case IA64::LDFP8_A_NTA_INC:
  case IA64::LDFPS_A:
  case IA64::LDFPS_A_NT1:
  case IA64::LDFPS_A_NTA:
  case IA64::LDFPS_A_INC:
  case IA64::LDFPS_A_NT1_INC:
  case IA64::LDFPS_A_NTA_INC:
  case IA64::LDFPD_A:
  case IA64::LDFPD_A_NT1:
  case IA64::LDFPD_A_NTA:
  case IA64::LDFPD_A_INC:
  case IA64::LDFPD_A_NT1_INC:
  case IA64::LDFPD_A_NTA_INC:
  case IA64::LDFP8_SA:
  case IA64::LDFP8_SA_NT1:
  case IA64::LDFP8_SA_NTA:
  case IA64::LDFP8_SA_INC:
  case IA64::LDFP8_SA_NT1_INC:
  case IA64::LDFP8_SA_NTA_INC:
  case IA64::LDFPS_SA:
  case IA64::LDFPS_SA_NT1:
  case IA64::LDFPS_SA_NTA:
  case IA64::LDFPS_SA_INC:
  case IA64::LDFPS_SA_NT1_INC:
  case IA64::LDFPS_SA_NTA_INC:
  case IA64::LDFPD_SA:
  case IA64::LDFPD_SA_NT1:
  case IA64::LDFPD_SA_NTA:
  case IA64::LDFPD_SA_INC:
  case IA64::LDFPD_SA_NT1_INC:
  case IA64::LDFPD_SA_NTA_INC:
    return true;
  default:
    return false;
  }
}

/// Coalesce strictly linear non-branch fallthrough MBB pairs (`MBB_A -> MBB_B`)
/// before stop-bit insertion so cross-BB fallthroughs share instruction groups
/// without artificial MBB-end stop bits, while strictly preserving labels,
/// sections, alignment, EH pads, CFI, and SCRA shrink-wrap unwind states.
static bool mergeLinearFallthroughMBBs(MachineFunction &MF, bool &CFGChanged) {
  if (MF.size() < 2 || MF.hasEHFunclets())
    return false;

  const IA64MachineFunctionInfo *IA64MFI =
      MF.getInfo<IA64MachineFunctionInfo>();
  bool Changed = false;

  for (auto ItA = MF.begin(); ItA != MF.end();) {
    auto ItB = std::next(ItA);
    if (ItB == MF.end())
      break;
    MachineBasicBlock &MBB_A = *ItA;
    MachineBasicBlock &MBB_B = *ItB;

    if (MBB_A.succ_size() != 1 || *MBB_A.succ_begin() != &MBB_B ||
        MBB_B.pred_size() != 1 || *MBB_B.pred_begin() != &MBB_A ||
        MBB_B.hasAddressTaken() || MBB_B.isIRBlockAddressTaken() ||
        MBB_B.hasLabelMustBeEmitted() || MBB_B.isEHPad() ||
        MBB_B.isEHFuncletEntry() || MBB_B.isEHScopeEntry() ||
        MBB_B.isInlineAsmBrIndirectTarget() || MBB_B.isBeginSection() ||
        MBB_A.isEndSection() || MBB_A.getSectionID() != MBB_B.getSectionID() ||
        MBB_B.getAlignment() > Align(16)) {
      ++ItA;
      continue;
    }

    if (IA64MFI && IA64MFI->getOutsideFrameRecMBBs().count(&MBB_A) !=
                       IA64MFI->getOutsideFrameRecMBBs().count(&MBB_B)) {
      ++ItA;
      continue;
    }

    bool SafeA = true;
    bool AHasFrameSetup = false;
    for (const MachineInstr &MI : MBB_A) {
      if (MI.isTerminator() || MI.isBranch() || MI.isReturn() ||
          MI.isEHLabel() || MI.isGCLabel() || MI.isCFIInstruction() ||
          MI.getOpcode() == TargetOpcode::INLINEASM_BR ||
          MI.getFlag(MachineInstr::FrameDestroy)) {
        SafeA = false;
        break;
      }
      if (MI.getFlag(MachineInstr::FrameSetup))
        AHasFrameSetup = true;
    }
    if (!SafeA) {
      ++ItA;
      continue;
    }

    bool SafeB = true;
    bool BHasFrameDestroy = false;
    for (const MachineInstr &MI : MBB_B) {
      if (MI.getFlag(MachineInstr::FrameSetup) || MI.isEHLabel() ||
          MI.isGCLabel() || MI.isCFIInstruction()) {
        SafeB = false;
        break;
      }
      if (MI.getFlag(MachineInstr::FrameDestroy))
        BHasFrameDestroy = true;
    }
    if (!SafeB || (AHasFrameSetup && BHasFrameDestroy)) {
      ++ItA;
      continue;
    }

    MBB_A.splice(MBB_A.end(), &MBB_B, MBB_B.begin(), MBB_B.end());
    MBB_A.removeSuccessor(&MBB_B);
    MBB_A.transferSuccessors(&MBB_B);
    if (MBB_B.isEndSection())
      MBB_A.setIsEndSection(true);
    MBB_B.eraseFromParent();
    CFGChanged = true;
    Changed = true;
    ++NumLinearFTMerged;
    // Stay on ItA to coalesce chained linear fallthroughs A -> B -> C
    // (unless MBB_A now ends the section, in which case next iteration skips).
  }

  return Changed;
}

static bool isUnpredGPRestoreInstr(const MachineInstr &MI,
                                   MCRegister SaveGpReg) {
  return MI.getOpcode() == IA64::ADDS &&
         !MI.getFlag(MachineInstr::FrameSetup) &&
         !MI.getFlag(MachineInstr::FrameDestroy) && MI.getNumOperands() >= 4 &&
         MI.getOperand(0).isReg() && MI.getOperand(0).isDef() &&
         MI.getOperand(0).getReg() == IA64::R1 && MI.getOperand(1).isImm() &&
         MI.getOperand(1).getImm() == 0 && MI.getOperand(2).isReg() &&
         MI.getOperand(2).getReg() == SaveGpReg && MI.getOperand(3).isReg() &&
         MI.getOperand(3).getReg() == IA64::P0;
}

static bool isUnpredGPSaveInstr(const MachineInstr &MI, MCRegister SaveGpReg) {
  return MI.getOpcode() == IA64::ADDS &&
         MI.getFlag(MachineInstr::FrameSetup) && MI.getNumOperands() >= 4 &&
         MI.getOperand(0).isReg() && MI.getOperand(0).isDef() &&
         MI.getOperand(0).getReg() == SaveGpReg && MI.getOperand(1).isImm() &&
         MI.getOperand(1).getImm() == 0 && MI.getOperand(2).isReg() &&
         MI.getOperand(2).getReg() == IA64::R1 && MI.getOperand(3).isReg() &&
         MI.getOperand(3).getReg() == IA64::P0;
}

/// Sink standalone trailing `mov r1 = SaveGpReg` (after a call at the end of
/// a fallthrough block) into Cycle 0 of a merge successor block when single
/// entry-prologue GP invariance holds and Cycle 0 has free issue slots with
/// zero architectural DVs.
static bool sinkStandaloneGPRestoreToSucc(MachineFunction &MF,
                                          const IA64InstrInfo *TII,
                                          const TargetRegisterInfo *TRI) {
  if (MF.size() < 2 || MF.hasEHFunclets() ||
      MF.getFunction().hasFnAttribute(Attribute::Naked) ||
      !MF.getRegInfo().tracksLiveness())
    return false;

  const IA64MachineFunctionInfo *IA64MFI =
      MF.getInfo<IA64MachineFunctionInfo>();
  if (!IA64MFI || !IA64MFI->getUsesAlloc())
    return false;
  MCRegister SaveGpReg = IA64MFI->getSaveGpReg();
  if (!SaveGpReg.isValid())
    return false;

  // Prove function-wide GP invariance:
  //   1. Single entry prologue (no FrameSetup in non-entry MBBs).
  //   2. SaveGpReg is written exactly once (by unpredicated FrameSetup save of
  //      r1 in MF.front()) and never clobbered elsewhere.
  //   3. No inline assembly anywhere in MF.
  //   4. Every non-restore write to r1 (e.g. indirect-call plabel GP load) is
  //      consumed by a call inside the same MBB before any exit/branch.
  unsigned SaveGpDefCount = 0;
  for (const MachineBasicBlock &MBB : MF) {
    bool R1DirtyInMBB = false;
    for (const MachineInstr &MI : MBB) {
      if (MI.isDebugInstr() || MI.isMetaInstruction() || MI.isPosition())
        continue;
      if (MI.isInlineAsm())
        return false;
      if (&MBB != &MF.front() && MI.getFlag(MachineInstr::FrameSetup))
        return false;
      // Reject delayed FrameSetup (e.g. if-converted early exit preceding the
      // entry GP save) so SaveGpReg is guaranteed defined on every path leaving
      // MF.front(), including shared FrameDestroy epilogues.
      if (&MBB == &MF.front() && SaveGpDefCount == 0 &&
          (MI.isBranch() || MI.isCall() || MI.isReturn() || MI.isTerminator()))
        return false;

      bool ClobbersSaveGp = MI.modifiesRegister(SaveGpReg, TRI);
      if (!ClobbersSaveGp) {
        for (const MachineOperand &MO : MI.operands()) {
          if (MO.isRegMask() && MO.clobbersPhysReg(SaveGpReg)) {
            ClobbersSaveGp = true;
            break;
          }
        }
      }
      if (ClobbersSaveGp) {
        if (&MBB != &MF.front() || !isUnpredGPSaveInstr(MI, SaveGpReg))
          return false;
        ++SaveGpDefCount;
      }

      if (MI.isCall()) {
        R1DirtyInMBB = false;
      } else if (isUnpredGPRestoreInstr(MI, SaveGpReg)) {
        R1DirtyInMBB = false;
      } else if (MI.modifiesRegister(IA64::R1, TRI)) {
        R1DirtyInMBB = true;
      }
      if (R1DirtyInMBB && (MI.isBranch() || MI.isReturn() || MI.isTerminator()))
        return false;
    }
    if (R1DirtyInMBB)
      return false;
  }
  if (SaveGpDefCount != 1)
    return false;

  const IA64Subtarget &STI = MF.getSubtarget<IA64Subtarget>();
  const bool IsItanium1 = STI.isItanium1();

  auto findStandaloneTrailingGPRestore =
      [&](MachineBasicBlock &Pred,
          MachineBasicBlock &MergeMBB) -> MachineInstr * {
    if (Pred.succ_size() != 1 || *Pred.succ_begin() != &MergeMBB)
      return nullptr;
    if (Pred.isEndSection() || Pred.getSectionID() != MergeMBB.getSectionID())
      return nullptr;
    // Must be a pure fallthrough into MergeMBB (no trailing branch/terminator).
    auto NextIt = std::next(Pred.getIterator());
    if (NextIt == MF.end() || &*NextIt != &MergeMBB)
      return nullptr;
    MachineInstr *GPInst = nullptr;
    for (auto RI = Pred.rbegin(), RE = Pred.rend(); RI != RE; ++RI) {
      MachineInstr &MI = *RI;
      if (isNonRealSkipInstr(MI))
        continue;
      if (!GPInst) {
        if (MI.getOpcode() == IA64::STOP)
          continue;
        if (MI.isTerminator() || MI.isBranch() || MI.isReturn() ||
            !isUnpredGPRestoreInstr(MI, SaveGpReg))
          return nullptr;
        GPInst = &MI;
        continue;
      }
      // GPInst is standalone iff preceded immediately by STOP or a call.
      if (MI.getOpcode() == IA64::STOP || MI.isCall())
        return GPInst;
      return nullptr;
    }
    return GPInst;
  };

  // Find a trailing `mov r1 = SaveGpReg` on any single-successor predecessor
  // ending in an unconditional branch to MergeMBB (used when checking whether
  // every predecessor of a merge block already executes the identical GP
  // restore).
  auto findTrailingGPRestoreBeforeUncondBr =
      [&](MachineBasicBlock &Pred,
          MachineBasicBlock &MergeMBB) -> MachineInstr * {
    if (Pred.succ_size() != 1 || *Pred.succ_begin() != &MergeMBB)
      return nullptr;
    if (Pred.isEndSection() || Pred.getSectionID() != MergeMBB.getSectionID())
      return nullptr;
    bool SawUncondBr = false;
    for (auto RI = Pred.rbegin(), RE = Pred.rend(); RI != RE; ++RI) {
      MachineInstr &MI = *RI;
      if (isNonRealSkipInstr(MI) || MI.getOpcode() == IA64::STOP)
        continue;
      if (!SawUncondBr) {
        unsigned Opc = MI.getOpcode();
        if (Opc == IA64::BR_UNCOND_SPTK_FEW ||
            Opc == IA64::BR_UNCOND_SPTK_MANY) {
          SawUncondBr = true;
          continue;
        }
        return nullptr;
      }
      if (isUnpredGPRestoreInstr(MI, SaveGpReg))
        return &MI;
      return nullptr;
    }
    return nullptr;
  };

  DenseMap<const MachineBasicBlock *, unsigned> MBBOrder;
  unsigned OrderIdx = 0;
  for (const MachineBasicBlock &MBB : MF)
    MBBOrder[&MBB] = OrderIdx++;

  bool Changed = false;

  for (MachineBasicBlock &MergeMBB : MF) {
    if (MergeMBB.isEntryBlock() || MergeMBB.pred_empty() ||
        MergeMBB.isEHPad() || MergeMBB.isEHFuncletEntry() ||
        MergeMBB.isBeginSection() ||
        IA64MFI->getOutsideFrameRecMBBs().count(&MergeMBB))
      continue;

    struct PredGPInfo {
      MachineBasicBlock *Pred;
      MachineInstr *GPInst;
    };
    SmallVector<PredGPInfo, 4> StandalonePreds;
    SmallVector<PredGPInfo, 4> AllGPPreds;
    bool AllPredsHaveGP = true;
    for (MachineBasicBlock *Pred : MergeMBB.predecessors()) {
      if (Pred == &MergeMBB) {
        AllPredsHaveGP = false;
        continue;
      }
      if (MachineInstr *GPInst =
              findStandaloneTrailingGPRestore(*Pred, MergeMBB)) {
        StandalonePreds.push_back({Pred, GPInst});
        AllGPPreds.push_back({Pred, GPInst});
      } else if (MachineInstr *GPInst =
                     findTrailingGPRestoreBeforeUncondBr(*Pred, MergeMBB)) {
        AllGPPreds.push_back({Pred, GPInst});
      } else {
        AllPredsHaveGP = false;
      }
    }
    if (StandalonePreds.empty())
      continue;

    const bool SinglePred = (MergeMBB.pred_size() == 1);
    if (!AllPredsHaveGP && MergeMBB.getAlignment() >= Align(32))
      continue;

    // Avoid sinking a GP restore into a loop header unless every incoming edge
    // (including the backedge) already ends with the identical GP restore.
    unsigned MergePos = MBBOrder.lookup(&MergeMBB);
    bool HasBackedgePred = false;
    for (const MachineBasicBlock *Pred : MergeMBB.predecessors()) {
      if (MBBOrder.lookup(Pred) >= MergePos) {
        HasBackedgePred = true;
        break;
      }
    }
    if (HasBackedgePred && !AllPredsHaveGP)
      continue;

    // Verify MergeMBB's Cycle 0 has free A-slot headroom, no leading
    // labels/CFI, no FrameSetup or PlaceFirst/chk.s hazard, does not touch r1
    // or SaveGpReg, and has zero DVs with `mov r1 = SaveGpReg`.
    MCInst GpMC;
    IA64MCInstLower::lowerToTempMCInst(*StandalonePreds[0].GPInst, GpMC);
    IA64MCChecker BaseChk;
    IA64MCChecker WithGpChk;
    WithGpChk.recordInstruction(GpMC, *TII);

    unsigned Cycle0Count = 0;
    unsigned Cycle0Slots = 0;
    bool Cycle0HasCtrl = false;
    bool Cycle0HasX = false;
    bool Cycle0Safe = true;
    const unsigned MaxCycle0Ops = IsItanium1 ? 2U : 5U;
    for (const MachineInstr &MI : MergeMBB) {
      if (MI.getOpcode() == IA64::STOP)
        break;
      if (Cycle0Count == 0 && (MI.isPosition() || MI.isCFIInstruction())) {
        Cycle0Safe = false;
        break;
      }
      if (isNonRealSkipInstr(MI))
        continue;
      if (MI.isInlineAsm() || MI.isBundle() ||
          MI.getFlag(MachineInstr::FrameSetup)) {
        Cycle0Safe = false;
        break;
      }
      unsigned Opc = MI.getOpcode();
      if (Opc == IA64::PSEUDO_CHK_S_INT || Opc == IA64::PSEUDO_CHK_S_FP ||
          Opc == IA64::PSEUDO_CHK_S_CHAIN2_INT ||
          Opc == IA64::PSEUDO_CHK_S_CHAIN2_FP ||
          Opc == IA64::PSEUDO_CHK_S_GROUP_INT ||
          Opc == IA64::PSEUDO_CHK_S_GROUP_FP || Opc == IA64::CHK_S_M ||
          Opc == IA64::CHK_S_I || Opc == IA64::CHK_S_FP) {
        Cycle0Safe = false;
        break;
      }
      uint64_t TS = MI.getDesc().TSFlags;
      if (IA64::isPlaceFirst(TS) ||
          (TS & IA64::TSFlagsPlaceStopBefore) != 0) {
        if (Cycle0Count == 0)
          Cycle0Safe = false;
        break;
      }

      MCInst TmpMC;
      IA64MCInstLower::lowerToTempMCInst(MI, TmpMC);
      SmallVector<std::string, 2> Diags;
      if (BaseChk.hasInstructionsInGroup() &&
          (BaseChk.checkInstruction(TmpMC, *TII, Diags) ||
           BaseChk.requiresStopAfterPrev()))
        break;

      const bool IsDirectCall =
          MI.isCall() && !MI.isReturn() &&
          (Opc == IA64::BR_CALL_SPTK_FEW || Opc == IA64::BR_CALL_SPTK_FEW_CLR ||
           Opc == IA64::BR_CALL_SPTK_MANY ||
           Opc == IA64::BR_CALL_SPTK_MANY_CLR ||
           Opc == IA64::BR_CALL_SPNT_FEW ||
           Opc == IA64::BR_CALL_SPNT_FEW_CLR ||
           Opc == IA64::BR_CALL_SPNT_MANY ||
           Opc == IA64::BR_CALL_SPNT_MANY_CLR ||
           Opc == IA64::BR_CALL_DPTK_FEW ||
           Opc == IA64::BR_CALL_DPTK_FEW_CLR ||
           Opc == IA64::BR_CALL_DPTK_MANY ||
           Opc == IA64::BR_CALL_DPTK_MANY_CLR ||
           Opc == IA64::BR_CALL_DPNT_FEW ||
           Opc == IA64::BR_CALL_DPNT_FEW_CLR ||
           Opc == IA64::BR_CALL_DPNT_MANY ||
           Opc == IA64::BR_CALL_DPNT_MANY_CLR);
      if ((!IsDirectCall &&
           (MI.readsRegister(IA64::R1, TRI) ||
            MI.modifiesRegister(IA64::R1, TRI))) ||
          MI.modifiesRegister(SaveGpReg, TRI) ||
          WithGpChk.checkInstruction(TmpMC, *TII, Diags)) {
        Cycle0Safe = false;
        break;
      }

      BaseChk.recordInstruction(TmpMC, *TII);
      WithGpChk.recordInstruction(TmpMC, *TII);
      ++Cycle0Count;
      IA64::UnitKind U = IA64::getUnitKind(TS);
      if (U == IA64::UnitX) {
        Cycle0HasX = true;
        Cycle0Slots += 2;
      } else {
        Cycle0Slots += 1;
      }
      if (MI.isBranch() || MI.isCall() || MI.isReturn() || MI.isTerminator())
        Cycle0HasCtrl = true;

      if (Cycle0Count > MaxCycle0Ops) {
        Cycle0Safe = false;
        break;
      }

      if (Cycle0HasCtrl || IA64::isPlaceLast(TS) || IA64::isPlaceSlot2(TS) ||
          (TS & IA64::TSFlagsPlaceStopAfter) != 0)
        break;
    }

    bool ProfitableCount = false;
    if (Cycle0Safe && Cycle0Count > 0) {
      if (Cycle0Count <= 2 && Cycle0Slots <= 2) {
        ProfitableCount = true;
      } else if (!IsItanium1 && !Cycle0HasX) {
        if ((Cycle0Count == 4 || Cycle0Count == 5) && !Cycle0HasCtrl &&
            Cycle0Slots <= 5) {
          ProfitableCount = true;
        } else if (Cycle0Count == 3 && !HasBackedgePred &&
                   (SinglePred ||
                    StandalonePreds.size() == MergeMBB.pred_size()) &&
                   Cycle0Slots <= 3) {
          ProfitableCount = true;
        }
      }
    }
    if (!ProfitableCount)
      continue;

    // Verify all backward paths from MergeMBB reach MF.front() cleanly so
    // SaveGpReg live-in propagation is 100% MachineVerifier-sound.
    SmallPtrSet<MachineBasicBlock *, 16> BackwardCone;
    SmallVector<MachineBasicBlock *, 16> Worklist;
    BackwardCone.insert(&MergeMBB);
    Worklist.push_back(&MergeMBB);
    bool ReachedEntry = false;
    bool HasUnreachablePred = false;
    while (!Worklist.empty()) {
      MachineBasicBlock *Cur = Worklist.pop_back_val();
      if (Cur == &MF.front()) {
        ReachedEntry = true;
        continue;
      }
      if (Cur->pred_empty()) {
        HasUnreachablePred = true;
        break;
      }
      for (MachineBasicBlock *P : Cur->predecessors()) {
        if (BackwardCone.insert(P).second)
          Worklist.push_back(P);
      }
    }
    if (!ReachedEntry || HasUnreachablePred)
      continue;

    // Propagate SaveGpReg liveness across the backward cone and clear stale
    // kill flags on SaveGpReg.
    for (MachineBasicBlock *B : BackwardCone) {
      if (B != &MF.front() && !B->isLiveIn(SaveGpReg))
        B->addLiveIn(SaveGpReg);
      for (MachineInstr &MI : *B) {
        for (MachineOperand &MO : MI.operands()) {
          if (MO.isReg() && MO.isUse() && MO.isKill() &&
              MO.getReg() == SaveGpReg)
            MO.setIsKill(false);
        }
      }
    }

    // Move the triggering GP restore to MergeMBB.begin() and erase duplicates.
    const auto &PredsToErase = AllPredsHaveGP ? AllGPPreds : StandalonePreds;
    MachineInstr *MovedGP = PredsToErase[0].GPInst;
    MergeMBB.splice(MergeMBB.begin(), PredsToErase[0].Pred,
                    MovedGP->getIterator());
    MovedGP->clearKillInfo();
    for (unsigned I = 1, E = PredsToErase.size(); I < E; ++I)
      PredsToErase[I].GPInst->eraseFromParent();

    Changed = true;
    ++NumGPRestoresSunk;
  }

  return Changed;
}

static bool runIA64StopBitPass(MachineFunction &MF,
                               bool *OutCFGChanged = nullptr) {
  const IA64Subtarget &STI = MF.getSubtarget<IA64Subtarget>();
  const IA64InstrInfo *TII = STI.getInstrInfo();
  const TargetRegisterInfo *TRI = STI.getRegisterInfo();
  const bool IsItanium1 = STI.isItanium1();
  bool CFGChanged = false;
  bool Changed = false;

  Changed |= mergeLinearFallthroughMBBs(MF, CFGChanged);
  Changed |= sinkStandaloneGPRestoreToSucc(MF, TII, TRI);

  for (MachineBasicBlock &MBB : MF) {
    IA64MCChecker Checker;
    bool SawTerminator = false;
    bool GroupHasStore = false;
    bool GroupHasAdvLoad = false;

    auto resetGroupState = [&]() {
      Checker.resetGroup();
      GroupHasStore = false;
      GroupHasAdvLoad = false;
    };

    for (auto It = MBB.begin(), End = MBB.end(); It != End;) {
      MachineInstr &MI = *It++;

      if (MI.getOpcode() == IA64::STOP) {
        resetGroupState();
        continue;
      }

      if (isNonRealSkipInstr(MI))
        continue;

      // Inline assembly may read/write arbitrary state and contain internal
      // stop bits; honor -mvolatile-asm-stop (+volatile-asm-stop) for
      // volatile inline asm and always separate conflicting instruction groups.
      if (MI.isInlineAsm()) {
        const bool IsVolatileAsm =
            MI.hasUnmodeledSideEffects() ||
            (MI.getNumOperands() > InlineAsm::MIOp_ExtraInfo &&
             MI.getOperand(InlineAsm::MIOp_ExtraInfo).isImm() &&
             (MI.getOperand(InlineAsm::MIOp_ExtraInfo).getImm() &
              InlineAsm::Extra_HasSideEffects) != 0);
        const bool EmitVolatileStops =
            !IsVolatileAsm || STI.hasVolatileAsmStop();
        if (EmitVolatileStops && Checker.hasInstructionsInGroup() &&
            !SawTerminator) {
          BuildMI(MBB, MI, MI.getDebugLoc(), TII->get(IA64::STOP));
          Changed = true;
        }
        Checker.resetAll();
        GroupHasStore = false;
        GroupHasAdvLoad = false;
        if (MI.isTerminator()) {
          SawTerminator = true;
        } else if (EmitVolatileStops && !SawTerminator) {
          BuildMI(MBB, It, MI.getDebugLoc(), TII->get(IA64::STOP));
          Changed = true;
        }
        continue;
      }

      MCInst TmpMC;
      IA64MCInstLower::lowerToTempMCInst(MI, TmpMC);

      const uint64_t TS = MI.getDesc().TSFlags;
      const bool IsMemFence =
          (MI.getOpcode() == IA64::MF || MI.getOpcode() == IA64::MF_A);
      SmallVector<std::string, 2> Diags;
      bool UsedMutex = false;
      // Always check real architectural DVs even after SawTerminator so
      // consecutive terminators never co-issue illegally.
      bool NeedsStopBefore =
          Checker.checkInstruction(TmpMC, *TII, Diags, &UsedMutex);

      // Isolate mf / mf.a in their own instruction group so no preceding or
      // following memory operation co-issues with the memory fence.
      if (Checker.hasInstructionsInGroup() &&
          (IA64::isPlaceFirst(TS) ||
           (TS & IA64::TSFlagsPlaceStopBefore) != 0 || IsMemFence ||
           Checker.requiresStopAfterPrev())) {
        NeedsStopBefore = true;
      }

      // Itanium 1 (Merced) ALAT same-cycle restriction (Doc 245473-003):
      // never co-issue `st` + `ld.c`/`chk.a` or `ld.a` + `ld.c`/`chk.a` in the
      // same instruction group.
      if (IsItanium1 && Checker.hasInstructionsInGroup()) {
        const bool IsChkA = isChkAOpcode(MI.getOpcode());
        const bool IsChkLd = IA64::isCheckLoad(TS);
        if ((GroupHasStore && (IsChkLd || IsChkA)) ||
            (GroupHasAdvLoad && (IsChkLd || IsChkA))) {
          NeedsStopBefore = true;
        }
      }

      if (NeedsStopBefore) {
        // Never insert non-terminator IA64::STOP after the first terminator
        // (MachineVerifier rejects non-terminators after terminators);
        // IA64BundlerPass enforces DV-checked stops between terminators too.
        if (!SawTerminator) {
          BuildMI(MBB, MI, MI.getDebugLoc(), TII->get(IA64::STOP));
          ++NumStopBitsInserted;
          Changed = true;
        }
        resetGroupState();
      } else if (UsedMutex) {
        ++NumMutexCoIssues;
      }

      Checker.recordInstruction(TmpMC, *TII);
      if (MI.mayStore())
        GroupHasStore = true;
      if (isAdvancedLoadInstr(MI))
        GroupHasAdvLoad = true;

      // On Itanium 2/9100/9300/Poulson, allow a predicated direct B1
      // conditional branch to co-issue with a following direct B1 branch in
      // an `.mbb` multi-way branch bundle (guarded by DV checks above and in
      // IA64BundlerPass). Always force a stop after calls, returns, br.ia,
      // counted/modulo branches (PlaceSlot2), brl (PlaceLast), indirect
      // branches, unconditional branches, and any branch on Itanium 1.
      const bool AllowMultiWayAfter =
          !IsItanium1 && isPredicatedDirectCondB1Branch(MI) &&
          !IA64::isPlaceLast(TS) && !IA64::isPlaceSlot2(TS) && !MI.isCall() &&
          !MI.isReturn() && !MI.isIndirectBranch();

      const bool NeedsStopAfter =
          IA64::isPlaceLast(TS) || IA64::isPlaceSlot2(TS) ||
          (TS & IA64::TSFlagsPlaceStopAfter) != 0 || IsMemFence ||
          MI.isCall() || MI.isReturn() || MI.isIndirectBranch() ||
          (MI.isBranch() && !AllowMultiWayAfter);

      if (MI.isTerminator()) {
        SawTerminator = true;
        if (NeedsStopAfter)
          resetGroupState();
        if (MI.isCall())
          Checker.clearPredRelations();
      } else if (NeedsStopAfter) {
        BuildMI(MBB, It, MI.getDebugLoc(), TII->get(IA64::STOP));
        ++NumStopBitsInserted;
        resetGroupState();
        if (MI.isCall())
          Checker.clearPredRelations();
        Changed = true;
      }
    }

    // Ensure every fallthrough MBB ends with an explicit group boundary so
    // cross-MBB fallthroughs and branch targets never suffer RAW/WAW hazards.
    // (MBBs ending in terminators are closed with EndStop by IA64BundlerPass.)
    if (Checker.hasInstructionsInGroup() && !SawTerminator) {
      BuildMI(MBB, MBB.end(), DebugLoc(), TII->get(IA64::STOP));
      ++NumStopBitsInserted;
      Changed = true;
    }
  }

  if (OutCFGChanged)
    *OutCFGChanged = CFGChanged;
  return Changed;
}

namespace {

class IA64StopBitLegacy : public MachineFunctionPass {
public:
  static char ID;

  IA64StopBitLegacy() : MachineFunctionPass(ID) {
    initializeIA64StopBitLegacyPass(*PassRegistry::getPassRegistry());
  }

  StringRef getPassName() const override {
    return "IA-64 EPIC stop-bit insertion pass";
  }

  MachineFunctionProperties getRequiredProperties() const override {
    return MachineFunctionProperties().setNoVRegs();
  }

  bool runOnMachineFunction(MachineFunction &MF) override {
    return runIA64StopBitPass(MF);
  }
};

} // end anonymous namespace

char IA64StopBitLegacy::ID = 0;

INITIALIZE_PASS(IA64StopBitLegacy, "ia64-stop-bits",
                "IA-64 EPIC stop-bit insertion pass", false, false)

FunctionPass *llvm::createIA64StopBitPass() {
  return new IA64StopBitLegacy();
}

PreservedAnalyses
IA64StopBitPass::run(MachineFunction &MF,
                     MachineFunctionAnalysisManager &MFAM) {
  MFPropsModifier _(*this, MF);
  bool CFGChanged = false;
  if (!runIA64StopBitPass(MF, &CFGChanged))
    return PreservedAnalyses::all();
  if (CFGChanged)
    return PreservedAnalyses::none();
  auto PA = getMachineFunctionPassPreservedAnalyses();
  PA.preserveSet<CFGAnalyses>();
  return PA;
}
