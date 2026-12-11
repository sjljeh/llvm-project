//===-- IA64FrameLowering.cpp - IA-64 Frame Lowering & RSE Finalizer ------===//
//
// Part of the LLVM Project, under the Apache License v2.0 with LLVM Exceptions.
// See https://llvm.org/LICENSE.txt for license information.
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
//
//===----------------------------------------------------------------------===//
//
// Implements IA64FrameLowering (prologue/epilogue, NaT-safe ar.unat spills,
// Windows 8 KB __chkstk probing) and IA64RSEFrameFinalizer (post-PEI stacked
// register compaction, OUT0..OUT7 -> r(32 + sol + k) rewrite, and entry `alloc`
// insertion, supporting both Legacy and LLVM 24 NPM pipelines).
//
//===----------------------------------------------------------------------===//

#include "IA64FrameLowering.h"
#include "IA64.h"
#include "IA64InstrInfo.h"
#include "IA64MachineFunctionInfo.h"
#include "IA64RegisterInfo.h"
#include "IA64Subtarget.h"
#include "llvm/ADT/DenseMap.h"
#include "llvm/ADT/SmallPtrSet.h"
#include "llvm/ADT/SmallVector.h"
#include "llvm/CodeGen/Analysis.h"
#include "llvm/CodeGen/LivePhysRegs.h"
#include "llvm/CodeGen/MFPropsModifier.h"
#include "llvm/CodeGen/MachineBasicBlock.h"
#include "llvm/CodeGen/MachineFrameInfo.h"
#include "llvm/CodeGen/MachineFunction.h"
#include "llvm/CodeGen/MachineFunctionPass.h"
#include "llvm/CodeGen/MachineInstrBuilder.h"
#include "llvm/CodeGen/MachineMemOperand.h"
#include "llvm/CodeGen/MachinePassManager.h"
#include "llvm/CodeGen/MachineRegisterInfo.h"
#include "llvm/CodeGen/RegisterScavenging.h"
#include "llvm/CodeGen/WinEHFuncInfo.h"
#include "llvm/IR/Function.h"
#include "llvm/Support/ErrorHandling.h"
#include "llvm/Support/MathExtras.h"
#include <algorithm>
#include <set>

#define DEBUG_TYPE "ia64-frame-lowering"

using namespace llvm;

static bool isRealCallInstr(const MachineInstr &MI) {
  if (!MI.isCall())
    return false;
  unsigned Opc = MI.getOpcode();
  // Windows __chkstk uses b7 as link register and preserves b0, ar.pfs, gp.
  // Sibling tail calls branch without allocating a new RSE frame or clobbering
  // b0 / ar.pfs.
  return Opc != IA64::PSEUDO_CHKSTK && Opc != IA64::PSEUDO_CHKSTK_REG &&
         Opc != IA64::PSEUDO_TAIL_CALL;
}

static bool needsStaticWinChkStk(const MachineFunction &MF,
                                 const IA64Subtarget &STI,
                                 const IA64MachineFunctionInfo *IA64MFI,
                                 uint64_t StackSize) {
  if (!STI.isTargetWindows() || StackSize == 0)
    return false;
  const Function &F = MF.getFunction();
  if (F.hasFnAttribute("no-stack-arg-probe"))
    return false;
  unsigned ProbeSize = IA64MFI->getWinStackProbeSize();
  if (F.hasFnAttribute("stack-probe-size")) {
    unsigned AttrSize = 0;
    if (!F.getFnAttribute("stack-probe-size")
             .getValueAsString()
             .getAsInteger(0, AttrSize))
      ProbeSize = AttrSize;
  }
  return ProbeSize > 0 && StackSize > ProbeSize;
}

static bool functionHasRealCalls(const MachineFunction &MF) {
  for (const MachineBasicBlock &MBB : MF)
    for (const MachineInstr &MI : MBB)
      if (isRealCallInstr(MI))
        return true;
  return false;
}

/// Return true if \p MF requires a stacked `SaveGpReg` slot to preserve `r1`
/// across calls, funclets, stack probes, inline assembly, or direct r1 writes.
static bool functionNeedsGpSave(const MachineFunction &MF,
                                const IA64Subtarget &STI) {
  if (STI.hasConstantGP() || STI.hasAutoPIC())
    return false;
  if (MF.hasEHFunclets())
    return true;
  const TargetRegisterInfo *TRI = STI.getRegisterInfo();
  for (const MachineBasicBlock &MBB : MF) {
    for (const MachineInstr &MI : MBB) {
      if (MI.isDebugInstr() || MI.isMetaInstruction())
        continue;
      if (MI.isInlineAsm())
        return true;
      unsigned Opc = MI.getOpcode();
      if (Opc == IA64::PSEUDO_CHKSTK || Opc == IA64::PSEUDO_CHKSTK_REG ||
          Opc == IA64::PSEUDO_SETREG)
        return true;
      if (IA64InstrInfo::callClobbersGP(MI, STI))
        return true;
      if (!MI.isCall() && Opc != IA64::PSEUDO_GP_RESTORE &&
          MI.modifiesRegister(IA64::R1, TRI))
        return true;
    }
  }
  return false;
}

static bool functionWritesArLc(const MachineFunction &MF) {
  for (const MachineBasicBlock &MBB : MF) {
    for (const MachineInstr &MI : MBB) {
      unsigned Opc = MI.getOpcode();
      if (Opc == IA64::PSEUDO_LOOP_SETUP_REG ||
          Opc == IA64::PSEUDO_LOOP_SETUP_IMM ||
          Opc == IA64::PSEUDO_BR_CLOOP || Opc == IA64::PSEUDO_LOOP_DEC)
        return true;
      for (const MachineOperand &MO : MI.operands()) {
        if (MO.isReg() && MO.isDef() && MO.getReg() == IA64::AR65)
          return true;
      }
    }
  }
  return false;
}

static bool hasGRCalleeSavedSpill(const MachineFrameInfo &MFI) {
  return llvm::any_of(MFI.getCalleeSavedInfo(), [](const CalleeSavedInfo &CS) {
    return !CS.isSpilledToReg() && IA64::GRRegClass.contains(CS.getReg());
  });
}

static unsigned computeEntryNumIns(const MachineFunction &MF,
                                   const IA64MachineFunctionInfo *IA64MFI) {
  unsigned NumIns = std::min(IA64MFI->getNumIns(), 8U);
  for (const auto &LI : MF.front().liveins()) {
    if (LI.PhysReg >= IA64::R32 && LI.PhysReg <= IA64::R39) {
      unsigned Slot = (LI.PhysReg - IA64::R32) + 1;
      NumIns = std::max(NumIns, Slot);
    }
  }
  return NumIns;
}

static void collectPrePrologueMBBs(
    const MachineFunction &MF, const MachineBasicBlock *PrologueMBB,
    SmallPtrSetImpl<const MachineBasicBlock *> &PrePrologue) {
  if (MF.empty() || !PrologueMBB || PrologueMBB == &MF.front())
    return;
  SmallVector<const MachineBasicBlock *, 16> Worklist;
  Worklist.push_back(&MF.front());
  PrePrologue.insert(&MF.front());
  while (!Worklist.empty()) {
    const MachineBasicBlock *Cur = Worklist.pop_back_val();
    for (const MachineBasicBlock *Succ : Cur->successors()) {
      if (Succ == PrologueMBB)
        continue;
      if (PrePrologue.insert(Succ).second)
        Worklist.push_back(Succ);
    }
  }
}

static bool instrUsesStackedOrCallBeforeAlloc(const MachineInstr &MI,
                                              unsigned NumIns,
                                              bool RejectFrameFlags) {
  auto isDisallowedReg = [&](MCRegister Reg) {
    return (Reg >= IA64::R32 + NumIns && Reg <= IA64::R111) ||
           (Reg >= IA64::OUT0 && Reg <= IA64::OUT7);
  };
  if (MI.isDebugInstr() || MI.isMetaInstruction())
    return false;
  if (RejectFrameFlags && (MI.getFlag(MachineInstr::FrameSetup) ||
                           MI.getFlag(MachineInstr::FrameDestroy)))
    return true;
  unsigned Opc = MI.getOpcode();
  if (isRealCallInstr(MI) || MI.isInlineAsm() || Opc == IA64::PSEUDO_GETREG ||
      Opc == IA64::PSEUDO_SETREG || Opc == IA64::PSEUDO_CHKSTK ||
      Opc == IA64::PSEUDO_CHKSTK_REG || Opc == IA64::ALLOC ||
      Opc == IA64::PSEUDO_LOOP_SETUP_REG ||
      Opc == IA64::PSEUDO_LOOP_SETUP_IMM || Opc == IA64::PSEUDO_BR_CLOOP ||
      Opc == IA64::PSEUDO_LOOP_DEC)
    return true;
  for (const MachineOperand &MO : MI.operands()) {
    if (!MO.isReg() || !MO.getReg().isPhysical())
      continue;
    MCRegister Reg = MO.getReg().asMCReg();
    if (isDisallowedReg(Reg))
      return true;
    if (MO.isDef() && (Reg == IA64::B0 || Reg == IA64::AR64 ||
                       Reg == IA64::R12 || Reg == IA64::R1 ||
                       Reg == IA64::AR36 || Reg == IA64::AR65))
      return true;
  }
  return false;
}

static bool blockUsesStackedOrCallBeforeAlloc(const MachineBasicBlock &MBB,
                                              unsigned NumIns,
                                              bool RejectFrameFlags) {
  auto isDisallowedReg = [&](MCRegister Reg) {
    return (Reg >= IA64::R32 + NumIns && Reg <= IA64::R111) ||
           (Reg >= IA64::OUT0 && Reg <= IA64::OUT7);
  };
  for (const auto &LI : MBB.liveins())
    if (isDisallowedReg(LI.PhysReg))
      return true;
  for (const MachineInstr &MI : MBB) {
    if (instrUsesStackedOrCallBeforeAlloc(MI, NumIns, RejectFrameFlags))
      return true;
  }
  return false;
}

static bool isChainableCSRSpill(const MachineInstr &MI) {
  if (!MI.getFlag(MachineInstr::FrameSetup))
    return false;
  unsigned Opc = MI.getOpcode();
  if (Opc != IA64::PSEUDO_ST8_SPILL_FI && Opc != IA64::PSEUDO_STF_SPILL_FI)
    return false;
  return MI.getNumOperands() >= 3 && MI.getOperand(0).isReg() &&
         MI.getOperand(1).isFI() && MI.getOperand(2).isImm();
}

static bool isChainableCSRFill(const MachineInstr &MI) {
  if (!MI.getFlag(MachineInstr::FrameDestroy))
    return false;
  unsigned Opc = MI.getOpcode();
  if (Opc != IA64::PSEUDO_LD8_FILL_FI && Opc != IA64::PSEUDO_LDF_FILL_FI)
    return false;
  return MI.getNumOperands() >= 3 && MI.getOperand(0).isReg() &&
         MI.getOperand(1).isFI() && MI.getOperand(2).isImm();
}

static void emitSPAdjust(MachineBasicBlock &MBB,
                         MachineBasicBlock::iterator MBBI, const DebugLoc &DL,
                         const TargetInstrInfo &TII, int64_t Delta,
                         MachineInstr::MIFlag Flag, Register ScratchReg) {
  if (Delta == 0)
    return;

  if (isInt<14>(Delta)) {
    BuildMI(MBB, MBBI, DL, TII.get(IA64::ADDS), IA64::R12)
        .addImm(Delta)
        .addReg(IA64::R12)
        .addReg(IA64::P0)
        .setMIFlag(Flag);
    return;
  }

  if (isInt<22>(Delta)) {
    BuildMI(MBB, MBBI, DL, TII.get(IA64::ADDL), ScratchReg)
        .addImm(Delta)
        .addReg(IA64::R0)
        .addReg(IA64::P0)
        .setMIFlag(Flag);
  } else {
    BuildMI(MBB, MBBI, DL, TII.get(IA64::MOVL), ScratchReg)
        .addImm(Delta)
        .addReg(IA64::P0)
        .setMIFlag(Flag);
  }
  BuildMI(MBB, MBBI, DL, TII.get(IA64::ADD), IA64::R12)
      .addReg(IA64::R12)
      .addReg(ScratchReg, RegState::Kill)
      .addReg(IA64::P0)
      .setMIFlag(Flag);
}

bool IA64FrameLowering::hasFPImpl(const MachineFunction &MF) const {
  const MachineFrameInfo &MFI = MF.getFrameInfo();
  return MFI.hasVarSizedObjects() || MFI.isFrameAddressTaken() ||
         MF.hasEHFunclets() ||
         MF.getSubtarget().getRegisterInfo()->hasStackRealignment(MF);
}

bool IA64FrameLowering::hasReservedCallFrame(const MachineFunction &MF) const {
  return !MF.getFrameInfo().hasVarSizedObjects();
}

StackOffset
IA64FrameLowering::getFrameIndexReference(const MachineFunction &MF, int FI,
                                          Register &FrameReg) const {
  const MachineFrameInfo &MFI = MF.getFrameInfo();
  FrameReg = STI.getRegisterInfo()->getFrameRegister(MF);
  return StackOffset::getFixed(MFI.getObjectOffset(FI) +
                               static_cast<int64_t>(MFI.getStackSize()));
}

bool IA64FrameLowering::enableShrinkWrapping(const MachineFunction &MF) const {
  const Function &F = MF.getFunction();
  const MachineFrameInfo &MFI = MF.getFrameInfo();
  const IA64MachineFunctionInfo *IA64MFI =
      MF.getInfo<IA64MachineFunctionInfo>();
  if (F.hasFnAttribute(Attribute::Naked) || F.isVarArg() ||
      F.hasPersonalityFn() || MF.hasEHFunclets() ||
      MFI.hasVarSizedObjects() || MFI.isFrameAddressTaken() ||
      MFI.isReturnAddressTaken() || MFI.hasStackProtectorIndex() ||
      STI.getRegisterInfo()->hasStackRealignment(MF) ||
      IA64MFI->getForceAlloc() || IA64MFI->getHasVarArgsSpill())
    return false;

  // Avoid shrink-wrapping functions with compact counted loops that are
  // candidates for rotating-register `br.ctop` SWP, so `alloc ... sor`, `pr`
  // save, and incoming-argument evacuation remain unified in MF.front().
  if (isIA64RotatingSWPEnabled() &&
      MF.getTarget().getOptLevel() >= CodeGenOptLevel::Default &&
      !F.hasMinSize()) {
    for (const MachineBasicBlock &MBB : MF) {
      if (MBB.isSuccessor(&MBB) && MBB.pred_size() == 2 &&
          MBB.succ_size() == 2) {
        for (const MachineInstr &MI : MBB.terminators()) {
          if (MI.getOpcode() == IA64::PSEUDO_BR_CLOOP)
            return false;
        }
      }
    }
  }

  // On Windows IA-64, disallow shrink-wrapping whenever static stack probing
  // (`__chkstk`, which clobbers r26..r30, p6, b7) could be emitted in the
  // prologue. Include 1 KB headroom above the pre-PEI stack estimate to cover
  // maximum CSR spills, scavenging slots, scratch area, and alignment padding.
  if (STI.isTargetWindows() && !F.hasFnAttribute("no-stack-arg-probe")) {
    unsigned ProbeSize = IA64MFI->getWinStackProbeSize();
    if (F.hasFnAttribute("stack-probe-size")) {
      unsigned AttrSize = 0;
      if (!F.getFnAttribute("stack-probe-size")
               .getValueAsString()
               .getAsInteger(0, AttrSize))
        ProbeSize = AttrSize;
    }
    if (ProbeSize > 0) {
      uint64_t EstSize = MFI.estimateStackSize(MF) + 1024;
      if (EstSize >= ProbeSize)
        return false;
    }
  }
  return true;
}

