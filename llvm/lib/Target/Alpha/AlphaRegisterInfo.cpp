//===- AlphaRegisterInfo.cpp - Alpha Register Information -------*- C++ -*-===//
//
//                     The LLVM Compiler Infrastructure
//
// This file is distributed under the University of Illinois Open Source
// License. See LICENSE.TXT for details.
//
//===----------------------------------------------------------------------===//
//
// This file contains the Alpha implementation of the TargetRegisterInfo class.
//
//===----------------------------------------------------------------------===//

#define DEBUG_TYPE "reginfo"
#include "AlphaRegisterInfo.h"
#include "Alpha.h"
#include "AlphaFrameLowering.h"
#include "AlphaMachineFunctionInfo.h"
#include "llvm/ADT/BitVector.h"
#include "llvm/ADT/STLExtras.h"
#include "llvm/CodeGen/Analysis.h"
#include "llvm/CodeGen/MachineFrameInfo.h"
#include "llvm/CodeGen/MachineFunction.h"
#include "llvm/CodeGen/MachineInstrBuilder.h"
#include "llvm/CodeGen/TargetFrameLowering.h"
#include "llvm/CodeGen/TargetInstrInfo.h"
#include "llvm/CodeGen/ValueTypes.h"
#include "llvm/IR/Constants.h"
#include "llvm/IR/Function.h"
#include "llvm/IR/Type.h"
#include "llvm/Support/CommandLine.h"
#include "llvm/Support/Debug.h"
#include "llvm/Support/ErrorHandling.h"
#include "llvm/Support/raw_ostream.h"
#include "llvm/Target/TargetMachine.h"
#include "llvm/Target/TargetOptions.h"
#include <cstdlib>

#define GET_REGINFO_TARGET_DESC
#include "AlphaGenRegisterInfo.inc"

using namespace llvm;

AlphaRegisterInfo::AlphaRegisterInfo(const TargetInstrInfo &tii)
  : AlphaGenRegisterInfo(Alpha::R26), TII(tii) {
  initLLVMToCVRegMapping(this);
}

static int64_t getUpper16(int64_t l) {
  // ldah adds hi << 16 and the following lda adds a sign-extended lo, so round
  // to the nearest multiple of 65536 (arithmetic shift for negative values).
  return (l + 0x8000) >> 16;
}

static int64_t getLower16(int64_t l) {
  int64_t h = getUpper16(l);
  return l - h * Alpha::IMM_MULT;
}

const MCPhysReg *AlphaRegisterInfo::getCalleeSavedRegs(
    const MachineFunction *MF) const {
  // Save $26 like a callee-saved register on both Windows and ELF so PEI
  // spills/restores it in non-leaf functions and emits CFI/unwind info for it.
  return CSR_Alpha_NT_SaveList;
}

const uint32_t *AlphaRegisterInfo::getCallPreservedMask(
    const MachineFunction &MF, CallingConv::ID CC) const {
  return CSR_Alpha_RegMask;
}

const uint32_t *AlphaRegisterInfo::getNoPreservedMask() const {
  return CSR_Alpha_NoRegs_RegMask;
}

BitVector AlphaRegisterInfo::getReservedRegs(const MachineFunction &MF) const {
  BitVector Reserved(getNumRegs());
  Reserved.set(Alpha::R15);
  Reserved.set(Alpha::R28); // AT: frame index elimination & atomic scratch
  // $29 ($gp) is reserved on ELF; on Windows COFF it is a volatile scratch GPR.
  if (!MF.getSubtarget().getTargetTriple().isOSBinFormatCOFF())
    Reserved.set(Alpha::R29);
  Reserved.set(Alpha::R30);
  Reserved.set(Alpha::R31);
  Reserved.set(Alpha::F31); // Hardwired +0.0 FP zero register
  if (AlphaFrameLowering::hasBP(MF))
    Reserved.set(AlphaFrameLowering::BasePtrReg);
  return Reserved;
}

bool AlphaRegisterInfo::canRealignStack(const MachineFunction &MF) const {
  if (!TargetRegisterInfo::canRealignStack(MF))
    return false;
  // $15 is always reserved. The base pointer must be reservable too, which it
  // no longer is once the reserved registers are frozen without it.
  return !AlphaFrameLowering::needsBasePointerIfRealigned(MF) ||
         MF.getRegInfo().canReserveReg(AlphaFrameLowering::BasePtrReg);
}

//===----------------------------------------------------------------------===//
// Stack Frame Processing methods
//===----------------------------------------------------------------------===//

//Alpha has a slightly funny stack:
//Args
//<- incoming SP
//fixed locals (and spills, callee saved, etc)
//<- FP
//variable locals
//<- SP

