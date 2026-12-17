//===-- IA64RegisterInfo.cpp - IA-64 Register Information -----------------===//
//
// Part of the LLVM Project, under the Apache License v2.0 with LLVM Exceptions.
// See https://llvm.org/LICENSE.txt for license information.
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
//
//===----------------------------------------------------------------------===//
//
// Implements the IA-64 (Intel Itanium) TargetRegisterInfo hooks, including
// RSE-aware register reservation, constant physical registers, and frame index
// elimination (since IA-64 memory operations take a single base register).
//
//===----------------------------------------------------------------------===//

#include "IA64RegisterInfo.h"
#include "IA64.h"
#include "IA64FrameLowering.h"
#include "IA64InstrInfo.h"
#include "IA64MachineFunctionInfo.h"
#include "IA64Subtarget.h"
#include "llvm/ADT/BitVector.h"
#include "llvm/ADT/StringRef.h"
#include "llvm/CodeGen/LiveRegMatrix.h"
#include "llvm/CodeGen/MachineFrameInfo.h"
#include "llvm/CodeGen/MachineFunction.h"
#include "llvm/CodeGen/MachineInstrBuilder.h"
#include "llvm/CodeGen/MachineRegisterInfo.h"
#include "llvm/CodeGen/RegisterScavenging.h"
#include "llvm/CodeGen/TargetFrameLowering.h"
#include "llvm/CodeGen/TargetInstrInfo.h"
#include "llvm/IR/Function.h"
#include "llvm/Support/CommandLine.h"
#include "llvm/Support/ErrorHandling.h"
#include "llvm/Support/MathExtras.h"
#include <cctype>
#include <string>

#define DEBUG_TYPE "ia64-reg-info"

#define GET_REGINFO_TARGET_DESC
#include "IA64GenRegisterInfo.inc"

using namespace llvm;

static cl::opt<std::string> IA64FixedRange(
    "ia64-fixed-range", cl::init(""),
    cl::desc("Comma-separated register ranges to reserve on IA-64 "
             "(e.g. f32-f127,r4-r7)"));

static bool parseIA64RegName(StringRef Name, char &Kind, unsigned &Num) {
  Name = Name.trim();
  if (Name.size() < 2)
    return false;
  char Prefix = static_cast<char>(std::tolower(static_cast<unsigned char>(Name[0])));
  if (Prefix != 'r' && Prefix != 'f' && Prefix != 'b' && Prefix != 'p')
    return false;
  unsigned Idx = 0;
  if (Name.drop_front(1).getAsInteger(10, Idx))
    return false;
  unsigned MaxIdx = (Prefix == 'b') ? 7 : ((Prefix == 'p') ? 63 : 127);
  if (Idx > MaxIdx)
    return false;
  Kind = Prefix;
  Num = Idx;
  return true;
}

static void applyFixedRangeSpec(StringRef Spec, BitVector &Reserved) {
  while (!Spec.empty()) {
    auto [Entry, Rest] = Spec.split(',');
    Spec = Rest;
    Entry = Entry.trim();
    if (Entry.empty())
      continue;

    auto [StartStr, EndStr] = Entry.split('-');
    char StartKind = 0, EndKind = 0;
    unsigned StartIdx = 0, EndIdx = 0;
    if (!parseIA64RegName(StartStr, StartKind, StartIdx))
      report_fatal_error("Invalid IA-64 fixed-range register: " + StartStr);
    if (EndStr.empty()) {
      EndKind = StartKind;
      EndIdx = StartIdx;
    } else if (!parseIA64RegName(EndStr, EndKind, EndIdx) ||
               EndKind != StartKind || EndIdx < StartIdx) {
      report_fatal_error("Invalid IA-64 fixed-range specification: " + Entry);
    }

    MCRegister BaseReg;
    switch (StartKind) {
    case 'r':
      BaseReg = IA64::R0;
      break;
    case 'f':
      BaseReg = IA64::F0;
      break;
    case 'b':
      BaseReg = IA64::B0;
      break;
    case 'p':
      BaseReg = IA64::P0;
      break;
    default:
      llvm_unreachable("Unhandled IA-64 register class prefix");
    }
    for (unsigned I = StartIdx; I <= EndIdx; ++I)
      Reserved.set(BaseReg + I);
  }
}

