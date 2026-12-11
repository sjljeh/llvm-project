//===-- IA64ControlSpec.cpp - IA-64 Hardware Control Speculation ----------===//
//
// Part of the LLVM Project, under the Apache License v2.0 with LLVM Exceptions.
// See https://llvm.org/LICENSE.txt for license information.
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
//
//===----------------------------------------------------------------------===//
//
// Implements Intel Itanium (IA-64) hardware control speculation:
//  1. IA64ControlSpecPass (post-RA, post-SuperblockHoist, pre-LoadPairOpt /
//     pre-PostMachineScheduler): hoists potentially-faulting scalar loads
//     (`ld{1,2,4,8}`, `ldf{s,d,e,8}`, plus optional paired `adds` address
//     computation) across conditional side-exit branches as speculative loads
//     (`ld*.s` / `ldf*.s`) and inserts non-terminator `PSEUDO_CHK_S_INT` /
//     `PSEUDO_CHK_S_FP` checks at the original load sites while enforcing
//     strict dead-in-side-exit and base-address anti-overwrite invariants.
//  2. IA64SpecCheckDAGMutation (PostMachineScheduler DAG mutation): enforces
//     ordering from `PSEUDO_CHK_S_*` to consumers of the checked register with
//     0-cycle latency for pure ALU/compare/direct-branch consumers so `chk.s`
//     co-issues in the same instruction group as its first consumer.
//  3. IA64EmitRecoveryBlocksPass (post-IA64StopBitPass, pre-IA64BundlerPass):
//     lowers `PSEUDO_CHK_S_*` into real `chk.s.{m,i}` / `chk.s` targeting
//     out-of-line recovery blocks (`%bb.rec`), absorbs safe same-group trailing
//     consumers into `%bb.rec` for 0-cycle hot-path checking, inserts stop bits
//     inside `%bb.rec`, and assigns cold recovery blocks to
//     `MBBSectionID::ColdSectionID` (`.text$zy` on WinCOFF / `.text.split.<fn>`
//     on ELF) when `-ia64-cold-section-split` is enabled and eligible.
//
// Supports both Legacy Pass Manager and LLVM 24 New Pass Manager (NPM).
//
//===----------------------------------------------------------------------===//

#include "IA64.h"
#include "IA64InstrInfo.h"
#include "IA64Subtarget.h"
#include "MCTargetDesc/IA64BaseInfo.h"
#include "llvm/ADT/DenseMap.h"
#include "llvm/ADT/STLExtras.h"
#include "llvm/ADT/SmallPtrSet.h"
#include "llvm/ADT/SmallSet.h"
#include "llvm/ADT/SmallVector.h"
#include "llvm/ADT/Statistic.h"
#include "llvm/CodeGen/LivePhysRegs.h"
#include "llvm/CodeGen/MFPropsModifier.h"
#include "llvm/CodeGen/MachineBasicBlock.h"
#include "llvm/CodeGen/MachineFrameInfo.h"
#include "llvm/CodeGen/MachineFunction.h"
#include "llvm/CodeGen/MachineFunctionPass.h"
#include "llvm/CodeGen/MachineInstr.h"
#include "llvm/CodeGen/MachineInstrBuilder.h"
#include "llvm/CodeGen/MachineMemOperand.h"
#include "llvm/CodeGen/MachinePassManager.h"
#include "llvm/CodeGen/MachineRegisterInfo.h"
#include "llvm/CodeGen/PseudoSourceValue.h"
#include "llvm/CodeGen/ScheduleDAG.h"
#include "llvm/CodeGen/ScheduleDAGInstrs.h"
#include "llvm/CodeGen/ScheduleDAGMutation.h"
#include "llvm/IR/Function.h"
#include "llvm/PassRegistry.h"
#include "llvm/Support/BranchProbability.h"
#include "llvm/Support/CommandLine.h"
#include "llvm/Support/Debug.h"
#include "llvm/Support/MathExtras.h"
#include <algorithm>
#include <iterator>
#include <memory>

#define DEBUG_TYPE "ia64-control-spec"

STATISTIC(NumSpecLoadsHoisted,
          "Number of IA-64 scalar loads hoisted as speculative ld*.s/ldf*.s");
STATISTIC(NumSpecAddrAddsHoisted,
          "Number of IA-64 address ops hoisted alongside speculative loads");
STATISTIC(NumSpecPostIncHoisted,
          "Number of IA-64 post-increment speculative loads hoisted");
STATISTIC(NumSpecChainedHoisted,
          "Number of IA-64 chained 2-deep speculative loads hoisted");
STATISTIC(NumChkSSunk,
          "Number of IA-64 PSEUDO_CHK_S instructions sunk toward consumers");
STATISTIC(NumRecoveryBlocksEmitted,
          "Number of IA-64 chk.s recovery blocks emitted");
STATISTIC(NumSameGroupConsumersAbsorbed,
          "Number of same-group consumers absorbed into chk.s recovery blocks");
STATISTIC(NumColdRecoveryBlocksSplit,
          "Number of IA-64 recovery blocks placed in cold .text$zy/.text.split");

using namespace llvm;

static cl::opt<bool> EnableIA64ControlSpec(
    "ia64-enable-control-spec", cl::init(true), cl::Hidden,
    cl::desc("Enable IA-64 hardware control speculation (ld*.s + chk.s)"));

static cl::opt<bool> EnableIA64ColdSectionSplit(
    "ia64-cold-section-split", cl::init(true), cl::Hidden,
    cl::desc("Place IA-64 cold chk.s recovery blocks in .text$zy (COFF) or "
             ".text.split.<fn> (ELF)"));

static cl::opt<unsigned> MaxSpecLoadsPerEdge(
    "ia64-max-spec-loads-per-edge", cl::init(4), cl::Hidden,
    cl::desc("Maximum speculative loads hoisted across a single branch edge"));

static cl::opt<unsigned> MaxHotSuccScanWindow(
    "ia64-control-spec-scan-window", cl::init(24), cl::Hidden,
    cl::desc("Maximum instructions scanned in hot successor for control spec"));

