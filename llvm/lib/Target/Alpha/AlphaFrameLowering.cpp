//=====- AlphaFrameLowering.cpp - Alpha Frame Information ------*- C++ -*-====//
//
//                     The LLVM Compiler Infrastructure
//
// This file is distributed under the University of Illinois Open Source
// License. See LICENSE.TXT for details.
//
//===----------------------------------------------------------------------===//
//
// This file contains the Alpha implementation of TargetFrameLowering class.
//
//===----------------------------------------------------------------------===//

#include "AlphaFrameLowering.h"
#include "AlphaInstrInfo.h"
#include "AlphaMachineFunctionInfo.h"
#include "AlphaRegisterInfo.h"
#include "AlphaSubtarget.h"
#include "llvm/ADT/STLExtras.h"
#include "llvm/ADT/Twine.h"
#include "llvm/CodeGen/Analysis.h"
#include "llvm/CodeGen/LivePhysRegs.h"
#include "llvm/CodeGen/MachineFrameInfo.h"
#include "llvm/CodeGen/MachineFunction.h"
#include "llvm/CodeGen/MachineInstrBuilder.h"
#include "llvm/CodeGen/TargetInstrInfo.h"
#include "llvm/CodeGen/WinEHFuncInfo.h"
#include "llvm/IR/DiagnosticInfo.h"
#include "llvm/IR/EHPersonalities.h"
#include "llvm/IR/Function.h"
#include "llvm/IR/Instructions.h"
#include "llvm/MC/MCAsmInfo.h"
#include "llvm/MC/MCContext.h"
#include "llvm/Support/MathExtras.h"

using namespace llvm;

static int64_t getUpper16(int64_t l) {
  // ldah adds hi << 16 and the following lda adds a sign-extended lo, so round
  // to the nearest multiple of 65536 (arithmetic shift for negative values).
  return (l + 0x8000) >> 16;
}

static int64_t getLower16(int64_t l) {
  int64_t h = getUpper16(l);
  return l - h * Alpha::IMM_MULT;
}

int64_t
AlphaFrameLowering::getWinEHFuncletFrameSize(const MachineFunction &MF) const {
  const MachineFrameInfo &MFI = MF.getFrameInfo();
  int64_t BottomArea = getFPSaveOffset(MF) + 8;
  int64_t CSArea = 0;
  for (const CalleeSavedInfo &CS : MFI.getCalleeSavedInfo())
    if (!CS.isSpilledToReg())
      CSArea =
          std::max<int64_t>(CSArea, -MFI.getObjectOffset(CS.getFrameIdx()));
  return alignTo(BottomArea + CSArea, getStackAlign().value());
}

// hasFP - Return true if the specified function should have a dedicated frame
// pointer register.  This is true if the function has variable sized allocas or
// if frame pointer elimination is disabled.
//
bool AlphaFrameLowering::hasFPImpl(const MachineFunction &MF) const {
  const MachineFrameInfo &MFI = MF.getFrameInfo();
  // A Windows EH funclet addresses its parent's frame through $15. A
  // realigned frame keeps its unaligned $30 in $15 for the epilogue and for
  // the NT unwinder, which reverse-executes `bis $30, $30, $15`.
  return MFI.hasVarSizedObjects() || MFI.isFrameAddressTaken() ||
         (MF.hasEHFunclets() &&
          MF.getSubtarget().getTargetTriple().isOSWindows()) ||
         MF.getSubtarget().getRegisterInfo()->hasStackRealignment(MF);
}

// Stack realignment.
//
// The prologue allocates the frame, saves registers and sets $15 = $30 as
// before; $15 (the "unaligned base", CFA - StackSize) is what the epilogue
// moves back into $30 and what NT reverse-executes `bis $30, $30, $15` into.
// It then rounds $15 down to the maximum alignment A with `bic` or `and`,
// which the NT unwinder ignores (of the logical operations it reverses only
// `bis`), into $30 and, when needed, into the base pointer $14.
//
// The frame size is a multiple of A, so the aligned base plus
// StackSize + ObjectOffset is A-aligned whenever ObjectOffset is. Objects at
// fixed CFA offsets are addressed from $15 (or $30 in the prologue and
// epilogue): callee-save slots, incoming arguments, and the objects the NT
// C++ runtime finds from the establisher frame (the EH context record and catch
// objects, which processFunctionBeforeFrameFinalized pins to fixed slots).
// Every other object moves down with the aligned base, by less than A, and
// stays above the unaligned $30.
//
// A funclet recomputes the aligned base from its parent's $15 with the same
// instruction. Windows llvm.localaddress is the aligned virtual frame,
// (CFA & -A) = aligned base + StackSize, so that escaped offsets stay CFA
// offsets and llvm.eh.recoverfp is (EstablisherFrame + 0) & -A via WinException's
// $parent_frame_offset and $parent_frame_align_mask.

static bool isRealigned(const MachineFunction &MF) {
  return MF.getSubtarget().getRegisterInfo()->hasStackRealignment(MF);
}

bool AlphaFrameLowering::needsBasePointerIfRealigned(
    const MachineFunction &MF) {
  return MF.getFrameInfo().hasVarSizedObjects() ||
         (MF.hasEHFunclets() &&
          MF.getSubtarget().getTargetTriple().isOSWindows());
}

bool AlphaFrameLowering::hasBP(const MachineFunction &MF) {
  return isRealigned(MF) && needsBasePointerIfRealigned(MF);
}

// Authentic Windows AXP64 .pdata records describe a single entry prologue;
// disable shrink-wrapping.
bool AlphaFrameLowering::enableShrinkWrapping(const MachineFunction &MF) const {
  return false;
}

bool AlphaFrameLowering::enableWindowsCFIShrinkWrapping(
    const MachineFunction &MF) const {
  return false;
}

// Reserve the call frame whenever there are no dynamic allocas. In particular,
// Windows EH funclets unwind strictly from $30 (their $15 holds the parent's
// frame), so $30 must not move around outgoing calls with >= 7 arguments.
bool AlphaFrameLowering::hasReservedCallFrame(const MachineFunction &MF) const {
  return !MF.getFrameInfo().hasVarSizedObjects();
}

bool AlphaFrameLowering::hasReservedCallFrame(
    const MachineFunction &MF, const MachineBasicBlock &MBB) const {
  if (MF.getSubtarget().getTargetTriple().isOSWindows() &&
      isInWinEHFunclet(MF, MBB))
    return true;
  return hasReservedCallFrame(MF);
}

void AlphaFrameLowering::determineCalleeSaves(MachineFunction &MF,
                                              BitVector &SavedRegs,
                                              RegScavenger *RS) const {
  TargetFrameLowering::determineCalleeSaves(MF, SavedRegs, RS);
  if (hasBP(MF))
    SavedRegs.set(BasePtrReg);
  // Windows C++ catch funclets (both Alpha32 and Alpha64) exit via
  // `bsr $26, __CxxEHGoto`, which clobbers $26 even when the catch body makes
  // no other calls.
  if (MF.hasEHFunclets() && isAlphaWinCXXEH(MF))
    SavedRegs.set(Alpha::R26);
}

int64_t AlphaFrameLowering::getFPSaveOffset(const MachineFunction &MF) const {
  // With a reserved call frame (or inside a Windows EH funclet whose copy of
  // the frame holds outgoing arguments), outgoing arguments start at 0($30).
  // Save $15 above the outgoing argument area so call arguments never clobber it.
  if (!hasReservedCallFrame(MF) && !MF.hasEHFunclets())
    return 0;
  return alignTo(MF.getFrameInfo().getMaxCallFrameSize(), 8);
}