IA64RegisterInfo::IA64RegisterInfo() : IA64GenRegisterInfo(IA64::B0) {
  initIA64LLVMToCVRegMapping(this);
}

const MCPhysReg *
IA64RegisterInfo::getCalleeSavedRegs(const MachineFunction *MF) const {
  return CSR_IA64_SaveList;
}

const uint32_t *
IA64RegisterInfo::getCallPreservedMask(const MachineFunction &MF,
                                       CallingConv::ID CC) const {
  return CSR_IA64_CallPreserved_RegMask;
}

const uint32_t *IA64RegisterInfo::getNoPreservedMask() const {
  return CSR_IA64_NoRegs_RegMask;
}

BitVector IA64RegisterInfo::getReservedRegs(const MachineFunction &MF) const {
  BitVector Reserved(getNumRegs());
  const TargetFrameLowering *TFI = MF.getSubtarget().getFrameLowering();

  // Architectural constant registers.
  Reserved.set(IA64::R0);
  Reserved.set(IA64::F0);
  Reserved.set(IA64::F1);
  Reserved.set(IA64::P0);

  // Fixed ABI general registers: r1 (gp), r12 (sp), r13 (tp / TEB).
  Reserved.set(IA64::R1);
  Reserved.set(IA64::R12);
  Reserved.set(IA64::R13);

  // Reserve static callee-saved r7 as frame pointer when needed.
  if (TFI->hasFP(MF))
    Reserved.set(IA64::R7);

  // Reserve r112 (dedicated SCRA-safe emergency scavenging address temporary,
  // compacted into the RSE frame only if actually used) and r113..r127 (up to
  // 7 special RSE save locals [ar.pfs, b0, gp, sp, ar.unat, priunat, pr] + 8
  // call output slots, guaranteeing sof <= 80 + 1 + 7 + 8 = 96) plus virtual
  // OUT0..OUT7.
  for (unsigned Reg = IA64::R112; Reg <= IA64::R127; ++Reg)
    Reserved.set(Reg);
  for (unsigned Reg = IA64::OUT0; Reg <= IA64::OUT7; ++Reg)
    Reserved.set(Reg);

  // Callee-saved predicates (p1..p5, p16..p63) are allocatable and bulk-saved
  // via `mov loc_pr = pr` / `mov pr = loc_pr, 0x1003e` when modified.

  // Non-allocatable system, application, and control registers.
  Reserved.set(IA64::PR_REG);
  Reserved.set(IA64::PR_ROT);
  Reserved.set(IA64::IP);
  Reserved.set(IA64::UM);
  Reserved.set(IA64::PSR);
  Reserved.set(IA64::PSR_L);
  Reserved.set(IA64::PSR_UM);
  for (unsigned Reg = IA64::AR0; Reg <= IA64::AR127; ++Reg)
    Reserved.set(Reg);
  for (unsigned Reg = IA64::CR0; Reg <= IA64::CR127; ++Reg)
    Reserved.set(Reg);

  // Reserve high floating-point registers f32-f127 when +reserve-f32-f127 is
  // enabled (Linux kernel -mfixed-range=f32-f127).
  const IA64Subtarget &STI = MF.getSubtarget<IA64Subtarget>();
  if (STI.reserveF32F127()) {
    for (unsigned Reg = IA64::F32; Reg <= IA64::F127; ++Reg)
      Reserved.set(Reg);
  }

  // Reserve hardware rotating register windows whenever this function contains
  // a br.ctop / br.wtop software-pipelined loop:
  //  - r32..r(32 + sor - 1): rotating GR window so RAGreedy never allocates
  //    any non-loop virtual register inside the rotating region.
  //  - f32..f127 & p16..p63: unconditionally rotated on every br.ctop /
  //    br.wtop so loop-invariant values never land in rotating registers.
  //  - r111 (when ar.lc is saved): preserves headroom for the 8th special RSE
  //    save local (SaveLcReg) so sof <= 96 always holds.
  if (const auto *IA64MFI = MF.getInfo<IA64MachineFunctionInfo>()) {
    if (IA64MFI->getHasRotatingSWP()) {
      unsigned RotGRs = IA64MFI->getRotatingGRs();
      for (unsigned I = 0; I < RotGRs && IA64::R32 + I <= IA64::R111; ++I)
        Reserved.set(IA64::R32 + I);
      for (unsigned Reg = IA64::F32; Reg <= IA64::F127; ++Reg)
        Reserved.set(Reg);
      for (unsigned Reg = IA64::P16; Reg <= IA64::P63; ++Reg)
        Reserved.set(Reg);
    }
    if (IA64MFI->getNeedsLcSave())
      Reserved.set(IA64::R111);
  }

  // Reserve additional registers requested via -ia64-fixed-range or the
  // function attribute "ia64-fixed-range".
  if (!IA64FixedRange.empty())
    applyFixedRangeSpec(IA64FixedRange, Reserved);
  const Function &F = MF.getFunction();
  if (F.hasFnAttribute("ia64-fixed-range"))
    applyFixedRangeSpec(
        F.getFnAttribute("ia64-fixed-range").getValueAsString(), Reserved);

  return Reserved;
}