namespace {

static bool isPseudoChkS(unsigned Opc) {
  return Opc == IA64::PSEUDO_CHK_S_INT || Opc == IA64::PSEUDO_CHK_S_FP;
}

static bool isDirectUncondBrOpcode(unsigned Opc) {
  return Opc == IA64::BR_UNCOND_SPTK_FEW || Opc == IA64::BR_UNCOND_SPTK_MANY;
}

static bool isDirectMbbBranchOpcode(unsigned Opc) {
  switch (Opc) {
  case IA64::PSEUDO_BR:
  case IA64::PSEUDO_BR_COND:
  case IA64::BR_UNCOND_SPTK_FEW:
  case IA64::BR_UNCOND_SPTK_MANY:
  case IA64::BR_COND_SPTK_FEW:
  case IA64::BR_COND_SPTK_FEW_CLR:
  case IA64::BR_COND_SPTK_MANY:
  case IA64::BR_COND_SPTK_MANY_CLR:
  case IA64::BR_COND_SPNT_FEW:
  case IA64::BR_COND_SPNT_FEW_CLR:
  case IA64::BR_COND_SPNT_MANY:
  case IA64::BR_COND_SPNT_MANY_CLR:
  case IA64::BR_COND_DPTK_FEW:
  case IA64::BR_COND_DPTK_FEW_CLR:
  case IA64::BR_COND_DPTK_MANY:
  case IA64::BR_COND_DPTK_MANY_CLR:
  case IA64::BR_COND_DPNT_FEW:
  case IA64::BR_COND_DPNT_FEW_CLR:
  case IA64::BR_COND_DPNT_MANY:
  case IA64::BR_COND_DPNT_MANY_CLR:
    return true;
  default:
    return false;
  }
}

static bool isDirectPostExpandBranch(const MachineInstr &MI) {
  unsigned Opc = MI.getOpcode();
  if (!isDirectMbbBranchOpcode(Opc) || Opc == IA64::PSEUDO_BR ||
      Opc == IA64::PSEUDO_BR_COND)
    return false;
  if (isDirectUncondBrOpcode(Opc))
    return MI.getNumOperands() >= 1 && MI.getOperand(0).isMBB();
  return MI.getNumOperands() >= 2 && MI.getOperand(0).isMBB() &&
         MI.getOperand(1).isReg();
}

static bool isDirectUncondMbbBranch(const MachineInstr &MI) {
  unsigned Opc = MI.getOpcode();
  if (isDirectUncondBrOpcode(Opc))
    return MI.getNumOperands() >= 1 && MI.getOperand(0).isMBB();
  return isDirectPostExpandBranch(MI) &&
         MI.getOperand(1).getReg() == IA64::P0;
}

static bool isCallerSavedScratchSpecReg(MCRegister Reg, bool IsFP) {
  if (IsFP)
    return (Reg >= IA64::F6 && Reg <= IA64::F15) ||
           (Reg >= IA64::F32 && Reg <= IA64::F127);
  return (Reg >= IA64::R14 && Reg <= IA64::R31) ||
         (Reg >= IA64::R8 && Reg <= IA64::R11) ||
         Reg == IA64::R2 || Reg == IA64::R3;
}

static bool isWritableSpecDstReg(MCRegister Reg, bool IsFP,
                                 const MachineRegisterInfo &MRI,
                                 bool InPrePrologue = false) {
  if (!Reg.isValid() || MRI.isReserved(Reg))
    return false;
  if (InPrePrologue && !isCallerSavedScratchSpecReg(Reg, IsFP))
    return false;
  if (IsFP)
    return Reg >= IA64::F2 && Reg <= IA64::F127;
  // Reject R0 (zero), R1 (GP), R12 (SP), R13 (TP), and outgoing call args
  // OUT0..OUT7 (which are finalized into r(32+sol+k) later).
  if (Reg < IA64::R2 || Reg > IA64::R111)
    return false;
  if (Reg == IA64::R12 || Reg == IA64::R13)
    return false;
  if (Reg >= IA64::OUT0 && Reg <= IA64::OUT7)
    return false;
  return true;
}

static bool isGuaranteedSafeLoad(const MachineInstr &MI,
                                 const IA64InstrInfo &TII,
                                 MCRegister AddrReg) {
  if (AddrReg == IA64::R12 || AddrReg == IA64::R1)
    return true;
  int FI = 0;
  if (TII.isLoadFromStackSlot(MI, FI))
    return true;
  if (!MI.memoperands_empty()) {
    bool AllSafePSV = true;
    for (const MachineMemOperand *MMO : MI.memoperands()) {
      const PseudoSourceValue *PSV = MMO->getPseudoValue();
      if (!PSV || (!PSV->isGOT() && !PSV->isConstantPool() &&
                   PSV->kind() != PseudoSourceValue::FixedStack &&
                   PSV->kind() != PseudoSourceValue::Stack)) {
        AllSafePSV = false;
        break;
      }
    }
    if (AllSafePSV)
      return true;
  }
  return false;
}

static bool isDirectBrCallOpcode(unsigned Opc) {
  switch (Opc) {
  case IA64::BR_CALL_SPTK_FEW:
  case IA64::BR_CALL_SPTK_FEW_CLR:
  case IA64::BR_CALL_SPTK_MANY:
  case IA64::BR_CALL_SPTK_MANY_CLR:
  case IA64::BR_CALL_SPNT_FEW:
  case IA64::BR_CALL_SPNT_FEW_CLR:
  case IA64::BR_CALL_SPNT_MANY:
  case IA64::BR_CALL_SPNT_MANY_CLR:
  case IA64::BR_CALL_DPTK_FEW:
  case IA64::BR_CALL_DPTK_FEW_CLR:
  case IA64::BR_CALL_DPTK_MANY:
  case IA64::BR_CALL_DPTK_MANY_CLR:
  case IA64::BR_CALL_DPNT_FEW:
  case IA64::BR_CALL_DPNT_FEW_CLR:
  case IA64::BR_CALL_DPNT_MANY:
  case IA64::BR_CALL_DPNT_MANY_CLR:
    return true;
  default:
    return false;
  }
}

static bool clobbersViaRegMask(const MachineInstr &MI, MCRegister Reg) {
  for (const MachineOperand &MO : MI.operands()) {
    if (MO.isRegMask() && MO.clobbersPhysReg(Reg))
      return true;
  }
  return false;
}

static bool isHoistableAddrOp(const MachineInstr &MI, MCRegister &OutDst,
                              SmallVectorImpl<MCRegister> &OutSrcs) {
  OutSrcs.clear();
  if (MI.getFlag(MachineInstr::FrameSetup) ||
      MI.getFlag(MachineInstr::FrameDestroy))
    return false;
  int PIdx = MI.findFirstPredOperandIdx();
  if (PIdx < 0 || !MI.getOperand(PIdx).isReg() ||
      MI.getOperand(PIdx).getReg() != IA64::P0)
    return false;
  if (MI.getNumOperands() < 2 || !MI.getOperand(0).isReg() ||
      !MI.getOperand(0).isDef())
    return false;
  Register Dst = MI.getOperand(0).getReg();
  if (!Dst.isPhysical())
    return false;
  OutDst = Dst.asMCReg();

  unsigned Opc = MI.getOpcode();
  switch (Opc) {
  case IA64::ADDS:
  case IA64::ADD:
  case IA64::SHLADD:
  case IA64::ZXT1:
  case IA64::ZXT2:
  case IA64::ZXT4:
  case IA64::SXT1:
  case IA64::SXT2:
  case IA64::SXT4:
  case IA64::EXTR:
  case IA64::EXTR_U:
  case IA64::DEP:
  case IA64::DEP_Z:
  case IA64::DEP_IMM1:
  case IA64::DEP_Z_IMM:
    break;
  default:
    return false;
  }

  for (unsigned I = 1, E = MI.getDesc().getNumOperands(); I < E; ++I) {
    if (static_cast<int>(I) == PIdx)
      continue;
    const MachineOperand &MO = MI.getOperand(I);
    if (!MO.isReg())
      continue;
    if (MO.isUndef())
      return false;
    Register R = MO.getReg();
    if (!R.isPhysical())
      return false;
    MCRegister Phys = R.asMCReg();
    if (Phys == IA64::R0)
      continue;
    if (Phys == OutDst)
      return false;
    if (Opc == IA64::ADDS && (Phys == IA64::R12 || Phys == IA64::R1))
      return false;
    OutSrcs.push_back(Phys);
  }
  return !OutSrcs.empty();
}

static bool isHoistableAddrAdds(const MachineInstr &MI, MCRegister &OutDst,
                                MCRegister &OutBase) {
  if (MI.getOpcode() != IA64::ADDS || MI.getNumOperands() < 4)
    return false;
  SmallVector<MCRegister, 2> Srcs;
  if (!isHoistableAddrOp(MI, OutDst, Srcs) || Srcs.size() != 1)
    return false;
  OutBase = Srcs[0];
  return true;
}

static void populateEarlyReturnSideExitLive(const MachineFunction &MF,
                                            const MachineBasicBlock &DstMBB,
                                            MachineBasicBlock::const_iterator TermBegin,
                                            const TargetRegisterInfo *TRI,
                                            LivePhysRegs &SideExitLive) {
  // ABI integer/FP return registers.
  for (unsigned R = IA64::R8; R <= IA64::R11; ++R)
    SideExitLive.addReg(MCRegister(R));
  for (unsigned F = IA64::F8; F <= IA64::F15; ++F)
    SideExitLive.addReg(MCRegister(F));
  // Callee-saved registers (R4..R7, F2..F5, F16..F31, B1..B5, P1..P5, P16..P63).
  if (const MCPhysReg *CSRs = TRI->getCalleeSavedRegs(&MF)) {
    for (const MCPhysReg *I = CSRs; *I; ++I)
      SideExitLive.addReg(*I);
  }
  // Fixed ABI/frame/special registers.
  for (MCRegister R :
       {MCRegister(IA64::R1), MCRegister(IA64::R12), MCRegister(IA64::R13),
        MCRegister(IA64::B0), MCRegister(IA64::AR64), MCRegister(IA64::AR65),
        MCRegister(IA64::AR36), MCRegister(IA64::AR40),
        MCRegister(IA64::PR_REG)})
    SideExitLive.addReg(R);
  // Any explicit or implicit register read by DstMBB's terminators.
  for (auto TI = TermBegin, TE = DstMBB.end(); TI != TE; ++TI) {
    for (const MachineOperand &MO : TI->operands()) {
      if (MO.isReg() && MO.getReg().isPhysical() && MO.readsReg())
        SideExitLive.addReg(MO.getReg().asMCReg());
    }
  }
}

static bool sinkPseudoChkS(MachineFunction &MF, const TargetRegisterInfo *TRI) {
  bool Changed = false;
  for (MachineBasicBlock &MBB : MF) {
    SmallVector<MachineInstr *, 8> Chks;
    for (MachineInstr &MI : MBB) {
      if (isPseudoChkS(MI.getOpcode()))
        Chks.push_back(&MI);
    }
    if (Chks.empty())
      continue;

    bool MBBChanged = false;
    // Sink bottom-up so later checks clear the path for earlier checks.
    for (MachineInstr *ChkMI : llvm::reverse(Chks)) {
      MCRegister ChkReg = ChkMI->getOperand(0).getReg().asMCReg();
      MCRegister AddrReg = ChkMI->getOperand(1).getReg().asMCReg();
      MCRegister QP = ChkMI->getOperand(4).getReg().asMCReg();

      auto NextIt = std::next(ChkMI->getIterator());
      auto InsertPt = NextIt;
      for (auto It = NextIt, End = MBB.instr_end(); It != End; ++It) {
        if (It->isDebugInstr() || It->isMetaInstruction())
          continue;
        if (It->isTerminator() || It->isBranch() || It->isReturn() ||
            It->isCall() || It->isInlineAsm() || It->isPosition() ||
            It->hasUnmodeledSideEffects() || It->hasOrderedMemoryRef() ||
            It->mayStore() || It->getDesc().isTrap() ||
            It->getFlag(MachineInstr::FrameSetup) ||
            It->getFlag(MachineInstr::FrameDestroy)) {
          InsertPt = It;
          break;
        }
        bool HasVolOrAtom = false;
        for (const MachineMemOperand *MMO : It->memoperands()) {
          if (MMO && (MMO->isVolatile() || MMO->isAtomic())) {
            HasVolOrAtom = true;
            break;
          }
        }
        if (HasVolOrAtom) {
          InsertPt = It;
          break;
        }
        if (It->readsRegister(ChkReg, TRI) ||
            It->modifiesRegister(ChkReg, TRI) ||
            It->modifiesRegister(AddrReg, TRI) ||
            (QP != IA64::P0 && It->modifiesRegister(QP, TRI))) {
          InsertPt = It;
          break;
        }
        InsertPt = std::next(It);
      }

      if (InsertPt != NextIt) {
        MBB.splice(InsertPt, &MBB, ChkMI->getIterator());
        ++NumChkSSunk;
        MBBChanged = true;
      }
    }

    if (MBBChanged) {
      recomputeLivenessFlags(MBB);
      Changed = true;
    }
  }
  return Changed;
}

/// Identify blocks that execute outside a shrink-wrapped frame (both
/// pre-prologue blocks reachable from entry without crossing PrologueMBB and
/// post-epilogue blocks reachable after FrameDestroy restores), matching
/// IA64AsmPrinter's unwind state tracking.
static void computeShrinkWrapOutsideFrameMBBs(
    const MachineFunction &MF,
    SmallPtrSetImpl<const MachineBasicBlock *> &OutsideFrameMBBs,
    const MachineBasicBlock **OutPrologueMBB = nullptr,
    bool *OutMultiplePrologues = nullptr) {
  if (OutPrologueMBB)
    *OutPrologueMBB = nullptr;
  if (OutMultiplePrologues)
    *OutMultiplePrologues = false;
  if (MF.empty())
    return;

  const MachineBasicBlock *PrologueMBB = nullptr;
  SmallVector<const MachineBasicBlock *, 4> RestoreMBBs;
  for (const MachineBasicBlock &MBB : MF) {
    bool HasSetup = false;
    bool HasDestroy = false;
    for (const MachineInstr &MI : MBB) {
      if (MI.getFlag(MachineInstr::FrameSetup))
        HasSetup = true;
      if (MI.getFlag(MachineInstr::FrameDestroy))
        HasDestroy = true;
    }
    if (HasSetup) {
      if (!PrologueMBB)
        PrologueMBB = &MBB;
      else if (PrologueMBB != &MBB && OutMultiplePrologues)
        *OutMultiplePrologues = true;
    }
    if (HasDestroy)
      RestoreMBBs.push_back(&MBB);
  }
  if (OutPrologueMBB)
    *OutPrologueMBB = PrologueMBB;
  if (!PrologueMBB || PrologueMBB == &MF.front())
    return;

  SmallVector<const MachineBasicBlock *, 16> Worklist;
  Worklist.push_back(&MF.front());
  OutsideFrameMBBs.insert(&MF.front());
  while (!Worklist.empty()) {
    const MachineBasicBlock *Cur = Worklist.pop_back_val();
    for (const MachineBasicBlock *Succ : Cur->successors()) {
      if (Succ == PrologueMBB)
        continue;
      if (OutsideFrameMBBs.insert(Succ).second)
        Worklist.push_back(Succ);
    }
  }
  for (const MachineBasicBlock *RMBB : RestoreMBBs) {
    for (const MachineBasicBlock *Succ : RMBB->successors()) {
      if (Succ != PrologueMBB && OutsideFrameMBBs.insert(Succ).second)
        Worklist.push_back(Succ);
    }
  }
  while (!Worklist.empty()) {
    const MachineBasicBlock *Cur = Worklist.pop_back_val();
    for (const MachineBasicBlock *Succ : Cur->successors()) {
      if (Succ != PrologueMBB && OutsideFrameMBBs.insert(Succ).second)
        Worklist.push_back(Succ);
    }
  }
}

static bool blockHasFlag(const MachineBasicBlock &MBB,
                         MachineInstr::MIFlag Flag) {
  for (const MachineInstr &MI : MBB)
    if (MI.getFlag(Flag))
      return true;
  return false;
}

static void recordRegAccesses(const MachineInstr &MI,
                              SmallSet<MCRegister, 16> &Clobbered,
                              SmallSet<MCRegister, 16> &Read) {
  for (const MachineOperand &MO : MI.operands()) {
    if (!MO.isReg() || !MO.getReg().isPhysical())
      continue;
    MCRegister R = MO.getReg().asMCReg();
    if (MO.isDef())
      Clobbered.insert(R);
    else if (MO.readsReg())
      Read.insert(R);
  }
}

static bool runIA64ControlSpec(MachineFunction &MF) {
  if (!EnableIA64ControlSpec)
    return false;
  const Function &F = MF.getFunction();
  if (F.hasOptNone() || F.hasOptSize() || F.hasFnAttribute(Attribute::Naked))
    return false;
  if (MF.size() < 2)
    return false;

  const IA64Subtarget &STI = MF.getSubtarget<IA64Subtarget>();
  const IA64InstrInfo &TII = *STI.getInstrInfo();
  const TargetRegisterInfo *TRI = STI.getRegisterInfo();
  const MachineRegisterInfo &MRI = MF.getRegInfo();
  if (!MRI.tracksLiveness())
    return false;

  SmallPtrSet<const MachineBasicBlock *, 16> PrePrologueMBBs;
  computeShrinkWrapOutsideFrameMBBs(MF, PrePrologueMBBs);

  SmallPtrSet<const MachineInstr *, 32> HoistedSpecLoads;
  DenseMap<const MachineBasicBlock *, unsigned> TotalHoistedToDst;
  bool Changed = false;

  // 2-pass reverse-layout multi-hop hoisting (BB2 -> BB1 -> BB0) so a load
  // hoisted as `ld.s` into BB1 can be hoisted a second hop into BB0 when BB0
  // has resource headroom while its `PSEUDO_CHK_S` remains in BB2.
  for (unsigned Pass = 0; Pass < 2; ++Pass) {
    bool PassChanged = false;

    for (MachineBasicBlock &DstMBB : llvm::reverse(MF)) {
      if (PrePrologueMBBs.contains(&DstMBB))
        continue;
      bool InPrePrologue = false;
      if (blockHasFlag(DstMBB, MachineInstr::FrameDestroy))
        continue;
      unsigned &DstHoistedTotal = TotalHoistedToDst[&DstMBB];
      if (DstHoistedTotal >= MaxSpecLoadsPerEdge)
        continue;

      bool IsEarlyReturnGuard = false;
      if (DstMBB.succ_size() == 1) {
        IsEarlyReturnGuard = true;
      } else if (DstMBB.succ_size() != 2) {
        continue;
      }

      auto TermBegin = DstMBB.getFirstTerminator();
      if (TermBegin == DstMBB.end())
        continue;

      // Validate terminators: either direct MBB branches (succ_size == 2) or
      // predicated early return (`PSEUDO_RET_COND`, optionally followed by
      // direct `PSEUDO_BR` to the sole fallthrough successor).
      bool ValidTerms = true;
      bool SawCondRet = false;
      SmallSet<MCRegister, 8> TermUses;
      for (auto TI = TermBegin, TE = DstMBB.end(); TI != TE; ++TI) {
        if (TI->isDebugInstr() || TI->isMetaInstruction())
          continue;
        if (TI->getFlag(MachineInstr::FrameSetup) ||
            TI->getFlag(MachineInstr::FrameDestroy)) {
          ValidTerms = false;
          break;
        }
        unsigned TOpc = TI->getOpcode();
        if (IsEarlyReturnGuard) {
          if (TOpc == IA64::PSEUDO_RET_COND) {
            SawCondRet = true;
          } else if (!isDirectMbbBranchOpcode(TOpc)) {
            ValidTerms = false;
            break;
          }
        } else if (!isDirectMbbBranchOpcode(TOpc)) {
          ValidTerms = false;
          break;
        }
        for (const MachineOperand &MO : TI->operands()) {
          if (MO.isReg() && MO.getReg().isPhysical() && MO.readsReg())
            TermUses.insert(MO.getReg().asMCReg());
        }
      }
      if (!ValidTerms || (IsEarlyReturnGuard && !SawCondRet))
        continue;

      auto isEligibleHotSucc = [&](const MachineBasicBlock *S) -> bool {
        if (S->pred_size() != 1 || S->isEHPad() || S->isEHFuncletEntry())
          return false;
        if (blockHasFlag(*S, MachineInstr::FrameSetup))
          return false;
        return true;
      };

      MachineBasicBlock *HotSucc = nullptr;
      MachineBasicBlock *SideExit = nullptr;
      LivePhysRegs SideExitLive(*TRI);

      if (IsEarlyReturnGuard) {
        HotSucc = *DstMBB.succ_begin();
        if (!HotSucc || HotSucc == &DstMBB || !isEligibleHotSucc(HotSucc))
          continue;
        populateEarlyReturnSideExitLive(MF, DstMBB, TermBegin, TRI,
                                        SideExitLive);
      } else {
        auto SuccIt0 = DstMBB.succ_begin();
        auto SuccIt1 = std::next(SuccIt0);
        MachineBasicBlock *S0 = *SuccIt0;
        MachineBasicBlock *S1 = *SuccIt1;
        if (!S0 || !S1 || S0 == S1 || S0 == &DstMBB || S1 == &DstMBB)
          continue;

        bool Elig0 = isEligibleHotSucc(S0);
        bool Elig1 = isEligibleHotSucc(S1);
        if (!Elig0 && !Elig1)
          continue;

        auto getProb = [&](MachineBasicBlock::const_succ_iterator It) {
          return DstMBB.hasSuccessorProbabilities()
                     ? DstMBB.getSuccProbability(It)
                     : BranchProbability(1, 2);
        };
        BranchProbability P0 = getProb(SuccIt0);
        BranchProbability P1 = getProb(SuccIt1);

        BranchProbability HotProb = BranchProbability::getZero();
        if (Elig0 && Elig1) {
          if (P0 > P1 || (P0 == P1 && DstMBB.isLayoutSuccessor(S0))) {
            HotSucc = S0;
            SideExit = S1;
            HotProb = P0;
          } else {
            HotSucc = S1;
            SideExit = S0;
            HotProb = P1;
          }
        } else if (Elig0) {
          HotSucc = S0;
          SideExit = S1;
          HotProb = P0;
        } else {
          HotSucc = S1;
          SideExit = S0;
          HotProb = P1;
        }

        if (HotProb < BranchProbability(1, 2))
          continue;

        // ORC Dead-in-SideExit liveness set (includes pristine CSRs).
        SideExitLive.addLiveIns(*SideExit);
      }

      // Compute registers live at TermBegin in DstMBB so we verify base
      // registers are genuinely live at the insertion point.
      LivePhysRegs LiveAtTerm(*TRI);
      LiveAtTerm.addLiveOuts(DstMBB);
      for (auto RI = DstMBB.rbegin(), RE = DstMBB.rend(); RI != RE; ++RI) {
        if (&*RI == &*TermBegin) {
          LiveAtTerm.stepBackward(*RI);
          break;
        }
        LiveAtTerm.stepBackward(*RI);
      }

      SmallVector<MachineInstr *, 8> InterveningStores;
      SmallSet<MCRegister, 16> ClobberedInHotSucc;
      SmallSet<MCRegister, 16> ClobberedAfterSpec;
      SmallSet<MCRegister, 16> ReadInHotSucc;
      SmallSet<MCRegister, 8> HoistedSpecRegs;
      DenseMap<MCRegister, unsigned> HoistedSpecDepth;
      DenseMap<MCRegister, MachineInstr *> HoistableAddrOps;

      unsigned Scanned = 0;
      unsigned HoistedCount = DstHoistedTotal;
      bool ModifiedPair = false;

      for (auto It = HotSucc->begin(), End = HotSucc->end();
           It != End && Scanned < MaxHotSuccScanWindow &&
           HoistedCount < MaxSpecLoadsPerEdge;) {
        MachineInstr &MI = *It++;
        if (MI.isDebugInstr() || MI.isMetaInstruction())
          continue;
        ++Scanned;

        // Stop scanning at control flow, calls, inline asm, barriers, or
        // ordered memory operations.
        if (MI.isCall() || MI.isBranch() || MI.isReturn() ||
            MI.isTerminator() || MI.isInlineAsm() || MI.isPosition() ||
            MI.hasUnmodeledSideEffects() || MI.hasOrderedMemoryRef() ||
            MI.getDesc().isTrap() ||
            MI.getFlag(MachineInstr::FrameSetup) ||
            MI.getFlag(MachineInstr::FrameDestroy))
          break;

        // Track non-ordered stores for pairwise disjointness checks; bail out
        // on volatile/atomic memory accesses.
        bool HasVolOrAtom = false;
        for (const MachineMemOperand *MMO : MI.memoperands()) {
          if (MMO && (MMO->isVolatile() || MMO->isAtomic())) {
            HasVolOrAtom = true;
            break;
          }
        }
        if (HasVolOrAtom)
          break;

        auto markDefsClobbered = [&](const MachineInstr &Inst) {
          for (const MachineOperand &MO : Inst.operands()) {
            if (MO.isReg() && MO.isDef() && MO.getReg().isPhysical()) {
              MCRegister R = MO.getReg().asMCReg();
              HoistableAddrOps.erase(R);
              if (HoistedSpecRegs.contains(R))
                ClobberedAfterSpec.insert(R);
            }
          }
        };

        if (MI.mayStore()) {
          InterveningStores.push_back(&MI);
          recordRegAccesses(MI, ClobberedInHotSucc, ReadInHotSucc);
          markDefsClobbered(MI);
          continue;
        }

        // Record pure NaT-propagating GR ALU address computations
        // (`adds`/`add`/`shladd`/`zxt*`/`sxt*`/`extr*`/`dep*`) that can be
        // co-hoisted with a following speculative load.
        MCRegister AddrOpDst;
        SmallVector<MCRegister, 4> AddrOpSrcs;
        if (isHoistableAddrOp(MI, AddrOpDst, AddrOpSrcs)) {
          bool SrcsAvail = true;
          for (MCRegister S : AddrOpSrcs) {
            if (ClobberedInHotSucc.contains(S) || HoistedSpecRegs.contains(S) ||
                !HotSucc->isLiveIn(S) || !LiveAtTerm.contains(S)) {
              SrcsAvail = false;
              break;
            }
          }
          bool DstSafe = isWritableSpecDstReg(AddrOpDst, /*IsFP=*/false, MRI,
                                              InPrePrologue) &&
                         !SideExitLive.contains(AddrOpDst) &&
                         !TermUses.contains(AddrOpDst) &&
                         !HotSucc->isLiveIn(AddrOpDst) &&
                         !ClobberedInHotSucc.contains(AddrOpDst) &&
                         !ReadInHotSucc.contains(AddrOpDst) &&
                         !HoistedSpecRegs.contains(AddrOpDst);
          if (SrcsAvail && DstSafe) {
            HoistableAddrOps[AddrOpDst] = &MI;
          } else {
            HoistableAddrOps.erase(AddrOpDst);
          }
          recordRegAccesses(MI, ClobberedInHotSucc, ReadInHotSucc);
          if (HoistedSpecRegs.contains(AddrOpDst))
            ClobberedAfterSpec.insert(AddrOpDst);
          continue;
        }

        unsigned OrigOpc = MI.getOpcode();
        unsigned SpecOpc = IA64InstrInfo::getSpeculativeLoadOpcode(OrigOpc);
        bool IsPostInc = TII.isPostIncrement(MI);
        bool IsAlreadySpec = false;
        if (SpecOpc == 0) {
          if (!IsPostInc &&
              IA64InstrInfo::getNonSpeculativeLoadOpcode(OrigOpc) != 0 &&
              HoistedSpecLoads.contains(&MI)) {
            IsAlreadySpec = true;
            SpecOpc = OrigOpc;
          }
        }

        auto skipAndRecord = [&]() {
          recordRegAccesses(MI, ClobberedInHotSucc, ReadInHotSucc);
          markDefsClobbered(MI);
        };

        if (SpecOpc == 0) {
          skipAndRecord();
          continue;
        }

        // Extract (DstReg, AddrReg, PostIncImm, QP) for regular vs post-inc.
        MCRegister DstReg, AddrReg, QP;
        int64_t PostIncImm = 0;
        if (IsPostInc) {
          if (MI.getNumOperands() < 5 || !MI.getOperand(0).isReg() ||
              !MI.getOperand(0).isDef() || !MI.getOperand(1).isReg() ||
              !MI.getOperand(1).isDef() || !MI.getOperand(2).isReg() ||
              !MI.getOperand(3).isImm() || !MI.getOperand(4).isReg() ||
              MI.getOperand(2).isUndef()) {
            skipAndRecord();
            continue;
          }
          Register D = MI.getOperand(0).getReg();
          Register AW = MI.getOperand(1).getReg();
          Register A = MI.getOperand(2).getReg();
          Register Q = MI.getOperand(4).getReg();
          PostIncImm = MI.getOperand(3).getImm();
          if (!D.isPhysical() || !AW.isPhysical() || !A.isPhysical() ||
              !Q.isPhysical() || AW != A || PostIncImm == 0 ||
              !isInt<9>(PostIncImm)) {
            skipAndRecord();
            continue;
          }
          DstReg = D.asMCReg();
          AddrReg = A.asMCReg();
          QP = Q.asMCReg();
        } else {
          if (MI.getNumOperands() < 3 || !MI.getOperand(0).isReg() ||
              !MI.getOperand(0).isDef() || !MI.getOperand(1).isReg() ||
              !MI.getOperand(2).isReg() || MI.getOperand(1).isUndef()) {
            skipAndRecord();
            continue;
          }
          Register D = MI.getOperand(0).getReg();
          Register A = MI.getOperand(1).getReg();
          Register Q = MI.getOperand(2).getReg();
          if (!D.isPhysical() || !A.isPhysical() || !Q.isPhysical()) {
            skipAndRecord();
            continue;
          }
          DstReg = D.asMCReg();
          AddrReg = A.asMCReg();
          QP = Q.asMCReg();
        }

        bool IsFP = IA64::FRRegClass.contains(DstReg);

        auto recordAndSkip = [&]() {
          recordRegAccesses(MI, ClobberedInHotSucc, ReadInHotSucc);
          HoistableAddrOps.erase(DstReg);
          if (HoistedSpecRegs.contains(DstReg))
            ClobberedAfterSpec.insert(DstReg);
          if (IsPostInc) {
            HoistableAddrOps.erase(AddrReg);
            if (HoistedSpecRegs.contains(AddrReg))
              ClobberedAfterSpec.insert(AddrReg);
          }
        };

        // Skip guaranteed non-faulting loads (stack/GOT/CP); SuperblockHoist
        // already handles non-speculative hoisting for those.
        if (!IsAlreadySpec && isGuaranteedSafeLoad(MI, TII, AddrReg)) {
          recordAndSkip();
          continue;
        }

        // Second-hop hoisting of an already-speculative load requires bundle /
        // cycle headroom in DstMBB so we never inflate DstMBB's critical path.
        if (IsAlreadySpec) {
          unsigned BaseCyc = TII.estimateBlockResourceCycles(DstMBB);
          unsigned NewCyc = TII.estimateBlockResourceCycles(DstMBB, {&MI});
          if (NewCyc > BaseCyc) {
            recordAndSkip();
            continue;
          }
        }

        // Check qualifying predicate availability in DstMBB.
        if (QP != IA64::P0) {
          if (ClobberedInHotSucc.contains(QP) || !HotSucc->isLiveIn(QP) ||
              !LiveAtTerm.contains(QP)) {
            recordAndSkip();
            continue;
          }
        }

        // Post-inc `ld*.s` safety: AddrReg is updated even on a deferred NaT
        // fault, so AddrReg must be writable, dead in SideExit, unused by
        // DstMBB terminators, and untouched earlier in HotSucc.
        if (IsPostInc) {
          if (DstReg == AddrReg ||
              !isWritableSpecDstReg(AddrReg, /*IsFP=*/false, MRI,
                                    InPrePrologue) ||
              SideExitLive.contains(AddrReg) || TermUses.contains(AddrReg) ||
              ClobberedInHotSucc.contains(AddrReg) ||
              ReadInHotSucc.contains(AddrReg) ||
              HoistedSpecRegs.contains(AddrReg) ||
              !HotSucc->isLiveIn(AddrReg) || !LiveAtTerm.contains(AddrReg)) {
            recordAndSkip();
            continue;
          }
        }

        // If DstReg == AddrReg (non-post-inc, common when RA reuses a scratch
        // register for `adds r14 = off, base; ld r14 = [r14]`), try zero-cost
        // renaming of that `adds` destination to a free scratch GR so AddrReg
        // survives unmodified for recovery.
        MachineInstr *DstAddrDefToRename = nullptr;
        MachineInstr *HotAddrDefToRename = nullptr;
        MCRegister RenamedAddrReg;
        if (!IsPostInc && DstReg == AddrReg && !IsFP &&
            isWritableSpecDstReg(DstReg, /*IsFP=*/false, MRI, InPrePrologue) &&
            !SideExitLive.contains(DstReg) && !TermUses.contains(DstReg) &&
            !HoistedSpecRegs.contains(DstReg)) {
          MachineInstr *FoundDstDef = nullptr;
          MachineInstr *FoundHotDef = nullptr;
          if (auto AIt = HoistableAddrOps.find(AddrReg);
              AIt != HoistableAddrOps.end()) {
            MachineInstr *CandAdds = AIt->second;
            MCRegister CandDst, CandBase;
            if (isHoistableAddrAdds(*CandAdds, CandDst, CandBase) &&
                CandDst == AddrReg && CandBase != DstReg &&
                !HoistedSpecRegs.contains(CandBase) &&
                HotSucc->isLiveIn(CandBase) && LiveAtTerm.contains(CandBase)) {
              bool Clean = true;
              for (auto B = std::next(CandAdds->getIterator());
                   B != MI.getIterator(); ++B) {
                if (B->readsRegister(AddrReg, TRI) ||
                    B->modifiesRegister(AddrReg, TRI) ||
                    B->modifiesRegister(CandBase, TRI)) {
                  Clean = false;
                  break;
                }
              }
              if (Clean)
                FoundHotDef = CandAdds;
            }
          } else if (!ClobberedInHotSucc.contains(DstReg) &&
                     !ReadInHotSucc.contains(DstReg) &&
                     HotSucc->isLiveIn(DstReg) && LiveAtTerm.contains(DstReg)) {
            for (auto RI = TermBegin; RI != DstMBB.begin();) {
              --RI;
              if (RI->isDebugInstr() || RI->isMetaInstruction())
                continue;
              if (RI->readsRegister(AddrReg, TRI))
                break;
              if (RI->modifiesRegister(AddrReg, TRI)) {
                MCRegister AD, AB;
                if (isHoistableAddrAdds(*RI, AD, AB) && AD == AddrReg)
                  FoundDstDef = &*RI;
                break;
              }
            }
          }
          if (FoundDstDef || FoundHotDef) {
            for (unsigned R = IA64::R14; R <= IA64::R31; ++R) {
              MCRegister Cand(R);
              if (Cand == AddrReg || MRI.isReserved(Cand) ||
                  LiveAtTerm.contains(Cand) || SideExitLive.contains(Cand) ||
                  TermUses.contains(Cand) || HotSucc->isLiveIn(Cand) ||
                  ClobberedInHotSucc.contains(Cand) ||
                  ReadInHotSucc.contains(Cand) ||
                  HoistedSpecRegs.contains(Cand))
                continue;
              bool UsedInDstTail = false;
              if (FoundDstDef) {
                for (auto DI = FoundDstDef->getIterator();
                     DI != TermBegin.getInstrIterator(); ++DI) {
                  if (DI->readsRegister(Cand, TRI) ||
                      DI->modifiesRegister(Cand, TRI)) {
                    UsedInDstTail = true;
                    break;
                  }
                }
              }
              if (!UsedInDstTail) {
                DstAddrDefToRename = FoundDstDef;
                HotAddrDefToRename = FoundHotDef;
                RenamedAddrReg = Cand;
                break;
              }
            }
          }
        }

        bool RenamedSelfAddr = (DstAddrDefToRename != nullptr) ||
                               (HotAddrDefToRename != nullptr);

        // ORC Anti-Overwrite & Dead-in-SideExit Invariants.
        if ((DstReg == AddrReg && !RenamedSelfAddr) ||
            !isWritableSpecDstReg(DstReg, IsFP, MRI, InPrePrologue) ||
            SideExitLive.contains(DstReg) || TermUses.contains(DstReg) ||
            (!DstAddrDefToRename && HotSucc->isLiveIn(DstReg)) ||
            (!HotAddrDefToRename && ClobberedInHotSucc.contains(DstReg)) ||
            ReadInHotSucc.contains(DstReg) || HoistedSpecRegs.contains(DstReg)) {
          recordAndSkip();
          continue;
        }

        if (DstAddrDefToRename) {
          DstAddrDefToRename->getOperand(0).setReg(RenamedAddrReg);
          DstAddrDefToRename->getOperand(0).setIsDead(false);
          MI.getOperand(1).setReg(RenamedAddrReg);
          AddrReg = RenamedAddrReg;
          LiveAtTerm.addReg(RenamedAddrReg);
          HotSucc->addLiveIn(RenamedAddrReg);
        } else if (HotAddrDefToRename) {
          HotAddrDefToRename->getOperand(0).setReg(RenamedAddrReg);
          HotAddrDefToRename->getOperand(0).setIsDead(false);
          MI.getOperand(1).setReg(RenamedAddrReg);
          HoistableAddrOps.erase(AddrReg);
          HoistableAddrOps[RenamedAddrReg] = HotAddrDefToRename;
          AddrReg = RenamedAddrReg;
        }

        // Verify AddrReg is either:
        //  (1) produced by a co-hoistable non-speculative ALU op in HotSucc,
        //  (2) already available in DstMBB (live-in to HotSucc & untouched), OR
        //  (3) produced by a depth-1 hoisted non-post-inc `ld*.s` in DstMBB
        //      (2-deep chained `ld.s -> ld.s`, with chk.s #1 already preceding
        //      chk.s #2 in HotSucc!).
        MachineInstr *PairedAddrOp = nullptr;
        SmallVector<MCRegister, 4> PairedAddrSrcs;
        bool IsChainedDepth2 = false;

        if (!IsPostInc) {
          if (auto AIt = HoistableAddrOps.find(AddrReg);
              AIt != HoistableAddrOps.end()) {
            MachineInstr *CandOp = AIt->second;
            MCRegister CandDst;
            SmallVector<MCRegister, 4> CandSrcs;
            if (isHoistableAddrOp(*CandOp, CandDst, CandSrcs) &&
                CandDst == AddrReg) {
              bool SrcsClean = true;
              for (MCRegister S : CandSrcs) {
                if (S == DstReg || ClobberedInHotSucc.contains(S) ||
                    HoistedSpecRegs.contains(S) || !HotSucc->isLiveIn(S) ||
                    !LiveAtTerm.contains(S)) {
                  SrcsClean = false;
                  break;
                }
              }
              if (SrcsClean) {
                bool AddrClean = true;
                for (auto Between = std::next(CandOp->getIterator());
                     Between != MI.getIterator(); ++Between) {
                  if (Between->modifiesRegister(AddrReg, TRI)) {
                    AddrClean = false;
                    break;
                  }
                  for (MCRegister S : CandSrcs) {
                    if (Between->modifiesRegister(S, TRI)) {
                      AddrClean = false;
                      break;
                    }
                  }
                  if (!AddrClean)
                    break;
                }
                if (AddrClean) {
                  PairedAddrOp = CandOp;
                  PairedAddrSrcs = std::move(CandSrcs);
                }
              }
            }
          }
        }

        if (!PairedAddrOp && !IsPostInc) {
          if (!IsAlreadySpec && HoistedSpecDepth.lookup(AddrReg) == 1 &&
              !ClobberedAfterSpec.contains(AddrReg) &&
              HotSucc->isLiveIn(AddrReg) && LiveAtTerm.contains(AddrReg)) {
            IsChainedDepth2 = true;
          } else if (ClobberedInHotSucc.contains(AddrReg) ||
                     HoistedSpecRegs.contains(AddrReg) ||
                     !HotSucc->isLiveIn(AddrReg) ||
                     !LiveAtTerm.contains(AddrReg)) {
            recordAndSkip();
            continue;
          }
        }

        // Check memory aliasing against all intervening stores in HotSucc.
        bool AliasesStore = false;
        for (const MachineInstr *StoreMI : InterveningStores) {
          if (!TII.areMemAccessesTriviallyDisjoint(*StoreMI, MI)) {
            AliasesStore = true;
            break;
          }
        }
        if (AliasesStore) {
          recordAndSkip();
          continue;
        }

        // All safety invariants satisfied: hoist paired address op (if any) +
        // convert load to `.s` and splice into DstMBB before TermBegin; leave a
        // non-terminator PSEUDO_CHK_S_{INT,FP} at the original load position
        // (unless IsAlreadySpec, whose check already lives in a later block).
        if (PairedAddrOp) {
          for (MachineOperand &MO : PairedAddrOp->operands()) {
            if (!MO.isReg())
              continue;
            if (MO.isDef())
              MO.setIsDead(false);
            else
              MO.setIsKill(false);
          }
          DstMBB.splice(TermBegin, HotSucc, PairedAddrOp->getIterator());
          if (!HotSucc->isLiveIn(AddrReg) && !MRI.isReserved(AddrReg))
            HotSucc->addLiveIn(AddrReg);
          LiveAtTerm.addReg(AddrReg);
          HoistableAddrOps.erase(AddrReg);
          ++NumSpecAddrAddsHoisted;
        }

        if (!IsAlreadySpec) {
          unsigned ChkOpc =
              IsFP ? IA64::PSEUDO_CHK_S_FP : IA64::PSEUDO_CHK_S_INT;
          auto ChkMI = BuildMI(*HotSucc, MI, MI.getDebugLoc(), TII.get(ChkOpc))
                           .addReg(DstReg)
                           .addReg(AddrReg)
                           .addImm(OrigOpc)
                           .addImm(PostIncImm)
                           .addReg(QP);
          ChkMI.cloneMemRefs(MI);
          MI.setDesc(TII.get(SpecOpc));
        }

        for (MachineOperand &MO : MI.operands()) {
          if (!MO.isReg())
            continue;
          if (MO.isDef())
            MO.setIsDead(false);
          else
            MO.setIsKill(false);
        }
        DstMBB.splice(TermBegin, HotSucc, MI.getIterator());
        HoistedSpecLoads.insert(&MI);

        if (!HotSucc->isLiveIn(DstReg) && !MRI.isReserved(DstReg))
          HotSucc->addLiveIn(DstReg);
        if (!HotSucc->isLiveIn(AddrReg) && !MRI.isReserved(AddrReg))
          HotSucc->addLiveIn(AddrReg);
        LiveAtTerm.addReg(DstReg);

        HoistedSpecRegs.insert(DstReg);
        if (!IsPostInc && !IsFP && !IsAlreadySpec)
          HoistedSpecDepth[DstReg] = IsChainedDepth2 ? 2U : 1U;
        if (DstAddrDefToRename)
          HoistedSpecRegs.insert(RenamedAddrReg);
        ClobberedInHotSucc.insert(DstReg);
        if (IsPostInc)
          ClobberedInHotSucc.insert(AddrReg);
        ReadInHotSucc.insert(AddrReg);
        for (MCRegister S : PairedAddrSrcs)
          ReadInHotSucc.insert(S);

        ++HoistedCount;
        if (!IsAlreadySpec)
          ++NumSpecLoadsHoisted;
        if (IsPostInc)
          ++NumSpecPostIncHoisted;
        if (IsChainedDepth2)
          ++NumSpecChainedHoisted;
        ModifiedPair = true;
        PassChanged = true;
        Changed = true;

        LLVM_DEBUG(dbgs() << "IA64ControlSpec: hoisted speculative load to bb."
                          << DstMBB.getNumber() << " from bb."
                          << HotSucc->getNumber() << "\n");
      }

      if (ModifiedPair) {
        DstHoistedTotal = HoistedCount;
        HotSucc->sortUniqueLiveIns();
        recomputeLivenessFlags(DstMBB);
        recomputeLivenessFlags(*HotSucc);
      }
    }

    if (!PassChanged)
      break;
  }

  if (Changed)
    sinkPseudoChkS(MF, TRI);

  return Changed;
}

//===----------------------------------------------------------------------===//
// PostMachineScheduler DAG Mutation: 0-Cycle `chk.s` Consumer Co-Scheduling
//===----------------------------------------------------------------------===//

class IA64SpecCheckDAGMutation : public ScheduleDAGMutation {
public:
  void apply(ScheduleDAGInstrs *DAG) override {
    const TargetRegisterInfo *TRI = DAG->TRI;
    const unsigned NumSUs = DAG->SUnits.size();

    for (unsigned I = 0; I < NumSUs; ++I) {
      SUnit &ChkSU = DAG->SUnits[I];
      const MachineInstr *ChkMI = ChkSU.getInstr();
      if (!ChkMI || !isPseudoChkS(ChkMI->getOpcode()))
        continue;
      if (ChkMI->getNumOperands() < 2 || !ChkMI->getOperand(0).isReg() ||
          !ChkMI->getOperand(1).isReg())
        continue;

      MCRegister ChkReg = ChkMI->getOperand(0).getReg().asMCReg();
      MCRegister AddrReg = ChkMI->getOperand(1).getReg().asMCReg();
      bool ClusteredFirst = false;

      for (unsigned J = I + 1; J < NumSUs; ++J) {
        SUnit &UseSU = DAG->SUnits[J];
        const MachineInstr *UseMI = UseSU.getInstr();
        if (!UseMI || UseMI->isDebugInstr() || UseMI->isMetaInstruction())
          continue;

        bool TouchesChk = UseMI->readsRegister(ChkReg, TRI) ||
                          UseMI->modifiesRegister(ChkReg, TRI);
        bool ModifiesAddr = UseMI->modifiesRegister(AddrReg, TRI) ||
                            clobbersViaRegMask(*UseMI, AddrReg);

        // Allow direct br.call to co-issue in the same group as chk.s when
        // ChkReg is not an outgoing call arg and AddrReg is untouched.
        if (!TouchesChk && !ModifiesAddr && UseMI->isCall() &&
            !UseMI->isReturn() && !UseMI->isIndirectBranch() &&
            (UseMI->getOpcode() == IA64::PSEUDO_CALL_DIRECT ||
             isDirectBrCallOpcode(UseMI->getOpcode()))) {
          for (SDep &SuccDep : ChkSU.Succs) {
            if (SuccDep.getSUnit() == &UseSU &&
                (SuccDep.getKind() == SDep::Order || SuccDep.isArtificial()) &&
                SuccDep.getLatency() > 0) {
              SuccDep.setLatency(0);
              for (SDep &PredDep : UseSU.Preds) {
                if (PredDep.getSUnit() == &ChkSU &&
                    PredDep.getKind() == SuccDep.getKind())
                  PredDep.setLatency(0);
              }
            }
          }
          continue;
        }

        if (!TouchesChk && !ModifiesAddr)
          continue;

        // Pure ALU / compare / direct branch consumers can co-issue in the
        // exact same instruction group as `chk.s` (0-cycle overhead). Stores,
        // calls, side-effecting ops, and writes to AddrReg must follow in a
        // later cycle (latency 1).
        bool CanCoIssue = !ModifiesAddr && !UseMI->mayLoadOrStore() &&
                          !UseMI->isCall() && !UseMI->isReturn() &&
                          !UseMI->isIndirectBranch() &&
                          !UseMI->hasUnmodeledSideEffects() &&
                          !isPseudoChkS(UseMI->getOpcode());
        unsigned WantLat = CanCoIssue ? 0U : 1U;

        bool FoundExisting = false;
        for (SDep &SuccDep : ChkSU.Succs) {
          if (SuccDep.getSUnit() == &UseSU &&
              (SuccDep.getKind() == SDep::Order || SuccDep.isArtificial() ||
               SuccDep.getKind() == SDep::Anti)) {
            FoundExisting = true;
            if ((CanCoIssue && SuccDep.getLatency() > 0) ||
                (!CanCoIssue && SuccDep.getLatency() < WantLat)) {
              SuccDep.setLatency(WantLat);
              for (SDep &PredDep : UseSU.Preds) {
                if (PredDep.getSUnit() == &ChkSU &&
                    PredDep.getKind() == SuccDep.getKind())
                  PredDep.setLatency(WantLat);
              }
            }
          }
        }

        if (!FoundExisting && !DAG->IsReachable(&ChkSU, &UseSU) &&
            !DAG->IsReachable(&UseSU, &ChkSU)) {
          SDep Dep(&ChkSU, SDep::Artificial);
          Dep.setLatency(WantLat);
          DAG->addEdge(&UseSU, Dep);
        }

        // Strongly cluster chk.s with its first 0-cycle consumer so they
        // co-issue in the same instruction group without an intervening stop.
        if (!ClusteredFirst && CanCoIssue && UseMI->readsRegister(ChkReg, TRI) &&
            !DAG->IsReachable(&UseSU, &ChkSU)) {
          SDep ClusterDep(&ChkSU, SDep::Cluster);
          ClusterDep.setLatency(0);
          DAG->addEdge(&UseSU, ClusterDep);
          ClusteredFirst = true;
        }
      }
    }
  }
};

//===----------------------------------------------------------------------===//
// Post-StopBit Recovery Block Emission & Cold Section Splitting
//===----------------------------------------------------------------------===//

static unsigned chooseRealChkSOpcode(const MachineBasicBlock &MBB,
                                     const MachineInstr &ChkPseudo,
                                     bool IsFP) {
  if (IsFP)
    return IA64::CHK_S_FP;

  // Inspect the current stop group to balance M-slot vs I0-slot pressure.
  // Default to CHK_S_M (issues on any M-unit M0-M3); switch to CHK_S_I only
  // when the stop group already has >= 2 M-only ops and 0 I-only ops.
  unsigned MOnlyCount = 0;
  unsigned IOnlyCount = 0;

  auto countUnit = [&](const MachineInstr &MI) {
    if (&MI == &ChkPseudo || MI.isDebugInstr() || MI.isMetaInstruction() ||
        MI.getOpcode() == IA64::STOP)
      return;
    IA64::UnitKind UK = IA64::getUnitKind(MI.getDesc().TSFlags);
    if (UK == IA64::UnitM)
      ++MOnlyCount;
    else if (UK == IA64::UnitI)
      ++IOnlyCount;
  };

  for (auto It = ChkPseudo.getIterator(); It != MBB.instr_begin();) {
    --It;
    if (It->getOpcode() == IA64::STOP)
      break;
    countUnit(*It);
  }
  for (auto It = std::next(ChkPseudo.getIterator()), End = MBB.instr_end();
       It != End && It->getOpcode() != IA64::STOP; ++It)
    countUnit(*It);

  if (MOnlyCount >= 2 && IOnlyCount == 0)
    return IA64::CHK_S_I;
  return IA64::CHK_S_M;
}

static bool canAbsorbIntoChkSGroup(const MachineInstr &MI, MCRegister ChkReg,
                                   MCRegister AddrReg, MCRegister QP,
                                   const TargetRegisterInfo *TRI) {
  unsigned Opc = MI.getOpcode();
  if (isPseudoChkS(Opc) || Opc == IA64::CHK_S_M || Opc == IA64::CHK_S_I ||
      Opc == IA64::CHK_S_FP || Opc == IA64::CHK_A_NC_R ||
      Opc == IA64::CHK_A_CLR_R || Opc == IA64::CHK_A_NC_F ||
      Opc == IA64::CHK_A_CLR_F)
    return false;
  if (MI.mayLoadOrStore() || MI.isReturn() || MI.isIndirectBranch() ||
      MI.isInlineAsm() || MI.isPosition() || MI.hasUnmodeledSideEffects() ||
      MI.getDesc().isTrap() || MI.getFlag(MachineInstr::FrameSetup) ||
      MI.getFlag(MachineInstr::FrameDestroy))
    return false;
  if (MI.modifiesRegister(AddrReg, TRI) || clobbersViaRegMask(MI, AddrReg))
    return false;
  if (QP != IA64::P0 &&
      (MI.modifiesRegister(QP, TRI) || clobbersViaRegMask(MI, QP)))
    return false;
  if (MI.isCall())
    return isDirectBrCallOpcode(Opc) && !MI.readsRegister(ChkReg, TRI);
  if (MI.isBranch())
    return isDirectPostExpandBranch(MI);
  return !MI.isTerminator();
}

static void emitRecoveryLoad(MachineBasicBlock &BB,
                             MachineBasicBlock::iterator InsertPt,
                             const DebugLoc &DL, unsigned OrigLoadOpc,
                             MCRegister ChkReg, MCRegister AddrReg,
                             int64_t PostIncImm, MCRegister PredReg,
                             bool IsFP, const MachineInstr &ChkPseudo,
                             const IA64InstrInfo &TII) {
  if (PostIncImm != 0) {
    // Format M3/M8 `ld*.s` always applies its post-increment update to AddrReg
    // even when deferring a NaT fault; rewind AddrReg before re-executing the
    // non-speculative post-inc load so AddrReg exits RecBB with its exact
    // post-incremented value.
    BuildMI(BB, InsertPt, DL, TII.get(IA64::ADDS), AddrReg)
        .addImm(-PostIncImm)
        .addReg(AddrReg)
        .addReg(PredReg);
    BuildMI(BB, InsertPt, DL, TII.get(IA64::STOP));
    RegState AddrDefState =
        IsFP ? RegState::Define : (RegState::Define | RegState::EarlyClobber);
    auto LoadMI = BuildMI(BB, InsertPt, DL, TII.get(OrigLoadOpc), ChkReg)
                      .addReg(AddrReg, AddrDefState)
                      .addReg(AddrReg)
                      .addImm(PostIncImm)
                      .addReg(PredReg);
    LoadMI.cloneMemRefs(ChkPseudo);
  } else {
    auto LoadMI = BuildMI(BB, InsertPt, DL, TII.get(OrigLoadOpc), ChkReg)
                      .addReg(AddrReg)
                      .addReg(PredReg);
    LoadMI.cloneMemRefs(ChkPseudo);
  }
}

static bool hasRealInstFrom(MachineBasicBlock::iterator Start,
                            MachineBasicBlock::iterator End) {
  for (auto It = Start; It != End; ++It) {
    if (It->isDebugInstr() || It->isMetaInstruction() ||
        It->getOpcode() == IA64::STOP)
      continue;
    return true;
  }
  return false;
}

static void clearKillAndDeadFlags(MachineInstr &MI) {
  for (MachineOperand &MO : MI.operands()) {
    if (!MO.isReg())
      continue;
    if (MO.isDef())
      MO.setIsDead(false);
    else
      MO.setIsKill(false);
  }
}

static bool isEligibleForColdSectionSplit(const MachineFunction &MF,
                                          bool AnyRecFromOutsideFrame) {
  if (!EnableIA64ColdSectionSplit || MF.hasBBSections() || MF.hasEHFunclets() ||
      AnyRecFromOutsideFrame)
    return false;
  const Function &F = MF.getFunction();
  if (F.hasPersonalityFn() || F.hasFnAttribute(Attribute::Naked) ||
      F.hasSection())
    return false;

  // On /GS functions, verify the stack-protector cookie offset can be encoded
  // cleanly in Windows IA-64 .xdata (32-bit signed, 8-byte aligned, no dynamic
  // stack realignment); otherwise fall back to keeping recovery blocks inline.
  const MachineFrameInfo &MFI = MF.getFrameInfo();
  if (MFI.hasStackProtectorIndex()) {
    if (MF.getSubtarget().getRegisterInfo()->hasStackRealignment(MF))
      return false;
    int64_t Off = MFI.getObjectOffset(MFI.getStackProtectorIndex());
    if (!isInt<32>(Off) || (Off & 7) != 0)
      return false;
  }

  // Keep cold recovery blocks inside the ±16 MiB chk.s / br25 displacement
  // window and require at most one prologue block so every split cold `.proc`
  // cleanly clones the parent function's single prologue unwind state.
  unsigned TotalInsts = 0;
  const MachineBasicBlock *PrologueMBB = nullptr;
  for (const MachineBasicBlock &MBB : MF) {
    if (blockHasFlag(MBB, MachineInstr::FrameSetup)) {
      if (!PrologueMBB)
        PrologueMBB = &MBB;
      else if (PrologueMBB != &MBB)
        return false;
    }
    TotalInsts += MBB.size();
  }
  return MF.size() < 4096 && TotalInsts < 65536;
}

static bool runIA64EmitRecoveryBlocks(MachineFunction &MF) {
  const IA64Subtarget &STI = MF.getSubtarget<IA64Subtarget>();
  const IA64InstrInfo &TII = *STI.getInstrInfo();
  const TargetRegisterInfo *TRI = STI.getRegisterInfo();

  SmallPtrSet<const MachineBasicBlock *, 16> OutsideFrameMBBs;
  const MachineBasicBlock *PrologueMBB = nullptr;
  bool MultiplePrologues = false;
  computeShrinkWrapOutsideFrameMBBs(MF, OutsideFrameMBBs, &PrologueMBB,
                                    &MultiplePrologues);
  bool AnyRecFromOutsideFrame = MultiplePrologues;

  SmallVector<MachineBasicBlock *, 16> Worklist;
  for (MachineBasicBlock &MBB : MF) {
    for (const MachineInstr &MI : MBB) {
      if (isPseudoChkS(MI.getOpcode())) {
        if (OutsideFrameMBBs.contains(&MBB) ||
            (PrologueMBB && PrologueMBB != &MF.front() && &MBB == PrologueMBB))
          AnyRecFromOutsideFrame = true;
        Worklist.push_back(&MBB);
        break;
      }
    }
  }
  if (Worklist.empty())
    return false;

  SmallVector<MachineBasicBlock *, 16> CreatedRecBBs;
  bool Changed = false;

  while (!Worklist.empty()) {
    MachineBasicBlock *MBB = Worklist.pop_back_val();

    // Find the first PSEUDO_CHK_S_{INT,FP} in MBB.
    auto ChkIt = MBB->end();
    for (auto It = MBB->begin(), End = MBB->end(); It != End; ++It) {
      if (isPseudoChkS(It->getOpcode())) {
        ChkIt = It;
        break;
      }
    }
    if (ChkIt == MBB->end())
      continue;

    MachineInstr &ChkPseudo = *ChkIt;
    DebugLoc DL = ChkPseudo.getDebugLoc();
    bool IsFP = (ChkPseudo.getOpcode() == IA64::PSEUDO_CHK_S_FP);
    MCRegister ChkReg = ChkPseudo.getOperand(0).getReg().asMCReg();
    MCRegister AddrReg = ChkPseudo.getOperand(1).getReg().asMCReg();
    unsigned OrigLoadOpc = static_cast<unsigned>(ChkPseudo.getOperand(2).getImm());
    int64_t PostIncImm = ChkPseudo.getOperand(3).getImm();
    MCRegister QP = ChkPseudo.getOperand(4).getReg().asMCReg();

    unsigned RealChkOpc = chooseRealChkSOpcode(*MBB, ChkPseudo, IsFP);

    // Scan forward within the same stop group to absorb safe trailing
    // consumers (giving 0-cycle hot-path `chk.s` overhead!).
    SmallVector<MachineInstr *, 8> Absorbed;
    auto ScanIt = std::next(ChkIt);
    bool StoppedAtExplicitStop = false;

    for (; ScanIt != MBB->end(); ++ScanIt) {
      if (ScanIt->getOpcode() == IA64::STOP) {
        StoppedAtExplicitStop = true;
        break;
      }
      if (ScanIt->isDebugInstr() || ScanIt->isMetaInstruction())
        continue;
      if (!canAbsorbIntoChkSGroup(*ScanIt, ChkReg, AddrReg, QP, TRI))
        break;
      Absorbed.push_back(&*ScanIt);
      if (ScanIt->isCall()) {
        ++ScanIt;
        if (ScanIt != MBB->end() && ScanIt->getOpcode() == IA64::STOP)
          StoppedAtExplicitStop = true;
        break;
      }
    }

    // If any absorbed branch is followed by a non-absorbable instruction, roll
    // back absorbed branches so we never split inside terminators.
    bool ReachedGroupEnd = StoppedAtExplicitStop || (ScanIt == MBB->end());
    if (!ReachedGroupEnd) {
      while (!Absorbed.empty() && Absorbed.back()->isTerminator()) {
        ScanIt = Absorbed.back()->getIterator();
        Absorbed.pop_back();
      }
    }

    auto SplitPoint = StoppedAtExplicitStop ? std::next(ScanIt) : ScanIt;
    bool HasTail = hasRealInstFrom(SplitPoint, MBB->end());

    // Determine whether Case 2 (no split needed, absorbed through end of MBB)
    // has a valid resume/branch destination.
    bool AbsorbedEndsWithUncondBr =
        !Absorbed.empty() && isDirectUncondMbbBranch(*Absorbed.back());
    MachineBasicBlock *FallthroughBB = nullptr;
    if (!HasTail && !AbsorbedEndsWithUncondBr) {
      auto NextIt = std::next(MBB->getIterator());
      if (NextIt != MF.end() && MBB->isSuccessor(&*NextIt))
        FallthroughBB = &*NextIt;
      else {
        // Rare defensive fallback: no valid fallthrough block (e.g. unreachable
        // tail). Stop absorbing before terminators and do not absorb.
        Absorbed.clear();
        ScanIt = std::next(ChkIt);
        StoppedAtExplicitStop =
            (ScanIt != MBB->end() && ScanIt->getOpcode() == IA64::STOP);
        SplitPoint = StoppedAtExplicitStop ? std::next(ScanIt) : ScanIt;
        HasTail = hasRealInstFrom(SplitPoint, MBB->end());
        if (!HasTail) {
          emitRecoveryLoad(*MBB, ChkPseudo.getIterator(), DL, OrigLoadOpc,
                           ChkReg, AddrReg, PostIncImm, QP, IsFP, ChkPseudo,
                           TII);
          ChkPseudo.eraseFromParent();
          recomputeLivenessFlags(*MBB);
          Changed = true;
          continue;
        }
      }
    }

    // Create out-of-line recovery block at the tail of MF.
    MachineBasicBlock *RecBB = MF.CreateMachineBasicBlock();
    MF.push_back(RecBB);
    RecBB->setLabelMustBeEmitted();
    CreatedRecBBs.push_back(RecBB);

    MachineBasicBlock *ResumeBB = nullptr;

    if (HasTail) {
      // Split MBB right after the absorbed stop group into ResumeBB (placed
      // immediately after MBB so hot execution falls through with 0 branches).
      if (!StoppedAtExplicitStop)
        BuildMI(*MBB, SplitPoint, DL, TII.get(IA64::STOP));

      ResumeBB = MF.CreateMachineBasicBlock(MBB->getBasicBlock());
      MF.insert(std::next(MBB->getIterator()), ResumeBB);
      ResumeBB->splice(ResumeBB->end(), MBB, SplitPoint, MBB->end());
      ResumeBB->transferSuccessorsAndUpdatePHIs(MBB);

      MBB->addSuccessor(ResumeBB, BranchProbability::getOne());
      RecBB->addSuccessor(ResumeBB, BranchProbability::getOne());

      // Populate RecBB: non-speculative load ;; absorbed consumers ;; br ResumeBB
      emitRecoveryLoad(*RecBB, RecBB->end(), DL, OrigLoadOpc, ChkReg, AddrReg,
                       PostIncImm, IA64::P0, IsFP, ChkPseudo, TII);
      BuildMI(RecBB, DL, TII.get(IA64::STOP));

      for (MachineInstr *AbsMI : Absorbed) {
        MachineInstr *Cloned = MF.CloneMachineInstr(AbsMI);
        clearKillAndDeadFlags(*Cloned);
        RecBB->push_back(Cloned);
      }
      if (!Absorbed.empty())
        BuildMI(RecBB, DL, TII.get(IA64::STOP));

      BuildMI(RecBB, DL, TII.get(IA64::BR_UNCOND_SPTK_FEW)).addMBB(ResumeBB);

      // ResumeBB may contain additional PSEUDO_CHK_S_* instructions.
      for (const MachineInstr &RMI : *ResumeBB) {
        if (isPseudoChkS(RMI.getOpcode())) {
          Worklist.push_back(ResumeBB);
          break;
        }
      }
    } else {
      // Absorbed through MBB.end(): no hot-path split required!
      emitRecoveryLoad(*RecBB, RecBB->end(), DL, OrigLoadOpc, ChkReg, AddrReg,
                       PostIncImm, IA64::P0, IsFP, ChkPseudo, TII);
      BuildMI(RecBB, DL, TII.get(IA64::STOP));

      bool RecHasTerminator = false;
      for (MachineInstr *AbsMI : Absorbed) {
        MachineInstr *Cloned = MF.CloneMachineInstr(AbsMI);
        clearKillAndDeadFlags(*Cloned);
        RecBB->push_back(Cloned);
        if (Cloned->isTerminator())
          RecHasTerminator = true;
        if (Cloned->isBranch() && Cloned->getNumOperands() >= 1 &&
            Cloned->getOperand(0).isMBB()) {
          MachineBasicBlock *Tgt = Cloned->getOperand(0).getMBB();
          if (!RecBB->isSuccessor(Tgt))
            RecBB->addSuccessor(Tgt);
        }
      }

      if (!AbsorbedEndsWithUncondBr) {
        assert(FallthroughBB && "Expected valid fallthrough block");
        if (!Absorbed.empty() && !RecHasTerminator)
          BuildMI(RecBB, DL, TII.get(IA64::STOP));
        BuildMI(RecBB, DL, TII.get(IA64::BR_UNCOND_SPTK_FEW))
            .addMBB(FallthroughBB);
        if (!RecBB->isSuccessor(FallthroughBB))
          RecBB->addSuccessor(FallthroughBB);
      }
    }

    // Replace PSEUDO_CHK_S_{INT,FP} with real CHK_S_M / CHK_S_I / CHK_S_FP.
    BuildMI(*MBB, ChkPseudo, DL, TII.get(RealChkOpc))
        .addReg(ChkReg)
        .addMBB(RecBB)
        .addReg(QP);
    ChkPseudo.eraseFromParent();

    // Recompute exact live-ins and kill/dead flags so MachineVerifier passes.
    if (ResumeBB) {
      recomputeLiveIns(*ResumeBB);
      recomputeLivenessFlags(*ResumeBB);
    }
    recomputeLiveIns(*RecBB);
    recomputeLivenessFlags(*RecBB);
    recomputeLivenessFlags(*MBB);

    ++NumRecoveryBlocksEmitted;
    NumSameGroupConsumersAbsorbed += Absorbed.size();
    Changed = true;
  }

  // Assign cold recovery blocks at the tail of MF to `.text$zy` (WinCOFF) or
  // `.text.split.<fn>` (ELF) when eligible.
  if (!CreatedRecBBs.empty() &&
      isEligibleForColdSectionSplit(MF, AnyRecFromOutsideFrame)) {
    CreatedRecBBs.front()->setAlignment(Align(16));
    for (MachineBasicBlock *RecBB : CreatedRecBBs) {
      RecBB->setSectionID(MBBSectionID::ColdSectionID);
      ++NumColdRecoveryBlocksSplit;
    }
    MF.setBBSectionsType(BasicBlockSection::Preset);
    MF.assignBeginEndSections();
  }

  return Changed;
}

//===----------------------------------------------------------------------===//
// Legacy Pass Manager Wrappers
//===----------------------------------------------------------------------===//

class IA64ControlSpecLegacy : public MachineFunctionPass {
public:
  static char ID;