Register AlphaFrameLowering::getFrameBaseRegister(const MachineFunction &MF,
                                                  int FI) const {
  if (!hasFP(MF))
    return Alpha::R30;
  const MachineFrameInfo &MFI = MF.getFrameInfo();
  if (isCalleeSaveSlot(MF, FI))
    return MF.getSubtarget().getTargetTriple().isOSWindows() ? Alpha::R30
                                                             : Alpha::R15;
  // EH context record: see pinRuntimeFrameObjects.
  const WinEHFuncInfo *EHInfo = MF.getWinEHFuncInfo();
  if (EHInfo && FI == EHInfo->EHRegNodeFrameIndex)
    return Alpha::R15;
  if (isRealigned(MF) &&
      (!MFI.isFixedObjectIndex(FI) ||
       FI == MF.getInfo<AlphaMachineFunctionInfo>()->getWinEHLocalAddressFI()))
    return hasBP(MF) ? Register(BasePtrReg) : Register(Alpha::R30);
  return Alpha::R15;
}

StackOffset
AlphaFrameLowering::getFrameIndexReference(const MachineFunction &MF, int FI,
                                           Register &FrameReg) const {
  const MachineFrameInfo &MFI = MF.getFrameInfo();
  FrameReg = getFrameBaseRegister(MF, FI);
  return StackOffset::getFixed(MFI.getObjectOffset(FI) + MFI.getStackSize());
}

void AlphaFrameLowering::emitAlignBase(MachineBasicBlock &MBB,
                                       MachineBasicBlock::iterator MBBI,
                                       const DebugLoc &DL, Register Src,
                                       Register Dst, uint64_t Align) const {
  const TargetInstrInfo &TII = *MBB.getParent()->getSubtarget().getInstrInfo();
  if (Align - 1 <= 255) {
    BuildMI(MBB, MBBI, DL, TII.get(Alpha::BICi), Dst)
        .addReg(Src)
        .addImm(Align - 1)
        .setMIFlag(MachineInstr::FrameSetup);
    return;
  }
  // $28 = -Align. NT reverses an lda/ldah only when it writes $30 or the
  // register of a pending `subq $30, Rx, $30`.
  int64_t Mask = -static_cast<int64_t>(Align);
  if (isInt<16>(Mask)) {
    BuildMI(MBB, MBBI, DL, TII.get(Alpha::LDA), Alpha::R28)
        .addImm(Mask)
        .addReg(Alpha::R31)
        .setMIFlag(MachineInstr::FrameSetup);
  } else {
    if (getUpper16(Mask) < Alpha::IMM_LOW || getLower16(Mask) != 0)
      report_fatal_error("Unsupported Alpha stack alignment " + Twine(Align));
    BuildMI(MBB, MBBI, DL, TII.get(Alpha::LDAH), Alpha::R28)
        .addImm(getUpper16(Mask))
        .addReg(Alpha::R31)
        .setMIFlag(MachineInstr::FrameSetup);
  }
  BuildMI(MBB, MBBI, DL, TII.get(Alpha::ANDr), Dst)
      .addReg(Src)
      .addReg(Alpha::R28)
      .setMIFlag(MachineInstr::FrameSetup);
}

/// The NT unwinder recovers saved registers only from `stq/stt r, n($30)`.
/// Callee-saved slots are therefore always addressed from $30: in the
/// prologue, in a funclet (whose $15 addresses its parent's frame), and in
/// an epilogue, which first moves $15 back into $30.
bool AlphaFrameLowering::isCalleeSaveSlot(const MachineFunction &MF, int FI) {
  for (const CalleeSavedInfo &I : MF.getFrameInfo().getCalleeSavedInfo())
    if (!I.isSpilledToReg() && I.getFrameIdx() == FI)
      return true;
  return false;
}

MachineBasicBlock::iterator AlphaFrameLowering::eliminateCallFramePseudoInstr(
    MachineFunction &MF, MachineBasicBlock &MBB,
    MachineBasicBlock::iterator MI) const {
  MachineInstr &Old = *MI;
  uint64_t Amount = Old.getOperand(0).getImm();

  // A Windows EH funclet's $15 addresses its parent's frame, so the NT unwinder
  // can recover the funclet's $30 only if its body never moves $30.
  if (Amount != 0 && !hasReservedCallFrame(MF, MBB)) {
    unsigned StackAlign = getStackAlign().value();
    Amount = alignTo(Amount, StackAlign);

    const AlphaSubtarget &STI = MF.getSubtarget<AlphaSubtarget>();
    const TargetInstrInfo &TII = *STI.getInstrInfo();
    const AlphaTargetLowering &TLI = *STI.getTargetLowering();
    DebugLoc DL = Old.getDebugLoc();

    // Probe outgoing call frame pages on Windows before subtracting from $30.
    if (Old.getOpcode() == Alpha::ADJUSTSTACKUP && TLI.hasInlineStackProbe(MF)) {
      int64_t PS = TLI.getStackProbeSize(MF);
      int64_t Amt = static_cast<int64_t>(Amount);
      if (Amt > PS) {
        int64_t Lowest = Amt;
        if (!isInt<16>(-Amt))
          Lowest = std::max(Lowest, -getUpper16(-Amt) * Alpha::IMM_MULT);
        BuildMI(MBB, MI, DL, TII.get(Alpha::LDA), Alpha::R28)
            .addImm(-PS)
            .addReg(Alpha::R30);
        int64_t Probed = PS;
        while (Probed < Lowest) {
          BuildMI(MBB, MI, DL, TII.get(Alpha::STQ))
              .addReg(Alpha::R31)
              .addImm(0)
              .addReg(Alpha::R28)
              .addReg(Alpha::R30, RegState::Implicit);
          int64_t Step = std::min<int64_t>(PS, Lowest - Probed);
          BuildMI(MBB, MI, DL, TII.get(Alpha::LDA), Alpha::R28)
              .addImm(-Step)
              .addReg(Alpha::R28);
          Probed += Step;
        }
        BuildMI(MBB, MI, DL, TII.get(Alpha::STQ))
            .addReg(Alpha::R31)
            .addImm(0)
            .addReg(Alpha::R28)
            .addReg(Alpha::R30, RegState::Implicit);
      }
    }

    int64_t Delta = Old.getOpcode() == Alpha::ADJUSTSTACKUP
                        ? -static_cast<int64_t>(Amount)
                        : static_cast<int64_t>(Amount);
    if (isInt<16>(Delta)) {
      BuildMI(MBB, MI, DL, TII.get(Alpha::LDA), Alpha::R30)
          .addImm(Delta)
          .addReg(Alpha::R30);
    } else if (isInt<16>(getUpper16(Delta))) {
      BuildMI(MBB, MI, DL, TII.get(Alpha::LDAH), Alpha::R30)
          .addImm(getUpper16(Delta))
          .addReg(Alpha::R30);
      BuildMI(MBB, MI, DL, TII.get(Alpha::LDA), Alpha::R30)
          .addImm(getLower16(Delta))
          .addReg(Alpha::R30);
    } else {
      report_fatal_error("Too big a call frame adjustment at " + Twine(Amount));
    }
  }

  return MBB.erase(MI);
}