BitVector IA64RegisterInfo::getExternalFixedReservedRegs(
    const MachineFunction &MF) const {
  BitVector Reserved(getNumRegs());
  const IA64Subtarget &STI = MF.getSubtarget<IA64Subtarget>();
  if (STI.reserveF32F127()) {
    for (unsigned Reg = IA64::F32; Reg <= IA64::F127; ++Reg)
      Reserved.set(Reg);
  }
  if (!IA64FixedRange.empty())
    applyFixedRangeSpec(IA64FixedRange, Reserved);
  const Function &F = MF.getFunction();
  if (F.hasFnAttribute("ia64-fixed-range"))
    applyFixedRangeSpec(
        F.getFnAttribute("ia64-fixed-range").getValueAsString(), Reserved);
  return Reserved;
}

bool IA64RegisterInfo::isCallerPreservedPhysReg(
    MCRegister PhysReg, const MachineFunction &MF) const {
  if (PhysReg != IA64::R1)
    return false;

  const IA64Subtarget &STI = MF.getSubtarget<IA64Subtarget>();
  const auto *IA64MFI = MF.getInfo<IA64MachineFunctionInfo>();
  // After IA64ExpandPseudo expands indirect calls into explicit
  // `ld8 r1 = [fptr] ;; br.call b0 = b6 ;; mov r1 = rSaveGp` sequences, r1 is
  // temporarily overwritten with the callee's GP and is no longer invariant at
  // every instruction boundary.
  if (IA64MFI && IA64MFI->getExpandedPseudos())
    return false;

  // Under exception handling without +constant-gp (WinEH funclets where
  // catchpad/cleanuppad entries clobber all registers and resume blocks
  // restore GP, or ELF landing pads that may enter with clobbered GP), avoid
  // treating r1 as caller-preserved across the entire function.
  if (!STI.hasConstantGP() &&
      (MF.hasEHFunclets() ||
       (STI.isTargetELF() && MF.getFunction().hasPersonalityFn())))
    return false;

  // Before IA64ExpandPseudo, PSEUDO_CALL_DIRECT / PSEUDO_CALL_INDIRECT
  // atomically preserve/restore the caller's GP at every MIR boundary. Any
  // other definition of r1 (such as inline assembly writing/clobbering r1 or
  // __setReg modifying r1) makes GP non-invariant.
  const MachineRegisterInfo &MRI = MF.getRegInfo();
  for (const MachineInstr &DefMI : MRI.def_instructions(IA64::R1)) {
    if (DefMI.getOpcode() != IA64::PSEUDO_CALL_INDIRECT)
      return false;
  }
  return true;
}

