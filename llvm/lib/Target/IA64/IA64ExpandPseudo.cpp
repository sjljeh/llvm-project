//===-- IA64ExpandPseudo.cpp - Expand IA-64 CodeGen Pseudos ---------------===//
//
// Part of the LLVM Project, under the Apache License v2.0 with LLVM Exceptions.
// See https://llvm.org/LICENSE.txt for license information.
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
//
//===----------------------------------------------------------------------===//
//
// Expands post-RA / post-RSE-finalizer IA-64 CodeGen-only pseudo instructions
// into architectural IA-64 instructions prior to stop-bit insertion and 128-bit
// bundle packetization (both Legacy and LLVM 24 NPM passes).
//
//===----------------------------------------------------------------------===//

#include "IA64.h"
#include "IA64InstrInfo.h"
#include "IA64MachineFunctionInfo.h"
#include "IA64Subtarget.h"
#include "llvm/ADT/DenseMap.h"
#include "llvm/ADT/STLExtras.h"
#include "llvm/ADT/SmallPtrSet.h"
#include "llvm/ADT/SmallVector.h"
#include "llvm/ADT/Twine.h"
#include "llvm/CodeGen/LivePhysRegs.h"
#include "llvm/CodeGen/MFPropsModifier.h"
#include "llvm/CodeGen/MachineBasicBlock.h"
#include "llvm/CodeGen/MachineBranchProbabilityInfo.h"
#include "llvm/CodeGen/MachineFunction.h"
#include "llvm/CodeGen/MachineFunctionPass.h"
#include "llvm/CodeGen/MachineInstrBuilder.h"
#include "llvm/CodeGen/MachinePassManager.h"
#include "llvm/CodeGen/MachineRegisterInfo.h"
#include "llvm/IR/Function.h"
#include "llvm/IR/GlobalValue.h"
#include "llvm/InitializePasses.h"
#include "llvm/Support/CommandLine.h"
#include "llvm/Support/ErrorHandling.h"
#include "llvm/Support/MathExtras.h"
#include "llvm/Target/TargetMachine.h"
#include <algorithm>
#include <array>
#include <cassert>

#define DEBUG_TYPE "ia64-expand-pseudo"

using namespace llvm;

static cl::opt<bool> EnableShareColdEpilogues(
    "ia64-share-cold-epilogues", cl::init(true), cl::Hidden,
    cl::desc("Tail-share identical cold multi-bundle epilogues on IA-64"));