void AlphaFrameLowering::emitPrologue(MachineFunction &MF,
                                      MachineBasicBlock &MBB) const {
  MachineBasicBlock::iterator MBBI = MBB.begin();
  MachineFrameInfo &MFI = MF.getFrameInfo();
  const TargetInstrInfo &TII = *MF.getSubtarget().getInstrInfo();

  DebugLoc dl = (MBBI != MBB.end() ? MBBI->getDebugLoc() : DebugLoc());
  bool FP = hasFP(MF);

  // The ELF/OSF ABI enters a function with its procedure value in $27.  Form
  // the function's $gp at every entry for now; later code-size tuning can omit
  // this pair for functions that provably make no GP-relative references.
  const AlphaSubtarget &STI = MF.getSubtarget<AlphaSubtarget>();
  if (STI.getTargetTriple().isOSBinFormatELF()) {
    if (!MBB.isLiveIn(Alpha::R27))
      MBB.addLiveIn(Alpha::R27);
    BuildMI(MBB, MBBI, dl, TII.get(Alpha::LDAHg), Alpha::R29)
        .addGlobalAddress(&MF.getFunction())
        .addReg(Alpha::R27)
        .addImm(1)
        .setMIFlag(MachineInstr::FrameSetup);
    BuildMI(MBB, MBBI, dl, TII.get(Alpha::LDAg), Alpha::R29)
        .addGlobalAddress(&MF.getFunction())
        .addReg(Alpha::R29)
        .addImm(1)
        .setMIFlag(MachineInstr::FrameSetup);
  }

  // SEH filters receive the parent's establisher frame, its incoming $30,
  // which is llvm.localaddress (& -MaxAlign when realigned; see
  // lowerWinEHIntrinsic).
  if (STI.getTargetTriple().isOSWindows() && !MBB.isEHFuncletEntry() &&
      MF.getWinEHFuncInfo() && MF.getFunction().hasPersonalityFn() &&
      classifyEHPersonality(MF.getFunction().getPersonalityFn()) ==
          EHPersonality::MSVC_TableSEH) {
    MF.getWinEHFuncInfo()->SEHSetFrameOffset = 0;
    MF.getWinEHFuncInfo()->SEHFrameAlignMask =
        isRealigned(MF) ? -static_cast<int64_t>(MFI.getMaxAlign().value()) : -1;
  }

  const bool IsWinFunclet =
      MBB.isEHFuncletEntry() && STI.getTargetTriple().isOSWindows();

  // Get the number of bytes to allocate from the FrameInfo. A Windows EH
  // funclet allocates only its own minimal frame (outgoing args + saved $15 +
  // callee-saved slots) rather than duplicating the parent's local stack frame.
  int64_t NumBytes =
      IsWinFunclet ? getWinEHFuncletFrameSize(MF) : MFI.getStackSize();

  if (FP && !MBB.isEHFuncletEntry())
    NumBytes += 8; //reserve space for the old FP

  // Leaf functions still need a prologue-end label in their Windows runtime
  // function record, even when the label is the function entry.
  if (NumBytes == 0) {
    if (MF.hasWinCFI())
      BuildMI(MBB, MBBI, dl, TII.get(Alpha::SEH_PrologEnd))
          .setMIFlag(MachineInstr::FrameSetup);
    return;
  }

  unsigned StackAlign = getStackAlign().value();
  NumBytes = (NumBytes+StackAlign-1)/StackAlign*StackAlign;

  // A realigned frame's size is a multiple of its alignment (see isRealigned).
  // Rounding $15 down to it moves $30 by up to MaxAlign - StackAlign more.
  const bool Realign = isRealigned(MF);
  const uint64_t MaxAlign = MFI.getMaxAlign().value();
  int64_t RealignSlack = 0;
  if (Realign && !MBB.isEHFuncletEntry()) {
    NumBytes = alignTo(NumBytes, MaxAlign);
    RealignSlack = MaxAlign - StackAlign;
  }

  // Update frame info to pretend that this is part of the stack...
  if (!IsWinFunclet)
    MFI.setStackSize(NumBytes);

  // adjust stack pointer: r30 -= numbytes
  auto EmitAllocation = [&](int64_t Bytes) {
    int64_t Neg = -Bytes;
    if (Neg >= Alpha::IMM_LOW) {
      BuildMI(MBB, MBBI, dl, TII.get(Alpha::LDA), Alpha::R30)
          .addImm(Neg)
          .addReg(Alpha::R30)
          .setMIFlag(MachineInstr::FrameSetup);
    } else if (getUpper16(Neg) >= Alpha::IMM_LOW) {
      BuildMI(MBB, MBBI, dl, TII.get(Alpha::LDAH), Alpha::R30)
          .addImm(getUpper16(Neg))
          .addReg(Alpha::R30)
          .setMIFlag(MachineInstr::FrameSetup);
      BuildMI(MBB, MBBI, dl, TII.get(Alpha::LDA), Alpha::R30)
          .addImm(getLower16(Neg))
          .addReg(Alpha::R30)
          .setMIFlag(MachineInstr::FrameSetup);
    } else {
      report_fatal_error("Too big a stack frame at " + Twine(Bytes));
    }
  };

  // The NT unwinder recovers a saved register only from `stq/stt r, n($30)`
  // with a 16-bit n. When the callee-saved area, at the top of the frame, is
  // out of reach of the final $30, allocate it first and save from there, then
  // allocate the rest. NT reverse-executes each `lda/ldah $30` step.
  AlphaMachineFunctionInfo *AFI = MF.getInfo<AlphaMachineFunctionInfo>();
  int64_t SaveArea = 0;
  if (STI.getTargetTriple().isOSWindows() && NumBytes > Alpha::IMM_HIGH) {
    for (const CalleeSavedInfo &CS : MFI.getCalleeSavedInfo())
      if (!CS.isSpilledToReg())
        SaveArea = std::max<int64_t>(SaveArea,
                                     -MFI.getObjectOffset(CS.getFrameIdx()));
    SaveArea = alignTo(SaveArea, StackAlign);
  }
  if (IsWinFunclet)
    AFI->setWinFuncletSaveAreaSize(SaveArea);
  else
    AFI->setWinSaveAreaSize(SaveArea);

  // NT commits a stack only through the guard page below it, so a frame
  // larger than a probe interval touches each of its pages before $30
  // moves. inlineStackProbe expands this marker, placed
  // directly before the allocation step that crosses the pages.
  const AlphaTargetLowering &TLI = *STI.getTargetLowering();
  const bool Probe =
      TLI.hasInlineStackProbe(MF) &&
      NumBytes + RealignSlack > static_cast<int64_t>(TLI.getStackProbeSize(MF));
  // An `ldah $30` step rounds to the nearest 64 KB, so it can take $30 below
  // the final value before the `lda $30` that follows moves it back up. Probe
  // down to that lowest point, and to the lowest $30 that realignment can
  // produce.
  auto EmitProbe = [&](int64_t Current) {
    int64_t Lowest = NumBytes + RealignSlack;
    int64_t Neg = Current - NumBytes;
    if (Neg < Alpha::IMM_LOW)
      Lowest = std::max(Lowest, Current - getUpper16(Neg) * Alpha::IMM_MULT);
    BuildMI(MBB, MBBI, dl, TII.get(Alpha::NT_PROBE_STACK))
        .addImm(Current)
        .addImm(Lowest)
        .setMIFlag(MachineInstr::FrameSetup);
  };

  if (SaveArea) {
    EmitAllocation(SaveArea);
    // Step over the callee saves, which PEI inserted before emitPrologue.
    while (MBBI != MBB.end() && MBBI->getFlag(MachineInstr::FrameSetup))
      ++MBBI;
    if (Probe)
      EmitProbe(SaveArea);
    EmitAllocation(NumBytes - SaveArea);
  } else {
    if (Probe)
      EmitProbe(0);
    EmitAllocation(NumBytes);
  }
  NumBytes = -NumBytes;

  if (STI.getTargetTriple().isOSBinFormatELF() && MF.needsFrameMoves() &&
      NumBytes != 0) {
    unsigned CFIIndex =
        MF.addFrameInst(MCCFIInstruction::cfiDefCfaOffset(nullptr, -NumBytes));
    BuildMI(MBB, MBBI, dl, TII.get(TargetOpcode::CFI_INSTRUCTION))
        .addCFIIndex(CFIIndex)
        .setMIFlag(MachineInstr::FrameSetup);
  }

  // Now if we need to, save the old FP and set the new
  const bool IsNT = STI.getTargetTriple().isOSWindows();
  if (FP) {
    int64_t FPSaveOffset = getFPSaveOffset(MF);
    if (!isInt<16>(FPSaveOffset))
      report_fatal_error("Too big an outgoing argument area");
    BuildMI(MBB, MBBI, dl, TII.get(Alpha::STQ))
        .addReg(Alpha::R15)
        .addImm(FPSaveOffset)
        .addReg(Alpha::R30)
        .setMIFlag(MachineInstr::FrameSetup);
    // This must be the last instr in the prolog. On Windows it follows the
    // callee saves, which PEI inserted before emitPrologue, below.
    if (!IsNT)
      BuildMI(MBB, MBBI, dl, TII.get(Alpha::BISr), Alpha::R15)
          .addReg(Alpha::R30)
          .addReg(Alpha::R30)
          .setMIFlag(MachineInstr::FrameSetup);

    if (STI.getTargetTriple().isOSBinFormatELF() && MF.needsFrameMoves()) {
      const TargetRegisterInfo *TRI = MF.getSubtarget().getRegisterInfo();
      unsigned DwarfFP = TRI->getDwarfRegNum(Alpha::R15, true);
      unsigned CFIIndex = MF.addFrameInst(MCCFIInstruction::createOffset(
          nullptr, DwarfFP, NumBytes + FPSaveOffset));
      BuildMI(MBB, MBBI, dl, TII.get(TargetOpcode::CFI_INSTRUCTION))
          .addCFIIndex(CFIIndex)
          .setMIFlag(MachineInstr::FrameSetup);
      CFIIndex = MF.addFrameInst(
          MCCFIInstruction::cfiDefCfa(nullptr, DwarfFP, -NumBytes));
      BuildMI(MBB, MBBI, dl, TII.get(TargetOpcode::CFI_INSTRUCTION))
          .addCFIIndex(CFIIndex)
          .setMIFlag(MachineInstr::FrameSetup);
    }
  }

  if (STI.getTargetTriple().isOSBinFormatELF() && MF.needsFrameMoves()) {
    const TargetRegisterInfo *TRI = MF.getSubtarget().getRegisterInfo();
    for (const CalleeSavedInfo &CS : MFI.getCalleeSavedInfo()) {
      if (CS.isSpilledToReg())
        continue;
      auto Save = llvm::find_if(
          make_range(MBBI, MBB.end()), [&](const MachineInstr &MI) {
            return MI.getFlag(MachineInstr::FrameSetup) && MI.mayStore() &&
                   MI.getNumOperands() != 0 && MI.getOperand(0).isReg() &&
                   MI.getOperand(0).getReg() == CS.getReg();
          });
      if (Save == MBB.end())
        continue;
      int64_t Offset = MFI.getObjectOffset(CS.getFrameIdx());
      unsigned DwarfReg = TRI->getDwarfRegNum(CS.getReg(), true);
      unsigned CFIIndex = MF.addFrameInst(
          MCCFIInstruction::createOffset(nullptr, DwarfReg, Offset));
      BuildMI(MBB, std::next(Save), dl, TII.get(TargetOpcode::CFI_INSTRUCTION))
          .addCFIIndex(CFIIndex)
          .setMIFlag(MachineInstr::FrameSetup);
    }
  }

  if (Realign && FP && !IsNT) {
    MachineBasicBlock::iterator I = MBB.begin();
    while (I != MBB.end() && I->getFlag(MachineInstr::FrameSetup))
      ++I;
    emitAlignBase(MBB, I, dl, Alpha::R15, Alpha::R30, MaxAlign);
    if (hasBP(MF))
      emitAlignBase(MBB, I, dl, Alpha::R15, BasePtrReg, MaxAlign);
  }

  // A Windows frame pointer is set after the register saves, even without
  // unwind information, since the epilogue restores $30 from it.
  if (MF.hasWinCFI() || (FP && IsNT)) {
    // The NT Alpha unwinder decodes the prologue instructions themselves.
    // Include the callee-save stores that PEI inserted before emitPrologue.
    MachineBasicBlock::iterator PrologEnd = MBB.begin();
    while (PrologEnd != MBB.end() &&
           PrologEnd->getFlag(MachineInstr::FrameSetup))
      ++PrologEnd;

    // WinEH may save the return address directly without representing it as
    // callee-saved information.  This is one of the canonical prologue forms
    // decoded by the NT Alpha unwinder.
    while (PrologEnd != MBB.end() && PrologEnd->getOpcode() == Alpha::STQ &&
           PrologEnd->getOperand(0).isReg() &&
           PrologEnd->getOperand(0).getReg() == Alpha::R26) {
      PrologEnd->setFlag(MachineInstr::FrameSetup);
      ++PrologEnd;
    }

    // NT reverse-executes `bis $30, $30, $15` to recover $30 when the body
    // has moved it (alloca), so the copy must follow every prologue store.
    // A funclet instead points $15 at its parent's frame. The C SEH runtime
    // passes the parent's establisher frame (its incoming $30) in $1. The C++
    // runtime passes, also in $1, the real frame pointer that the parent
    // recorded in its EH context record, which is the parent's $15.
    if (FP && IsNT) {
      if (MBB.isEHFuncletEntry() && isAlphaWinCXXEH(MF)) {
        if (!MBB.isLiveIn(Alpha::R1))
          MBB.addLiveIn(Alpha::R1);
        BuildMI(MBB, PrologEnd, dl, TII.get(Alpha::BISr), Alpha::R15)
            .addReg(Alpha::R1)
            .addReg(Alpha::R1)
            .setMIFlag(MachineInstr::FrameSetup);
      } else if (MBB.isEHFuncletEntry()) {
        // Windows AXP64 passes EstablisherFrame in $1 (t0).
        const unsigned Establisher = Alpha::R1;
        if (!MBB.isLiveIn(Establisher))
          MBB.addLiveIn(Establisher);
        int64_t ParentSize = MFI.getStackSize();
        if (-ParentSize >= Alpha::IMM_LOW) {
          BuildMI(MBB, PrologEnd, dl, TII.get(Alpha::LDA), Alpha::R15)
              .addImm(-ParentSize)
              .addReg(Establisher)
              .setMIFlag(MachineInstr::FrameSetup);
        } else {
          BuildMI(MBB, PrologEnd, dl, TII.get(Alpha::LDAH), Alpha::R15)
              .addImm(getUpper16(-ParentSize))
              .addReg(Establisher)
              .setMIFlag(MachineInstr::FrameSetup);
          BuildMI(MBB, PrologEnd, dl, TII.get(Alpha::LDA), Alpha::R15)
              .addImm(getLower16(-ParentSize))
              .addReg(Alpha::R15)
              .setMIFlag(MachineInstr::FrameSetup);
        }
      } else {
        BuildMI(MBB, PrologEnd, dl, TII.get(Alpha::BISr), Alpha::R15)
            .addReg(Alpha::R30)
            .addReg(Alpha::R30)
            .setMIFlag(MachineInstr::FrameSetup);
      }

      // Realign after the `bis $30, $30, $15` that NT reverse-executes, with
      // `bic`/`and`, which it ignores, so that every PC up to and including
      // PrologEnd unwinds through $15. A funclet recomputes its parent's
      // aligned base from the parent's $15 the same way.
      if (Realign) {
        if (!MBB.isEHFuncletEntry())
          emitAlignBase(MBB, PrologEnd, dl, Alpha::R15, Alpha::R30, MaxAlign);
        if (hasBP(MF))
          emitAlignBase(MBB, PrologEnd, dl, Alpha::R15, BasePtrReg, MaxAlign);
      }
    }

    if (MF.hasWinCFI()) {
      // On pre-EV6 Alpha, emit TRAPB at the end of an EH function's prologue
      // (matching MSVC Alpha and NT RTL's requirement) so an in-flight
      // imprecise trap from the caller cannot land past PrologEnd inside the
      // EH body.
      if (IsNT && !STI.hasPreciseTrap() &&
          (MF.getFunction().hasPersonalityFn() || MF.hasEHFunclets()))
        BuildMI(MBB, PrologEnd, dl, TII.get(Alpha::TRAPB))
            .setMIFlag(MachineInstr::FrameSetup);
      BuildMI(MBB, PrologEnd, dl, TII.get(Alpha::SEH_PrologEnd))
          .setMIFlag(MachineInstr::FrameSetup);
    }

    // the EH context record's Rfp = $15, the frame base that C++ funclets
    // receive in $1. The handler ignores PCs before PrologEnd, so this is body
    // code.
    const WinEHFuncInfo *EHInfo = MF.getWinEHFuncInfo();
    if (FP && IsNT && !MBB.isEHFuncletEntry() && EHInfo &&
        EHInfo->EHRegNodeFrameIndex != std::numeric_limits<int>::max()) {
      const bool IsAlpha32 = STI.isAlpha32();
      int64_t Off = MFI.getObjectOffset(EHInfo->EHRegNodeFrameIndex) +
                    MFI.getStackSize() + (IsAlpha32 ? 4 : 8);
      Register Base = Alpha::R15;
      if (Off < Alpha::IMM_LOW || Off > Alpha::IMM_HIGH) {
        BuildMI(MBB, PrologEnd, dl, TII.get(Alpha::LDAH), Alpha::R28)
            .addImm(getUpper16(Off))
            .addReg(Alpha::R15);
        Off = getLower16(Off);
        Base = Alpha::R28;
      }
      BuildMI(MBB, PrologEnd, dl, TII.get(IsAlpha32 ? Alpha::STL : Alpha::STQ))
          .addReg(Alpha::R15)
          .addImm(Off)
          .addReg(Base);
    }
  }
}

