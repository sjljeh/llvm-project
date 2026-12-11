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

static bool runIA64StopBitPass(MachineFunction &MF) {
  const IA64Subtarget &STI = MF.getSubtarget<IA64Subtarget>();
  const IA64InstrInfo *TII = STI.getInstrInfo();
  bool Changed = false;

  for (MachineBasicBlock &MBB : MF) {
    IA64MCChecker Checker;
    Checker.setItanium1(STI.isItanium1());
    bool SawTerminator = false;

    for (auto It = MBB.begin(), End = MBB.end(); It != End;) {
      MachineInstr &MI = *It++;

      if (MI.getOpcode() == IA64::STOP || MI.getOpcode() == IA64::STOP_TERM) {
        Checker.resetGroup();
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
        if (EmitVolatileStops && Checker.hasInstructionsInGroup()) {
          unsigned PreStopOpc = SawTerminator ? IA64::STOP_TERM : IA64::STOP;
          BuildMI(MBB, MI, MI.getDebugLoc(), TII->get(PreStopOpc));
          Changed = true;
        }
        Checker.resetAll();
        if (MI.isTerminator())
          SawTerminator = true;
        if (EmitVolatileStops) {
          unsigned PostStopOpc = SawTerminator ? IA64::STOP_TERM : IA64::STOP;
          BuildMI(MBB, It, MI.getDebugLoc(), TII->get(PostStopOpc));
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

      if (NeedsStopBefore) {
        // Use IA64::STOP_TERM (isTerminator=1, isMeta=1) once past the first
        // terminator so MachineVerifier accepts stop bits between terminators
        // while preserving full DV checking across terminator sequences.
        unsigned PreStopOpc = SawTerminator ? IA64::STOP_TERM : IA64::STOP;
        BuildMI(MBB, MI, MI.getDebugLoc(), TII->get(PreStopOpc));
        ++NumStopBitsInserted;
        Changed = true;
        Checker.resetGroup();
      } else if (UsedMutex) {
        ++NumMutexCoIssues;
      }

      Checker.recordInstruction(TmpMC, *TII);

      const bool NeedsStopAfter =
          IA64::isPlaceLast(TS) || (TS & IA64::TSFlagsPlaceStopAfter) != 0 ||
          IsMemFence || MI.isBranch() || MI.isCall() || MI.isReturn();

      if (MI.isTerminator())
        SawTerminator = true;

      if (NeedsStopAfter) {
        unsigned PostStopOpc = SawTerminator ? IA64::STOP_TERM : IA64::STOP;
        BuildMI(MBB, It, MI.getDebugLoc(), TII->get(PostStopOpc));
        ++NumStopBitsInserted;
        Checker.resetGroup();
        if (MI.isCall())
          Checker.clearPredRelations();
        Changed = true;
      }
    }

    // Ensure every MBB ends with an explicit group boundary so cross-MBB
    // fallthroughs and branch targets never suffer RAW/WAW hazards.
    if (Checker.hasInstructionsInGroup()) {
      unsigned EndStopOpc = SawTerminator ? IA64::STOP_TERM : IA64::STOP;
      BuildMI(MBB, MBB.end(), DebugLoc(), TII->get(EndStopOpc));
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