bool IA64RegisterInfo::getRegAllocationHints(
    Register VirtReg, ArrayRef<MCPhysReg> Order,
    SmallSetVector<MCPhysReg, 16> &Hints, const MachineFunction &MF,
    const VirtRegMap *VRM, const LiveRegMatrix *Matrix) const {
  // Preserve default copy-coalescing hints first (e.g. incoming r32..r39 or
  // return r8..r11), but avoid hinting an unused static callee-saved GR r4..r7
  // when RSE stacked locals are available.
  bool HardHint = TargetRegisterInfo::getRegAllocationHints(
      VirtReg, Order, Hints, MF, VRM, Matrix);
  if (HardHint)
    return true;

  const MachineRegisterInfo &MRI = MF.getRegInfo();
  if (MRI.getRegClass(VirtReg) == &IA64::GRRegClass && !Hints.empty()) {
    Hints.remove_if([&](MCPhysReg Reg) {
      return Reg >= IA64::R4 && Reg <= IA64::R7 &&
             (!Matrix || !Matrix->isPhysRegUsed(Reg)) &&
             !MRI.isPhysRegUsed(Reg);
    });
  }
  return false;
}

bool IA64RegisterInfo::useFPForScavengingIndex(
    const MachineFunction &MF) const {
  return MF.getSubtarget().getFrameLowering()->hasFP(MF);
}

Register IA64RegisterInfo::getFrameRegister(const MachineFunction &MF) const {
  const TargetFrameLowering *TFI = MF.getSubtarget().getFrameLowering();
  return TFI->hasFP(MF) ? IA64::R7 : IA64::R12;
}

static void emitAddFrameOffset(MachineBasicBlock &MBB,
                               MachineBasicBlock::iterator II,
                               const DebugLoc &DL, const TargetInstrInfo &TII,
                               MachineRegisterInfo &MRI, Register DstReg,
                               Register BaseReg, int64_t Offset,
                               uint32_t MIFlags) {
  if (isInt<14>(Offset)) {
    BuildMI(MBB, II, DL, TII.get(IA64::ADDS), DstReg)
        .addImm(Offset)
        .addReg(BaseReg)
        .addReg(IA64::P0)
        .setMIFlags(MIFlags);
    return;
  }

  Register ImmReg = DstReg;
  bool NeedScratch = (DstReg == BaseReg);
  if (NeedScratch)
    ImmReg = MRI.createVirtualRegister(&IA64::GRRegClass);

  if (isInt<22>(Offset)) {
    BuildMI(MBB, II, DL, TII.get(IA64::ADDL), ImmReg)
        .addImm(Offset)
        .addReg(IA64::R0)
        .addReg(IA64::P0)
        .setMIFlags(MIFlags);
  } else {
    BuildMI(MBB, II, DL, TII.get(IA64::MOVL), ImmReg)
        .addImm(Offset)
        .addReg(IA64::P0)
        .setMIFlags(MIFlags);
  }

  BuildMI(MBB, II, DL, TII.get(IA64::ADD), DstReg)
      .addReg(BaseReg)
      .addReg(ImmReg, NeedScratch ? RegState::Kill : RegState::NoFlags)
      .addReg(IA64::P0)
      .setMIFlags(MIFlags);
}