bool IA64FrameLowering::canUseAsPrologue(const MachineBasicBlock &MBB) const {
  const MachineFunction &MF = *MBB.getParent();
  if (&MBB == &MF.front())
    return true;
  if (MBB.isEHPad() || MBB.isEHFuncletEntry())
    return false;
  if (!MF.getRegInfo().tracksLiveness())
    return false;

  // Reject shrink-wrap save points where r26 (scratch for large sp adjust) is
  // live-in at the candidate prologue block.
  LivePhysRegs LPR(*STI.getRegisterInfo());
  LPR.addLiveIns(MBB);
  if (LPR.contains(IA64::R26))
    return false;

  // Every block reachable from entry before MBB executes without `alloc`, so
  // it must not touch stacked locals >= r(32+NumIns), OUT0..OUT7, calls, or
  // clobber b0/ar.pfs/sp/gp/ar.unat.
  const IA64MachineFunctionInfo *IA64MFI =
      MF.getInfo<IA64MachineFunctionInfo>();
  unsigned NumIns = computeEntryNumIns(MF, IA64MFI);
  SmallPtrSet<const MachineBasicBlock *, 16> PrePrologue;
  collectPrePrologueMBBs(MF, &MBB, PrePrologue);
  for (const MachineBasicBlock *PreBB : PrePrologue) {
    if (blockUsesStackedOrCallBeforeAlloc(*PreBB, NumIns,
                                          /*RejectFrameFlags=*/false))
      return false;
  }
  return true;
}

bool IA64FrameLowering::canUseAsEpilogue(const MachineBasicBlock &MBB) const {
  if (MBB.isEHPad() || MBB.isEHFuncletEntry())
    return false;
  if (MBB.isReturnBlock())
    return true;

  const MachineFunction &MF = *MBB.getParent();
  if (!MF.getRegInfo().tracksLiveness())
    return false;

  // For non-return restore points, verify scratch r26 is dead before the
  // terminators so large sp adjustments cannot clobber a live value.
  LivePhysRegs LPR(*STI.getRegisterInfo());
  LPR.addLiveOuts(MBB);
  MachineBasicBlock::const_iterator TermIt = MBB.getFirstTerminator();
  for (auto It = MBB.end(); It != TermIt;) {
    --It;
    LPR.stepBackward(*It);
  }
  return !LPR.contains(IA64::R26);
}

MachineBasicBlock::iterator IA64FrameLowering::eliminateCallFramePseudoInstr(
    MachineFunction &MF, MachineBasicBlock &MBB,
    MachineBasicBlock::iterator MI) const {
  if (!hasReservedCallFrame(MF)) {
    int64_t Amount = MI->getOperand(0).getImm();
    if (Amount != 0) {
      Amount = static_cast<int64_t>(alignTo(Amount, getStackAlign()));
      const TargetInstrInfo &TII = *STI.getInstrInfo();
      const IA64MachineFunctionInfo *IA64MFI =
          MF.getInfo<IA64MachineFunctionInfo>();
      MachineRegisterInfo &MRI = MF.getRegInfo();
      DebugLoc DL = MI->getDebugLoc();

      if (MI->getOpcode() == IA64::ADJCALLSTACKDOWN) {
        // Inline 8 KB page probes via scavenged virtual registers so no live
        // physical register (e.g. r26..r30, p6, b7) is clobbered post-RA.
        int64_t ProbeSize =
            static_cast<int64_t>(IA64MFI->getWinStackProbeSize());
        if (STI.isTargetWindows() && ProbeSize > 0 && Amount > ProbeSize) {
          Register ProbePtr = MRI.createVirtualRegister(&IA64::GRRegClass);
          BuildMI(MBB, MI, DL, TII.get(IA64::ADDS), ProbePtr)
              .addImm(0)
              .addReg(IA64::R12)
              .addReg(IA64::P0);
          int64_t Probed = 0;
          while (Probed < Amount) {
            int64_t Step = std::min<int64_t>(ProbeSize, Amount - Probed);
            if (isInt<14>(-Step)) {
              BuildMI(MBB, MI, DL, TII.get(IA64::ADDS), ProbePtr)
                  .addImm(-Step)
                  .addReg(ProbePtr)
                  .addReg(IA64::P0);
            } else {
              Register StepReg = MRI.createVirtualRegister(&IA64::GRRegClass);
              BuildMI(MBB, MI, DL, TII.get(IA64::ADDL), StepReg)
                  .addImm(-Step)
                  .addReg(IA64::R0)
                  .addReg(IA64::P0);
              BuildMI(MBB, MI, DL, TII.get(IA64::ADD), ProbePtr)
                  .addReg(ProbePtr)
                  .addReg(StepReg, RegState::Kill)
                  .addReg(IA64::P0);
            }
            Register Dummy = MRI.createVirtualRegister(&IA64::GRRegClass);
            BuildMI(MBB, MI, DL, TII.get(IA64::LD8_NTA))
                .addReg(Dummy, RegState::Define | RegState::Dead)
                .addReg(ProbePtr, getKillRegState(Probed + Step >= Amount))
                .addReg(IA64::P0);
            Probed += Step;
          }
        }
        Register Scratch = isInt<14>(-Amount)
                               ? Register()
                               : MRI.createVirtualRegister(&IA64::GRRegClass);
        emitSPAdjust(MBB, MI, DL, TII, -Amount, MachineInstr::NoFlags, Scratch);
      } else {
        assert(MI->getOpcode() == IA64::ADJCALLSTACKUP &&
               "Unexpected call frame pseudo");
        Register Scratch = isInt<14>(Amount)
                               ? Register()
                               : MRI.createVirtualRegister(&IA64::GRRegClass);
        emitSPAdjust(MBB, MI, DL, TII, Amount, MachineInstr::NoFlags, Scratch);
      }
    }
  }
  return MBB.erase(MI);
}

void IA64FrameLowering::determineCalleeSaves(MachineFunction &MF,
                                             BitVector &SavedRegs,
                                             RegScavenger *RS) const {
  TargetFrameLowering::determineCalleeSaves(MF, SavedRegs, RS);
  // Reserve and spill static callee-saved r7 when used as frame pointer.
  if (hasFP(MF))
    SavedRegs.set(IA64::R7);
}

bool IA64FrameLowering::assignCalleeSavedSpillSlots(
    MachineFunction &MF, const TargetRegisterInfo *TRI,
    std::vector<CalleeSavedInfo> &CSI) const {
  // Callee-saved predicate registers (p1..p5, p16..p63) are bulk-saved into a
  // stacked local GR via `mov loc_pr = pr` / `mov pr = loc_pr, 0x1003e`
  // without consuming any memory stack spill slots.
  for (CalleeSavedInfo &CS : CSI) {
    if (IA64::PRRegClass.contains(CS.getReg()))
      CS.setDstReg(IA64::PR_REG);
  }
  return false;
}

bool IA64FrameLowering::spillCalleeSavedRegisters(
    MachineBasicBlock &MBB, MachineBasicBlock::iterator MI,
    ArrayRef<CalleeSavedInfo> CSI, const TargetRegisterInfo *TRI) const {
  if (CSI.empty())
    return true;

  MachineFunction &MF = *MBB.getParent();
  MachineFrameInfo &MFI = MF.getFrameInfo();
  IA64MachineFunctionInfo *IA64MFI = MF.getInfo<IA64MachineFunctionInfo>();
  const TargetInstrInfo &TII = *STI.getInstrInfo();
  DebugLoc DL = (MI != MBB.end()) ? MI->getDebugLoc() : DebugLoc();

  bool HasGRSpill = false;
  SmallVector<MCRegister, 8> SavedPRs;
  for (const CalleeSavedInfo &CS : CSI) {
    if (IA64::PRRegClass.contains(CS.getReg())) {
      SavedPRs.push_back(CS.getReg());
      continue;
    }
    if (!CS.isSpilledToReg() && IA64::GRRegClass.contains(CS.getReg()))
      HasGRSpill = true;
  }

  // Bulk-save all modified callee-saved predicates into a stacked local GR.
  if (!SavedPRs.empty()) {
    IA64MFI->setNeedsPrSave(true);
    auto SavePrMI = BuildMI(MBB, MI, DL, TII.get(IA64::PSEUDO_PR_SAVE))
                        .setMIFlag(MachineInstr::FrameSetup);
    for (MCRegister PReg : SavedPRs) {
      if (!MBB.isLiveIn(PReg))
        MBB.addLiveIn(PReg);
      SavePrMI.addReg(PReg, RegState::Implicit | RegState::Kill);
    }
  }

  // Save caller's ar.unat before executing NaT-preserving st8.spill stores.
  if (HasGRSpill) {
    IA64MFI->setNeedsUnatSave(true);
    BuildMI(MBB, MI, DL, TII.get(IA64::PSEUDO_UNAT_SAVE))
        .setMIFlag(MachineInstr::FrameSetup);
  }

  for (const CalleeSavedInfo &CS : CSI) {
    if (CS.isSpilledToReg())
      continue;
    MCRegister Reg = CS.getReg();
    int FI = CS.getFrameIdx();

    if (!MBB.isLiveIn(Reg))
      MBB.addLiveIn(Reg);

    MachineMemOperand *MMO = MF.getMachineMemOperand(
        MachinePointerInfo::getFixedStack(MF, FI), MachineMemOperand::MOStore,
        MFI.getObjectSize(FI), MFI.getObjectAlign(FI));

    unsigned Opc = 0;
    if (IA64::GRRegClass.contains(Reg))
      Opc = IA64::PSEUDO_ST8_SPILL_FI;
    else if (IA64::FRRegClass.contains(Reg))
      Opc = IA64::PSEUDO_STF_SPILL_FI;
    else if (IA64::BRRegClass.contains(Reg))
      Opc = IA64::PSEUDO_STBR_FI;
    else
      llvm_unreachable("Unexpected callee-saved register class on IA-64");

    BuildMI(MBB, MI, DL, TII.get(Opc))
        .addReg(Reg, RegState::Kill)
        .addFrameIndex(FI)
        .addImm(0)
        .addMemOperand(MMO)
        .setMIFlag(MachineInstr::FrameSetup);
  }

  // If this variadic function also homes argument registers with st8.spill in
  // the entry body, snapshot post-prologue ar.unat (@priunat) so body
  // st8.spill cannot clobber the NaT bits belonging to spilled GR CSRs.
  if (!MBB.isEHFuncletEntry() && HasGRSpill && IA64MFI->getHasVarArgsSpill()) {
    IA64MFI->setNeedsPriUnatSave(true);
    BuildMI(MBB, MI, DL, TII.get(IA64::PSEUDO_PRIUNAT_SAVE))
        .setMIFlag(MachineInstr::FrameSetup);
  }

  return true;
}

bool IA64FrameLowering::restoreCalleeSavedRegisters(
    MachineBasicBlock &MBB, MachineBasicBlock::iterator MI,
    MutableArrayRef<CalleeSavedInfo> CSI, const TargetRegisterInfo *TRI) const {
  if (CSI.empty())
    return true;

  MachineFunction &MF = *MBB.getParent();
  MachineFrameInfo &MFI = MF.getFrameInfo();
  const IA64MachineFunctionInfo *IA64MFI =
      MF.getInfo<IA64MachineFunctionInfo>();
  const TargetInstrInfo &TII = *STI.getInstrInfo();
  DebugLoc DL = (MI != MBB.end()) ? MI->getDebugLoc() : DebugLoc();

  MachineBasicBlock::iterator TermIt = MBB.getFirstTerminator();
  const bool IsFuncletReturn =
      TermIt != MBB.end() && (TermIt->getOpcode() == IA64::CATCHRET ||
                              TermIt->getOpcode() == IA64::CLEANUPRET);
  bool HasGRFill = llvm::any_of(CSI, [](const CalleeSavedInfo &CS) {
    return !CS.isSpilledToReg() && IA64::GRRegClass.contains(CS.getReg());
  });

  // Restore primary ar.unat (@priunat) captured after prologue GR CSR spills
  // right before executing epilogue ld8.fill instructions so varargs body
  // st8.spill updates cannot corrupt GR CSR NaT bits.
  if (!IsFuncletReturn && HasGRFill && IA64MFI->getNeedsPriUnatSave()) {
    BuildMI(MBB, MI, DL, TII.get(IA64::PSEUDO_PRIUNAT_RESTORE))
        .setMIFlag(MachineInstr::FrameDestroy);
  }

  SmallVector<MCRegister, 8> RestoredPRs;
  for (const CalleeSavedInfo &CS : llvm::reverse(CSI)) {
    if (IA64::PRRegClass.contains(CS.getReg())) {
      RestoredPRs.push_back(CS.getReg());
      continue;
    }
    if (CS.isSpilledToReg())
      continue;
    MCRegister Reg = CS.getReg();
    int FI = CS.getFrameIdx();

    MachineMemOperand *MMO = MF.getMachineMemOperand(
        MachinePointerInfo::getFixedStack(MF, FI), MachineMemOperand::MOLoad,
        MFI.getObjectSize(FI), MFI.getObjectAlign(FI));

    unsigned Opc = 0;
    if (IA64::GRRegClass.contains(Reg)) {
      Opc = IA64::PSEUDO_LD8_FILL_FI;
    } else if (IA64::FRRegClass.contains(Reg)) {
      Opc = IA64::PSEUDO_LDF_FILL_FI;
    } else if (IA64::BRRegClass.contains(Reg)) {
      Opc = IA64::PSEUDO_LDBR_FI;
    } else {
      llvm_unreachable("Unexpected callee-saved register class on IA-64");
    }

    BuildMI(MBB, MI, DL, TII.get(Opc), Reg)
        .addFrameIndex(FI)
        .addImm(0)
        .addMemOperand(MMO)
        .setMIFlag(MachineInstr::FrameDestroy);
  }

  // Restore caller's ar.unat after all ld8.fill instructions have consumed
  // this function's NaT collection bits.
  if (HasGRFill) {
    BuildMI(MBB, MI, DL, TII.get(IA64::PSEUDO_UNAT_RESTORE))
        .setMIFlag(MachineInstr::FrameDestroy);
  }

  // Bulk-restore callee-saved predicates (p1..p5, p16..p63) from stacked local.
  if (!RestoredPRs.empty()) {
    auto RestPrMI = BuildMI(MBB, MI, DL, TII.get(IA64::PSEUDO_PR_RESTORE))
                        .setMIFlag(MachineInstr::FrameDestroy);
    for (MCRegister PReg : llvm::reverse(RestoredPRs))
      RestPrMI.addReg(PReg, RegState::ImplicitDefine);
  }

  return true;
}