// Expand NT_PROBE_STACK, which sits directly before the allocation step that
// moves $30 from CFA - Cur down to at least CFA - Final (CFA = incoming $30).
// Store $31 at CFA - k * PS for k = 1..N, N = (Final - 1) / PS, then at
// CFA - Final, so that no store is a page or more below the one before it and
// the page holding the new $30 is committed, as Windows' own stack check
// does.
//
// The NT unwinder reverse-executes every prologue instruction. It skips `stq
// $31, n($30)` (it reloads only Ra != $31) and stores through other bases, and
// it only reverses an `lda/ldah` that writes $30 or the register of a pending
// `subq $30, Rx, $30` or `lda $30, n(Rx)`. The probes write only $28 (reserved)
// and the count $22, with lda/ldah/subq-literal, none of which it reverses.
void AlphaFrameLowering::inlineStackProbe(MachineFunction &MF,
                                          MachineBasicBlock &MBB) const {
  auto Where = llvm::find_if(MBB, [](const MachineInstr &MI) {
    return MI.getOpcode() == Alpha::NT_PROBE_STACK;
  });
  if (Where == MBB.end())
    return;
  MachineInstr &MI = *Where;
  const AlphaSubtarget &STI = MF.getSubtarget<AlphaSubtarget>();
  const TargetInstrInfo &TII = *STI.getInstrInfo();
  const AlphaTargetLowering &TLI = *STI.getTargetLowering();
  const Register SP = Alpha::R30, Ptr = Alpha::R28, Count = Alpha::R22;
  DebugLoc DL = MI.getDebugLoc();
  MachineBasicBlock::iterator MBBI = MI;
  int64_t Cur = MI.getOperand(0).getImm();
  int64_t Final = MI.getOperand(1).getImm();
  int64_t PS = TLI.getStackProbeSize(MF);
  int64_t N = (Final - 1) / PS;
  assert(N > 0 && isInt<16>(Cur - PS) && "Unexpected probed frame");

  auto Flag = [](MachineInstrBuilder MIB) {
    return MIB.setMIFlag(MachineInstr::FrameSetup);
  };
  // The implicit $30 use keeps each store ahead of the allocation.
  auto Store = [&](MachineBasicBlock &B, MachineBasicBlock::iterator I,
                   int64_t Off, Register Base) {
    MachineInstrBuilder MIB = BuildMI(B, I, DL, TII.get(Alpha::STQ))
                                  .addReg(Alpha::R31)
                                  .addImm(Off)
                                  .addReg(Base);
    if (Base != SP)
      MIB.addReg(SP, RegState::Implicit);
    Flag(MIB);
  };
  auto Lda = [&](MachineBasicBlock &B, MachineBasicBlock::iterator I,
                 unsigned Opc, Register Dst, int64_t Imm, Register Base) {
    Flag(BuildMI(B, I, DL, TII.get(Opc), Dst).addImm(Imm).addReg(Base));
  };

  if (N <= 4 && isInt<16>(Cur - Final)) {
    for (int64_t K = 1; K <= N; ++K)
      Store(MBB, MBBI, Cur - K * PS, SP);
    Store(MBB, MBBI, Cur - Final, SP);
    MI.eraseFromParent();
    return;
  }

  // $28 = CFA - PS.
  Lda(MBB, MBBI, Alpha::LDA, Ptr, Cur - PS, SP);
  if (N <= 4) {
    Store(MBB, MBBI, 0, Ptr);
    for (int64_t K = 2; K <= N; ++K) {
      Lda(MBB, MBBI, Alpha::LDA, Ptr, -PS, Ptr);
      Store(MBB, MBBI, 0, Ptr);
    }
    // $28 = CFA - N * PS, and N * PS < Final <= (N + 1) * PS.
    Store(MBB, MBBI, N * PS - Final, Ptr);
    MI.eraseFromParent();
    return;
  }

  if (isInt<16>(N)) {
    Lda(MBB, MBBI, Alpha::LDA, Count, N, Alpha::R31);
  } else {
    Lda(MBB, MBBI, Alpha::LDAH, Count, getUpper16(N), Alpha::R31);
    Lda(MBB, MBBI, Alpha::LDA, Count, getLower16(N), Count);
  }

  // loop: stq $31, 0($28); subq $22, 1, $22; lda $28, -PS($28); bne $22, loop
  const BasicBlock *BB = MBB.getBasicBlock();
  MachineFunction::iterator InsertPt = std::next(MBB.getIterator());
  MachineBasicBlock *LoopMBB = MF.CreateMachineBasicBlock(BB);
  LoopMBB->setAsyncEHState(MBB.getAsyncEHState());
  MF.insert(InsertPt, LoopMBB);
  MachineBasicBlock *ExitMBB = MF.CreateMachineBasicBlock(BB);
  ExitMBB->setAsyncEHState(MBB.getAsyncEHState());
  MF.insert(InsertPt, ExitMBB);
  Store(*LoopMBB, LoopMBB->end(), 0, Ptr);
  Flag(BuildMI(LoopMBB, DL, TII.get(Alpha::SUBQi), Count)
           .addReg(Count)
           .addImm(1));
  Lda(*LoopMBB, LoopMBB->end(), Alpha::LDA, Ptr, -PS, Ptr);
  Flag(BuildMI(LoopMBB, DL, TII.get(Alpha::COND_BRANCH_I))
           .addImm(Alpha::BNE)
           .addReg(Count)
           .addMBB(LoopMBB));
  LoopMBB->addSuccessor(LoopMBB);
  LoopMBB->addSuccessor(ExitMBB);
  ExitMBB->splice(ExitMBB->end(), &MBB, std::next(MBBI), MBB.end());
  ExitMBB->transferSuccessorsAndUpdatePHIs(&MBB);
  MBB.addSuccessor(LoopMBB);
  // $28 = CFA - (N + 1) * PS.
  Store(*ExitMBB, ExitMBB->begin(), (N + 1) * PS - Final, Ptr);
  MI.eraseFromParent();
  fullyRecomputeLiveIns({ExitMBB, LoopMBB});
}

