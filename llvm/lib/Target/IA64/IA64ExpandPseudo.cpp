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
// bundle packetization (both Legacy and NPM passes).
//
//===----------------------------------------------------------------------===//

#include "IA64.h"
#include "IA64InstrInfo.h"
#include "IA64MachineFunctionInfo.h"
#include "IA64Subtarget.h"
#include "MCTargetDesc/IA64BaseInfo.h"
#include "llvm/ADT/SmallPtrSet.h"
#include "llvm/ADT/SmallVector.h"
#include "llvm/ADT/Twine.h"
#include "llvm/CodeGen/LivePhysRegs.h"
#include "llvm/CodeGen/MFPropsModifier.h"
#include "llvm/CodeGen/MachineBasicBlock.h"
#include "llvm/CodeGen/MachineFunction.h"
#include "llvm/CodeGen/MachineFunctionPass.h"
#include "llvm/CodeGen/MachineInstrBuilder.h"
#include "llvm/CodeGen/MachinePassManager.h"
#include "llvm/CodeGen/MachinePredicateAnalysis.h"
#include "llvm/CodeGen/MachineRegisterInfo.h"
#include "llvm/Support/ErrorHandling.h"
#include "llvm/Support/MathExtras.h"
#include "llvm/Target/TargetMachine.h"
#include <array>
#include <cassert>
#include <limits>

#define DEBUG_TYPE "ia64-expand-pseudo"

using namespace llvm;

namespace {

static constexpr std::array<MCRegister, 7> FPScratchPool = {
    IA64::F6, IA64::F7, IA64::F11, IA64::F12, IA64::F13, IA64::F14, IA64::F15};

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
                         int64_t Imm, uint32_t MIFlags, bool IsDead = false) {
  RegState DefState = RegState::Define | getDeadRegState(IsDead);
  if (isInt<14>(Imm)) {
    BuildMI(MBB, MBBI, DL, TII.get(IA64::ADDS))
        .addReg(DstReg, DefState)
        .addImm(Imm)
        .addReg(IA64::R0)
        .addReg(IA64::P0)
        .setMIFlags(MIFlags);
    return;
  }
  if (isInt<22>(Imm)) {
    BuildMI(MBB, MBBI, DL, TII.get(IA64::ADDL))
        .addReg(DstReg, DefState)
        .addImm(Imm)
        .addReg(IA64::R0)
        .addReg(IA64::P0)
        .setMIFlags(MIFlags);
    return;
  }
  int64_t DepImm8 = 0;
  unsigned DepPos = 0;
  unsigned DepLen = 0;
  if (IA64::matchDepZImm(static_cast<uint64_t>(Imm), DepImm8, DepPos, DepLen)) {
    BuildMI(MBB, MBBI, DL, TII.get(IA64::DEP_Z_IMM))
        .addReg(DstReg, DefState)
        .addImm(DepImm8)
        .addImm(DepPos)
        .addImm(DepLen)
        .addReg(IA64::P0)
        .setMIFlags(MIFlags);
    return;
  }
  BuildMI(MBB, MBBI, DL, TII.get(IA64::MOVL))
      .addReg(DstReg, DefState)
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
                                     bool SkipB6Def = false,
                                     bool SkipR1Def = false) {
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
      if (SkipR1Def && MO.isDef() && Reg == IA64::R1)
        continue;
      if (!MO.isDef() && (Reg == IA64::R1 || Reg == IA64::R12))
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
  MCRegister SaveGp = IA64MFI->getSaveGpRegForMBB(MBB);
  if (!SaveGp)
    return;
  BuildMI(MBB, MBBI, DL, TII.get(IA64::ADDS), IA64::R1)
      .addImm(0)
      .addReg(SaveGp)
      .addReg(IA64::P0)
      .setMIFlags(MIFlags);
}

/// Return true if control can never continue past an unconditional call at the
/// end of \p MBB (a noreturn call terminating an unreachable block with zero
/// CFG successors and no trailing real/EH instructions), making the post-call
/// GP restore (`mov r1 = rSave`) provably dead.
static bool isDeadPostCallPoint(const MachineBasicBlock &MBB,
                                MachineBasicBlock::const_iterator NextIt,
                                bool IsPred, Register QP) {
  if (IsPred && QP != IA64::P0)
    return false;
  if (!MBB.succ_empty() || MBB.isReturnBlock())
    return false;
  for (auto It = NextIt, End = MBB.end(); It != End; ++It) {
    if (It->isDebugInstr() || It->isKill())
      continue;
    return false;
  }
  return true;
}