void IA64FrameLowering::processFunctionBeforeFrameFinalized(
    MachineFunction &MF, RegScavenger *RS) const {
  MachineFrameInfo &MFI = MF.getFrameInfo();
  IA64MachineFunctionInfo *IA64MFI = MF.getInfo<IA64MachineFunctionInfo>();

  bool HasCalls = IA64MFI->getHasCalls() || functionHasRealCalls(MF);
  IA64MFI->setHasCalls(HasCalls);

  bool HasStackCSR = llvm::any_of(
      MFI.getCalleeSavedInfo(),
      [](const CalleeSavedInfo &CS) { return !CS.isSpilledToReg(); });
  bool HasNonFixedObjects = MFI.getObjectIndexEnd() > 0;
  bool HasNegFixedObject = false;
  for (int FI = MFI.getObjectIndexBegin(); FI < 0; ++FI) {
    if (MFI.getObjectOffset(FI) < 0) {
      HasNegFixedObject = true;
      break;
    }
  }

  bool NeedsFIScav = false;
  bool NeedsTwoScavSlots =
      STI.isTargetWindows() && !hasReservedCallFrame(MF);
  for (const MachineBasicBlock &MBB : MF) {
    for (const MachineInstr &MI : MBB) {
      unsigned Opc = MI.getOpcode();
      if (Opc == IA64::PSEUDO_STBR_FI || Opc == IA64::PSEUDO_STPR_FI ||
          Opc == IA64::PSEUDO_COPY_BR) {
        NeedsTwoScavSlots = true;
        NeedsFIScav = true;
      }
      if (NeedsFIScav || MI.isDebugValue() || Opc == TargetOpcode::LOCAL_ESCAPE)
        continue;
      for (unsigned OpIdx = 0, NumOps = MI.getNumOperands(); OpIdx < NumOps;
           ++OpIdx) {
        const MachineOperand &MO = MI.getOperand(OpIdx);
        if (!MO.isFI())
          continue;
        int FI = MO.getIndex();
        if (Opc == IA64::PSEUDO_FI_ADDR && MFI.isFixedObjectIndex(FI) &&
            MFI.isImmutableObjectIndex(FI)) {
          int64_t Off = MFI.getObjectOffset(FI);
          bool Overflow = false;
          if (OpIdx + 1 < NumOps && MI.getOperand(OpIdx + 1).isImm()) {
            int64_t Sum = 0;
            Overflow =
                llvm::AddOverflow(Off, MI.getOperand(OpIdx + 1).getImm(), Sum);
            Off = Sum;
          }
          if (!Overflow && isInt<14>(Off))
            continue;
        }
        NeedsFIScav = true;
        break;
      }
    }
  }

  // Per Intel SCRA §8.5.1, the caller's 16-byte scratch area [sp+0..sp+15]
  // belongs to the callee. A non-leaf function with zero local stack objects,
  // zero stack CSR spills, zero varargs/funclets/FP/realignment, zero FIs
  // needing scavenging, and zero outgoing stack overflow args can reuse
  // [sp+0..sp+15] for its own callees with 0-byte sp adjustment (eliding
  // `adds r12 = -32, r12` / `.fframe` / `adds r12 = 32, r12` / `.restore sp`).
  bool CanElideCallFrame =
      HasCalls && hasReservedCallFrame(MF) &&
      !IA64MFI->getHasStackCallArgs() && MFI.getMaxCallFrameSize() <= 16 &&
      !HasStackCSR && !HasNonFixedObjects && !HasNegFixedObject &&
      MFI.getStackSize() == 0 && !MFI.hasVarSizedObjects() && !hasFP(MF) &&
      !MF.hasEHFunclets() && !MF.getFunction().isVarArg() &&
      !IA64MFI->getHasVarArgsSpill() && !NeedsFIScav && !NeedsTwoScavSlots &&
      !MFI.hasPatchPoint() && !MFI.hasStackMap();

  if (CanElideCallFrame) {
    MFI.setMaxCallFrameSize(0);
  } else if ((HasCalls || MF.hasEHFunclets()) && hasReservedCallFrame(MF) &&
             MFI.getMaxCallFrameSize() < 16) {
    // Every IA-64 caller (and EH funclet) with a non-empty stack frame must
    // preserve the mandatory 16-byte scratch area [sp+0 .. sp+15] below its
    // locals/spills before invoking any callee.
    MFI.setMaxCallFrameSize(16);
  }

  // Reserve an emergency spill slot for RegScavenger only when PEI may
  // eliminate frame indices or dynamic call-frame pseudos (creating virtual
  // registers that require post-RA scavenging).
  if (RS) {
    bool NeedsScavSlot =
        !CanElideCallFrame &&
        (HasNonFixedObjects || HasNegFixedObject || MFI.getStackSize() > 0 ||
         MFI.hasVarSizedObjects() || MFI.getMaxCallFrameSize() > 0 ||
         HasStackCSR || hasFP(MF) || HasCalls || MF.hasEHFunclets() ||
         NeedsFIScav || NeedsTwoScavSlots);
    if (NeedsScavSlot) {
      RS->addScavengingFrameIndex(MFI.CreateSpillStackObject(8, Align(8)));
      // BR/PR spill pseudos (PSEUDO_STBR_FI / PSEUDO_STPR_FI) and Windows
      // dynamic call-frame probing can require two simultaneously live
      // scavenged GRs when TotalOff != 0 (TmpGR + AddrReg).
      if (NeedsTwoScavSlots)
        RS->addScavengingFrameIndex(MFI.CreateSpillStackObject(8, Align(8)));
    }
  }
}

void IA64FrameLowering::processFunctionBeforeFrameIndicesReplaced(
    MachineFunction &MF, RegScavenger *RS) const {
  const MachineFrameInfo &MFI = MF.getFrameInfo();
  const MachineRegisterInfo &MRI = MF.getRegInfo();
  const TargetInstrInfo &TII = *STI.getInstrInfo();
  const TargetRegisterInfo *TRI = STI.getRegisterInfo();

  if (!MRI.tracksLiveness())
    return;

  // Chain contiguous prologue CSR spills (st8.spill/stf.spill) and epilogue
  // CSR fills (ld8.fill/ldf.fill) using one base pointer plus imm9
  // post-increment instead of emitting a separate `adds` per CSR slot.
  static constexpr MCRegister ScratchBaseCands[] = {
      IA64::R26, IA64::R27, IA64::R14, IA64::R15,
      IA64::R16, IA64::R17, IA64::R18, IA64::R19};

  auto getSlotOffset = [&](const MachineInstr &MI) -> int64_t {
    int FI = MI.getOperand(1).getIndex();
    return MFI.getObjectOffset(FI) + static_cast<int64_t>(MFI.getStackSize()) +
           MI.getOperand(2).getImm();
  };

  struct CSRRun {
    bool IsSpill = false;
    SmallVector<MachineInstr *, 8> Insts;
    SmallVector<int64_t, 8> Offsets;
    MCRegister BasePtr;
  };

  for (MachineBasicBlock &MBB : MF) {
    SmallVector<CSRRun, 4> Runs;
    auto flushRun = [&](CSRRun &Cur) {
      if (Cur.Insts.size() >= 2)
        Runs.push_back(std::move(Cur));
      Cur = CSRRun();
    };

    CSRRun Cur;
    bool BlockHasGetReg = false;
    for (MachineInstr &MI : MBB) {
      if (MI.getOpcode() == IA64::PSEUDO_GETREG)
        BlockHasGetReg = true;
      if (MI.isDebugInstr())
        continue;
      bool IsSpill = isChainableCSRSpill(MI);
      bool IsFill = !IsSpill && isChainableCSRFill(MI);
      if (!IsSpill && !IsFill) {
        flushRun(Cur);
        continue;
      }
      int64_t Off = getSlotOffset(MI);
      if (Cur.Insts.empty()) {
        Cur.IsSpill = IsSpill;
        Cur.Insts.push_back(&MI);
        Cur.Offsets.push_back(Off);
      } else if (Cur.IsSpill == IsSpill && isInt<9>(Off - Cur.Offsets.back())) {
        Cur.Insts.push_back(&MI);
        Cur.Offsets.push_back(Off);
      } else {
        flushRun(Cur);
        Cur.IsSpill = IsSpill;
        Cur.Insts.push_back(&MI);
        Cur.Offsets.push_back(Off);
      }
    }
    flushRun(Cur);

    if (Runs.empty() || BlockHasGetReg)
      continue;

    // Walk backward across MBB to select a dead volatile scratch GR right after
    // each run (and untouched anywhere inside the run).
    DenseMap<MachineInstr *, unsigned> RunEndMap;
    for (unsigned Idx = 0, E = Runs.size(); Idx < E; ++Idx)
      RunEndMap[Runs[Idx].Insts.back()] = Idx;

    LivePhysRegs LPR(*TRI);
    LPR.addLiveOuts(MBB);
    for (auto It = MBB.end(); It != MBB.begin();) {
      --It;
      auto Found = RunEndMap.find(&*It);
      if (Found != RunEndMap.end()) {
        CSRRun &R = Runs[Found->second];
        for (MCRegister Cand : ScratchBaseCands) {
          if (MRI.isReserved(Cand) || LPR.contains(Cand))
            continue;
          bool Touched = false;
          for (const MachineInstr *RMI : R.Insts) {
            if (RMI->readsRegister(Cand, TRI) ||
                RMI->modifiesRegister(Cand, TRI)) {
              Touched = true;
              break;
            }
          }
          if (!Touched) {
            R.BasePtr = Cand;
            break;
          }
        }
      }
      LPR.stepBackward(*It);
    }

    for (CSRRun &R : Runs) {
      if (!R.BasePtr.isValid())
        continue;
      MachineInstr *FirstMI = R.Insts.front();
      MachineBasicBlock::iterator InsertPt = FirstMI->getIterator();
      DebugLoc InitDL = FirstMI->getDebugLoc();
      MachineInstr::MIFlag Flag =
          R.IsSpill ? MachineInstr::FrameSetup : MachineInstr::FrameDestroy;
      int64_t InitOff = R.Offsets.front();

      if (isInt<14>(InitOff)) {
        BuildMI(MBB, InsertPt, InitDL, TII.get(IA64::ADDS), R.BasePtr)
            .addImm(InitOff)
            .addReg(IA64::R12)
            .addReg(IA64::P0)
            .setMIFlag(Flag);
      } else {
        if (isInt<22>(InitOff)) {
          BuildMI(MBB, InsertPt, InitDL, TII.get(IA64::ADDL), R.BasePtr)
              .addImm(InitOff)
              .addReg(IA64::R0)
              .addReg(IA64::P0)
              .setMIFlag(Flag);
        } else {
          BuildMI(MBB, InsertPt, InitDL, TII.get(IA64::MOVL), R.BasePtr)
              .addImm(InitOff)
              .addReg(IA64::P0)
              .setMIFlag(Flag);
        }
        BuildMI(MBB, InsertPt, InitDL, TII.get(IA64::ADD), R.BasePtr)
            .addReg(IA64::R12)
            .addReg(R.BasePtr)
            .addReg(IA64::P0)
            .setMIFlag(Flag);
      }

      for (unsigned K = 0, N = R.Insts.size(); K < N; ++K) {
        MachineInstr &OldMI = *R.Insts[K];
        MachineBasicBlock::iterator Pos = OldMI.getIterator();
        DebugLoc DL = OldMI.getDebugLoc();
        uint32_t MIFlags = OldMI.getFlags();
        unsigned OldOpc = OldMI.getOpcode();
        const MachineOperand &Op0 = OldMI.getOperand(0);
        Register Reg0 = Op0.getReg();
        bool IsLast = (K + 1 == N);

        if (R.IsSpill) {
          RegState ValState = getKillRegState(Op0.isKill()) |
                              getUndefRegState(Op0.isUndef()) |
                              getRenamableRegState(Op0.isRenamable());
          if (!IsLast) {
            unsigned PostOpc = (OldOpc == IA64::PSEUDO_ST8_SPILL_FI)
                                   ? IA64::ST8_SPILL_IMM
                                   : IA64::STF_SPILL_IMM;
            int64_t Step = R.Offsets[K + 1] - R.Offsets[K];
            auto NewMI = BuildMI(MBB, Pos, DL, TII.get(PostOpc), R.BasePtr)
                             .addReg(R.BasePtr)
                             .addReg(Reg0, ValState)
                             .addImm(Step)
                             .addReg(IA64::P0)
                             .setMIFlags(MIFlags);
            NewMI.cloneMemRefs(OldMI);
          } else {
            unsigned StoreOpc = (OldOpc == IA64::PSEUDO_ST8_SPILL_FI)
                                    ? IA64::ST8_SPILL
                                    : IA64::STF_SPILL;
            auto NewMI = BuildMI(MBB, Pos, DL, TII.get(StoreOpc))
                             .addReg(R.BasePtr, RegState::Kill)
                             .addReg(Reg0, ValState)
                             .addReg(IA64::P0)
                             .setMIFlags(MIFlags);
            NewMI.cloneMemRefs(OldMI);
          }
        } else {
          RegState DstState =
              RegState::Define | getRenamableRegState(Op0.isRenamable());
          if (!IsLast) {
            bool IsIntFill = (OldOpc == IA64::PSEUDO_LD8_FILL_FI);
            unsigned PostOpc =
                IsIntFill ? IA64::LD8_FILL_IMM : IA64::LDF_FILL_IMM;
            RegState WbState =
                IsIntFill ? (RegState::Define | RegState::EarlyClobber)
                          : RegState::Define;
            int64_t Step = R.Offsets[K + 1] - R.Offsets[K];
            auto NewMI = BuildMI(MBB, Pos, DL, TII.get(PostOpc))
                             .addReg(Reg0, DstState)
                             .addReg(R.BasePtr, WbState)
                             .addReg(R.BasePtr)
                             .addImm(Step)
                             .addReg(IA64::P0)
                             .setMIFlags(MIFlags);
            NewMI.cloneMemRefs(OldMI);
          } else {
            unsigned LoadOpc = (OldOpc == IA64::PSEUDO_LD8_FILL_FI)
                                   ? IA64::LD8_FILL
                                   : IA64::LDF_FILL;
            auto NewMI = BuildMI(MBB, Pos, DL, TII.get(LoadOpc))
                             .addReg(Reg0, DstState)
                             .addReg(R.BasePtr, RegState::Kill)
                             .addReg(IA64::P0)
                             .setMIFlags(MIFlags);
            NewMI.cloneMemRefs(OldMI);
          }
        }
        OldMI.eraseFromParent();
      }
    }
  }
}

