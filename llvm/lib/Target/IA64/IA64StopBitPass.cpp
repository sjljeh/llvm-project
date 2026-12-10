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
#include "IA64Subtarget.h"
#include "MCTargetDesc/IA64BaseInfo.h"
#include "MCTargetDesc/IA64MCChecker.h"
#include "llvm/ADT/SmallVector.h"
#include "llvm/ADT/Statistic.h"
#include "llvm/CodeGen/MFPropsModifier.h"
#include "llvm/CodeGen/MachineBasicBlock.h"
#include "llvm/CodeGen/MachineFunction.h"
#include "llvm/CodeGen/MachineFunctionPass.h"
#include "llvm/CodeGen/MachineInstrBuilder.h"
#include "llvm/CodeGen/MachinePassManager.h"
#include "llvm/IR/InlineAsm.h"
#include "llvm/MC/MCInst.h"
#include "llvm/PassRegistry.h"
#include <string>

#define DEBUG_TYPE "ia64-stop-bits"

STATISTIC(NumStopBitsInserted, "Number of IA-64 stop bits inserted");
STATISTIC(NumMutexCoIssues,
          "Number of mutex-predicated WAW/RAW hazards co-issued without stop bits");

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

static bool runIA64StopBitPass(MachineFunction &MF) {
  const IA64Subtarget &STI = MF.getSubtarget<IA64Subtarget>();
  const IA64InstrInfo *TII = STI.getInstrInfo();
  const bool IsItanium1 = STI.isItanium1();
  bool Changed = false;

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
      // never co-issue `st` + `chk.a` or `ld.a` + `ld.c`/`chk.a` in the same
      // instruction group.
      if (IsItanium1 && Checker.hasInstructionsInGroup()) {
        const bool IsChkA = isChkAOpcode(MI.getOpcode());
        if ((GroupHasStore && IsChkA) ||
            (GroupHasAdvLoad && (IA64::isCheckLoad(TS) || IsChkA))) {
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
  if (!runIA64StopBitPass(MF))
    return PreservedAnalyses::all();
  auto PA = getMachineFunctionPassPreservedAnalyses();
  PA.preserveSet<CFGAnalyses>();
  return PA;
}