static MachineMemOperand *makeGotMMO(MachineFunction &MF) {
  return MF.getMachineMemOperand(
      MachinePointerInfo::getGOT(MF),
      MachineMemOperand::MOLoad | MachineMemOperand::MOInvariant |
          MachineMemOperand::MODereferenceable,
      8, Align(8));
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
  RegState FinalDef = RegState::Define | getDeadRegState(DstOp.isDead());
  const MachineOperand &SymOp = MI.getOperand(1);
  unsigned char Flags = SymOp.getTargetFlags();
  bool IsFptr = (MI.getOpcode() == IA64::PSEUDO_LOAD_FPTR);
  MachineFunction &MF = *MBB.getParent();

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
        .addReg(DstReg, FinalDef)
        .addReg(DstReg, RegState::Kill)
        .addReg(IA64::P0)
        .addMemOperand(makeGotMMO(MF))
        .setMIFlags(MIFlags);
    return;
  }

  // Direct single-instruction GP-relative / section-relative / TP-relative.
  if (Flags == IA64II::MO_GPREL) {
    auto Addl =
        BuildMI(MBB, MI, DL, TII.get(IA64::ADDL)).addReg(DstReg, FinalDef);
    addSymOperandWithFlags(Addl, SymOp, IA64II::MO_GPREL);
    Addl.addReg(IA64::R1).addReg(IA64::P0).setMIFlags(MIFlags);
    return;
  }
  if (Flags == IA64II::MO_SECREL || Flags == IA64II::MO_TPREL ||
      Flags == IA64II::MO_DTPREL) {
    if (MF.getTarget().getCodeModel() == CodeModel::Large) {
      auto Movl =
          BuildMI(MBB, MI, DL, TII.get(IA64::MOVL)).addReg(DstReg, FinalDef);
      addSymOperandWithFlags(Movl, SymOp, Flags);
      Movl.addReg(IA64::P0).setMIFlags(MIFlags);
    } else {
      auto Addl =
          BuildMI(MBB, MI, DL, TII.get(IA64::ADDL)).addReg(DstReg, FinalDef);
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
                  .addReg(DstReg, FinalDef)
                  .addReg(DstReg, RegState::Kill);
    addSymOperandWithFlags(Ld, SymOp, IA64II::MO_NO_FLAG);
    Ld.addReg(IA64::P0).addMemOperand(makeGotMMO(MF)).setMIFlags(MIFlags);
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
      .addReg(DstReg, FinalDef)
      .addReg(DstReg, RegState::Kill)
      .addReg(IA64::P0)
      .addMemOperand(makeGotMMO(MF))
      .setMIFlags(MIFlags);
}

/// Expand PSEUDO_FDIV_S / PSEUDO_FDIV_D using exact IEEE-754 frcpa.s0 +
/// predicated (p6) parallel 2-FMA-per-cycle Newton-Raphson in sf1 + final
/// IEEE-rounded fma.{s,d}.s0 (Intel AN-245415 / Markstein).
static void expandFDiv(MachineBasicBlock &MBB, MachineInstr &MI,
                       const TargetInstrInfo &TII, bool IsDouble) {
  DebugLoc DL = MI.getDebugLoc();
  uint32_t MIFlags = MI.getFlags();
  Register Dst = MI.getOperand(0).getReg();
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

  // frcpa.s0 computes either an 8.886-bit reciprocal y0 in Dst (p6=1) or the
  // exact IEEE-754 special-case quotient (0, Inf, NaN, x/0) in Dst (p6=0).
  BuildMI(MBB, MI, DL, TII.get(IA64::FRCPA_S0), Dst)
      .addReg(IA64::P6, RegState::Define)
      .addReg(A, AUndef)
      .addReg(B, BUndef)
      .addReg(IA64::P0)
      .setMIFlags(MIFlags);

  if (!IsDouble) {
    // Single-precision (f32) minimum-latency 2-FMA-per-cycle sequence (5 FMA
    // stop groups, 4 paired):
    //   |e0| <= 2^-8.886 => e0^4 <= 2^-35.544 << 2^-25 (Markstein midpoint
    //   separation for p=24), so q2 = rn_24(q1 + e1*q1) is exact whenever a/b
    //   is an exact f32 (yielding r == 0 and zero spurious FE_INEXACT), and
    //   y2 (35.5-bit reciprocal) yields bit-for-bit exact IEEE-754 rounding in
    //   all 4 rounding modes and all 5 exception flags.
    // SG 1: e0 = 1 - b*y0 | q0 = a*y0
    BuildMI(MBB, MI, DL, TII.get(IA64::FNMA_S1), E)
        .addReg(B, BUndef)
        .addReg(Dst)
        .addReg(IA64::F1)
        .addReg(IA64::P6)
        .setMIFlags(MIFlags);
    BuildMI(MBB, MI, DL, TII.get(IA64::FMA_S1), Q)
        .addReg(A, AUndef)
        .addReg(Dst)
        .addReg(IA64::F0)
        .addReg(IA64::P6)
        .setMIFlags(MIFlags);
    // SG 2: q1 = q0 + e0*q0 | e1 = e0*e0
    BuildMI(MBB, MI, DL, TII.get(IA64::FMA_S1), Q)
        .addReg(E)
        .addReg(Q)
        .addReg(Q)
        .addReg(IA64::P6)
        .setMIFlags(MIFlags);
    BuildMI(MBB, MI, DL, TII.get(IA64::FMA_S1), R)
        .addReg(E)
        .addReg(E)
        .addReg(IA64::F0)
        .addReg(IA64::P6)
        .setMIFlags(MIFlags);
    // SG 3: q2 = rn_24(q1 + e1*q1) | y1 = y0 + e0*y0
    BuildMI(MBB, MI, DL, TII.get(IA64::FMA_S_S1), Q)
        .addReg(R)
        .addReg(Q)
        .addReg(Q)
        .addReg(IA64::P6)
        .setMIFlags(MIFlags);
    BuildMI(MBB, MI, DL, TII.get(IA64::FMA_S1), Y)
        .addReg(E)
        .addReg(Dst)
        .addReg(Dst)
        .addReg(IA64::P6)
        .setMIFlags(MIFlags);
    // SG 4: r = a - b*q2 (exact) | y2 = y1 + e1*y1 (35.5-bit reciprocal)
    BuildMI(MBB, MI, DL, TII.get(IA64::FNMA_S1), E)
        .addReg(B, BUndef)
        .addReg(Q)
        .addReg(A, AUndef)
        .addReg(IA64::P6)
        .setMIFlags(MIFlags);
    BuildMI(MBB, MI, DL, TII.get(IA64::FMA_S1), Y)
        .addReg(R)
        .addReg(Y)
        .addReg(Y)
        .addReg(IA64::P6)
        .setMIFlags(MIFlags);
    // SG 5: dst = rn_24(q2 + r*y2) in sf0
    BuildMI(MBB, MI, DL, TII.get(IA64::FMA_S_S0))
        .addReg(Dst,
                RegState::Define | getDeadRegState(MI.getOperand(0).isDead()))
        .addReg(E)
        .addReg(Y)
        .addReg(Q)
        .addReg(IA64::P6)
        .addReg(Dst, RegState::Implicit)
        .setMIFlags(MIFlags);
    return;
  }

  // Double-precision (f64) minimum-latency 2-FMA-per-cycle sequence (7 FMA
  // stop groups, 4 paired, 11 FMAs total):
  //   y3 reaches ~63 bits (|1 - b*y3| <= 2^-62 << 2^-54), so q = rn_53(a*y3)
  //   is exact whenever a/b is an exact f64 (r == 0, no spurious FE_INEXACT),
  //   and overlapping e3 = 1 - b*y3 / y4 = y3 + e3*y3 with q / r produces a
  //   full 64-bit reciprocal y4 for exact IEEE-754 rounding in all 4 modes.
  // SG 1: e0 = 1 - b*y0 (|e0| <= 2^-8.886)
  BuildMI(MBB, MI, DL, TII.get(IA64::FNMA_S1), E)
      .addReg(B, BUndef)
      .addReg(Dst)
      .addReg(IA64::F1)
      .addReg(IA64::P6)
      .setMIFlags(MIFlags);
  // SG 2: y1 = y0 + e0*y0 (17.8b) | e1 = e0*e0
  BuildMI(MBB, MI, DL, TII.get(IA64::FMA_S1), Y)
      .addReg(E)
      .addReg(Dst)
      .addReg(Dst)
      .addReg(IA64::P6)
      .setMIFlags(MIFlags);
  BuildMI(MBB, MI, DL, TII.get(IA64::FMA_S1), E)
      .addReg(E)
      .addReg(E)
      .addReg(IA64::F0)
      .addReg(IA64::P6)
      .setMIFlags(MIFlags);
  // SG 3: y2 = y1 + e1*y1 (35.5b) | e2 = e1*e1
  BuildMI(MBB, MI, DL, TII.get(IA64::FMA_S1), Y)
      .addReg(E)
      .addReg(Y)
      .addReg(Y)
      .addReg(IA64::P6)
      .setMIFlags(MIFlags);
  BuildMI(MBB, MI, DL, TII.get(IA64::FMA_S1), E)
      .addReg(E)
      .addReg(E)
      .addReg(IA64::F0)
      .addReg(IA64::P6)
      .setMIFlags(MIFlags);
  // SG 4: y3 = y2 + e2*y2 (~63b)
  BuildMI(MBB, MI, DL, TII.get(IA64::FMA_S1), Y)
      .addReg(E)
      .addReg(Y)
      .addReg(Y)
      .addReg(IA64::P6)
      .setMIFlags(MIFlags);
  // SG 5: q = rn_53(a*y3) in sf1 | e3 = 1 - b*y3
  BuildMI(MBB, MI, DL, TII.get(IA64::FMA_D_S1), Q)
      .addReg(A, AUndef)
      .addReg(Y)
      .addReg(IA64::F0)
      .addReg(IA64::P6)
      .setMIFlags(MIFlags);
  BuildMI(MBB, MI, DL, TII.get(IA64::FNMA_S1), R)
      .addReg(B, BUndef)
      .addReg(Y)
      .addReg(IA64::F1)
      .addReg(IA64::P6)
      .setMIFlags(MIFlags);
  // SG 6: r = a - b*q (exact residual) | y4 = y3 + e3*y3 (64-bit reciprocal)
  BuildMI(MBB, MI, DL, TII.get(IA64::FNMA_S1), E)
      .addReg(B, BUndef)
      .addReg(Q)
      .addReg(A, AUndef)
      .addReg(IA64::P6)
      .setMIFlags(MIFlags);
  BuildMI(MBB, MI, DL, TII.get(IA64::FMA_S1), Y)
      .addReg(R)
      .addReg(Y)
      .addReg(Y)
      .addReg(IA64::P6)
      .setMIFlags(MIFlags);
  // SG 7: dst = rn_53(q + r*y4) in sf0 (exact IEEE-754 rounding & flags)
  BuildMI(MBB, MI, DL, TII.get(IA64::FMA_D_S0))
      .addReg(Dst,
              RegState::Define | getDeadRegState(MI.getOperand(0).isDead()))
      .addReg(E)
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
  Register Dst = MI.getOperand(0).getReg();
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
      .addReg(Dst,
              RegState::Define | getDeadRegState(MI.getOperand(0).isDead()))
      .addReg(D)
      .addReg(H)
      .addReg(S)
      .addReg(IA64::P6)
      .addReg(Dst, RegState::Implicit)
      .setMIFlags(MIFlags);
}

/// Expand PSEUDO_{S,U}{DIV,REM,DIVREM}32 via Intel AN-245415's exact 3-FMA-SG
/// parallel 2-FMA-per-cycle 32-bit integer division with +2^-34 bias and
/// zero-divisor trap ((p15) break.m 1).
///
/// Exactness proof for all |a|, |b| <= 2^32 - 1 (b != 0), covering both
/// signed i32 ([-2^31, 2^31 - 1], including INT32_MIN / -1 = +2^31) and
/// zero-extended u32 ([0, 2^32 - 1]):
///   - Both ranges lie strictly inside signed 64-bit [-2^63, 2^63 - 1], so
///     fcvt.xf converts both operands exactly to 82-bit register-format FP.
///   - frcpa.s1 produces y0 with |e0| = |1 - b*y0| <= 2^-8.886 (or y0=+0.0,
///     p6=0 when a == 0).
///   - Setting e1 = e0^2 + 2^-34 yields:
///       q2 = q1*(1 + e1) = (a/b)*(1 - e0^2)*(1 + e0^2 + 2^-34)
///          = (a/b)*(1 + delta),  delta = 2^-34*(1 - e0^2) - e0^4.
///   - Because e0^4 <= 2^-35.544 < 2^-34, we have:
///       +3.8e-11 < delta <= 2^-34,
///     so for exact multiples a = k*b, |q2| >= |k| (never under-truncates),
///     and for non-exact quotients, delta*|a| < 2^-34 * 2^32 = 0.25 < 1
///     (never crosses the next integer boundary). Thus trunc(q2) == trunc(a/b)
///     bit-for-bit across all 2^64 32-bit signed and unsigned input pairs.
static void expandIntDivRem32(MachineBasicBlock &MBB, MachineInstr &MI,
                              const TargetInstrInfo &TII, bool IsSigned,
                              bool IsRem, bool IsDivRem) {
  DebugLoc DL = MI.getDebugLoc();
  uint32_t MIFlags = MI.getFlags();
  const MachineOperand &DstQOp = MI.getOperand(0);
  const MachineOperand &DstROp = IsDivRem ? MI.getOperand(1) : MI.getOperand(0);
  const MachineOperand &LHSOp = MI.getOperand(IsDivRem ? 2 : 1);
  const MachineOperand &RHSOp = MI.getOperand(IsDivRem ? 3 : 2);
  Register DstQ = DstQOp.getReg();
  Register DstR = DstROp.getReg();
  Register LHS = LHSOp.getReg();
  Register RHS = RHSOp.getReg();
  RegState LHSUndef = getUndefRegState(LHSOp.isUndef());
  RegState RHSUndef = getUndefRegState(RHSOp.isUndef());
  Register TmpGR = DstQ;

  if (IsDivRem) {
    assert((LHSOp.isUndef() || DstQ != LHS) &&
           (RHSOp.isUndef() || DstQ != RHS) &&
           (LHSOp.isUndef() || DstR != LHS) &&
           (RHSOp.isUndef() || DstR != RHS) && DstQ != DstR &&
           "Integer divrem outputs must be distinct earlyclobber");
  } else {
    assert((LHSOp.isUndef() || DstQ != LHS) &&
           (RHSOp.isUndef() || DstQ != RHS) &&
           "Integer div/rem dst must be earlyclobber");
  }

  // Scratch FRs (all 7 are in the pseudo's Defs list). When computing a
  // remainder, keep FB_RAW intact in F7 so xmpy.l avoids a second setf.sig.
  const bool NeedRem = IsRem || IsDivRem;
  const MCRegister FA = IA64::F6;
  const MCRegister FB_RAW = IA64::F7;
  const MCRegister FB = NeedRem ? IA64::F11 : IA64::F7;
  const MCRegister FQ = IA64::F12;
  const MCRegister FE = IA64::F13;
  const MCRegister FY = IA64::F14;
  const MCRegister FBIAS = IA64::F15;

  // Trap on zero divisor: (p15) break.m 1 (STATUS_INTEGER_DIVIDE_BY_ZERO / SIGFPE).
  // Materialize +2^-34 (register-format biased exp 0xFFFF - 34 = 0xFFDD) in
  // parallel using @earlyclobber TmpGR before the trap / FP conversion.
  BuildMI(MBB, MI, DL, TII.get(IA64::CMP_EQ_UNC))
      .addReg(IA64::P15, RegState::Define)
      .addReg(IA64::P0, RegState::Define | RegState::Dead)
      .addReg(IA64::R0)
      .addReg(RHS, RHSUndef)
      .addReg(IA64::P0)
      .setMIFlags(MIFlags);
  BuildMI(MBB, MI, DL, TII.get(IA64::ADDL), TmpGR)
      .addImm(0xFFDD)
      .addReg(IA64::R0)
      .addReg(IA64::P0)
      .setMIFlags(MIFlags);
  BuildMI(MBB, MI, DL, TII.get(IA64::SETF_SIG), FA)
      .addReg(LHS, LHSUndef)
      .addReg(IA64::P0)
      .setMIFlags(MIFlags);
  BuildMI(MBB, MI, DL, TII.get(IA64::SETF_SIG), FB_RAW)
      .addReg(RHS, RHSUndef)
      .addReg(IA64::P0)
      .setMIFlags(MIFlags);
  BuildMI(MBB, MI, DL, TII.get(IA64::BREAK_M))
      .addImm(1)
      .addReg(IA64::P15)
      .setMIFlags(MIFlags);
  BuildMI(MBB, MI, DL, TII.get(IA64::SETF_EXP), FBIAS)
      .addReg(TmpGR, RegState::Kill)
      .addReg(IA64::P0)
      .setMIFlags(MIFlags);

  // Convert both operands via fcvt.xf (exact for signed i32 & zero-ext u32).
  BuildMI(MBB, MI, DL, TII.get(IA64::FCVT_XF), FA)
      .addReg(FA)
      .addReg(IA64::P0)
      .setMIFlags(MIFlags);
  BuildMI(MBB, MI, DL, TII.get(IA64::FCVT_XF), FB)
      .addReg(FB_RAW)
      .addReg(IA64::P0)
      .setMIFlags(MIFlags);

  // frcpa.s1 puts +0.0 in FY (p6=0) when LHS == 0, or y0 ~= 1/b in FY (p6=1).
  BuildMI(MBB, MI, DL, TII.get(IA64::FRCPA_S1), FY)
      .addReg(IA64::P6, RegState::Define)
      .addReg(FA)
      .addReg(FB)
      .addReg(IA64::P0)
      .setMIFlags(MIFlags);

  // SG 1: e0 = 1 - b*y0 | q0 = a*y0
  BuildMI(MBB, MI, DL, TII.get(IA64::FNMA_S1), FE)
      .addReg(FB)
      .addReg(FY)
      .addReg(IA64::F1)
      .addReg(IA64::P6)
      .setMIFlags(MIFlags);
  BuildMI(MBB, MI, DL, TII.get(IA64::FMA_S1), FQ)
      .addReg(FA)
      .addReg(FY)
      .addReg(IA64::F0)
      .addReg(IA64::P6)
      .setMIFlags(MIFlags);
  // SG 2: q1 = q0 + e0*q0 | e1 = e0^2 + 2^-34
  BuildMI(MBB, MI, DL, TII.get(IA64::FMA_S1), FQ)
      .addReg(FE)
      .addReg(FQ)
      .addReg(FQ)
      .addReg(IA64::P6)
      .setMIFlags(MIFlags);
  BuildMI(MBB, MI, DL, TII.get(IA64::FMA_S1), FE)
      .addReg(FE)
      .addReg(FE)
      .addReg(FBIAS)
      .addReg(IA64::P6)
      .setMIFlags(MIFlags);
  // SG 3: q2 = q1 + e1*q1 (preserves FY=+0.0 when p6=0)
  BuildMI(MBB, MI, DL, TII.get(IA64::FMA_S1), FY)
      .addReg(FE)
      .addReg(FQ)
      .addReg(FQ)
      .addReg(IA64::P6)
      .addReg(FY, RegState::Implicit)
      .setMIFlags(MIFlags);

  // Truncate toward zero into 64-bit integer significand.
  BuildMI(MBB, MI, DL,
          TII.get(IsSigned ? IA64::FCVT_FX_TRUNC_S1 : IA64::FCVT_FXU_TRUNC_S1),
          FY)
      .addReg(FY)
      .addReg(IA64::P0)
      .setMIFlags(MIFlags);

  if (!IsRem || IsDivRem) {
    BuildMI(MBB, MI, DL, TII.get(IA64::GETF_SIG))
        .addReg(DstQ, RegState::Define | getDeadRegState(DstQOp.isDead()))
        .addReg(FY)
        .addReg(IA64::P0)
        .setMIFlags(MIFlags);
  }
  if (!NeedRem)
    return;

  // Exact remainder: rem = lhs - (q * rhs) using low 64-bit xmpy.l with the
  // preserved FB_RAW (co-issues directly with getf.sig DstQ for DIVREM).
  BuildMI(MBB, MI, DL, TII.get(IA64::XMA_L), FQ)
      .addReg(FY)
      .addReg(FB_RAW)
      .addReg(IA64::F0)
      .addReg(IA64::P0)
      .setMIFlags(MIFlags);
  BuildMI(MBB, MI, DL, TII.get(IA64::GETF_SIG), DstR)
      .addReg(FQ)
      .addReg(IA64::P0)
      .setMIFlags(MIFlags);
  BuildMI(MBB, MI, DL, TII.get(IA64::SUB))
      .addReg(DstR, RegState::Define | getDeadRegState(DstROp.isDead()))
      .addReg(LHS, LHSUndef)
      .addReg(DstR)
      .addReg(IA64::P0)
      .setMIFlags(MIFlags);
}

/// Expand PSEUDO_{S,U}{DIV,REM,DIVREM}64 via Intel AN-245415's exact 6-FMA-SG
/// parallel 2-FMA-per-cycle 64-bit FP Newton-Raphson in sf1 with zero-divisor
/// trap ((p15) break.m 1).
///
/// Exactness proof for all 64-bit signed & unsigned pairs (b != 0):
///   - frcpa.s1 gives |e0| <= 2^-8.886, so e0^4 <= 2^-35.544 and
///     e0^8 <= 2^-71.088 << 2^-64.
///   - Parallel refinement computes q3 = q2*(1 + e2) (|q3 - a/b| <= 2.51 ulp
///     globally across binade crossings, and <= 2.01 ulp when a/b is not just
///     below a power of two) and y2 = y1*(1 + e1) (|1 - b*y2| <= 2^-35.544),
///     then residual r3 = a - b*q3 and final quotient q4 = rn_64(q3 + r3*y2).
///   - |(q3 + r3*y2) - a/b| <= 2.51 * 2^-35.544 * ulp = 2^-34.22 * ulp
///     globally (and <= 2^-34.54 * ulp at the global minimum gap).
///   - For exact multiples a = k*b, q4 rounds to exact k (margin > 2^33x).
///   - For non-exact quotients across all 2^128 pairs, the unique minimum
///     distance from a/b to the next half-ulp rounding midpoint above it is
///     2^-33 * ulp (at a = 2^64 - 2, b = 2^32 - 1, where |q3 - a/b| <= 2.01 ulp
///     gives a 2.90x safety margin; near power-of-two boundaries the gap is
///     0.5 ulp). Thus trunc(q4) == trunc(a/b) bit-for-bit across all 64-bit
///     signed and unsigned inputs.
static void expandIntDivRem64(MachineBasicBlock &MBB, MachineInstr &MI,
                              const TargetInstrInfo &TII, bool IsSigned,
                              bool IsRem, bool IsDivRem) {
  DebugLoc DL = MI.getDebugLoc();
  uint32_t MIFlags = MI.getFlags();
  const MachineOperand &DstQOp = MI.getOperand(0);
  const MachineOperand &DstROp = IsDivRem ? MI.getOperand(1) : MI.getOperand(0);
  const MachineOperand &LHSOp = MI.getOperand(IsDivRem ? 2 : 1);
  const MachineOperand &RHSOp = MI.getOperand(IsDivRem ? 3 : 2);
  Register DstQ = DstQOp.getReg();
  Register DstR = DstROp.getReg();
  Register LHS = LHSOp.getReg();
  Register RHS = RHSOp.getReg();
  RegState LHSUndef = getUndefRegState(LHSOp.isUndef());
  RegState RHSUndef = getUndefRegState(RHSOp.isUndef());

  if (IsDivRem) {
    assert((LHSOp.isUndef() || DstQ != LHS) &&
           (RHSOp.isUndef() || DstQ != RHS) &&
           (LHSOp.isUndef() || DstR != LHS) &&
           (RHSOp.isUndef() || DstR != RHS) && DstQ != DstR &&
           "Integer divrem outputs must be distinct earlyclobber");
  } else {
    assert((LHSOp.isUndef() || DstQ != LHS) &&
           (RHSOp.isUndef() || DstQ != RHS) &&
           "Integer div/rem dst must be earlyclobber");
  }

  // Scratch FR assignment (all registers are in the pseudo's Defs list).
  // For REM/DIVREM, keep FB_RAW in F10 so xmpy.l avoids a second setf.sig.
  const bool NeedRem = IsRem || IsDivRem;
  const MCRegister FA = IA64::F6;
  const MCRegister FB = IA64::F7;
  const MCRegister FB_RAW = NeedRem ? IA64::F10 : IA64::F7;
  const MCRegister FE0 = IA64::F11;
  const MCRegister FE1 = IA64::F12;
  const MCRegister FE2 = IA64::F13;
  const MCRegister FQ = IA64::F14;
  const MCRegister FY = IA64::F15;

  // Trap on zero divisor: (p15) break.m 1 (STATUS_INTEGER_DIVIDE_BY_ZERO / SIGFPE).
  // Emit both non-trapping setf.sig transfers ahead of break.m 1 so they
  // co-issue with cmp.eq.unc in Cycle 0 (matching expandIntDivRem32).
  BuildMI(MBB, MI, DL, TII.get(IA64::CMP_EQ_UNC))
      .addReg(IA64::P15, RegState::Define)
      .addReg(IA64::P0, RegState::Define | RegState::Dead)
      .addReg(IA64::R0)
      .addReg(RHS, RHSUndef)
      .addReg(IA64::P0)
      .setMIFlags(MIFlags);
  BuildMI(MBB, MI, DL, TII.get(IA64::SETF_SIG), FA)
      .addReg(LHS, LHSUndef)
      .addReg(IA64::P0)
      .setMIFlags(MIFlags);
  BuildMI(MBB, MI, DL, TII.get(IA64::SETF_SIG), FB_RAW)
      .addReg(RHS, RHSUndef)
      .addReg(IA64::P0)
      .setMIFlags(MIFlags);
  BuildMI(MBB, MI, DL, TII.get(IA64::BREAK_M))
      .addImm(1)
      .addReg(IA64::P15)
      .setMIFlags(MIFlags);

  if (IsSigned) {
    BuildMI(MBB, MI, DL, TII.get(IA64::FCVT_XF), FA)
        .addReg(FA)
        .addReg(IA64::P0)
        .setMIFlags(MIFlags);
    BuildMI(MBB, MI, DL, TII.get(IA64::FCVT_XF), FB)
        .addReg(FB_RAW)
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
        .addReg(FB_RAW)
        .addReg(IA64::F1)
        .addReg(IA64::F0)
        .addReg(IA64::P0)
        .setMIFlags(MIFlags);
  }

  // frcpa.s1 puts +0.0 in FY (p6=0) when LHS == 0, or y0 ~= 1/b in FY (p6=1).
  BuildMI(MBB, MI, DL, TII.get(IA64::FRCPA_S1), FY)
      .addReg(IA64::P6, RegState::Define)
      .addReg(FA)
      .addReg(FB)
      .addReg(IA64::P0)
      .setMIFlags(MIFlags);

  // SG 1: e0 = 1 - b*y0 | q0 = a*y0
  BuildMI(MBB, MI, DL, TII.get(IA64::FNMA_S1), FE0)
      .addReg(FB)
      .addReg(FY)
      .addReg(IA64::F1)
      .addReg(IA64::P6)
      .setMIFlags(MIFlags);
  BuildMI(MBB, MI, DL, TII.get(IA64::FMA_S1), FQ)
      .addReg(FA)
      .addReg(FY)
      .addReg(IA64::F0)
      .addReg(IA64::P6)
      .setMIFlags(MIFlags);
  // SG 2: q1 = q0 + e0*q0 | e1 = e0*e0
  BuildMI(MBB, MI, DL, TII.get(IA64::FMA_S1), FQ)
      .addReg(FE0)
      .addReg(FQ)
      .addReg(FQ)
      .addReg(IA64::P6)
      .setMIFlags(MIFlags);
  BuildMI(MBB, MI, DL, TII.get(IA64::FMA_S1), FE1)
      .addReg(FE0)
      .addReg(FE0)
      .addReg(IA64::F0)
      .addReg(IA64::P6)
      .setMIFlags(MIFlags);
  // SG 3: q2 = q1 + e1*q1 | e2 = e1*e1
  BuildMI(MBB, MI, DL, TII.get(IA64::FMA_S1), FQ)
      .addReg(FE1)
      .addReg(FQ)
      .addReg(FQ)
      .addReg(IA64::P6)
      .setMIFlags(MIFlags);
  BuildMI(MBB, MI, DL, TII.get(IA64::FMA_S1), FE2)
      .addReg(FE1)
      .addReg(FE1)
      .addReg(IA64::F0)
      .addReg(IA64::P6)
      .setMIFlags(MIFlags);
  // SG 4: q3 = q2 + e2*q2 (~63b) | y1 = y0 + e0*y0 (17.8b)
  BuildMI(MBB, MI, DL, TII.get(IA64::FMA_S1), FQ)
      .addReg(FE2)
      .addReg(FQ)
      .addReg(FQ)
      .addReg(IA64::P6)
      .setMIFlags(MIFlags);
  BuildMI(MBB, MI, DL, TII.get(IA64::FMA_S1), FY)
      .addReg(FE0)
      .addReg(FY)
      .addReg(FY)
      .addReg(IA64::P6)
      .setMIFlags(MIFlags);
  // SG 5: r3 = a - b*q3 (reuses dead FE2) | y2 = y1 + e1*y1 (35.5b)
  BuildMI(MBB, MI, DL, TII.get(IA64::FNMA_S1), FE2)
      .addReg(FB)
      .addReg(FQ)
      .addReg(FA)
      .addReg(IA64::P6)
      .setMIFlags(MIFlags);
  BuildMI(MBB, MI, DL, TII.get(IA64::FMA_S1), FY)
      .addReg(FE1)
      .addReg(FY)
      .addReg(FY)
      .addReg(IA64::P6)
      .setMIFlags(MIFlags);
  // SG 6: q4 = rn_64(q3 + r3*y2) (explicitly reads FY, preserving +0.0 if p6=0)
  BuildMI(MBB, MI, DL, TII.get(IA64::FMA_S1), FY)
      .addReg(FE2)
      .addReg(FY)
      .addReg(FQ)
      .addReg(IA64::P6)
      .setMIFlags(MIFlags);

  // Truncate toward zero into 64-bit integer significand.
  BuildMI(MBB, MI, DL,
          TII.get(IsSigned ? IA64::FCVT_FX_TRUNC_S1 : IA64::FCVT_FXU_TRUNC_S1),
          FY)
      .addReg(FY)
      .addReg(IA64::P0)
      .setMIFlags(MIFlags);

  if (!IsRem || IsDivRem) {
    BuildMI(MBB, MI, DL, TII.get(IA64::GETF_SIG))
        .addReg(DstQ, RegState::Define | getDeadRegState(DstQOp.isDead()))
        .addReg(FY)
        .addReg(IA64::P0)
        .setMIFlags(MIFlags);
  }
  if (!NeedRem)
    return;

  // Exact remainder: rem = lhs - (q * rhs) using low 64-bit xmpy.l with the
  // preserved FB_RAW (co-issues directly with getf.sig DstQ for DIVREM).
  BuildMI(MBB, MI, DL, TII.get(IA64::XMA_L), FQ)
      .addReg(FY)
      .addReg(FB_RAW)
      .addReg(IA64::F0)
      .addReg(IA64::P0)
      .setMIFlags(MIFlags);
  BuildMI(MBB, MI, DL, TII.get(IA64::GETF_SIG), DstR)
      .addReg(FQ)
      .addReg(IA64::P0)
      .setMIFlags(MIFlags);
  BuildMI(MBB, MI, DL, TII.get(IA64::SUB))
      .addReg(DstR, RegState::Define | getDeadRegState(DstROp.isDead()))
      .addReg(LHS, LHSUndef)
      .addReg(DstR)
      .addReg(IA64::P0)
      .setMIFlags(MIFlags);
}

/// Expand PSEUDO_COPY_BR (BR -> BR copy) through a dead volatile static GR,
/// falling back to the dedicated compacted RSE stacked local (ScratchBRReg
/// from reserved r112) when all volatile static GRs are live or reserved.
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

  // Fallback when all volatile static GRs are live or reserved (or liveness is
  // not tracked): use the dedicated compacted stacked local GR reserved from
  // IA64::R112 by IA64RSEFrameFinalizer. This never adjusts sp (r12) inside
  // the function body, preserving SCRA fixed-frame unwind invariants.
  if (!DeadTmp)
    DeadTmp = MBB.getParent()
                  ->getInfo<IA64MachineFunctionInfo>()
                  ->getScratchBRRegForMBB(MBB);
  assert(DeadTmp.isValid() &&
         "Expected dead volatile GR or reserved RSE scratch GR for "
         "PSEUDO_COPY_BR");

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
}