void IA64FrameLowering::emitPrologue(MachineFunction &MF,
                                     MachineBasicBlock &MBB) const {
  MachineFrameInfo &MFI = MF.getFrameInfo();
  IA64MachineFunctionInfo *IA64MFI = MF.getInfo<IA64MachineFunctionInfo>();
  const TargetInstrInfo &TII = *STI.getInstrInfo();

  MachineBasicBlock::iterator MBBI = MBB.begin();
  DebugLoc DL = (MBBI != MBB.end()) ? MBBI->getDebugLoc() : DebugLoc();

  const bool IsFunclet = MBB.isEHFuncletEntry();
  bool HasCalls = IA64MFI->getHasCalls() || functionHasRealCalls(MF);
  IA64MFI->setHasCalls(HasCalls);
  bool HasFP = hasFP(MF);
  bool HasFunclets = MF.hasEHFunclets();

  if (!IsFunclet && HasFunclets && MF.getWinEHFuncInfo())
    MF.getWinEHFuncInfo()->SEHSetFrameOffset = 0;

  uint64_t StackSize = alignTo(MFI.getStackSize(), getStackAlign());
  MFI.setStackSize(StackSize);
  IA64MFI->setFixedFrameSize(StackSize);

  const bool NeedsChkStk =
      needsStaticWinChkStk(MF, STI, IA64MFI, StackSize);
  const bool ConstantGP = STI.hasConstantGP() || STI.hasAutoPIC();
  const bool NeedRSEState = HasCalls || HasFunclets || IsFunclet;
  const bool UseVFrame =
      !IsFunclet && HasFP &&
      (MFI.hasVarSizedObjects() ||
       MF.getSubtarget().getRegisterInfo()->hasStackRealignment(MF));

  if (IsFunclet) {
    // Windows IA-64 funclets enter with EstablisherFrame.MemoryStackFp (parent
    // psp) in r32 and BackingStoreFp in r33.
    if (!MBB.isLiveIn(IA64::R32))
      MBB.addLiveIn(IA64::R32);
    if (!MBB.isLiveIn(IA64::R33))
      MBB.addLiveIn(IA64::R33);
  }

  if (MFI.isReturnAddressTaken())
    MF.getRegInfo().clearKillFlags(IA64::B0);

  // Save RSE / call-clobbered state into stacked locals (expanded once
  // IA64RSEFrameFinalizer assigns compact stacked local indices and emits
  // the entry `alloc` instruction).
  if (NeedRSEState) {
    if (!MBB.isLiveIn(IA64::B0))
      MBB.addLiveIn(IA64::B0);
    // When ShrinkWrap relocates the prologue to a non-entry SavePoint, b0 is
    // not tracked in CalleeSavedInfo (it is saved via PSEUDO_RP_SAVE), so PEI
    // does not automatically propagate b0 live-in from MF.front() through
    // pre-prologue blocks. Propagate b0 along all paths from MF.front() to
    // SavePoint so MachineVerifier and IfConverter (when merging pre-prologue
    // diamonds with SavePoint into MF.front()) keep b0 live-in everywhere.
    if (!IsFunclet && &MBB != &MF.front()) {
      MF.getRegInfo().clearKillFlags(IA64::B0);
      SmallPtrSet<MachineBasicBlock *, 16> Visited;
      SmallVector<MachineBasicBlock *, 16> Worklist;
      Visited.insert(&MBB);
      Worklist.push_back(&MBB);
      while (!Worklist.empty()) {
        MachineBasicBlock *Cur = Worklist.pop_back_val();
        for (MachineBasicBlock *Pred : Cur->predecessors()) {
          if (Visited.insert(Pred).second) {
            if (!Pred->isLiveIn(IA64::B0))
              Pred->addLiveIn(IA64::B0);
            if (Pred != &MF.front())
              Worklist.push_back(Pred);
          }
        }
      }
      if (!MF.front().isLiveIn(IA64::B0))
        MF.front().addLiveIn(IA64::B0);
    }
    BuildMI(MBB, MBBI, DL, TII.get(IA64::PSEUDO_PFS_SAVE))
        .setMIFlag(MachineInstr::FrameSetup);
    BuildMI(MBB, MBBI, DL, TII.get(IA64::PSEUDO_RP_SAVE))
        .setMIFlag(MachineInstr::FrameSetup);
    if (!ConstantGP &&
        (IsFunclet || NeedsChkStk || functionNeedsGpSave(MF, STI)))
      BuildMI(MBB, MBBI, DL, TII.get(IA64::PSEUDO_GP_SAVE))
          .setMIFlag(MachineInstr::FrameSetup);
  } else if (NeedsChkStk) {
    // `brl.call b7 = .__chkstk` overwrites ar.pfs (AR64) even though .__chkstk
    // preserves b0 and gp, so leaf functions with StackSize > ProbeSize must
    // save and restore ar.pfs.
    BuildMI(MBB, MBBI, DL, TII.get(IA64::PSEUDO_PFS_SAVE))
        .setMIFlag(MachineInstr::FrameSetup);
  }

  // Capture entry sp (psp) in a stacked local before subtracting StackSize
  // when dynamic stack allocations require a variable-size frame (.vframe).
  if (UseVFrame) {
    BuildMI(MBB, MBBI, DL, TII.get(IA64::PSEUDO_SP_SAVE))
        .setMIFlag(MachineInstr::FrameSetup);
  }

  // Save caller's callee-saved ar.lc (AR65) into a stacked local GR whenever
  // the function executes hardware counted loops (br.cloop / mov ar.lc = ...).
  if (!IsFunclet && (IA64MFI->getNeedsLcSave() || functionWritesArLc(MF))) {
    IA64MFI->setNeedsLcSave(true);
    BuildMI(MBB, MBBI, DL, TII.get(IA64::PSEUDO_LC_SAVE))
        .setMIFlag(MachineInstr::FrameSetup);
  }

  // Save caller's ar.unat when body instructions (e.g. NaT-safe varargs
  // st8.spill homing) modify ar.unat without any GR callee-saved spills.
  if (!IsFunclet && IA64MFI->getNeedsUnatSave() && !hasGRCalleeSavedSpill(MFI)) {
    BuildMI(MBB, MBBI, DL, TII.get(IA64::PSEUDO_UNAT_SAVE))
        .setMIFlag(MachineInstr::FrameSetup);
  }

  if (StackSize > 0) {
    // Windows IA-64 requires probing stacks larger than one 8 KB page via
    // `.__chkstk` (size in r26, link register b7, sp unchanged).
    if (NeedsChkStk) {
      BuildMI(MBB, MBBI, DL, TII.get(IA64::PSEUDO_CHKSTK))
          .addImm(static_cast<int64_t>(StackSize))
          .setMIFlag(MachineInstr::FrameSetup);
    }
    // r26 is a volatile scratch register never live-in at function entry.
    emitSPAdjust(MBB, MBBI, DL, TII, -static_cast<int64_t>(StackSize),
                 MachineInstr::FrameSetup, IA64::R26);
  }

  // Initialize frame pointer r7 AFTER callee-save spills (so caller's r7
  // has already been preserved via st8.spill). In a parent function r7 = sp;
  // in an outlined WinEH funclet r7 = r32 - StackSize (= parent's sp) so all
  // parent FrameIndex accesses and llvm.localaddress resolve identically.
  if (HasFP) {
    MachineBasicBlock::iterator AfterSpills = MBBI;
    while (AfterSpills != MBB.end() &&
           AfterSpills->getFlag(MachineInstr::FrameSetup))
      ++AfterSpills;
    if (IsFunclet) {
      int64_t NegStack = -static_cast<int64_t>(StackSize);
      if (isInt<14>(NegStack)) {
        BuildMI(MBB, AfterSpills, DL, TII.get(IA64::ADDS), IA64::R7)
            .addImm(NegStack)
            .addReg(IA64::R32)
            .addReg(IA64::P0)
            .setMIFlag(MachineInstr::FrameSetup);
      } else {
        if (isInt<22>(NegStack)) {
          BuildMI(MBB, AfterSpills, DL, TII.get(IA64::ADDL), IA64::R26)
              .addImm(NegStack)
              .addReg(IA64::R0)
              .addReg(IA64::P0)
              .setMIFlag(MachineInstr::FrameSetup);
        } else {
          BuildMI(MBB, AfterSpills, DL, TII.get(IA64::MOVL), IA64::R26)
              .addImm(NegStack)
              .addReg(IA64::P0)
              .setMIFlag(MachineInstr::FrameSetup);
        }
        BuildMI(MBB, AfterSpills, DL, TII.get(IA64::ADD), IA64::R7)
            .addReg(IA64::R32)
            .addReg(IA64::R26, RegState::Kill)
            .addReg(IA64::P0)
            .setMIFlag(MachineInstr::FrameSetup);
      }
    } else {
      BuildMI(MBB, AfterSpills, DL, TII.get(IA64::ADDS), IA64::R7)
          .addImm(0)
          .addReg(IA64::R12)
          .addReg(IA64::P0)
          .setMIFlag(MachineInstr::FrameSetup);
    }
  }
}

void IA64FrameLowering::emitEpilogue(MachineFunction &MF,
                                     MachineBasicBlock &MBB) const {
  MachineFrameInfo &MFI = MF.getFrameInfo();
  IA64MachineFunctionInfo *IA64MFI = MF.getInfo<IA64MachineFunctionInfo>();
  const TargetInstrInfo &TII = *STI.getInstrInfo();

  MachineBasicBlock::iterator TermIt = MBB.getFirstTerminator();
  DebugLoc DL = (TermIt != MBB.end()) ? TermIt->getDebugLoc() : DebugLoc();

  const bool IsFuncletReturn =
      TermIt != MBB.end() && (TermIt->getOpcode() == IA64::CATCHRET ||
                              TermIt->getOpcode() == IA64::CLEANUPRET);
  bool HasCalls = IA64MFI->getHasCalls() || functionHasRealCalls(MF);
  bool HasFP = hasFP(MF);
  uint64_t StackSize = MFI.getStackSize();
  const bool UseVFrame =
      !IsFuncletReturn && HasFP &&
      (MFI.hasVarSizedObjects() ||
       MF.getSubtarget().getRegisterInfo()->hasStackRealignment(MF));

  // Locate the start of PEI-inserted callee-save restores (FrameDestroy).
  MachineBasicBlock::iterator FirstDestroy = TermIt;
  while (FirstDestroy != MBB.begin()) {
    auto Prev = std::prev(FirstDestroy);
    if (!Prev->getFlag(MachineInstr::FrameDestroy))
      break;
    FirstDestroy = Prev;
  }

  // Restore sp from r7 BEFORE callee-save restores when dynamic allocas moved
  // sp. Never do this in a funclet epilogue (r7 holds parent's sp, not the
  // funclet's sp).
  if (UseVFrame) {
    BuildMI(MBB, FirstDestroy, DL, TII.get(IA64::ADDS), IA64::R12)
        .addImm(0)
        .addReg(IA64::R7)
        .addReg(IA64::P0)
        .setMIFlag(MachineInstr::FrameDestroy);
  }

  // Determine whether b0 and ar.pfs must be restored before emitting SP
  // restoration so PSEUDO_RP_RESTORE (`mov.ret b0`, I0-only) can be placed
  // BEFORE `adds r12` / PSEUDO_SP_RESTORE while PSEUDO_PFS_RESTORE
  // (`mov.i ar.pfs`, I0-only) stays immediately before `br.ret` (0-cycle
  // bypass). Separating the two I0-only restores lets `mov.ret b0` pack with
  // preceding ops and lets `[adds r12 | mov.i ar.pfs | br.ret]` form a 0-NOP
  // `.mib` bundle.
  // On pre-call early-return paths (no call, inline asm, or B0/AR64 clobber
  // on any CFG path from function entry to this return block), IA-64 `alloc`
  // and `mov rSave = b0` leave hardware b0 and ar.pfs intact, so emitting
  // PSEUDO_RP_RESTORE / PSEUDO_PFS_RESTORE here is redundant (and omitting
  // them before BranchFolder prevents tail-merging clean early returns into
  // post-call epilogues).
  const bool NeedsChkStk =
      needsStaticWinChkStk(MF, STI, IA64MFI, StackSize);
  bool NeedRpPfsRestore = HasCalls || MF.hasEHFunclets() || IsFuncletReturn;
  if (NeedRpPfsRestore && !IsFuncletReturn && !MF.hasEHFunclets() &&
      !NeedsChkStk && !MBB.isEHPad() &&
      !MF.getFunction().hasFnAttribute(Attribute::Naked) &&
      TermIt != MBB.end() && TermIt->isReturn()) {
    auto instrClobbersRpOrPfs = [](const MachineInstr &MI) -> bool {
      unsigned Opc = MI.getOpcode();
      if (isRealCallInstr(MI) || MI.isInlineAsm() ||
          Opc == IA64::PSEUDO_CHKSTK || Opc == IA64::PSEUDO_CHKSTK_REG)
        return true;
      if (Opc == IA64::PSEUDO_RP_RESTORE || Opc == IA64::PSEUDO_PFS_RESTORE)
        return false;
      for (const MachineOperand &MO : MI.operands()) {
        if (MO.isReg() && MO.isDef() && MO.getReg().isPhysical() &&
            (MO.getReg() == IA64::B0 || MO.getReg() == IA64::AR64))
          return true;
      }
      return false;
    };
    bool Dirty = false;
    for (auto It = MBB.begin(); It != TermIt; ++It) {
      if (instrClobbersRpOrPfs(*It)) {
        Dirty = true;
        break;
      }
    }
    SmallPtrSet<MachineBasicBlock *, 16> Ancestors;
    if (!Dirty) {
      SmallVector<MachineBasicBlock *, 16> WL;
      for (MachineBasicBlock *Pred : MBB.predecessors()) {
        if (Ancestors.insert(Pred).second)
          WL.push_back(Pred);
      }
      while (!WL.empty() && !Dirty) {
        MachineBasicBlock *Cur = WL.pop_back_val();
        if (Cur->isEHPad() || Cur->isEHFuncletEntry()) {
          Dirty = true;
          break;
        }
        for (const MachineInstr &MI : *Cur) {
          if (instrClobbersRpOrPfs(MI)) {
            Dirty = true;
            break;
          }
        }
        if (Dirty)
          break;
        for (MachineBasicBlock *Pred : Cur->predecessors()) {
          if (Ancestors.insert(Pred).second)
            WL.push_back(Pred);
        }
      }
    }
    if (!Dirty) {
      NeedRpPfsRestore = false;
      // Record the implicit B0 use on the return pseudo and propagate B0
      // live-in across clean ancestors -> MBB so MachineVerifier and
      // LivePhysRegs (e.g. recomputeLiveIns in SuperblockHoist) keep B0 live
      // into PSEUDO_RET without PSEUDO_RP_RESTORE.
      if (TermIt != MBB.end() && !TermIt->readsRegister(IA64::B0, /*TRI=*/nullptr))
        TermIt->addOperand(MF, MachineOperand::CreateReg(
                                   IA64::B0, /*isDef=*/false, /*isImp=*/true));
      if (!MBB.isLiveIn(IA64::B0))
        MBB.addLiveIn(IA64::B0);
      for (MachineBasicBlock *Anc : Ancestors) {
        if (!Anc->isLiveIn(IA64::B0))
          Anc->addLiveIn(IA64::B0);
        for (MachineInstr &MI : *Anc) {
          for (MachineOperand &MO : MI.operands()) {
            if (MO.isReg() && MO.isUse() && MO.isKill() &&
                MO.getReg() == IA64::B0)
              MO.setIsKill(false);
          }
        }
      }
      for (auto It = MBB.begin(); It != TermIt; ++It) {
        for (MachineOperand &MO : It->operands()) {
          if (MO.isReg() && MO.isUse() && MO.isKill() &&
              MO.getReg() == IA64::B0)
            MO.setIsKill(false);
        }
      }
    }
  }

  // Emit `mov.ret b0 = rSaveRp` before SP restoration to avoid I0 conflict
  // with `mov.i ar.pfs = rSavePfs` and give b0 earlier branch-predictor setup.
  if (NeedRpPfsRestore) {
    BuildMI(MBB, TermIt, DL, TII.get(IA64::PSEUDO_RP_RESTORE))
        .setMIFlag(MachineInstr::FrameDestroy);
  }

  // Restore sp to entry sp (psp) AFTER callee-save restores.
  if (UseVFrame) {
    BuildMI(MBB, TermIt, DL, TII.get(IA64::PSEUDO_SP_RESTORE))
        .setMIFlag(MachineInstr::FrameDestroy);
  } else if (StackSize > 0) {
    // r26 is a volatile scratch register never live-out at function return.
    emitSPAdjust(MBB, TermIt, DL, TII, static_cast<int64_t>(StackSize),
                 MachineInstr::FrameDestroy, IA64::R26);
  }

  // Restore caller's ar.unat if it was saved in emitPrologue (no GR CSR fill).
  if (!IsFuncletReturn && IA64MFI->getNeedsUnatSave() &&
      !hasGRCalleeSavedSpill(MFI)) {
    BuildMI(MBB, TermIt, DL, TII.get(IA64::PSEUDO_UNAT_RESTORE))
        .setMIFlag(MachineInstr::FrameDestroy);
  }

  // Restore caller's callee-saved ar.lc (AR65) if saved in prologue.
  if (!IsFuncletReturn && IA64MFI->getNeedsLcSave()) {
    BuildMI(MBB, TermIt, DL, TII.get(IA64::PSEUDO_LC_RESTORE))
        .setMIFlag(MachineInstr::FrameDestroy);
  }

  // Emit `mov.i ar.pfs = rSavePfs` immediately before `br.ret` (0-cycle bypass).
  if (NeedRpPfsRestore || NeedsChkStk) {
    BuildMI(MBB, TermIt, DL, TII.get(IA64::PSEUDO_PFS_RESTORE))
        .setMIFlag(MachineInstr::FrameDestroy);
  }
}