/// Whether \p MF uses the Windows AXP64 C++ runtime, _CxxFrameHandler.
bool AlphaFrameLowering::isAlphaWinCXXEH(const MachineFunction &MF) {
  const Function &F = MF.getFunction();
  const Triple &TT = MF.getSubtarget().getTargetTriple();
  if (!TT.isOSWindows() || !F.hasPersonalityFn())
    return false;
  const auto *PerFn =
      dyn_cast<Function>(F.getPersonalityFn()->stripPointerCasts());
  return PerFn && isLegacyMSVCCXXPersonalityName(PerFn->getName()) &&
         classifyEHPersonality(PerFn) == EHPersonality::MSVC_CXX;
}

void AlphaFrameLowering::processFunctionBeforeFrameFinalized(
    MachineFunction &MF, RegScavenger *) const {
  const AlphaSubtarget &STI = MF.getSubtarget<AlphaSubtarget>();
  if (STI.getTargetTriple().isOSWindows() &&
      (MF.getFunction().needsUnwindTableEntry() || MF.hasEHFunclets()))
    MF.setHasWinCFI(true);

  // When a function has both dynamic allocas and Windows EH funclets, the
  // parent has no reserved call frame, but funclets cannot adjust $30 around
  // calls. Reserve space in the frame so each funclet's copy holds outgoing
  // arguments at 0($30).
  MachineFrameInfo &MFI = MF.getFrameInfo();
  if (MF.hasEHFunclets() && !hasReservedCallFrame(MF) &&
      MFI.getMaxCallFrameSize())
    MFI.CreateStackObject(alignTo(MFI.getMaxCallFrameSize(), getStackAlign()),
                          getStackAlign(), /*isSpillSlot=*/false);

  // Every return and tail call reads $26 now that PEI has inserted callee-saved
  // spills and restores (RETDAGp/CLEANUPRET/CATCHRET/TCRETURN* omit
  // Uses = [R26] before PEI).
  // On Windows COFF (both Alpha32 and Alpha64), CATCHRET lowers to
  // `bsr $26, __CxxEHGoto`, which defines $26 and reads $16/$17/$18 instead
  // of returning through $26.
  const bool IsCOFF = STI.getTargetTriple().isOSBinFormatCOFF();
  for (MachineBasicBlock &MBB : MF)
    for (MachineInstr &MI : MBB.terminators())
      if ((MI.getOpcode() == Alpha::RETDAGp ||
           MI.getOpcode() == Alpha::RETDAG ||
           MI.getOpcode() == Alpha::TCRETURNdi ||
           MI.getOpcode() == Alpha::TCRETURNri ||
           MI.getOpcode() == Alpha::CLEANUPRET ||
           (!IsCOFF && MI.getOpcode() == Alpha::CATCHRET)) &&
          !MI.readsRegister(Alpha::R26, /*TRI=*/nullptr))
        MI.addOperand(MF, MachineOperand::CreateReg(Alpha::R26,
                                                    /*isDef=*/false,
                                                    /*isImp=*/true));

  // Always populate EHScopeMembership when Windows EH funclets are present so
  // multi-block catch funclets resolve their enclosing try state in
  // emitEpilogue and eliminateFrameIndex distinguishes funclet blocks even
  // when hasReservedCallFrame(MF) is true.
  WinEHFuncInfo *EHInfo = MF.getWinEHFuncInfo();
  if (MF.hasEHFunclets() && EHInfo && EHInfo->EHScopeMembership.empty())
    EHInfo->EHScopeMembership = getEHScopeMembership(MF);

  // Find the EH context record (AlphaWinEHState). PEI places it first, at the
  // top of the frame, and WinException emits its offset as EHContextDelta.
  if (EHInfo && isAlphaWinCXXEH(MF)) {
    for (int FI = 0, E = MFI.getObjectIndexEnd(); FI != E; ++FI) {
      const AllocaInst *AI = MFI.getObjectAllocation(FI);
      if (AI && !MFI.isDeadObjectIndex(FI) && isAlphaWinCXXEHContext(*AI)) {
        EHInfo->EHRegNodeFrameIndex = FI;
        break;
      }
    }
  }

  if (EHInfo && STI.getTargetTriple().isOSWindows() && isRealigned(MF))
    pinRuntimeFrameObjects(MF, *EHInfo);
}