static bool expandEarlyPseudoImpl(MachineInstr &MI, const IA64Subtarget &STI,
                                  const TargetInstrInfo &TII) {
  MachineBasicBlock &MBB = *MI.getParent();
  DebugLoc DL = MI.getDebugLoc();
  uint32_t MIFlags = MI.getFlags();
  switch (MI.getOpcode()) {
  default:
    return false;
  case IA64::PSEUDO_MOV_IMM64: {
    const MachineOperand &DstOp = MI.getOperand(0);
    emitMovImm64(MBB, MI, DL, TII, DstOp.getReg(), MI.getOperand(1).getImm(),
                 MIFlags, DstOp.isDead());
    MI.eraseFromParent();
    return true;
  }
  case IA64::PSEUDO_LOAD_GLOBAL_ADDR:
  case IA64::PSEUDO_LOAD_FPTR:
    expandLoadSymbolAddr(MBB, MI, STI, TII);
    MI.eraseFromParent();
    return true;
  case IA64::PSEUDO_FDIV_S:
  case IA64::PSEUDO_FDIV_D:
    expandFDiv(MBB, MI, TII, MI.getOpcode() == IA64::PSEUDO_FDIV_D);
    MI.eraseFromParent();
    return true;
  case IA64::PSEUDO_FSQRT_S:
  case IA64::PSEUDO_FSQRT_D:
    expandFSqrt(MBB, MI, TII, MI.getOpcode() == IA64::PSEUDO_FSQRT_D);
    MI.eraseFromParent();
    return true;
  }
}