//===----------------------------------------------------------------------===//
// IA64RSEFrameFinalizer Pass (Post-PEI Stacked Register Compaction & `alloc`)
//===----------------------------------------------------------------------===//

static bool runIA64RSEFrameFinalizer(MachineFunction &MF) {
  IA64MachineFunctionInfo *IA64MFI = MF.getInfo<IA64MachineFunctionInfo>();
  const IA64Subtarget &STI = MF.getSubtarget<IA64Subtarget>();
  const TargetInstrInfo &TII = *STI.getInstrInfo();

  if (MF.empty())
    return false;

  // Step 1: Discover incoming parameter count (pinned at R32..R{32+NumIns-1}),
  // used extra stacked locals in R32..R119, outgoing virtual registers
  // OUT0..OUT7, and required special stacked local save slots.
  unsigned NumIns = std::min(IA64MFI->getNumIns(), 8U);
  for (const auto &LI : MF.front().liveins()) {
    if (LI.PhysReg >= IA64::R32 && LI.PhysReg <= IA64::R39) {
      unsigned Slot = (LI.PhysReg - IA64::R32) + 1;
      NumIns = std::max(NumIns, Slot);
    }
  }
  const bool HasFunclets = MF.hasEHFunclets();
  if (HasFunclets) {
    // Windows IA-64 funclets receive EstablisherFrame.MemoryStackFp in r32,
    // BackingStoreFp in r33, and AbnormalTermination in r34 (for SEH finally).
    // Reserve at least 3 input slots so compacted locals and Save*Regs never
    // overwrite incoming funclet arguments before the funclet prologue runs.
    NumIns = std::max(NumIns, 3U);
  }

  unsigned NumOuts = std::min(IA64MFI->getNumOuts(), 8U);
  std::set<MCRegister> UsedExtraLocals;
  bool HasCalls = IA64MFI->getHasCalls();
  bool NeedPfsSave = false;
  bool NeedRpSave = false;
  bool NeedGpSave = false;
  bool NeedSpSave = false;
  bool NeedUnatSave = IA64MFI->getNeedsUnatSave();
  bool NeedPriUnatSave = IA64MFI->getNeedsPriUnatSave();
  bool NeedPrSave = IA64MFI->getNeedsPrSave();
  bool NeedLcSave = IA64MFI->getNeedsLcSave();
  bool SawPseudoPrSave = false;
  bool HasInlineAsm = false;
  bool HasGetOrSetReg = false;
  bool HasChkStk = false;

  MachineBasicBlock *UniqueFrameSetupMBB = nullptr;
  bool MultipleFrameSetupMBBs = false;
  bool EntryHasFrameSetup = false;
  MachineBasicBlock *SaveLcMBB = nullptr;
  bool MultipleLcSaveMBBs = false;
  SmallPtrSet<MachineBasicBlock *, 4> LcRestoreMBBs;

  auto recordReg = [&](MCRegister Reg) {
    if (Reg >= IA64::R32 + NumIns && Reg <= IA64::R111)
      UsedExtraLocals.insert(Reg);
    else if (Reg >= IA64::OUT0 && Reg <= IA64::OUT7)
      NumOuts = std::max(NumOuts, static_cast<unsigned>(Reg - IA64::OUT0) + 1);
  };

  for (MachineBasicBlock &MBB : MF) {
    for (const auto &LI : MBB.liveins())
      recordReg(LI.PhysReg);
    bool BlockHasFrameSetup = false;
    for (const MachineInstr &MI : MBB) {
      if (MI.isInlineAsm())
        HasInlineAsm = true;
      if (MI.getFlag(MachineInstr::FrameSetup))
        BlockHasFrameSetup = true;
      if (isRealCallInstr(MI))
        HasCalls = true;
      switch (MI.getOpcode()) {
      case IA64::PSEUDO_PFS_SAVE:
      case IA64::PSEUDO_PFS_RESTORE:
        NeedPfsSave = true;
        break;
      case IA64::PSEUDO_RP_SAVE:
      case IA64::PSEUDO_RP_RESTORE:
        NeedRpSave = true;
        break;
      case IA64::PSEUDO_GP_SAVE:
      case IA64::PSEUDO_GP_RESTORE:
        NeedGpSave = true;
        break;
      case IA64::PSEUDO_SP_SAVE:
      case IA64::PSEUDO_SP_RESTORE:
        NeedSpSave = true;
        break;
      case IA64::PSEUDO_UNAT_SAVE:
      case IA64::PSEUDO_UNAT_RESTORE:
        NeedUnatSave = true;
        break;
      case IA64::PSEUDO_PRIUNAT_SAVE:
      case IA64::PSEUDO_PRIUNAT_RESTORE:
        NeedPriUnatSave = true;
        break;
      case IA64::PSEUDO_PR_SAVE:
        SawPseudoPrSave = true;
        NeedPrSave = true;
        break;
      case IA64::PSEUDO_PR_RESTORE:
        NeedPrSave = true;
        break;
      case IA64::PSEUDO_LC_SAVE:
        NeedLcSave = true;
        if (!SaveLcMBB)
          SaveLcMBB = &MBB;
        else if (SaveLcMBB != &MBB)
          MultipleLcSaveMBBs = true;
        break;
      case IA64::PSEUDO_LC_RESTORE:
        NeedLcSave = true;
        LcRestoreMBBs.insert(&MBB);
        break;
      case IA64::PSEUDO_CHKSTK:
      case IA64::PSEUDO_CHKSTK_REG:
        HasChkStk = true;
        break;
      case IA64::PSEUDO_GETREG:
      case IA64::PSEUDO_SETREG: {
        HasGetOrSetReg = true;
        unsigned ImmOp = (MI.getOpcode() == IA64::PSEUDO_GETREG) ? 1 : 0;
        uint64_t CVReg = static_cast<uint64_t>(MI.getOperand(ImmOp).getImm());
        if (CVReg >= 1056 && CVReg <= 1151) {
          // Stacked GR r32..r127 accessed via llvm.ia64.getreg/setreg: ensure
          // RSE `alloc` covers at least up to this stacked register index
          // without shifting its physical register number.
          unsigned MinSlots = static_cast<unsigned>(CVReg - 1056) + 1;
          if (MinSlots > 80)
            report_fatal_error(
                "IA-64 getreg/setreg stacked register r" +
                Twine(32 + MinSlots - 1) +
                " lies in reserved RSE save/output range (r112..r127)");
          for (unsigned K = NumIns; K < MinSlots; ++K)
            UsedExtraLocals.insert(IA64::R32 + K);
          NeedPfsSave = true;
        }
        break;
      }
      default:
        break;
      }
      for (const MachineOperand &MO : MI.operands()) {
        if (MO.isReg() && MO.getReg().isPhysical())
          recordReg(MO.getReg().asMCReg());
      }
    }
    if (BlockHasFrameSetup) {
      if (&MBB == &MF.front())
        EntryHasFrameSetup = true;
      if (!UniqueFrameSetupMBB)
        UniqueFrameSetupMBB = &MBB;
      else if (UniqueFrameSetupMBB != &MBB)
        MultipleFrameSetupMBBs = true;
    }
  }

  if (HasCalls || HasFunclets) {
    NeedPfsSave = true;
    NeedRpSave = true;
    if (!STI.hasConstantGP() && !STI.hasAutoPIC() &&
        (HasFunclets || HasChkStk || HasInlineAsm ||
         functionNeedsGpSave(MF, STI)))
      NeedGpSave = true;
  }

  // Query rotating-register `br.ctop` SWP requirements before finalizing the
  // RSE partition so `sor` (multiple of 8), static stacked local offsets
  // (`>= r(32 + sor)`), incoming-argument evacuation copies, and callee-saved
  // `pr` preservation are accounted for atomically in one `alloc`.
  // Never engage rotating SWP if ShrinkWrap already relocated FrameSetup away
  // from MF.front(), as forcing `alloc` into MF.front() would split the SCRA
  // prologue across two blocks.
  bool EntryHasDelayedFrameSetup = false;
  if (EntryHasFrameSetup && !HasFunclets) {
    for (const MachineInstr &MI : MF.front()) {
      if (MI.isDebugInstr() || MI.isMetaInstruction())
        continue;
      if (MI.getFlag(MachineInstr::FrameSetup))
        break;
      if (MI.isBranch() || MI.isReturn() || MI.isCall() || MI.isTerminator()) {
        EntryHasDelayedFrameSetup = true;
        break;
      }
    }
  }

  const bool HasRelocatedFrameSetup =
      (!EntryHasFrameSetup && UniqueFrameSetupMBB &&
       UniqueFrameSetupMBB != &MF.front()) ||
      MultipleFrameSetupMBBs || EntryHasDelayedFrameSetup;
  unsigned RotGRs = 0;
  bool RotNeedsPrSave = false;
  SmallPtrSet<const MachineBasicBlock *, 4> RotLoopMBBs;
  if (isIA64RotatingSWPEnabled() &&
      MF.getTarget().getOptLevel() >= CodeGenOptLevel::Default &&
      !HasFunclets && !HasInlineAsm && !HasGetOrSetReg &&
      !HasRelocatedFrameSetup &&
      !MF.getFunction().hasFnAttribute(Attribute::Naked) &&
      MF.front().pred_empty()) {
    unsigned PlannedRotGRs = 0;
    bool PlannedPrSave = false;
    SmallPtrSet<const MachineBasicBlock *, 4> PlannedLoopMBBs;
    if (analyzeIA64RotatingSWPFunction(MF, PlannedRotGRs, PlannedPrSave,
                                       &PlannedLoopMBBs)) {
      unsigned SpecialSaves =
          1U + (NeedRpSave ? 1U : 0U) + (NeedGpSave ? 1U : 0U) +
          (NeedSpSave ? 1U : 0U) + (NeedUnatSave ? 1U : 0U) +
          (NeedPriUnatSave ? 1U : 0U) +
          ((NeedPrSave || PlannedPrSave) ? 1U : 0U) +
          (NeedLcSave ? 1U : 0U);
      unsigned WorstCaseSof =
          PlannedRotGRs + NumIns +
          static_cast<unsigned>(UsedExtraLocals.size()) + SpecialSaves +
          NumOuts;
      if (WorstCaseSof <= 96) {
        RotGRs = PlannedRotGRs;
        RotNeedsPrSave = PlannedPrSave;
        RotLoopMBBs = std::move(PlannedLoopMBBs);
        if (RotNeedsPrSave)
          NeedPrSave = true;
      }
    }
  }
  const bool HasRotatingSWP = RotNeedsPrSave || RotGRs > 0;

  // If `ar.lc` preservation is the sole reason this leaf function would emit
  // `alloc`, save/restore `ar.lc` in a completely unused volatile scratch GR
  // (`r31..r14`) with a standard SCRA Format P3 `lc_gr` unwind descriptor and
  // keep `UsesAlloc = false` (sof = 0).
  MCRegister FreeScratchLcReg;
  SmallPtrSet<const MachineBasicBlock *, 16> LcPrePrologue;
  SmallPtrSet<const MachineBasicBlock *, 8> LcPostEpilogue;
  const bool LcOnlyAlloc =
      NeedLcSave && !HasCalls && !HasFunclets && !HasChkStk &&
      !IA64MFI->getForceAlloc() && UsedExtraLocals.empty() && NumOuts == 0 &&
      !NeedPfsSave && !NeedRpSave && !NeedGpSave && !NeedSpSave &&
      !NeedUnatSave && !NeedPriUnatSave && !NeedPrSave && !HasRotatingSWP &&
      !HasInlineAsm && !HasGetOrSetReg &&
      !MF.getFunction().hasFnAttribute(Attribute::Naked) && SaveLcMBB &&
      !MultipleLcSaveMBBs &&
      (SaveLcMBB != &MF.front() || SaveLcMBB->pred_empty());

  if (LcOnlyAlloc) {
    const MachineRegisterInfo &MRI = MF.getRegInfo();
    SmallDenseSet<MCRegister, 32> UsedScratchGRs;
    for (unsigned R = IA64::R14; R <= IA64::R31; ++R)
      if (MRI.isReserved(MCRegister(R)))
        UsedScratchGRs.insert(MCRegister(R));
    for (const MachineBasicBlock &MBB : MF) {
      for (const auto &LI : MBB.liveins())
        if (LI.PhysReg >= IA64::R14 && LI.PhysReg <= IA64::R31)
          UsedScratchGRs.insert(LI.PhysReg);
      for (const MachineInstr &MI : MBB) {
        for (const MachineOperand &MO : MI.operands()) {
          if (MO.isReg() && MO.getReg().isPhysical()) {
            MCRegister Reg = MO.getReg().asMCReg();
            if (Reg >= IA64::R14 && Reg <= IA64::R31)
              UsedScratchGRs.insert(Reg);
          } else if (MO.isRegMask()) {
            for (unsigned R = IA64::R14; R <= IA64::R31; ++R)
              if (MO.clobbersPhysReg(MCRegister(R)))
                UsedScratchGRs.insert(MCRegister(R));
          }
        }
      }
    }

    MCRegister CandReg;
    for (unsigned R = IA64::R31; R >= IA64::R14; --R) {
      if (!UsedScratchGRs.contains(MCRegister(R))) {
        CandReg = MCRegister(R);
        break;
      }
    }

    if (CandReg.isValid()) {
      bool LayoutSafe = true;
      if (SaveLcMBB != &MF.front()) {
        collectPrePrologueMBBs(MF, SaveLcMBB, LcPrePrologue);
        bool Reachable = false;
        for (const MachineBasicBlock *PreBB : LcPrePrologue) {
          for (const MachineBasicBlock *Succ : PreBB->successors())
            if (Succ == SaveLcMBB)
              Reachable = true;
        }
        if (!Reachable)
          LayoutSafe = false;
      }
      if (LayoutSafe && !LcRestoreMBBs.empty()) {
        SmallVector<const MachineBasicBlock *, 8> Worklist;
        for (const MachineBasicBlock *RMBB : LcRestoreMBBs) {
          if (LcPrePrologue.count(RMBB)) {
            LayoutSafe = false;
            break;
          }
          for (const MachineBasicBlock *Succ : RMBB->successors()) {
            if (Succ != SaveLcMBB && LcPostEpilogue.insert(Succ).second)
              Worklist.push_back(Succ);
          }
        }
        while (LayoutSafe && !Worklist.empty()) {
          const MachineBasicBlock *Cur = Worklist.pop_back_val();
          for (const MachineBasicBlock *Succ : Cur->successors()) {
            if (Succ != SaveLcMBB && LcPostEpilogue.insert(Succ).second)
              Worklist.push_back(Succ);
          }
        }
        for (const MachineBasicBlock *RMBB : LcRestoreMBBs)
          if (LcPostEpilogue.count(RMBB))
            LayoutSafe = false;
        if (LcPostEpilogue.count(SaveLcMBB))
          LayoutSafe = false;
      }
      if (LayoutSafe)
        FreeScratchLcReg = CandReg;
    }
  }

  bool NeedAlloc = HasCalls || HasFunclets || IA64MFI->getForceAlloc() ||
                   !UsedExtraLocals.empty() || NumOuts > 0 || NeedPfsSave ||
                   NeedRpSave || NeedGpSave || NeedSpSave || NeedUnatSave ||
                   NeedPriUnatSave || NeedPrSave ||
                   (NeedLcSave && !FreeScratchLcReg.isValid()) ||
                   HasRotatingSWP;

  // Scratch-only leaf functions need no `alloc` instruction at all, but `b0`
  // remains live from entry to every return block.
  if (!NeedAlloc) {
    IA64MFI->setNumIns(NumIns);
    IA64MFI->setNumLocals(0);
    IA64MFI->setNumOuts(0);
    IA64MFI->setNumRotGRs(0);
    IA64MFI->setHasRotatingSWP(false);
    IA64MFI->setUsesAlloc(false);
    IA64MFI->setSaveLcReg(FreeScratchLcReg);
    if (FreeScratchLcReg.isValid()) {
      for (MachineBasicBlock &MBB : MF) {
        for (auto I = MBB.begin(), E = MBB.end(); I != E;) {
          MachineInstr &MI = *I++;
          DebugLoc DL = MI.getDebugLoc();
          uint32_t MIFlags = MI.getFlags();
          if (MI.getOpcode() == IA64::PSEUDO_LC_SAVE) {
            BuildMI(MBB, MI, DL, TII.get(IA64::MOV_FROM_AR_I), FreeScratchLcReg)
                .addReg(IA64::AR65)
                .addReg(IA64::P0)
                .setMIFlags(MIFlags);
            MI.eraseFromParent();
          } else if (MI.getOpcode() == IA64::PSEUDO_LC_RESTORE) {
            BuildMI(MBB, MI, DL, TII.get(IA64::MOV_TO_AR_I), IA64::AR65)
                .addReg(FreeScratchLcReg)
                .addReg(IA64::P0)
                .setMIFlags(MIFlags);
            MI.eraseFromParent();
          }
        }
      }
      MF.getRegInfo().clearKillFlags(FreeScratchLcReg);
      for (MachineBasicBlock &MBB : MF) {
        if (&MBB != SaveLcMBB && !LcPrePrologue.count(&MBB) &&
            !LcPostEpilogue.count(&MBB) && !MBB.isLiveIn(FreeScratchLcReg))
          MBB.addLiveIn(FreeScratchLcReg);
      }
    }
    MF.getRegInfo().clearKillFlags(IA64::B0);
    for (MachineBasicBlock &MBB : MF)
      if (!MBB.isLiveIn(IA64::B0))
        MBB.addLiveIn(IA64::B0);
    return true;
  }

  // Determine whether ShrinkWrap relocated the prologue to a unique non-entry
  // block whose pre-prologue paths never touch stacked locals/calls/frame ops.
  MachineBasicBlock *AllocMBB = &MF.front();
  bool IsShrinkWrapped = false;
  SmallPtrSet<const MachineBasicBlock *, 16> PrePrologue;
  if (!HasFunclets && !HasRotatingSWP && !EntryHasFrameSetup &&
      !MultipleFrameSetupMBBs && UniqueFrameSetupMBB &&
      UniqueFrameSetupMBB != &MF.front()) {
    collectPrePrologueMBBs(MF, UniqueFrameSetupMBB, PrePrologue);
    bool Reachable = false;
    bool SafePrePrologue = true;
    for (const MachineBasicBlock *PreBB : PrePrologue) {
      for (const MachineBasicBlock *Succ : PreBB->successors())
        if (Succ == UniqueFrameSetupMBB)
          Reachable = true;
      if (blockUsesStackedOrCallBeforeAlloc(*PreBB, NumIns,
                                            /*RejectFrameFlags=*/true)) {
        SafePrePrologue = false;
        break;
      }
    }
    if (Reachable && SafePrePrologue) {
      AllocMBB = UniqueFrameSetupMBB;
      IsShrinkWrapped = true;
    } else {
      PrePrologue.clear();
    }
  }

  // Step 2: Compact used stacked locals densely right after in0..in{NumIns-1}
  // (or after the rotating GR bank r32..r(32+RotGRs-1) when rotating SWP is
  // active, evacuating incoming arguments into static locals >= r(32+RotGRs)),
  // then assign dedicated stacked locals for ar.pfs, b0, gp, sp, ar.unat, pr, lc.
  DenseMap<MCRegister, MCRegister> Remap;
  SmallVector<std::pair<MCRegister, MCRegister>, 8> EvacInCopies;
  unsigned NextSlot = (RotGRs > 0) ? RotGRs : NumIns;

  if (RotGRs > 0) {
    for (unsigned K = 0; K < NumIns; ++K) {
      MCRegister OrigIn = IA64::R32 + K;
      MCRegister EvacReg = IA64::R32 + NextSlot++;
      Remap[OrigIn] = EvacReg;
      if (AllocMBB->isLiveIn(OrigIn))
        EvacInCopies.emplace_back(EvacReg, OrigIn);
    }
  }

  for (MCRegister OldReg : UsedExtraLocals) {
    MCRegister NewReg = IA64::R32 + NextSlot++;
    Remap[OldReg] = NewReg;
  }

  auto findSafeDelayedAllocInsertPt =
      [&](MachineBasicBlock &EntryMBB) -> MachineBasicBlock::iterator {
    if (IsShrinkWrapped || !EntryHasDelayedFrameSetup || HasFunclets ||
        &EntryMBB != &MF.front())
      return EntryMBB.begin();
    MachineBasicBlock::iterator FirstSetup = EntryMBB.end();
    for (auto It = EntryMBB.begin(), E = EntryMBB.end(); It != E; ++It) {
      if (It->isDebugInstr() || It->isMetaInstruction())
        continue;
      if (It->getFlag(MachineInstr::FrameSetup)) {
        FirstSetup = It;
        break;
      }
      if (instrUsesStackedOrCallBeforeAlloc(*It, NumIns,
                                            /*RejectFrameFlags=*/true))
        return EntryMBB.begin();
    }
    return (FirstSetup != EntryMBB.end()) ? FirstSetup : EntryMBB.begin();
  };

  // In call-free leaf functions that never modify ar.pfs, target a dead
  // volatile scratch GR on `alloc` instead of consuming a stacked local for
  // SavePfsReg (SCRA unwind defaults ar.pfs to hardware ar.pfs).
  MCRegister SavePfsReg;
  MCRegister DeadScratchPfsReg;
  if (!HasCalls && !HasFunclets && !NeedPfsSave && !HasInlineAsm &&
      !HasGetOrSetReg && MF.getRegInfo().tracksLiveness()) {
    const TargetRegisterInfo *TRI = STI.getRegisterInfo();
    const MachineRegisterInfo &MRI = MF.getRegInfo();
    MachineBasicBlock::iterator StopIt = findSafeDelayedAllocInsertPt(*AllocMBB);
    LivePhysRegs LPR(*TRI);
    LPR.addLiveOuts(*AllocMBB);
    for (auto It = AllocMBB->end(); It != StopIt;) {
      --It;
      LPR.stepBackward(*It);
    }
    static constexpr MCRegister ScratchPfsCands[] = {
        IA64::R14, IA64::R15, IA64::R16, IA64::R17, IA64::R18, IA64::R19,
        IA64::R20, IA64::R21, IA64::R22, IA64::R23, IA64::R24, IA64::R25,
        IA64::R26, IA64::R27, IA64::R28, IA64::R29, IA64::R30, IA64::R31,
        IA64::R2,  IA64::R3,  IA64::R8,  IA64::R9,  IA64::R10, IA64::R11};
    for (MCRegister Cand : ScratchPfsCands) {
      if (!MRI.isReserved(Cand) && !LPR.contains(Cand)) {
        DeadScratchPfsReg = Cand;
        break;
      }
    }
  }
  if (!DeadScratchPfsReg.isValid())
    SavePfsReg = IA64::R32 + NextSlot++;

  MCRegister SaveRpReg = NeedRpSave ? MCRegister(IA64::R32 + NextSlot++)
                                    : MCRegister();
  MCRegister SaveGpReg = NeedGpSave ? MCRegister(IA64::R32 + NextSlot++)
                                    : MCRegister();
  MCRegister SaveSpReg = NeedSpSave ? MCRegister(IA64::R32 + NextSlot++)
                                    : MCRegister();
  MCRegister SaveUnatReg = NeedUnatSave ? MCRegister(IA64::R32 + NextSlot++)
                                        : MCRegister();
  MCRegister SavePriUnatReg = NeedPriUnatSave
                                  ? MCRegister(IA64::R32 + NextSlot++)
                                  : MCRegister();
  MCRegister SavePrReg = NeedPrSave ? MCRegister(IA64::R32 + NextSlot++)
                                    : MCRegister();
  MCRegister SaveLcReg = NeedLcSave ? MCRegister(IA64::R32 + NextSlot++)
                                    : MCRegister();

  unsigned Sol = NextSlot;
  unsigned Sof = Sol + NumOuts;
  if (Sof > 96)
    report_fatal_error("IA-64 RSE frame exceeds hardware maximum of 96 stacked "
                       "registers (sof=" +
                       Twine(Sof) + ")");

  // Map virtual call output registers OUT0..OUT{NumOuts-1} to r{32+sol+k}.
  for (unsigned K = 0; K < NumOuts; ++K)
    Remap[IA64::OUT0 + K] = IA64::R32 + Sol + K;

  // Record finalized RSE layout in IA64MachineFunctionInfo.
  IA64MFI->setNumIns(NumIns);
  IA64MFI->setNumLocals(Sol - NumIns);
  IA64MFI->setNumOuts(NumOuts);
  IA64MFI->setNumRotGRs(RotGRs);
  IA64MFI->setHasRotatingSWP(HasRotatingSWP);
  IA64MFI->setUsesAlloc(true);
  IA64MFI->setHasCalls(HasCalls);
  IA64MFI->setSavePfsReg(SavePfsReg);
  IA64MFI->setSaveRpReg(SaveRpReg);
  IA64MFI->setSaveGpReg(SaveGpReg);
  IA64MFI->setSaveSpReg(SaveSpReg);
  IA64MFI->setSaveUnatReg(SaveUnatReg);
  IA64MFI->setSavePriUnatReg(SavePriUnatReg);
  IA64MFI->setSavePrReg(SavePrReg);
  IA64MFI->setSaveLcReg(SaveLcReg);

  // Step 3: Atomically rewrite all remapped physical register operands and MBB
  // live-in sets across the entire MachineFunction.
  for (MachineBasicBlock &MBB : MF) {
    if (!Remap.empty()) {
      SmallVector<MachineBasicBlock::RegisterMaskPair, 8> OrigLiveIns(
          MBB.liveins().begin(), MBB.liveins().end());
      SmallVector<MachineBasicBlock::RegisterMaskPair, 8> NewLiveIns;
      bool ChangedLI = false;
      for (const auto &LI : OrigLiveIns) {
        // When evacuating incoming args out of the rotating bank r32..r39,
        // keep the original incoming registers live-in to AllocMBB so the
        // entry evacuation copies read valid live-ins.
        if (RotGRs > 0 && &MBB == AllocMBB && LI.PhysReg >= IA64::R32 &&
            LI.PhysReg < IA64::R32 + NumIns) {
          NewLiveIns.push_back(LI);
          continue;
        }
        auto It = Remap.find(LI.PhysReg);
        if (It != Remap.end()) {
          NewLiveIns.push_back({It->second, LI.LaneMask});
          ChangedLI = true;
        } else {
          NewLiveIns.push_back(LI);
        }
      }
      if (ChangedLI) {
        for (const auto &LI : OrigLiveIns) {
          if (RotGRs > 0 && &MBB == AllocMBB && LI.PhysReg >= IA64::R32 &&
              LI.PhysReg < IA64::R32 + NumIns)
            continue;
          if (Remap.count(LI.PhysReg))
            MBB.removeLiveIn(LI.PhysReg);
        }
        for (const auto &LI : NewLiveIns)
          if (!MBB.isLiveIn(LI.PhysReg))
            MBB.addLiveIn(LI);
      }
    }

    SmallDenseSet<MCRegister, 8> DefinedOutRegs;
    for (MachineInstr &MI : MBB) {
      // First check uses of remapped OUT0..OUT7 registers: before this pass,
      // OUT0..OUT7 were reserved so generic passes (e.g. LivePhysRegs /
      // recomputeLiveIns) do not record them in MBB live-ins. Once remapped
      // to non-reserved stacked r(32+sol+k), ensure any live-through use has
      // its remapped register recorded in MBB live-ins.
      for (MachineOperand &MO : MI.operands()) {
        if (!MO.isReg() || !MO.getReg().isPhysical())
          continue;
        MCRegister OrigReg = MO.getReg().asMCReg();
        auto It = Remap.find(OrigReg);
        if (It != Remap.end()) {
          MCRegister NewReg = It->second;
          MO.setReg(NewReg);
          if (OrigReg >= IA64::OUT0 && OrigReg <= IA64::OUT7) {
            if (MO.isUse() && !MO.isUndef() && !DefinedOutRegs.contains(NewReg) &&
                !MBB.isLiveIn(NewReg))
              MBB.addLiveIn(NewReg);
          }
        }
      }
      for (const MachineOperand &MO : MI.operands()) {
        if (MO.isReg() && MO.isDef() && MO.getReg().isPhysical()) {
          MCRegister Reg = MO.getReg().asMCReg();
          if (Reg >= IA64::R32 + Sol && Reg < IA64::R32 + Sol + NumOuts)
            DefinedOutRegs.insert(Reg);
        }
      }
    }
  }

  // Step 3.5: Forward CFG Clean/Dirty dataflow for pre-call early-return
  // epilogue pruning. On IA-64, `alloc` and `mov rSave = b0` do not modify b0
  // or ar.pfs, so return blocks never reached through any call or clobber of
  // b0 / ar.pfs / preserved pr / gp can omit redundant epilogue restores while
  // keeping stack-pointer restoration (`adds r12`) and SCRA unwind intact.
  struct EarlyRetDirtyState {
    bool B0Dirty = false;
    bool AR64Dirty = false;
    bool PRDirty = false;
    bool GPDirty = false;

    bool operator==(const EarlyRetDirtyState &O) const {
      return B0Dirty == O.B0Dirty && AR64Dirty == O.AR64Dirty &&
             PRDirty == O.PRDirty && GPDirty == O.GPDirty;
    }
    void merge(const EarlyRetDirtyState &O) {
      B0Dirty |= O.B0Dirty;
      AR64Dirty |= O.AR64Dirty;
      PRDirty |= O.PRDirty;
      GPDirty |= O.GPDirty;
    }
  };

  auto isCalleeSavedPred = [](MCRegister Reg) -> bool {
    return (Reg >= IA64::P1 && Reg <= IA64::P5) ||
           (Reg >= IA64::P16 && Reg <= IA64::P63);
  };

  auto stepForwardDirty = [&](const MachineInstr &MI, EarlyRetDirtyState &S) {
    if (MI.isDebugInstr() || MI.isMetaInstruction())
      return;
    unsigned Opc = MI.getOpcode();
    switch (Opc) {
    case IA64::ALLOC:
    case IA64::PSEUDO_PFS_SAVE:
    case IA64::PSEUDO_RP_SAVE:
    case IA64::PSEUDO_GP_SAVE:
    case IA64::PSEUDO_PR_SAVE:
    case IA64::PSEUDO_SP_SAVE:
    case IA64::PSEUDO_UNAT_SAVE:
    case IA64::PSEUDO_PRIUNAT_SAVE:
    case IA64::PSEUDO_LC_SAVE:
    case IA64::PSEUDO_PFS_RESTORE:
    case IA64::PSEUDO_RP_RESTORE:
    case IA64::PSEUDO_GP_RESTORE:
    case IA64::PSEUDO_PR_RESTORE:
      return;
    case IA64::PSEUDO_CHKSTK:
    case IA64::PSEUDO_CHKSTK_REG:
      // __chkstk overwrites ar.pfs and b7, preserving b0, gp, and callee PRs.
      S.AR64Dirty = true;
      return;
    case IA64::PSEUDO_SETREG:
      S.B0Dirty = S.AR64Dirty = S.PRDirty = S.GPDirty = true;
      return;
    case IA64::MOV_TO_PR:
    case IA64::MOV_TO_PR_ROT:
    case IA64::CLRRRB:
    case IA64::CLRRRB_PR:
      S.PRDirty = true;
      break;
    default:
      break;
    }
    if (MI.isInlineAsm()) {
      S.B0Dirty = S.AR64Dirty = S.PRDirty = S.GPDirty = true;
      return;
    }
    if (MI.isCall()) {
      S.B0Dirty = true;
      S.AR64Dirty = true;
      S.GPDirty = true;
    }
    for (const MachineOperand &MO : MI.operands()) {
      if (MO.isRegMask()) {
        if (MO.clobbersPhysReg(IA64::B0))
          S.B0Dirty = true;
        if (MO.clobbersPhysReg(IA64::AR64))
          S.AR64Dirty = true;
        if (MO.clobbersPhysReg(IA64::R1))
          S.GPDirty = true;
        if (!S.PRDirty) {
          for (unsigned P = IA64::P1; P <= IA64::P63; ++P) {
            if (isCalleeSavedPred(MCRegister(P)) &&
                MO.clobbersPhysReg(MCRegister(P))) {
              S.PRDirty = true;
              break;
            }
          }
        }
        continue;
      }
      if (!MO.isReg() || !MO.isDef() || !MO.getReg().isPhysical())
        continue;
      MCRegister R = MO.getReg().asMCReg();
      if (R == IA64::B0)
        S.B0Dirty = true;
      else if (R == IA64::AR64)
        S.AR64Dirty = true;
      else if (R == IA64::R1)
        S.GPDirty = true;
      else if (isCalleeSavedPred(R))
        S.PRDirty = true;
    }
  };

  const bool EnableEarlyRetPrune =
      !HasFunclets && !MF.getFunction().hasFnAttribute(Attribute::Naked);
  DenseMap<const MachineBasicBlock *, EarlyRetDirtyState> DirtyIn, DirtyOut;
  if (EnableEarlyRetPrune) {
    for (const MachineBasicBlock &MBB : MF) {
      EarlyRetDirtyState Init;
      if (&MBB != &MF.front() &&
          (MBB.isEHPad() || MBB.isEHFuncletEntry() || MBB.pred_empty()))
        Init = {true, true, true, true};
      DirtyIn[&MBB] = Init;
      EarlyRetDirtyState Out = Init;
      if (RotLoopMBBs.count(&MBB))
        Out.PRDirty = true;
      for (const MachineInstr &MI : MBB)
        stepForwardDirty(MI, Out);
      DirtyOut[&MBB] = Out;
    }
    bool ChangedDF = true;
    while (ChangedDF) {
      ChangedDF = false;
      for (const MachineBasicBlock &MBB : MF) {
        if (&MBB == &MF.front() || MBB.isEHPad() || MBB.isEHFuncletEntry() ||
            MBB.pred_empty())
          continue;
        EarlyRetDirtyState NewIn;
        for (const MachineBasicBlock *Pred : MBB.predecessors())
          NewIn.merge(DirtyOut[Pred]);
        if (!(NewIn == DirtyIn[&MBB])) {
          DirtyIn[&MBB] = NewIn;
          EarlyRetDirtyState NewOut = NewIn;
          if (RotLoopMBBs.count(&MBB))
            NewOut.PRDirty = true;
          for (const MachineInstr &MI : MBB)
            stepForwardDirty(MI, NewOut);
          DirtyOut[&MBB] = NewOut;
          ChangedDF = true;
        }
      }
    }
  }

  // Step 4: Expand RSE save/restore pseudos using the assigned stacked locals,
  // pruning redundant pre-call restores on provably Clean early-return paths.
  SmallPtrSet<MachineBasicBlock *, 4> EpilogueRestoreMBBs;
  bool PrunedAnyRpRestore = false;
  for (MachineBasicBlock &MBB : MF) {
    EarlyRetDirtyState CurState = EnableEarlyRetPrune
                                      ? DirtyIn[&MBB]
                                      : EarlyRetDirtyState{true, true, true, true};
    if (RotLoopMBBs.count(&MBB))
      CurState.PRDirty = true;
    for (auto I = MBB.begin(), E = MBB.end(); I != E;) {
      MachineInstr &MI = *I++;
      DebugLoc DL = MI.getDebugLoc();
      uint32_t MIFlags = MI.getFlags();

      switch (MI.getOpcode()) {
      case IA64::PSEUDO_PFS_SAVE:
        // The entry `alloc SavePfsReg = ar.pfs, sof, sol, 0` saves ar.pfs.
        MI.eraseFromParent();
        break;
      case IA64::PSEUDO_PFS_RESTORE:
        if (EnableEarlyRetPrune && !CurState.AR64Dirty) {
          MI.eraseFromParent();
          break;
        }
        BuildMI(MBB, MI, DL, TII.get(IA64::MOV_TO_AR_I), IA64::AR64)
            .addReg(SavePfsReg)
            .addReg(IA64::P0)
            .setMIFlags(MIFlags);
        MI.eraseFromParent();
        break;
      case IA64::PSEUDO_RP_SAVE:
        BuildMI(MBB, MI, DL, TII.get(IA64::MOV_FROM_BR), SaveRpReg)
            .addReg(IA64::B0)
            .addReg(IA64::P0)
            .setMIFlags(MIFlags);
        MI.eraseFromParent();
        break;
      case IA64::PSEUDO_RP_RESTORE:
        if (EnableEarlyRetPrune && !CurState.B0Dirty) {
          PrunedAnyRpRestore = true;
          MI.eraseFromParent();
          break;
        }
        EpilogueRestoreMBBs.insert(&MBB);
        BuildMI(MBB, MI, DL, TII.get(IA64::MOV_RET_TO_BR_SPTK), IA64::B0)
            .addReg(SaveRpReg)
            .addImm(0)
            .addReg(IA64::P0)
            .setMIFlags(MIFlags);
        MI.eraseFromParent();
        break;
      case IA64::PSEUDO_GP_SAVE:
        if (SaveGpReg.isValid())
          BuildMI(MBB, MI, DL, TII.get(IA64::ADDS), SaveGpReg)
              .addImm(0)
              .addReg(IA64::R1)
              .addReg(IA64::P0)
              .setMIFlags(MIFlags);
        MI.eraseFromParent();
        break;
      case IA64::PSEUDO_GP_RESTORE:
        if (EnableEarlyRetPrune && !CurState.GPDirty) {
          MI.eraseFromParent();
          break;
        }
        if (SaveGpReg.isValid())
          BuildMI(MBB, MI, DL, TII.get(IA64::ADDS), IA64::R1)
              .addImm(0)
              .addReg(SaveGpReg)
              .addReg(IA64::P0)
              .setMIFlags(MIFlags);
        MI.eraseFromParent();
        break;
      case IA64::PSEUDO_SP_SAVE:
        BuildMI(MBB, MI, DL, TII.get(IA64::ADDS), SaveSpReg)
            .addImm(0)
            .addReg(IA64::R12)
            .addReg(IA64::P0)
            .setMIFlags(MIFlags);
        MI.eraseFromParent();
        break;
      case IA64::PSEUDO_SP_RESTORE:
        BuildMI(MBB, MI, DL, TII.get(IA64::ADDS), IA64::R12)
            .addImm(0)
            .addReg(SaveSpReg)
            .addReg(IA64::P0)
            .setMIFlags(MIFlags);
        MI.eraseFromParent();
        break;
      case IA64::PSEUDO_UNAT_SAVE:
        BuildMI(MBB, MI, DL, TII.get(IA64::MOV_FROM_AR_M), SaveUnatReg)
            .addReg(IA64::AR36)
            .addReg(IA64::P0)
            .setMIFlags(MIFlags);
        MI.eraseFromParent();
        break;
      case IA64::PSEUDO_UNAT_RESTORE:
        BuildMI(MBB, MI, DL, TII.get(IA64::MOV_TO_AR_M), IA64::AR36)
            .addReg(SaveUnatReg)
            .addReg(IA64::P0)
            .setMIFlags(MIFlags);
        MI.eraseFromParent();
        break;
      case IA64::PSEUDO_PRIUNAT_SAVE:
        BuildMI(MBB, MI, DL, TII.get(IA64::MOV_FROM_AR_M), SavePriUnatReg)
            .addReg(IA64::AR36)
            .addReg(IA64::P0)
            .setMIFlags(MIFlags);
        MI.eraseFromParent();
        break;
      case IA64::PSEUDO_PRIUNAT_RESTORE:
        BuildMI(MBB, MI, DL, TII.get(IA64::MOV_TO_AR_M), IA64::AR36)
            .addReg(SavePriUnatReg)
            .addReg(IA64::P0)
            .setMIFlags(MIFlags);
        MI.eraseFromParent();
        break;
      case IA64::PSEUDO_PR_SAVE: {
        auto SaveMI = BuildMI(MBB, MI, DL, TII.get(IA64::MOV_FROM_PR), SavePrReg)
                          .addReg(IA64::P0)
                          .setMIFlags(MIFlags);
        for (const MachineOperand &MO : MI.implicit_operands())
          if (MO.isReg())
            SaveMI.add(MO);
        MI.eraseFromParent();
        break;
      }
      case IA64::PSEUDO_PR_RESTORE: {
        if (EnableEarlyRetPrune && !CurState.PRDirty) {
          MI.eraseFromParent();
          break;
        }
        // Mask 0x1003e restores preserved predicates p1..p5 (bits 1..5) and
        // p16..p63 (bit 16) without modifying volatile scratch p6..p15.
        auto RestMI = BuildMI(MBB, MI, DL, TII.get(IA64::MOV_TO_PR))
                          .addReg(SavePrReg)
                          .addImm(0x1003E)
                          .addReg(IA64::P0)
                          .setMIFlags(MIFlags);
        for (const MachineOperand &MO : MI.implicit_operands())
          if (MO.isReg())
            RestMI.add(MO);
        MI.eraseFromParent();
        break;
      }
      case IA64::PSEUDO_LC_SAVE:
        BuildMI(MBB, MI, DL, TII.get(IA64::MOV_FROM_AR_I), SaveLcReg)
            .addReg(IA64::AR65)
            .addReg(IA64::P0)
            .setMIFlags(MIFlags);
        MI.eraseFromParent();
        break;
      case IA64::PSEUDO_LC_RESTORE:
        BuildMI(MBB, MI, DL, TII.get(IA64::MOV_TO_AR_I), IA64::AR65)
            .addReg(SaveLcReg)
            .addReg(IA64::P0)
            .setMIFlags(MIFlags);
        MI.eraseFromParent();
        break;
      case IA64::PSEUDO_RET:
      case IA64::PSEUDO_TAIL_CALL:
        if (RotNeedsPrSave && !SawPseudoPrSave &&
            (!EnableEarlyRetPrune || CurState.PRDirty)) {
          BuildMI(MBB, MI, DL, TII.get(IA64::MOV_TO_PR))
              .addReg(SavePrReg)
              .addImm(0x1003E)
              .addReg(IA64::P0)
              .setMIFlag(MachineInstr::FrameDestroy);
        }
        break;
      case IA64::PSEUDO_RET_COND:
        if (RotNeedsPrSave && !SawPseudoPrSave &&
            (!EnableEarlyRetPrune || CurState.PRDirty) &&
            MI.getNumOperands() >= 1 && MI.getOperand(0).isReg()) {
          MCRegister PredReg = MI.getOperand(0).getReg().asMCReg();
          BuildMI(MBB, MI, DL, TII.get(IA64::MOV_TO_PR))
              .addReg(SavePrReg)
              .addImm(0x1003E)
              .addReg(PredReg)
              .setMIFlag(MachineInstr::FrameDestroy);
        }
        break;
      case IA64::CLEANUPRET:
      case IA64::CATCHRET:
        // Record the implicit B0 use post-PEI (once PSEUDO_RP_RESTORE has
        // defined B0) so MachineVerifier and LivePhysRegs track B0 accurately.
        if (!MI.readsRegister(IA64::B0, /*TRI=*/nullptr))
          MI.addOperand(MF, MachineOperand::CreateReg(
                                IA64::B0, /*isDef=*/false, /*isImp=*/true));
        break;
      default:
        if (EnableEarlyRetPrune)
          stepForwardDirty(MI, CurState);
        break;
      }
    }
  }

  // Step 5: Emit `alloc` at the start of the prologue (AllocMBB->begin(), or
  // right before the first FrameSetup instruction if IfConverter merged a
  // pre-prologue diamond/early-exit before SavePoint into MF.front()) AND at
  // every outlined EH funclet entry block (satisfying IA-64's PlaceFirst rule),
  // maintain accurate MBB live-ins, and restore gp (r1) at parent EH resumption
  // blocks.
  unsigned SorField = RotGRs >> 3;
  auto emitEntryAlloc = [&](MachineBasicBlock &EntryMBB,
                            MachineBasicBlock::iterator InsertPt)
      -> MachineBasicBlock::iterator {
    if (!EntryMBB.isLiveIn(IA64::B0))
      EntryMBB.addLiveIn(IA64::B0);
    if (SavePfsReg.isValid()) {
      return BuildMI(EntryMBB, InsertPt, DebugLoc(), TII.get(IA64::ALLOC),
                     SavePfsReg)
          .addImm(Sof)
          .addImm(Sol)
          .addImm(SorField)
          .setMIFlag(MachineInstr::FrameSetup)
          ->getIterator();
    }
    return BuildMI(EntryMBB, InsertPt, DebugLoc(), TII.get(IA64::ALLOC))
        .addReg(DeadScratchPfsReg, RegState::Define | RegState::Dead)
        .addImm(Sof)
        .addImm(Sol)
        .addImm(SorField)
        .setMIFlag(MachineInstr::FrameSetup)
        ->getIterator();
  };

  MachineBasicBlock::iterator AllocInsertPt =
      findSafeDelayedAllocInsertPt(*AllocMBB);
  MachineBasicBlock::iterator AllocIt = emitEntryAlloc(*AllocMBB, AllocInsertPt);

  // When IfConverter merged a pre-prologue diamond or early-exit branch with
  // SavePoint into MF.front() so `alloc` was placed after pre-prologue ops,
  // record any blocks branched to strictly before `alloc` (and not targeted
  // post-prologue) in PrePrologue so they receive B0 live-in and do NOT
  // receive bogus ParentSavedLocals live-ins.
  if (!IsShrinkWrapped && AllocMBB == &MF.front() &&
      AllocIt != AllocMBB->begin()) {
    SmallPtrSet<const MachineBasicBlock *, 8> PostPrologueTargets;
    SmallVector<const MachineBasicBlock *, 8> PrePrologueTargets;
    bool SeenAlloc = false;
    for (auto It = AllocMBB->begin(), E = AllocMBB->end(); It != E; ++It) {
      if (It == AllocIt)
        SeenAlloc = true;
      for (const MachineOperand &MO : It->operands()) {
        if (MO.isMBB() && MO.getMBB()) {
          if (!SeenAlloc)
            PrePrologueTargets.push_back(MO.getMBB());
          else
            PostPrologueTargets.insert(MO.getMBB());
        }
      }
    }
    if (!EpilogueRestoreMBBs.count(AllocMBB)) {
      if (const MachineBasicBlock *FT = AllocMBB->getFallThrough())
        PostPrologueTargets.insert(FT);
    }
    SmallVector<const MachineBasicBlock *, 16> WL;
    for (const MachineBasicBlock *T : PrePrologueTargets) {
      if (T != AllocMBB && !PostPrologueTargets.count(T) &&
          PrePrologue.insert(T).second)
        WL.push_back(T);
    }
    while (!WL.empty()) {
      const MachineBasicBlock *Cur = WL.pop_back_val();
      for (const MachineBasicBlock *Succ : Cur->successors()) {
        if (Succ != AllocMBB && !PostPrologueTargets.count(Succ) &&
            PrePrologue.insert(Succ).second)
          WL.push_back(Succ);
      }
    }
  }

  // Immediately after `alloc`, save caller's preserved predicates (when PEI
  // did not already emit PSEUDO_PR_SAVE) and evacuate live-in arguments out
  // of the rotating GR region r32..r(32+RotGRs-1) into static stacked locals.
  MachineBasicBlock::iterator AfterAllocIt = std::next(AllocIt);
  if (RotNeedsPrSave && !SawPseudoPrSave) {
    BuildMI(*AllocMBB, AfterAllocIt, DebugLoc(), TII.get(IA64::MOV_FROM_PR),
            SavePrReg)
        .addReg(IA64::P0)
        .setMIFlag(MachineInstr::FrameSetup);
  }
  for (auto [EvacReg, OrigIn] : EvacInCopies) {
    BuildMI(*AllocMBB, AfterAllocIt, DebugLoc(), TII.get(IA64::ADDS), EvacReg)
        .addImm(0)
        .addReg(OrigIn, RegState::Kill)
        .addReg(IA64::P0);
  }

  SmallPtrSet<const MachineBasicBlock *, 8> PostEpilogueMBBs;
  if (!EpilogueRestoreMBBs.empty()) {
    SmallVector<const MachineBasicBlock *, 8> Worklist;
    for (const MachineBasicBlock *EMB : EpilogueRestoreMBBs) {
      for (const MachineBasicBlock *Succ : EMB->successors()) {
        if (Succ != AllocMBB && PostEpilogueMBBs.insert(Succ).second)
          Worklist.push_back(Succ);
      }
    }
    while (!Worklist.empty()) {
      const MachineBasicBlock *Cur = Worklist.pop_back_val();
      for (const MachineBasicBlock *Succ : Cur->successors()) {
        if (Succ != AllocMBB && PostEpilogueMBBs.insert(Succ).second)
          Worklist.push_back(Succ);
      }
    }
  }

  if (!NeedRpSave) {
    MF.getRegInfo().clearKillFlags(IA64::B0);
    for (MachineBasicBlock &MBB : MF)
      if (!MBB.isLiveIn(IA64::B0))
        MBB.addLiveIn(IA64::B0);
  } else if (IsShrinkWrapped || !PrePrologue.empty() ||
             !PostEpilogueMBBs.empty() || PrunedAnyRpRestore) {
    MF.getRegInfo().clearKillFlags(IA64::B0);
    for (MachineBasicBlock &MBB : MF) {
      if (PrePrologue.count(&MBB) || PostEpilogueMBBs.count(&MBB) ||
          &MBB == AllocMBB || (PrunedAnyRpRestore && !DirtyIn[&MBB].B0Dirty)) {
        if (!MBB.isLiveIn(IA64::B0))
          MBB.addLiveIn(IA64::B0);
      }
    }
  }

  SmallVector<MCRegister, 7> ParentSavedLocals;
  SmallVector<MCRegister, 5> FuncletSavedLocals;
  if (SavePfsReg.isValid()) {
    ParentSavedLocals.push_back(SavePfsReg);
    FuncletSavedLocals.push_back(SavePfsReg);
  }
  if (SaveRpReg) {
    ParentSavedLocals.push_back(SaveRpReg);
    FuncletSavedLocals.push_back(SaveRpReg);
  }
  if (SaveGpReg) {
    ParentSavedLocals.push_back(SaveGpReg);
    FuncletSavedLocals.push_back(SaveGpReg);
  }
  if (SaveSpReg)
    ParentSavedLocals.push_back(SaveSpReg);
  if (SaveUnatReg) {
    ParentSavedLocals.push_back(SaveUnatReg);
    if (hasGRCalleeSavedSpill(MF.getFrameInfo()))
      FuncletSavedLocals.push_back(SaveUnatReg);
  }
  if (SavePriUnatReg)
    ParentSavedLocals.push_back(SavePriUnatReg);
  if (SavePrReg) {
    ParentSavedLocals.push_back(SavePrReg);
    FuncletSavedLocals.push_back(SavePrReg);
  }
  if (SaveLcReg)
    ParentSavedLocals.push_back(SaveLcReg);

  // IA64RSEFrameFinalizer runs before FuncletLayout, so parent and funclet
  // MBBs may still be interleaved; use getEHScopeMembership(MF) to classify
  // each block accurately.
  DenseMap<const MachineBasicBlock *, int> ScopeMap;
  if (HasFunclets)
    ScopeMap = getEHScopeMembership(MF);
  const int EntryMBBNum = MF.front().getNumber();

  for (MachineBasicBlock &MBB : MF) {
    if (&MBB == AllocMBB)
      continue;
    if (MBB.isEHFuncletEntry()) {
      emitEntryAlloc(MBB, MBB.begin());
      continue;
    }
    if (PrePrologue.count(&MBB) || PostEpilogueMBBs.count(&MBB))
      continue;
    bool IsParentMBB = !HasFunclets || ScopeMap.lookup(&MBB) == EntryMBBNum;
    ArrayRef<MCRegister> Locals =
        IsParentMBB ? ArrayRef<MCRegister>(ParentSavedLocals)
                    : ArrayRef<MCRegister>(FuncletSavedLocals);
    for (MCRegister Reg : Locals) {
      if (!MBB.isLiveIn(Reg))
        MBB.addLiveIn(Reg);
    }
  }

  // OUT0..OUT7 were reserved prior to remapping, so earlier passes did not
  // maintain MBB live-in lists for cross-MBB outgoing arguments (e.g. hoisted
  // or CSE'd arg setup). Propagate live-ins backward for each remapped output
  // register r(32 + Sol + k) from every exposed read up to its defining MBB.
  if (NumOuts > 0 && MF.getRegInfo().tracksLiveness()) {
    const TargetRegisterInfo *TRI = STI.getRegisterInfo();
    for (unsigned K = 0; K < NumOuts; ++K) {
      MCRegister OutReg = IA64::R32 + Sol + K;
      SmallVector<MachineBasicBlock *, 16> WL;
      SmallPtrSet<const MachineBasicBlock *, 16> Queued;
      for (MachineBasicBlock &MBB : MF) {
        for (const MachineInstr &MI : MBB) {
          if (MI.isDebugInstr() || MI.isMetaInstruction())
            continue;
          if (MI.readsRegister(OutReg, TRI)) {
            if (!MBB.isLiveIn(OutReg))
              MBB.addLiveIn(OutReg);
            if (Queued.insert(&MBB).second)
              WL.push_back(&MBB);
            break;
          }
          if (!TII.isPredicated(MI) && MI.definesRegister(OutReg, TRI))
            break;
        }
      }
      while (!WL.empty()) {
        MachineBasicBlock *Cur = WL.pop_back_val();
        for (MachineBasicBlock *Pred : Cur->predecessors()) {
          bool DefinedInPred = false;
          for (const MachineInstr &MI : llvm::reverse(*Pred)) {
            if (MI.isDebugInstr() || MI.isMetaInstruction())
              continue;
            if (!TII.isPredicated(MI) && MI.definesRegister(OutReg, TRI)) {
              DefinedInPred = true;
              break;
            }
          }
          if (!DefinedInPred) {
            if (!Pred->isLiveIn(OutReg))
              Pred->addLiveIn(OutReg);
            if (Queued.insert(Pred).second)
              WL.push_back(Pred);
          }
        }
      }
      if (!Queued.empty())
        MF.getRegInfo().clearKillFlags(OutReg);
    }
  }

  // On Windows IA-64, RtlUnwindEx restores stacked registers and sp when
  // resuming execution in the parent function (at an SEH __except handler or
  // C++ catchret continuation target), but may leave gp (r1) clobbered.
  // Restore gp from SaveGpReg at each parent EH resumption block.
  if (HasFunclets && SaveGpReg.isValid()) {
    SmallPtrSet<MachineBasicBlock *, 4> ResumeBlocks;
    for (MachineBasicBlock &MBB : MF) {
      if (&MBB != &MF.front() && MBB.isEHPad() && !MBB.isEHFuncletEntry())
        ResumeBlocks.insert(&MBB);
      for (const MachineInstr &MI : MBB) {
        if (MI.getOpcode() == IA64::CATCHRET && MI.getNumOperands() >= 1 &&
            MI.getOperand(0).isMBB()) {
          MachineBasicBlock *TargetMBB = MI.getOperand(0).getMBB();
          if (TargetMBB != &MF.front())
            ResumeBlocks.insert(TargetMBB);
        }
      }
    }
    for (MachineBasicBlock *RMBB : ResumeBlocks) {
      auto InsertPt = RMBB->SkipPHIsLabelsAndDebug(RMBB->begin());
      DebugLoc DL = (InsertPt != RMBB->end()) ? InsertPt->getDebugLoc()
                                              : DebugLoc();
      BuildMI(*RMBB, InsertPt, DL, TII.get(IA64::ADDS), IA64::R1)
          .addImm(0)
          .addReg(SaveGpReg)
          .addReg(IA64::P0);
    }
  }

  return true;
}