  IA64ControlSpecLegacy() : MachineFunctionPass(ID) {
    initializeIA64ControlSpecLegacyPass(*PassRegistry::getPassRegistry());
  }

  StringRef getPassName() const override {
    return "IA-64 hardware control speculation pass";
  }

  MachineFunctionProperties getRequiredProperties() const override {
    return MachineFunctionProperties().setNoVRegs();
  }

  bool runOnMachineFunction(MachineFunction &MF) override {
    return runIA64ControlSpec(MF);
  }
};

class IA64EmitRecoveryBlocksLegacy : public MachineFunctionPass {
public:
  static char ID;

  IA64EmitRecoveryBlocksLegacy() : MachineFunctionPass(ID) {
    initializeIA64EmitRecoveryBlocksLegacyPass(
        *PassRegistry::getPassRegistry());
  }

  StringRef getPassName() const override {
    return "IA-64 control speculation recovery block emission pass";
  }

  MachineFunctionProperties getRequiredProperties() const override {
    return MachineFunctionProperties().setNoVRegs();
  }

  bool runOnMachineFunction(MachineFunction &MF) override {
    return runIA64EmitRecoveryBlocks(MF);
  }
};

} // end anonymous namespace

char IA64ControlSpecLegacy::ID = 0;
char IA64EmitRecoveryBlocksLegacy::ID = 0;

