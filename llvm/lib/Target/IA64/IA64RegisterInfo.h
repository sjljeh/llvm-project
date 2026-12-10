//===-- IA64RegisterInfo.h - IA-64 Register Information Impl ----*- C++ -*-===//
//
// Part of the LLVM Project, under the Apache License v2.0 with LLVM Exceptions.
// See https://llvm.org/LICENSE.txt for license information.
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
//
//===----------------------------------------------------------------------===//
//
// Declares the IA-64 (Intel Itanium) implementation of TargetRegisterInfo.
//
//===----------------------------------------------------------------------===//

#ifndef LLVM_LIB_TARGET_IA64_IA64REGISTERINFO_H
#define LLVM_LIB_TARGET_IA64_IA64REGISTERINFO_H

#include "llvm/CodeGen/TargetRegisterInfo.h"

#define GET_REGINFO_HEADER
#include "IA64GenRegisterInfo.inc"

namespace llvm {

class IA64RegisterInfo : public IA64GenRegisterInfo {
public:
  IA64RegisterInfo();

  const MCPhysReg *getCalleeSavedRegs(const MachineFunction *MF) const override;
  const uint32_t *getCallPreservedMask(const MachineFunction &MF,
                                       CallingConv::ID CC) const override;
  const uint32_t *getNoPreservedMask() const override;

  BitVector getReservedRegs(const MachineFunction &MF) const override;

  unsigned getRegPressureLimit(const TargetRegisterClass *RC,
                               MachineFunction &MF) const override;
  unsigned getRegPressureSetLimit(const MachineFunction &MF,
                                  unsigned Idx) const override;

  unsigned getDynamicFrameRegCost(const MachineFunction &MF, MCRegister PhysReg,
                                  unsigned NumUsedInTier) const override;

  bool getRegAllocationHints(Register VirtReg, ArrayRef<MCPhysReg> Order,
                             SmallSetVector<MCPhysReg, 16> &Hints,
                             const MachineFunction &MF,
                             const VirtRegMap *VRM = nullptr,
                             const LiveRegMatrix *Matrix = nullptr)
      const override;
  void updateRegAllocHint(Register Reg, Register NewReg,
                          MachineFunction &MF) const override;

protected:
  void filterAndSortForAntiHintedRegs(
      Register VirtReg, MutableArrayRef<MCPhysReg> CustomOrder,
      const BitVector &AntiHintedRegUnits, const MachineFunction &MF,
      const LiveRegMatrix *Matrix = nullptr,
      const RegisterClassInfo *RegClassInfo = nullptr) const override;

public:

  bool requiresRegisterScavenging(const MachineFunction &MF) const override {
    return true;
  }
  bool requiresFrameIndexScavenging(const MachineFunction &MF) const override {
    return true;
  }
  bool useFPForScavengingIndex(const MachineFunction &MF) const override;

  bool eliminateFrameIndex(MachineBasicBlock::iterator II, int SPAdj,
                           unsigned FIOperandNum,
                           RegScavenger *RS = nullptr) const override;

  Register getFrameRegister(const MachineFunction &MF) const override;
};

} // end namespace llvm

#endif // LLVM_LIB_TARGET_IA64_IA64REGISTERINFO_H