/// The NT C++ runtime finds catch objects and the legacy EH context record at
/// fixed offsets from the establisher frame (the CFA). In a realigned frame,
/// ordinary objects (and /GS protected slots) move with the aligned base, so
/// pin catch objects and EHRegNodeFrameIndex into fixed objects at the top of
/// the frame, addressed from $15 like incoming arguments.
void AlphaFrameLowering::pinRuntimeFrameObjects(MachineFunction &MF,
                                                WinEHFuncInfo &EHInfo) const {
  MachineFrameInfo &MFI = MF.getFrameInfo();
  SmallVector<int *, 8> Refs;
  for (WinEHTryBlockMapEntry &TBME : EHInfo.TryBlockMap)
    for (WinEHHandlerType &H : TBME.HandlerArray)
      if (H.CatchObj.FrameIndex != std::numeric_limits<int>::max())
        Refs.push_back(&H.CatchObj.FrameIndex);
  if (EHInfo.EHRegNodeFrameIndex != std::numeric_limits<int>::max())
    Refs.push_back(&EHInfo.EHRegNodeFrameIndex);
  if (Refs.empty())
    return;

  // The fixed area below the CFA (llvm.localaddress sits at offset 0).
  int64_t Top = 0;
  for (int FI = MFI.getObjectIndexBegin(); FI != 0; ++FI)
    if (!MFI.isDeadObjectIndex(FI))
      Top = std::max(Top, -MFI.getObjectOffset(FI));

  DenseMap<int, int> Pinned;
  for (int *Ref : Refs) {
    int Old = *Ref;
    if (MFI.isFixedObjectIndex(Old))
      continue;
    auto [It, Inserted] = Pinned.try_emplace(Old, 0);
    if (Inserted) {
      Align ObjAlign = MFI.getObjectAlign(Old);
      if (ObjAlign > getStackAlign()) {
        // The establisher frame is only StackAlign-aligned.
        MF.getFunction().getContext().diagnose(DiagnosticInfoUnsupported(
            MF.getFunction(),
            "Windows Alpha C++ EH cannot place an object aligned to more "
            "than " +
                Twine(getStackAlign().value()) +
                " bytes at a fixed offset from the establisher frame "
                "(over-aligned catch object)"));
        ObjAlign = getStackAlign();
      }
      int64_t Size = MFI.getObjectSize(Old);
      Top = alignTo(Top + Size, ObjAlign);
      It->second = MFI.CreateFixedObject(Size, -Top, /*IsImmutable=*/false,
                                         /*isAliased=*/true);
    }
    *Ref = It->second;
  }
  if (Pinned.empty())
    return;

  for (MachineBasicBlock &MBB : MF)
    for (MachineInstr &MI : MBB)
      for (MachineOperand &MO : MI.operands())
        if (MO.isFI())
          if (auto It = Pinned.find(MO.getIndex()); It != Pinned.end())
            MO.setIndex(It->second);
  for (MachineFunction::VariableDbgInfo &VI : MF.getVariableDbgInfo())
    if (VI.inStackSlot())
      if (auto It = Pinned.find(VI.getStackSlot()); It != Pinned.end())
        VI.updateStackSlot(It->second);
  for (auto &[Old, New] : Pinned)
    MFI.RemoveStackObject(Old);
}

