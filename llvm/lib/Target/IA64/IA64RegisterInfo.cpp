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
#include "llvm/ADT/SetVector.h"
#include "llvm/ADT/StringRef.h"
#include "llvm/CodeGen/MachineFrameInfo.h"
#include "llvm/CodeGen/MachineFunction.h"
#include "llvm/CodeGen/MachineInstrBuilder.h"
#include "llvm/CodeGen/MachineRegisterInfo.h"
#include "llvm/CodeGen/RegisterScavenging.h"
#include "llvm/CodeGen/TargetFrameLowering.h"
#include "llvm/CodeGen/TargetInstrInfo.h"
#include "llvm/CodeGen/VirtRegMap.h"
#include "llvm/IR/Function.h"
#include "llvm/Support/CommandLine.h"
#include "llvm/Support/ErrorHandling.h"
#include "llvm/Support/MathExtras.h"
#include <algorithm>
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

  // Reserve r112..r127 (up to 8 special RSE save locals [ar.pfs, b0, gp, sp,
  // ar.unat, priunat, pr, ar.lc] + 8 call output slots so sof <= 80 + 8 + 8 =
  // 96 is guaranteed) and virtual OUT0..OUT7.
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

unsigned IA64RegisterInfo::getRegPressureLimit(const TargetRegisterClass *RC,
                                               MachineFunction &MF) const {
  const IA64Subtarget &STI = MF.getSubtarget<IA64Subtarget>();
  const MachineFrameInfo &MFI = MF.getFrameInfo();
  const IA64MachineFunctionInfo *IA64MFI =
      MF.getInfo<IA64MachineFunctionInfo>();
  const bool HasCalls =
      MFI.hasCalls() || (IA64MFI && IA64MFI->getHasCalls());

  switch (RC->getID()) {
  case IA64::GRRegClassID:
    // IA-64 GR tiered pressure cliff:
    //  - Leaf functions have no nested call frames, so allow up to 104 GRs
    //    (24 static scratch + 80 stacked locals) to maximize 6/12-wide ILP.
    //  - Non-leaf functions stay inside the RSE sweet spot (~32-40 stacked
    //    locals + 24 static scratch) so call chains remain within the 96
    //    (Itanium 1-9300) / 128 (Poulson) physical stacked register pool.
    if (!HasCalls)
      return 104;
    return STI.isPoulson() ? 64 : 56;
  case IA64::GR0_3RegClassID:
    return 2;
  case IA64::FRRegClassID:
    // 106 volatile scratch FRs (f6..f15, f32..f127) before touching CSR FRs,
    // or 26 total when +reserve-f32-f127 (/QIPF_fr32) reserves f32..f127.
    return STI.reserveF32F127() ? 26 : 104;
  case IA64::PRRegClassID:
  case IA64::PR_NO0RegClassID:
    // 10 volatile scratch predicates (p6..p15) before bulk-saving pr CSRs.
    return 10;
  case IA64::BRRegClassID:
    return HasCalls ? 2 : 3;
  default:
    return IA64GenRegisterInfo::getRegPressureLimit(RC, MF);
  }
}

unsigned IA64RegisterInfo::getRegPressureSetLimit(const MachineFunction &MF,
                                                  unsigned Idx) const {
  unsigned BaseLimit = IA64GenRegisterInfo::getRegPressureSetLimit(MF, Idx);
  const TargetRegisterClass *RC = getLargestRegClassForRegPressureSet(Idx);
  if (!RC)
    return BaseLimit;
  unsigned TargetLimit =
      getRegPressureLimit(RC, const_cast<MachineFunction &>(MF));
  if (TargetLimit == 0)
    return BaseLimit;
  return std::min(BaseLimit, TargetLimit);
}

static bool isVolatileScratchGR(MCPhysReg Reg) {
  return (Reg >= IA64::R14 && Reg <= IA64::R31) || Reg == IA64::R2 ||
         Reg == IA64::R3 || (Reg >= IA64::R8 && Reg <= IA64::R11);
}

unsigned
IA64RegisterInfo::getDynamicFrameRegCost(const MachineFunction &MF,
                                         MCRegister PhysReg,
                                         unsigned NumUsedInTier) const {
  const MachineFrameInfo &MFI = MF.getFrameInfo();
  const IA64MachineFunctionInfo *IA64MFI =
      MF.getInfo<IA64MachineFunctionInfo>();
  bool HasCalls = MFI.hasCalls() || (IA64MFI && IA64MFI->getHasCalls());
  if (!HasCalls)
    return 0;

  // Only stacked local registers R32..R111 grow the RSE frame (alloc sof).
  if (PhysReg < IA64::R32 || PhysReg > IA64::R111)
    return 0;

  // Incoming argument slots R32..R32+NumIns-1 are already accounted for in sof.
  unsigned NumIns = IA64MFI ? std::min(IA64MFI->getNumIns(), 8U) : 0U;
  if (!MF.empty()) {
    for (const auto &LI : MF.front().liveins()) {
      if (LI.PhysReg >= IA64::R32 && LI.PhysReg <= IA64::R39)
        NumIns = std::max(NumIns,
                          static_cast<unsigned>(LI.PhysReg - IA64::R32) + 1U);
    }
  }
  if (PhysReg < IA64::R32 + NumIns)
    return 0;

  if (NumUsedInTier <= 10)
    return 2;
  if (NumUsedInTier <= 22)
    return 5;
  return 14;
}