namespace {

class IA64RSEFrameFinalizerLegacy : public MachineFunctionPass {
public:
  static char ID;

  IA64RSEFrameFinalizerLegacy() : MachineFunctionPass(ID) {
    initializeIA64RSEFrameFinalizerLegacyPass(*PassRegistry::getPassRegistry());
  }

  StringRef getPassName() const override {
    return "IA-64 RSE frame compaction and alloc finalizer";
  }

  MachineFunctionProperties getRequiredProperties() const override {
    return MachineFunctionProperties().setNoVRegs();
  }

  bool runOnMachineFunction(MachineFunction &MF) override {
    return runIA64RSEFrameFinalizer(MF);
  }
};

} // end anonymous namespace

char IA64RSEFrameFinalizerLegacy::ID = 0;

INITIALIZE_PASS(IA64RSEFrameFinalizerLegacy, "ia64-rse-frame-finalizer",
                "IA-64 RSE frame compaction and alloc finalizer", false, false)

FunctionPass *llvm::createIA64RSEFrameFinalizerPass() {
  return new IA64RSEFrameFinalizerLegacy();
}

PreservedAnalyses
IA64RSEFrameFinalizerPass::run(MachineFunction &MF,
                               MachineFunctionAnalysisManager &MFAM) {
  MFPropsModifier _(*this, MF);
  if (!runIA64RSEFrameFinalizer(MF))
    return PreservedAnalyses::all();
  auto PA = getMachineFunctionPassPreservedAnalyses();
  PA.preserveSet<CFGAnalyses>();
  return PA;
}