bool
AlphaRegisterInfo::eliminateFrameIndex(MachineBasicBlock::iterator II,
                                       int SPAdj, unsigned FIOperandNum,
                                       RegScavenger *RS) const {
  assert(SPAdj == 0 && "Unexpected");

  unsigned i = FIOperandNum;
  MachineInstr &MI = *II;
  MachineBasicBlock &MBB = *MI.getParent();
  MachineFunction &MF = *MBB.getParent();
  const auto *TFI = static_cast<const AlphaFrameLowering *>(
      MF.getSubtarget().getFrameLowering());

  while (i >= MI.getNumOperands() || !MI.getOperand(i).isFI()) {
    ++i;
    assert(i < MI.getNumOperands() && "Instr doesn't have FrameIndex operand!");
  }

  int FrameIndex = MI.getOperand(i).getIndex();

  // LOCAL_ESCAPE names a constant that llvm.localrecover adds to
  // llvm.localaddress, which Windows lowers to the incoming $30, or in a
  // realigned frame to the incoming $30 rounded down to the frame alignment.
  // Either way an escaped object is at its CFA offset from it.
  if (MI.getOpcode() == TargetOpcode::LOCAL_ESCAPE) {
    if (MF.getFrameInfo().isFixedObjectIndex(FrameIndex) &&
        hasStackRealignment(MF))
      report_fatal_error("Cannot escape a fixed object of a realigned frame");
    MI.getOperand(i).ChangeToImmediate(
        MF.getFrameInfo().getObjectOffset(FrameIndex));
    return false;
  }

  // The base register is $30 (SP), $15 (FP, the unaligned frame base), or
  // the aligned frame base ($30 or the base pointer) in a realigned frame.
  // Windows addresses callee-saved slots and funclet-local sponentry /
  // frameaddress(0) from $30; see AlphaFrameLowering::isCalleeSaveSlot.
  const auto *AFI = MF.getInfo<AlphaMachineFunctionInfo>();
  const bool IsWinFunclet =
      MF.getSubtarget().getTargetTriple().isOSWindows() &&
      isInWinEHFunclet(MF, MBB);
  const bool IsWinFuncletEntrySP =
      IsWinFunclet && MF.getFrameInfo().isFuncletEntrySPObjectIndex(FrameIndex);
  Register Base = IsWinFuncletEntrySP
                      ? Register(Alpha::R30)
                      : TFI->getFrameBaseRegister(MF, FrameIndex);
  MI.getOperand(i + 1).ChangeToRegister(Base, false);

  // Now add the frame object offset to the offset from the virtual frame index.
  int64_t Offset = MF.getFrameInfo().getObjectOffset(FrameIndex);

  LLVM_DEBUG(errs() << "FI: " << FrameIndex << " Offset: " << Offset << "\n");

  // A callee save or funclet-local entry-SP reference in a Windows EH funclet
  // addresses the funclet's own minimal stack frame rather than the parent's
  // full frame; a callee save in a two-step Windows prologue runs before the
  // second allocation step (see AlphaFrameLowering::emitPrologue).
  if (IsWinFuncletEntrySP) {
    Offset += TFI->getWinEHFuncletFrameSize(MF);
  } else if (IsWinFunclet &&
             AlphaFrameLowering::isCalleeSaveSlot(MF, FrameIndex)) {
    int64_t FuncletSaveArea = AFI->getWinFuncletSaveAreaSize();
    if (FuncletSaveArea && MI.getFlag(MachineInstr::FrameSetup))
      Offset += FuncletSaveArea;
    else
      Offset += TFI->getWinEHFuncletFrameSize(MF);
  } else if (int64_t SaveArea = AFI->getWinSaveAreaSize();
             SaveArea && MI.getFlag(MachineInstr::FrameSetup) &&
             AlphaFrameLowering::isCalleeSaveSlot(MF, FrameIndex)) {
    Offset += SaveArea;
  } else {
    Offset += MF.getFrameInfo().getStackSize();
  }

  LLVM_DEBUG(errs() << "Corrected Offset " << Offset
       << " for stack size: " << MF.getFrameInfo().getStackSize() << "\n");

  if (Offset > Alpha::IMM_HIGH || Offset < Alpha::IMM_LOW) {
    LLVM_DEBUG(errs() << "Unconditionally using R28 for evil purposes Offset: "
          << Offset << "\n");
    //so in this case, we need to use a temporary register, and move the
    //original inst off the SP/FP
    //fix up the old:
    MI.getOperand(i + 1).ChangeToRegister(Alpha::R28, false);
    MI.getOperand(i).ChangeToImmediate(getLower16(Offset));
    //insert the new
    MachineInstr *nMI =
        BuildMI(MF, MI.getDebugLoc(), TII.get(Alpha::LDAH), Alpha::R28)
            .addImm(getUpper16(Offset))
            .addReg(Base);
    if (MI.getFlag(MachineInstr::FrameSetup))
      nMI->setFlag(MachineInstr::FrameSetup);
    if (MI.getFlag(MachineInstr::FrameDestroy))
      nMI->setFlag(MachineInstr::FrameDestroy);
    MBB.insert(II, nMI);
  } else {
    MI.getOperand(i).ChangeToImmediate(Offset);
  }
  return false;
}

Register AlphaRegisterInfo::getFrameRegister(const MachineFunction &MF) const {
  const TargetFrameLowering *TFI = MF.getSubtarget().getFrameLowering();

  return TFI->hasFP(MF) ? Alpha::R15 : Alpha::R30;
}

std::string AlphaRegisterInfo::getPrettyName(unsigned reg)
{
  std::string s(AlphaRegStrings + AlphaRegDesc[reg].Name);
  return s;
}