bool IA64RegisterInfo::getRegAllocationHints(
    Register VirtReg, ArrayRef<MCPhysReg> Order,
    SmallSetVector<MCPhysReg, 16> &Hints, const MachineFunction &MF,
    const VirtRegMap *VRM, const LiveRegMatrix *Matrix) const {
  bool Hard = TargetRegisterInfo::getRegAllocationHints(VirtReg, Order, Hints,
                                                        MF, VRM, Matrix);
  if (Hard || !VRM || !VirtReg.isVirtual())
    return Hard;

  const IA64MachineFunctionInfo *IA64MFI =
      MF.getInfo<IA64MachineFunctionInfo>();
  if (!IA64MFI)
    return false;

  Register Mate = IA64MFI->getFPPairMate(VirtReg);
  if (!Mate.isValid() || !Mate.isVirtual() || Mate == VirtReg)
    return false;
  if (Mate.virtRegIndex() >= MF.getRegInfo().getNumVirtRegs())
    return false;
  if (!VRM->hasPhys(Mate))
    return false;

  MCRegister MatePhys = VRM->getPhys(Mate);
  if (MatePhys < IA64::F2 || MatePhys > IA64::F127)
    return false;

  unsigned MateParity = (MatePhys - IA64::F0) & 1U;
  unsigned Added = 0;
  for (MCPhysReg Cand : Order) {
    // Only hint volatile scratch FRs so parity hinting never triggers CSR
    // spills.
    bool IsVolatileFR = (Cand >= IA64::F6 && Cand <= IA64::F15) ||
                        (Cand >= IA64::F32 && Cand <= IA64::F127);
    if (!IsVolatileFR)
      continue;
    if ((((Cand - IA64::F0) & 1U) ^ MateParity) == 1U) {
      Hints.insert(Cand);
      if (++Added >= 8)
        break;
    }
  }
  return false;
}

void IA64RegisterInfo::updateRegAllocHint(Register Reg, Register NewReg,
                                          MachineFunction &MF) const {
  if (!Reg.isVirtual() || !NewReg.isVirtual())
    return;
  if (auto *IA64MFI = MF.getInfo<IA64MachineFunctionInfo>())
    IA64MFI->updateFPPairMate(Reg, NewReg);
}