INITIALIZE_PASS(IA64ControlSpecLegacy, "ia64-control-spec",
                "IA-64 hardware control speculation pass", false, false)

INITIALIZE_PASS(IA64EmitRecoveryBlocksLegacy, "ia64-emit-recovery-blocks",
                "IA-64 control speculation recovery block emission pass", false,
                false)

FunctionPass *llvm::createIA64ControlSpecPass() {
  return new IA64ControlSpecLegacy();
}

FunctionPass *llvm::createIA64EmitRecoveryBlocksPass() {
  return new IA64EmitRecoveryBlocksLegacy();
}

std::unique_ptr<ScheduleDAGMutation>
IA64Subtarget::createSpecCheckDAGMutation() {
  return std::make_unique<IA64SpecCheckDAGMutation>();
}

PreservedAnalyses
IA64ControlSpecPass::run(MachineFunction &MF,
                         MachineFunctionAnalysisManager &MFAM) {
  MFPropsModifier _(*this, MF);
  if (!runIA64ControlSpec(MF))
    return PreservedAnalyses::all();
  auto PA = getMachineFunctionPassPreservedAnalyses();
  PA.preserveSet<CFGAnalyses>();
  return PA;
}

PreservedAnalyses
IA64EmitRecoveryBlocksPass::run(MachineFunction &MF,
                                MachineFunctionAnalysisManager &MFAM) {
  MFPropsModifier _(*this, MF);
  if (!runIA64EmitRecoveryBlocks(MF))
    return PreservedAnalyses::all();
  return PreservedAnalyses::none();
}
