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
// insertion, supporting both Legacy and NPM pipelines).
//
//===----------------------------------------------------------------------===//

#include "IA64FrameLowering.h"
#include "IA64.h"
#include "IA64InstrInfo.h"
#include "IA64MachineFunctionInfo.h"
#include "IA64RegisterInfo.h"
#include "IA64Subtarget.h"
#include "MCTargetDesc/IA64BaseInfo.h"
#include "llvm/ADT/DenseMap.h"
#include "llvm/ADT/SmallPtrSet.h"
#include "llvm/ADT/SmallVector.h"
#include "llvm/CodeGen/Analysis.h"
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
#include "llvm/IR/EHPersonalities.h"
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
         Opc != IA64::PSEUDO_TAIL_CALL && Opc != IA64::PSEUDO_TAIL_CALL_IND;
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

static bool functionHasChkStk(const MachineFunction &MF) {
  for (const MachineBasicBlock &MBB : MF)
    for (const MachineInstr &MI : MBB) {
      unsigned Opc = MI.getOpcode();
      if (Opc == IA64::PSEUDO_CHKSTK || Opc == IA64::PSEUDO_CHKSTK_REG)
        return true;
    }
  return false;
}

static bool hasGRCalleeSavedSpill(const MachineFrameInfo &MFI) {
  return llvm::any_of(MFI.getCalleeSavedInfo(), [](const CalleeSavedInfo &CS) {
    return !CS.isSpilledToReg() && IA64::GRRegClass.contains(CS.getReg());
  });
}