namespace {

static constexpr std::array<MCRegister, 6> FPScratchPool = {
    IA64::F6, IA64::F7, IA64::F12, IA64::F13, IA64::F14, IA64::F15};

static SmallVector<MCRegister, 6>
pickFPScratchRegs(ArrayRef<Register> Avoid, unsigned Count) {
  SmallVector<MCRegister, 6> Res;
  for (MCRegister R : FPScratchPool) {
    bool Conflict = false;
    for (Register A : Avoid) {
      if (A == R) {
        Conflict = true;
        break;
      }
    }
    if (!Conflict) {
      Res.push_back(R);
      if (Res.size() == Count)
        break;
    }
  }
  assert(Res.size() == Count && "Insufficient FP scratch registers");
  return Res;
}

static void emitMovImm64(MachineBasicBlock &MBB,
                         MachineBasicBlock::iterator MBBI, const DebugLoc &DL,
                         const TargetInstrInfo &TII, Register DstReg,
                         int64_t Imm, uint32_t MIFlags,
                         bool IsDead = false) {
  RegState DstState = RegState::Define | getDeadRegState(IsDead);
  if (isInt<14>(Imm)) {
    BuildMI(MBB, MBBI, DL, TII.get(IA64::ADDS))
        .addReg(DstReg, DstState)
        .addImm(Imm)
        .addReg(IA64::R0)
        .addReg(IA64::P0)
        .setMIFlags(MIFlags);
    return;
  }
  if (isInt<22>(Imm)) {
    BuildMI(MBB, MBBI, DL, TII.get(IA64::ADDL))
        .addReg(DstReg, DstState)
        .addImm(Imm)
        .addReg(IA64::R0)
        .addReg(IA64::P0)
        .setMIFlags(MIFlags);
    return;
  }
  BuildMI(MBB, MBBI, DL, TII.get(IA64::MOVL))
      .addReg(DstReg, DstState)
      .addImm(Imm)
      .addReg(IA64::P0)
      .setMIFlags(MIFlags);
}

static void addSymOperandWithFlags(MachineInstrBuilder &MIB,
                                   const MachineOperand &OrigOp,
                                   unsigned char NewFlags) {
  MachineOperand Copy(OrigOp);
  Copy.setTargetFlags(NewFlags);
  MIB.add(Copy);
}

static void copyCallImplicitOperands(const MachineInstr &OrigMI,
                                     MachineInstrBuilder &NewMI,
                                     bool SkipB6Def = false) {
  unsigned FirstImp = OrigMI.getDesc().getNumOperands();
  for (unsigned I = FirstImp, E = OrigMI.getNumOperands(); I < E; ++I) {
    const MachineOperand &MO = OrigMI.getOperand(I);
    if (MO.isRegMask()) {
      NewMI.add(MO);
      continue;
    }
    if (MO.isReg()) {
      Register Reg = MO.getReg();
      // Skip implicit defs/uses already modeled on the target instruction.
      if (MO.isDef() && (Reg == IA64::B0 || Reg == IA64::AR64))
        continue;
      if (SkipB6Def && MO.isDef() && Reg == IA64::B6)
        continue;
      if (!MO.isDef() && (Reg == IA64::R1 || Reg == IA64::R12))
        continue;
      if (SkipB6Def && !MO.isDef() && (Reg == IA64::B0 || Reg == IA64::AR64))
        continue;
      NewMI.add(MO);
    }
  }
}

static void emitGPRestoreIfNeeded(MachineBasicBlock &MBB,
                                  MachineBasicBlock::iterator MBBI,
                                  const DebugLoc &DL,
                                  const TargetInstrInfo &TII,
                                  const IA64MachineFunctionInfo *IA64MFI,
                                  uint32_t MIFlags) {
  MCRegister SaveGp = IA64MFI->getSaveGpReg();
  if (!SaveGp)
    return;
  BuildMI(MBB, MBBI, DL, TII.get(IA64::ADDS), IA64::R1)
      .addImm(0)
      .addReg(SaveGp)
      .addReg(IA64::P0)
      .setMIFlags(MIFlags);
}

/// Expand PSEUDO_LOAD_GLOBAL_ADDR and PSEUDO_LOAD_FPTR into COFF or ELF
/// GP-relative / linkage-table sequences.
static void expandLoadSymbolAddr(MachineBasicBlock &MBB, MachineInstr &MI,
                                 const IA64Subtarget &STI,
                                 const TargetInstrInfo &TII) {
  DebugLoc DL = MI.getDebugLoc();
  uint32_t MIFlags = MI.getFlags();
  const MachineOperand &DstOp = MI.getOperand(0);
  Register DstReg = DstOp.getReg();
  RegState FinalDstState = RegState::Define | getDeadRegState(DstOp.isDead());
  const MachineOperand &SymOp = MI.getOperand(1);
  unsigned char Flags = SymOp.getTargetFlags();
  bool IsFptr = (MI.getOpcode() == IA64::PSEUDO_LOAD_FPTR);

  auto makeGotMMO = [&]() -> MachineMemOperand * {
    MachineFunction &MF = *MBB.getParent();
    return MF.getMachineMemOperand(
        MachinePointerInfo::getGOT(MF),
        MachineMemOperand::MOLoad | MachineMemOperand::MOInvariant |
            MachineMemOperand::MODereferenceable,
        8, Align(8));
  };

  if (IsFptr) {
    unsigned char AddlFlags = IA64II::MO_LTOFF;
    if (Flags == IA64II::MO_DLLIMPORT)
      AddlFlags = IA64II::MO_DLLIMPORT;
    else if (STI.isTargetELF() || Flags == IA64II::MO_LTOFF_FPTR)
      AddlFlags = IA64II::MO_LTOFF_FPTR;
    else
      AddlFlags = IA64II::MO_LTOFF;

    auto Addl = BuildMI(MBB, MI, DL, TII.get(IA64::ADDL), DstReg);
    addSymOperandWithFlags(Addl, SymOp, AddlFlags);
    Addl.addReg(IA64::R1).addReg(IA64::P0).setMIFlags(MIFlags);

    BuildMI(MBB, MI, DL, TII.get(IA64::LD8))
        .addReg(DstReg, FinalDstState)
        .addReg(DstReg)
        .addReg(IA64::P0)
        .addMemOperand(makeGotMMO())
        .setMIFlags(MIFlags);
    return;
  }

  // Direct single-instruction GP-relative / section-relative / TP-relative.
  if (Flags == IA64II::MO_GPREL) {
    auto Addl = BuildMI(MBB, MI, DL, TII.get(IA64::ADDL))
                    .addReg(DstReg, FinalDstState);
    addSymOperandWithFlags(Addl, SymOp, IA64II::MO_GPREL);
    Addl.addReg(IA64::R1).addReg(IA64::P0).setMIFlags(MIFlags);
    return;
  }
  if (Flags == IA64II::MO_SECREL || Flags == IA64II::MO_TPREL ||
      Flags == IA64II::MO_DTPREL) {
    if (MBB.getParent()->getTarget().getCodeModel() == CodeModel::Large) {
      auto Movl = BuildMI(MBB, MI, DL, TII.get(IA64::MOVL))
                      .addReg(DstReg, FinalDstState);
      addSymOperandWithFlags(Movl, SymOp, Flags);
      Movl.addReg(IA64::P0).setMIFlags(MIFlags);
    } else {
      auto Addl = BuildMI(MBB, MI, DL, TII.get(IA64::ADDL))
                      .addReg(DstReg, FinalDstState);
      addSymOperandWithFlags(Addl, SymOp, Flags);
      Addl.addReg(IA64::R0).addReg(IA64::P0).setMIFlags(MIFlags);
    }
    return;
  }

  // ELF linker-relaxable GOT load: addl r = @ltoffx(sym), gp ;; ld8.mov r = [r], sym.
  if (Flags == IA64II::MO_LTOFFX ||
      (Flags == IA64II::MO_NO_FLAG && STI.isTargetELF())) {
    auto Addl = BuildMI(MBB, MI, DL, TII.get(IA64::ADDL), DstReg);
    addSymOperandWithFlags(Addl, SymOp, IA64II::MO_LTOFFX);
    Addl.addReg(IA64::R1).addReg(IA64::P0).setMIFlags(MIFlags);

    auto Ld = BuildMI(MBB, MI, DL, TII.get(IA64::LD8_MOV))
                  .addReg(DstReg, FinalDstState)
                  .addReg(DstReg);
    addSymOperandWithFlags(Ld, SymOp, IA64II::MO_NO_FLAG);
    Ld.addReg(IA64::P0).addMemOperand(makeGotMMO()).setMIFlags(MIFlags);
    return;
  }

  // Windows COFF @ltoff(sym) / __imp_sym or ELF @ltoff(@tprel(sym)) /
  // @ltoff(@dtpmod(sym)) / @ltoff(@dtprel(sym)) + ld8.
  unsigned char AddlFlags = (Flags == IA64II::MO_NO_FLAG)
                                ? static_cast<unsigned char>(IA64II::MO_LTOFF)
                                : Flags;
  auto Addl = BuildMI(MBB, MI, DL, TII.get(IA64::ADDL), DstReg);
  addSymOperandWithFlags(Addl, SymOp, AddlFlags);
  Addl.addReg(IA64::R1).addReg(IA64::P0).setMIFlags(MIFlags);

  BuildMI(MBB, MI, DL, TII.get(IA64::LD8))
      .addReg(DstReg, FinalDstState)
      .addReg(DstReg)
      .addReg(IA64::P0)
      .addMemOperand(makeGotMMO())
      .setMIFlags(MIFlags);
}

/// Expand PSEUDO_MUL64 / PSEUDO_MULH64 / PSEUDO_MULHU64 via FP unit xma.
static void expandMul64(MachineBasicBlock &MBB, MachineInstr &MI,
                        const TargetInstrInfo &TII) {
  DebugLoc DL = MI.getDebugLoc();
  uint32_t MIFlags = MI.getFlags();
  const MachineOperand &DstOp = MI.getOperand(0);
  Register DstReg = DstOp.getReg();
  const MachineOperand &LHSOp = MI.getOperand(1);
  const MachineOperand &RHSOp = MI.getOperand(2);
  Register LHSReg = LHSOp.getReg();
  Register RHSReg = RHSOp.getReg();
  bool SameSrc = (LHSReg == RHSReg);

  unsigned XmaOpc = IA64::XMA_L;
  if (MI.getOpcode() == IA64::PSEUDO_MULH64)
    XmaOpc = IA64::XMA_H;
  else if (MI.getOpcode() == IA64::PSEUDO_MULHU64)
    XmaOpc = IA64::XMA_HU;

  RegState LHSState = getUndefRegState(LHSOp.isUndef()) |
                      getKillRegState(LHSOp.isKill() && !SameSrc);
  RegState RHSState = getUndefRegState(RHSOp.isUndef()) |
                      getKillRegState(RHSOp.isKill() ||
                                      (SameSrc && LHSOp.isKill()));

  BuildMI(MBB, MI, DL, TII.get(IA64::SETF_SIG), IA64::F6)
      .addReg(LHSReg, LHSState)
      .addReg(IA64::P0)
      .setMIFlags(MIFlags);
  BuildMI(MBB, MI, DL, TII.get(IA64::SETF_SIG), IA64::F7)
      .addReg(RHSReg, RHSState)
      .addReg(IA64::P0)
      .setMIFlags(MIFlags);
  BuildMI(MBB, MI, DL, TII.get(XmaOpc), IA64::F6)
      .addReg(IA64::F6)
      .addReg(IA64::F7, RegState::Kill)
      .addReg(IA64::F0)
      .addReg(IA64::P0)
      .setMIFlags(MIFlags);
  BuildMI(MBB, MI, DL, TII.get(IA64::GETF_SIG))
      .addReg(DstReg, RegState::Define | getDeadRegState(DstOp.isDead()))
      .addReg(IA64::F6, RegState::Kill)
      .addReg(IA64::P0)
      .setMIFlags(MIFlags);
}

/// Expand PSEUDO_SMUL_LOHI64 / PSEUDO_UMUL_LOHI64 sharing one pair of setf.sig
/// and co-issuing xma.l + xma.{h,hu} across IA-64's two FMAC pipes.
static void expandMulLoHi64(MachineBasicBlock &MBB, MachineInstr &MI,
                            const TargetInstrInfo &TII) {
  DebugLoc DL = MI.getDebugLoc();
  uint32_t MIFlags = MI.getFlags();
  const MachineOperand &LoOp = MI.getOperand(0);
  const MachineOperand &HiOp = MI.getOperand(1);
  const MachineOperand &LHSOp = MI.getOperand(2);
  const MachineOperand &RHSOp = MI.getOperand(3);
  Register LoReg = LoOp.getReg();
  Register HiReg = HiOp.getReg();
  Register LHSReg = LHSOp.getReg();
  Register RHSReg = RHSOp.getReg();
  bool SameSrc = (LHSReg == RHSReg);
  unsigned HiXmaOpc = (MI.getOpcode() == IA64::PSEUDO_SMUL_LOHI64)
                          ? IA64::XMA_H
                          : IA64::XMA_HU;

  RegState LHSState = getUndefRegState(LHSOp.isUndef()) |
                      getKillRegState(LHSOp.isKill() && !SameSrc);
  RegState RHSState = getUndefRegState(RHSOp.isUndef()) |
                      getKillRegState(RHSOp.isKill() ||
                                      (SameSrc && LHSOp.isKill()));

  BuildMI(MBB, MI, DL, TII.get(IA64::SETF_SIG), IA64::F6)
      .addReg(LHSReg, LHSState)
      .addReg(IA64::P0)
      .setMIFlags(MIFlags);
  MCRegister FRHS = IA64::F6;
  if (!SameSrc) {
    FRHS = IA64::F7;
    BuildMI(MBB, MI, DL, TII.get(IA64::SETF_SIG), IA64::F7)
        .addReg(RHSReg, RHSState)
        .addReg(IA64::P0)
        .setMIFlags(MIFlags);
  }
  BuildMI(MBB, MI, DL, TII.get(IA64::XMA_L), IA64::F12)
      .addReg(IA64::F6)
      .addReg(FRHS)
      .addReg(IA64::F0)
      .addReg(IA64::P0)
      .setMIFlags(MIFlags);
  BuildMI(MBB, MI, DL, TII.get(HiXmaOpc), IA64::F6)
      .addReg(IA64::F6)
      .addReg(FRHS, SameSrc ? RegState::NoFlags : RegState::Kill)
      .addReg(IA64::F0)
      .addReg(IA64::P0)
      .setMIFlags(MIFlags);
  BuildMI(MBB, MI, DL, TII.get(IA64::GETF_SIG))
      .addReg(LoReg, RegState::Define | getDeadRegState(LoOp.isDead()))
      .addReg(IA64::F12, RegState::Kill)
      .addReg(IA64::P0)
      .setMIFlags(MIFlags);
  BuildMI(MBB, MI, DL, TII.get(IA64::GETF_SIG))
      .addReg(HiReg, RegState::Define | getDeadRegState(HiOp.isDead()))
      .addReg(IA64::F6, RegState::Kill)
      .addReg(IA64::P0)
      .setMIFlags(MIFlags);
}

/// Before expanding `PSEUDO_PRED_NOT pOut = pIn` into 2-cycle `cmp.eq.unc ;;
/// cmp.ne.and`, check whether the reaching unpredicated dual-complement compare
/// in \p MBB defines `pIn` alongside an unused `p0` complement slot and `pOut`
/// is untouched across the intervening interval; if so, write `pOut` directly
/// into that free complement slot (0 extra ops, 0 extra cycles).
static bool tryFoldPredNotIntoCompare(MachineBasicBlock &MBB, MachineInstr &MI,
                                      const TargetRegisterInfo *TRI) {
  const MachineOperand &DstOp = MI.getOperand(0);
  const MachineOperand &SrcOp = MI.getOperand(1);
  if (SrcOp.isUndef() || !DstOp.getReg().isPhysical() ||
      !SrcOp.getReg().isPhysical())
    return false;
  MCRegister DstReg = DstOp.getReg().asMCReg();
  MCRegister SrcReg = SrcOp.getReg().asMCReg();
  if (DstReg == IA64::P0 || SrcReg == IA64::P0 || DstReg == SrcReg)
    return false;

  auto It = MI.getIterator();
  while (It != MBB.begin()) {
    --It;
    if (It->isDebugInstr() || It->isMetaInstruction())
      continue;
    unsigned CurOpc = It->getOpcode();
    if (It->isCall() || It->isBranch() || It->isReturn() ||
        It->isTerminator() || It->isInlineAsm() ||
        CurOpc == IA64::MOV_FROM_PR || CurOpc == IA64::PSEUDO_PR_SAVE ||
        CurOpc == IA64::PSEUDO_GETREG)
      return false;
    if (It->readsRegister(DstReg, TRI) ||
        IA64InstrInfo::instrClobbersPredReg(*It, DstReg, TRI))
      return false;
    if (IA64InstrInfo::instrClobbersPredReg(*It, SrcReg, TRI)) {
      if (!IA64InstrInfo::isDualComplementCompare(*It))
        return false;
      MachineOperand &Op0 = It->getOperand(0);
      MachineOperand &Op1 = It->getOperand(1);
      MachineOperand *FreeOp = nullptr;
      if (Op0.getReg() == SrcReg && Op1.getReg() == IA64::P0)
        FreeOp = &Op1;
      else if (Op1.getReg() == SrcReg && Op0.getReg() == IA64::P0)
        FreeOp = &Op0;
      else
        return false;
      FreeOp->setReg(DstReg);
      FreeOp->setIsDead(DstOp.isDead());
      FreeOp->setIsRenamable(DstOp.isRenamable());
      return true;
    }
  }
  return false;
}

/// Expand PSEUDO_PRED_{NOT,OR,AND,XOR} directly into IA-64 predicate-register
/// compare operations (cmp.eq.unc / cmp.ne.and / cmp.eq.or) with zero GR
/// round-trips.
static void expandPredLogic(MachineBasicBlock &MBB, MachineInstr &MI,
                            const TargetInstrInfo &TII) {
  DebugLoc DL = MI.getDebugLoc();
  uint32_t MIFlags = MI.getFlags();
  unsigned Opc = MI.getOpcode();

  const MachineOperand &DstOp = MI.getOperand(0);
  Register DstReg = DstOp.getReg();
  RegState FinalDstState = RegState::Define | getDeadRegState(DstOp.isDead());

  if (Opc == IA64::PSEUDO_PRED_NOT) {
    const MachineOperand &SrcOp = MI.getOperand(1);
    Register SrcReg = SrcOp.getReg();
    assert(DstReg != SrcReg && DstReg != IA64::P0 &&
           "PSEUDO_PRED_NOT requires earlyclobber DstReg disjoint from SrcReg");
    RegState SrcState =
        getKillRegState(SrcOp.isKill()) | getUndefRegState(SrcOp.isUndef());
    BuildMI(MBB, MI, DL, TII.get(IA64::CMP_EQ_UNC), DstReg)
        .addReg(IA64::P0, RegState::Define | RegState::Dead)
        .addReg(IA64::R0)
        .addReg(IA64::R0)
        .addReg(IA64::P0)
        .setMIFlags(MIFlags);
    BuildMI(MBB, MI, DL, TII.get(IA64::CMP_NE_AND))
        .addReg(DstReg, FinalDstState)
        .addReg(IA64::P0, RegState::Define | RegState::Dead)
        .addReg(IA64::R0)
        .addReg(IA64::R0)
        .addReg(SrcReg, SrcState)
        .addReg(DstReg, RegState::Implicit)
        .setMIFlags(MIFlags);
    return;
  }

  if (Opc == IA64::PSEUDO_PRED_OR) {
    const MachineOperand &LHSOp = MI.getOperand(1);
    const MachineOperand &RHSOp = MI.getOperand(2);
    Register LHSReg = LHSOp.getReg();
    Register RHSReg = RHSOp.getReg();
    assert(DstReg != LHSReg && DstReg != RHSReg && DstReg != IA64::P0 &&
           "PSEUDO_PRED_OR requires earlyclobber DstReg");
    if (LHSReg == RHSReg) {
      RegState S = getUndefRegState(LHSOp.isUndef() && RHSOp.isUndef()) |
                   getKillRegState(LHSOp.isKill() || RHSOp.isKill());
      BuildMI(MBB, MI, DL, TII.get(IA64::CMP_EQ_UNC))
          .addReg(DstReg, FinalDstState)
          .addReg(IA64::P0, RegState::Define | RegState::Dead)
          .addReg(IA64::R0)
          .addReg(IA64::R0)
          .addReg(LHSReg, S)
          .setMIFlags(MIFlags);
      return;
    }
    RegState LHSState =
        getKillRegState(LHSOp.isKill()) | getUndefRegState(LHSOp.isUndef());
    RegState RHSState =
        getKillRegState(RHSOp.isKill()) | getUndefRegState(RHSOp.isUndef());
    BuildMI(MBB, MI, DL, TII.get(IA64::CMP_EQ_UNC), DstReg)
        .addReg(IA64::P0, RegState::Define | RegState::Dead)
        .addReg(IA64::R0)
        .addReg(IA64::R0)
        .addReg(LHSReg, LHSState)
        .setMIFlags(MIFlags);
    BuildMI(MBB, MI, DL, TII.get(IA64::CMP_EQ_OR))
        .addReg(DstReg, FinalDstState)
        .addReg(IA64::P0, RegState::Define | RegState::Dead)
        .addReg(IA64::R0)
        .addReg(IA64::R0)
        .addReg(RHSReg, RHSState)
        .addReg(DstReg, RegState::Implicit)
        .setMIFlags(MIFlags);
    return;
  }

  // PSEUDO_PRED_AND and PSEUDO_PRED_XOR both allocate an earlyclobber scratch
  // predicate in operand 1 ($tmp).
  const MachineOperand &TmpOp = MI.getOperand(1);
  const MachineOperand &LHSOp = MI.getOperand(2);
  const MachineOperand &RHSOp = MI.getOperand(3);
  Register TmpReg = TmpOp.getReg();
  Register LHSReg = LHSOp.getReg();
  Register RHSReg = RHSOp.getReg();
  assert(DstReg != TmpReg && DstReg != LHSReg && DstReg != RHSReg &&
         TmpReg != LHSReg && TmpReg != RHSReg && DstReg != IA64::P0 &&
         TmpReg != IA64::P0 &&
         "PSEUDO_PRED_{AND,XOR} requires distinct earlyclobber Dst/Tmp");

  if (Opc == IA64::PSEUDO_PRED_AND) {
    if (LHSReg == RHSReg) {
      RegState S = getUndefRegState(LHSOp.isUndef() && RHSOp.isUndef()) |
                   getKillRegState(LHSOp.isKill() || RHSOp.isKill());
      BuildMI(MBB, MI, DL, TII.get(IA64::CMP_EQ_UNC))
          .addReg(DstReg, FinalDstState)
          .addReg(IA64::P0, RegState::Define | RegState::Dead)
          .addReg(IA64::R0)
          .addReg(IA64::R0)
          .addReg(LHSReg, S)
          .setMIFlags(MIFlags);
      return;
    }
    RegState LHSState =
        getKillRegState(LHSOp.isKill()) | getUndefRegState(LHSOp.isUndef());
    RegState RHSState =
        getKillRegState(RHSOp.isKill()) | getUndefRegState(RHSOp.isUndef());
    // Cycle 0 (co-issue): Dst = LHS; Tmp = 1.
    BuildMI(MBB, MI, DL, TII.get(IA64::CMP_EQ_UNC), DstReg)
        .addReg(IA64::P0, RegState::Define | RegState::Dead)
        .addReg(IA64::R0)
        .addReg(IA64::R0)
        .addReg(LHSReg, LHSState)
        .setMIFlags(MIFlags);
    BuildMI(MBB, MI, DL, TII.get(IA64::CMP_EQ_UNC), TmpReg)
        .addReg(IA64::P0, RegState::Define | RegState::Dead)
        .addReg(IA64::R0)
        .addReg(IA64::R0)
        .addReg(IA64::P0)
        .setMIFlags(MIFlags);
    // Cycle 1: Tmp = !RHS.
    BuildMI(MBB, MI, DL, TII.get(IA64::CMP_NE_AND), TmpReg)
        .addReg(IA64::P0, RegState::Define | RegState::Dead)
        .addReg(IA64::R0)
        .addReg(IA64::R0)
        .addReg(RHSReg, RHSState)
        .addReg(TmpReg, RegState::Implicit)
        .setMIFlags(MIFlags);
    // Cycle 2: if (!RHS) Dst = 0 => Dst = LHS && RHS.
    BuildMI(MBB, MI, DL, TII.get(IA64::CMP_NE_AND))
        .addReg(DstReg, FinalDstState)
        .addReg(IA64::P0, RegState::Define | RegState::Dead)
        .addReg(IA64::R0)
        .addReg(IA64::R0)
        .addReg(TmpReg, RegState::Kill)
        .addReg(DstReg, RegState::Implicit)
        .setMIFlags(MIFlags);
    return;
  }

  // PSEUDO_PRED_XOR: Dst = (LHS && !RHS) || (RHS && !LHS).
  assert(Opc == IA64::PSEUDO_PRED_XOR && "Unexpected pred logic pseudo");
  if (LHSReg == RHSReg) {
    // x ^ x == 0: cmp.eq.unc p0, Dst = r0, r0 sets p2 (Dst) = 0.
    BuildMI(MBB, MI, DL, TII.get(IA64::CMP_EQ_UNC))
        .addReg(IA64::P0, RegState::Define | RegState::Dead)
        .addReg(DstReg, FinalDstState)
        .addReg(IA64::R0)
        .addReg(IA64::R0)
        .addReg(IA64::P0)
        .setMIFlags(MIFlags);
    return;
  }
  RegState LHSUndef = getUndefRegState(LHSOp.isUndef());
  RegState RHSUndef = getUndefRegState(RHSOp.isUndef());
  // Cycle 0 (co-issue): Dst = LHS; Tmp = RHS.
  BuildMI(MBB, MI, DL, TII.get(IA64::CMP_EQ_UNC), DstReg)
      .addReg(IA64::P0, RegState::Define | RegState::Dead)
      .addReg(IA64::R0)
      .addReg(IA64::R0)
      .addReg(LHSReg, LHSUndef)
      .setMIFlags(MIFlags);
  BuildMI(MBB, MI, DL, TII.get(IA64::CMP_EQ_UNC), TmpReg)
      .addReg(IA64::P0, RegState::Define | RegState::Dead)
      .addReg(IA64::R0)
      .addReg(IA64::R0)
      .addReg(RHSReg, RHSUndef)
      .setMIFlags(MIFlags);
  // Cycle 1 (co-issue): Dst = LHS && !RHS; Tmp = RHS && !LHS.
  BuildMI(MBB, MI, DL, TII.get(IA64::CMP_NE_AND), DstReg)
      .addReg(IA64::P0, RegState::Define | RegState::Dead)
      .addReg(IA64::R0)
      .addReg(IA64::R0)
      .addReg(RHSReg, RHSUndef | getKillRegState(RHSOp.isKill()))
      .addReg(DstReg, RegState::Implicit)
      .setMIFlags(MIFlags);
  BuildMI(MBB, MI, DL, TII.get(IA64::CMP_NE_AND), TmpReg)
      .addReg(IA64::P0, RegState::Define | RegState::Dead)
      .addReg(IA64::R0)
      .addReg(IA64::R0)
      .addReg(LHSReg, LHSUndef | getKillRegState(LHSOp.isKill()))
      .addReg(TmpReg, RegState::Implicit)
      .setMIFlags(MIFlags);
  // Cycle 2: Dst |= Tmp.
  BuildMI(MBB, MI, DL, TII.get(IA64::CMP_EQ_OR))
      .addReg(DstReg, FinalDstState)
      .addReg(IA64::P0, RegState::Define | RegState::Dead)
      .addReg(IA64::R0)
      .addReg(IA64::R0)
      .addReg(TmpReg, RegState::Kill)
      .addReg(DstReg, RegState::Implicit)
      .setMIFlags(MIFlags);
}

/// Expand SSA tied-operand parallel compare pseudos (PSEUDO_CMP_PAR_* and
/// PSEUDO_TBIT_PAR) into architectural IA-64 parallel `cmp.*.and` / `cmp.*.or`
/// / `tbit.*.and` / `tbit.*.or` instructions.
static void expandParallelCmp(MachineBasicBlock &MBB, MachineInstr &MI,
                              const TargetInstrInfo &TII) {
  DebugLoc DL = MI.getDebugLoc();
  uint32_t MIFlags = MI.getFlags();
  unsigned Opc = MI.getOpcode();

  if (Opc == IA64::PSEUDO_CMP_PAR_OR_ANDCM_RR ||
      Opc == IA64::PSEUDO_CMP_PAR_OR_ANDCM_IMM ||
      Opc == IA64::PSEUDO_CMP_PAR_OR_ANDCM_Z ||
      Opc == IA64::PSEUDO_TBIT_PAR_OR_ANDCM) {
    const MachineOperand &P1OutOp = MI.getOperand(0);
    const MachineOperand &P2OutOp = MI.getOperand(1);
    const MachineOperand &P1InOp = MI.getOperand(2);
    const MachineOperand &P2InOp = MI.getOperand(3);
    Register P1Out = P1OutOp.getReg();
    Register P2Out = P2OutOp.getReg();
    Register P1In = P1InOp.getReg();
    Register P2In = P2InOp.getReg();
    assert(P1Out == P1In && P2Out == P2In && P1Out != IA64::P0 &&
           P2Out != IA64::P0 && P1Out != P2Out &&
           "Dual-output parallel compare must have distinct tied non-p0 regs");
    RegState P1DstState = RegState::Define | getDeadRegState(P1OutOp.isDead());
    RegState P2DstState = RegState::Define | getDeadRegState(P2OutOp.isDead());
    RegState P1InState = RegState::Implicit | getUndefRegState(P1InOp.isUndef());
    RegState P2InState = RegState::Implicit | getUndefRegState(P2InOp.isUndef());

    if (Opc == IA64::PSEUDO_CMP_PAR_OR_ANDCM_RR) {
      const MachineOperand &R2Op = MI.getOperand(4);
      const MachineOperand &R3Op = MI.getOperand(5);
      unsigned TargetOpc = static_cast<unsigned>(MI.getOperand(6).getImm());
      bool SameSrc = (R2Op.getReg() == R3Op.getReg());
      RegState R2State = getUndefRegState(R2Op.isUndef()) |
                         getKillRegState(R2Op.isKill() && !SameSrc);
      RegState R3State = getUndefRegState(R3Op.isUndef()) |
                         getKillRegState(R3Op.isKill() ||
                                         (SameSrc && R2Op.isKill()));
      BuildMI(MBB, MI, DL, TII.get(TargetOpc))
          .addReg(P1Out, P1DstState)
          .addReg(P2Out, P2DstState)
          .addReg(R2Op.getReg(), R2State)
          .addReg(R3Op.getReg(), R3State)
          .addReg(IA64::P0)
          .addReg(P1In, P1InState)
          .addReg(P2In, P2InState)
          .setMIFlags(MIFlags);
      return;
    }
    if (Opc == IA64::PSEUDO_CMP_PAR_OR_ANDCM_IMM) {
      int64_t Imm8 = MI.getOperand(4).getImm();
      const MachineOperand &R3Op = MI.getOperand(5);
      unsigned TargetOpc = static_cast<unsigned>(MI.getOperand(6).getImm());
      RegState R3State =
          getUndefRegState(R3Op.isUndef()) | getKillRegState(R3Op.isKill());
      BuildMI(MBB, MI, DL, TII.get(TargetOpc))
          .addReg(P1Out, P1DstState)
          .addReg(P2Out, P2DstState)
          .addImm(Imm8)
          .addReg(R3Op.getReg(), R3State)
          .addReg(IA64::P0)
          .addReg(P1In, P1InState)
          .addReg(P2In, P2InState)
          .setMIFlags(MIFlags);
      return;
    }
    if (Opc == IA64::PSEUDO_CMP_PAR_OR_ANDCM_Z) {
      const MachineOperand &R3Op = MI.getOperand(4);
      unsigned TargetOpc = static_cast<unsigned>(MI.getOperand(5).getImm());
      RegState R3State =
          getUndefRegState(R3Op.isUndef()) | getKillRegState(R3Op.isKill());
      BuildMI(MBB, MI, DL, TII.get(TargetOpc))
          .addReg(P1Out, P1DstState)
          .addReg(P2Out, P2DstState)
          .addReg(R3Op.getReg(), R3State)
          .addReg(IA64::P0)
          .addReg(P1In, P1InState)
          .addReg(P2In, P2InState)
          .setMIFlags(MIFlags);
      return;
    }
    const MachineOperand &R3Op = MI.getOperand(4);
    int64_t Pos6 = MI.getOperand(5).getImm();
    unsigned TargetOpc = static_cast<unsigned>(MI.getOperand(6).getImm());
    RegState R3State =
        getUndefRegState(R3Op.isUndef()) | getKillRegState(R3Op.isKill());
    BuildMI(MBB, MI, DL, TII.get(TargetOpc))
        .addReg(P1Out, P1DstState)
        .addReg(P2Out, P2DstState)
        .addReg(R3Op.getReg(), R3State)
        .addImm(Pos6)
        .addReg(IA64::P0)
        .addReg(P1In, P1InState)
        .addReg(P2In, P2InState)
        .setMIFlags(MIFlags);
    return;
  }

  const MachineOperand &POutOp = MI.getOperand(0);
  const MachineOperand &PInOp = MI.getOperand(1);
  Register POutReg = POutOp.getReg();
  Register PInReg = PInOp.getReg();
  assert(POutReg == PInReg && POutReg != IA64::P0 &&
         "Parallel compare pseudo must have tied non-p0 predicate register");
  RegState FinalDstState = RegState::Define | getDeadRegState(POutOp.isDead());
  RegState PInState = RegState::Implicit | getUndefRegState(PInOp.isUndef());

  if (Opc == IA64::PSEUDO_CMP_PAR_RR) {
    const MachineOperand &R2Op = MI.getOperand(2);
    const MachineOperand &R3Op = MI.getOperand(3);
    unsigned TargetOpc = static_cast<unsigned>(MI.getOperand(4).getImm());
    bool SameSrc = (R2Op.getReg() == R3Op.getReg());
    RegState R2State = getUndefRegState(R2Op.isUndef()) |
                       getKillRegState(R2Op.isKill() && !SameSrc);
    RegState R3State = getUndefRegState(R3Op.isUndef()) |
                       getKillRegState(R3Op.isKill() ||
                                       (SameSrc && R2Op.isKill()));
    BuildMI(MBB, MI, DL, TII.get(TargetOpc))
        .addReg(POutReg, FinalDstState)
        .addReg(IA64::P0, RegState::Define | RegState::Dead)
        .addReg(R2Op.getReg(), R2State)
        .addReg(R3Op.getReg(), R3State)
        .addReg(IA64::P0)
        .addReg(PInReg, PInState)
        .setMIFlags(MIFlags);
    return;
  }

  if (Opc == IA64::PSEUDO_CMP_PAR_IMM) {
    int64_t Imm8 = MI.getOperand(2).getImm();
    const MachineOperand &R3Op = MI.getOperand(3);
    unsigned TargetOpc = static_cast<unsigned>(MI.getOperand(4).getImm());
    RegState R3State =
        getUndefRegState(R3Op.isUndef()) | getKillRegState(R3Op.isKill());
    BuildMI(MBB, MI, DL, TII.get(TargetOpc))
        .addReg(POutReg, FinalDstState)
        .addReg(IA64::P0, RegState::Define | RegState::Dead)
        .addImm(Imm8)
        .addReg(R3Op.getReg(), R3State)
        .addReg(IA64::P0)
        .addReg(PInReg, PInState)
        .setMIFlags(MIFlags);
    return;
  }

  if (Opc == IA64::PSEUDO_CMP_PAR_Z) {
    const MachineOperand &R3Op = MI.getOperand(2);
    unsigned TargetOpc = static_cast<unsigned>(MI.getOperand(3).getImm());
    RegState R3State =
        getUndefRegState(R3Op.isUndef()) | getKillRegState(R3Op.isKill());
    BuildMI(MBB, MI, DL, TII.get(TargetOpc))
        .addReg(POutReg, FinalDstState)
        .addReg(IA64::P0, RegState::Define | RegState::Dead)
        .addReg(R3Op.getReg(), R3State)
        .addReg(IA64::P0)
        .addReg(PInReg, PInState)
        .setMIFlags(MIFlags);
    return;
  }

  assert(Opc == IA64::PSEUDO_TBIT_PAR && "Unexpected parallel compare pseudo");
  const MachineOperand &R3Op = MI.getOperand(2);
  int64_t Pos6 = MI.getOperand(3).getImm();
  unsigned TargetOpc = static_cast<unsigned>(MI.getOperand(4).getImm());
  RegState R3State =
      getUndefRegState(R3Op.isUndef()) | getKillRegState(R3Op.isKill());
  BuildMI(MBB, MI, DL, TII.get(TargetOpc))
      .addReg(POutReg, FinalDstState)
      .addReg(IA64::P0, RegState::Define | RegState::Dead)
      .addReg(R3Op.getReg(), R3State)
      .addImm(Pos6)
      .addReg(IA64::P0)
      .addReg(PInReg, PInState)
      .setMIFlags(MIFlags);
}

/// Attempt to obtain (or allocate into a dead scratch predicate p6..p15) a
/// provably mutually-exclusive complement predicate `pF` for `PredReg` from
/// its defining unconditional dual-complement compare in \p MBB so
/// PSEUDO_SELECT_{GR,FR} can emit zero-WAW-stop mutex co-issue moves.
static MCRegister findOrAllocateSelectComplementPred(
    MachineBasicBlock &MBB, MachineInstr &MI, MCRegister PredReg,
    const TargetRegisterInfo *TRI, bool &KillComp) {
  KillComp = false;
  if (PredReg < IA64::P1 || PredReg > IA64::P63)
    return MCRegister();

  // Scan backward in MBB for the defining instruction of PredReg.
  auto DefIt = MI.getIterator();
  MachineInstr *DefMI = nullptr;
  while (DefIt != MBB.begin()) {
    --DefIt;
    if (DefIt->isDebugInstr() || DefIt->isMetaInstruction())
      continue;
    if (IA64InstrInfo::instrClobbersPredReg(*DefIt, PredReg, TRI)) {
      DefMI = &*DefIt;
      break;
    }
  }
  if (!DefMI || !IA64InstrInfo::isDualComplementCompare(*DefMI))
    return MCRegister();

  MachineOperand &Op0 = DefMI->getOperand(0);
  MachineOperand &Op1 = DefMI->getOperand(1);
  if (!Op0.getReg().isPhysical() || !Op1.getReg().isPhysical())
    return MCRegister();

  MachineOperand *MainOp = nullptr;
  MachineOperand *OtherOp = nullptr;
  if (Op0.getReg() == PredReg) {
    MainOp = &Op0;
    OtherOp = &Op1;
  } else if (Op1.getReg() == PredReg) {
    MainOp = &Op1;
    OtherOp = &Op0;
  } else {
    return MCRegister();
  }
  if (MainOp->isDead())
    return MCRegister();

  auto isCleanBetweenDefAndMI = [&](MCRegister Cand, bool AllowReads) -> bool {
    if (!AllowReads && DefMI->readsRegister(Cand, TRI))
      return false;
    for (auto It = std::next(DefMI->getIterator()), End = MI.getIterator();
         It != End; ++It) {
      if (It->isDebugInstr() || It->isMetaInstruction())
        continue;
      if (IA64InstrInfo::instrClobbersPredReg(*It, Cand, TRI) ||
          It->killsRegister(Cand, TRI))
        return false;
      if (!AllowReads && It->readsRegister(Cand, TRI))
        return false;
    }
    return true;
  };

  MCRegister OtherReg = OtherOp->getReg().asMCReg();

  // Case 1: Complement predicate is already live and unmodified up to MI.
  if (OtherReg != IA64::P0 && OtherReg != PredReg && !OtherOp->isDead()) {
    if (isCleanBetweenDefAndMI(OtherReg, /*AllowReads=*/true))
      return OtherReg;
    return MCRegister();
  }

  // Case 2: Complement output is dead or p0; allocate a dead scratch predicate
  // in P6..P15 (or reuse OtherReg if dead) that is not live after MI.
  const MachineRegisterInfo &MRI = MBB.getParent()->getRegInfo();
  if (!MRI.tracksLiveness())
    return MCRegister();

  LivePhysRegs LiveAfterMI(*TRI);
  LiveAfterMI.addLiveOuts(MBB);
  for (auto BackIt = MBB.rbegin(), BackEnd = MBB.rend(); BackIt != BackEnd;
       ++BackIt) {
    if (&*BackIt == &MI)
      break;
    LiveAfterMI.stepBackward(*BackIt);
  }

  // Prefer reusing dead OtherReg if non-reserved and dead after MI.
  if (OtherReg != IA64::P0 && OtherReg != PredReg && OtherOp->isDead() &&
      !MRI.isReserved(OtherReg) && !LiveAfterMI.contains(OtherReg) &&
      isCleanBetweenDefAndMI(OtherReg, /*AllowReads=*/false)) {
    OtherOp->setIsDead(false);
    KillComp = true;
    return OtherReg;
  }

  // Otherwise pick a clean caller-saved scratch predicate in P6..P15.
  for (unsigned P = IA64::P6; P <= IA64::P15; ++P) {
    MCRegister Cand(P);
    if (Cand == PredReg)
      continue;
    if (!LiveAfterMI.available(MRI, Cand))
      continue;
    if (!isCleanBetweenDefAndMI(Cand, /*AllowReads=*/false))
      continue;
    OtherOp->setReg(Cand);
    OtherOp->setIsDead(false);
    OtherOp->setIsRenamable(false);
    KillComp = true;
    return Cand;
  }

  return MCRegister();
}

static void expandSelectGR(MachineBasicBlock &MBB, MachineInstr &MI,
                           const TargetInstrInfo &TII,
                           const TargetRegisterInfo *TRI) {
  DebugLoc DL = MI.getDebugLoc();
  uint32_t MIFlags = MI.getFlags();
  const MachineOperand &DstOp = MI.getOperand(0);
  const MachineOperand &PredOp = MI.getOperand(1);
  const MachineOperand &TrueOp = MI.getOperand(2);
  const MachineOperand &FalseOp = MI.getOperand(3);
  Register DstReg = DstOp.getReg();
  Register PredReg = PredOp.getReg();
  Register TrueReg = TrueOp.getReg();
  Register FalseReg = FalseOp.getReg();
  RegState FinalDstState = RegState::Define | getDeadRegState(DstOp.isDead());

  if (TrueReg == FalseReg) {
    if (DstReg != FalseReg) {
      BuildMI(MBB, MI, DL, TII.get(IA64::ADDS))
          .addReg(DstReg, FinalDstState)
          .addImm(0)
          .addReg(FalseReg,
                  getKillRegState(FalseOp.isKill() || TrueOp.isKill()) |
                      getUndefRegState(FalseOp.isUndef() && TrueOp.isUndef()))
          .addReg(IA64::P0)
          .setMIFlags(MIFlags);
    }
    return;
  }
  assert(DstReg != TrueReg &&
         "PSEUDO_SELECT_GR dst must not alias true value (earlyclobber)");

  if (DstReg != FalseReg) {
    bool KillComp = false;
    MCRegister CompPred;
    if (!PredOp.isUndef() && PredReg.isPhysical())
      CompPred = findOrAllocateSelectComplementPred(MBB, MI, PredReg.asMCReg(),
                                                    TRI, KillComp);
    MCRegister FalsePred = CompPred ? CompPred : MCRegister(IA64::P0);
    BuildMI(MBB, MI, DL, TII.get(IA64::ADDS))
        .addReg(DstReg, RegState::Define)
        .addImm(0)
        .addReg(FalseReg, getKillRegState(FalseOp.isKill()) |
                              getUndefRegState(FalseOp.isUndef()))
        .addReg(FalsePred, getKillRegState(KillComp))
        .setMIFlags(MIFlags);
  }
  BuildMI(MBB, MI, DL, TII.get(IA64::ADDS))
      .addReg(DstReg, FinalDstState)
      .addImm(0)
      .addReg(TrueReg, getKillRegState(TrueOp.isKill()) |
                           getUndefRegState(TrueOp.isUndef()))
      .addReg(PredReg, getKillRegState(PredOp.isKill()) |
                           getUndefRegState(PredOp.isUndef()))
      .addReg(DstReg, RegState::Implicit)
      .setMIFlags(MIFlags);
}

static void expandSelectFR(MachineBasicBlock &MBB, MachineInstr &MI,
                           const TargetInstrInfo &TII,
                           const TargetRegisterInfo *TRI) {
  DebugLoc DL = MI.getDebugLoc();
  uint32_t MIFlags = MI.getFlags();
  const MachineOperand &DstOp = MI.getOperand(0);
  const MachineOperand &PredOp = MI.getOperand(1);
  const MachineOperand &TrueOp = MI.getOperand(2);
  const MachineOperand &FalseOp = MI.getOperand(3);
  Register DstReg = DstOp.getReg();
  Register PredReg = PredOp.getReg();
  Register TrueReg = TrueOp.getReg();
  Register FalseReg = FalseOp.getReg();
  RegState FinalDstState = RegState::Define | getDeadRegState(DstOp.isDead());

  if (TrueReg == FalseReg) {
    if (DstReg != FalseReg) {
      RegState FUndef = getUndefRegState(FalseOp.isUndef() && TrueOp.isUndef());
      BuildMI(MBB, MI, DL, TII.get(IA64::FMERGE_S))
          .addReg(DstReg, FinalDstState)
          .addReg(FalseReg, FUndef)
          .addReg(FalseReg,
                  FUndef | getKillRegState(FalseOp.isKill() || TrueOp.isKill()))
          .addReg(IA64::P0)
          .setMIFlags(MIFlags);
    }
    return;
  }
  assert(DstReg != TrueReg &&
         "PSEUDO_SELECT_FR dst must not alias true value (earlyclobber)");

  if (DstReg != FalseReg) {
    bool KillComp = false;
    MCRegister CompPred;
    if (!PredOp.isUndef() && PredReg.isPhysical())
      CompPred = findOrAllocateSelectComplementPred(MBB, MI, PredReg.asMCReg(),
                                                    TRI, KillComp);
    MCRegister FalsePred = CompPred ? CompPred : MCRegister(IA64::P0);
    RegState FUndef = getUndefRegState(FalseOp.isUndef());
    BuildMI(MBB, MI, DL, TII.get(IA64::FMERGE_S))
        .addReg(DstReg, RegState::Define)
        .addReg(FalseReg, FUndef)
        .addReg(FalseReg, FUndef | getKillRegState(FalseOp.isKill()))
        .addReg(FalsePred, getKillRegState(KillComp))
        .setMIFlags(MIFlags);
  }
  RegState TUndef = getUndefRegState(TrueOp.isUndef());
  BuildMI(MBB, MI, DL, TII.get(IA64::FMERGE_S))
      .addReg(DstReg, FinalDstState)
      .addReg(TrueReg, TUndef)
      .addReg(TrueReg, TUndef | getKillRegState(TrueOp.isKill()))
      .addReg(PredReg, getKillRegState(PredOp.isKill()) |
                           getUndefRegState(PredOp.isUndef()))
      .addReg(DstReg, RegState::Implicit)
      .setMIFlags(MIFlags);
}

/// Expand PSEUDO_FDIV_S / PSEUDO_FDIV_D using exact IEEE-754 frcpa.s0 +
/// predicated (p6) Newton-Raphson in sf1 + final IEEE-rounded fma.{s,d}.s0.
static void expandFDiv(MachineBasicBlock &MBB, MachineInstr &MI,
                       const TargetInstrInfo &TII, bool IsDouble) {
  DebugLoc DL = MI.getDebugLoc();
  uint32_t MIFlags = MI.getFlags();
  const MachineOperand &DstOp = MI.getOperand(0);
  Register Dst = DstOp.getReg();
  RegState FinalDstState = RegState::Define | getDeadRegState(DstOp.isDead());
  const MachineOperand &AOp = MI.getOperand(1);
  const MachineOperand &BOp = MI.getOperand(2);
  Register A = AOp.getReg();
  Register B = BOp.getReg();
  RegState AUndef = getUndefRegState(AOp.isUndef());
  RegState BUndef = getUndefRegState(BOp.isUndef());

  auto Scratch = pickFPScratchRegs({Dst, A, B}, 4);
  MCRegister E = Scratch[0];
  MCRegister Q = Scratch[1];
  MCRegister Y = Scratch[2];
  MCRegister R = Scratch[3];

  // frcpa.s0 computes either an 8.8-bit reciprocal y0 in Dst (p6=1) or the
  // exact IEEE-754 special-case quotient (0, Inf, NaN, x/0) in Dst (p6=0).
  BuildMI(MBB, MI, DL, TII.get(IA64::FRCPA_S0), Dst)
      .addReg(IA64::P6, RegState::Define)
      .addReg(A, AUndef)
      .addReg(B, BUndef)
      .addReg(IA64::P0)
      .setMIFlags(MIFlags);

  // (p6) e0 = 1 - b * y0   (|e0| < 2^-8.8)
  BuildMI(MBB, MI, DL, TII.get(IA64::FNMA_S1), E)
      .addReg(B, BUndef)
      .addReg(Dst)
      .addReg(IA64::F1)
      .addReg(IA64::P6)
      .setMIFlags(MIFlags);
  // (p6) y1 = y0 + e0 * y0   (17.6 bits)
  BuildMI(MBB, MI, DL, TII.get(IA64::FMA_S1), Y)
      .addReg(E)
      .addReg(Dst)
      .addReg(Dst)
      .addReg(IA64::P6)
      .setMIFlags(MIFlags);
  // (p6) e1 = e0 * e0        (< 2^-17.6)
  BuildMI(MBB, MI, DL, TII.get(IA64::FMA_S1), E)
      .addReg(E)
      .addReg(E)
      .addReg(IA64::F0)
      .addReg(IA64::P6)
      .setMIFlags(MIFlags);
  // (p6) y2 = y1 + e1 * y1   (35.2 bits)
  BuildMI(MBB, MI, DL, TII.get(IA64::FMA_S1), Y)
      .addReg(E)
      .addReg(Y)
      .addReg(Y)
      .addReg(IA64::P6)
      .setMIFlags(MIFlags);

  if (IsDouble) {
    // (p6) e2 = e1 * e1        (< 2^-35.2)
    BuildMI(MBB, MI, DL, TII.get(IA64::FMA_S1), E)
        .addReg(E)
        .addReg(E)
        .addReg(IA64::F0)
        .addReg(IA64::P6)
        .setMIFlags(MIFlags);
    // (p6) y3 = y2 + e2 * y2   (~63 bits)
    BuildMI(MBB, MI, DL, TII.get(IA64::FMA_S1), Y)
        .addReg(E)
        .addReg(Y)
        .addReg(Y)
        .addReg(IA64::P6)
        .setMIFlags(MIFlags);
    // (p6) e3 = 1 - b * y3     (< 2^-63)
    BuildMI(MBB, MI, DL, TII.get(IA64::FNMA_S1), R)
        .addReg(B, BUndef)
        .addReg(Y)
        .addReg(IA64::F1)
        .addReg(IA64::P6)
        .setMIFlags(MIFlags);
    // (p6) y4 = y3 + e3 * y3   (full 64-bit reciprocal)
    BuildMI(MBB, MI, DL, TII.get(IA64::FMA_S1), Y)
        .addReg(R)
        .addReg(Y)
        .addReg(Y)
        .addReg(IA64::P6)
        .setMIFlags(MIFlags);
  }

  // (p6) q = rn_{s,d}(a * y) in sf1 so exact quotients have r == 0 (no
  // spurious FE_INEXACT in sf0 per Markstein's theorem).
  BuildMI(MBB, MI, DL, TII.get(IsDouble ? IA64::FMA_D_S1 : IA64::FMA_S_S1), Q)
      .addReg(A, AUndef)
      .addReg(Y)
      .addReg(IA64::F0)
      .addReg(IA64::P6)
      .setMIFlags(MIFlags);
  // (p6) r = a - b * q       (exact residual)
  BuildMI(MBB, MI, DL, TII.get(IA64::FNMA_S1), R)
      .addReg(B, BUndef)
      .addReg(Q)
      .addReg(A, AUndef)
      .addReg(IA64::P6)
      .setMIFlags(MIFlags);
  // (p6) dst = rn_{s,d}(q + r * y) in sf0 (exact IEEE-754 rounding & flags)
  BuildMI(MBB, MI, DL, TII.get(IsDouble ? IA64::FMA_D_S0 : IA64::FMA_S_S0))
      .addReg(Dst, FinalDstState)
      .addReg(R)
      .addReg(Y)
      .addReg(Q)
      .addReg(IA64::P6)
      .addReg(Dst, RegState::Implicit)
      .setMIFlags(MIFlags);
}

/// Expand PSEUDO_FSQRT_S / PSEUDO_FSQRT_D using exact IEEE-754 frsqrta.s0 +
/// predicated (p6) Goldschmidt/Markstein Newton-Raphson in sf1 + fma.{s,d}.s0.
static void expandFSqrt(MachineBasicBlock &MBB, MachineInstr &MI,
                        const TargetInstrInfo &TII, bool IsDouble) {
  DebugLoc DL = MI.getDebugLoc();
  uint32_t MIFlags = MI.getFlags();
  const MachineOperand &DstOp = MI.getOperand(0);
  Register Dst = DstOp.getReg();
  RegState FinalDstState = RegState::Define | getDeadRegState(DstOp.isDead());
  const MachineOperand &AOp = MI.getOperand(1);
  Register A = AOp.getReg();
  RegState AUndef = getUndefRegState(AOp.isUndef());

  auto Scratch = pickFPScratchRegs({Dst, A}, 4);
  MCRegister S = Scratch[0];
  MCRegister H = Scratch[1];
  MCRegister D = Scratch[2];
  MCRegister Half = Scratch[3];

  // frsqrta.s0 computes y0 ~= 1/sqrt(a) in Dst (p6=1) or the exact IEEE-754
  // special-case result (+0, -0, +Inf, NaN, negative->NaN) in Dst (p6=0).
  BuildMI(MBB, MI, DL, TII.get(IA64::FRSQRTA_S0), Dst)
      .addReg(IA64::P6, RegState::Define)
      .addReg(A, AUndef)
      .addReg(IA64::P0)
      .setMIFlags(MIFlags);

  // Materialize exact +0.5 in Half using 2 instructions (register-format
  // exponent bias is 0xFFFF, so 0xFFFE = -1 and setf.exp sets sig = 1.0):
  //   addl r14 = 0xfffe, r0 ;; setf.exp Half = r14
  // Unconditional execution lets addl/setf.exp overlap frsqrta.s0 latency and
  // keeps R14/Half unconditionally defined (both are in PSEUDO_FSQRT_* Defs).
  BuildMI(MBB, MI, DL, TII.get(IA64::ADDL), IA64::R14)
      .addImm(0xFFFE)
      .addReg(IA64::R0)
      .addReg(IA64::P0)
      .setMIFlags(MIFlags);
  BuildMI(MBB, MI, DL, TII.get(IA64::SETF_EXP), Half)
      .addReg(IA64::R14, RegState::Kill)
      .addReg(IA64::P0)
      .setMIFlags(MIFlags);

  // S0 = a * y0 (~sqrt(a)), H0 = 0.5 * y0 (~1 / (2 * sqrt(a)))
  BuildMI(MBB, MI, DL, TII.get(IA64::FMA_S1), S)
      .addReg(A, AUndef)
      .addReg(Dst)
      .addReg(IA64::F0)
      .addReg(IA64::P6)
      .setMIFlags(MIFlags);
  BuildMI(MBB, MI, DL, TII.get(IA64::FMA_S1), H)
      .addReg(Half)
      .addReg(Dst)
      .addReg(IA64::F0)
      .addReg(IA64::P6)
      .setMIFlags(MIFlags);

  // Goldschmidt iterations: d = 0.5 - S*H; S += d*S; H += d*H.
  // 2 iterations reach ~34 bits (sufficient for single); 3 reach ~64 bits.
  unsigned NumIters = IsDouble ? 3 : 2;
  for (unsigned Iter = 0; Iter < NumIters; ++Iter) {
    BuildMI(MBB, MI, DL, TII.get(IA64::FNMA_S1), D)
        .addReg(S)
        .addReg(H)
        .addReg(Half)
        .addReg(IA64::P6)
        .setMIFlags(MIFlags);
    BuildMI(MBB, MI, DL, TII.get(IA64::FMA_S1), S)
        .addReg(D)
        .addReg(S)
        .addReg(S)
        .addReg(IA64::P6)
        .setMIFlags(MIFlags);
    BuildMI(MBB, MI, DL, TII.get(IA64::FMA_S1), H)
        .addReg(D)
        .addReg(H)
        .addReg(H)
        .addReg(IA64::P6)
        .setMIFlags(MIFlags);
  }

  // Round S to target precision in sf1 so exact squares yield r == 0 (avoiding
  // spurious FE_INEXACT), then finish with exact-rounding fma.{s,d}.s0.
  BuildMI(MBB, MI, DL, TII.get(IsDouble ? IA64::FMA_D_S1 : IA64::FMA_S_S1), S)
      .addReg(S)
      .addReg(IA64::F1)
      .addReg(IA64::F0)
      .addReg(IA64::P6)
      .setMIFlags(MIFlags);
  BuildMI(MBB, MI, DL, TII.get(IA64::FNMA_S1), D)
      .addReg(S)
      .addReg(S)
      .addReg(A, AUndef)
      .addReg(IA64::P6)
      .setMIFlags(MIFlags);
  BuildMI(MBB, MI, DL, TII.get(IsDouble ? IA64::FMA_D_S0 : IA64::FMA_S_S0))
      .addReg(Dst, FinalDstState)
      .addReg(D)
      .addReg(H)
      .addReg(S)
      .addReg(IA64::P6)
      .addReg(Dst, RegState::Implicit)
      .setMIFlags(MIFlags);
}

/// Expand PSEUDO_DIV_CORE32 into the Intel Itanium SDM Vol. 3 minimum-latency
/// 32-bit integer division Newton-Raphson core (1 frcpa.s1, 1 fnma.s1,
/// 4 fma.s1 with 2^-34 bias in FEps) plus zero-divisor trap ((p15) break.m 1).
/// Runs pre-PostMachineScheduler so FMAC pairs dual-issue across F0/F1.
static void expandDivCore32(MachineBasicBlock &MBB, MachineInstr &MI,
                            const TargetInstrInfo &TII) {
  DebugLoc DL = MI.getDebugLoc();
  uint32_t MIFlags = MI.getFlags();
  const MachineOperand &DstOp = MI.getOperand(0);
  const MachineOperand &FAOp = MI.getOperand(1);
  const MachineOperand &FBOp = MI.getOperand(2);
  const MachineOperand &FEpsOp = MI.getOperand(3);
  const MachineOperand &RHSOp = MI.getOperand(4);
  Register Dst = DstOp.getReg();
  Register FA = FAOp.getReg();
  Register FB = FBOp.getReg();
  Register FEps = FEpsOp.getReg();
  Register RHS = RHSOp.getReg();
  RegState FinalDstState = RegState::Define | getDeadRegState(DstOp.isDead());
  RegState FAUndef = getUndefRegState(FAOp.isUndef());
  RegState FBUndef = getUndefRegState(FBOp.isUndef());
  RegState FEpsUndef = getUndefRegState(FEpsOp.isUndef());
  RegState RHSUndef = getUndefRegState(RHSOp.isUndef());

  assert(Dst != FA && Dst != FB && Dst != FEps &&
         "PSEUDO_DIV_CORE32 dst must be earlyclobber");

  auto Scratch = pickFPScratchRegs({Dst, FA, FB, FEps}, 2);
  MCRegister FE = Scratch[0];
  MCRegister FQ = Scratch[1];

  // Zero-divisor trap: (p15) break.m 1.
  BuildMI(MBB, MI, DL, TII.get(IA64::CMP_EQ))
      .addReg(IA64::P15, RegState::Define)
      .addReg(IA64::P0, RegState::Define | RegState::Dead)
      .addReg(IA64::R0)
      .addReg(RHS, RHSUndef)
      .addReg(IA64::P0)
      .setMIFlags(MIFlags);
  BuildMI(MBB, MI, DL, TII.get(IA64::BREAK_M))
      .addImm(1)
      .addReg(IA64::P15, RegState::Kill)
      .setMIFlags(MIFlags);

  // frcpa.s1 sets Dst = 0.0 (p6=0) when a == 0, or y0 ~= 1/b (p6=1).
  BuildMI(MBB, MI, DL, TII.get(IA64::FRCPA_S1), Dst)
      .addReg(IA64::P6, RegState::Define)
      .addReg(FA, FAUndef)
      .addReg(FB, FBUndef)
      .addReg(IA64::P0)
      .setMIFlags(MIFlags);

  // (p6) e0 = 1 - b * y0 ; (p6) q0 = a * y0  (dual-issued FMAC pair)
  BuildMI(MBB, MI, DL, TII.get(IA64::FNMA_S1), FE)
      .addReg(FB, FBUndef)
      .addReg(Dst)
      .addReg(IA64::F1)
      .addReg(IA64::P6)
      .setMIFlags(MIFlags);
  BuildMI(MBB, MI, DL, TII.get(IA64::FMA_S1), FQ)
      .addReg(FA, FAUndef)
      .addReg(Dst)
      .addReg(IA64::F0)
      .addReg(IA64::P6)
      .setMIFlags(MIFlags);

  // (p6) q1 = q0 + e0 * q0 ; (p6) e1 = e0 * e0 + 2^-34  (dual-issued pair)
  BuildMI(MBB, MI, DL, TII.get(IA64::FMA_S1), FQ)
      .addReg(FE)
      .addReg(FQ)
      .addReg(FQ)
      .addReg(IA64::P6)
      .setMIFlags(MIFlags);
  BuildMI(MBB, MI, DL, TII.get(IA64::FMA_S1), FE)
      .addReg(FE)
      .addReg(FE)
      .addReg(FEps, FEpsUndef)
      .addReg(IA64::P6)
      .setMIFlags(MIFlags);

  // (p6) q2 = q1 + e1 * q1  (implicit Dst preserves 0.0 when p6 == 0)
  BuildMI(MBB, MI, DL, TII.get(IA64::FMA_S1))
      .addReg(Dst, FinalDstState)
      .addReg(FE, RegState::Kill)
      .addReg(FQ)
      .addReg(FQ, RegState::Kill)
      .addReg(IA64::P6, RegState::Kill)
      .addReg(Dst, RegState::Implicit)
      .setMIFlags(MIFlags);
}

/// Expand PSEUDO_DIV_CORE64 into the Markstein / Intel SDM Vol. 3 parallel
/// quotient+reciprocal 64-bit integer division Newton-Raphson core
/// (1 frcpa.s1, 2 fnma.s1, 7 fma.s1 — 3 dual-issued FMAC pairs) plus
/// zero-divisor trap ((p15) break.m 1).
static void expandDivCore64(MachineBasicBlock &MBB, MachineInstr &MI,
                            const TargetInstrInfo &TII) {
  DebugLoc DL = MI.getDebugLoc();
  uint32_t MIFlags = MI.getFlags();
  const MachineOperand &DstOp = MI.getOperand(0);
  const MachineOperand &FAOp = MI.getOperand(1);
  const MachineOperand &FBOp = MI.getOperand(2);
  const MachineOperand &RHSOp = MI.getOperand(3);
  Register Dst = DstOp.getReg();
  Register FA = FAOp.getReg();
  Register FB = FBOp.getReg();
  Register RHS = RHSOp.getReg();
  RegState FinalDstState = RegState::Define | getDeadRegState(DstOp.isDead());
  RegState FAUndef = getUndefRegState(FAOp.isUndef());
  RegState FBUndef = getUndefRegState(FBOp.isUndef());
  RegState RHSUndef = getUndefRegState(RHSOp.isUndef());

  assert(Dst != FA && Dst != FB &&
         "PSEUDO_DIV_CORE64 dst must be earlyclobber");

  auto Scratch = pickFPScratchRegs({Dst, FA, FB}, 3);
  MCRegister FE = Scratch[0];
  MCRegister FQ = Scratch[1];
  MCRegister FT = Scratch[2];

  // Zero-divisor trap: (p15) break.m 1.
  BuildMI(MBB, MI, DL, TII.get(IA64::CMP_EQ))
      .addReg(IA64::P15, RegState::Define)
      .addReg(IA64::P0, RegState::Define | RegState::Dead)
      .addReg(IA64::R0)
      .addReg(RHS, RHSUndef)
      .addReg(IA64::P0)
      .setMIFlags(MIFlags);
  BuildMI(MBB, MI, DL, TII.get(IA64::BREAK_M))
      .addImm(1)
      .addReg(IA64::P15, RegState::Kill)
      .setMIFlags(MIFlags);

  // frcpa.s1 sets Dst = 0.0 (p6=0) when a == 0, or y0 ~= 1/b (p6=1).
  BuildMI(MBB, MI, DL, TII.get(IA64::FRCPA_S1), Dst)
      .addReg(IA64::P6, RegState::Define)
      .addReg(FA, FAUndef)
      .addReg(FB, FBUndef)
      .addReg(IA64::P0)
      .setMIFlags(MIFlags);

  // (p6) e0 = 1 - b * y0 ; (p6) q0 = a * y0  (dual-issued pair 1)
  BuildMI(MBB, MI, DL, TII.get(IA64::FNMA_S1), FE)
      .addReg(FB, FBUndef)
      .addReg(Dst)
      .addReg(IA64::F1)
      .addReg(IA64::P6)
      .setMIFlags(MIFlags);
  BuildMI(MBB, MI, DL, TII.get(IA64::FMA_S1), FQ)
      .addReg(FA, FAUndef)
      .addReg(Dst)
      .addReg(IA64::F0)
      .addReg(IA64::P6)
      .setMIFlags(MIFlags);

  // (p6) q1 = q0 + e0 * q0 ; (p6) e1 = e0 * e0  (dual-issued pair 2)
  BuildMI(MBB, MI, DL, TII.get(IA64::FMA_S1), FQ)
      .addReg(FE)
      .addReg(FQ)
      .addReg(FQ)
      .addReg(IA64::P6)
      .setMIFlags(MIFlags);
  BuildMI(MBB, MI, DL, TII.get(IA64::FMA_S1), FT)
      .addReg(FE)
      .addReg(FE)
      .addReg(IA64::F0)
      .addReg(IA64::P6)
      .setMIFlags(MIFlags);

  // (p6) y1 = y0 + e0 * y0
  BuildMI(MBB, MI, DL, TII.get(IA64::FMA_S1), Dst)
      .addReg(FE, RegState::Kill)
      .addReg(Dst)
      .addReg(Dst)
      .addReg(IA64::P6)
      .setMIFlags(MIFlags);

  // (p6) q2 = q1 + e1 * q1 ; (p6) y2 = y1 + e1 * y1  (dual-issued pair 3)
  BuildMI(MBB, MI, DL, TII.get(IA64::FMA_S1), FQ)
      .addReg(FT)
      .addReg(FQ)
      .addReg(FQ)
      .addReg(IA64::P6)
      .setMIFlags(MIFlags);
  BuildMI(MBB, MI, DL, TII.get(IA64::FMA_S1), Dst)
      .addReg(FT, RegState::Kill)
      .addReg(Dst)
      .addReg(Dst)
      .addReg(IA64::P6)
      .setMIFlags(MIFlags);

  // (p6) r2 = a - b * q2
  BuildMI(MBB, MI, DL, TII.get(IA64::FNMA_S1), FT)
      .addReg(FB, FBUndef)
      .addReg(FQ)
      .addReg(FA, FAUndef)
      .addReg(IA64::P6)
      .setMIFlags(MIFlags);

  // (p6) q3 = q2 + r2 * y2  (reads Dst explicitly, preserves 0.0 when p6 == 0)
  BuildMI(MBB, MI, DL, TII.get(IA64::FMA_S1))
      .addReg(Dst, FinalDstState)
      .addReg(FT, RegState::Kill)
      .addReg(Dst)
      .addReg(FQ, RegState::Kill)
      .addReg(IA64::P6, RegState::Kill)
      .setMIFlags(MIFlags);
}

/// Expand PSEUDO_{S,U}{DIV,REM}64 via exact 64-bit FP Newton-Raphson in sf1
/// with zero-divisor trap ((p15) break.m 1).
static void expandIntDivRem64(MachineBasicBlock &MBB, MachineInstr &MI,
                              const TargetInstrInfo &TII, bool IsSigned,
                              bool IsRem) {
  DebugLoc DL = MI.getDebugLoc();
  uint32_t MIFlags = MI.getFlags();
  Register Dst = MI.getOperand(0).getReg();
  const MachineOperand &LHSOp = MI.getOperand(1);
  const MachineOperand &RHSOp = MI.getOperand(2);
  Register LHS = LHSOp.getReg();
  Register RHS = RHSOp.getReg();
  RegState LHSUndef = getUndefRegState(LHSOp.isUndef());
  RegState RHSUndef = getUndefRegState(RHSOp.isUndef());

  assert(Dst != LHS && Dst != RHS && "Integer div/rem dst must be earlyclobber");

  // Trap on zero divisor: (p15) break.m 1 (STATUS_INTEGER_DIVIDE_BY_ZERO / SIGFPE).
  BuildMI(MBB, MI, DL, TII.get(IA64::CMP_EQ))
      .addReg(IA64::P15, RegState::Define)
      .addReg(IA64::P0, RegState::Define | RegState::Dead)
      .addReg(IA64::R0)
      .addReg(RHS, RHSUndef)
      .addReg(IA64::P0)
      .setMIFlags(MIFlags);
  BuildMI(MBB, MI, DL, TII.get(IA64::BREAK_M))
      .addImm(1)
      .addReg(IA64::P15)
      .setMIFlags(MIFlags);

  // Scratch FR assignment (all 6 registers are in the pseudo's Defs list).
  const MCRegister FA = IA64::F6;
  const MCRegister FB = IA64::F7;
  const MCRegister FY = IA64::F12;
  const MCRegister FE = IA64::F13;
  const MCRegister FQ = IA64::F14;
  const MCRegister FR = IA64::F15;

  // Convert 64-bit integer operands to exact 82-bit extended FP values.
  BuildMI(MBB, MI, DL, TII.get(IA64::SETF_SIG), FA)
      .addReg(LHS, LHSUndef)
      .addReg(IA64::P0)
      .setMIFlags(MIFlags);
  BuildMI(MBB, MI, DL, TII.get(IA64::SETF_SIG), FB)
      .addReg(RHS, RHSUndef)
      .addReg(IA64::P0)
      .setMIFlags(MIFlags);

  if (IsSigned) {
    BuildMI(MBB, MI, DL, TII.get(IA64::FCVT_XF), FA)
        .addReg(FA)
        .addReg(IA64::P0)
        .setMIFlags(MIFlags);
    BuildMI(MBB, MI, DL, TII.get(IA64::FCVT_XF), FB)
        .addReg(FB)
        .addReg(IA64::P0)
        .setMIFlags(MIFlags);
  } else {
    // fcvt.xuf.s1 = fma.s1 f, f1, f0 (exact unsigned 64-bit -> 82-bit FP).
    BuildMI(MBB, MI, DL, TII.get(IA64::FMA_S1), FA)
        .addReg(FA)
        .addReg(IA64::F1)
        .addReg(IA64::F0)
        .addReg(IA64::P0)
        .setMIFlags(MIFlags);
    BuildMI(MBB, MI, DL, TII.get(IA64::FMA_S1), FB)
        .addReg(FB)
        .addReg(IA64::F1)
        .addReg(IA64::F0)
        .addReg(IA64::P0)
        .setMIFlags(MIFlags);
  }

  // frcpa.s1 puts 0.0 in FQ (p6=0) when LHS == 0, or y0 ~= 1/b in FQ (p6=1).
  BuildMI(MBB, MI, DL, TII.get(IA64::FRCPA_S1), FQ)
      .addReg(IA64::P6, RegState::Define)
      .addReg(FA)
      .addReg(FB)
      .addReg(IA64::P0)
      .setMIFlags(MIFlags);

  // Refine reciprocal y0 -> y4 to full 64-bit significand precision in sf1.
  BuildMI(MBB, MI, DL, TII.get(IA64::FNMA_S1), FE)
      .addReg(FB)
      .addReg(FQ)
      .addReg(IA64::F1)
      .addReg(IA64::P6)
      .setMIFlags(MIFlags);
  BuildMI(MBB, MI, DL, TII.get(IA64::FMA_S1), FY)
      .addReg(FE)
      .addReg(FQ)
      .addReg(FQ)
      .addReg(IA64::P6)
      .setMIFlags(MIFlags);
  BuildMI(MBB, MI, DL, TII.get(IA64::FMA_S1), FE)
      .addReg(FE)
      .addReg(FE)
      .addReg(IA64::F0)
      .addReg(IA64::P6)
      .setMIFlags(MIFlags);
  BuildMI(MBB, MI, DL, TII.get(IA64::FMA_S1), FY)
      .addReg(FE)
      .addReg(FY)
      .addReg(FY)
      .addReg(IA64::P6)
      .setMIFlags(MIFlags);
  BuildMI(MBB, MI, DL, TII.get(IA64::FMA_S1), FE)
      .addReg(FE)
      .addReg(FE)
      .addReg(IA64::F0)
      .addReg(IA64::P6)
      .setMIFlags(MIFlags);
  BuildMI(MBB, MI, DL, TII.get(IA64::FMA_S1), FY)
      .addReg(FE)
      .addReg(FY)
      .addReg(FY)
      .addReg(IA64::P6)
      .setMIFlags(MIFlags);
  BuildMI(MBB, MI, DL, TII.get(IA64::FNMA_S1), FR)
      .addReg(FB)
      .addReg(FY)
      .addReg(IA64::F1)
      .addReg(IA64::P6)
      .setMIFlags(MIFlags);
  BuildMI(MBB, MI, DL, TII.get(IA64::FMA_S1), FY)
      .addReg(FR)
      .addReg(FY)
      .addReg(FY)
      .addReg(IA64::P6)
      .setMIFlags(MIFlags);

  // q0 = a * y4; r0 = a - b * q0; q1 = rn_64(q0 + r0 * y4).
  BuildMI(MBB, MI, DL, TII.get(IA64::FMA_S1), FQ)
      .addReg(FA)
      .addReg(FY)
      .addReg(IA64::F0)
      .addReg(IA64::P6)
      .addReg(FQ, RegState::Implicit)
      .setMIFlags(MIFlags);
  BuildMI(MBB, MI, DL, TII.get(IA64::FNMA_S1), FR)
      .addReg(FB)
      .addReg(FQ)
      .addReg(FA)
      .addReg(IA64::P6)
      .setMIFlags(MIFlags);
  BuildMI(MBB, MI, DL, TII.get(IA64::FMA_S1), FQ)
      .addReg(FR)
      .addReg(FY)
      .addReg(FQ)
      .addReg(IA64::P6)
      .addReg(FQ, RegState::Implicit)
      .setMIFlags(MIFlags);

  // Truncate toward zero into 64-bit integer significand.
  BuildMI(MBB, MI, DL,
          TII.get(IsSigned ? IA64::FCVT_FX_TRUNC_S1 : IA64::FCVT_FXU_TRUNC_S1),
          FQ)
      .addReg(FQ)
      .addReg(IA64::P0)
      .setMIFlags(MIFlags);

  if (!IsRem) {
    BuildMI(MBB, MI, DL, TII.get(IA64::GETF_SIG), Dst)
        .addReg(FQ)
        .addReg(IA64::P0)
        .setMIFlags(MIFlags);
    return;
  }

  // Exact remainder: rem = lhs - (q * rhs) using low 64-bit xma.l.
  BuildMI(MBB, MI, DL, TII.get(IA64::SETF_SIG), FB)
      .addReg(RHS, RHSUndef)
      .addReg(IA64::P0)
      .setMIFlags(MIFlags);
  BuildMI(MBB, MI, DL, TII.get(IA64::XMA_L), FQ)
      .addReg(FQ)
      .addReg(FB)
      .addReg(IA64::F0)
      .addReg(IA64::P0)
      .setMIFlags(MIFlags);
  BuildMI(MBB, MI, DL, TII.get(IA64::GETF_SIG), Dst)
      .addReg(FQ)
      .addReg(IA64::P0)
      .setMIFlags(MIFlags);
  BuildMI(MBB, MI, DL, TII.get(IA64::SUB), Dst)
      .addReg(LHS, LHSUndef)
      .addReg(Dst)
      .addReg(IA64::P0)
      .setMIFlags(MIFlags);
}

/// Expand PSEUDO_COPY_BR (BR -> BR copy) through a dead volatile static GR,
/// falling back to a 16-byte downward stack save/restore when all volatile
/// static GRs are live or reserved.
static void expandCopyBR(MachineBasicBlock &MBB, MachineInstr &MI,
                         const TargetInstrInfo &TII,
                         const TargetRegisterInfo *TRI) {
  DebugLoc DL = MI.getDebugLoc();
  uint32_t MIFlags = MI.getFlags();
  const MachineOperand &DstOp = MI.getOperand(0);
  const MachineOperand &SrcOp = MI.getOperand(1);
  Register DstReg = DstOp.getReg();
  Register SrcReg = SrcOp.getReg();
  if (DstReg == SrcReg)
    return;

  RegState DstState = RegState::Define |
                      getRenamableRegState(DstOp.isRenamable()) |
                      getDeadRegState(DstOp.isDead());
  RegState SrcState = getKillRegState(SrcOp.isKill()) |
                      getUndefRegState(SrcOp.isUndef()) |
                      getRenamableRegState(SrcOp.isRenamable());

  static constexpr MCRegister VolatileGRs[] = {
      IA64::R14, IA64::R15, IA64::R16, IA64::R17, IA64::R18, IA64::R19,
      IA64::R20, IA64::R21, IA64::R22, IA64::R23, IA64::R24, IA64::R25,
      IA64::R26, IA64::R27, IA64::R28, IA64::R29, IA64::R30, IA64::R31,
      IA64::R2,  IA64::R3,  IA64::R8,  IA64::R9,  IA64::R10, IA64::R11};

  const MachineRegisterInfo &MRI = MBB.getParent()->getRegInfo();
  MCRegister DeadTmp;
  if (MRI.tracksLiveness()) {
    LivePhysRegs LiveRegs(*TRI);
    LiveRegs.addLiveOuts(MBB);
    for (auto BackIt = MBB.rbegin(), BackEnd = MBB.rend(); BackIt != BackEnd;
         ++BackIt) {
      if (&*BackIt == &MI)
        break;
      LiveRegs.stepBackward(*BackIt);
      // Account for unexpanded PSEUDO_GETREG reading a static GR by CV ID.
      if (BackIt->getOpcode() == IA64::PSEUDO_GETREG &&
          BackIt->getNumOperands() >= 2 && BackIt->getOperand(1).isImm()) {
        uint64_t CVReg = static_cast<uint64_t>(BackIt->getOperand(1).getImm());
        if (CVReg >= 1024 && CVReg <= 1151)
          LiveRegs.addReg(IA64::R0 + static_cast<unsigned>(CVReg - 1024));
      }
    }
    for (MCRegister Cand : VolatileGRs) {
      if (LiveRegs.available(MRI, Cand)) {
        DeadTmp = Cand;
        break;
      }
    }
  }

  if (DeadTmp) {
    BuildMI(MBB, MI, DL, TII.get(IA64::MOV_FROM_BR), DeadTmp)
        .addReg(SrcReg, SrcState)
        .addReg(IA64::P0)
        .setMIFlags(MIFlags);
    BuildMI(MBB, MI, DL, TII.get(IA64::MOV_TO_BR))
        .addReg(DstReg, DstState)
        .addReg(DeadTmp, RegState::Kill)
        .addImm(0)
        .addReg(IA64::P0)
        .setMIFlags(MIFlags);
    return;
  }

  // Fallback when all volatile static GRs are live or reserved (or liveness is
  // not tracked): allocate 16 bytes below sp (r12), spill a temp GR, perform
  // the BR -> GR -> BR transfer, reload the temp GR, and restore sp.
  MCRegister SaveTmp = IA64::R14;
  for (MCRegister Cand : VolatileGRs) {
    if (!MRI.isReserved(Cand)) {
      SaveTmp = Cand;
      break;
    }
  }
  BuildMI(MBB, MI, DL, TII.get(IA64::ADDS), IA64::R12)
      .addImm(-16)
      .addReg(IA64::R12)
      .addReg(IA64::P0)
      .setMIFlags(MIFlags);
  BuildMI(MBB, MI, DL, TII.get(IA64::ST8))
      .addReg(IA64::R12)
      .addReg(SaveTmp)
      .addReg(IA64::P0)
      .setMIFlags(MIFlags);
  BuildMI(MBB, MI, DL, TII.get(IA64::MOV_FROM_BR), SaveTmp)
      .addReg(SrcReg, SrcState)
      .addReg(IA64::P0)
      .setMIFlags(MIFlags);
  BuildMI(MBB, MI, DL, TII.get(IA64::MOV_TO_BR))
      .addReg(DstReg, DstState)
      .addReg(SaveTmp, getKillRegState(!MRI.isReserved(SaveTmp)))
      .addImm(0)
      .addReg(IA64::P0)
      .setMIFlags(MIFlags);
  BuildMI(MBB, MI, DL, TII.get(IA64::LD8), SaveTmp)
      .addReg(IA64::R12)
      .addReg(IA64::P0)
      .setMIFlags(MIFlags);
  BuildMI(MBB, MI, DL, TII.get(IA64::ADDS), IA64::R12)
      .addImm(16)
      .addReg(IA64::R12)
      .addReg(IA64::P0)
      .setMIFlags(MIFlags);
}

/// Pre-sched pseudo expansion running at the start of addPreSched2() (before
/// IA64PrepareIfCvt, IfConverter, and PostMachineScheduler). Expands non-RSE
static bool isRegDeadAfter(const MachineBasicBlock &MBB,
                           MachineBasicBlock::const_instr_iterator AfterIt,
                           MCRegister Reg, const IA64InstrInfo &TII,
                           const TargetRegisterInfo *TRI) {
  for (auto It = AfterIt, End = MBB.instr_end(); It != End; ++It) {
    if (It->isDebugInstr() || It->isMetaInstruction())
      continue;
    if (It->readsRegister(Reg, TRI))
      return false;
    if (!TII.isPredicated(*It) && It->modifiesRegister(Reg, TRI))
      return true;
    for (const MachineOperand &MO : It->operands()) {
      if (MO.isRegMask() && MO.clobbersPhysReg(Reg))
        return true;
    }
  }
  LivePhysRegs LiveOut(*TRI);
  LiveOut.addLiveOuts(MBB);
  return !LiveOut.contains(Reg);
}

/// Fold `PSEUDO_SELECT_GR(Tmp, Pred, TrueVal, r0)` + sole-use in-place
/// `ADD(Acc, Acc, Tmp)` into a single predicated `(Pred) ADD Acc = Acc, TrueVal`
/// (or `(Pred) ADDS Acc = Imm14, Acc` when `TrueVal` is a dead `ADDS Imm14, r0`).
static bool tryFoldSelectZeroIntoAdd(MachineBasicBlock &MBB, MachineInstr &MI,
                                     MachineBasicBlock::iterator &NextIt,
                                     const IA64InstrInfo &TII,
                                     const TargetRegisterInfo *TRI) {
  const MachineOperand &DstOp = MI.getOperand(0);
  const MachineOperand &PredOp = MI.getOperand(1);
  const MachineOperand &TrueOp = MI.getOperand(2);
  const MachineOperand &FalseOp = MI.getOperand(3);
  if (DstOp.isDead() || PredOp.isUndef() || TrueOp.isUndef())
    return false;
  Register DstReg = DstOp.getReg();
  Register PredReg = PredOp.getReg();
  Register TrueReg = TrueOp.getReg();
  Register FalseReg = FalseOp.getReg();
  if (FalseReg != IA64::R0 || TrueReg == IA64::R0 || !DstReg.isPhysical() ||
      !PredReg.isPhysical() || !TrueReg.isPhysical() || PredReg == IA64::P0)
    return false;

  MCRegister TmpMC = DstReg.asMCReg();
  MCRegister PredMC = PredReg.asMCReg();
  MCRegister TrueMC = TrueReg.asMCReg();

  MachineInstr *AddMI = nullptr;
  MCRegister AccMC;
  MCRegister SrcMC;
  unsigned Scanned = 0;
  for (auto It = std::next(MI.getIterator()), End = MBB.instr_end();
       It != End && Scanned < 8; ++It) {
    if (It->isDebugInstr() || It->isMetaInstruction())
      continue;
    ++Scanned;
    if (It->isCall() || It->isBranch() || It->isReturn() ||
        It->isTerminator() || It->isInlineAsm())
      break;

    bool TouchesTmp =
        It->readsRegister(TmpMC, TRI) || It->modifiesRegister(TmpMC, TRI);
    if (TouchesTmp) {
      if (It->getOpcode() == IA64::ADD && It->getNumOperands() >= 4 &&
          It->getOperand(3).getReg() == IA64::P0 &&
          It->getOperand(0).isReg() && It->getOperand(1).isReg() &&
          It->getOperand(2).isReg() && !It->getOperand(1).isUndef() &&
          !It->getOperand(2).isUndef()) {
        Register D = It->getOperand(0).getReg();
        Register L = It->getOperand(1).getReg();
        Register R = It->getOperand(2).getReg();
        Register Other = (R == TmpMC) ? L : ((L == TmpMC) ? R : Register());
        if (D.isPhysical() && D != IA64::R0 && D != TmpMC && Other.isValid() &&
            Other.isPhysical() && Other != IA64::R0 && Other != TmpMC) {
          AddMI = &*It;
          AccMC = D.asMCReg();
          SrcMC = Other.asMCReg();
        }
      }
      break;
    }

    if (It->modifiesRegister(PredMC, TRI) || It->modifiesRegister(TrueMC, TRI))
      break;
  }

  if (!AddMI)
    return false;

  if (!isRegDeadAfter(MBB, std::next(AddMI->getIterator()), TmpMC, TII, TRI))
    return false;

  // Check if TrueMC is a dead `ADDS TrueMC = Imm14, r0` defined earlier in MBB.
  MachineInstr *DeadImmDef = nullptr;
  int64_t FoldImm14 = 0;
  if (TrueMC != AccMC && TrueMC != SrcMC &&
      isRegDeadAfter(MBB, std::next(AddMI->getIterator()), TrueMC, TII, TRI)) {
    bool TrueReadBetween = false;
    for (auto It = std::next(MI.getIterator()); It != AddMI->getIterator();
         ++It) {
      if (It->readsRegister(TrueMC, TRI)) {
        TrueReadBetween = true;
        break;
      }
    }
    if (!TrueReadBetween) {
      for (auto RI = MI.getIterator(); RI != MBB.begin();) {
        --RI;
        if (RI->isDebugInstr() || RI->isMetaInstruction())
          continue;
        if (RI->readsRegister(TrueMC, TRI))
          break;
        if (RI->modifiesRegister(TrueMC, TRI)) {
          if (RI->getOpcode() == IA64::ADDS && RI->getNumOperands() >= 4 &&
              RI->getOperand(0).isReg() && RI->getOperand(0).getReg() == TrueMC &&
              RI->getOperand(1).isImm() && RI->getOperand(2).isReg() &&
              RI->getOperand(2).getReg() == IA64::R0 &&
              RI->getOperand(3).isReg() &&
              RI->getOperand(3).getReg() == IA64::P0 &&
              !RI->getFlag(MachineInstr::FrameSetup) &&
              !RI->getFlag(MachineInstr::FrameDestroy)) {
            DeadImmDef = &*RI;
            FoldImm14 = RI->getOperand(1).getImm();
          }
          break;
        }
      }
    }
  }

  if (AccMC != SrcMC && !DeadImmDef && AccMC == TrueMC)
    return false;

  RegState AccDefState =
      RegState::Define | getDeadRegState(AddMI->getOperand(0).isDead());
  if (AccMC != SrcMC) {
    BuildMI(MBB, *AddMI, AddMI->getDebugLoc(), TII.get(IA64::ADDS))
        .addReg(AccMC, RegState::Define)
        .addImm(0)
        .addReg(SrcMC)
        .addReg(IA64::P0)
        .setMIFlags(AddMI->getFlags());
  }
  if (DeadImmDef) {
    BuildMI(MBB, *AddMI, AddMI->getDebugLoc(), TII.get(IA64::ADDS))
        .addReg(AccMC, AccDefState)
        .addImm(FoldImm14)
        .addReg(AccMC)
        .addReg(PredMC)
        .setMIFlags(AddMI->getFlags());
    DeadImmDef->eraseFromParent();
  } else {
    BuildMI(MBB, *AddMI, AddMI->getDebugLoc(), TII.get(IA64::ADD))
        .addReg(AccMC, AccDefState)
        .addReg(AccMC)
        .addReg(TrueMC)
        .addReg(PredMC)
        .setMIFlags(AddMI->getFlags());
  }

  if (NextIt == AddMI->getIterator())
    ++NextIt;
  AddMI->eraseFromParent();
  return true;
}

static bool expandLoopSetup(MachineBasicBlock &MBB, MachineInstr &MI,
                            const IA64Subtarget &STI,
                            const IA64InstrInfo &TII,
                            const TargetRegisterInfo *TRI) {
  DebugLoc DL = MI.getDebugLoc();
  uint32_t MIFlags = MI.getFlags();
  Register TmpReg = MI.getOperand(0).getReg();
  bool FoldedDef = false;

  if (MI.getOpcode() == IA64::PSEUDO_LOOP_SETUP_IMM) {
    int64_t LCVal = MI.getOperand(1).getImm() - 1;
    if (LCVal == 0) {
      BuildMI(MBB, MI, DL, TII.get(IA64::MOV_TO_AR_I), IA64::AR65)
          .addReg(IA64::R0)
          .addReg(IA64::P0)
          .setMIFlags(MIFlags);
    } else {
      emitMovImm64(MBB, MI, DL, TII, TmpReg, LCVal, MIFlags, /*IsDead=*/false);
      BuildMI(MBB, MI, DL, TII.get(IA64::MOV_TO_AR_I), IA64::AR65)
          .addReg(TmpReg, RegState::Kill)
          .addReg(IA64::P0)
          .setMIFlags(MIFlags);
    }
  } else {
    assert(MI.getOpcode() == IA64::PSEUDO_LOOP_SETUP_REG);
    const MachineOperand &CntOp = MI.getOperand(1);
    Register CntReg = CntOp.getReg();
    MachineInstr *AddsDef = nullptr;
    MCRegister SrcMC;
    int64_t AddsImm = 0;
    bool CanEraseDef = false;

    // Fold preceding `ADDS CntReg = +C, Src` into `ADDS Tmp = (C - 1), Src`
    // (or elide `adds -1` completely when `C == 1`).
    if (CntReg.isPhysical() && !CntOp.isUndef() && CntReg != IA64::R0) {
      MCRegister CntMC = CntReg.asMCReg();
      bool CntReadBetween = false;
      for (auto RI = MI.getIterator(); RI != MBB.begin();) {
        --RI;
        if (RI->isDebugInstr() || RI->isMetaInstruction())
          continue;
        if (RI->isCall() || RI->isInlineAsm())
          break;
        if (RI->modifiesRegister(CntMC, TRI)) {
          if (RI->getOpcode() == IA64::ADDS && RI->getNumOperands() >= 4 &&
              RI->getOperand(0).isReg() && RI->getOperand(0).getReg() == CntMC &&
              RI->getOperand(1).isImm() && RI->getOperand(2).isReg() &&
              !RI->getOperand(2).isUndef() &&
              RI->getOperand(2).getReg().isPhysical() &&
              RI->getOperand(3).isReg() &&
              RI->getOperand(3).getReg() == IA64::P0 &&
              !RI->getFlag(MachineInstr::FrameSetup) &&
              !RI->getFlag(MachineInstr::FrameDestroy)) {
            int64_t C = RI->getOperand(1).getImm();
            MCRegister CandSrc = RI->getOperand(2).getReg().asMCReg();
            if (isInt<14>(C - 1)) {
              bool SrcClobbered = false;
              for (auto B = std::next(RI); B != MI.getIterator(); ++B) {
                if (B->modifiesRegister(CandSrc, TRI)) {
                  SrcClobbered = true;
                  break;
                }
              }
              if (!SrcClobbered) {
                AddsDef = &*RI;
                SrcMC = CandSrc;
                AddsImm = C;
                CanEraseDef = !CntReadBetween &&
                              isRegDeadAfter(MBB, std::next(MI.getIterator()),
                                             CntMC, TII, TRI);
              }
            }
          }
          break;
        }
        if (RI->readsRegister(CntMC, TRI))
          CntReadBetween = true;
      }
    }

    if (AddsDef && AddsImm == 1) {
      BuildMI(MBB, MI, DL, TII.get(IA64::MOV_TO_AR_I), IA64::AR65)
          .addReg(SrcMC)
          .addReg(IA64::P0)
          .setMIFlags(MIFlags);
      if (CanEraseDef)
        AddsDef->eraseFromParent();
      FoldedDef = true;
    } else if (AddsDef) {
      BuildMI(MBB, MI, DL, TII.get(IA64::ADDS), TmpReg)
          .addImm(AddsImm - 1)
          .addReg(SrcMC)
          .addReg(IA64::P0)
          .setMIFlags(MIFlags);
      BuildMI(MBB, MI, DL, TII.get(IA64::MOV_TO_AR_I), IA64::AR65)
          .addReg(TmpReg, RegState::Kill)
          .addReg(IA64::P0)
          .setMIFlags(MIFlags);
      if (CanEraseDef)
        AddsDef->eraseFromParent();
      FoldedDef = true;
    } else {
      RegState CntState = getKillRegState(CntOp.isKill()) |
                          getUndefRegState(CntOp.isUndef()) |
                          getRenamableRegState(CntOp.isRenamable());
      BuildMI(MBB, MI, DL, TII.get(IA64::ADDS), TmpReg)
          .addImm(-1)
          .addReg(CntOp.getReg(), CntState)
          .addReg(IA64::P0)
          .setMIFlags(MIFlags);
      BuildMI(MBB, MI, DL, TII.get(IA64::MOV_TO_AR_I), IA64::AR65)
          .addReg(TmpReg, RegState::Kill)
          .addReg(IA64::P0)
          .setMIFlags(MIFlags);
    }
  }

  // On Itanium 1 (Merced), also initialize ar.ec = 1 for counted loops.
  if (STI.isItanium1()) {
    BuildMI(MBB, MI, DL, TII.get(IA64::ADDS), TmpReg)
        .addImm(1)
        .addReg(IA64::R0)
        .addReg(IA64::P0)
        .setMIFlags(MIFlags);
    BuildMI(MBB, MI, DL, TII.get(IA64::MOV_TO_AR_I), IA64::AR66)
        .addReg(TmpReg, RegState::Kill)
        .addReg(IA64::P0)
        .setMIFlags(MIFlags);
  }
  return FoldedDef;
}

static void expandLoopDec(MachineBasicBlock &MBB, MachineInstr &MI,
                          const IA64InstrInfo &TII) {
  DebugLoc DL = MI.getDebugLoc();
  uint32_t MIFlags = MI.getFlags();
  Register DstPred = MI.getOperand(0).getReg();
  Register TmpReg = MI.getOperand(1).getReg();

  BuildMI(MBB, MI, DL, TII.get(IA64::MOV_FROM_AR_I), TmpReg)
      .addReg(IA64::AR65)
      .addReg(IA64::P0)
      .setMIFlags(MIFlags);
  // cmp.eq p0, DstPred = TmpReg, r0  =>  DstPred = (ar.lc != 0).
  BuildMI(MBB, MI, DL, TII.get(IA64::CMP_EQ))
      .addReg(IA64::P0, RegState::Define | RegState::Dead)
      .addReg(DstPred, RegState::Define)
      .addReg(TmpReg)
      .addReg(IA64::R0)
      .addReg(IA64::P0)
      .setMIFlags(MIFlags);
  BuildMI(MBB, MI, DL, TII.get(IA64::ADDS), TmpReg)
      .addImm(-1)
      .addReg(TmpReg)
      .addReg(DstPred)
      .addReg(TmpReg, RegState::Implicit)
      .setMIFlags(MIFlags);
  BuildMI(MBB, MI, DL, TII.get(IA64::MOV_TO_AR_I), IA64::AR65)
      .addReg(TmpReg, RegState::Kill)
      .addReg(DstPred)
      .setMIFlags(MIFlags);
}

/// pseudos so IfConverter can predicate them and PostMachineScheduler can
/// schedule their multi-instruction latencies (e.g., setf.sig -> xma -> getf,
/// addl -> ld8, mutex co-issue selects).
static bool runIA64ExpandPreSchedPseudo(MachineFunction &MF) {
  const IA64Subtarget &STI = MF.getSubtarget<IA64Subtarget>();
  const IA64InstrInfo &TII = *STI.getInstrInfo();
  const TargetRegisterInfo *TRI = STI.getRegisterInfo();
  bool Changed = false;

  for (MachineBasicBlock &MBB : MF) {
    bool NeedRecomputeLiveness = false;
    for (auto I = MBB.begin(), E = MBB.end(); I != E;) {
      MachineInstr &MI = *I++;
      DebugLoc DL = MI.getDebugLoc();
      uint32_t MIFlags = MI.getFlags();

      switch (MI.getOpcode()) {
      case IA64::PSEUDO_MOV_IMM64: {
        const MachineOperand &DstOp = MI.getOperand(0);
        int64_t Imm = MI.getOperand(1).getImm();
        emitMovImm64(MBB, MI, DL, TII, DstOp.getReg(), Imm, MIFlags,
                     DstOp.isDead());
        MI.eraseFromParent();
        Changed = true;
        break;
      }

      case IA64::PSEUDO_LOAD_GLOBAL_ADDR:
      case IA64::PSEUDO_LOAD_FPTR:
        expandLoadSymbolAddr(MBB, MI, STI, TII);
        MI.eraseFromParent();
        Changed = true;
        break;

      case IA64::PSEUDO_MUL64:
      case IA64::PSEUDO_MULH64:
      case IA64::PSEUDO_MULHU64:
        expandMul64(MBB, MI, TII);
        MI.eraseFromParent();
        Changed = true;
        break;

      case IA64::PSEUDO_SMUL_LOHI64:
      case IA64::PSEUDO_UMUL_LOHI64:
        expandMulLoHi64(MBB, MI, TII);
        MI.eraseFromParent();
        Changed = true;
        break;

      case IA64::PSEUDO_PRED_NOT:
        if (tryFoldPredNotIntoCompare(MBB, MI, TRI))
          NeedRecomputeLiveness = true;
        else
          expandPredLogic(MBB, MI, TII);
        MI.eraseFromParent();
        Changed = true;
        break;

      case IA64::PSEUDO_PRED_OR:
      case IA64::PSEUDO_PRED_AND:
      case IA64::PSEUDO_PRED_XOR:
        expandPredLogic(MBB, MI, TII);
        MI.eraseFromParent();
        Changed = true;
        break;

      case IA64::PSEUDO_CMP_PAR_RR:
      case IA64::PSEUDO_CMP_PAR_IMM:
      case IA64::PSEUDO_CMP_PAR_Z:
      case IA64::PSEUDO_TBIT_PAR:
      case IA64::PSEUDO_CMP_PAR_OR_ANDCM_RR:
      case IA64::PSEUDO_CMP_PAR_OR_ANDCM_IMM:
      case IA64::PSEUDO_CMP_PAR_OR_ANDCM_Z:
      case IA64::PSEUDO_TBIT_PAR_OR_ANDCM:
        expandParallelCmp(MBB, MI, TII);
        MI.eraseFromParent();
        Changed = true;
        break;

      case IA64::PSEUDO_SELECT_GR:
        if (tryFoldSelectZeroIntoAdd(MBB, MI, I, TII, TRI))
          NeedRecomputeLiveness = true;
        else
          expandSelectGR(MBB, MI, TII, TRI);
        MI.eraseFromParent();
        Changed = true;
        break;

      case IA64::PSEUDO_SELECT_FR:
        expandSelectFR(MBB, MI, TII, TRI);
        MI.eraseFromParent();
        Changed = true;
        break;

      case IA64::PSEUDO_FDIV_S:
        expandFDiv(MBB, MI, TII, /*IsDouble=*/false);
        MI.eraseFromParent();
        NeedRecomputeLiveness = true;
        Changed = true;
        break;

      case IA64::PSEUDO_FDIV_D:
        expandFDiv(MBB, MI, TII, /*IsDouble=*/true);
        MI.eraseFromParent();
        NeedRecomputeLiveness = true;
        Changed = true;
        break;

      case IA64::PSEUDO_FSQRT_S:
        expandFSqrt(MBB, MI, TII, /*IsDouble=*/false);
        MI.eraseFromParent();
        NeedRecomputeLiveness = true;
        Changed = true;
        break;

      case IA64::PSEUDO_FSQRT_D:
        expandFSqrt(MBB, MI, TII, /*IsDouble=*/true);
        MI.eraseFromParent();
        NeedRecomputeLiveness = true;
        Changed = true;
        break;

      case IA64::PSEUDO_DIV_CORE32:
        expandDivCore32(MBB, MI, TII);
        MI.eraseFromParent();
        Changed = true;
        break;

      case IA64::PSEUDO_DIV_CORE64:
        expandDivCore64(MBB, MI, TII);
        MI.eraseFromParent();
        Changed = true;
        break;

      case IA64::PSEUDO_BR_IND: {
        // Only expand pre-sched when PSEUDO_BR_IND is the first terminator so
        // inserting non-terminator MOV_TO_BR preserves terminator ordering.
        if (MI.getIterator() != MBB.getFirstTerminator())
          break;
        const MachineOperand &TgtOp = MI.getOperand(0);
        Register TargetReg = TgtOp.getReg();
        BuildMI(MBB, MI, DL, TII.get(IA64::MOV_TO_BR), IA64::B6)
            .addReg(TargetReg, getKillRegState(TgtOp.isKill()) |
                                   getUndefRegState(TgtOp.isUndef()))
            .addImm(0)
            .addReg(IA64::P0)
            .setMIFlags(MIFlags);
        BuildMI(MBB, MI, DL, TII.get(IA64::BR_UNCOND_IND_SPTK_FEW))
            .addReg(IA64::B6, RegState::Kill)
            .setMIFlags(MIFlags);
        MI.eraseFromParent();
        Changed = true;
        break;
      }

      case IA64::PSEUDO_LOOP_SETUP_REG:
      case IA64::PSEUDO_LOOP_SETUP_IMM:
        if (expandLoopSetup(MBB, MI, STI, TII, TRI))
          NeedRecomputeLiveness = true;
        MI.eraseFromParent();
        Changed = true;
        break;

      case IA64::PSEUDO_LOOP_DEC:
        expandLoopDec(MBB, MI, TII);
        MI.eraseFromParent();
        Changed = true;
        break;

      default:
        break;
      }
    }
    if (NeedRecomputeLiveness && MF.getRegInfo().tracksLiveness())
      recomputeLivenessFlags(MBB);
  }

  return Changed;
}

static unsigned flipDirectCondBranchHint(unsigned Opc) {
  switch (Opc) {
  case IA64::BR_COND_SPTK_FEW:      return IA64::BR_COND_SPNT_FEW;
  case IA64::BR_COND_SPTK_FEW_CLR:  return IA64::BR_COND_SPNT_FEW_CLR;
  case IA64::BR_COND_SPTK_MANY:     return IA64::BR_COND_SPNT_MANY;
  case IA64::BR_COND_SPTK_MANY_CLR: return IA64::BR_COND_SPNT_MANY_CLR;
  case IA64::BR_COND_SPNT_FEW:      return IA64::BR_COND_SPTK_FEW;
  case IA64::BR_COND_SPNT_FEW_CLR:  return IA64::BR_COND_SPTK_FEW_CLR;
  case IA64::BR_COND_SPNT_MANY:     return IA64::BR_COND_SPTK_MANY;
  case IA64::BR_COND_SPNT_MANY_CLR: return IA64::BR_COND_SPTK_MANY_CLR;
  case IA64::BR_COND_DPTK_FEW:      return IA64::BR_COND_DPNT_FEW;
  case IA64::BR_COND_DPTK_FEW_CLR:  return IA64::BR_COND_DPNT_FEW_CLR;
  case IA64::BR_COND_DPTK_MANY:     return IA64::BR_COND_DPNT_MANY;
  case IA64::BR_COND_DPTK_MANY_CLR: return IA64::BR_COND_DPNT_MANY_CLR;
  case IA64::BR_COND_DPNT_FEW:      return IA64::BR_COND_DPTK_FEW;
  case IA64::BR_COND_DPNT_FEW_CLR:  return IA64::BR_COND_DPTK_FEW_CLR;
  case IA64::BR_COND_DPNT_MANY:     return IA64::BR_COND_DPTK_MANY;
  case IA64::BR_COND_DPNT_MANY_CLR: return IA64::BR_COND_DPTK_MANY_CLR;
  default:                          return 0;
  }
}

static unsigned mapOrCmpToOrAndcm(unsigned Opc) {
  switch (Opc) {
  case IA64::CMP_EQ_OR:         return IA64::CMP_EQ_OR_ANDCM;
  case IA64::CMP_NE_OR:         return IA64::CMP_NE_OR_ANDCM;
  case IA64::CMP_EQ_OR_IMM:     return IA64::CMP_EQ_OR_ANDCM_IMM;
  case IA64::CMP_NE_OR_IMM:     return IA64::CMP_NE_OR_ANDCM_IMM;
  case IA64::CMP_GT_OR_Z:       return IA64::CMP_GT_OR_ANDCM_Z;
  case IA64::CMP_LE_OR_Z:       return IA64::CMP_LE_OR_ANDCM_Z;
  case IA64::CMP_GE_OR_Z:       return IA64::CMP_GE_OR_ANDCM_Z;
  case IA64::CMP_LT_OR_Z:       return IA64::CMP_LT_OR_ANDCM_Z;
  case IA64::CMP4_EQ_OR:        return IA64::CMP4_EQ_OR_ANDCM;
  case IA64::CMP4_NE_OR:        return IA64::CMP4_NE_OR_ANDCM;
  case IA64::CMP4_EQ_OR_IMM:    return IA64::CMP4_EQ_OR_ANDCM_IMM;
  case IA64::CMP4_NE_OR_IMM:    return IA64::CMP4_NE_OR_ANDCM_IMM;
  case IA64::CMP4_GT_OR_Z:      return IA64::CMP4_GT_OR_ANDCM_Z;
  case IA64::CMP4_LE_OR_Z:      return IA64::CMP4_LE_OR_ANDCM_Z;
  case IA64::CMP4_GE_OR_Z:      return IA64::CMP4_GE_OR_ANDCM_Z;
  case IA64::CMP4_LT_OR_Z:      return IA64::CMP4_LT_OR_ANDCM_Z;
  case IA64::TBIT_Z_OR:         return IA64::TBIT_Z_OR_ANDCM;
  case IA64::TBIT_NZ_OR:        return IA64::TBIT_NZ_OR_ANDCM;
  default:                      return 0;
  }
}

static unsigned mapAndCmpToInvOr(unsigned Opc) {
  switch (Opc) {
  case IA64::CMP_EQ_AND:        return IA64::CMP_NE_OR;
  case IA64::CMP_NE_AND:        return IA64::CMP_EQ_OR;
  case IA64::CMP_EQ_AND_IMM:    return IA64::CMP_NE_OR_IMM;
  case IA64::CMP_NE_AND_IMM:    return IA64::CMP_EQ_OR_IMM;
  case IA64::CMP_GT_AND_Z:      return IA64::CMP_LE_OR_Z;
  case IA64::CMP_LE_AND_Z:      return IA64::CMP_GT_OR_Z;
  case IA64::CMP_GE_AND_Z:      return IA64::CMP_LT_OR_Z;
  case IA64::CMP_LT_AND_Z:      return IA64::CMP_GE_OR_Z;
  case IA64::CMP4_EQ_AND:       return IA64::CMP4_NE_OR;
  case IA64::CMP4_NE_AND:       return IA64::CMP4_EQ_OR;
  case IA64::CMP4_EQ_AND_IMM:   return IA64::CMP4_NE_OR_IMM;
  case IA64::CMP4_NE_AND_IMM:   return IA64::CMP4_EQ_OR_IMM;
  case IA64::CMP4_GT_AND_Z:     return IA64::CMP4_LE_OR_Z;
  case IA64::CMP4_LE_AND_Z:     return IA64::CMP4_GT_OR_Z;
  case IA64::CMP4_GE_AND_Z:     return IA64::CMP4_LT_OR_Z;
  case IA64::CMP4_LT_AND_Z:     return IA64::CMP4_GE_OR_Z;
  case IA64::TBIT_Z_AND:        return IA64::TBIT_NZ_OR;
  case IA64::TBIT_NZ_AND:       return IA64::TBIT_Z_OR;
  default:                      return 0;
  }
}

static void swapCompareDefTargets(MachineInstr &MI) {
  MachineOperand &Op0 = MI.getOperand(0);
  MachineOperand &Op1 = MI.getOperand(1);
  Register R0 = Op0.getReg();
  bool Dead0 = Op0.isDead();
  bool Renam0 = Op0.isRenamable();
  Op0.setReg(Op1.getReg());
  Op0.setIsDead(Op1.isDead());
  Op0.setIsRenamable(Op1.isRenamable());
  Op1.setReg(R0);
  Op1.setIsDead(Dead0);
  Op1.setIsRenamable(Renam0);
}

/// Eliminate any remaining redundant fallthrough branches (`PSEUDO_BR LayoutSucc`
/// after `br.cloop` or `(p) PSEUDO_BR_COND LayoutSucc; PSEUDO_BR FBB`) via
/// live complement reuse or zero-extra-predicate compare-operand swapping.
static bool invertFallthroughBranches(MachineFunction &MF,
                                      const IA64InstrInfo &TII,
                                      const TargetRegisterInfo *TRI) {
  bool Changed = false;
  const bool TracksLiveness = MF.getRegInfo().tracksLiveness();

  auto isUncondBr = [](const MachineInstr &MI, MachineBasicBlock *&Tgt) -> bool {
    unsigned Opc = MI.getOpcode();
    if ((Opc == IA64::PSEUDO_BR || Opc == IA64::BR_UNCOND_SPTK_FEW ||
         Opc == IA64::BR_UNCOND_SPTK_MANY) &&
        MI.getNumOperands() >= 1 && MI.getOperand(0).isMBB()) {
      Tgt = MI.getOperand(0).getMBB();
      return true;
    }
    return false;
  };

  auto isCondBr = [](const MachineInstr &MI, MCRegister &PReg,
                     MachineBasicBlock *&Tgt, bool &IsPseudo) -> bool {
    unsigned Opc = MI.getOpcode();
    if (Opc == IA64::PSEUDO_BR_COND && MI.getNumOperands() >= 2 &&
        MI.getOperand(0).isReg() && MI.getOperand(1).isMBB()) {
      Register R = MI.getOperand(0).getReg();
      if (!R.isPhysical() || R < IA64::P1 || R > IA64::P63)
        return false;
      PReg = R.asMCReg();
      Tgt = MI.getOperand(1).getMBB();
      IsPseudo = true;
      return true;
    }
    if (flipDirectCondBranchHint(Opc) != 0 && MI.getNumOperands() >= 2 &&
        MI.getOperand(0).isMBB() && MI.getOperand(1).isReg()) {
      Register R = MI.getOperand(1).getReg();
      if (!R.isPhysical() || R < IA64::P1 || R > IA64::P63)
        return false;
      PReg = R.asMCReg();
      Tgt = MI.getOperand(0).getMBB();
      IsPseudo = false;
      return true;
    }
    return false;
  };

  auto isCloopBr = [](const MachineInstr &MI) -> bool {
    unsigned Opc = MI.getOpcode();
    return Opc == IA64::PSEUDO_BR_CLOOP ||
           Opc == IA64::BR_CLOOP_SPTK_FEW || Opc == IA64::BR_CLOOP_SPTK_MANY ||
           Opc == IA64::BR_CLOOP_DPTK_FEW || Opc == IA64::BR_CLOOP_DPTK_MANY;
  };

  for (MachineBasicBlock &MBB : MF) {
    if (MBB.empty())
      continue;

    SmallVector<MachineInstr *, 4> Terms;
    auto I = MBB.getLastNonDebugInstr();
    if (I == MBB.end() || !I->isTerminator())
      continue;
    while (true) {
      if (I->isDebugInstr()) {
        if (I == MBB.begin())
          break;
        --I;
        continue;
      }
      if (!I->isTerminator())
        break;
      Terms.push_back(&*I);
      if (I == MBB.begin())
        break;
      --I;
    }
    std::reverse(Terms.begin(), Terms.end());

    // Prune any trailing fallthrough unconditional branch (standalone or after
    // br.cloop).
    if (Terms.size() == 1) {
      MachineBasicBlock *UTgt = nullptr;
      if (isUncondBr(*Terms[0], UTgt) && MBB.isLayoutSuccessor(UTgt)) {
        Terms[0]->eraseFromParent();
        Changed = true;
      }
      continue;
    }
    if (Terms.size() != 2)
      continue;

    MachineBasicBlock *FBB = nullptr;
    if (!isUncondBr(*Terms[1], FBB))
      continue;

    if (MBB.isLayoutSuccessor(FBB)) {
      Terms[1]->eraseFromParent();
      Changed = true;
      continue;
    }

    if (isCloopBr(*Terms[0]))
      continue;

    MCRegister PredReg;
    MachineBasicBlock *TBB = nullptr;
    bool IsPseudoCond = false;
    if (!isCondBr(*Terms[0], PredReg, TBB, IsPseudoCond))
      continue;

    if (!MBB.isLayoutSuccessor(TBB))
      continue;

    MachineInstr *CondBr = Terms[0];
    MachineInstr *UncondBr = Terms[1];

    auto redirectCondToFBB = [&](MCRegister NewPred) {
      if (IsPseudoCond) {
        CondBr->getOperand(0).setReg(NewPred);
        CondBr->getOperand(1).setMBB(FBB);
      } else {
        unsigned Flipped = flipDirectCondBranchHint(CondBr->getOpcode());
        assert(Flipped != 0 && "Expected direct conditional branch");
        CondBr->setDesc(TII.get(Flipped));
        CondBr->getOperand(0).setMBB(FBB);
        CondBr->getOperand(1).setReg(NewPred);
      }
      UncondBr->eraseFromParent();
      Changed = true;
    };

    // Fast path: if analyzeBranch already knows a live complement predicate,
    // use it directly.
    MachineBasicBlock *ATBB = nullptr, *AFBB = nullptr;
    SmallVector<MachineOperand, 2> ACond;
    if (!TII.analyzeBranch(MBB, ATBB, AFBB, ACond, /*AllowModify=*/false) &&
        ACond.size() == 2 && ACond[0].isReg() && ACond[1].isReg() &&
        ACond[0].getReg() == PredReg && ACond[1].getReg() != IA64::P0 &&
        ACond[1].getReg() != PredReg) {
      redirectCondToFBB(ACond[1].getReg().asMCReg());
      continue;
    }

    if (!TracksLiveness)
      continue;

    // Require PredReg to be dead after CondBr (not live-out of MBB).
    LivePhysRegs LiveOut(*TRI);
    LiveOut.addLiveOuts(MBB);
    if (LiveOut.contains(PredReg))
      continue;

    // Scan backward from CondBr for the defining compare (Case A: single
    // dual-complement compare; Case B: short-circuit .or / .and parallel chain).
    SmallVector<MachineInstr *, 4> ParChain;
    bool ChainIsOr = false;
    bool ChainIsAnd = false;
    MachineInstr *BaseDefMI = nullptr;
    bool SafeToInvert = true;

    for (auto It = CondBr->getIterator(); It != MBB.begin();) {
      --It;
      MachineInstr &Cur = *It;
      if (Cur.isDebugInstr() || Cur.isMetaInstruction())
        continue;
      unsigned CurOpc = Cur.getOpcode();
      if (Cur.isInlineAsm() || CurOpc == IA64::MOV_FROM_PR ||
          CurOpc == IA64::PSEUDO_PR_SAVE || CurOpc == IA64::PSEUDO_GETREG) {
        SafeToInvert = false;
        break;
      }

      bool ClobbersP = IA64InstrInfo::instrClobbersPredReg(Cur, PredReg, TRI);
      bool ReadsP = Cur.readsRegister(PredReg, TRI);

      if (!ClobbersP) {
        if (ReadsP) {
          SafeToInvert = false;
          break;
        }
        continue;
      }

      // Check for Case A / base of Case B: unconditional dual-complement cmp.
      if (IA64InstrInfo::isDualComplementCompare(Cur)) {
        BaseDefMI = &Cur;
        break;
      }

      // Check for Case B: unconditional parallel .or or .and compare targeting
      // (PredReg, P0) whose only read of PredReg is its implicit RMW use.
      int PIdx = Cur.findFirstPredOperandIdx();
      bool Uncond = (PIdx != -1 && Cur.getOperand(PIdx).isReg() &&
                     Cur.getOperand(PIdx).getReg() == IA64::P0);
      if (Uncond && Cur.isCompare() && Cur.getNumOperands() >= 2 &&
          Cur.getOperand(0).isReg() && Cur.getOperand(0).isDef() &&
          Cur.getOperand(0).getReg() == PredReg &&
          Cur.getOperand(1).isReg() && Cur.getOperand(1).isDef() &&
          Cur.getOperand(1).getReg() == IA64::P0) {
        if (mapOrCmpToOrAndcm(CurOpc) != 0 && !ChainIsAnd) {
          ChainIsOr = true;
          ParChain.push_back(&Cur);
          continue;
        }
        if (mapAndCmpToInvOr(CurOpc) != 0 && !ChainIsOr) {
          ChainIsAnd = true;
          ParChain.push_back(&Cur);
          continue;
        }
      }

      SafeToInvert = false;
      break;
    }

    if (!SafeToInvert || !BaseDefMI)
      continue;

    MachineOperand &Op0 = BaseDefMI->getOperand(0);
    MachineOperand &Op1 = BaseDefMI->getOperand(1);
    if (!Op0.getReg().isPhysical() || !Op1.getReg().isPhysical())
      continue;

    MachineOperand *MainOp = nullptr;
    MachineOperand *OtherOp = nullptr;
    if (Op0.getReg() == PredReg) {
      MainOp = &Op0;
      OtherOp = &Op1;
    } else if (Op1.getReg() == PredReg) {
      MainOp = &Op1;
      OtherOp = &Op0;
    } else {
      continue;
    }
    if (MainOp->isDead())
      continue;

    // Ensure the complement slot on BaseDefMI is p0 or completely unused.
    MCRegister OtherReg = OtherOp->getReg().asMCReg();
    if (OtherReg != IA64::P0) {
      if (LiveOut.contains(OtherReg))
        continue;
      bool OtherUsed = false;
      for (auto Fwd = std::next(BaseDefMI->getIterator()), End = MBB.instr_end();
           Fwd != End; ++Fwd) {
        if (Fwd->isDebugInstr() || Fwd->isMetaInstruction())
          continue;
        if (Fwd->readsRegister(OtherReg, TRI)) {
          OtherUsed = true;
          break;
        }
        if (IA64InstrInfo::isDualComplementCompare(*Fwd) &&
            (Fwd->getOperand(0).getReg() == OtherReg ||
             Fwd->getOperand(1).getReg() == OtherReg))
          break;
      }
      if (OtherUsed)
        continue;
      OtherOp->setReg(IA64::P0);
      OtherOp->setIsDead(true);
      OtherOp->setIsRenamable(false);
    }

    // Apply Case A (single compare) or Case B (De Morgan parallel chain).
    if (ParChain.empty()) {
      swapCompareDefTargets(*BaseDefMI);
      redirectCondToFBB(PredReg);
    } else if (ChainIsOr) {
      swapCompareDefTargets(*BaseDefMI);
      for (MachineInstr *ParMI : ParChain) {
        unsigned NewOpc = mapOrCmpToOrAndcm(ParMI->getOpcode());
        assert(NewOpc != 0 && "Missing .or -> .or.andcm mapping");
        ParMI->setDesc(TII.get(NewOpc));
        swapCompareDefTargets(*ParMI);
      }
      redirectCondToFBB(PredReg);
    } else if (ChainIsAnd) {
      swapCompareDefTargets(*BaseDefMI);
      for (MachineInstr *ParMI : ParChain) {
        unsigned NewOpc = mapAndCmpToInvOr(ParMI->getOpcode());
        assert(NewOpc != 0 && "Missing .and -> inverted .or mapping");
        ParMI->setDesc(TII.get(NewOpc));
      }
      redirectCondToFBB(PredReg);
    }
  }

  return Changed;
}

/// Demand-driven backward liveness dataflow for global pointer `gp` (R1).
/// Returns the exact set of GP-clobbering call instructions that must emit
/// `mov r1 = rSaveGp` immediately after returning.
/// Enforces SCRA psABI §8.5.3: if MF contains any GP-clobbering call, every
/// return / tail-call marks R1 live so callers relying on same-TU direct-call
/// gp preservation always observe their r1 intact on return.
static SmallPtrSet<const MachineInstr *, 16>
computeCallsNeedingGPRestore(const MachineFunction &MF,
                             const IA64Subtarget &STI,
                             const IA64InstrInfo &TII,
                             const TargetRegisterInfo *TRI,
                             const IA64MachineFunctionInfo *IA64MFI) {
  SmallPtrSet<const MachineInstr *, 16> NeedRestore;
  if (!IA64MFI->getSaveGpReg() || STI.hasConstantGP() || STI.hasAutoPIC())
    return NeedRestore;

  bool HasClobbersGP = false;
  for (const MachineBasicBlock &MBB : MF) {
    for (const MachineInstr &MI : MBB) {
      if (IA64InstrInfo::callClobbersGP(MI, STI)) {
        HasClobbersGP = true;
        break;
      }
    }
    if (HasClobbersGP)
      break;
  }
  if (!HasClobbersGP)
    return NeedRestore;

  auto stepBackwardR1 = [&](const MachineInstr &MI, bool LiveR1) -> bool {
    if (MI.isDebugInstr() || MI.isMetaInstruction())
      return LiveR1;
    unsigned Opc = MI.getOpcode();
    switch (Opc) {
    case IA64::PSEUDO_CALL_INDIRECT:
      // Indirect call loads callee's gp from [fptr + 8] into r1 without
      // reading caller's r1 (kills r1 backward).
      return false;
    case IA64::PSEUDO_CALL_DIRECT:
    case IA64::PSEUDO_CALL_LONG:
    case IA64::PSEUDO_TAIL_CALL:
    case IA64::PSEUDO_RET:
    case IA64::PSEUDO_RET_COND:
    case IA64::CLEANUPRET:
    case IA64::CATCHRET:
    case IA64::PSEUDO_LOAD_GLOBAL_ADDR:
    case IA64::PSEUDO_LOAD_FPTR:
    case IA64::PSEUDO_GETREG:
      return true;
    case IA64::PSEUDO_CHKSTK:
    case IA64::PSEUDO_CHKSTK_REG:
      return LiveR1;
    default:
      break;
    }
    if (MI.isInlineAsm() || MI.isReturn())
      return true;
    if (MI.readsRegister(IA64::R1, TRI))
      return true;
    if (!TII.isPredicated(MI) && MI.definesRegister(IA64::R1, TRI))
      return false;
    if (MI.isCall())
      return true;
    return LiveR1;
  };

  DenseMap<const MachineBasicBlock *, bool> LiveInR1, LiveOutR1;
  for (const MachineBasicBlock &MBB : MF) {
    LiveInR1[&MBB] = false;
    LiveOutR1[&MBB] = false;
  }

  bool ChangedDF = true;
  while (ChangedDF) {
    ChangedDF = false;
    for (const MachineBasicBlock &MBB : llvm::reverse(MF)) {
      bool Out = false;
      for (const MachineBasicBlock *Succ : MBB.successors()) {
        if (LiveInR1[Succ]) {
          Out = true;
          break;
        }
      }
      bool Cur = Out;
      for (auto It = MBB.rbegin(), End = MBB.rend(); It != End; ++It)
        Cur = stepBackwardR1(*It, Cur);
      if (Out != LiveOutR1[&MBB] || Cur != LiveInR1[&MBB]) {
        LiveOutR1[&MBB] = Out;
        LiveInR1[&MBB] = Cur;
        ChangedDF = true;
      }
    }
  }

  for (const MachineBasicBlock &MBB : MF) {
    bool LiveR1 = LiveOutR1[&MBB];
    for (auto It = MBB.rbegin(), End = MBB.rend(); It != End; ++It) {
      if (IA64InstrInfo::callClobbersGP(*It, STI) && LiveR1)
        NeedRestore.insert(&*It);
      LiveR1 = stepBackwardR1(*It, LiveR1);
    }
  }

  return NeedRestore;
}

static bool isEpilogueI0OnlyOpc(unsigned Opc) {
  switch (Opc) {
  case IA64::MOV_RET_TO_BR:
  case IA64::MOV_RET_TO_BR_SPTK:
  case IA64::MOV_RET_TO_BR_DPTK:
  case IA64::MOV_RET_TO_BR_IMP:
  case IA64::MOV_RET_TO_BR_SPTK_IMP:
  case IA64::MOV_RET_TO_BR_DPTK_IMP:
  case IA64::MOV_TO_AR_I:
  case IA64::MOV_IMM_TO_AR_I:
  case IA64::MOV_TO_PR:
  case IA64::MOV_TO_PR_ROT:
    return true;
  default:
    return false;
  }
}

static bool areEpilogueInstrsIdentical(const MachineInstr &A,
                                       const MachineInstr &B) {
  if (A.getOpcode() != B.getOpcode() || A.getFlags() != B.getFlags() ||
      A.getNumOperands() != B.getNumOperands())
    return false;

  for (unsigned I = 0, E = A.getNumOperands(); I < E; ++I) {
    const MachineOperand &MOA = A.getOperand(I);
    const MachineOperand &MOB = B.getOperand(I);
    if (MOA.getType() != MOB.getType())
      return false;
    if (MOA.isReg()) {
      if (MOA.getReg() != MOB.getReg() || MOA.isDef() != MOB.isDef() ||
          MOA.isImplicit() != MOB.isImplicit() ||
          MOA.isUndef() != MOB.isUndef() || MOA.getSubReg() != MOB.getSubReg())
        return false;
    } else if (MOA.isImm()) {
      if (MOA.getImm() != MOB.getImm())
        return false;
    } else if (!MOA.isIdenticalTo(MOB)) {
      return false;
    }
  }

  if (A.getNumMemOperands() != B.getNumMemOperands())
    return false;
  for (auto ItA = A.memoperands_begin(), ItB = B.memoperands_begin(),
            EndA = A.memoperands_end();
       ItA != EndA; ++ItA, ++ItB) {
    const MachineMemOperand *MA = *ItA;
    const MachineMemOperand *MB = *ItB;
    if (MA->getValue() != MB->getValue() ||
        MA->getPseudoValue() != MB->getPseudoValue() ||
        MA->getOffset() != MB->getOffset() || MA->getSize() != MB->getSize() ||
        MA->getFlags() != MB->getFlags())
      return false;
  }
  return true;
}

/// Tail-share identical cold multi-bundle epilogues (e.g. duplicated error
/// exits that survived MachineBlockPlacement tail duplication) onto a single
/// canonical fallthrough epilogue block, keeping the hot return path 100%
/// straight-line while saving 2+ bundles and SCRA unwind descriptors per cold
/// duplicate.
static bool shareColdDuplicateEpilogues(
    MachineFunction &MF, const IA64InstrInfo &TII,
    const MachineBranchProbabilityInfo *MBPI) {
  if (!EnableShareColdEpilogues || MF.size() < 2 || MF.hasEHFunclets() ||
      MF.getFunction().hasOptNone() ||
      MF.getFunction().hasFnAttribute(Attribute::Naked) ||
      !MF.getRegInfo().tracksLiveness())
    return false;

  // Skip shrink-wrapped functions so OutsideFrameMBBs unwind state transitions
  // remain untouched.
  for (const MachineBasicBlock &MBB : MF) {
    if (&MBB == &MF.front())
      continue;
    for (const MachineInstr &MI : MBB) {
      if (MI.getFlag(MachineInstr::FrameSetup))
        return false;
    }
  }

  struct EpiCand {
    MachineBasicBlock *MBB = nullptr;
    MachineBasicBlock::iterator FirstDestroy;
    SmallVector<const MachineInstr *, 8> TailInsts;
    DebugLoc RetDL;
    BranchProbability MaxPredProb = BranchProbability::getZero();
    bool PureEpilogue = false;
    unsigned LayoutPos = 0;
  };

  SmallVector<EpiCand, 8> Cands;
  unsigned BlockPos = 0;
  const MBBSectionID EntrySectionID = MF.front().getSectionID();
  for (MachineBasicBlock &MBB : MF) {
    unsigned CurPos = BlockPos++;
    if (&MBB == &MF.front() || MBB.isEHPad() || MBB.isEHFuncletEntry() ||
        MBB.isBeginSection() || MBB.isEndSection() ||
        MBB.getSectionID() != EntrySectionID || MBB.hasAddressTaken() ||
        MBB.empty() || MBB.pred_empty() || !MBB.succ_empty())
      continue;

    bool UnsafeBlock = false;
    for (const MachineInstr &MI : MBB) {
      if (MI.getFlag(MachineInstr::FrameSetup) || MI.isInlineAsm() ||
          MI.isPosition()) {
        UnsafeBlock = true;
        break;
      }
    }
    if (UnsafeBlock)
      continue;

    auto RetIt = MBB.getLastNonDebugInstr();
    if (RetIt == MBB.end() || !RetIt->isReturn() || TII.isPredicated(*RetIt) ||
        RetIt->getOpcode() == IA64::CLEANUPRET ||
        RetIt->getOpcode() == IA64::CATCHRET)
      continue;

    SmallVector<const MachineInstr *, 8> RevTail;
    RevTail.push_back(&*RetIt);
    MachineBasicBlock::iterator FirstIt = RetIt;
    unsigned NumI0 = 0;
    bool HasLoad = false;

    for (auto It = RetIt; It != MBB.begin();) {
      --It;
      if (It->isDebugInstr())
        continue;
      if (It->isMetaInstruction() || !It->getFlag(MachineInstr::FrameDestroy) ||
          It->isBranch() || It->isCall() || It->isTerminator() ||
          It->isInlineAsm() || It->isPosition() || It->hasOrderedMemoryRef())
        break;
      bool HasRegMask = false;
      for (const MachineOperand &MO : It->operands()) {
        if (MO.isRegMask()) {
          HasRegMask = true;
          break;
        }
      }
      if (HasRegMask)
        break;

      RevTail.push_back(&*It);
      FirstIt = It;
      if (isEpilogueI0OnlyOpc(It->getOpcode()))
        ++NumI0;
      if (It->mayLoad())
        HasLoad = true;
    }

    // Only share multi-bundle epilogues (>= 4 instructions, or 3 instructions
    // with >= 2 I0-only ops or a load) where replacing with a single `br`
    // guarantees net bundle reduction.
    if (RevTail.size() < 4 && !(RevTail.size() == 3 && (NumI0 >= 2 || HasLoad)))
      continue;

    bool Pure = true;
    for (auto It = MBB.begin(); It != FirstIt; ++It) {
      if (!It->isDebugInstr()) {
        Pure = false;
        break;
      }
    }

    BranchProbability MaxProb = BranchProbability::getZero();
    if (MBPI) {
      for (const MachineBasicBlock *Pred : MBB.predecessors()) {
        BranchProbability P = MBPI->getEdgeProbability(Pred, &MBB);
        if (P > MaxProb)
          MaxProb = P;
      }
    } else {
      MaxProb = BranchProbability(1, 2);
    }

    EpiCand EC;
    EC.MBB = &MBB;
    EC.FirstDestroy = FirstIt;
    EC.TailInsts.assign(RevTail.rbegin(), RevTail.rend());
    EC.RetDL = RetIt->getDebugLoc();
    EC.MaxPredProb = MaxProb;
    EC.PureEpilogue = Pure;
    EC.LayoutPos = CurPos;
    Cands.push_back(std::move(EC));
  }

  if (Cands.size() < 2)
    return false;

  const bool OptSize = MF.getFunction().hasOptSize();
  SmallVector<bool, 8> Visited(Cands.size(), false);
  bool CFGChanged = false;

  for (unsigned I = 0; I < Cands.size(); ++I) {
    if (Visited[I])
      continue;
    Visited[I] = true;

    SmallVector<unsigned, 8> Group;
    Group.push_back(I);
    for (unsigned J = I + 1; J < Cands.size(); ++J) {
      if (Visited[J] ||
          Cands[I].TailInsts.size() != Cands[J].TailInsts.size())
        continue;
      bool Same = true;
      for (unsigned K = 0, KE = Cands[I].TailInsts.size(); K < KE; ++K) {
        if (!areEpilogueInstrsIdentical(*Cands[I].TailInsts[K],
                                        *Cands[J].TailInsts[K])) {
          Same = false;
          break;
        }
      }
      if (Same) {
        Visited[J] = true;
        Group.push_back(J);
      }
    }

    if (Group.size() < 2)
      continue;

    // Select the canonical host block (highest incoming edge probability;
    // tie-break toward pure epilogue block, then layout-last block).
    unsigned HostIdx = Group[0];
    for (unsigned GIdx : Group) {
      const EpiCand &Cur = Cands[GIdx];
      const EpiCand &Best = Cands[HostIdx];
      if (Cur.MaxPredProb > Best.MaxPredProb ||
          (Cur.MaxPredProb == Best.MaxPredProb &&
           Cur.PureEpilogue && !Best.PureEpilogue) ||
          (Cur.MaxPredProb == Best.MaxPredProb &&
           Cur.PureEpilogue == Best.PureEpilogue &&
           Cur.LayoutPos > Best.LayoutPos)) {
        HostIdx = GIdx;
      }
    }

    // Collect cold duplicate blocks eligible for redirection to the host tail.
    SmallVector<unsigned, 8> ColdDups;
    for (unsigned GIdx : Group) {
      if (GIdx == HostIdx)
        continue;
      const EpiCand &Cand = Cands[GIdx];
      bool IsCold = OptSize ||
                    Cand.MaxPredProb <= BranchProbability(1, 4) ||
                    (Group.size() >= 3 && Cand.TailInsts.size() >= 4 &&
                     Cand.MaxPredProb < BranchProbability(1, 2));
      if (IsCold)
        ColdDups.push_back(GIdx);
    }

    if (ColdDups.empty())
      continue;

    EpiCand &Host = Cands[HostIdx];
    MachineBasicBlock *TailMBB = Host.MBB;
    if (!Host.PureEpilogue) {
      TailMBB = MF.CreateMachineBasicBlock(Host.MBB->getBasicBlock());
      MF.insert(std::next(Host.MBB->getIterator()), TailMBB);
      TailMBB->splice(TailMBB->begin(), Host.MBB, Host.FirstDestroy,
                      Host.MBB->end());
      Host.MBB->addSuccessor(TailMBB, BranchProbability::getOne());
    }

    // Recompute exact live-ins on TailMBB (including restored callee-saved
    // live-outs via addLiveOutsNoPristines and pruning any stale dead live-ins
    // if Host.MBB was reused) so every redirected cold predecessor satisfies
    // MachineVerifier live-in invariants.
    recomputeLiveIns(*TailMBB);

    for (unsigned CIdx : ColdDups) {
      EpiCand &Cand = Cands[CIdx];
      Cand.MBB->erase(Cand.FirstDestroy, Cand.MBB->end());
      unsigned BrOpc = TII.selectUncondBranchOpcode(TailMBB);
      BuildMI(*Cand.MBB, Cand.MBB->end(), Cand.RetDL, TII.get(BrOpc))
          .addMBB(TailMBB);
      Cand.MBB->addSuccessor(TailMBB, BranchProbability::getOne());
    }

    CFGChanged = true;
  }

  return CFGChanged;
}

static bool runIA64ExpandPseudo(MachineFunction &MF,
                                const MachineBranchProbabilityInfo *MBPI,
                                bool &CFGChanged) {
  const IA64Subtarget &STI = MF.getSubtarget<IA64Subtarget>();
  const IA64InstrInfo &TII = *STI.getInstrInfo();
  const TargetRegisterInfo *TRI = STI.getRegisterInfo();
  IA64MachineFunctionInfo *IA64MFI = MF.getInfo<IA64MachineFunctionInfo>();

  CFGChanged = false;
  bool Changed = invertFallthroughBranches(MF, TII, TRI);
  SmallPtrSet<const MachineInstr *, 16> CallsNeedingGPRestore =
      computeCallsNeedingGPRestore(MF, STI, TII, TRI, IA64MFI);

  for (MachineBasicBlock &MBB : MF) {
    bool NeedRecomputeLiveness = false;
    for (auto I = MBB.begin(), E = MBB.end(); I != E;) {
      MachineInstr &MI = *I++;
      DebugLoc DL = MI.getDebugLoc();
      uint32_t MIFlags = MI.getFlags();

      switch (MI.getOpcode()) {
      case IA64::PSEUDO_MOV_IMM64: {
        const MachineOperand &DstOp = MI.getOperand(0);
        int64_t Imm = MI.getOperand(1).getImm();
        emitMovImm64(MBB, MI, DL, TII, DstOp.getReg(), Imm, MIFlags,
                     DstOp.isDead());
        MI.eraseFromParent();
        Changed = true;
        break;
      }

      case IA64::PSEUDO_COPY_BR:
        expandCopyBR(MBB, MI, TII, STI.getRegisterInfo());
        MI.eraseFromParent();
        Changed = true;
        break;

      case IA64::PSEUDO_LOAD_GLOBAL_ADDR:
      case IA64::PSEUDO_LOAD_FPTR:
        expandLoadSymbolAddr(MBB, MI, STI, TII);
        MI.eraseFromParent();
        Changed = true;
        break;

      case IA64::PSEUDO_MUL64:
      case IA64::PSEUDO_MULH64:
      case IA64::PSEUDO_MULHU64:
        expandMul64(MBB, MI, TII);
        MI.eraseFromParent();
        Changed = true;
        break;

      case IA64::PSEUDO_SMUL_LOHI64:
      case IA64::PSEUDO_UMUL_LOHI64:
        expandMulLoHi64(MBB, MI, TII);
        MI.eraseFromParent();
        Changed = true;
        break;

      case IA64::PSEUDO_PRED_NOT:
        if (tryFoldPredNotIntoCompare(MBB, MI, TRI))
          NeedRecomputeLiveness = true;
        else
          expandPredLogic(MBB, MI, TII);
        MI.eraseFromParent();
        Changed = true;
        break;

      case IA64::PSEUDO_PRED_OR:
      case IA64::PSEUDO_PRED_AND:
      case IA64::PSEUDO_PRED_XOR:
        expandPredLogic(MBB, MI, TII);
        MI.eraseFromParent();
        Changed = true;
        break;

      case IA64::PSEUDO_CMP_PAR_RR:
      case IA64::PSEUDO_CMP_PAR_IMM:
      case IA64::PSEUDO_CMP_PAR_Z:
      case IA64::PSEUDO_TBIT_PAR:
      case IA64::PSEUDO_CMP_PAR_OR_ANDCM_RR:
      case IA64::PSEUDO_CMP_PAR_OR_ANDCM_IMM:
      case IA64::PSEUDO_CMP_PAR_OR_ANDCM_Z:
      case IA64::PSEUDO_TBIT_PAR_OR_ANDCM:
        expandParallelCmp(MBB, MI, TII);
        MI.eraseFromParent();
        Changed = true;
        break;

      case IA64::PSEUDO_FDIV_S:
        expandFDiv(MBB, MI, TII, /*IsDouble=*/false);
        MI.eraseFromParent();
        Changed = true;
        break;

      case IA64::PSEUDO_FDIV_D:
        expandFDiv(MBB, MI, TII, /*IsDouble=*/true);
        MI.eraseFromParent();
        Changed = true;
        break;

      case IA64::PSEUDO_FSQRT_S:
        expandFSqrt(MBB, MI, TII, /*IsDouble=*/false);
        MI.eraseFromParent();
        Changed = true;
        break;

      case IA64::PSEUDO_FSQRT_D:
        expandFSqrt(MBB, MI, TII, /*IsDouble=*/true);
        MI.eraseFromParent();
        Changed = true;
        break;

      case IA64::PSEUDO_DIV_CORE32:
        expandDivCore32(MBB, MI, TII);
        MI.eraseFromParent();
        Changed = true;
        break;

      case IA64::PSEUDO_DIV_CORE64:
        expandDivCore64(MBB, MI, TII);
        MI.eraseFromParent();
        Changed = true;
        break;

      case IA64::PSEUDO_SDIV64:
        expandIntDivRem64(MBB, MI, TII, /*IsSigned=*/true, /*IsRem=*/false);
        MI.eraseFromParent();
        Changed = true;
        break;

      case IA64::PSEUDO_UDIV64:
        expandIntDivRem64(MBB, MI, TII, /*IsSigned=*/false, /*IsRem=*/false);
        MI.eraseFromParent();
        Changed = true;
        break;

      case IA64::PSEUDO_SREM64:
        expandIntDivRem64(MBB, MI, TII, /*IsSigned=*/true, /*IsRem=*/true);
        MI.eraseFromParent();
        Changed = true;
        break;

      case IA64::PSEUDO_UREM64:
        expandIntDivRem64(MBB, MI, TII, /*IsSigned=*/false, /*IsRem=*/true);
        MI.eraseFromParent();
        Changed = true;
        break;

      case IA64::PSEUDO_CALL_DIRECT:
      case IA64::PSEUDO_CALL_LONG: {
        unsigned CallOpc = (MI.getOpcode() == IA64::PSEUDO_CALL_LONG)
                               ? IA64::BRL_CALL_SPTK_MANY
                               : IA64::BR_CALL_SPTK_MANY;
        auto CallMI = BuildMI(MBB, MI, DL, TII.get(CallOpc), IA64::B0)
                          .add(MI.getOperand(0))
                          .addReg(IA64::P0)
                          .addReg(IA64::R1, RegState::Implicit)
                          .addReg(IA64::R12, RegState::Implicit)
                          .setMIFlags(MIFlags);
        copyCallImplicitOperands(MI, CallMI);
        if (CallsNeedingGPRestore.contains(&MI))
          emitGPRestoreIfNeeded(MBB, MI, DL, TII, IA64MFI, MIFlags);
        MI.eraseFromParent();
        Changed = true;
        break;
      }

      case IA64::PSEUDO_CALL_INDIRECT: {
        const MachineOperand &FptrOp = MI.getOperand(0);
        Register FptrReg = FptrOp.getReg();
        RegState FptrUndef = getUndefRegState(FptrOp.isUndef());
        bool KillFptr = FptrOp.isKill();
        // Pick two distinct volatile non-argument scratch GRs disjoint from
        // FptrReg so FptrReg is never mutated (even if preserved across loops).
        MCRegister EntryReg, GpAddrReg;
        for (MCRegister Cand : {IA64::R14, IA64::R15, IA64::R16}) {
          if (Register(Cand) == FptrReg)
            continue;
          if (!EntryReg)
            EntryReg = Cand;
          else if (!GpAddrReg) {
            GpAddrReg = Cand;
            break;
          }
        }
        assert(EntryReg && GpAddrReg && "Failed to pick indirect call scratch");

        // Load 16-byte function descriptor { EntryVA, CalleeGP }. Under
        // -mconstant-gp / -mauto-pic, GP (r1) is constant across all callees
        // so skip reloading r1 from plabel[1].
        if (STI.hasConstantGP() || STI.hasAutoPIC()) {
          BuildMI(MBB, MI, DL, TII.get(IA64::LD8), EntryReg)
              .addReg(FptrReg, FptrUndef | getKillRegState(KillFptr))
              .addReg(IA64::P0)
              .setMIFlags(MIFlags);
        } else {
          // When FptrReg is writable, not reserved/CSR/RSE-save-slot, not live
          // as a call argument, and either clobbered by the call's RegMask or
          // provably dead after MI, post-increment FptrReg by 8 to load
          // { EntryVA, CalleeGP } without an extra `adds` instruction.
          const MachineRegisterInfo &MRI = MF.getRegInfo();
          auto isWritableFptrGR = [&](Register Reg) -> bool {
            if (!Reg.isPhysical() || MRI.isReserved(Reg))
              return false;
            MCRegister R = Reg.asMCReg();
            if (R == IA64::R0 || R == IA64::R1 || R == IA64::R12 ||
                R == IA64::R13 || (R >= IA64::R4 && R <= IA64::R7) ||
                (R >= IA64::OUT0 && R <= IA64::OUT7))
              return false;
            if (R == IA64MFI->getSavePfsReg() || R == IA64MFI->getSaveRpReg() ||
                R == IA64MFI->getSaveGpReg() || R == IA64MFI->getSaveSpReg() ||
                R == IA64MFI->getSaveUnatReg() ||
                R == IA64MFI->getSavePriUnatReg() ||
                R == IA64MFI->getSavePrReg() || R == IA64MFI->getSaveLcReg())
              return false;
            return (R >= IA64::R2 && R <= IA64::R111);
          };
          bool CanPostIncFptr = !FptrOp.isUndef() && isWritableFptrGR(FptrReg);
          bool ClobberedByCallMask = false;
          if (CanPostIncFptr) {
            for (unsigned Idx = 1, E = MI.getNumOperands(); Idx < E; ++Idx) {
              const MachineOperand &MO = MI.getOperand(Idx);
              if (MO.isRegMask() && MO.clobbersPhysReg(FptrReg))
                ClobberedByCallMask = true;
              else if (MO.isReg() && MO.isUse() && MO.getReg() == FptrReg) {
                CanPostIncFptr = false;
                break;
              }
            }
          }
          bool FptrDeadAfterCall =
              CanPostIncFptr &&
              (ClobberedByCallMask ||
               (MRI.tracksLiveness() &&
                isRegDeadAfter(MBB, std::next(MI.getIterator()),
                               FptrReg.asMCReg(), TII, TRI)));
          if (FptrDeadAfterCall) {
            BuildMI(MBB, MI, DL, TII.get(IA64::LD8_IMM), EntryReg)
                .addReg(FptrReg, RegState::Define | RegState::EarlyClobber)
                .addReg(FptrReg)
                .addImm(8)
                .addReg(IA64::P0)
                .setMIFlags(MIFlags);
            BuildMI(MBB, MI, DL, TII.get(IA64::LD8), IA64::R1)
                .addReg(FptrReg, RegState::Kill)
                .addReg(IA64::P0)
                .setMIFlags(MIFlags);
          } else {
            BuildMI(MBB, MI, DL, TII.get(IA64::LD8), EntryReg)
                .addReg(FptrReg, FptrUndef)
                .addReg(IA64::P0)
                .setMIFlags(MIFlags);
            BuildMI(MBB, MI, DL, TII.get(IA64::ADDS), GpAddrReg)
                .addImm(8)
                .addReg(FptrReg, FptrUndef | getKillRegState(KillFptr))
                .addReg(IA64::P0)
                .setMIFlags(MIFlags);
            BuildMI(MBB, MI, DL, TII.get(IA64::LD8), IA64::R1)
                .addReg(GpAddrReg, RegState::Kill)
                .addReg(IA64::P0)
                .setMIFlags(MIFlags);
          }
        }
        BuildMI(MBB, MI, DL, TII.get(IA64::MOV_TO_BR), IA64::B6)
            .addReg(EntryReg, RegState::Kill)
            .addImm(0)
            .addReg(IA64::P0)
            .setMIFlags(MIFlags);

        auto CallMI =
            BuildMI(MBB, MI, DL, TII.get(IA64::BR_CALL_IND_SPTK_MANY), IA64::B0)
                .addReg(IA64::B6, RegState::Kill)
                .addReg(IA64::P0)
                .addReg(IA64::R1, RegState::Implicit)
                .addReg(IA64::R12, RegState::Implicit)
                .setMIFlags(MIFlags);
        copyCallImplicitOperands(MI, CallMI, /*SkipB6Def=*/true);
        if (CallsNeedingGPRestore.contains(&MI))
          emitGPRestoreIfNeeded(MBB, MI, DL, TII, IA64MFI, MIFlags);
        MI.eraseFromParent();
        Changed = true;
        break;
      }

      case IA64::PSEUDO_TAIL_CALL: {
        auto BrMI = BuildMI(MBB, MI, DL, TII.get(IA64::BR_TAIL_SPTK_MANY))
                        .add(MI.getOperand(0))
                        .addReg(IA64::R1, RegState::Implicit)
                        .addReg(IA64::R12, RegState::Implicit)
                        .addReg(IA64::B0, RegState::Implicit)
                        .addReg(IA64::AR64, RegState::Implicit)
                        .setMIFlags(MIFlags);
        copyCallImplicitOperands(MI, BrMI, /*SkipB6Def=*/true);
        MI.eraseFromParent();
        Changed = true;
        break;
      }

      case IA64::PSEUDO_RET: {
        auto RetMI = BuildMI(MBB, MI, DL, TII.get(IA64::BR_RET_SPTK_MANY))
                         .addReg(IA64::B0)
                         .addReg(IA64::P0)
                         .setMIFlags(MIFlags);
        for (unsigned OpIdx = MI.getDesc().getNumOperands(),
                      OpEnd = MI.getNumOperands();
             OpIdx < OpEnd; ++OpIdx) {
          const MachineOperand &MO = MI.getOperand(OpIdx);
          if (MO.isReg() &&
              (MO.getReg() == IA64::B0 || MO.getReg() == IA64::AR64))
            continue;
          RetMI.add(MO);
        }
        MI.eraseFromParent();
        Changed = true;
        break;
      }

      case IA64::PSEUDO_RET_COND: {
        const MachineOperand &PredOp = MI.getOperand(0);
        auto RetMI = BuildMI(MBB, MI, DL, TII.get(IA64::BR_RET_SPTK_MANY))
                         .addReg(IA64::B0)
                         .add(PredOp)
                         .setMIFlags(MIFlags);
        for (unsigned OpIdx = MI.getDesc().getNumOperands(),
                      OpEnd = MI.getNumOperands();
             OpIdx < OpEnd; ++OpIdx) {
          const MachineOperand &MO = MI.getOperand(OpIdx);
          if (MO.isReg() &&
              (MO.getReg() == IA64::B0 || MO.getReg() == IA64::AR64))
            continue;
          RetMI.add(MO);
        }
        MI.eraseFromParent();
        Changed = true;
        break;
      }

      case IA64::PSEUDO_BR: {
        const MachineOperand &TgtOp = MI.getOperand(0);
        const MachineBasicBlock *TargetMBB =
            TgtOp.isMBB() ? TgtOp.getMBB() : nullptr;
        unsigned BrOpc = TII.selectUncondBranchOpcode(TargetMBB);
        BuildMI(MBB, MI, DL, TII.get(BrOpc))
            .add(TgtOp)
            .setMIFlags(MIFlags);
        MI.eraseFromParent();
        Changed = true;
        break;
      }

      case IA64::PSEUDO_BR_COND: {
        const MachineOperand &PredOp = MI.getOperand(0);
        const MachineOperand &TgtOp = MI.getOperand(1);
        const MachineBasicBlock *TargetMBB =
            TgtOp.isMBB() ? TgtOp.getMBB() : nullptr;
        unsigned BrOpc = TII.selectCondBranchOpcode(MBB, TargetMBB, MBPI);
        BuildMI(MBB, MI, DL, TII.get(BrOpc))
            .add(TgtOp)
            .add(PredOp)
            .setMIFlags(MIFlags);
        MI.eraseFromParent();
        Changed = true;
        break;
      }

      case IA64::PSEUDO_BR_CLOOP: {
        const MachineOperand &TgtOp = MI.getOperand(0);
        const MachineBasicBlock *TargetMBB =
            TgtOp.isMBB() ? TgtOp.getMBB() : nullptr;
        unsigned BrOpc = TII.selectCloopBranchOpcode(TargetMBB);
        BuildMI(MBB, MI, DL, TII.get(BrOpc))
            .add(TgtOp)
            .setMIFlags(MIFlags);
        MI.eraseFromParent();
        Changed = true;
        break;
      }

      case IA64::PSEUDO_LOOP_SETUP_REG:
      case IA64::PSEUDO_LOOP_SETUP_IMM:
        expandLoopSetup(MBB, MI, STI, TII, TRI);
        MI.eraseFromParent();
        Changed = true;
        break;

      case IA64::PSEUDO_LOOP_DEC:
        expandLoopDec(MBB, MI, TII);
        MI.eraseFromParent();
        Changed = true;
        break;

      case IA64::PSEUDO_BR_IND: {
        const MachineOperand &TgtOp = MI.getOperand(0);
        Register TargetReg = TgtOp.getReg();
        MachineBasicBlock::iterator MovInsertIt = MBB.getFirstTerminator();
        if (MovInsertIt == MBB.end())
          MovInsertIt = MI;
        BuildMI(MBB, MovInsertIt, DL, TII.get(IA64::MOV_TO_BR), IA64::B6)
            .addReg(TargetReg, getKillRegState(TgtOp.isKill()) |
                                   getUndefRegState(TgtOp.isUndef()))
            .addImm(0)
            .addReg(IA64::P0)
            .setMIFlags(MIFlags);
        BuildMI(MBB, MI, DL, TII.get(IA64::BR_UNCOND_IND_SPTK_FEW))
            .addReg(IA64::B6, RegState::Kill)
            .setMIFlags(MIFlags);
        MI.eraseFromParent();
        Changed = true;
        break;
      }

      case IA64::PSEUDO_SELECT_GR:
        expandSelectGR(MBB, MI, TII, TRI);
        MI.eraseFromParent();
        Changed = true;
        break;

      case IA64::PSEUDO_SELECT_FR:
        expandSelectFR(MBB, MI, TII, TRI);
        MI.eraseFromParent();
        Changed = true;
        break;

      case IA64::PSEUDO_GETREG: {
        Register Dst = MI.getOperand(0).getReg();
        uint64_t CVReg = static_cast<uint64_t>(MI.getOperand(1).getImm());
        const MachineRegisterInfo &MRI = MF.getRegInfo();
        if (CVReg >= 1024 && CVReg <= 1151) {
          // General registers r0..r127 (CV_IA64_IntR0..IntR127).
          MCRegister SrcReg = IA64::R0 + static_cast<unsigned>(CVReg - 1024);
          RegState SrcState =
              MRI.isReserved(SrcReg) ? RegState::NoFlags : RegState::Undef;
          BuildMI(MBB, MI, DL, TII.get(IA64::ADDS), Dst)
              .addImm(0)
              .addReg(SrcReg, SrcState)
              .addReg(IA64::P0)
              .setMIFlags(MIFlags);
        } else if (CVReg >= 3072 && CVReg <= 3135) {
          // M-unit application registers ar0..ar63.
          MCRegister ARReg = IA64::AR0 + static_cast<unsigned>(CVReg - 3072);
          BuildMI(MBB, MI, DL, TII.get(IA64::MOV_FROM_AR_M), Dst)
              .addReg(ARReg)
              .addReg(IA64::P0)
              .setMIFlags(MIFlags);
        } else if (CVReg >= 3136 && CVReg <= 3199) {
          // I-unit application registers: only ar64..ar66 and ar112..ar127
          // exist architecturally (ar67..ar111 are reserved/illegal).
          unsigned ARIdx = static_cast<unsigned>(CVReg - 3072);
          if (ARIdx > 66 && ARIdx < 112)
            report_fatal_error(
                "Reserved/illegal IA-64 application register ar" +
                Twine(ARIdx) + " in llvm.ia64.getreg");
          MCRegister ARReg = IA64::AR0 + ARIdx;
          BuildMI(MBB, MI, DL, TII.get(IA64::MOV_FROM_AR_I), Dst)
              .addReg(ARReg)
              .addReg(IA64::P0)
              .setMIFlags(MIFlags);
        } else if (CVReg >= 4096 && CVReg <= 4223) {
          // Control registers cr0..cr127.
          MCRegister CRReg = IA64::CR0 + static_cast<unsigned>(CVReg - 4096);
          BuildMI(MBB, MI, DL, TII.get(IA64::MOV_FROM_CR), Dst)
              .addReg(CRReg)
              .addReg(IA64::P0)
              .setMIFlags(MIFlags);
        } else if (CVReg >= 512 && CVReg <= 519) {
          // Branch registers b0..b7.
          MCRegister BRReg = IA64::B0 + static_cast<unsigned>(CVReg - 512);
          RegState SrcState =
              MRI.isReserved(BRReg) ? RegState::NoFlags : RegState::Undef;
          BuildMI(MBB, MI, DL, TII.get(IA64::MOV_FROM_BR), Dst)
              .addReg(BRReg, SrcState)
              .addReg(IA64::P0)
              .setMIFlags(MIFlags);
        } else if (CVReg == 1016) {
          // Instruction pointer (IP).
          BuildMI(MBB, MI, DL, TII.get(IA64::MOV_FROM_IP), Dst)
              .addReg(IA64::P0)
              .setMIFlags(MIFlags);
        } else if (CVReg == 1017) {
          // User mask (PSR.UM).
          BuildMI(MBB, MI, DL, TII.get(IA64::MOV_FROM_PSR_UM), Dst)
              .addReg(IA64::P0)
              .setMIFlags(MIFlags);
        } else if (CVReg == 1019) {
          // Processor status register (PSR).
          BuildMI(MBB, MI, DL, TII.get(IA64::MOV_FROM_PSR), Dst)
              .addReg(IA64::P0)
              .setMIFlags(MIFlags);
        } else if (CVReg == 768) {
          // All 64 predicate registers (PR).
          BuildMI(MBB, MI, DL, TII.get(IA64::MOV_FROM_PR), Dst)
              .addReg(IA64::P0)
              .setMIFlags(MIFlags);
        } else {
          // Indirect register files (Format M43: mov r1 = regfile[r3]).
          // Reuse Dst as index temporary (or r0 when Idx == 0); IA-64 M43 reads
          // r3 before writing r1 so r1 == r3 is architecturally legal.
          unsigned IndOpc = 0;
          uint64_t Idx = 0;
          if (CVReg >= 3328 && CVReg <= 3335) {
            IndOpc = IA64::MOV_FROM_CPUID;
            Idx = CVReg - 3328;
          } else if (CVReg >= 5120 && CVReg <= 5135) {
            IndOpc = IA64::MOV_FROM_PKR;
            Idx = CVReg - 5120;
          } else if (CVReg >= 6144 && CVReg <= 6151) {
            // Intel SDM Vol. 3: mov r1 = rr[r3] selects the region register
            // using the Virtual Region Number in GR[r3]{63:61}.
            IndOpc = IA64::MOV_FROM_RR;
            Idx = (CVReg - 6144) << 61;
          } else if (CVReg >= 7168 && CVReg <= 7185) {
            IndOpc = IA64::MOV_FROM_PMD;
            Idx = CVReg - 7168;
          } else if (CVReg >= 7424 && CVReg <= 7439) {
            IndOpc = IA64::MOV_FROM_PMC;
            Idx = CVReg - 7424;
          } else if (CVReg >= 8448 && CVReg <= 8455) {
            IndOpc = IA64::MOV_FROM_IBR;
            Idx = CVReg - 8448;
          } else if (CVReg >= 8576 && CVReg <= 8583) {
            IndOpc = IA64::MOV_FROM_DBR;
            Idx = CVReg - 8576;
          } else {
            report_fatal_error("Unsupported CV_IA64 register ID in "
                               "llvm.ia64.getreg: " +
                               Twine(CVReg));
          }
          Register IdxReg = IA64::R0;
          if (Idx != 0) {
            emitMovImm64(MBB, MI, DL, TII, Dst, static_cast<int64_t>(Idx),
                         MIFlags);
            IdxReg = Dst;
          }
          BuildMI(MBB, MI, DL, TII.get(IndOpc), Dst)
              .addReg(IdxReg)
              .addReg(IA64::P0)
              .setMIFlags(MIFlags);
        }
        MI.eraseFromParent();
        Changed = true;
        break;
      }

      case IA64::PSEUDO_SETREG: {
        uint64_t CVReg = static_cast<uint64_t>(MI.getOperand(0).getImm());
        const MachineOperand &ValOp = MI.getOperand(1);
        Register Val = ValOp.getReg();
        RegState ValFlags =
            getKillRegState(ValOp.isKill()) | getUndefRegState(ValOp.isUndef());
        if (CVReg >= 1024 && CVReg <= 1151) {
          // General registers r0..r127 (writes to hardwired r0 are ignored).
          if (CVReg != 1024) {
            MCRegister DstReg = IA64::R0 + static_cast<unsigned>(CVReg - 1024);
            BuildMI(MBB, MI, DL, TII.get(IA64::ADDS), DstReg)
                .addImm(0)
                .addReg(Val, ValFlags)
                .addReg(IA64::P0)
                .setMIFlags(MIFlags);
          }
        } else if (CVReg >= 3072 && CVReg <= 3135) {
          // M-unit application registers ar0..ar63.
          MCRegister ARReg = IA64::AR0 + static_cast<unsigned>(CVReg - 3072);
          BuildMI(MBB, MI, DL, TII.get(IA64::MOV_TO_AR_M), ARReg)
              .addReg(Val, ValFlags)
              .addReg(IA64::P0)
              .setMIFlags(MIFlags);
        } else if (CVReg >= 3136 && CVReg <= 3199) {
          // I-unit application registers: only ar64..ar66 and ar112..ar127
          // exist architecturally (ar67..ar111 are reserved/illegal).
          unsigned ARIdx = static_cast<unsigned>(CVReg - 3072);
          if (ARIdx > 66 && ARIdx < 112)
            report_fatal_error(
                "Reserved/illegal IA-64 application register ar" +
                Twine(ARIdx) + " in llvm.ia64.setreg");
          MCRegister ARReg = IA64::AR0 + ARIdx;
          BuildMI(MBB, MI, DL, TII.get(IA64::MOV_TO_AR_I), ARReg)
              .addReg(Val, ValFlags)
              .addReg(IA64::P0)
              .setMIFlags(MIFlags);
        } else if (CVReg >= 4096 && CVReg <= 4223) {
          // Control registers cr0..cr127.
          MCRegister CRReg = IA64::CR0 + static_cast<unsigned>(CVReg - 4096);
          BuildMI(MBB, MI, DL, TII.get(IA64::MOV_TO_CR), CRReg)
              .addReg(Val, ValFlags)
              .addReg(IA64::P0)
              .setMIFlags(MIFlags);
        } else if (CVReg >= 512 && CVReg <= 519) {
          // Branch registers b0..b7.
          MCRegister BRReg = IA64::B0 + static_cast<unsigned>(CVReg - 512);
          BuildMI(MBB, MI, DL, TII.get(IA64::MOV_TO_BR), BRReg)
              .addReg(Val, ValFlags)
              .addImm(0)
              .addReg(IA64::P0)
              .setMIFlags(MIFlags);
        } else if (CVReg == 1017) {
          // User mask (PSR.UM).
          BuildMI(MBB, MI, DL, TII.get(IA64::MOV_TO_PSR_UM))
              .addReg(Val, ValFlags)
              .addReg(IA64::P0)
              .setMIFlags(MIFlags);
        } else if (CVReg == 1019) {
          // Processor status register lower 32 bits (PSR.L).
          BuildMI(MBB, MI, DL, TII.get(IA64::MOV_TO_PSR_L))
              .addReg(Val, ValFlags)
              .addReg(IA64::P0)
              .setMIFlags(MIFlags);
        } else if (CVReg == 768) {
          // All predicate registers (PR).
          BuildMI(MBB, MI, DL, TII.get(IA64::MOV_TO_PR))
              .addReg(Val, ValFlags)
              .addImm(-1)
              .addReg(IA64::P0)
              .setMIFlags(MIFlags);
        } else {
          // Indirect register files & translation register inserts (Format M42:
          // mov regfile[r3] = r2 / itr.{i,d} {itr,dtr}[r3] = r2).
          // PSEUDO_SETREG lists Defs = [R14, R15], so picking R14 (or R15 when
          // Val == R14) guarantees an RA-safe scratch index register.
          unsigned IndOpc = 0;
          uint64_t Idx = 0;
          if (CVReg >= 5120 && CVReg <= 5135) {
            IndOpc = IA64::MOV_TO_PKR;
            Idx = CVReg - 5120;
          } else if (CVReg >= 6144 && CVReg <= 6151) {
            // Intel SDM Vol. 3: mov rr[r3] = r2 selects the region register
            // using the Virtual Region Number in GR[r3]{63:61}.
            IndOpc = IA64::MOV_TO_RR;
            Idx = (CVReg - 6144) << 61;
          } else if (CVReg >= 7168 && CVReg <= 7185) {
            IndOpc = IA64::MOV_TO_PMD;
            Idx = CVReg - 7168;
          } else if (CVReg >= 7424 && CVReg <= 7439) {
            IndOpc = IA64::MOV_TO_PMC;
            Idx = CVReg - 7424;
          } else if (CVReg >= 8192 && CVReg <= 8199) {
            IndOpc = IA64::ITR_I;
            Idx = CVReg - 8192;
          } else if (CVReg >= 8320 && CVReg <= 8327) {
            IndOpc = IA64::ITR_D;
            Idx = CVReg - 8320;
          } else if (CVReg >= 8448 && CVReg <= 8455) {
            IndOpc = IA64::MOV_TO_IBR;
            Idx = CVReg - 8448;
          } else if (CVReg >= 8576 && CVReg <= 8583) {
            IndOpc = IA64::MOV_TO_DBR;
            Idx = CVReg - 8576;
          } else {
            report_fatal_error("Unsupported CV_IA64 register ID in "
                               "llvm.ia64.setreg: " +
                               Twine(CVReg));
          }
          MCRegister IdxReg = IA64::R0;
          if (Idx != 0) {
            IdxReg = (Val == IA64::R14) ? IA64::R15 : IA64::R14;
            emitMovImm64(MBB, MI, DL, TII, IdxReg, static_cast<int64_t>(Idx),
                         MIFlags);
          }
          BuildMI(MBB, MI, DL, TII.get(IndOpc))
              .addReg(IdxReg, Idx != 0 ? RegState::Kill : RegState::NoFlags)
              .addReg(Val, ValFlags)
              .addReg(IA64::P0)
              .setMIFlags(MIFlags);
        }
        MI.eraseFromParent();
        Changed = true;
        break;
      }

      case IA64::PSEUDO_CMPXCHG1_ACQ:
      case IA64::PSEUDO_CMPXCHG2_ACQ:
      case IA64::PSEUDO_CMPXCHG4_ACQ:
      case IA64::PSEUDO_CMPXCHG8_ACQ:
      case IA64::PSEUDO_CMPXCHG1_REL:
      case IA64::PSEUDO_CMPXCHG2_REL:
      case IA64::PSEUDO_CMPXCHG4_REL:
      case IA64::PSEUDO_CMPXCHG8_REL: {
        unsigned CmpXchgOpc = IA64::CMPXCHG8_ACQ;
        switch (MI.getOpcode()) {
        case IA64::PSEUDO_CMPXCHG1_ACQ:
          CmpXchgOpc = IA64::CMPXCHG1_ACQ;
          break;
        case IA64::PSEUDO_CMPXCHG2_ACQ:
          CmpXchgOpc = IA64::CMPXCHG2_ACQ;
          break;
        case IA64::PSEUDO_CMPXCHG4_ACQ:
          CmpXchgOpc = IA64::CMPXCHG4_ACQ;
          break;
        case IA64::PSEUDO_CMPXCHG8_ACQ:
          CmpXchgOpc = IA64::CMPXCHG8_ACQ;
          break;
        case IA64::PSEUDO_CMPXCHG1_REL:
          CmpXchgOpc = IA64::CMPXCHG1_REL;
          break;
        case IA64::PSEUDO_CMPXCHG2_REL:
          CmpXchgOpc = IA64::CMPXCHG2_REL;
          break;
        case IA64::PSEUDO_CMPXCHG4_REL:
          CmpXchgOpc = IA64::CMPXCHG4_REL;
          break;
        case IA64::PSEUDO_CMPXCHG8_REL:
          CmpXchgOpc = IA64::CMPXCHG8_REL;
          break;
        default:
          llvm_unreachable("Unexpected PSEUDO_CMPXCHG opcode");
        }

        Register DstReg = MI.getOperand(0).getReg();
        const MachineOperand &PtrOp = MI.getOperand(1);
        const MachineOperand &CmpOp = MI.getOperand(2);
        const MachineOperand &SwapOp = MI.getOperand(3);
        Register PtrReg = PtrOp.getReg();
        Register CmpReg = CmpOp.getReg();
        Register SwapReg = SwapOp.getReg();

        bool CmpUsedAgain = (CmpReg == PtrReg || CmpReg == SwapReg);
        bool SamePtrSwap = (PtrReg == SwapReg);
        RegState CmpState = getUndefRegState(CmpOp.isUndef()) |
                            getKillRegState(CmpOp.isKill() && !CmpUsedAgain);
        RegState PtrState = getUndefRegState(PtrOp.isUndef()) |
                            getKillRegState(PtrOp.isKill() && !SamePtrSwap);
        RegState SwapState =
            getUndefRegState(SwapOp.isUndef()) |
            getKillRegState(SwapOp.isKill() || (SamePtrSwap && PtrOp.isKill()));

        BuildMI(MBB, MI, DL, TII.get(IA64::MOV_TO_AR_M), IA64::AR32)
            .addReg(CmpReg, CmpState)
            .addReg(IA64::P0)
            .setMIFlags(MIFlags);
        auto CmpXchgMI = BuildMI(MBB, MI, DL, TII.get(CmpXchgOpc), DstReg)
                             .addReg(PtrReg, PtrState)
                             .addReg(SwapReg, SwapState)
                             .addReg(IA64::P0)
                             .setMIFlags(MIFlags);
        CmpXchgMI.cloneMemRefs(MI);
        MI.eraseFromParent();
        Changed = true;
        break;
      }

      case IA64::PSEUDO_CMP8XCHG16_ACQ:
      case IA64::PSEUDO_CMP8XCHG16_REL: {
        unsigned CmpOpc = (MI.getOpcode() == IA64::PSEUDO_CMP8XCHG16_ACQ)
                              ? IA64::CMP8XCHG16_ACQ
                              : IA64::CMP8XCHG16_REL;
        Register DstReg = MI.getOperand(0).getReg();
        const MachineOperand &PtrOp = MI.getOperand(1);
        const MachineOperand &ExchHiOp = MI.getOperand(2);
        const MachineOperand &ExchLoOp = MI.getOperand(3);
        const MachineOperand &CmpOp = MI.getOperand(4);

        // Track uses in emission order: Cmp (ar.ccv), ExchHi (ar.csd),
        // Ptr ([r3]), ExchLo (r2). Mark RegState::Kill only on the final use
        // of any aliased physical register.
        const MachineOperand *Ops[4] = {&CmpOp, &ExchHiOp, &PtrOp, &ExchLoOp};
        RegState States[4];
        for (unsigned Idx = 0; Idx < 4; ++Idx) {
          Register R = Ops[Idx]->getReg();
          bool UsedLater = false;
          for (unsigned J = Idx + 1; J < 4; ++J) {
            if (Ops[J]->getReg() == R) {
              UsedLater = true;
              break;
            }
          }
          bool AnyKill = false;
          for (unsigned K = 0; K < 4; ++K) {
            if (Ops[K]->getReg() == R && Ops[K]->isKill()) {
              AnyKill = true;
              break;
            }
          }
          States[Idx] = getUndefRegState(Ops[Idx]->isUndef()) |
                        getKillRegState(AnyKill && !UsedLater);
        }

        BuildMI(MBB, MI, DL, TII.get(IA64::MOV_TO_AR_M), IA64::AR32)
            .addReg(CmpOp.getReg(), States[0])
            .addReg(IA64::P0)
            .setMIFlags(MIFlags);
        BuildMI(MBB, MI, DL, TII.get(IA64::MOV_TO_AR_M), IA64::AR25)
            .addReg(ExchHiOp.getReg(), States[1])
            .addReg(IA64::P0)
            .setMIFlags(MIFlags);
        auto CmpXchgMI = BuildMI(MBB, MI, DL, TII.get(CmpOpc), DstReg)
                             .addReg(PtrOp.getReg(), States[2])
                             .addReg(ExchLoOp.getReg(), States[3])
                             .addReg(IA64::P0)
                             .setMIFlags(MIFlags);
        CmpXchgMI.cloneMemRefs(MI);
        MI.eraseFromParent();
        Changed = true;
        break;
      }

      case IA64::PSEUDO_CHKSTK:
      case IA64::PSEUDO_CHKSTK_REG: {
        if (MI.getOpcode() == IA64::PSEUDO_CHKSTK) {
          int64_t Size = MI.getOperand(0).getImm();
          emitMovImm64(MBB, MI, DL, TII, IA64::R26, Size, MIFlags);
        } else {
          const MachineOperand &SizeOp = MI.getOperand(0);
          Register SizeReg = SizeOp.getReg();
          if (SizeReg != IA64::R26) {
            BuildMI(MBB, MI, DL, TII.get(IA64::ADDS), IA64::R26)
                .addImm(0)
                .addReg(SizeReg, getKillRegState(SizeOp.isKill()) |
                                     getUndefRegState(SizeOp.isUndef()))
                .addReg(IA64::P0)
                .setMIFlags(MIFlags);
          }
        }
        unsigned CallOpc = STI.hasBrLong() ? IA64::BRL_CALL_SPTK_FEW
                                           : IA64::BR_CALL_SPTK_FEW;
        BuildMI(MBB, MI, DL, TII.get(CallOpc), IA64::B7)
            .addExternalSymbol("__chkstk", IA64II::MO_CALL_TARGET)
            .addReg(IA64::P0)
            .addReg(IA64::R12, RegState::Implicit)
            .addReg(IA64::R26, RegState::Implicit)
            .addReg(IA64::R27, RegState::ImplicitDefine | RegState::Dead)
            .addReg(IA64::R28, RegState::ImplicitDefine | RegState::Dead)
            .addReg(IA64::R29, RegState::ImplicitDefine | RegState::Dead)
            .addReg(IA64::R30, RegState::ImplicitDefine | RegState::Dead)
            .addReg(IA64::P6, RegState::ImplicitDefine | RegState::Dead)
            .setMIFlags(MIFlags);
        MI.eraseFromParent();
        Changed = true;
        break;
      }

      default:
        // Replace dead or unused secondary compare predicate outputs with p0
        // while preserving IA-64's strict architectural invariant p1 != p2.
        // This also cleans up complement predicates exposed by IA64PrepareIfCvt
        // when IfConverter declined to if-convert the branch.
        if (MI.isCompare() && MI.getNumOperands() >= 2 &&
            MI.getOperand(0).isReg() && MI.getOperand(0).isDef() &&
            MI.getOperand(1).isReg() && MI.getOperand(1).isDef() &&
            IA64::PRRegClass.contains(MI.getOperand(0).getReg()) &&
            IA64::PRRegClass.contains(MI.getOperand(1).getReg())) {
          MachineOperand &P1 = MI.getOperand(0);
          MachineOperand &P2 = MI.getOperand(1);
          auto isPredUnusedAfter = [&](MCRegister PReg) -> bool {
            if (!MF.getRegInfo().tracksLiveness())
              return false;
            for (auto Fwd = I; Fwd != E; ++Fwd) {
              if (Fwd->isDebugInstr() || Fwd->isMetaInstruction())
                continue;
              unsigned FwdOpc = Fwd->getOpcode();
              if (Fwd->isInlineAsm() || FwdOpc == IA64::MOV_FROM_PR ||
                  FwdOpc == IA64::PSEUDO_PR_SAVE ||
                  FwdOpc == IA64::PSEUDO_GETREG)
                return false;
              if (Fwd->readsRegister(PReg, TRI))
                return false;
              // Only stop early on a guaranteed unconditional full overwrite
              // of PReg (never on predicated or parallel .and/.or compares).
              if (IA64InstrInfo::isDualComplementCompare(*Fwd) &&
                  (Fwd->getOperand(0).getReg() == PReg ||
                   Fwd->getOperand(1).getReg() == PReg))
                return true;
              if (!STI.getInstrInfo()->isPredicated(*Fwd)) {
                for (const MachineOperand &MO : Fwd->operands()) {
                  if (MO.isRegMask() && MO.clobbersPhysReg(PReg))
                    return true;
                }
              }
            }
            LivePhysRegs LiveOut(*TRI);
            LiveOut.addLiveOuts(MBB);
            return !LiveOut.contains(PReg);
          };

          if (P1.getReg().isPhysical() && P2.getReg().isPhysical() &&
              P1.getReg() != IA64::P0 && P2.getReg() != IA64::P0) {
            if (P1.isDead() || isPredUnusedAfter(P1.getReg().asMCReg())) {
              P1.setReg(IA64::P0);
              P1.setIsDead(true);
              P1.setIsRenamable(false);
              Changed = true;
            } else if (P2.isDead() ||
                       isPredUnusedAfter(P2.getReg().asMCReg())) {
              P2.setReg(IA64::P0);
              P2.setIsDead(true);
              P2.setIsRenamable(false);
              Changed = true;
            }
          }
          assert(P1.getReg() != P2.getReg() &&
                 "IA-64 compare must have distinct predicate targets (p1 != p2)");
        }
        break;
      }
    }
    if (NeedRecomputeLiveness && MF.getRegInfo().tracksLiveness())
      recomputeLivenessFlags(MBB);
  }

  if (shareColdDuplicateEpilogues(MF, TII, MBPI)) {
    CFGChanged = true;
    Changed = true;
  }

  IA64MFI->setExpandedPseudos(true);
  return Changed;
}

class IA64ExpandPreSchedPseudoLegacy : public MachineFunctionPass {
public:
  static char ID;