/// Verify that along every CFG path reaching \p CheckMI (bounded to 32 blocks),
/// the immediately preceding definition/clobber of \p DstReg is a matching
/// ALAT-allocating load (`ld*.a`/`ld*.sa` with CheckClr == \p CheckOpc) with no
/// intervening `invala`/`invala.e` invalidation or RA copy/spill redefinition.
static bool verifyDirectALATAllocReaches(const MachineInstr &CheckMI,
                                         MCRegister DstReg, unsigned CheckOpc,
                                         MCRegister QPReg,
                                         const TargetRegisterInfo *TRI) {
  const MachineBasicBlock *StartMBB = CheckMI.getParent();
  if (!StartMBB)
    return false;

  SmallPtrSet<const MachineBasicBlock *, 32> VisitedFull;
  SmallVector<std::pair<const MachineBasicBlock *,
                        MachineBasicBlock::const_iterator>,
              16>
      Worklist;
  Worklist.push_back({StartMBB, CheckMI.getIterator()});

  while (!Worklist.empty()) {
    auto [CurMBB, EndIt] = Worklist.pop_back_val();
    const bool InStartSlice = (CurMBB == StartMBB && EndIt != CurMBB->end());
    bool QPModified = false;
    bool FoundAlloc = false;

    auto It = EndIt;
    while (It != CurMBB->begin()) {
      --It;
      const MachineInstr &Cur = *It;
      if (Cur.isDebugInstr() || Cur.isMetaInstruction())
        continue;

      // On IA-64, ALAT entries are indexed by 7-bit architectural register
      // number (not RSE frame). Any intervening call, inline asm, or
      // modulo-scheduled loop branch (which rotates registers / alters ALAT
      // tag correspondence) may overwrite or invalidate the ALAT entry for
      // DstReg without listing DstReg as a def.
      if (Cur.isCall() || Cur.isInlineAsm() ||
          IA64::isModSchedBranch(Cur.getDesc().TSFlags))
        return false;

      unsigned CurOpc = Cur.getOpcode();
      IA64::ALATKind CurALAT = IA64::getALATKind(Cur.getDesc().TSFlags);
      if (CurALAT == IA64::ALAT_InvalAll)
        return false;
      if (CurALAT == IA64::ALAT_InvalEntry && Cur.getNumOperands() >= 1 &&
          Cur.getOperand(0).isReg() && Cur.getOperand(0).getReg() == DstReg)
        return false;

      if (Cur.modifiesRegister(DstReg, TRI)) {
        uint64_t TS = Cur.getDesc().TSFlags;
        if (IA64::getALATKind(TS) != IA64::ALAT_Alloc ||
            Cur.getNumOperands() < 1 || !Cur.getOperand(0).isReg() ||
            Cur.getOperand(0).getReg() != DstReg ||
            IA64InstrInfo::getSpecLoadCheckClrOpcode(CurOpc) != CheckOpc)
          return false;

        MCRegister DefQP = IA64::P0;
        int PIdx = Cur.findFirstPredOperandIdx();
        if (PIdx != -1 && Cur.getOperand(PIdx).isReg() &&
            Cur.getOperand(PIdx).getReg().isPhysical())
          DefQP = Cur.getOperand(PIdx).getReg().asMCReg();

        if (DefQP != IA64::P0 &&
            !(InStartSlice && !QPModified && DefQP == QPReg))
          return false;

        FoundAlloc = true;
        break;
      }

      if (InStartSlice && QPReg != IA64::P0 &&
          IA64InstrInfo::instrClobbersPredReg(Cur, QPReg, TRI))
        QPModified = true;
    }

    if (FoundAlloc)
      continue;

    if (CurMBB->pred_empty())
      return false;

    for (const MachineBasicBlock *Pred : CurMBB->predecessors()) {
      if (VisitedFull.insert(Pred).second) {
        if (VisitedFull.size() > 32)
          return false;
        Worklist.push_back({Pred, Pred->end()});
      }
    }
  }

  return true;
}