static bool hasPRCalleeSaved(const MachineFrameInfo &MFI) {
  return llvm::any_of(MFI.getCalleeSavedInfo(), [](const CalleeSavedInfo &CS) {
    return IA64::PRRegClass.contains(CS.getReg());
  });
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

bool IA64FrameLowering::hasReservedCallFrame(
    const MachineFunction &MF, const MachineBasicBlock &MBB) const {
  return hasReservedCallFrame(MF) ||
         (STI.isTargetWindows() && isInWinEHFunclet(MF, MBB));
}

std::optional<TargetFrameLowering::WinGSHandlerInfo>
IA64FrameLowering::getWinGSHandlerInfo(const MachineFunction &MF) const {
  const MachineFrameInfo &MFI = MF.getFrameInfo();
  int64_t Off = MFI.getObjectOffset(MFI.getStackProtectorIndex());
  if (!isInt<32>(Off) || (Off & 7) != 0)
    return std::nullopt;
  WinGSHandlerInfo Info;
  Info.CookieOffset = static_cast<int32_t>(Off);
  return Info;
}

StackOffset
IA64FrameLowering::getFrameIndexReference(const MachineFunction &MF, int FI,
                                          Register &FrameReg) const {
  const MachineFrameInfo &MFI = MF.getFrameInfo();
  FrameReg = STI.getRegisterInfo()->getFrameRegister(MF);
  return StackOffset::getFixed(MFI.getObjectOffset(FI) +
                               static_cast<int64_t>(MFI.getStackSize()));
}

MachineBasicBlock::iterator IA64FrameLowering::eliminateCallFramePseudoInstr(
    MachineFunction &MF, MachineBasicBlock &MBB,
    MachineBasicBlock::iterator MI) const {
  IA64MachineFunctionInfo *IA64MFI = MF.getInfo<IA64MachineFunctionInfo>();
  // Outlined WinEH funclets always use a fixed stack frame (P7: mem_stack_f)
  // with their call area statically reserved in StackSize, even when the
  // parent function uses dynamic _alloca; never emit unrecorded dynamic
  // `adds r12` adjustments inside a funclet body.
  if (!hasReservedCallFrame(MF)) {
    if (MF.hasEHFunclets() && !IA64MFI->getHasComputedFuncletMBBs()) {
      DenseMap<const MachineBasicBlock *, int> ScopeMap =
          getEHScopeMembership(MF);
      const int ParentNum = MF.front().getNumber();
      for (const MachineBasicBlock &B : MF) {
        auto It = ScopeMap.find(&B);
        if (It != ScopeMap.end() && It->second != ParentNum)
          IA64MFI->addFuncletMBB(&B);
      }
      IA64MFI->setHasComputedFuncletMBBs(true);
    }
    if (IA64MFI->isFuncletMBB(&MBB)) {
      if (MI->getOpcode() == IA64::ADJCALLSTACKDOWN &&
          MI->getNumOperands() >= 1 && MI->getOperand(0).isImm()) {
        uint64_t Amt =
            alignTo(static_cast<uint64_t>(MI->getOperand(0).getImm()),
                    getStackAlign());
        IA64MFI->setFuncletReservedCallFrameSize(std::max(
            IA64MFI->getFuncletReservedCallFrameSize(),
            std::max<uint64_t>(Amt, 16)));
      }
      return MBB.erase(MI);
    }
    int64_t Amount = MI->getOperand(0).getImm();
    if (Amount != 0) {
      Amount = static_cast<int64_t>(alignTo(Amount, getStackAlign()));
      const TargetInstrInfo &TII = *STI.getInstrInfo();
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

  // Ensure every spill/reload touching a NaT-tainted speculative spill slot
  // uses st8.spill / ld8.fill consistently before prologue/epilogue emission.
  // Pass 1 discovers any FI referenced by an existing PSEUDO_ST8_SPILL_FI /
  // PSEUDO_LD8_FILL_FI (recovering slots merged by StackSlotColoring); Pass 2
  // upgrades all matching PSEUDO_ST8_FI / PSEUDO_LD8_FI accesses on those FIs.
  IA64MachineFunctionInfo *IA64MFI = MF.getInfo<IA64MachineFunctionInfo>();
  // Belt-and-suspenders check: ensure callee-saved ar.lc is preserved whenever
  // any instruction in the function writes or decrements ar.lc.
  if (!IA64MFI->getNeedsLcSave()) {
    for (const MachineBasicBlock &MBB : MF) {
      for (const MachineInstr &MI : MBB) {
        unsigned Opc = MI.getOpcode();
        if (Opc == IA64::PSEUDO_SET_LC || Opc == IA64::PSEUDO_SET_LC_IMM ||
            IA64::isCountedBranch(MI.getDesc().TSFlags)) {
          IA64MFI->setNeedsLcSave(true);
          break;
        }
      }
      if (IA64MFI->getNeedsLcSave())
        break;
    }
  }
  if (IA64MFI->getHasControlSpecGRLoads() ||
      !IA64MFI->getSpeculativeSpillFIs().empty()) {
    for (const MachineBasicBlock &MBB : MF) {
      for (const MachineInstr &MI : MBB) {
        unsigned Opc = MI.getOpcode();
        if ((Opc == IA64::PSEUDO_ST8_SPILL_FI ||
             Opc == IA64::PSEUDO_LD8_FILL_FI) &&
            MI.getNumOperands() >= 2 && MI.getOperand(1).isFI())
          IA64MFI->markSpeculativeSpillFI(MI.getOperand(1).getIndex());
      }
    }
  }
  if (!IA64MFI->getSpeculativeSpillFIs().empty()) {
    const TargetInstrInfo &TII = *STI.getInstrInfo();
    bool FoundAny = false;
    for (MachineBasicBlock &MBB : MF) {
      for (MachineInstr &MI : MBB) {
        unsigned Opc = MI.getOpcode();
        if (Opc != IA64::PSEUDO_ST8_FI && Opc != IA64::PSEUDO_LD8_FI &&
            Opc != IA64::PSEUDO_ST8_SPILL_FI &&
            Opc != IA64::PSEUDO_LD8_FILL_FI)
          continue;
        if (MI.getNumOperands() >= 2 && MI.getOperand(1).isFI() &&
            IA64MFI->isSpeculativeSpillFI(MI.getOperand(1).getIndex())) {
          FoundAny = true;
          if (Opc == IA64::PSEUDO_ST8_FI)
            MI.setDesc(TII.get(IA64::PSEUDO_ST8_SPILL_FI));
          else if (Opc == IA64::PSEUDO_LD8_FI)
            MI.setDesc(TII.get(IA64::PSEUDO_LD8_FILL_FI));
        }
      }
    }
    if (FoundAny) {
      IA64MFI->setNeedsUnatSave(true);
      IA64MFI->setHasBodyUnatSpill(true);
    }
  }
}

static std::pair<unsigned, unsigned> getWinCSRSpillOrder(MCRegister Reg) {
  if (Reg >= IA64::F16 && Reg <= IA64::F31)
    return {0U, static_cast<unsigned>(IA64::F31 - Reg)};
  if (Reg >= IA64::F2 && Reg <= IA64::F5)
    return {0U, 16U + static_cast<unsigned>(IA64::F5 - Reg)};
  if (Reg >= IA64::B1 && Reg <= IA64::B5)
    return {1U, static_cast<unsigned>(IA64::B5 - Reg)};
  if (Reg >= IA64::R4 && Reg <= IA64::R7)
    return {2U, static_cast<unsigned>(IA64::R7 - Reg)};
  return {3U, Reg.id()};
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
  // Windows IA-64 SCRA unwind descriptors (P7:spill_base + P1/P5/P6) restore
  // contiguous stack CSR slots in descending order: FRs (f31..f16, f5..f2),
  // then BRs (b5..b1), then GRs (r7..r4). Sort CSI into that exact order so
  // PEI lays out all stack CSR spill slots contiguously with zero gaps.
  if (STI.isTargetWindows()) {
    std::stable_sort(CSI.begin(), CSI.end(),
                     [](const CalleeSavedInfo &A, const CalleeSavedInfo &B) {
                       return getWinCSRSpillOrder(A.getReg()) <
                              getWinCSRSpillOrder(B.getReg());
                     });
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

  // If the function body also executes st8.spill (variadic argument homing or
  // NaT-safe speculative GR spills), snapshot post-prologue ar.unat (@priunat)
  // so body st8.spill cannot clobber the NaT bits belonging to GR CSRs.
  if (HasGRSpill &&
      ((!MBB.isEHFuncletEntry() && IA64MFI->getHasVarArgsSpill()) ||
       IA64MFI->getHasBodyUnatSpill())) {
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
  // right before executing epilogue ld8.fill instructions so body st8.spill
  // updates (varargs homing or speculative GR spills) cannot corrupt GR CSR
  // NaT bits.
  if (HasGRFill && IA64MFI->getNeedsPriUnatSave() &&
      (!IsFuncletReturn || IA64MFI->getHasBodyUnatSpill())) {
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

static bool isWindowsMSVCCXXEH(const MachineFunction &MF,
                               const IA64Subtarget &STI) {
  if (!STI.isTargetWindows())
    return false;
  const Function &F = MF.getFunction();
  if (!F.hasPersonalityFn())
    return false;
  return classifyEHPersonality(F.getPersonalityFn()->stripPointerCasts()) ==
         EHPersonality::MSVC_CXX;
}

static void emitSPBasedAddr(MachineBasicBlock &MBB,
                            MachineBasicBlock::iterator MBBI,
                            const DebugLoc &DL, const TargetInstrInfo &TII,
                            MCRegister DstReg, int64_t SPOffset) {
  if (isInt<14>(SPOffset)) {
    BuildMI(MBB, MBBI, DL, TII.get(IA64::ADDS), DstReg)
        .addImm(SPOffset)
        .addReg(IA64::R12)
        .addReg(IA64::P0);
    return;
  }
  if (isInt<22>(SPOffset)) {
    BuildMI(MBB, MBBI, DL, TII.get(IA64::ADDL), DstReg)
        .addImm(SPOffset)
        .addReg(IA64::R0)
        .addReg(IA64::P0);
  } else {
    BuildMI(MBB, MBBI, DL, TII.get(IA64::MOVL), DstReg)
        .addImm(SPOffset)
        .addReg(IA64::P0);
  }
  BuildMI(MBB, MBBI, DL, TII.get(IA64::ADD), DstReg)
      .addReg(IA64::R12)
      .addReg(DstReg, RegState::Kill)
      .addReg(IA64::P0);
}

void IA64FrameLowering::processFunctionBeforeFrameFinalized(
    MachineFunction &MF, RegScavenger *RS) const {
  MachineFrameInfo &MFI = MF.getFrameInfo();
  IA64MachineFunctionInfo *IA64MFI = MF.getInfo<IA64MachineFunctionInfo>();

  bool HasCalls = functionHasRealCalls(MF);
  IA64MFI->setHasCalls(HasCalls);

  // Every IA-64 caller (and EH funclet) must allocate at least the mandatory
  // 16-byte scratch area [sp+0 .. sp+15] before invoking any callee.
  if ((HasCalls || MF.hasEHFunclets()) && hasReservedCallFrame(MF) &&
      MFI.getMaxCallFrameSize() < 16)
    MFI.setMaxCallFrameSize(16);

  // When a function has BOTH dynamic allocas (!hasReservedCallFrame) AND
  // outlined WinEH funclets, the parent uses a variable frame (.vframe) and
  // adjusts sp dynamically around calls, whereas each outlined funclet uses a
  // fixed stack frame (P7: mem_stack_f). Record all funclet blocks and reserve
  // the maximum funclet outgoing call frame size statically inside StackSize
  // so funclets never emit unrecorded dynamic `adds r12` around calls.
  if (MF.hasEHFunclets() && !hasReservedCallFrame(MF)) {
    if (!IA64MFI->getHasComputedFuncletMBBs()) {
      DenseMap<const MachineBasicBlock *, int> ScopeMap =
          getEHScopeMembership(MF);
      const int ParentNum = MF.front().getNumber();
      for (const MachineBasicBlock &MBB : MF) {
        auto It = ScopeMap.find(&MBB);
        if (It != ScopeMap.end() && It->second != ParentNum)
          IA64MFI->addFuncletMBB(&MBB);
      }
      IA64MFI->setHasComputedFuncletMBBs(true);
    }
    uint64_t MaxFuncletCallSize = IA64MFI->getFuncletReservedCallFrameSize();
    for (const MachineBasicBlock &MBB : MF) {
      if (!IA64MFI->isFuncletMBB(&MBB))
        continue;
      for (const MachineInstr &MI : MBB) {
        if (MI.getOpcode() == IA64::ADJCALLSTACKDOWN &&
            MI.getNumOperands() >= 1 && MI.getOperand(0).isImm()) {
          uint64_t Amt = alignTo(static_cast<uint64_t>(MI.getOperand(0).getImm()),
                                 getStackAlign());
          MaxFuncletCallSize = std::max(MaxFuncletCallSize, Amt);
        } else if (isRealCallInstr(MI)) {
          MaxFuncletCallSize = std::max<uint64_t>(MaxFuncletCallSize, 16);
        }
      }
    }
    IA64MFI->setFuncletReservedCallFrameSize(MaxFuncletCallSize);
  }

  // On Windows IA-64, all outlined WinEH funclets (SEH __finally and C++
  // catch/dtor funclets) receive the parent's FRAME_POINTERS ({MemoryStackFp,
  // BackingStoreFp}) in {r32, r33} and save them at [entry_sp - 8] and
  // [entry_sp - 16] for nested C++ EH discovery and SEH __jump_unwind.
  // Reserve [entry_sp - 16, entry_sp) so these saves never collide with CSR
  // spills or local stack objects.
  if (STI.isTargetWindows() && MF.hasEHFunclets())
    MFI.CreateFixedObject(16, -16, /*IsImmutable=*/false);

  // Windows IA-64 __CxxFrameHandler3 additionally requires an 8-byte,
  // 8-byte-aligned UnwindHelp slot in the parent frame (stored in
  // WinEHFuncInfo::UnwindHelpFrameIdx and initialized to -2 at entry).
  if (isWindowsMSVCCXXEH(MF, STI)) {
    if (WinEHFuncInfo *EHInfo = MF.getWinEHFuncInfo()) {
      if (EHInfo->UnwindHelpFrameIdx == std::numeric_limits<int>::max()) {
        int UnwindHelpFI =
            MFI.CreateStackObject(8, Align(8), /*IsSpillSlot=*/false);
        EHInfo->UnwindHelpFrameIdx = UnwindHelpFI;
      }
    }
  }

  // Windows IA-64 RtlVirtualUnwind aligns spill_base down to a 16-byte
  // boundary even when no floating-point CSRs are spilled. If negative fixed
  // objects (such as variadic argument homing) end at an 8-mod-16 offset and
  // the function spills stack CSRs, pad the fixed area to 16 bytes so CSR
  // spills always begin on a 16-byte-aligned psp offset.
  if (STI.isTargetWindows()) {
    bool HasStackCSR = llvm::any_of(
        MFI.getCalleeSavedInfo(),
        [](const CalleeSavedInfo &CS) { return !CS.isSpilledToReg(); });
    if (HasStackCSR) {
      int64_t MaxNegFixedOff = 0;
      for (int FI = MFI.getObjectIndexBegin(); FI < 0; ++FI) {
        if (MFI.getStackID(FI) != TargetStackID::Default)
          continue;
        int64_t Off = MFI.getObjectOffset(FI);
        if (Off < 0 && -Off > MaxNegFixedOff)
          MaxNegFixedOff = -Off;
      }
      if ((MaxNegFixedOff & 15) != 0) {
        int64_t AlignedOff = static_cast<int64_t>(
            alignTo(static_cast<uint64_t>(MaxNegFixedOff), 16));
        MFI.CreateFixedObject(8, -AlignedOff, /*IsImmutable=*/false);
      }
    }
  }

  // Reserve an emergency spill slot for RegScavenger only when PEI may
  // eliminate frame indices or dynamic call-frame pseudos (creating virtual
  // registers that require post-RA scavenging). Pure leaf functions with no
  // local stack objects, no CSR spills, no dynamic allocas, no calls, no EH
  // funclets, and only read-only incoming fixed stack arg FIs whose sp offset
  // fits in signed 14-bit `adds` keep StackSize == 0 (eliding the unused
  // 16-byte stack frame and matching the IA-64 ABI where callers already
  // supply the 16-byte scratch area above sp).
  if (RS) {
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
    bool NeedsScavSlot = HasNonFixedObjects || HasNegFixedObject ||
                         MFI.getStackSize() > 0 || MFI.hasVarSizedObjects() ||
                         MFI.adjustsStack() || MFI.getMaxCallFrameSize() > 0 ||
                         HasStackCSR || hasFP(MF) || HasCalls ||
                         MF.hasEHFunclets();
    if (!NeedsScavSlot) {
      for (const MachineBasicBlock &MBB : MF) {
        for (const MachineInstr &MI : MBB) {
          if (MI.isDebugValue() || MI.getOpcode() == TargetOpcode::LOCAL_ESCAPE)
            continue;
          for (unsigned OpIdx = 0, NumOps = MI.getNumOperands();
               OpIdx < NumOps; ++OpIdx) {
            const MachineOperand &MO = MI.getOperand(OpIdx);
            if (!MO.isFI())
              continue;
            int FI = MO.getIndex();
            if (MI.getOpcode() == IA64::PSEUDO_FI_ADDR &&
                MFI.isFixedObjectIndex(FI) &&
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
            NeedsScavSlot = true;
            break;
          }
          if (NeedsScavSlot)
            break;
        }
        if (NeedsScavSlot)
          break;
      }
    }
    bool NeedsTwoScavSlots =
        STI.isTargetWindows() && !hasReservedCallFrame(MF);
    for (const MachineBasicBlock &MBB : MF) {
      for (const MachineInstr &MI : MBB) {
        unsigned Opc = MI.getOpcode();
        if (Opc == IA64::PSEUDO_STBR_FI || Opc == IA64::PSEUDO_STPR_FI ||
            Opc == IA64::PSEUDO_COPY_BR) {
          NeedsTwoScavSlots = true;
          NeedsScavSlot = true;
          break;
        }
      }
      if (NeedsTwoScavSlots)
        break;
    }
    if (NeedsScavSlot) {
      int ScavFI0 = MFI.CreateSpillStackObject(8, Align(8));
      RS->addScavengingFrameIndex(ScavFI0);
      if (IA64MFI->getHasControlSpecGRLoads() || IA64MFI->getHasBodyUnatSpill())
        IA64MFI->markSpeculativeSpillFI(ScavFI0);
      // BR/PR spill pseudos (PSEUDO_STBR_FI / PSEUDO_STPR_FI) and Windows
      // dynamic call-frame probing can require two simultaneously live
      // scavenged GRs when TotalOff != 0 (TmpGR + AddrReg).
      if (NeedsTwoScavSlots) {
        int ScavFI1 = MFI.CreateSpillStackObject(8, Align(8));
        RS->addScavengingFrameIndex(ScavFI1);
        if (IA64MFI->getHasControlSpecGRLoads() ||
            IA64MFI->getHasBodyUnatSpill())
          IA64MFI->markSpeculativeSpillFI(ScavFI1);
      }
    }
  }
}

void IA64FrameLowering::orderFrameObjects(
    const MachineFunction &MF,
    SmallVectorImpl<int> &ObjectsToAllocate) const {
  const auto *IA64MFI = MF.getInfo<IA64MachineFunctionInfo>();
  if (IA64MFI->getSpeculativeSpillFIs().empty())
    return;
  // Group all body st8.spill / ld8.fill slots (speculative GR spills +
  // emergency RegScavenger slots) contiguously at the front of the local frame
  // so up to 64 simultaneous 8-byte slots lie inside one 512-byte window and
  // map to distinct `ar.unat[(addr >> 3) & 63]` bits even in >512B frames.
  std::stable_partition(
      ObjectsToAllocate.begin(), ObjectsToAllocate.end(),
      [IA64MFI](int FI) { return IA64MFI->isSpeculativeSpillFI(FI); });
}

void IA64FrameLowering::emitPrologue(MachineFunction &MF,
                                     MachineBasicBlock &MBB) const {
  MachineFrameInfo &MFI = MF.getFrameInfo();
  IA64MachineFunctionInfo *IA64MFI = MF.getInfo<IA64MachineFunctionInfo>();
  const TargetInstrInfo &TII = *STI.getInstrInfo();

  MachineBasicBlock::iterator MBBI = MBB.begin();
  DebugLoc DL = (MBBI != MBB.end()) ? MBBI->getDebugLoc() : DebugLoc();

  const bool IsFunclet = MBB.isEHFuncletEntry();
  bool HasCalls = functionHasRealCalls(MF);
  IA64MFI->setHasCalls(HasCalls);
  bool HasFP = hasFP(MF);
  bool HasFunclets = MF.hasEHFunclets();

  if (!IsFunclet && HasFunclets && MF.getWinEHFuncInfo())
    MF.getWinEHFuncInfo()->SEHSetFrameOffset = 0;

  uint64_t BaseStackSize = MFI.getStackSize();
  if (!IA64MFI->getHasAddedFuncletCallFrame() &&
      IA64MFI->getFuncletReservedCallFrameSize() > 0) {
    BaseStackSize += IA64MFI->getFuncletReservedCallFrameSize();
    IA64MFI->setHasAddedFuncletCallFrame(true);
  }
  uint64_t StackSize = alignTo(BaseStackSize, getStackAlign());
  MFI.setStackSize(StackSize);
  IA64MFI->setFixedFrameSize(StackSize);

  const bool NeedsStaticChkStk =
      needsStaticWinChkStk(MF, STI, IA64MFI, StackSize);
  const bool HasAnyChkStk = NeedsStaticChkStk || functionHasChkStk(MF);
  const bool HasRotSWP = !IsFunclet && IA64MFI->getHasRotatingSWP();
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
    BuildMI(MBB, MBBI, DL, TII.get(IA64::PSEUDO_PFS_SAVE))
        .setMIFlag(MachineInstr::FrameSetup);
    BuildMI(MBB, MBBI, DL, TII.get(IA64::PSEUDO_RP_SAVE))
        .setMIFlag(MachineInstr::FrameSetup);
    if (!ConstantGP && NeedsStaticChkStk)
      BuildMI(MBB, MBBI, DL, TII.get(IA64::PSEUDO_GP_SAVE))
          .setMIFlag(MachineInstr::FrameSetup);
  } else if (HasAnyChkStk || HasRotSWP) {
    // `brl.call b7 = .__chkstk` overwrites ar.pfs (AR64), and br.ctop /
    // br.wtop modify ar.ec (which lives in ar.pfs.ec), so leaf functions
    // probing the stack or running rotating SWP must save and restore ar.pfs.
    BuildMI(MBB, MBBI, DL, TII.get(IA64::PSEUDO_PFS_SAVE))
        .setMIFlag(MachineInstr::FrameSetup);
  }

  // Hardware rotating-register SWP modifies callee-saved rotating predicates
  // (p16..p63).
  if (HasRotSWP && !hasPRCalleeSaved(MFI)) {
    IA64MFI->setNeedsPrSave(true);
    BuildMI(MBB, MBBI, DL, TII.get(IA64::PSEUDO_PR_SAVE))
        .setMIFlag(MachineInstr::FrameSetup);
  }

  // Save callee-saved loop count register ar.lc whenever this function (or
  // funclet) modifies ar.lc via br.cloop or br.ctop.
  if (IA64MFI->getNeedsLcSave()) {
    if (!MBB.isLiveIn(IA64::AR65))
      MBB.addLiveIn(IA64::AR65);
    BuildMI(MBB, MBBI, DL, TII.get(IA64::PSEUDO_LC_SAVE))
        .setMIFlag(MachineInstr::FrameSetup);
  }

  // Capture entry sp (psp) in a stacked local before subtracting StackSize
  // when dynamic stack allocations require a variable-size frame (.vframe).
  if (UseVFrame) {
    BuildMI(MBB, MBBI, DL, TII.get(IA64::PSEUDO_SP_SAVE))
        .setMIFlag(MachineInstr::FrameSetup);
  }

  // Save caller's ar.unat when body instructions (NaT-safe varargs homing or
  // speculative GR spills) modify ar.unat without any GR callee-saved spills.
  if (((!IsFunclet && IA64MFI->getNeedsUnatSave()) ||
       IA64MFI->getHasBodyUnatSpill()) &&
      !hasGRCalleeSavedSpill(MFI)) {
    BuildMI(MBB, MBBI, DL, TII.get(IA64::PSEUDO_UNAT_SAVE))
        .setMIFlag(MachineInstr::FrameSetup);
  }

  if (StackSize > 0) {
    // Windows IA-64 requires probing stacks larger than one 8 KB page via
    // `.__chkstk` (size in r26, link register b7, sp unchanged).
    if (NeedsStaticChkStk) {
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
  // Keep this outside FrameSetup so `.body` opens before r7 is modified,
  // ensuring NT RtlVirtualUnwind restores spilled r7 accurately without P4.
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
            .addReg(IA64::P0);
      } else {
        if (isInt<22>(NegStack)) {
          BuildMI(MBB, AfterSpills, DL, TII.get(IA64::ADDL), IA64::R26)
              .addImm(NegStack)
              .addReg(IA64::R0)
              .addReg(IA64::P0);
        } else {
          BuildMI(MBB, AfterSpills, DL, TII.get(IA64::MOVL), IA64::R26)
              .addImm(NegStack)
              .addReg(IA64::P0);
        }
        BuildMI(MBB, AfterSpills, DL, TII.get(IA64::ADD), IA64::R7)
            .addReg(IA64::R32)
            .addReg(IA64::R26, RegState::Kill)
            .addReg(IA64::P0);
      }
    } else {
      BuildMI(MBB, AfterSpills, DL, TII.get(IA64::ADDS), IA64::R7)
          .addImm(0)
          .addReg(IA64::R12)
          .addReg(IA64::P0);
    }
  }

  // Emit caller GP save (`mov rSaveGp = r1`) immediately after the SCRA
  // FrameSetup unwind instructions (without FrameSetup). GP is caller-saved
  // and has no SCRA unwind descriptor; keeping FrameSetup strictly to SCRA
  // unwind ops allows standard 3-op prologues (alloc + adds sp + mov rp) to
  // pack into a single zero-NOP bundle that co-issues with Body Bundle 0 via
  // PrologueCarryOver.
  MachineBasicBlock::iterator AfterSetup = MBBI;
  while (AfterSetup != MBB.end() &&
         AfterSetup->getFlag(MachineInstr::FrameSetup))
    ++AfterSetup;
  if (NeedRSEState && !ConstantGP && !NeedsStaticChkStk) {
    BuildMI(MBB, AfterSetup, DebugLoc(), TII.get(IA64::PSEUDO_GP_SAVE));
  }

  // Windows IA-64 WinEH prologue stores (emitted after SCRA FrameSetup so
  // prologue unwind descriptors remain exact):
  // - In every outlined funclet (SEH __finally and C++ catch/dtor), save the
  //   parent's FRAME_POINTERS at [entry_sp - 8] = r32 (MemoryStackFp) and
  //   [entry_sp - 16] = r33 (BackingStoreFp) for nested C++ EH discovery and
  //   SEH __jump_unwind.
  // - In a C++ EH parent function, initialize the 8-byte UnwindHelp slot to -2
  //   (0xfffffffffffffffe = {UnwindState=-2, UnwindTryBlock=-1}).
  if (STI.isTargetWindows() && IsFunclet) {
    assert(StackSize >= 16 &&
           "Windows IA-64 WinEH funclet requires >= 16-byte frame");
    emitSPBasedAddr(MBB, AfterSetup, DL, TII, IA64::R26,
                    static_cast<int64_t>(StackSize) - 8);
    emitSPBasedAddr(MBB, AfterSetup, DL, TII, IA64::R27,
                    static_cast<int64_t>(StackSize) - 16);
    BuildMI(MBB, AfterSetup, DL, TII.get(IA64::ST8))
        .addReg(IA64::R26, RegState::Kill)
        .addReg(IA64::R32)
        .addReg(IA64::P0);
    BuildMI(MBB, AfterSetup, DL, TII.get(IA64::ST8))
        .addReg(IA64::R27, RegState::Kill)
        .addReg(IA64::R33)
        .addReg(IA64::P0);
  } else if (isWindowsMSVCCXXEH(MF, STI)) {
    if (const WinEHFuncInfo *EHInfo = MF.getWinEHFuncInfo()) {
      if (EHInfo->UnwindHelpFrameIdx != std::numeric_limits<int>::max()) {
        int64_t UnwindHelpSPOff =
            MFI.getObjectOffset(EHInfo->UnwindHelpFrameIdx) +
            static_cast<int64_t>(StackSize);
        emitSPBasedAddr(MBB, AfterSetup, DL, TII, IA64::R26, UnwindHelpSPOff);
        BuildMI(MBB, AfterSetup, DL, TII.get(IA64::ADDS), IA64::R27)
            .addImm(-2)
            .addReg(IA64::R0)
            .addReg(IA64::P0);
        BuildMI(MBB, AfterSetup, DL, TII.get(IA64::ST8))
            .addReg(IA64::R26, RegState::Kill)
            .addReg(IA64::R27, RegState::Kill)
            .addReg(IA64::P0);
      }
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
  bool HasCalls = functionHasRealCalls(MF);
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
  if (((!IsFuncletReturn && IA64MFI->getNeedsUnatSave()) ||
       IA64MFI->getHasBodyUnatSpill()) &&
      !hasGRCalleeSavedSpill(MFI)) {
    BuildMI(MBB, TermIt, DL, TII.get(IA64::PSEUDO_UNAT_RESTORE))
        .setMIFlag(MachineInstr::FrameDestroy);
  }

  // Restore caller's ar.lc whenever saved for br.cloop or br.ctop loops.
  if (IA64MFI->getNeedsLcSave()) {
    BuildMI(MBB, TermIt, DL, TII.get(IA64::PSEUDO_LC_RESTORE))
        .setMIFlag(MachineInstr::FrameDestroy);
  }

  // Restore caller's pr for functions with hardware rotating SWP.
  const bool HasRotSWP = !IsFuncletReturn && IA64MFI->getHasRotatingSWP();
  if (HasRotSWP && !hasPRCalleeSaved(MFI)) {
    BuildMI(MBB, TermIt, DL, TII.get(IA64::PSEUDO_PR_RESTORE))
        .setMIFlag(MachineInstr::FrameDestroy);
  }

  // Restore return pointer b0 and ar.pfs before br.ret / CATCHRET / CLEANUPRET.
  const bool HasAnyChkStk =
      needsStaticWinChkStk(MF, STI, IA64MFI, StackSize) ||
      functionHasChkStk(MF);
  if (HasCalls || MF.hasEHFunclets() || IsFuncletReturn) {
    BuildMI(MBB, TermIt, DL, TII.get(IA64::PSEUDO_RP_RESTORE))
        .setMIFlag(MachineInstr::FrameDestroy);
    BuildMI(MBB, TermIt, DL, TII.get(IA64::PSEUDO_PFS_RESTORE))
        .setMIFlag(MachineInstr::FrameDestroy);
  } else if (HasAnyChkStk || HasRotSWP) {
    BuildMI(MBB, TermIt, DL, TII.get(IA64::PSEUDO_PFS_RESTORE))
        .setMIFlag(MachineInstr::FrameDestroy);
  }
}

//===----------------------------------------------------------------------===//
// IA64RSEFrameFinalizer Pass (Post-PEI Stacked Register Compaction & `alloc`)
//===----------------------------------------------------------------------===//

/// Compact stacked registers, assign minimal save slots, rewrite OUT0..OUT7,
/// expand RSE save/restore pseudos, and emit entry `alloc` for a single
/// independent IA-64 procedure scope (either the parent function or one
/// outlined Windows EH funclet).
static void compactRSEScope(MachineFunction &MF, MachineBasicBlock &ScopeEntry,
                            ArrayRef<MachineBasicBlock *> ScopeMBBs,
                            bool IsFunclet, bool HasFunclets,
                            bool HasResumeBlocks,
                            DenseMap<const Function *, bool> &GpClobberCache,
                            IA64ScopeRSEInfo &OutInfo) {
  IA64MachineFunctionInfo *IA64MFI = MF.getInfo<IA64MachineFunctionInfo>();
  const IA64Subtarget &STI = MF.getSubtarget<IA64Subtarget>();
  const TargetInstrInfo &TII = *STI.getInstrInfo();
  const TargetRegisterInfo *TRI = STI.getRegisterInfo();
  const bool ConstantGP = STI.hasConstantGP() || STI.hasAutoPIC();

  // Step 1: Discover exact incoming parameter count pinned at R32..R{32+N-1}.
  unsigned NumIns = 0;
  if (IsFunclet) {
    // Windows IA-64 funclets receive EstablisherFrame.MemoryStackFp in r32,
    // BackingStoreFp in r33, and AbnormalTermination in r34 (for SEH finally).
    NumIns = 3;
  } else if (MF.getFunction().isVarArg() || IA64MFI->getHasVarArgsSpill()) {
    NumIns = 8;
  }
  for (const auto &LI : ScopeEntry.liveins()) {
    if (LI.PhysReg >= IA64::R32 && LI.PhysReg <= IA64::R39) {
      unsigned Slot = (LI.PhysReg - IA64::R32) + 1;
      NumIns = std::max(NumIns, Slot);
    }
  }
  for (const MachineBasicBlock *MBB : ScopeMBBs) {
    for (const MachineInstr &MI : *MBB) {
      unsigned Opc = MI.getOpcode();
      if (Opc != IA64::PSEUDO_TAIL_CALL && Opc != IA64::PSEUDO_TAIL_CALL_IND)
        continue;
      for (const MachineOperand &MO : MI.operands()) {
        if (MO.isReg() && MO.getReg().isPhysical()) {
          MCRegister Reg = MO.getReg().asMCReg();
          if (Reg >= IA64::R32 && Reg <= IA64::R39) {
            unsigned Slot = (Reg - IA64::R32) + 1;
            NumIns = std::max(NumIns, Slot);
          }
        }
      }
    }
  }

  // Step 2: Scan scope blocks for exact extra stacked locals, exact NumOuts,
  // calls, GP-clobbering calls, and required saves.
  const bool HasRotSWP = !IsFunclet && IA64MFI->getHasRotatingSWP();
  const unsigned RotGRs = HasRotSWP ? IA64MFI->getRotatingGRs() : 0;
  const unsigned FirstStaticLocal = std::max(NumIns, RotGRs);
  unsigned NumOuts = 0;
  std::set<MCRegister> UsedExtraLocals;
  bool HasCalls = false;
  bool HasGpClobberingCall = false;
  bool HasChkStk = false;
  bool HasInlineAsm = false;
  bool NeedPfsSave = HasRotSWP;
  bool NeedRpSave = false;
  bool HasExplicitGpRestore = false;
  bool NeedSpSave = false;
  bool NeedUnatSave = false;
  bool NeedPriUnatSave = false;
  bool NeedPrSave = HasRotSWP;
  bool ScopeModifiesLc = HasRotSWP && IA64MFI->getNeedsLcSave();
  bool HasBodySt8Spill = false;
  bool HasPrologueSt8Spill = false;

  auto recordReg = [&](MCRegister Reg) {
    if (Reg >= IA64::R32 + FirstStaticLocal && Reg <= IA64::R112)
      UsedExtraLocals.insert(Reg);
    else if (Reg >= IA64::OUT0 && Reg <= IA64::OUT7)
      NumOuts = std::max(NumOuts, static_cast<unsigned>(Reg - IA64::OUT0) + 1);
  };

  for (const MachineBasicBlock *MBB : ScopeMBBs) {
    for (const auto &LI : MBB->liveins())
      recordReg(LI.PhysReg);
    for (const MachineInstr &MI : *MBB) {
      if (MI.isInlineAsm())
        HasInlineAsm = true;
      if (isRealCallInstr(MI)) {
        HasCalls = true;
        if (IA64InstrInfo::callClobbersGP(MI, STI, &GpClobberCache))
          HasGpClobberingCall = true;
      }
      unsigned Opc = MI.getOpcode();
      switch (Opc) {
      case IA64::PSEUDO_CHKSTK:
      case IA64::PSEUDO_CHKSTK_REG:
        HasChkStk = true;
        break;
      case IA64::PSEUDO_PFS_SAVE:
      case IA64::PSEUDO_PFS_RESTORE:
        NeedPfsSave = true;
        break;
      case IA64::PSEUDO_RP_SAVE:
      case IA64::PSEUDO_RP_RESTORE:
        NeedRpSave = true;
        break;
      case IA64::PSEUDO_GP_SAVE:
        // Only allocate SaveGpReg if a GP-clobbering call or EH resume exists.
        break;
      case IA64::PSEUDO_GP_RESTORE:
        HasExplicitGpRestore = true;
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
      case IA64::ST8_SPILL:
        if (MI.getFlag(MachineInstr::FrameSetup))
          HasPrologueSt8Spill = true;
        else
          HasBodySt8Spill = true;
        break;
      case IA64::PSEUDO_PR_SAVE:
      case IA64::PSEUDO_PR_RESTORE:
        NeedPrSave = true;
        break;
      case IA64::PSEUDO_LC_SAVE:
      case IA64::PSEUDO_LC_RESTORE:
        // Only allocate SaveLcReg if this scope actually modifies ar.lc.
        break;
      case IA64::PSEUDO_SET_LC:
      case IA64::PSEUDO_SET_LC_IMM:
        ScopeModifiesLc = true;
        break;
      case IA64::PSEUDO_COPY_BR:
        // Ensure reserved emergency stacked local r112 is compacted into the
        // RSE frame so IA64ExpandPseudo::expandCopyBR always has a SCRA-safe
        // scratch GR without ever adjusting sp inside the function body.
        UsedExtraLocals.insert(IA64::R112);
        break;
      case IA64::PSEUDO_GETREG:
      case IA64::PSEUDO_SETREG: {
        unsigned ImmOp = (Opc == IA64::PSEUDO_GETREG) ? 1 : 0;
        uint64_t CVReg = static_cast<uint64_t>(MI.getOperand(ImmOp).getImm());
        if (CVReg >= 1056 && CVReg <= 1151) {
          unsigned MinSlots = static_cast<unsigned>(CVReg - 1056) + 1;
          if (MinSlots > 80)
            report_fatal_error(
                "IA-64 getreg/setreg stacked register r" +
                Twine(32 + MinSlots - 1) +
                " lies in reserved RSE emergency/save/output range "
                "(r112..r127)");
          for (unsigned K = NumIns; K < MinSlots; ++K)
            UsedExtraLocals.insert(IA64::R32 + K);
          NeedPfsSave = true;
        }
        break;
      }
      default:
        if (!ScopeModifiesLc &&
            (IA64::isCountedBranch(MI.getDesc().TSFlags) ||
             MI.definesRegister(IA64::AR65, TRI)))
          ScopeModifiesLc = true;
        break;
      }
      for (const MachineOperand &MO : MI.operands()) {
        if (MO.isReg() && MO.getReg().isPhysical())
          recordReg(MO.getReg().asMCReg());
      }
    }
  }

  // Safety net: if post-prologue PEI emergency scavenging emitted a late body
  // st8.spill in a speculative function without an existing ar.unat/@priunat
  // save/restore, synthesize them here before finalizing the RSE frame.
  const bool SynthesizeLateUnat = HasBodySt8Spill && !NeedUnatSave;
  const bool SynthesizeLatePriUnat =
      HasBodySt8Spill && HasPrologueSt8Spill && !NeedPriUnatSave;
  if (SynthesizeLateUnat)
    NeedUnatSave = true;
  if (SynthesizeLatePriUnat)
    NeedPriUnatSave = true;

  if (HasCalls || IsFunclet || (!IsFunclet && HasFunclets)) {
    NeedPfsSave = true;
    NeedRpSave = true;
  }
  if (HasChkStk)
    NeedPfsSave = true;

  // Any scope containing EH resumption targets (parent or nested outer funclet)
  // must preserve gp because RtlUnwindEx may leave r1 clobbered on resume.
  // Otherwise, elide SaveGpReg completely whenever every call in the scope is a
  // provably same-TU GP-preserving call.
  const bool NeedLcSave = ScopeModifiesLc;
  if (!NeedLcSave && ScopeEntry.isLiveIn(IA64::AR65))
    ScopeEntry.removeLiveIn(IA64::AR65);

  const bool NeedGpSave =
      !ConstantGP && (HasGpClobberingCall || HasExplicitGpRestore ||
                      HasInlineAsm || HasResumeBlocks);

  const bool ForceAlloc = !IsFunclet && IA64MFI->getForceAlloc();
  const bool NeedAlloc = HasCalls || IsFunclet || (!IsFunclet && HasFunclets) ||
                         ForceAlloc || HasRotSWP || !UsedExtraLocals.empty() ||
                         NumOuts > 0 || NeedPfsSave || NeedRpSave ||
                         NeedGpSave || NeedSpSave || NeedUnatSave ||
                         NeedPriUnatSave || NeedPrSave || NeedLcSave;

  // Step 3: Compact used stacked locals densely right after
  // max(NumIns, RotGRs) so all non-rotating locals and special save registers
  // live strictly at r(32 + sor) and above, immune to br.ctop/br.wtop rotation.
  MCRegister SavePfsReg;
  MCRegister SaveRpReg;
  MCRegister SaveGpReg;
  MCRegister SaveSpReg;
  MCRegister SaveUnatReg;
  MCRegister SavePriUnatReg;
  MCRegister SavePrReg;
  MCRegister SaveLcReg;
  DenseMap<MCRegister, MCRegister> Remap;
  unsigned Sol = NumIns;
  unsigned Sof = NumIns;

  if (NeedAlloc) {
    unsigned NextSlot = FirstStaticLocal;
    for (MCRegister OldReg : UsedExtraLocals) {
      MCRegister NewReg = IA64::R32 + NextSlot++;
      Remap[OldReg] = NewReg;
    }

    SavePfsReg = IA64::R32 + NextSlot++;
    if (NeedRpSave)
      SaveRpReg = IA64::R32 + NextSlot++;
    if (NeedGpSave)
      SaveGpReg = IA64::R32 + NextSlot++;
    if (NeedSpSave)
      SaveSpReg = IA64::R32 + NextSlot++;
    if (NeedUnatSave)
      SaveUnatReg = IA64::R32 + NextSlot++;
    if (NeedPriUnatSave)
      SavePriUnatReg = IA64::R32 + NextSlot++;
    if (NeedPrSave)
      SavePrReg = IA64::R32 + NextSlot++;
    if (NeedLcSave)
      SaveLcReg = IA64::R32 + NextSlot++;

    Sol = NextSlot;
    Sof = Sol + NumOuts;
    if (Sof > 96)
      report_fatal_error(
          "IA-64 RSE frame exceeds hardware maximum of 96 stacked "
          "registers (sof=" +
          Twine(Sof) + ")");

    // Map virtual call output registers OUT0..OUT{NumOuts-1} to r{32+sol+k}.
    for (unsigned K = 0; K < NumOuts; ++K)
      Remap[IA64::OUT0 + K] = IA64::R32 + Sol + K;
  }

  OutInfo.SavePfsReg = SavePfsReg;
  OutInfo.SaveRpReg = SaveRpReg;
  OutInfo.SaveGpReg = SaveGpReg;
  OutInfo.SaveSpReg = SaveSpReg;
  OutInfo.SaveUnatReg = SaveUnatReg;
  OutInfo.SavePriUnatReg = SavePriUnatReg;
  OutInfo.SavePrReg = SavePrReg;
  OutInfo.SaveLcReg = SaveLcReg;
  OutInfo.UsesAlloc = NeedAlloc;
  if (auto It = Remap.find(IA64::R112); It != Remap.end())
    OutInfo.ScratchBRReg = It->second;

  if (!IsFunclet) {
    IA64MFI->setNumIns(NumIns);
    IA64MFI->setNumLocals(NeedAlloc ? (Sol - NumIns) : 0);
    IA64MFI->setNumOuts(NeedAlloc ? NumOuts : 0);
    IA64MFI->setUsesAlloc(NeedAlloc);
    IA64MFI->setHasCalls(HasCalls);
    IA64MFI->setSavePfsReg(SavePfsReg);
    IA64MFI->setSaveRpReg(SaveRpReg);
    IA64MFI->setSaveGpReg(SaveGpReg);
    IA64MFI->setSaveSpReg(SaveSpReg);
    IA64MFI->setSaveUnatReg(SaveUnatReg);
    IA64MFI->setSavePriUnatReg(SavePriUnatReg);
    IA64MFI->setSavePrReg(SavePrReg);
    IA64MFI->setSaveLcReg(SaveLcReg);
    IA64MFI->setScratchBRReg(OutInfo.ScratchBRReg);
  } else {
    IA64MFI->setFuncletRSEInfo(&ScopeEntry, OutInfo);
  }

  // Step 5: Atomically rewrite all remapped physical register operands and MBB
  // live-in sets across this scope.
  if (!Remap.empty()) {
    for (MachineBasicBlock *MBB : ScopeMBBs) {
      SmallVector<MachineBasicBlock::RegisterMaskPair, 8> OrigLiveIns(
          MBB->liveins().begin(), MBB->liveins().end());
      SmallVector<MachineBasicBlock::RegisterMaskPair, 8> NewLiveIns;
      bool ChangedLI = false;
      for (const auto &LI : OrigLiveIns) {
        auto It = Remap.find(LI.PhysReg);
        if (It != Remap.end()) {
          NewLiveIns.push_back({It->second, LI.LaneMask});
          ChangedLI = true;
        } else {
          NewLiveIns.push_back(LI);
        }
      }
      if (ChangedLI) {
        for (const auto &LI : OrigLiveIns)
          if (Remap.count(LI.PhysReg))
            MBB->removeLiveIn(LI.PhysReg);
        for (const auto &LI : NewLiveIns)
          if (!MBB->isLiveIn(LI.PhysReg))
            MBB->addLiveIn(LI);
      }

      for (MachineInstr &MI : *MBB) {
        for (MachineOperand &MO : MI.operands()) {
          if (!MO.isReg() || !MO.getReg().isPhysical())
            continue;
          auto It = Remap.find(MO.getReg().asMCReg());
          if (It != Remap.end())
            MO.setReg(It->second);
        }
      }
    }
  }

  // Step 5: Expand RSE save/restore pseudos using the assigned save registers.
  for (MachineBasicBlock *MBB : ScopeMBBs) {
    for (auto I = MBB->begin(), E = MBB->end(); I != E;) {
      MachineInstr &MI = *I++;
      DebugLoc DL = MI.getDebugLoc();
      uint32_t MIFlags = MI.getFlags();

      switch (MI.getOpcode()) {
      case IA64::PSEUDO_PFS_SAVE:
        // The entry `alloc` saves ar.pfs.
        MI.eraseFromParent();
        break;
      case IA64::PSEUDO_PFS_RESTORE:
        BuildMI(*MBB, MI, DL, TII.get(IA64::MOV_TO_AR_I), IA64::AR64)
            .addReg(SavePfsReg)
            .addReg(IA64::P0)
            .setMIFlags(MIFlags);
        MI.eraseFromParent();
        break;
      case IA64::PSEUDO_RP_SAVE:
        BuildMI(*MBB, MI, DL, TII.get(IA64::MOV_FROM_BR), SaveRpReg)
            .addReg(IA64::B0)
            .addReg(IA64::P0)
            .setMIFlags(MIFlags);
        MI.eraseFromParent();
        break;
      case IA64::PSEUDO_RP_RESTORE:
        BuildMI(*MBB, MI, DL, TII.get(IA64::MOV_RET_TO_BR_SPTK), IA64::B0)
            .addReg(SaveRpReg)
            .addImm(0)
            .addReg(IA64::P0)
            .setMIFlags(MIFlags);
        MI.eraseFromParent();
        break;
      case IA64::PSEUDO_GP_SAVE:
        if (SaveGpReg.isValid())
          BuildMI(*MBB, MI, DL, TII.get(IA64::ADDS), SaveGpReg)
              .addImm(0)
              .addReg(IA64::R1)
              .addReg(IA64::P0)
              .setMIFlags(MIFlags);
        MI.eraseFromParent();
        break;
      case IA64::PSEUDO_GP_RESTORE:
        if (SaveGpReg.isValid())
          BuildMI(*MBB, MI, DL, TII.get(IA64::ADDS), IA64::R1)
              .addImm(0)
              .addReg(SaveGpReg)
              .addReg(IA64::P0)
              .setMIFlags(MIFlags);
        MI.eraseFromParent();
        break;
      case IA64::PSEUDO_SP_SAVE:
        BuildMI(*MBB, MI, DL, TII.get(IA64::ADDS), SaveSpReg)
            .addImm(0)
            .addReg(IA64::R12)
            .addReg(IA64::P0)
            .setMIFlags(MIFlags);
        MI.eraseFromParent();
        break;
      case IA64::PSEUDO_SP_RESTORE:
        BuildMI(*MBB, MI, DL, TII.get(IA64::ADDS), IA64::R12)
            .addImm(0)
            .addReg(SaveSpReg)
            .addReg(IA64::P0)
            .setMIFlags(MIFlags);
        MI.eraseFromParent();
        break;
      case IA64::PSEUDO_UNAT_SAVE:
        BuildMI(*MBB, MI, DL, TII.get(IA64::MOV_FROM_AR_M), SaveUnatReg)
            .addReg(IA64::AR36)
            .addReg(IA64::P0)
            .setMIFlags(MIFlags);
        MI.eraseFromParent();
        break;
      case IA64::PSEUDO_UNAT_RESTORE:
        BuildMI(*MBB, MI, DL, TII.get(IA64::MOV_TO_AR_M), IA64::AR36)
            .addReg(SaveUnatReg)
            .addReg(IA64::P0)
            .setMIFlags(MIFlags);
        MI.eraseFromParent();
        break;
      case IA64::PSEUDO_PRIUNAT_SAVE:
        BuildMI(*MBB, MI, DL, TII.get(IA64::MOV_FROM_AR_M), SavePriUnatReg)
            .addReg(IA64::AR36)
            .addReg(IA64::P0)
            .setMIFlags(MIFlags);
        MI.eraseFromParent();
        break;
      case IA64::PSEUDO_PRIUNAT_RESTORE:
        BuildMI(*MBB, MI, DL, TII.get(IA64::MOV_TO_AR_M), IA64::AR36)
            .addReg(SavePriUnatReg)
            .addReg(IA64::P0)
            .setMIFlags(MIFlags);
        MI.eraseFromParent();
        break;
      case IA64::PSEUDO_PR_SAVE: {
        auto SaveMI =
            BuildMI(*MBB, MI, DL, TII.get(IA64::MOV_FROM_PR), SavePrReg)
                .addReg(IA64::P0)
                .setMIFlags(MIFlags);
        for (const MachineOperand &MO : MI.implicit_operands())
          if (MO.isReg())
            SaveMI.add(MO);
        MI.eraseFromParent();
        break;
      }
      case IA64::PSEUDO_PR_RESTORE: {
        // Mask 0x1003e restores preserved predicates p1..p5 (bits 1..5) and
        // p16..p63 (bit 16) without modifying volatile scratch p6..p15.
        auto RestMI = BuildMI(*MBB, MI, DL, TII.get(IA64::MOV_TO_PR))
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
        if (SaveLcReg.isValid())
          BuildMI(*MBB, MI, DL, TII.get(IA64::MOV_FROM_AR_I), SaveLcReg)
              .addReg(IA64::AR65)
              .addReg(IA64::P0)
              .setMIFlags(MIFlags);
        MI.eraseFromParent();
        break;
      case IA64::PSEUDO_LC_RESTORE:
        if (SaveLcReg.isValid())
          BuildMI(*MBB, MI, DL, TII.get(IA64::MOV_TO_AR_I), IA64::AR65)
              .addReg(SaveLcReg)
              .addReg(IA64::P0)
              .setMIFlags(MIFlags);
        MI.eraseFromParent();
        break;
      case IA64::PSEUDO_WINEH_PARENT_BSP: {
        MCRegister DstReg = MI.getOperand(0).getReg().asMCReg();
        if (IsFunclet) {
          uint64_t StackSize = MF.getFrameInfo().getStackSize();
          assert(StackSize >= 16 &&
                 "Windows IA-64 WinEH funclet requires >= 16-byte frame");
          emitSPBasedAddr(*MBB, MI, DL, TII, DstReg,
                          static_cast<int64_t>(StackSize) - 16);
          BuildMI(*MBB, MI, DL, TII.get(IA64::LD8), DstReg)
              .addReg(DstReg, RegState::Kill)
              .addReg(IA64::P0)
              .setMIFlags(MIFlags);
        } else {
          BuildMI(*MBB, MI, DL, TII.get(IA64::MOV_FROM_AR_M), DstReg)
              .addReg(IA64::AR17)
              .addReg(IA64::P0)
              .setMIFlags(MIFlags);
        }
        MI.eraseFromParent();
        break;
      }
      case IA64::CLEANUPRET:
      case IA64::CATCHRET:
        if (!MI.readsRegister(IA64::B0, /*TRI=*/nullptr))
          MI.addOperand(MF, MachineOperand::CreateReg(
                                IA64::B0, /*isDef=*/false, /*isImp=*/true));
        break;
      default:
        break;
      }
    }
  }

  // Step 6: Emit entry `alloc` (when needed) and maintain accurate MBB live-ins.
  if (!ScopeEntry.isLiveIn(IA64::B0))
    ScopeEntry.addLiveIn(IA64::B0);

  if (NeedAlloc) {
    unsigned SorField = RotGRs / 8;
    assert(RotGRs % 8 == 0 && SorField <= 12 && RotGRs <= Sol &&
           "Invalid IA-64 rotating GR allocation");
    BuildMI(ScopeEntry, ScopeEntry.begin(), DebugLoc(), TII.get(IA64::ALLOC),
            SavePfsReg)
        .addImm(Sof)
        .addImm(Sol)
        .addImm(SorField)
        .setMIFlag(MachineInstr::FrameSetup);
  }

  if (SynthesizeLateUnat) {
    auto SavePos = ScopeEntry.begin();
    if (SavePos != ScopeEntry.end() && SavePos->getOpcode() == IA64::ALLOC)
      ++SavePos;
    BuildMI(ScopeEntry, SavePos, DebugLoc(), TII.get(IA64::MOV_FROM_AR_M),
            SaveUnatReg)
        .addReg(IA64::AR36)
        .addReg(IA64::P0)
        .setMIFlag(MachineInstr::FrameSetup);
    for (MachineBasicBlock *MBB : ScopeMBBs) {
      auto FirstTerm = MBB->getFirstTerminator();
      for (auto It = FirstTerm, End = MBB->end(); It != End;) {
        auto CurIt = It++;
        if (CurIt->isReturn() || CurIt->getOpcode() == IA64::CATCHRET ||
            CurIt->getOpcode() == IA64::CLEANUPRET) {
          MCRegister RetQP = IA64::P0;
          if (TII.isPredicated(*CurIt)) {
            for (int OpI = static_cast<int>(CurIt->getNumOperands()) - 1;
                 OpI >= 0; --OpI) {
              const MachineOperand &MO = CurIt->getOperand(OpI);
              if (MO.isReg() && !MO.isImplicit() && MO.isUse() &&
                  IA64::PRRegClass.contains(MO.getReg())) {
                RetQP = MO.getReg().asMCReg();
                break;
              }
            }
          }
          if (CurIt == FirstTerm) {
            // Safe: no preceding terminator in MBB can branch away before this
            // return, and when RetQP != P0 the restore is predicated identically
            // to the return itself.
            BuildMI(*MBB, FirstTerm, CurIt->getDebugLoc(),
                    TII.get(IA64::MOV_TO_AR_M), IA64::AR36)
                .addReg(SaveUnatReg)
                .addReg(RetQP)
                .setMIFlag(MachineInstr::FrameDestroy);
          } else {
            // Preceded by another terminator in MBB: hoisting `mov ar.unat`
            // above earlier conditional branches would clobber ar.unat on
            // taken non-return paths. Split the restore+return into a dedicated
            // epilogue block instead.
            DebugLoc DL = CurIt->getDebugLoc();
            MachineBasicBlock *RetMBB =
                MF.CreateMachineBasicBlock(MBB->getBasicBlock());
            auto populateRetLiveIns = [&](const MachineInstr &RetMI) {
              if (!RetMBB->isLiveIn(SaveUnatReg))
                RetMBB->addLiveIn(SaveUnatReg);
              if (!NeedRpSave && !RetMBB->isLiveIn(IA64::B0))
                RetMBB->addLiveIn(IA64::B0);
              for (const MachineOperand &MO : RetMI.uses()) {
                if (MO.isReg() && !MO.isUndef() && MO.getReg().isPhysical()) {
                  MCRegister R = MO.getReg().asMCReg();
                  if (!TRI->isConstantPhysReg(R) && !RetMBB->isLiveIn(R))
                    RetMBB->addLiveIn(R);
                }
              }
            };
            if (RetQP == IA64::P0) {
              // Unpredicated trailing barrier return: insert RetMBB right after
              // MBB so MBB falls straight through into RetMBB when all earlier
              // conditional branches are not taken.
              MF.insert(std::next(MBB->getIterator()), RetMBB);
              MBB->addSuccessor(RetMBB);
              BuildMI(RetMBB, DL, TII.get(IA64::MOV_TO_AR_M), IA64::AR36)
                  .addReg(SaveUnatReg)
                  .addReg(IA64::P0)
                  .setMIFlag(MachineInstr::FrameDestroy);
              RetMBB->splice(RetMBB->end(), MBB, CurIt);
              populateRetLiveIns(RetMBB->back());
            } else {
              // Predicated return preceded by another terminator: append RetMBB
              // at MF.end() (preserving MBB's fallthrough) and replace the
              // predicated return with `(RetQP) br.cond RetMBB`.
              MF.push_back(RetMBB);
              MBB->addSuccessor(RetMBB);
              BuildMI(*MBB, CurIt, DL, TII.get(IA64::PSEUDO_BR_COND))
                  .addReg(RetQP)
                  .addMBB(RetMBB);
              BuildMI(RetMBB, DL, TII.get(IA64::MOV_TO_AR_M), IA64::AR36)
                  .addReg(SaveUnatReg)
                  .addReg(IA64::P0)
                  .setMIFlag(MachineInstr::FrameDestroy);
              MachineInstrBuilder NewRet =
                  BuildMI(RetMBB, DL, TII.get(IA64::PSEUDO_RET));
              for (const MachineOperand &MO : CurIt->implicit_operands())
                NewRet.add(MO);
              populateRetLiveIns(*NewRet);
              CurIt->eraseFromParent();
            }
          }
        }
      }
    }
  }
  if (SynthesizeLatePriUnat) {
    auto LastSetupSpill = ScopeEntry.end();
    for (auto It = ScopeEntry.begin(), End = ScopeEntry.end(); It != End; ++It)
      if (It->getOpcode() == IA64::ST8_SPILL &&
          It->getFlag(MachineInstr::FrameSetup))
        LastSetupSpill = It;
    if (LastSetupSpill != ScopeEntry.end()) {
      BuildMI(ScopeEntry, std::next(LastSetupSpill), DebugLoc(),
              TII.get(IA64::MOV_FROM_AR_M), SavePriUnatReg)
          .addReg(IA64::AR36)
          .addReg(IA64::P0)
          .setMIFlag(MachineInstr::FrameSetup);
    }
    for (MachineBasicBlock *MBB : ScopeMBBs) {
      for (auto It = MBB->begin(), End = MBB->end(); It != End; ++It) {
        if (It->getOpcode() == IA64::LD8_FILL &&
            It->getFlag(MachineInstr::FrameDestroy)) {
          BuildMI(*MBB, It, It->getDebugLoc(), TII.get(IA64::MOV_TO_AR_M),
                  IA64::AR36)
              .addReg(SavePriUnatReg)
              .addReg(IA64::P0)
              .setMIFlag(MachineInstr::FrameDestroy);
          break;
        }
      }
    }
  }

  if (!NeedRpSave) {
    MF.getRegInfo().clearKillFlags(IA64::B0);
    for (MachineBasicBlock *MBB : ScopeMBBs)
      if (!MBB->isLiveIn(IA64::B0))
        MBB->addLiveIn(IA64::B0);
  }

  SmallVector<MCRegister, 8> SavedRegs;
  if (SavePfsReg)
    SavedRegs.push_back(SavePfsReg);
  if (SaveRpReg)
    SavedRegs.push_back(SaveRpReg);
  if (SaveGpReg)
    SavedRegs.push_back(SaveGpReg);
  if (SaveSpReg)
    SavedRegs.push_back(SaveSpReg);
  if (SaveUnatReg)
    SavedRegs.push_back(SaveUnatReg);
  if (SavePriUnatReg)
    SavedRegs.push_back(SavePriUnatReg);
  if (SavePrReg)
    SavedRegs.push_back(SavePrReg);
  if (SaveLcReg)
    SavedRegs.push_back(SaveLcReg);

  if (!SavedRegs.empty()) {
    for (MachineBasicBlock *MBB : ScopeMBBs) {
      if (MBB == &ScopeEntry)
        continue;
      for (MCRegister Reg : SavedRegs)
        if (!MBB->isLiveIn(Reg))
          MBB->addLiveIn(Reg);
    }
  }

  // OUT0..OUT7 were reserved prior to remapping, so earlier passes did not
  // maintain MBB live-in lists for cross-MBB outgoing arguments. Propagate
  // live-ins backward for each remapped output register r(32 + Sol + k).
  if (NeedAlloc && NumOuts > 0 && MF.getRegInfo().tracksLiveness()) {
    SmallPtrSet<const MachineBasicBlock *, 32> ScopeSet(ScopeMBBs.begin(),
                                                        ScopeMBBs.end());
    for (unsigned K = 0; K < NumOuts; ++K) {
      MCRegister OutReg = IA64::R32 + Sol + K;
      SmallVector<MachineBasicBlock *, 16> WL;
      SmallPtrSet<const MachineBasicBlock *, 16> Queued;
      for (MachineBasicBlock *MBB : ScopeMBBs) {
        // Track qualifying predicates under which OutReg has already been
        // defined in MBB so a predicated def-then-use chain (e.g., if-converted
        // `(p6) addl out0 = ...; (p6) ld8 out0 = [out0]`) is not misclassified
        // as an upward-exposed live-in.
        SmallVector<MCRegister, 4> DefPreds;
        for (const MachineInstr &MI : *MBB) {
          if (MI.isDebugInstr() || MI.isMetaInstruction())
            continue;
          MCRegister CurQP;
          if (TII.isPredicated(MI)) {
            int PIdx = MI.findFirstPredOperandIdx();
            if (PIdx != -1 && MI.getOperand(PIdx).isReg() &&
                MI.getOperand(PIdx).getReg().isPhysical())
              CurQP = MI.getOperand(PIdx).getReg().asMCReg();
          }
          if (MI.readsRegister(OutReg, TRI)) {
            if (!CurQP || !llvm::is_contained(DefPreds, CurQP)) {
              if (!MBB->isLiveIn(OutReg))
                MBB->addLiveIn(OutReg);
              if (Queued.insert(MBB).second)
                WL.push_back(MBB);
              break;
            }
          }
          if (MI.definesRegister(OutReg, TRI)) {
            if (!TII.isPredicated(MI))
              break;
            if (CurQP && !llvm::is_contained(DefPreds, CurQP))
              DefPreds.push_back(CurQP);
          }
          // Invalidate any tracked predicate clobbered by MI.
          llvm::erase_if(DefPreds, [&](MCRegister PReg) {
            return IA64InstrInfo::instrClobbersPredReg(MI, PReg, TRI);
          });
        }
      }
      while (!WL.empty()) {
        MachineBasicBlock *Cur = WL.pop_back_val();
        for (MachineBasicBlock *Pred : Cur->predecessors()) {
          if (Pred == &ScopeEntry || !ScopeSet.contains(Pred))
            continue;
          bool DefinedOrClobberedInPred = false;
          for (const MachineInstr &MI : llvm::reverse(*Pred)) {
            if (MI.isDebugInstr() || MI.isMetaInstruction())
              continue;
            if ((!TII.isPredicated(MI) && MI.definesRegister(OutReg, TRI)) ||
                llvm::any_of(MI.operands(), [&](const MachineOperand &MO) {
                  return MO.isRegMask() && MO.clobbersPhysReg(OutReg);
                })) {
              DefinedOrClobberedInPred = true;
              break;
            }
          }
          if (!DefinedOrClobberedInPred) {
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
}

static bool runIA64RSEFrameFinalizer(MachineFunction &MF) {
  IA64MachineFunctionInfo *IA64MFI = MF.getInfo<IA64MachineFunctionInfo>();
  const IA64Subtarget &STI = MF.getSubtarget<IA64Subtarget>();
  const TargetInstrInfo &TII = *STI.getInstrInfo();

  if (MF.empty())
    return false;

  const bool HasFunclets = MF.hasEHFunclets();
  DenseMap<const Function *, bool> GpClobberCache;
  if (!HasFunclets) {
    SmallVector<MachineBasicBlock *, 32> AllMBBs;
    AllMBBs.reserve(MF.size());
    for (MachineBasicBlock &MBB : MF)
      AllMBBs.push_back(&MBB);
    IA64ScopeRSEInfo ParentInfo;
    compactRSEScope(MF, MF.front(), AllMBBs, /*IsFunclet=*/false,
                    /*HasFunclets=*/false, /*HasResumeBlocks=*/false,
                    GpClobberCache, ParentInfo);
    return true;
  }

  // Partition blocks into independent procedure scopes (parent + each outlined
  // Windows EH funclet) via getEHScopeMembership(MF), since this pass runs
  // before FuncletLayout.
  DenseMap<const MachineBasicBlock *, int> ScopeMap = getEHScopeMembership(MF);
  DenseMap<int, MachineBasicBlock *> EntryByNum;
  DenseMap<int, SmallVector<MachineBasicBlock *, 8>> ScopeBlocks;
  SmallVector<int, 8> ScopeOrder;

  const int ParentNum = MF.front().getNumber();
  EntryByNum[ParentNum] = &MF.front();
  ScopeOrder.push_back(ParentNum);

  for (MachineBasicBlock &MBB : MF) {
    if (MBB.isEHFuncletEntry()) {
      int Num = MBB.getNumber();
      EntryByNum[Num] = &MBB;
      ScopeOrder.push_back(Num);
    }
  }

  for (MachineBasicBlock &MBB : MF) {
    int SNum = ParentNum;
    if (auto It = ScopeMap.find(&MBB);
        It != ScopeMap.end() && EntryByNum.count(It->second))
      SNum = It->second;
    ScopeBlocks[SNum].push_back(&MBB);
    IA64MFI->mapBlockToScopeEntry(&MBB, EntryByNum[SNum]);
  }

  // Discover all EH resumption targets (parent __except / catchret targets AND
  // nested outer-funclet catchret targets) before compacting scopes so every
  // scope containing a resumption block allocates its own SaveGpReg.
  SmallPtrSet<MachineBasicBlock *, 4> ResumeBlocks;
  SmallPtrSet<const MachineBasicBlock *, 4> ScopesWithResume;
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
    int SNum = ParentNum;
    if (auto It = ScopeMap.find(RMBB);
        It != ScopeMap.end() && EntryByNum.count(It->second))
      SNum = It->second;
    ScopesWithResume.insert(EntryByNum[SNum]);
  }

  for (int SNum : ScopeOrder) {
    MachineBasicBlock *Entry = EntryByNum[SNum];
    bool IsFunclet = (SNum != ParentNum);
    bool HasRes = ScopesWithResume.contains(Entry);
    IA64ScopeRSEInfo Info;
    compactRSEScope(MF, *Entry, ScopeBlocks[SNum], IsFunclet,
                    /*HasFunclets=*/true, HasRes, GpClobberCache, Info);
  }

  // On Windows IA-64, RtlUnwindEx restores stacked registers and sp when
  // resuming execution at an EH handler / catchret continuation target, but
  // may leave gp (r1) clobbered. Restore gp from the containing scope's own
  // SaveGpReg at each resumption block.
  for (MachineBasicBlock *RMBB : ResumeBlocks) {
    MCRegister ScopeSaveGp = IA64MFI->getSaveGpRegForMBB(*RMBB);
    if (!ScopeSaveGp.isValid())
      continue;
    auto InsertPt = RMBB->SkipPHIsLabelsAndDebug(RMBB->begin());
    DebugLoc DL =
        (InsertPt != RMBB->end()) ? InsertPt->getDebugLoc() : DebugLoc();
    BuildMI(*RMBB, InsertPt, DL, TII.get(IA64::ADDS), IA64::R1)
        .addImm(0)
        .addReg(ScopeSaveGp)
        .addReg(IA64::P0);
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