  IA64ExpandPreSchedPseudoLegacy() : MachineFunctionPass(ID) {
    initializeIA64ExpandPreSchedPseudoLegacyPass(
        *PassRegistry::getPassRegistry());
  }

  StringRef getPassName() const override {
    return "IA-64 pre-sched pseudo instruction expansion";
  }

  MachineFunctionProperties getRequiredProperties() const override {
    return MachineFunctionProperties().setNoVRegs();
  }

  bool runOnMachineFunction(MachineFunction &MF) override {
    return runIA64ExpandPreSchedPseudo(MF);
  }
};

class IA64ExpandPseudoLegacy : public MachineFunctionPass {
public:
  static char ID;

  IA64ExpandPseudoLegacy() : MachineFunctionPass(ID) {
    initializeIA64ExpandPseudoLegacyPass(*PassRegistry::getPassRegistry());
  }

  StringRef getPassName() const override {
    return "IA-64 pseudo instruction expansion";
  }

  void getAnalysisUsage(AnalysisUsage &AU) const override {
    AU.addRequired<MachineBranchProbabilityInfoWrapperPass>();
    MachineFunctionPass::getAnalysisUsage(AU);
  }

  MachineFunctionProperties getRequiredProperties() const override {
    return MachineFunctionProperties().setNoVRegs();
  }

