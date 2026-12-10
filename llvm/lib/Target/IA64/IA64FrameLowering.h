//===-- IA64FrameLowering.h - Frame Lowering for IA-64 ----------*- C++ -*-===//
//
// Part of the LLVM Project, under the Apache License v2.0 with LLVM Exceptions.
// See https://llvm.org/LICENSE.txt for license information.
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
//
//===----------------------------------------------------------------------===//
//
// Declares the IA-64 (Intel Itanium) TargetFrameLowering implementation
// handling 16-byte aligned frames, the 16-byte caller scratch area, NaT-safe
// st8.spill/ld8.fill + ar.unat callee-saved spills, Windows 8 KB __chkstk
// probing, and the post-PEI IA64RSEFrameFinalizer compaction pass.
//
//===----------------------------------------------------------------------===//

#ifndef LLVM_LIB_TARGET_IA64_IA64FRAMELOWERING_H
#define LLVM_LIB_TARGET_IA64_IA64FRAMELOWERING_H

#include "IA64.h"
#include "llvm/CodeGen/TargetFrameLowering.h"

namespace llvm {

class IA64Subtarget;

class IA64FrameLowering : public TargetFrameLowering {
  const IA64Subtarget &STI;

public:
  explicit IA64FrameLowering(const IA64Subtarget &STI)
      : TargetFrameLowering(StackGrowsDown, Align(16), /*LocalAreaOffset=*/0,
                            /*TransAl=*/Align(16), /*StackReal=*/false),
        STI(STI) {}

  void emitPrologue(MachineFunction &MF,
                    MachineBasicBlock &MBB) const override;
  void emitEpilogue(MachineFunction &MF,
                    MachineBasicBlock &MBB) const override;

  void determineCalleeSaves(MachineFunction &MF, BitVector &SavedRegs,
                            RegScavenger *RS) const override;

  bool
  assignCalleeSavedSpillSlots(MachineFunction &MF,
                              const TargetRegisterInfo *TRI,
                              std::vector<CalleeSavedInfo> &CSI) const override;

  bool spillCalleeSavedRegisters(MachineBasicBlock &MBB,
                                 MachineBasicBlock::iterator MI,
                                 ArrayRef<CalleeSavedInfo> CSI,
                                 const TargetRegisterInfo *TRI) const override;

  bool
  restoreCalleeSavedRegisters(MachineBasicBlock &MBB,
                              MachineBasicBlock::iterator MI,
                              MutableArrayRef<CalleeSavedInfo> CSI,
                              const TargetRegisterInfo *TRI) const override;

  MachineBasicBlock::iterator
  eliminateCallFramePseudoInstr(MachineFunction &MF, MachineBasicBlock &MBB,
                                MachineBasicBlock::iterator MI) const override;

  void processFunctionBeforeFrameFinalized(
      MachineFunction &MF, RegScavenger *RS = nullptr) const override;

  void processFunctionBeforeFrameIndicesReplaced(
      MachineFunction &MF, RegScavenger *RS = nullptr) const override;

  bool enableShrinkWrapping(const MachineFunction &MF) const override;
  bool
  enableWindowsCFIShrinkWrapping(const MachineFunction &MF) const override {
    return enableShrinkWrapping(MF);
  }
  bool canUseAsPrologue(const MachineBasicBlock &MBB) const override;
  bool canUseAsEpilogue(const MachineBasicBlock &MBB) const override;

  bool hasFPImpl(const MachineFunction &MF) const override;
  bool hasReservedCallFrame(const MachineFunction &MF) const override;
  StackOffset getFrameIndexReference(const MachineFunction &MF, int FI,
                                     Register &FrameReg) const override;

  unsigned getWinEHParentFrameOffset(const MachineFunction &MF) const override {
    return 0;
  }
};

} // end namespace llvm

#endif // LLVM_LIB_TARGET_IA64_IA64FRAMELOWERING_H