void IA64RegisterInfo::filterAndSortForAntiHintedRegs(
    Register VirtReg, MutableArrayRef<MCPhysReg> CustomOrder,
    const BitVector &AntiHintedRegUnits, const MachineFunction &MF,
    const LiveRegMatrix *Matrix, const RegisterClassInfo *RegClassInfo) const {
  const TargetRegisterClass *RC = MF.getRegInfo().getRegClass(VirtReg);
  if (RC == &IA64::GRRegClass || RC == &IA64::GR0_3RegClass) {
    // Partition strictly within the leading volatile scratch prefix
    // (R14..R31, R2..R3, R8..R11) so soft anti-hints never push a scratch
    // register behind RSE stacked locals (R32..R111) or static CSRs (R4..R7).
    auto *VolatileEnd = std::find_if(
        CustomOrder.begin(), CustomOrder.end(),
        [](MCPhysReg Reg) { return !isVolatileScratchGR(Reg); });
    std::stable_partition(
        CustomOrder.begin(), VolatileEnd, [&](MCPhysReg Reg) {
          return !isAntiHintedReg(Reg, AntiHintedRegUnits);
        });
    return;
  }
  TargetRegisterInfo::filterAndSortForAntiHintedRegs(
      VirtReg, CustomOrder, AntiHintedRegUnits, MF, Matrix, RegClassInfo);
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
  // For an emergency spill slot with non-zero offset, never move sp upward
  // (Windows has no red zone) and never create a new VReg inside scavenging:
  // allocate 16 bytes downward on sp, save a temp GR (r26 or r27) at [sp],
  // compute the arbitrary 64-bit address into that temp GR, perform the
  // memory op, then reload the temp GR and pop 16 bytes from sp.
  Register EmergencySavedTmp;
  auto emitMemAddr = [&](Register ReuseReg,
                         Register ForbiddenReg) -> std::pair<Register, bool> {
    if (TotalOff == 0)
      return {BaseReg, false};
    if (ReuseReg && ReuseReg != BaseReg) {
      emitAddFrameOffset(MBB, II, DL, TII, MRI, ReuseReg, BaseReg, TotalOff,
                         MIFlags);
      return {ReuseReg, false};
    }
    if (IsEmergencySlot) {
      EmergencySavedTmp =
          (ForbiddenReg == IA64::R26) ? IA64::R27 : IA64::R26;
      BuildMI(MBB, II, DL, TII.get(IA64::ADDS), IA64::R12)
          .addImm(-16)
          .addReg(IA64::R12)
          .addReg(IA64::P0)
          .setMIFlags(MIFlags);
      BuildMI(MBB, II, DL, TII.get(IA64::ST8))
          .addReg(IA64::R12)
          .addReg(EmergencySavedTmp)
          .addReg(IA64::P0)
          .setMIFlags(MIFlags);
      int64_t AdjOff = TotalOff + (BaseReg == IA64::R12 ? 16 : 0);
      emitAddFrameOffset(MBB, II, DL, TII, MRI, EmergencySavedTmp, BaseReg,
                         AdjOff, MIFlags);
      return {EmergencySavedTmp, false};
    }
    Register AddrReg = MRI.createVirtualRegister(&IA64::GRRegClass);
    emitAddFrameOffset(MBB, II, DL, TII, MRI, AddrReg, BaseReg, TotalOff,
                       MIFlags);
    return {AddrReg, true};
  };

  auto restoreEmergencyTmp = [&]() {
    if (EmergencySavedTmp) {
      BuildMI(MBB, II, DL, TII.get(IA64::LD8), EmergencySavedTmp)
          .addReg(IA64::R12)
          .addReg(IA64::P0)
          .setMIFlags(MIFlags);
      BuildMI(MBB, II, DL, TII.get(IA64::ADDS), IA64::R12)
          .addImm(16)
          .addReg(IA64::R12)
          .addReg(IA64::P0)
          .setMIFlags(MIFlags);
      EmergencySavedTmp = Register();
    }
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
    auto [AddrReg, KillAddr] = emitMemAddr(Register(), ValReg);
    auto NewMI = BuildMI(MBB, II, DL, TII.get(StoreOpc))
                     .addReg(AddrReg, getKillRegState(KillAddr))
                     .addReg(ValReg, ValState)
                     .addReg(IA64::P0)
                     .setMIFlags(MIFlags);
    NewMI.cloneMemRefs(MI);
    restoreEmergencyTmp();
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
    auto [AddrReg, KillAddr] = emitMemAddr(Reuse, DstReg);
    auto NewMI = BuildMI(MBB, II, DL, TII.get(LoadOpc))
                     .addReg(DstReg, DstState)
                     .addReg(AddrReg, getKillRegState(KillAddr))
                     .addReg(IA64::P0)
                     .setMIFlags(MIFlags);
    NewMI.cloneMemRefs(MI);
    restoreEmergencyTmp();
    MI.eraseFromParent();
    return true;
  }

  case IA64::PSEUDO_STBR_FI: {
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
    auto [AddrReg, KillAddr] = emitMemAddr(Register(), TmpGR);
    auto NewMI = BuildMI(MBB, II, DL, TII.get(IA64::ST8))
                     .addReg(AddrReg, getKillRegState(KillAddr))
                     .addReg(TmpGR, RegState::Kill)
                     .addReg(IA64::P0)
                     .setMIFlags(MIFlags);
    NewMI.cloneMemRefs(MI);
    restoreEmergencyTmp();
    MI.eraseFromParent();
    return true;
  }

  case IA64::PSEUDO_LDBR_FI: {
    Register BrReg = MI.getOperand(0).getReg();
    Register TmpGR = MRI.createVirtualRegister(&IA64::GRRegClass);
    auto [AddrReg, KillAddr] = emitMemAddr(TmpGR, TmpGR);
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
    auto [AddrReg, KillAddr] = emitMemAddr(Register(), TmpGR);
    auto NewMI = BuildMI(MBB, II, DL, TII.get(IA64::ST1))
                     .addReg(AddrReg, getKillRegState(KillAddr))
                     .addReg(TmpGR, RegState::Kill)
                     .addReg(IA64::P0)
                     .setMIFlags(MIFlags);
    NewMI.cloneMemRefs(MI);
    restoreEmergencyTmp();
    MI.eraseFromParent();
    return true;
  }

  case IA64::PSEUDO_LDPR_FI: {
    Register PrReg = MI.getOperand(0).getReg();
    assert(PrReg != IA64::P0 && "Cannot reload constant predicate p0");
    Register TmpGR = MRI.createVirtualRegister(&IA64::GRRegClass);
    auto [AddrReg, KillAddr] = emitMemAddr(TmpGR, TmpGR);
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