static bool runIA64ExpandPseudo(MachineFunction &MF) {
  const IA64Subtarget &STI = MF.getSubtarget<IA64Subtarget>();
  const TargetInstrInfo &TII = *STI.getInstrInfo();
  IA64MachineFunctionInfo *IA64MFI = MF.getInfo<IA64MachineFunctionInfo>();

  bool Changed = false;
  DenseMap<const Function *, bool> GpClobberCache;

  for (MachineBasicBlock &MBB : MF) {
    // Lazily build a Predicate Partition Graph only for blocks that contain a
    // predicated direct call so adjacent mutually-exclusive calls can share a
    // single deferred GP restore and co-issue in one .mbb bundle.
    bool HasPredCall = llvm::any_of(MBB, [](const MachineInstr &I) {
      unsigned Opc = I.getOpcode();
      return Opc == IA64::PSEUDO_CALL_DIRECT_PRED ||
             Opc == IA64::PSEUDO_CALL_LONG_PRED;
    });
    MachinePredicateGraph MPG;
    if (HasPredCall)
      MPG.build(MBB, TII, *STI.getRegisterInfo());

    SmallVector<MachinePredicateGraph::PredID, 4> DeferredCallPreds;
    bool PendingGPRestore = false;

    for (auto I = MBB.begin(), E = MBB.end(); I != E;) {
      MachineInstr &MI = *I++;
      DebugLoc DL = MI.getDebugLoc();
      uint32_t MIFlags = MI.getFlags();

      if (expandEarlyPseudoImpl(MI, STI, TII)) {
        Changed = true;
        continue;
      }

      switch (MI.getOpcode()) {
      case IA64::PSEUDO_COPY_BR:
        expandCopyBR(MBB, MI, TII, STI.getRegisterInfo());
        MI.eraseFromParent();
        Changed = true;
        break;

      case IA64::PSEUDO_SDIV32:
        expandIntDivRem32(MBB, MI, TII, /*IsSigned=*/true, /*IsRem=*/false,
                          /*IsDivRem=*/false);
        MI.eraseFromParent();
        Changed = true;
        break;

      case IA64::PSEUDO_UDIV32:
        expandIntDivRem32(MBB, MI, TII, /*IsSigned=*/false, /*IsRem=*/false,
                          /*IsDivRem=*/false);
        MI.eraseFromParent();
        Changed = true;
        break;

      case IA64::PSEUDO_SREM32:
        expandIntDivRem32(MBB, MI, TII, /*IsSigned=*/true, /*IsRem=*/true,
                          /*IsDivRem=*/false);
        MI.eraseFromParent();
        Changed = true;
        break;

      case IA64::PSEUDO_UREM32:
        expandIntDivRem32(MBB, MI, TII, /*IsSigned=*/false, /*IsRem=*/true,
                          /*IsDivRem=*/false);
        MI.eraseFromParent();
        Changed = true;
        break;

      case IA64::PSEUDO_SDIVREM32:
        expandIntDivRem32(MBB, MI, TII, /*IsSigned=*/true, /*IsRem=*/true,
                          /*IsDivRem=*/true);
        MI.eraseFromParent();
        Changed = true;
        break;

      case IA64::PSEUDO_UDIVREM32:
        expandIntDivRem32(MBB, MI, TII, /*IsSigned=*/false, /*IsRem=*/true,
                          /*IsDivRem=*/true);
        MI.eraseFromParent();
        Changed = true;
        break;

      case IA64::PSEUDO_SDIV64:
        expandIntDivRem64(MBB, MI, TII, /*IsSigned=*/true, /*IsRem=*/false,
                          /*IsDivRem=*/false);
        MI.eraseFromParent();
        Changed = true;
        break;

      case IA64::PSEUDO_UDIV64:
        expandIntDivRem64(MBB, MI, TII, /*IsSigned=*/false, /*IsRem=*/false,
                          /*IsDivRem=*/false);
        MI.eraseFromParent();
        Changed = true;
        break;

      case IA64::PSEUDO_SREM64:
        expandIntDivRem64(MBB, MI, TII, /*IsSigned=*/true, /*IsRem=*/true,
                          /*IsDivRem=*/false);
        MI.eraseFromParent();
        Changed = true;
        break;

      case IA64::PSEUDO_UREM64:
        expandIntDivRem64(MBB, MI, TII, /*IsSigned=*/false, /*IsRem=*/true,
                          /*IsDivRem=*/false);
        MI.eraseFromParent();
        Changed = true;
        break;

      case IA64::PSEUDO_SDIVREM64:
        expandIntDivRem64(MBB, MI, TII, /*IsSigned=*/true, /*IsRem=*/true,
                          /*IsDivRem=*/true);
        MI.eraseFromParent();
        Changed = true;
        break;

      case IA64::PSEUDO_UDIVREM64:
        expandIntDivRem64(MBB, MI, TII, /*IsSigned=*/false, /*IsRem=*/true,
                          /*IsDivRem=*/true);
        MI.eraseFromParent();
        Changed = true;
        break;

      case IA64::PSEUDO_CALL_DIRECT:
      case IA64::PSEUDO_CALL_LONG:
      case IA64::PSEUDO_CALL_DIRECT_PRED:
      case IA64::PSEUDO_CALL_LONG_PRED: {
        unsigned Opc = MI.getOpcode();
        bool IsLong = (Opc == IA64::PSEUDO_CALL_LONG ||
                       Opc == IA64::PSEUDO_CALL_LONG_PRED);
        bool IsPred = (Opc == IA64::PSEUDO_CALL_DIRECT_PRED ||
                       Opc == IA64::PSEUDO_CALL_LONG_PRED);
        Register QP = IsPred ? MI.getOperand(1).getReg() : Register(IA64::P0);
        RegState QPState =
            IsPred ? (getKillRegState(MI.getOperand(1).isKill()) |
                      getUndefRegState(MI.getOperand(1).isUndef()))
                   : RegState::NoFlags;
        unsigned CallOpc =
            IsLong ? IA64::BRL_CALL_SPTK_MANY : IA64::BR_CALL_SPTK_MANY;
        auto CallMI = BuildMI(MBB, MI, DL, TII.get(CallOpc), IA64::B0)
                          .add(MI.getOperand(0))
                          .addReg(QP, QPState)
                          .addReg(IA64::R1, RegState::Implicit)
                          .addReg(IA64::R12, RegState::Implicit)
                          .setMIFlags(MIFlags);
        copyCallImplicitOperands(MI, CallMI);

        bool ClobbersGP =
            IA64InstrInfo::callClobbersGP(MI, STI, &GpClobberCache);
        PendingGPRestore |= ClobbersGP;

        // If this is a predicated direct call and the next non-debug/non-meta
        // instruction is also a predicated direct call provably disjoint from
        // every call in the current run, defer the single unconditional GP
        // restore until after the run so both calls pack into one .mbb bundle.
        bool DeferRestore = false;
        if (IsPred && HasPredCall) {
          DeferredCallPreds.push_back(MPG.getInstPredicate(MI));
          for (auto Look = I; Look != E; ++Look) {
            if (Look->isDebugInstr() || Look->isMetaInstruction())
              continue;
            unsigned LookOpc = Look->getOpcode();
            if (LookOpc == IA64::PSEUDO_CALL_DIRECT_PRED ||
                LookOpc == IA64::PSEUDO_CALL_LONG_PRED) {
              MachinePredicateGraph::PredID LookPred =
                  MPG.getInstPredicate(*Look);
              DeferRestore = llvm::all_of(
                  DeferredCallPreds, [&](MachinePredicateGraph::PredID PrevP) {
                    return MPG.isDisjoint(PrevP, LookPred);
                  });
            }
            break;
          }
        }
        if (!DeferRestore) {
          if (PendingGPRestore && !isDeadPostCallPoint(MBB, I, IsPred, QP))
            emitGPRestoreIfNeeded(MBB, MI, DL, TII, IA64MFI, MIFlags);
          PendingGPRestore = false;
          DeferredCallPreds.clear();
        }
        MI.eraseFromParent();
        Changed = true;
        break;
      }

      case IA64::PSEUDO_CALL_INDIRECT:
      case IA64::PSEUDO_TAIL_CALL_IND: {
        const bool IsTailInd = MI.getOpcode() == IA64::PSEUDO_TAIL_CALL_IND;
        const MachineOperand &FptrOp = MI.getOperand(0);
        Register FptrReg = FptrOp.getReg();
        RegState FptrUndef = getUndefRegState(FptrOp.isUndef());
        const TargetRegisterInfo *TRI = STI.getRegisterInfo();
        const MachineRegisterInfo &MRI = MF.getRegInfo();

        // Preserve liveness of FptrReg into BR_CALL_IND if it aliases any
        // implicit call use (e.g., sret in r8, or r1/r12).
        bool FptrUsedByCall = (FptrReg == IA64::R1 || FptrReg == IA64::R12);
        for (unsigned OpI = 1, OpE = MI.getNumOperands(); OpI < OpE; ++OpI) {
          const MachineOperand &MO = MI.getOperand(OpI);
          if (MO.isReg() && MO.isUse() && !MO.isUndef() &&
              TRI->regsOverlap(MO.getReg(), FptrReg)) {
            FptrUsedByCall = true;
            break;
          }
        }
        bool KillFptr = FptrOp.isKill() && !FptrUsedByCall;

        const uint32_t *CallRegMask = nullptr;
        for (const MachineOperand &MO : MI.operands()) {
          if (MO.isRegMask()) {
            CallRegMask = MO.getRegMask();
            break;
          }
        }
        const bool NeedGpAddrReg = !STI.hasConstantGP() && !STI.hasAutoPIC();
        MachineMemOperand *EntryMMO = nullptr;
        MachineMemOperand *GpMMO = nullptr;
        if (!MI.memoperands_empty()) {
          MachineMemOperand *DescMMO = *MI.memoperands_begin();
          EntryMMO = MF.getMachineMemOperand(DescMMO, /*Offset=*/0, /*Size=*/8);
          if (NeedGpAddrReg)
            GpMMO = MF.getMachineMemOperand(DescMMO, /*Offset=*/8, /*Size=*/8);
        }

        // Pick distinct call-clobbered scratch GRs from r14..r31 untouched
        // (or least recently touched) in the current region before MI so
        // `ld8 EntryReg = [FptrReg]` + `mov b6 = EntryReg` have zero fake
        // WAR/WAW anti-dependencies with outgoing argument setup.
        static constexpr MCRegister VolatileScratchPool[] = {
            IA64::R14, IA64::R15, IA64::R16, IA64::R17, IA64::R18, IA64::R19,
            IA64::R20, IA64::R21, IA64::R22, IA64::R23, IA64::R24, IA64::R25,
            IA64::R26, IA64::R27, IA64::R28, IA64::R29, IA64::R30, IA64::R31};
        static constexpr MCRegister FallbackScratchPool[] = {
            IA64::R2, IA64::R3, IA64::R9, IA64::R10, IA64::R11, IA64::R8};
        constexpr unsigned NumPool =
            static_cast<unsigned>(std::size(VolatileScratchPool));
        std::array<unsigned, NumPool> LastSeenDist;
        LastSeenDist.fill(std::numeric_limits<unsigned>::max());
        unsigned Dist = 0;
        for (MachineBasicBlock::reverse_iterator
                 BackIt = std::next(MI.getReverseIterator()),
                 BackEnd = MBB.rend();
             BackIt != BackEnd && Dist < 32; ++BackIt) {
          const MachineInstr &Prev = *BackIt;
          if (Prev.isDebugInstr() || Prev.isMetaInstruction())
            continue;
          if (Prev.isCall() || Prev.isInlineAsm() || Prev.isBranch() ||
              Prev.isReturn())
            break;
          ++Dist;
          for (unsigned K = 0; K < NumPool; ++K) {
            if (LastSeenDist[K] != std::numeric_limits<unsigned>::max())
              continue;
            MCRegister Cand = VolatileScratchPool[K];
            if (Prev.readsRegister(Cand, TRI) ||
                Prev.modifiesRegister(Cand, TRI))
              LastSeenDist[K] = Dist;
          }
        }

        auto isUsableScratch = [&](MCRegister Cand) -> bool {
          if (TRI->regsOverlap(Cand, FptrReg) || MRI.isReserved(Cand))
            return false;
          if (!IsTailInd) {
            if (CallRegMask) {
              if (!MachineOperand::clobbersPhysReg(CallRegMask, Cand))
                return false;
            } else if (Cand != IA64::R14 && Cand != IA64::R15 &&
                       Cand != IA64::R16) {
              return false;
            }
          }
          return !MI.readsRegister(Cand, TRI);
        };

        MCRegister EntryReg, GpAddrReg;
        unsigned BestEntryDist = 0, BestGpDist = 0;
        for (unsigned K = 0; K < NumPool; ++K) {
          MCRegister Cand = VolatileScratchPool[K];
          if (!isUsableScratch(Cand))
            continue;
          unsigned D = LastSeenDist[K];
          if (!EntryReg || D > BestEntryDist) {
            if (NeedGpAddrReg && EntryReg &&
                (!GpAddrReg || BestEntryDist > BestGpDist)) {
              GpAddrReg = EntryReg;
              BestGpDist = BestEntryDist;
            }
            EntryReg = Cand;
            BestEntryDist = D;
          } else if (NeedGpAddrReg && (!GpAddrReg || D > BestGpDist)) {
            GpAddrReg = Cand;
            BestGpDist = D;
          }
        }
        // Fallback for aggressive -ia64-fixed-range reservations of r14..r31.
        if (!EntryReg || (NeedGpAddrReg && !GpAddrReg)) {
          for (MCRegister Cand : FallbackScratchPool) {
            if (Cand == EntryReg || Cand == GpAddrReg || !isUsableScratch(Cand))
              continue;
            if (!EntryReg)
              EntryReg = Cand;
            else if (NeedGpAddrReg && !GpAddrReg)
              GpAddrReg = Cand;
          }
        }
        if (!EntryReg || (NeedGpAddrReg && !GpAddrReg))
          report_fatal_error(
              "No available scratch registers for IA-64 indirect call");
        assert(!NeedGpAddrReg || EntryReg != GpAddrReg);

        // Load 16-byte function descriptor { EntryVA, CalleeGP }. Under
        // -mconstant-gp / -mauto-pic, GP (r1) is constant across all callees
        // so skip reloading r1 from plabel[1].
        if (STI.hasConstantGP() || STI.hasAutoPIC()) {
          auto LdEntry =
              BuildMI(MBB, MI, DL, TII.get(IA64::LD8), EntryReg)
                  .addReg(FptrReg, FptrUndef | getKillRegState(KillFptr))
                  .addReg(IA64::P0)
                  .setMIFlags(MIFlags);
          if (EntryMMO)
            LdEntry.addMemOperand(EntryMMO);
        } else {
          auto LdEntry = BuildMI(MBB, MI, DL, TII.get(IA64::LD8), EntryReg)
                             .addReg(FptrReg, FptrUndef)
                             .addReg(IA64::P0)
                             .setMIFlags(MIFlags);
          if (EntryMMO)
            LdEntry.addMemOperand(EntryMMO);
          BuildMI(MBB, MI, DL, TII.get(IA64::ADDS), GpAddrReg)
              .addImm(8)
              .addReg(FptrReg, FptrUndef | getKillRegState(KillFptr))
              .addReg(IA64::P0)
              .setMIFlags(MIFlags);
          auto LdGp = BuildMI(MBB, MI, DL, TII.get(IA64::LD8), IA64::R1)
                          .addReg(GpAddrReg, RegState::Kill)
                          .addReg(IA64::P0)
                          .setMIFlags(MIFlags);
          if (GpMMO)
            LdGp.addMemOperand(GpMMO);
        }
        BuildMI(MBB, MI, DL, TII.get(IA64::MOV_TO_BR), IA64::B6)
            .addReg(EntryReg, RegState::Kill)
            .addImm(0)
            .addReg(IA64::P0)
            .setMIFlags(MIFlags);

        if (IsTailInd) {
          auto BrMI =
              BuildMI(MBB, MI, DL, TII.get(IA64::BR_COND_IND_SPTK_MANY))
                  .addReg(IA64::B6, RegState::Kill)
                  .addReg(IA64::P0)
                  .addReg(IA64::B0, RegState::Implicit)
                  .addReg(IA64::R1, RegState::Implicit)
                  .addReg(IA64::R12, RegState::Implicit)
                  .setMIFlags(MIFlags);
          copyCallImplicitOperands(MI, BrMI, /*SkipB6Def=*/true,
                                   /*SkipR1Def=*/true);
        } else {
          auto CallMI =
              BuildMI(MBB, MI, DL, TII.get(IA64::BR_CALL_IND_SPTK_MANY),
                      IA64::B0)
                  .addReg(IA64::B6, RegState::Kill)
                  .addReg(IA64::P0)
                  .addReg(IA64::R1, RegState::Implicit)
                  .addReg(IA64::R12, RegState::Implicit)
                  .setMIFlags(MIFlags);
          copyCallImplicitOperands(MI, CallMI, /*SkipB6Def=*/true);
          if (!isDeadPostCallPoint(MBB, I, /*IsPred=*/false, IA64::P0))
            emitGPRestoreIfNeeded(MBB, MI, DL, TII, IA64MFI, MIFlags);
        }
        MI.eraseFromParent();
        Changed = true;
        break;
      }

      case IA64::PSEUDO_TAIL_CALL: {
        auto BrMI = BuildMI(MBB, MI, DL, TII.get(IA64::BR_COND_SPTK_MANY))
                        .add(MI.getOperand(0))
                        .addReg(IA64::P0)
                        .addReg(IA64::B0, RegState::Implicit)
                        .addReg(IA64::R1, RegState::Implicit)
                        .addReg(IA64::R12, RegState::Implicit)
                        .setMIFlags(MIFlags);
        copyCallImplicitOperands(MI, BrMI);
        MI.eraseFromParent();
        Changed = true;
        break;
      }

      case IA64::PSEUDO_RET:
      case IA64::PSEUDO_RET_PRED: {
        Register QPReg = (MI.getOpcode() == IA64::PSEUDO_RET_PRED)
                             ? MI.getOperand(0).getReg()
                             : Register(IA64::P0);
        auto RetMI = BuildMI(MBB, MI, DL, TII.get(IA64::BR_RET_SPTK_MANY))
                         .addReg(IA64::B0)
                         .addReg(QPReg)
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
        // Elide a redundant fallthrough branch immediately following a
        // counted or modulo-scheduled loop branch (br.cloop / br.ctop /
        // br.wtop) once block layout is final.
        if (MI.getOperand(0).isMBB() &&
            MBB.isLayoutSuccessor(MI.getOperand(0).getMBB()) &&
            std::next(MI.getIterator()) == MBB.end()) {
          auto PrevIt = MachineBasicBlock::iterator(MI);
          bool FoundLoopBr = false;
          while (PrevIt != MBB.begin()) {
            --PrevIt;
            if (PrevIt->isDebugInstr() || PrevIt->isMetaInstruction() ||
                PrevIt->isTransient())
              continue;
            FoundLoopBr = IA64::isModSchedBranch(PrevIt->getDesc().TSFlags) ||
                          IA64::isCountedBranch(PrevIt->getDesc().TSFlags);
            break;
          }
          if (FoundLoopBr) {
            MI.eraseFromParent();
            Changed = true;
            break;
          }
        }
        BuildMI(MBB, MI, DL, TII.get(IA64::BR_UNCOND_SPTK_FEW))
            .add(MI.getOperand(0))
            .setMIFlags(MIFlags);
        MI.eraseFromParent();
        Changed = true;
        break;
      }

      case IA64::PSEUDO_SET_LC: {
        const MachineOperand &ValOp = MI.getOperand(0);
        BuildMI(MBB, MI, DL, TII.get(IA64::MOV_TO_AR_I), IA64::AR65)
            .addReg(ValOp.getReg(), getKillRegState(ValOp.isKill()) |
                                        getUndefRegState(ValOp.isUndef()))
            .addReg(IA64::P0)
            .setMIFlags(MIFlags);
        MI.eraseFromParent();
        Changed = true;
        break;
      }

      case IA64::PSEUDO_SET_LC_IMM:
        BuildMI(MBB, MI, DL, TII.get(IA64::MOV_IMM_TO_AR_I), IA64::AR65)
            .addImm(MI.getOperand(0).getImm())
            .addReg(IA64::P0)
            .setMIFlags(MIFlags);
        MI.eraseFromParent();
        Changed = true;
        break;

      case IA64::PSEUDO_BR_COND:
        BuildMI(MBB, MI, DL, TII.get(IA64::BR_COND_SPTK_FEW))
            .add(MI.getOperand(1))
            .add(MI.getOperand(0))
            .setMIFlags(MIFlags);
        MI.eraseFromParent();
        Changed = true;
        break;

      case IA64::PSEUDO_BR_IND: {
        const MachineOperand &TgtOp = MI.getOperand(0);
        BuildMI(MBB, MI, DL, TII.get(IA64::MOV_TO_BR), IA64::B6)
            .addReg(TgtOp.getReg(), getKillRegState(TgtOp.isKill()) |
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

      case IA64::PSEUDO_SELECT_GR: {
        Register DstReg = MI.getOperand(0).getReg();
        const MachineOperand &PredOp = MI.getOperand(1);
        const MachineOperand &TrueOp = MI.getOperand(2);
        const MachineOperand &FalseOp = MI.getOperand(3);
        Register PredReg = PredOp.getReg();
        Register TrueReg = TrueOp.getReg();
        Register FalseReg = FalseOp.getReg();

        if (TrueReg == FalseReg) {
          if (DstReg != FalseReg) {
            BuildMI(MBB, MI, DL, TII.get(IA64::ADDS), DstReg)
                .addImm(0)
                .addReg(FalseReg,
                        getKillRegState(FalseOp.isKill() || TrueOp.isKill()) |
                            getUndefRegState(FalseOp.isUndef() &&
                                             TrueOp.isUndef()))
                .addReg(IA64::P0)
                .setMIFlags(MIFlags);
          }
          MI.eraseFromParent();
          Changed = true;
          break;
        }
        assert(DstReg != TrueReg &&
               "PSEUDO_SELECT_GR dst must not alias true value (earlyclobber)");
        if (DstReg != FalseReg) {
          BuildMI(MBB, MI, DL, TII.get(IA64::ADDS), DstReg)
              .addImm(0)
              .addReg(FalseReg, getKillRegState(FalseOp.isKill()) |
                                    getUndefRegState(FalseOp.isUndef()))
              .addReg(IA64::P0)
              .setMIFlags(MIFlags);
        }
        BuildMI(MBB, MI, DL, TII.get(IA64::ADDS), DstReg)
            .addImm(0)
            .addReg(TrueReg, getKillRegState(TrueOp.isKill()) |
                                 getUndefRegState(TrueOp.isUndef()))
            .addReg(PredReg, getKillRegState(PredOp.isKill()) |
                                 getUndefRegState(PredOp.isUndef()))
            .addReg(DstReg, RegState::Implicit)
            .setMIFlags(MIFlags);
        MI.eraseFromParent();
        Changed = true;
        break;
      }

      case IA64::PSEUDO_SELECT_FR: {
        Register DstReg = MI.getOperand(0).getReg();
        const MachineOperand &PredOp = MI.getOperand(1);
        const MachineOperand &TrueOp = MI.getOperand(2);
        const MachineOperand &FalseOp = MI.getOperand(3);
        Register PredReg = PredOp.getReg();
        Register TrueReg = TrueOp.getReg();
        Register FalseReg = FalseOp.getReg();

        if (TrueReg == FalseReg) {
          if (DstReg != FalseReg) {
            RegState FUndef =
                getUndefRegState(FalseOp.isUndef() && TrueOp.isUndef());
            BuildMI(MBB, MI, DL, TII.get(IA64::FMERGE_S), DstReg)
                .addReg(FalseReg, FUndef)
                .addReg(FalseReg,
                        FUndef | getKillRegState(FalseOp.isKill() ||
                                                 TrueOp.isKill()))
                .addReg(IA64::P0)
                .setMIFlags(MIFlags);
          }
          MI.eraseFromParent();
          Changed = true;
          break;
        }
        assert(DstReg != TrueReg &&
               "PSEUDO_SELECT_FR dst must not alias true value (earlyclobber)");
        if (DstReg != FalseReg) {
          RegState FUndef = getUndefRegState(FalseOp.isUndef());
          BuildMI(MBB, MI, DL, TII.get(IA64::FMERGE_S), DstReg)
              .addReg(FalseReg, FUndef)
              .addReg(FalseReg, FUndef | getKillRegState(FalseOp.isKill()))
              .addReg(IA64::P0)
              .setMIFlags(MIFlags);
        }
        RegState TUndef = getUndefRegState(TrueOp.isUndef());
        BuildMI(MBB, MI, DL, TII.get(IA64::FMERGE_S), DstReg)
            .addReg(TrueReg, TUndef)
            .addReg(TrueReg, TUndef | getKillRegState(TrueOp.isKill()))
            .addReg(PredReg, getKillRegState(PredOp.isKill()) |
                                 getUndefRegState(PredOp.isUndef()))
            .addReg(DstReg, RegState::Implicit)
            .setMIFlags(MIFlags);
        MI.eraseFromParent();
        Changed = true;
        break;
      }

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

      case IA64::PSEUDO_LD_C_GR:
      case IA64::PSEUDO_LD_C_FR: {
        MCRegister DstReg = MI.getOperand(0).getReg().asMCReg();
        MCRegister ValReg = MI.getOperand(1).getReg().asMCReg();
        const MachineOperand &BaseOp = MI.getOperand(2);
        unsigned CheckOpc = static_cast<unsigned>(MI.getOperand(3).getImm());
        const MachineOperand &QPOp = MI.getOperand(5);
        MCRegister QPReg = QPOp.getReg().asMCReg();

        assert(DstReg == ValReg && "PSEUDO_LD_C_* dst and val must be tied");
        assert(DstReg != BaseOp.getReg().asMCReg() &&
               "PSEUDO_LD_C_* destination must not clobber reload base");
        (void)ValReg;

        const bool HasMatchingALATDef =
            !MI.getOperand(1).isUndef() &&
            verifyDirectALATAllocReaches(MI, DstReg, CheckOpc, QPReg,
                                         STI.getRegisterInfo());
        unsigned EmitOpc = CheckOpc;
        if (!HasMatchingALATDef) {
          unsigned BaseOpc = IA64InstrInfo::getCheckClrBaseOpcode(CheckOpc);
          assert(BaseOpc != 0 && "Missing base load opcode for check-load");
          EmitOpc = BaseOpc;
        }

        auto NewMI =
            BuildMI(MBB, MI, DL, TII.get(EmitOpc))
                .addReg(DstReg,
                        RegState::Define |
                            getDeadRegState(MI.getOperand(0).isDead()) |
                            getRenamableRegState(MI.getOperand(0).isRenamable()))
                .addReg(BaseOp.getReg(),
                        getKillRegState(BaseOp.isKill()) |
                            getUndefRegState(BaseOp.isUndef()) |
                            getRenamableRegState(BaseOp.isRenamable()))
                .addReg(QPReg, getKillRegState(QPOp.isKill()) |
                                   getUndefRegState(QPOp.isUndef()) |
                                   getRenamableRegState(QPOp.isRenamable()))
                .setMIFlags(MIFlags);
        if (HasMatchingALATDef || QPReg != IA64::P0)
          NewMI.addReg(DstReg,
                       RegState::Implicit |
                           getUndefRegState(MI.getOperand(1).isUndef()));
        NewMI.cloneMemRefs(MI);
        MI.eraseFromParent();
        Changed = true;
        break;
      }

      case IA64::PSEUDO_LDFP:
      case IA64::PSEUDO_LDFP_INC: {
        const bool IsInc = (MI.getOpcode() == IA64::PSEUDO_LDFP_INC);
        const MachineOperand &F1Op = MI.getOperand(0);
        const MachineOperand &F2Op = MI.getOperand(1);
        const unsigned BaseIdx = IsInc ? 3U : 2U;
        const unsigned OpcIdx = IsInc ? 4U : 3U;
        const unsigned QPIdx = IsInc ? 5U : 4U;
        MCRegister F1 = F1Op.getReg().asMCReg();
        MCRegister F2 = F2Op.getReg().asMCReg();
        unsigned RealOpc = static_cast<unsigned>(MI.getOperand(OpcIdx).getImm());

        assert(F1 >= IA64::F2 && F1 <= IA64::F127 && F2 >= IA64::F2 &&
               F2 <= IA64::F127 &&
               "PSEUDO_LDFP destinations must not be hardwired f0/f1");
        assert((((F1 - IA64::F0) ^ (F2 - IA64::F0)) & 1) == 1 &&
               "PSEUDO_LDFP destinations must have opposite parity");
        (void)F1;
        (void)F2;

        auto NewMI = BuildMI(MBB, MI, DL, TII.get(RealOpc))
                         .add(F1Op)
                         .add(F2Op);
        if (IsInc)
          NewMI.add(MI.getOperand(2));
        NewMI.add(MI.getOperand(BaseIdx))
            .add(MI.getOperand(QPIdx))
            .setMIFlags(MIFlags);
        // Preserve any extra implicit operands (e.g., IfConverter preservation
        // implicit-uses of f1/f2/r3_wb when predicated).
        for (unsigned I = MI.getDesc().getNumOperands(), E = MI.getNumOperands();
             I < E; ++I)
          NewMI.add(MI.getOperand(I));
        NewMI.cloneMemRefs(MI);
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

      case IA64::PSEUDO_PAR_CMP_RR:
      case IA64::PSEUDO_PAR_CMP_IR:
      case IA64::PSEUDO_PAR_CMP_Z:
      case IA64::PSEUDO_PAR_TBIT:
      case IA64::PSEUDO_PAR_PRED:
        Changed |= STI.getInstrInfo()->expandParallelCmpPseudo(MI);
        break;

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
          const TargetRegisterInfo *TRI = STI.getRegisterInfo();
          auto isPredUnusedAfter = [&](MCRegister PReg) -> bool {
            if (!MF.getRegInfo().tracksLiveness())
              return false;
            for (auto Fwd = I; Fwd != E; ++Fwd) {
              if (Fwd->isDebugInstr() || Fwd->isMetaInstruction())
                continue;
              unsigned FwdOpc = Fwd->getOpcode();
              if (Fwd->isInlineAsm() || FwdOpc == IA64::MOV_FROM_PR ||
                  FwdOpc == IA64::PSEUDO_PR_SAVE ||
                  FwdOpc == IA64::PSEUDO_GETREG ||
                  IA64::isModSchedBranch(Fwd->getDesc().TSFlags))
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
            // Never rewrite rotating predicate targets (p16..p63) in functions
            // with rotating SWP kernels: cross-stage consumers read p(k+delta)
            // after br.ctop/br.wtop rotation, so p(k) has no direct use in MBB.
            const bool HasRotSWP = IA64MFI->getHasRotatingSWP();
            auto isRotPred = [&](Register R) {
              return HasRotSWP && R >= IA64::P16 && R <= IA64::P63;
            };
            const bool IsParCmp =
                IA64::getParallelCmpKind(MI.getDesc().TSFlags) !=
                IA64::ParCmpNone;
            auto dropImplicitPreservationUse = [&](Register OldP) {
              if (!IsParCmp)
                return;
              for (int Idx = static_cast<int>(MI.getNumOperands()) - 1;
                   Idx >= 2; --Idx) {
                const MachineOperand &MO = MI.getOperand(Idx);
                if (MO.isReg() && MO.isImplicit() && MO.isUse() &&
                    MO.getReg() == OldP)
                  MI.removeOperand(Idx);
              }
            };
            const bool TracksLive = MF.getRegInfo().tracksLiveness();
            if (!isRotPred(P1.getReg()) &&
                (TracksLive ? isPredUnusedAfter(P1.getReg().asMCReg())
                            : P1.isDead())) {
              Register OldP1 = P1.getReg();
              P1.setReg(IA64::P0);
              P1.setIsDead(true);
              P1.setIsRenamable(false);
              dropImplicitPreservationUse(OldP1);
              Changed = true;
            } else if (!isRotPred(P2.getReg()) &&
                       (TracksLive ? isPredUnusedAfter(P2.getReg().asMCReg())
                                   : P2.isDead())) {
              Register OldP2 = P2.getReg();
              P2.setReg(IA64::P0);
              P2.setIsDead(true);
              P2.setIsRenamable(false);
              dropImplicitPreservationUse(OldP2);
              Changed = true;
            }
          }
          assert(P1.getReg() != P2.getReg() &&
                 "IA-64 compare must have distinct predicate targets (p1 != p2)");
        }
        break;
      }
    }
  }

  IA64MFI->setExpandedPseudos(true);
  return Changed;
}

class IA64ExpandPseudoLegacy : public MachineFunctionPass {
public:
  static char ID;

  IA64ExpandPseudoLegacy() : MachineFunctionPass(ID) {
    initializeIA64ExpandPseudoLegacyPass(*PassRegistry::getPassRegistry());
  }

  StringRef getPassName() const override {
    return "IA-64 pseudo instruction expansion";
  }

  MachineFunctionProperties getRequiredProperties() const override {
    return MachineFunctionProperties().setNoVRegs();
  }

  bool runOnMachineFunction(MachineFunction &MF) override {
    return runIA64ExpandPseudo(MF);
  }
};

} // end anonymous namespace

bool llvm::expandIA64EarlyPseudo(MachineInstr &MI, const IA64Subtarget &STI,
                                 const TargetInstrInfo &TII) {
  return expandEarlyPseudoImpl(MI, STI, TII);
}

char IA64ExpandPseudoLegacy::ID = 0;

INITIALIZE_PASS(IA64ExpandPseudoLegacy, "ia64-expand-pseudo",
                "IA-64 pseudo instruction expansion", false, false)

FunctionPass *llvm::createIA64ExpandPseudoPass() {
  return new IA64ExpandPseudoLegacy();
}

PreservedAnalyses
IA64ExpandPseudoPass::run(MachineFunction &MF,
                          MachineFunctionAnalysisManager &MFAM) {
  MFPropsModifier _(*this, MF);
  if (!runIA64ExpandPseudo(MF))
    return PreservedAnalyses::all();
  auto PA = getMachineFunctionPassPreservedAnalyses();
  PA.preserveSet<CFGAnalyses>();
  return PA;
}