bool IA64RegisterInfo::eliminateFrameIndex(MachineBasicBlock::iterator II,
                                           int SPAdj, unsigned FIOperandNum,
                                           RegScavenger *RS) const {
  MachineInstr &MI = *II;
  MachineBasicBlock &MBB = *MI.getParent();
  MachineFunction &MF = *MBB.getParent();
  const MachineFrameInfo &MFI = MF.getFrameInfo();
  MachineRegisterInfo &MRI = MF.getRegInfo();
  const TargetInstrInfo &TII = *MF.getSubtarget().getInstrInfo();
  DebugLoc DL = MI.getDebugLoc();
  uint32_t MIFlags = MI.getFlags();

  int FrameIndex = MI.getOperand(FIOperandNum).getIndex();

  if (MI.getOpcode() == TargetOpcode::LOCAL_ESCAPE) {
    // On Windows IA-64 WinEH, the establisher frame is psp (incoming sp) with
    // SEHSetFrameOffset == 0, matching WinException::getFrameIndexOffset() and
    // Intrinsic::localaddress.
    int64_t EscOff = MFI.getObjectOffset(FrameIndex);
    if (!MF.getSubtarget<IA64Subtarget>().isTargetWindows())
      EscOff += static_cast<int64_t>(MFI.getStackSize());
    MI.getOperand(FIOperandNum).ChangeToImmediate(EscOff);
    return false;
  }

  // Prologue/epilogue callee-save spills and restores always address via sp
  // (r12), which holds the fixed frame base before r7 is initialized in the
  // prologue and after sp is restored from r7 in the epilogue.
  bool IsPrologOrEpilog = MI.getFlag(MachineInstr::FrameSetup) ||
                          MI.getFlag(MachineInstr::FrameDestroy);
  Register BaseReg = IsPrologOrEpilog ? Register(IA64::R12)
                                      : getFrameRegister(MF);

  int64_t Offset = MFI.getObjectOffset(FrameIndex) +
                   static_cast<int64_t>(MFI.getStackSize());
  if (BaseReg == IA64::R12)
    Offset += SPAdj;

  // Handle DBG_VALUE / DBG_VALUE_LIST metadata instructions safely if reached.
  if (MI.isDebugValue()) {
    MI.getOperand(FIOperandNum).ChangeToRegister(BaseReg, /*isDef=*/false);
    if (MI.isIndirectDebugValue() && FIOperandNum + 1 < MI.getNumOperands() &&
        MI.getOperand(FIOperandNum + 1).isImm()) {
      int64_t NewOff = MI.getOperand(FIOperandNum + 1).getImm() + Offset;
      MI.getOperand(FIOperandNum + 1).ChangeToImmediate(NewOff);
    }
    return false;
  }

  unsigned Opc = MI.getOpcode();

  // Add the pseudo's trailing immediate byte offset operand when present.
  auto getTotalOffset = [&]() -> int64_t {
    if (FIOperandNum + 1 < MI.getNumOperands() &&
        MI.getOperand(FIOperandNum + 1).isImm())
      return Offset + MI.getOperand(FIOperandNum + 1).getImm();
    return Offset;
  };

  if (Opc == IA64::PSEUDO_FI_ADDR) {
    Register DstReg = MI.getOperand(0).getReg();
    emitAddFrameOffset(MBB, II, DL, TII, MRI, DstReg, BaseReg, getTotalOffset(),
                       MIFlags);
    MI.eraseFromParent();
    return true;
  }

  int64_t TotalOff = getTotalOffset();
  bool IsEmergencySlot = RS && RS->isScavengingFrameIndex(FrameIndex);

  // For normal spills/reloads, compute the address into ReuseReg (when free)
  // or a freshly created virtual register scavenged by PEI.
  // For an emergency spill slot with non-zero offset, compute the effective
  // address into reserved stacked GR r112 so sp (r12) is never dynamically
  // adjusted inside a fixed-frame body (preserving SCRA unwind invariants) and
  // no new virtual register is created during scavenging. IA64RSEFrameFinalizer
  // compacts r112 into the RSE frame only if it is actually referenced.
  auto emitMemAddr = [&](Register ReuseReg) -> std::pair<Register, bool> {
    if (TotalOff == 0)
      return {BaseReg, false};
    if (ReuseReg && ReuseReg != BaseReg) {
      emitAddFrameOffset(MBB, II, DL, TII, MRI, ReuseReg, BaseReg, TotalOff,
                         MIFlags);
      return {ReuseReg, false};
    }
    if (IsEmergencySlot) {
      emitAddFrameOffset(MBB, II, DL, TII, MRI, IA64::R112, BaseReg, TotalOff,
                         MIFlags);
      return {IA64::R112, true};
    }
    Register AddrReg = MRI.createVirtualRegister(&IA64::GRRegClass);
    emitAddFrameOffset(MBB, II, DL, TII, MRI, AddrReg, BaseReg, TotalOff,
                       MIFlags);
    return {AddrReg, true};
  };

  switch (Opc) {
  case IA64::PSEUDO_ST8_FI:
  case IA64::PSEUDO_ST8_SPILL_FI:
  case IA64::PSEUDO_STF_SPILL_FI: {
    const MachineOperand &ValOp = MI.getOperand(0);
    Register ValReg = ValOp.getReg();
    RegState ValState = getKillRegState(ValOp.isKill()) |
                        getUndefRegState(ValOp.isUndef()) |
                        getRenamableRegState(ValOp.isRenamable());
    unsigned StoreOpc = Opc == IA64::PSEUDO_ST8_FI
                            ? IA64::ST8
                            : (Opc == IA64::PSEUDO_ST8_SPILL_FI
                                   ? IA64::ST8_SPILL
                                   : IA64::STF_SPILL);
    auto [AddrReg, KillAddr] = emitMemAddr(Register());
    auto NewMI = BuildMI(MBB, II, DL, TII.get(StoreOpc))
                     .addReg(AddrReg, getKillRegState(KillAddr))
                     .addReg(ValReg, ValState)
                     .addReg(IA64::P0)
                     .setMIFlags(MIFlags);
    NewMI.cloneMemRefs(MI);
    MI.eraseFromParent();
    return true;
  }

  case IA64::PSEUDO_LD8_FI:
  case IA64::PSEUDO_LD8_FILL_FI:
  case IA64::PSEUDO_LDF_FILL_FI: {
    const MachineOperand &DstOp = MI.getOperand(0);
    Register DstReg = DstOp.getReg();
    RegState DstState =
        RegState::Define | getRenamableRegState(DstOp.isRenamable());
    unsigned LoadOpc = Opc == IA64::PSEUDO_LD8_FI
                           ? IA64::LD8
                           : (Opc == IA64::PSEUDO_LD8_FILL_FI
                                  ? IA64::LD8_FILL
                                  : IA64::LDF_FILL);
    // Integer loads can compute the effective address directly into DstReg
    // (ld8 rX = [rX] is legal and requires zero scratch registers).
    Register Reuse =
        (Opc != IA64::PSEUDO_LDF_FILL_FI && DstReg != BaseReg) ? DstReg
                                                               : Register();
    auto [AddrReg, KillAddr] = emitMemAddr(Reuse);
    auto NewMI = BuildMI(MBB, II, DL, TII.get(LoadOpc))
                     .addReg(DstReg, DstState)
                     .addReg(AddrReg, getKillRegState(KillAddr))
                     .addReg(IA64::P0)
                     .setMIFlags(MIFlags);
    NewMI.cloneMemRefs(MI);
    MI.eraseFromParent();
    return true;
  }

  case IA64::PSEUDO_STBR_FI: {
    assert(!IsEmergencySlot &&
           "Emergency scavenging slots are reserved for GR spills only");
    const MachineOperand &BrOp = MI.getOperand(0);
    Register BrReg = BrOp.getReg();
    RegState BrState = getKillRegState(BrOp.isKill()) |
                       getUndefRegState(BrOp.isUndef()) |
                       getRenamableRegState(BrOp.isRenamable());
    Register TmpGR = MRI.createVirtualRegister(&IA64::GRRegClass);
    BuildMI(MBB, II, DL, TII.get(IA64::MOV_FROM_BR), TmpGR)
        .addReg(BrReg, BrState)
        .addReg(IA64::P0)
        .setMIFlags(MIFlags);
    auto [AddrReg, KillAddr] = emitMemAddr(Register());
    auto NewMI = BuildMI(MBB, II, DL, TII.get(IA64::ST8))
                     .addReg(AddrReg, getKillRegState(KillAddr))
                     .addReg(TmpGR, RegState::Kill)
                     .addReg(IA64::P0)
                     .setMIFlags(MIFlags);
    NewMI.cloneMemRefs(MI);
    MI.eraseFromParent();
    return true;
  }

  case IA64::PSEUDO_LDBR_FI: {
    assert(!IsEmergencySlot &&
           "Emergency scavenging slots are reserved for GR reloads only");
    Register BrReg = MI.getOperand(0).getReg();
    Register TmpGR = MRI.createVirtualRegister(&IA64::GRRegClass);
    auto [AddrReg, KillAddr] = emitMemAddr(TmpGR);
    auto NewMI = BuildMI(MBB, II, DL, TII.get(IA64::LD8), TmpGR)
                     .addReg(AddrReg, getKillRegState(KillAddr))
                     .addReg(IA64::P0)
                     .setMIFlags(MIFlags);
    NewMI.cloneMemRefs(MI);
    BuildMI(MBB, II, DL, TII.get(IA64::MOV_TO_BR), BrReg)
        .addReg(TmpGR, RegState::Kill)
        .addImm(0)
        .addReg(IA64::P0)
        .setMIFlags(MIFlags);
    MI.eraseFromParent();
    return true;
  }

  case IA64::PSEUDO_STPR_FI: {
    assert(!IsEmergencySlot &&
           "Emergency scavenging slots are reserved for GR spills only");
    const MachineOperand &PrOp = MI.getOperand(0);
    Register PrReg = PrOp.getReg();
    RegState PrState = getKillRegState(PrOp.isKill()) |
                       getUndefRegState(PrOp.isUndef()) |
                       getRenamableRegState(PrOp.isRenamable());
    Register TmpGR = MRI.createVirtualRegister(&IA64::GRRegClass);
    BuildMI(MBB, II, DL, TII.get(IA64::ADDS), TmpGR)
        .addImm(0)
        .addReg(IA64::R0)
        .addReg(IA64::P0)
        .setMIFlags(MIFlags);
    BuildMI(MBB, II, DL, TII.get(IA64::ADDS), TmpGR)
        .addImm(1)
        .addReg(IA64::R0)
        .addReg(PrReg, PrState)
        .addReg(TmpGR, RegState::Implicit)
        .setMIFlags(MIFlags);
    auto [AddrReg, KillAddr] = emitMemAddr(Register());
    auto NewMI = BuildMI(MBB, II, DL, TII.get(IA64::ST1))
                     .addReg(AddrReg, getKillRegState(KillAddr))
                     .addReg(TmpGR, RegState::Kill)
                     .addReg(IA64::P0)
                     .setMIFlags(MIFlags);
    NewMI.cloneMemRefs(MI);
    MI.eraseFromParent();
    return true;
  }

  case IA64::PSEUDO_LDPR_FI: {
    assert(!IsEmergencySlot &&
           "Emergency scavenging slots are reserved for GR reloads only");
    Register PrReg = MI.getOperand(0).getReg();
    assert(PrReg != IA64::P0 && "Cannot reload constant predicate p0");
    Register TmpGR = MRI.createVirtualRegister(&IA64::GRRegClass);
    auto [AddrReg, KillAddr] = emitMemAddr(TmpGR);
    auto NewMI = BuildMI(MBB, II, DL, TII.get(IA64::LD1), TmpGR)
                     .addReg(AddrReg, getKillRegState(KillAddr))
                     .addReg(IA64::P0)
                     .setMIFlags(MIFlags);
    NewMI.cloneMemRefs(MI);
    // tbit.z p0, PrReg = TmpGR, 0 sets PrReg = bit 0 of TmpGR (p0 != PrReg).
    BuildMI(MBB, II, DL, TII.get(IA64::TBIT_Z))
        .addReg(IA64::P0, RegState::Define | RegState::Dead)
        .addReg(PrReg, RegState::Define)
        .addReg(TmpGR, RegState::Kill)
        .addImm(0)
        .addReg(IA64::P0)
        .setMIFlags(MIFlags);
    MI.eraseFromParent();
    return true;
  }

  default: {
    // Generic fallback (e.g. inline asm memory operand or metadata).
    if (Offset == 0) {
      MI.getOperand(FIOperandNum).ChangeToRegister(BaseReg, /*isDef=*/false);
    } else {
      Register AddrReg = MRI.createVirtualRegister(&IA64::GRRegClass);
      emitAddFrameOffset(MBB, II, DL, TII, MRI, AddrReg, BaseReg, Offset,
                         MIFlags);
      MI.getOperand(FIOperandNum)
          .ChangeToRegister(AddrReg, /*isDef=*/false, /*isImp=*/false,
                            /*isKill=*/true);
    }
    return false;
  }
  }
}
