//===-- MipsFrameLowering.h - Define frame lowering for Mips ----*- C++ -*-===//
//
// Part of the LLVM Project, under the Apache License v2.0 with LLVM Exceptions.
// See https://llvm.org/LICENSE.txt for license information.
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
//
//===----------------------------------------------------------------------===//
//
//
//
//===----------------------------------------------------------------------===//

#ifndef LLVM_LIB_TARGET_MIPS_MIPSFRAMELOWERING_H
#define LLVM_LIB_TARGET_MIPS_MIPSFRAMELOWERING_H

#include "Mips.h"
#include "llvm/CodeGen/TargetFrameLowering.h"

namespace llvm {
  class MipsSubtarget;

class MipsFrameLowering : public TargetFrameLowering {
protected:
  const MipsSubtarget &STI;

  bool hasFPImpl(const MachineFunction &MF) const override;

public:
  explicit MipsFrameLowering(const MipsSubtarget &sti, Align Alignment)
      : TargetFrameLowering(StackGrowsDown, Alignment, 0, Alignment), STI(sti) {
  }

  static const MipsFrameLowering *create(const MipsSubtarget &ST);

  bool hasBP(const MachineFunction &MF) const;

  bool allocateScavengingFrameIndexesNearIncomingSP(
    const MachineFunction &MF) const override {
    return false;
  }

  bool enableShrinkWrapping(const MachineFunction &MF) const override;

  bool canUseAsPrologue(const MachineBasicBlock &MBB) const override;

  /// NTUW describes the state at every instruction, so code outside the frame
  /// needs no prologue. Disable shrink-wrapping when a personality function is
  /// present so EH handlers/funclets never precede the prologue.
  bool enableWindowsCFIShrinkWrapping(const MachineFunction &MF) const override {
    return MF.getTarget().getTargetTriple().usesNTRISCTableUnwind() &&
           !MF.getFunction().hasPersonalityFn();
  }

  /// The NT EstablisherFrame of a Windows MIPS function lies this many bytes
  /// below its incoming $sp (the first step of a two-step allocation, see
  /// MipsFunctionInfo::getWinPrologueSaveAreaSize).
  unsigned getWinEHParentFrameOffset(const MachineFunction &MF) const override;

  MachineBasicBlock::iterator
  eliminateCallFramePseudoInstr(MachineFunction &MF,
                                MachineBasicBlock &MBB,
                                MachineBasicBlock::iterator I) const override;

protected:
  uint64_t estimateStackSize(const MachineFunction &MF) const;
};

/// Create MipsFrameLowering objects.
const MipsFrameLowering *createMips16FrameLowering(const MipsSubtarget &ST);
const MipsFrameLowering *createMipsSEFrameLowering(const MipsSubtarget &ST);

} // End llvm namespace

#endif