void AlphaFrameLowering::emitEpilogue(MachineFunction &MF,
                                  MachineBasicBlock &MBB) const {
  const MachineFrameInfo &MFI = MF.getFrameInfo();
  // A shrink-wrapped restore block may end in branches rather than a return:
  // the epilogue goes before the first terminator.
  MachineBasicBlock::iterator MBBI = MBB.getFirstTerminator();
  const TargetInstrInfo &TII = *MF.getSubtarget().getInstrInfo();

  DebugLoc dl = MBBI != MBB.end() ? MBBI->getDebugLoc() : DebugLoc();

  bool FP = hasFP(MF);
  const bool IsFuncletReturn =
      MBBI != MBB.end() && (MBBI->getOpcode() == Alpha::CATCHRET ||
                            MBBI->getOpcode() == Alpha::CLEANUPRET);

  // A catch funclet exits to its continuation block in the parent function.
  // On Windows COFF (both Alpha32 and Alpha64), _CallSettingFrame calls
  // __NLG_Notify after catch return (volatile $0), so MSVC catch funclets exit
  // via __CxxEHGoto($16=Target, $17=TargetState, $18=RealFP) without tearing
  // down the catch funclet frame (RtlUnwindRfp unwinds it).
  if (MBBI != MBB.end() && MBBI->getOpcode() == Alpha::CATCHRET) {
    MachineBasicBlock *Target = MBBI->getOperand(0).getMBB();
    const AlphaSubtarget &STI = MF.getSubtarget<AlphaSubtarget>();
    if (STI.getTargetTriple().isOSBinFormatCOFF()) {
      int TargetState = -1;
      if (WinEHFuncInfo *EHInfo = MF.getWinEHFuncInfo()) {
        if (EHInfo->EHScopeMembership.empty())
          EHInfo->EHScopeMembership = getEHScopeMembership(MF);
        const MachineBasicBlock *CatchEntry = &MBB;
        auto ScopeIt = EHInfo->EHScopeMembership.find(&MBB);
        if (ScopeIt != EHInfo->EHScopeMembership.end())
          CatchEntry = MF.getBlockNumbered(ScopeIt->second);
        for (const WinEHTryBlockMapEntry &TBME : EHInfo->TryBlockMap) {
          for (const WinEHHandlerType &H : TBME.HandlerArray) {
            if (auto *HMBB =
                    dyn_cast_if_present<MachineBasicBlock *>(H.Handler);
                HMBB == CatchEntry) {
              if (TBME.TryLow >= 0 &&
                  static_cast<size_t>(TBME.TryLow) <
                      EHInfo->CxxUnwindMap.size())
                TargetState = EHInfo->CxxUnwindMap[TBME.TryLow].ToState;
              break;
            }
          }
        }
      }
      if (STI.isAlpha32()) {
        BuildMI(MBB, MBBI, dl, TII.get(Alpha::LDAHr), Alpha::R16)
            .addMBB(Target)
            .addReg(Alpha::R31);
        BuildMI(MBB, MBBI, dl, TII.get(Alpha::LDAr), Alpha::R16)
            .addMBB(Target)
            .addReg(Alpha::R16);
      } else {
        BuildMI(MBB, MBBI, dl, TII.get(Alpha::LDAq3), Alpha::R16)
            .addMBB(Target)
            .addReg(Alpha::R31);
        BuildMI(MBB, MBBI, dl, TII.get(Alpha::SLi), Alpha::R16)
            .addReg(Alpha::R16)
            .addImm(32);
        BuildMI(MBB, MBBI, dl, TII.get(Alpha::LDAHq2), Alpha::R16)
            .addMBB(Target)
            .addReg(Alpha::R16);
        BuildMI(MBB, MBBI, dl, TII.get(Alpha::LDAq1), Alpha::R16)
            .addMBB(Target)
            .addReg(Alpha::R16);
      }
      if (isInt<16>(TargetState)) {
        BuildMI(MBB, MBBI, dl, TII.get(Alpha::LDA), Alpha::R17)
            .addImm(TargetState)
            .addReg(Alpha::R31);
      } else {
        BuildMI(MBB, MBBI, dl, TII.get(Alpha::LDAH), Alpha::R17)
            .addImm(getUpper16(TargetState))
            .addReg(Alpha::R31);
        BuildMI(MBB, MBBI, dl, TII.get(Alpha::LDA), Alpha::R17)
            .addImm(getLower16(TargetState))
            .addReg(Alpha::R17);
      }
      BuildMI(MBB, MBBI, dl,
              TII.get(STI.isAlpha32() ? Alpha::ADDLr : Alpha::BISr), Alpha::R18)
          .addReg(Alpha::R31)
          .addReg(Alpha::R15);
      for (MCRegister UseReg : {Alpha::R16, Alpha::R17, Alpha::R18})
        MBBI->addOperand(MF, MachineOperand::CreateReg(UseReg, /*isDef=*/false,
                                                       /*isImp=*/true));
      MBBI->addOperand(MF, MachineOperand::CreateReg(Alpha::R26, /*isDef=*/true,
                                                     /*isImp=*/true,
                                                     /*isKill=*/false,
                                                     /*isDead=*/true));
      return;
    }
    BuildMI(MBB, MBBI, dl, TII.get(Alpha::LDAHr), Alpha::R0)
        .addMBB(Target)
        .addReg(Alpha::R31);
    BuildMI(MBB, MBBI, dl, TII.get(Alpha::LDAr), Alpha::R0)
        .addMBB(Target)
        .addReg(Alpha::R0);
  }

  // Get the number of bytes allocated from the FrameInfo (or minimal funclet
  // frame size for Windows EH funclets).
  const bool IsWinFunclet =
      MF.getSubtarget().getTargetTriple().isOSWindows() &&
      isInWinEHFunclet(MF, MBB);
  int64_t NumBytes =
      IsWinFunclet ? getWinEHFuncletFrameSize(MF) : MFI.getStackSize();

  if (FP && MF.getSubtarget().getTargetTriple().isOSWindows()) {
    // The callee-saved reloads, inserted before emitEpilogue, address their
    // slots from $30. Restore $30 from $15 ahead of them (not in a funclet,
    // whose $15 is its parent's frame). Then reload $15 last, so that NT,
    // which treats every PC before the final deallocation as body code, can
    // still reverse-execute the prologue's `bis $30, $30, $15`.
    if (!IsFuncletReturn && !IsWinFunclet) {
      MachineBasicBlock::iterator I = MBBI;
      MachineBasicBlock::iterator InsertPt = MBBI;
      size_t Remaining = MFI.getCalleeSavedInfo().size();
      while (Remaining && I != MBB.begin()) {
        --I;
        if (I->isDebugInstr() || I->isMetaInstruction())
          continue;
        if (I->getFlag(MachineInstr::FrameDestroy)) {
          InsertPt = I;
          --Remaining;
        } else {
          break;
        }
      }
      BuildMI(MBB, InsertPt, dl, TII.get(Alpha::BISr), Alpha::R30)
          .addReg(Alpha::R15)
          .addReg(Alpha::R15);
    }
    if (NumBytes > Alpha::IMM_HIGH)
      emitNTFrameSize(MBB, MBBI, dl, NumBytes);
    BuildMI(MBB, MBBI, dl, TII.get(Alpha::LDQ), Alpha::R15)
        .addImm(getFPSaveOffset(MF))
        .addReg(Alpha::R30)
        .setMIFlag(MachineInstr::FrameDestroy);
  } else if (FP) {
    // copy the FP into the SP (discards allocas and realignment)
    BuildMI(MBB, MBBI, dl, TII.get(Alpha::BISr), Alpha::R30)
        .addReg(Alpha::R15)
        .addReg(Alpha::R15)
        .setMIFlag(MachineInstr::FrameDestroy);
    // restore the FP
    BuildMI(MBB, MBBI, dl, TII.get(Alpha::LDQ), Alpha::R15)
        .addImm(getFPSaveOffset(MF))
        .addReg(Alpha::R15)
        .setMIFlag(MachineInstr::FrameDestroy);
  }

  if (NumBytes > Alpha::IMM_HIGH &&
      MF.getSubtarget().getTargetTriple().isOSWindows()) {
    // NT recognizes an epilogue only at the ret, or at a single `lda $30` or
    // `addq $30, Rx, $30` directly before it.
    if (!FP)
      emitNTFrameSize(MBB, MBBI, dl, NumBytes);
    BuildMI(MBB, MBBI, dl, TII.get(Alpha::ADDQr), Alpha::R30)
        .addReg(Alpha::R30)
        .addReg(Alpha::R28)
        .setMIFlag(MachineInstr::FrameDestroy);
  } else if (NumBytes != 0) {
    if (NumBytes <= Alpha::IMM_HIGH) {
      BuildMI(MBB, MBBI, dl, TII.get(Alpha::LDA), Alpha::R30)
          .addImm(NumBytes)
          .addReg(Alpha::R30)
          .setMIFlag(MachineInstr::FrameDestroy);
    } else if (getUpper16(NumBytes) <= Alpha::IMM_HIGH) {
      BuildMI(MBB, MBBI, dl, TII.get(Alpha::LDAH), Alpha::R30)
          .addImm(getUpper16(NumBytes))
          .addReg(Alpha::R30)
          .setMIFlag(MachineInstr::FrameDestroy);
      BuildMI(MBB, MBBI, dl, TII.get(Alpha::LDA), Alpha::R30)
          .addImm(getLower16(NumBytes))
          .addReg(Alpha::R30)
          .setMIFlag(MachineInstr::FrameDestroy);
    } else {
      report_fatal_error("Too big a stack frame at " + Twine(NumBytes));
    }
  }
}