  bool runOnMachineFunction(MachineFunction &MF) override {
    const auto &MBPI =
        getAnalysis<MachineBranchProbabilityInfoWrapperPass>().getMBPI();
    bool CFGChanged = false;
    return runIA64ExpandPseudo(MF, &MBPI, CFGChanged);
  }
};

} // end anonymous namespace

char IA64ExpandPreSchedPseudoLegacy::ID = 0;

INITIALIZE_PASS(IA64ExpandPreSchedPseudoLegacy, "ia64-expand-presched-pseudo",
                "IA-64 pre-sched pseudo instruction expansion", false, false)

FunctionPass *llvm::createIA64ExpandPreSchedPseudoPass() {
  return new IA64ExpandPreSchedPseudoLegacy();
}

PreservedAnalyses
IA64ExpandPreSchedPseudoPass::run(MachineFunction &MF,
                                  MachineFunctionAnalysisManager &MFAM) {
  MFPropsModifier _(*this, MF);
  if (!runIA64ExpandPreSchedPseudo(MF))
    return PreservedAnalyses::all();
  auto PA = getMachineFunctionPassPreservedAnalyses();
  PA.preserveSet<CFGAnalyses>();
  return PA;
}

char IA64ExpandPseudoLegacy::ID = 0;

INITIALIZE_PASS_BEGIN(IA64ExpandPseudoLegacy, "ia64-expand-pseudo",
                      "IA-64 pseudo instruction expansion", false, false)
INITIALIZE_PASS_DEPENDENCY(MachineBranchProbabilityInfoWrapperPass)
INITIALIZE_PASS_END(IA64ExpandPseudoLegacy, "ia64-expand-pseudo",
                    "IA-64 pseudo instruction expansion", false, false)

FunctionPass *llvm::createIA64ExpandPseudoPass() {
  return new IA64ExpandPseudoLegacy();
}

PreservedAnalyses
IA64ExpandPseudoPass::run(MachineFunction &MF,
                          MachineFunctionAnalysisManager &MFAM) {
  MFPropsModifier _(*this, MF);
  const auto &MBPI = MFAM.getResult<MachineBranchProbabilityAnalysis>(MF);
  bool CFGChanged = false;
  if (!runIA64ExpandPseudo(MF, &MBPI, CFGChanged))
    return PreservedAnalyses::all();
  auto PA = getMachineFunctionPassPreservedAnalyses();
  if (!CFGChanged)
    PA.preserveSet<CFGAnalyses>();
  return PA;
}