void AlphaFrameLowering::emitNTFrameSize(MachineBasicBlock &MBB,
                                         MachineBasicBlock::iterator MBBI,
                                         const DebugLoc &DL,
                                         int64_t NumBytes) const {
  const TargetInstrInfo &TII = *MBB.getParent()->getSubtarget().getInstrInfo();
  if (getUpper16(NumBytes) > Alpha::IMM_HIGH)
    report_fatal_error("Too big a stack frame at " + Twine(NumBytes));
  BuildMI(MBB, MBBI, DL, TII.get(Alpha::LDAH), Alpha::R28)
      .addImm(getUpper16(NumBytes))
      .addReg(Alpha::R31);
  BuildMI(MBB, MBBI, DL, TII.get(Alpha::LDA), Alpha::R28)
      .addImm(getLower16(NumBytes))
      .addReg(Alpha::R28);
}

bool AlphaFrameLowering::spillCalleeSavedRegisters(
    MachineBasicBlock &MBB, MachineBasicBlock::iterator MI,
    ArrayRef<CalleeSavedInfo> CSI,
    const TargetRegisterInfo *TRI) const {
  const TargetInstrInfo &TII = *MBB.getParent()->getSubtarget().getInstrInfo();

  for (const CalleeSavedInfo &CS : CSI) {
    MCRegister Reg = CS.getReg();
    bool IsLiveIn = MBB.isLiveIn(Reg);
    if (!IsLiveIn)
      MBB.addLiveIn(Reg);
    bool IsKill = !IsLiveIn;
    if (CS.isSpilledToReg()) {
      BuildMI(MBB, MI, DebugLoc(), TII.get(TargetOpcode::COPY), CS.getDstReg())
          .addReg(Reg, getKillRegState(IsKill))
          .setMIFlag(MachineInstr::FrameSetup);
      continue;
    }

    const TargetRegisterClass *RC = TRI->getMinimalPhysRegClass(Reg);
    TII.storeRegToStackSlot(MBB, MI, Reg, IsKill, CS.getFrameIdx(), RC,
                            Register(), MachineInstr::FrameSetup);
  }
  return true;
}

bool AlphaFrameLowering::restoreCalleeSavedRegisters(
    MachineBasicBlock &MBB, MachineBasicBlock::iterator MI,
    MutableArrayRef<CalleeSavedInfo> CSI,
    const TargetRegisterInfo *TRI) const {
  if (MI != MBB.end() && MI->getOpcode() == Alpha::CATCHRET &&
      MBB.getParent()->getSubtarget<AlphaSubtarget>().getTargetTriple()
          .isOSBinFormatCOFF())
    return true;
  const TargetInstrInfo &TII = *MBB.getParent()->getSubtarget().getInstrInfo();

  for (size_t I = CSI.size(); I != 0; --I) {
    const CalleeSavedInfo &CS = CSI[I - 1];
    MCRegister Reg = CS.getReg();
    if (CS.isSpilledToReg()) {
      BuildMI(MBB, MI, DebugLoc(), TII.get(TargetOpcode::COPY), Reg)
          .addReg(CS.getDstReg(), getKillRegState(true))
          .setMIFlag(MachineInstr::FrameDestroy);
      continue;
    }

    const TargetRegisterClass *RC = TRI->getMinimalPhysRegClass(Reg);
    TII.loadRegFromStackSlot(MBB, MI, Reg, CS.getFrameIdx(), RC, Register(),
                             /*SubReg=*/0, MachineInstr::FrameDestroy);
  }
  return true;
}
