//===-- IA64VLIWCommon.cpp - Shared IA-64 EPIC Scheduler/Bundler Utilities --===//
//
// Part of the LLVM Project, under the Apache License v2.0 with LLVM Exceptions.
// See https://llvm.org/LICENSE.txt for license information.
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
//
//===----------------------------------------------------------------------===//

#include "IA64VLIWCommon.h"
#include "llvm/ADT/Statistic.h"

#define DEBUG_TYPE "ia64-vliw-bundler-scheduler"

STATISTIC(NumCyclesScheduled, "Number of IA-64 EPIC issue cycles scheduled");
STATISTIC(NumSixOpCycles, "Number of 6-op 2-bundle IA-64 issue cycles emitted");
STATISTIC(NumBundlesEmitted, "Number of 128-bit IA-64 bundles emitted");
STATISTIC(NumPPGEdgesSuppressed,
          "Number of false WAW/WAR DAG edges suppressed via PPG");
STATISTIC(NumMidStopFusionsMMI,
          "Number of .m;mi mid-bundle stop fusions performed");
STATISTIC(NumMidStopFusionsMII,
          "Number of .mi;i mid-bundle stop fusions performed");
STATISTIC(NumCycleBalanceMoves,
          "Number of pre-DP cross-cycle 1-op/2-op balance moves performed");
STATISTIC(NumMultiWayBranchCycles,
          "Number of multi-way .mbb/.bbb branch cycles emitted");
STATISTIC(NumPredNopFills,
          "Number of cross-block predecessor NOP-slot hoists performed");
STATISTIC(NumPredEmptyBundlesDeleted,
          "Number of emptied successor bundles deleted after predecessor fill");
STATISTIC(NumChkSMEmitted,
          "Number of control-speculation checks routed to M-unit (chk.s.m)");
STATISTIC(NumChkSIEmitted,
          "Number of control-speculation checks routed to I-unit (chk.s.i)");
STATISTIC(NumChkSFPEmitted,
          "Number of FP control-speculation checks emitted (chk.s)");
STATISTIC(NumFreeSlotLFetchRead,
          "Number of zero-cost free-slot lfetch.nt1 prefetches inserted");
STATISTIC(NumFreeSlotLFetchWrite,
          "Number of zero-cost free-slot lfetch.excl.nt1 prefetches inserted");
STATISTIC(NumBranchesCalibrated,
          "Number of IA-64 branch hints calibrated (.few/.many, .dptk/.dpnt)");
STATISTIC(NumCrossBranchHoists,
          "Number of post-RA instructions hoisted across branches");
STATISTIC(NumCrossBranchScratchRenames,
          "Number of cross-branch hoists unlocked via scratch GR/FR/PR renaming");
STATISTIC(NumJoinBlockCompHoists,
          "Number of join-block instructions hoisted via all-pred clones");
STATISTIC(NumTinyEpilogueDups,
          "Number of tiny return epilogues tail-duplicated into predecessors");
STATISTIC(NumTinyJumpTargetDups,
          "Number of tiny unconditional-jump target blocks tail-duplicated");
STATISTIC(NumEmptyTrampolinesFolded,
          "Number of empty branch trampolines folded into multi-way bundles");
STATISTIC(NumEarlyExitCountedLoopsFolded,
          "Number of early-exit counted loops/branches folded and inverted");
STATISTIC(NumLeafReturnsFolded,
          "Number of conditional/fallthrough leaf return branches folded");
STATISTIC(NumEpilogueRestoresHoisted,
          "Number of I0-only epilogue register restores pre-hoisted");
STATISTIC(NumCondBranchCallCoIssues,
          "Number of fallthrough br.call ops co-issued with conditional branches");


using namespace llvm;

namespace llvm::IA64 {

#define GET_IA64DispersalTable_IMPL
#define GET_IA64TemplateTable_IMPL
#include "IA64GenSearchableTables.inc"

} // namespace llvm::IA64

namespace llvm::ia64_vliw {

cl::opt<bool> EnablePostRACrossBranchHoist(
    "ia64-enable-postra-cross-branch-hoist", cl::init(true), cl::Hidden,
    cl::desc("Enable post-RA cross-branch global wavefront hoisting"));
cl::opt<bool> EnablePostRAJoinBlockHoist(
    "ia64-enable-postra-join-hoist", cl::init(true), cl::Hidden,
    cl::desc("Enable multi-predecessor join-block compensation hoisting"));
cl::opt<unsigned> JoinBlockHoistMaxPreds(
    "ia64-join-hoist-max-preds", cl::init(3), cl::Hidden,
    cl::desc("Maximum predecessors for join-block compensation hoisting"));
cl::opt<unsigned> JoinBlockHoistMaxOps(
    "ia64-join-hoist-max-ops", cl::init(6), cl::Hidden,
    cl::desc("Maximum ops hoisted per join block"));
cl::opt<bool> EnableTinyEpilogueDup(
    "ia64-enable-tiny-epilogue-dup", cl::init(true), cl::Hidden,
    cl::desc("Enable tiny shared epilogue tail-duplication"));
cl::opt<unsigned> TinyEpilogueMaxOps(
    "ia64-tiny-epilogue-max-ops", cl::init(5), cl::Hidden,
    cl::desc("Maximum real ops in a tiny shared epilogue for tail-duplication"));
cl::opt<unsigned> EpilogueUncondDupMaxOps(
    "ia64-epilogue-uncond-dup-max-ops", cl::init(5), cl::Hidden,
    cl::desc("Maximum real ops in an epilogue for general unconditional-jump "
             "tail-duplication"));
cl::opt<unsigned> EpilogueUncondDupMaxPreds(
    "ia64-epilogue-uncond-dup-max-preds", cl::init(8), cl::Hidden,
    cl::desc("Maximum predecessors of a shared (>3-op) epilogue for general "
             "unconditional-jump tail-duplication"));
cl::opt<bool> EnableTinyJumpTargetDup(
    "ia64-enable-tiny-jump-dup", cl::init(true), cl::Hidden,
    cl::desc("Enable tail-duplication of tiny unconditional-branch target blocks"));
cl::opt<unsigned> TinyJumpTargetMaxOps(
    "ia64-tiny-jump-max-ops", cl::init(3), cl::Hidden,
    cl::desc("Maximum real ops in a non-epilogue jump target for "
             "tail-duplication"));
cl::opt<bool> EnableDeferEpilogueSpRestore(
    "ia64-defer-epilogue-sp-restore", cl::init(true), cl::Hidden,
    cl::desc("Defer FrameDestroy SP restore into the return cycle"));
cl::opt<bool> EnableHoistSuffixSlotCheck(
    "ia64-hoist-suffix-slot-check", cl::init(true), cl::Hidden,
    cl::desc("Enforce per-suffix-cycle 6-op cap during cross-branch hoisting"));
cl::opt<bool> EnableFoldEmptyTrampolines(
    "ia64-enable-fold-empty-trampolines", cl::init(true), cl::Hidden,
    cl::desc("Fold single-instruction fallthrough unconditional branch blocks"));
cl::opt<bool> EnableLeafReturnFold(
    "ia64-enable-leaf-ret-fold", cl::init(true), cl::Hidden,
    cl::desc("Fold conditional/fallthrough branches to zero-frame br.ret blocks"));
cl::opt<bool> EnableEpilogueRestoreHoist(
    "ia64-enable-epilogue-restore-hoist", cl::init(true), cl::Hidden,
    cl::desc("Pre-hoist I0-only epilogue restores (mov.ret b0/mov pr/ar.pfs)"));
cl::opt<unsigned> EpilogueHoistMaxPreds(
    "ia64-epilogue-hoist-max-preds", cl::init(8), cl::Hidden,
    cl::desc("Maximum predecessors for epilogue I0-only restore pre-hoisting"));
cl::opt<bool> EnablePostRABranchCallCoIssue(
    "ia64-enable-postra-br-call-coissue", cl::init(true), cl::Hidden,
    cl::desc("Enable fallthrough br.call co-issue with conditional branches"));
cl::opt<unsigned> CrossBranchMinProbPct(
    "ia64-cross-branch-min-prob", cl::init(0), cl::Hidden,
    cl::desc("Minimum edge probability (%) for post-RA speculative hoisting"));
cl::opt<unsigned> CrossBranchMaxHoistPerEdge(
    "ia64-cross-branch-max-hoist", cl::init(8), cl::Hidden,
    cl::desc("Maximum ops hoisted per edge in post-RA cross-branch hoisting"));
cl::opt<unsigned> CrossBranchMaxHops(
    "ia64-cross-branch-max-hops", cl::init(3), cl::Hidden,
    cl::desc("Maximum cross-branch hoist hops per instruction"));
cl::opt<bool> EnableCrossBranchSafeLoads(
    "ia64-cross-branch-safe-loads", cl::init(true), cl::Hidden,
    cl::desc("Allow hoisting guaranteed-safe stack/GOT/CP loads across branches"));
cl::opt<bool> EnableCrossBranchHoistLdS(
    "ia64-cross-branch-hoist-lds", cl::init(true), cl::Hidden,
    cl::desc("Allow hoisting already-speculative ld.s across branches"));
cl::opt<bool> EnableCrossBranchPRRename(
    "ia64-cross-branch-pr-rename", cl::init(true), cl::Hidden,
    cl::desc("Enable on-demand volatile PR/FR renaming during cross-branch hoist"));
cl::opt<bool> EnableCrossBranchCoalesce4Op(
    "ia64-coalesce-4op-cycles", cl::init(true), cl::Hidden,
    cl::desc("Allow balanceCyclesBeforeDP to coalesce 2+2 into 4-op branch cycles"));
cl::opt<bool> EnableCoalesce13Cycles(
    "ia64-coalesce-13-cycles", cl::init(true), cl::Hidden,
    cl::desc("Allow balanceCyclesBeforeDP to coalesce 1+3 and 3+1 into 4-op cycles"));
cl::opt<bool> EnableCoalesce22Cycles(
    "ia64-coalesce-22-cycles", cl::init(true), cl::Hidden,
    cl::desc("Allow balanceCyclesBeforeDP to coalesce 2+2 into 4-op cycles at zero bundle cost"));


void noteCyclesScheduled() { ++NumCyclesScheduled; }
void noteSixOpCycles() { ++NumSixOpCycles; }
void noteBundlesEmitted() { ++NumBundlesEmitted; }
void notePPGEdgesSuppressed() { ++NumPPGEdgesSuppressed; }
void noteMidStopFusionsMMI() { ++NumMidStopFusionsMMI; }
void noteMidStopFusionsMII() { ++NumMidStopFusionsMII; }
void noteCycleBalanceMoves() { ++NumCycleBalanceMoves; }
void noteMultiWayBranchCycles() { ++NumMultiWayBranchCycles; }
void notePredNopFills() { ++NumPredNopFills; }
void notePredEmptyBundlesDeleted() { ++NumPredEmptyBundlesDeleted; }
void noteChkSMEmitted() { ++NumChkSMEmitted; }
void noteChkSIEmitted() { ++NumChkSIEmitted; }
void noteChkSFPEmitted() { ++NumChkSFPEmitted; }
void noteFreeSlotLFetchRead() { ++NumFreeSlotLFetchRead; }
void noteFreeSlotLFetchWrite() { ++NumFreeSlotLFetchWrite; }
void noteBranchesCalibrated() { ++NumBranchesCalibrated; }
void noteCrossBranchHoists() { ++NumCrossBranchHoists; }
void noteCrossBranchScratchRenames() { ++NumCrossBranchScratchRenames; }
void noteJoinBlockCompHoists() { ++NumJoinBlockCompHoists; }
void noteTinyEpilogueDups() { ++NumTinyEpilogueDups; }
void noteTinyJumpTargetDups() { ++NumTinyJumpTargetDups; }
void noteEmptyTrampolinesFolded() { ++NumEmptyTrampolinesFolded; }
void noteEarlyExitCountedLoopsFolded() { ++NumEarlyExitCountedLoopsFolded; }
void noteLeafReturnsFolded() { ++NumLeafReturnsFolded; }
void noteEpilogueRestoresHoisted() { ++NumEpilogueRestoresHoisted; }
void noteCondBranchCallCoIssues() { ++NumCondBranchCallCoIssues; }

DispersalLimits getDispersalLimits(const IA64Subtarget &STI) {
  IA64::MicroArchID ArchID = IA64::ArchItanium2;
  if (STI.isPoulson()) {
    ArchID = IA64::ArchPoulson;
  } else if (STI.isItanium1()) {
    ArchID = IA64::ArchItanium1;
  } else {
    StringRef CPU = !STI.getTuneCPU().empty() ? STI.getTuneCPU() : STI.getCPU();
    if (CPU == "montecito" || CPU == "montvale" || CPU == "itanium2-p9000")
      ArchID = IA64::ArchMontecito;
    else if (CPU == "tukwila")
      ArchID = IA64::ArchTukwila;
  }

  const IA64::DispersalTableEntry *Entry = IA64::lookupDispersalLimits(ArchID);
  assert(Entry && "Missing IA64DispersalTable entry for MicroArchID");

  DispersalLimits L;
  // Cap each issue cycle at 2 bundles (6 ops) for strict 6-wide dispersal.
  L.MaxBundlesPerCycle = std::min<unsigned>(Entry->MaxBundlesPerCycle,
                                            MaxCycleBundles);
  L.MaxM = Entry->MaxM;
  L.MaxTrueM = Entry->MaxTrueM;
  L.MaxMLoad = Entry->MaxMLoad;
  L.MaxMStore = Entry->MaxMStore;
  L.MaxI = Entry->MaxI;
  L.MaxTrueI = Entry->MaxTrueI;
  L.MaxALU = Entry->MaxALU;
  L.MaxF = Entry->MaxF;
  L.MaxB = Entry->MaxB;
  L.DynamicAToM = Entry->DynamicAToM;
  L.PreferMMALUInI = Entry->PreferMMALUInI;
  L.AvoidEvenMII = Entry->AvoidEvenMII;
  return L;
}

//===----------------------------------------------------------------------===//
// Architectural Classification & Helper Utilities
//===----------------------------------------------------------------------===//

bool isConstantHardwiredReg(MCRegister Reg) {
  return Reg == IA64::R0 || Reg == IA64::F0 || Reg == IA64::F1 ||
         Reg == IA64::P0;
}

bool isHardRegionBarrier(const MachineInstr &MI) {
  return MI.isInlineAsm() || MI.isEHLabel() || MI.isPosition() || MI.isBundle();
}

bool isTransparentMeta(const MachineInstr &MI) {
  return !isHardRegionBarrier(MI) &&
         (MI.isDebugInstr() || MI.isImplicitDef() || MI.isKill() ||
          MI.isCFIInstruction() || MI.isMetaInstruction() || MI.isTransient());
}

bool isFPLoadInstr(const MachineInstr &MI) {
  if (!MI.mayLoad() || MI.getNumOperands() == 0)
    return false;
  const MachineOperand &Op0 = MI.getOperand(0);
  return Op0.isReg() && Op0.isDef() && IA64::FRRegClass.contains(Op0.getReg());
}

/// Return the 64-bit predicate-register write bitmask (bits 1..63 -> p1..p63)
/// for whole-PR / masked-PR writer instructions, or 0 for ordinary ops.
uint64_t getWholePRWriteMask(const MachineInstr &MI) {
  unsigned Opc = MI.getOpcode();
  if (Opc == IA64::MOV_TO_PR) {
    uint64_t ImmMask = 0x1FFFFULL;
    if (MI.getNumOperands() >= 2 && MI.getOperand(1).isImm())
      ImmMask = static_cast<uint64_t>(MI.getOperand(1).getImm()) & 0x1FFFFULL;
    uint64_t PRBits = ImmMask & 0xFFFEULL; // p1..p15
    if (ImmMask & (1ULL << 16))
      PRBits |= ~0xFFFFULL; // p16..p63
    return PRBits;
  }
  if (Opc == IA64::MOV_TO_PR_ROT)
    return ~0xFFFFULL; // p16..p63
  if (IA64::isModSchedBranch(MI.getDesc().TSFlags) || Opc == IA64::CLRRRB ||
      Opc == IA64::CLRRRB_PR || Opc == IA64::RFI)
    return ~1ULL; // p1..p63
  return 0ULL;
}

bool isMovRetToBROpc(unsigned Opc) {
  switch (Opc) {
  case IA64::MOV_RET_TO_BR:
  case IA64::MOV_RET_TO_BR_SPTK:
  case IA64::MOV_RET_TO_BR_DPTK:
  case IA64::MOV_RET_TO_BR_IMP:
  case IA64::MOV_RET_TO_BR_SPTK_IMP:
  case IA64::MOV_RET_TO_BR_DPTK_IMP:
    return true;
  default:
    return false;
  }
}

bool isMovToBROpc(unsigned Opc) {
  if (isMovRetToBROpc(Opc))
    return true;
  switch (Opc) {
  case IA64::MOV_TO_BR:
  case IA64::MOV_TO_BR_SPTK:
  case IA64::MOV_TO_BR_DPTK:
  case IA64::MOV_TO_BR_IMP:
  case IA64::MOV_TO_BR_SPTK_IMP:
  case IA64::MOV_TO_BR_DPTK_IMP:
    return true;
  default:
    return false;
  }
}

bool isSt8SpillOpc(unsigned Opc) {
  switch (Opc) {
  case IA64::ST8_SPILL:
  case IA64::ST8_SPILL_NTA:
  case IA64::ST8_SPILL_IMM:
  case IA64::ST8_SPILL_NTA_IMM:
    return true;
  default:
    return false;
  }
}

bool isLd8FillOpc(unsigned Opc) {
  switch (Opc) {
  case IA64::LD8_FILL:
  case IA64::LD8_FILL_NT1:
  case IA64::LD8_FILL_NTA:
  case IA64::LD8_FILL_REG:
  case IA64::LD8_FILL_NT1_REG:
  case IA64::LD8_FILL_NTA_REG:
  case IA64::LD8_FILL_IMM:
  case IA64::LD8_FILL_NT1_IMM:
  case IA64::LD8_FILL_NTA_IMM:
    return true;
  default:
    return false;
  }
}

bool isMemFenceOpc(unsigned Opc) {
  return Opc == IA64::MF || Opc == IA64::MF_A;
}

bool isSerializationOpc(unsigned Opc) {
  return Opc == IA64::SRLZ_D || Opc == IA64::SRLZ_I;
}

bool isChkSPseudoOpc(unsigned Opc) {
  switch (Opc) {
  case IA64::PSEUDO_CHK_S_GR:
  case IA64::PSEUDO_CHK_S_M:
  case IA64::PSEUDO_CHK_S_I:
  case IA64::PSEUDO_CHK_S_FR:
  case IA64::PSEUDO_CHK_S_CHAIN_IMM_GR:
  case IA64::PSEUDO_CHK_S_CHAIN_IMM_M:
  case IA64::PSEUDO_CHK_S_CHAIN_IMM_I:
  case IA64::PSEUDO_CHK_S_CHAIN_REG_GR:
  case IA64::PSEUDO_CHK_S_CHAIN_REG_M:
  case IA64::PSEUDO_CHK_S_CHAIN_REG_I:
    return true;
  default:
    return false;
  }
}

bool isIndirectBranchOrCall(const MachineInstr &MI) {
  const MCInstrDesc &Desc = MI.getDesc();
  if (Desc.isIndirectBranch() ||
      (Desc.isReturn() && MI.getOpcode() != IA64::RFI))
    return true;
  if (Desc.isCall() && IA64::getUnitKind(Desc.TSFlags) == IA64::UnitB) {
    if (MI.getNumOperands() >= 2 && MI.getOperand(1).isReg() &&
        IA64::BRRegClass.contains(MI.getOperand(1).getReg()))
      return true;
  }
  return false;
}

unsigned getNopOpcodeForUnit(IA64::UnitKind U) {
  switch (U) {
  case IA64::UnitM:
  case IA64::UnitA:
    return IA64::NOP_M;
  case IA64::UnitI:
    return IA64::NOP_I;
  case IA64::UnitF:
    return IA64::NOP_F;
  case IA64::UnitB:
    return IA64::NOP_B;
  case IA64::UnitX:
    return IA64::NOP_X;
  case IA64::UnitL:
  case IA64::UnitNone:
    return IA64::NOP_M;
  }
  return IA64::NOP_M;
}

MCRegister extractInstQP(const MachineInstr &MI) {
  if (!IA64::isPredicated(MI.getDesc().TSFlags))
    return IA64::P0;
  int PIdx = MI.findFirstPredOperandIdx();
  if (PIdx != -1 && MI.getOperand(PIdx).isReg() &&
      MI.getOperand(PIdx).getReg().isPhysical())
    return MI.getOperand(PIdx).getReg().asMCReg();
  return IA64::P0;
}

unsigned getPRIndexOrZero(MCRegister Reg) {
  if (Reg >= IA64::P0 && Reg <= IA64::P63)
    return static_cast<unsigned>(Reg - IA64::P0);
  return 0;
}

bool isPredicatedNonUncond(const MachineInstr &MI) {
  uint64_t TS = MI.getDesc().TSFlags;
  if (!IA64::isPredicated(TS) || IA64::isUncondPredWriter(TS))
    return false;
  return extractInstQP(MI) != IA64::P0;
}

bool isPureRegSideEffectOpc(const MachineInstr &MI) {
  unsigned Opc = MI.getOpcode();
  // MOV_TO_AR_M / MOV_FROM_AR_M on ar.unat (AR36) or ar.ccv (AR32) are tracked
  // explicitly via DAG register/UNAT edges; keep all other M-unit ARs (ar.bsp,
  // ar.itc, ar.rsc, ar.k*) conservatively serialized.
  if (Opc == IA64::MOV_TO_AR_M || Opc == IA64::MOV_IMM_TO_AR_M ||
      Opc == IA64::MOV_FROM_AR_M) {
    for (const MachineOperand &MO : MI.operands()) {
      if (MO.isReg() &&
          (MO.getReg() == IA64::AR36 || MO.getReg() == IA64::AR32))
        return true;
    }
    return false;
  }
  return isMovToBROpc(Opc) || Opc == IA64::MOV_FROM_BR ||
         Opc == IA64::MOV_TO_AR_I || Opc == IA64::MOV_IMM_TO_AR_I ||
         Opc == IA64::MOV_FROM_AR_I || Opc == IA64::MOV_TO_PR ||
         Opc == IA64::MOV_TO_PR_ROT || Opc == IA64::MOV_FROM_PR ||
         Opc == IA64::FSETC_S0 || Opc == IA64::FSETC_S1 ||
         Opc == IA64::FSETC_S2 || Opc == IA64::FSETC_S3 ||
         Opc == IA64::FCLRF_S0 || Opc == IA64::FCLRF_S1 ||
         Opc == IA64::FCLRF_S2 || Opc == IA64::FCLRF_S3 ||
         Opc == IA64::FCHKF_S0 || Opc == IA64::FCHKF_S1 ||
         Opc == IA64::FCHKF_S2 || Opc == IA64::FCHKF_S3;
}

bool isAcquireReleaseOrAtomicOpc(const MachineInstr &MI,
                                 const IA64InstrInfo &TII) {
  if (MI.mayLoad() && MI.mayStore())
    return true;
  StringRef Name = TII.getName(MI.getOpcode());
  return Name.contains("_ACQ") || Name.contains("_REL");
}

bool isOrderedMemoryOp(const MachineInstr &MI, const IA64InstrInfo &TII) {
  unsigned Opc = MI.getOpcode();
  if (Opc == IA64::ALLOC)
    return false;
  uint64_t TS = MI.getDesc().TSFlags;
  if (MI.isCall() || isMemFenceOpc(Opc) || isSerializationOpc(Opc) ||
      MI.getDesc().isTrap())
    return true;
  IA64::ALATKind AK = IA64::getALATKind(TS);
  if (AK == IA64::ALAT_InvalAll)
    return true;
  if (MI.mayLoadOrStore()) {
    if (isAcquireReleaseOrAtomicOpc(MI, TII))
      return true;
    for (const MachineMemOperand *MMO : MI.memoperands()) {
      if (!MMO->isUnordered())
        return true;
    }
    return false;
  }
  if (MI.hasUnmodeledSideEffects() && !MI.isBranch() && !MI.isReturn() &&
      !IA64::isNopOrHint(TS) && !isPureRegSideEffectOpc(MI))
    return true;
  return false;
}

bool isNonStoreALAT(IA64::ALATKind K) {
  return K != IA64::ALAT_None && K != IA64::ALAT_Store;
}

bool areSameStackObjectOverlap(const MachineInstr &A, const MachineInstr &B) {
  if (!A.hasOneMemOperand() || !B.hasOneMemOperand())
    return false;
  const MachineMemOperand *MA = *A.memoperands_begin();
  const MachineMemOperand *MB = *B.memoperands_begin();
  const PseudoSourceValue *PA = MA->getPseudoValue();
  const PseudoSourceValue *PB = MB->getPseudoValue();
  if (!PA || PA != PB || !MA->getSize().hasValue() || !MB->getSize().hasValue())
    return false;
  int64_t StartA = MA->getOffset();
  int64_t EndA = StartA + static_cast<int64_t>(MA->getSize().getValue());
  int64_t StartB = MB->getOffset();
  int64_t EndB = StartB + static_cast<int64_t>(MB->getSize().getValue());
  return StartA < EndB && StartB < EndA;
}

bool isFullOrderBarrier(const MachineInstr &MI) {
  unsigned Opc = MI.getOpcode();
  uint64_t TS = MI.getDesc().TSFlags;
  if (MI.getDesc().isTrap() || isMemFenceOpc(Opc) || isSerializationOpc(Opc) ||
      IA64::isPlaceFirst(TS) || IA64::isPlaceLast(TS) ||
      (TS & IA64::TSFlagsPlaceStopBefore) != 0 ||
      (TS & IA64::TSFlagsPlaceStopAfter) != 0)
    return true;
  if (MI.hasUnmodeledSideEffects() && !MI.isBranch() && !MI.isCall() &&
      !MI.isReturn() && !IA64::isNopOrHint(TS) && !MI.mayLoadOrStore() &&
      !isPureRegSideEffectOpc(MI))
    return true;
  return false;
}

bool isFixedFrameSpRestore(const MachineInstr &MI) {
  return MI.getFlag(MachineInstr::FrameDestroy) &&
         MI.getOpcode() == IA64::ADDS && MI.getNumOperands() >= 3 &&
         MI.getOperand(0).isReg() && MI.getOperand(0).getReg() == IA64::R12 &&
         MI.getOperand(2).isReg() && MI.getOperand(2).getReg() == IA64::R12;
}

bool isRegionTerminatingOp(const MachineInstr &MI) {
  return MI.isBranch() || MI.isCall() || MI.isReturn() || MI.isTerminator();
}

IA64MCChecker::PredWriteKind getParallelPredKindForOp(uint64_t TS,
                                                        unsigned OpIdx) {
  using PWK = IA64MCChecker::PredWriteKind;
  switch (IA64::getParallelCmpKind(TS)) {
  case IA64::ParCmpAnd:
  case IA64::ParCmpAndCm:
    return PWK::And;
  case IA64::ParCmpOr:
  case IA64::ParCmpOrCm:
    return PWK::Or;
  case IA64::ParCmpOrAndCm:
    return (OpIdx == 0) ? PWK::Or : PWK::And;
  case IA64::ParCmpAndOrCm:
    return (OpIdx == 0) ? PWK::And : PWK::Or;
  case IA64::ParCmpNone:
    return PWK::None;
  }
  return PWK::None;
}

bool areSameParallelCombiner(uint64_t TSA, unsigned OpIdxA, uint64_t TSB,
                             unsigned OpIdxB) {
  using PWK = IA64MCChecker::PredWriteKind;
  PWK KA = getParallelPredKindForOp(TSA, OpIdxA);
  PWK KB = getParallelPredKindForOp(TSB, OpIdxB);
  return KA != PWK::None && KA == KB;
}


bool bundleHasUncondNonDeadDef(const MachineInstr &BundleHeader, MCRegister Reg,
                               const TargetRegisterInfo &TRI) {
  MachineBasicBlock::const_instr_iterator It = BundleHeader.getIterator();
  for (++It; It != BundleHeader.getParent()->instr_end() && It->isInsideBundle();
       ++It) {
    if (isPredicatedNonUncond(*It))
      continue;
    for (const MachineOperand &MO : It->operands()) {
      if (MO.isReg() && MO.isDef() && !MO.isDead() &&
          MO.getReg().isPhysical() &&
          TRI.regsOverlap(MO.getReg().asMCReg(), Reg))
        return true;
    }
  }
  return false;
}

//===----------------------------------------------------------------------===//
// Unified Cycle-by-Cycle IA64VLIWBundlerScheduler Engine
//===----------------------------------------------------------------------===//

/// Return true if two branch/call/return instructions can legally pack into the
/// same multi-way .mbb / .bbb cycle in B0 -> B1 -> B2 order while preserving
/// exact sequential semantics.
bool areBranchesPackableTogether(
    const DAGNode &PrevBr, const DAGNode &NewBr,
    const MachinePredicateGraph &MPG, const IA64MCChecker &Checker,
    const SmallPtrSetImpl<const MachineInstr *> *Pattern2Calls) {
  if (!PrevBr.IsRealBranch || !NewBr.IsRealBranch)
    return false;
  if (PrevBr.Unit != IA64::UnitB || NewBr.Unit != IA64::UnitB)
    return false;
  if (PrevBr.MustCloseCycle || PrevBr.IsUncondBranch || PrevBr.MustBeSlot2)
    return false;
  if (NewBr.MustBeFirst || NewBr.StopBefore)
    return false;

  // Two terminators (br.cond / br.ret / tail-call): taking the earlier branch
  // always exits the MBB, so B0 -> B1 -> B2 slot priority is 100% identical to
  // sequential execution regardless of predicate disjointness.
  if (PrevBr.MI->isTerminator() && NewBr.MI->isTerminator())
    return true;

  // Conditional terminator `(p) br.cond` / `(p) br.ret` (B0/B1) followed by
  // fallthrough `br.call` (B1/B2): if `p` is true the earlier terminator exits
  // the MBB and cancels `br.call`; if `p` is false hardware falls through to
  // `br.call` in the same cycle (Intel SDM Vol. 3 §4.5.1.1).
  if (PrevBr.MI->isTerminator() && !PrevBr.IsUncondBranch &&
      NewBr.MI->isCall() && !NewBr.MI->isTerminator())
    return true;

  // Pattern 2 co-issued predicated call `(p) br.call` (B0/B1) followed by
  // `br.cond OtherBB` (B1/B2): ONLY legal for calls explicitly transformed from
  // `(p) br.cond FallBB; br.cond OtherBB` + `FallBB: br.call`, where taking the
  // call is intended to skip `br.cond OtherBB` and return directly to FallBB.
  if (Pattern2Calls && Pattern2Calls->contains(PrevBr.MI) &&
      PrevBr.MI->isCall() && !PrevBr.MI->isTerminator() &&
      PrevBr.QP != IA64::P0 && NewBr.MI->isTerminator() &&
      NewBr.MI->isBranch())
    return true;

  // Two non-terminator calls (e.g. predicated call diamond `(p1) br.call;
  // (p2) br.call`): safe in one .mbb/.bbb bundle ONLY when mutually exclusive
  // (since taking B0 skips B1 upon return to the next bundle).
  if (PrevBr.MI->isCall() && !PrevBr.MI->isTerminator() &&
      NewBr.MI->isCall() && !NewBr.MI->isTerminator()) {
    if (MPG.areInstsDisjoint(*PrevBr.MI, *NewBr.MI))
      return true;
    if (PrevBr.QPIdx != 0 && NewBr.QPIdx != 0 &&
        Checker.arePredsMutex(PrevBr.QPIdx, NewBr.QPIdx))
      return true;
  }

  return false;
}

/// Build a lightweight DAGNode summary for an already-lowered MachineInstr
/// (used by cross-block predecessor NOP-slot filling to validate dispersal and
/// IA64MCChecker legality cleanly).
DAGNode makeLightweightNode(MachineInstr &MI) {
  DAGNode N;
  N.MI = &MI;
  IA64MCInstLower::lowerToTempMCInst(MI, N.TempMC);
  const uint64_t TS = MI.getDesc().TSFlags;
  const unsigned Opc = MI.getOpcode();
  N.TSFlags = TS;
  N.Unit = IA64::getUnitKind(TS);
  N.SlotCls = IA64::getSlotClass(TS);
  N.ALAT = IA64::getALATKind(TS);
  N.QP = extractInstQP(MI);
  N.QPIdx = getPRIndexOrZero(N.QP);
  N.MustBeFirst = IA64::isPlaceFirst(TS);
  N.MustBeLast = IA64::isPlaceLast(TS);
  N.MustBeSlot2 = IA64::isPlaceSlot2(TS);
  N.StopBefore = N.MustBeFirst || (TS & IA64::TSFlagsPlaceStopBefore) != 0;
  N.IsChkS = isChkSPseudoOpc(Opc);
  N.IsMemFence = isMemFenceOpc(Opc);
  N.MustCloseCycle = N.MustBeLast || (TS & IA64::TSFlagsPlaceStopAfter) != 0 ||
                     N.IsMemFence;
  N.IsRealBranch = (MI.isBranch() || MI.isCall() || MI.isReturn());
  N.IsUncondBranch =
      (N.IsRealBranch && !IA64::isModSchedBranch(TS) &&
       !IA64::isCountedBranch(TS) && N.QP == IA64::P0);
  N.StopAfter = N.MustCloseCycle || N.IsRealBranch;
  N.IsIntLoad =
      (N.Unit == IA64::UnitM && MI.mayLoad() && !MI.mayStore() && !N.IsChkS &&
       ((!IA64::isFP(TS) && !isFPLoadInstr(MI)) || IA64::isLdfp(TS)));
  N.IsStore = (N.Unit == IA64::UnitM && MI.mayStore());
  N.IsA9MMALU = (N.Unit == IA64::UnitA && IA64::isA9MMALU(TS));
  N.IsFrameSetup = MI.getFlag(MachineInstr::FrameSetup);
  N.IsFrameDestroy = MI.getFlag(MachineInstr::FrameDestroy);
  return N;
}

/// Return true if MI is a pure, unpredicated, non-trapping, non-memory GR-def
/// ALU instruction that can be safely speculatively hoisted across a
/// conditional branch when its destination GR is proven dead on the taken path.
bool isPureSpeculativeHoistOp(const MachineInstr &MI,
                              const MachineRegisterInfo &MRI,
                              MCRegister &OutDefReg) {
  const uint64_t TS = MI.getDesc().TSFlags;
  if (MI.mayLoadOrStore() || MI.hasUnmodeledSideEffects() || MI.isBranch() ||
      MI.isCall() || MI.isReturn() || MI.isTerminator() ||
      MI.getDesc().isTrap() || MI.getDesc().isCompare() || MI.isInlineAsm() ||
      MI.isPseudo() || MI.getFlag(MachineInstr::FrameSetup) ||
      MI.getFlag(MachineInstr::FrameDestroy) || IA64::isFP(TS) ||
      IA64::isPlaceFirst(TS) || IA64::isPlaceLast(TS) ||
      IA64::isPlaceSlot2(TS) || IA64::isNopOrHint(TS) ||
      IA64::getALATKind(TS) != IA64::ALAT_None)
    return false;

  // Must be unpredicated (qp == p0).
  if (extractInstQP(MI) != IA64::P0)
    return false;

  IA64::UnitKind U = IA64::getUnitKind(TS);
  if (U != IA64::UnitA && U != IA64::UnitI)
    return false;

  // Exclude I-unit system / AR / BR / PR / check instructions, while allowing
  // pure non-trapping integer I-unit ALU ops (sxt/zxt/extr/dep/shl/shr/shrp).
  if (U == IA64::UnitI && !IA64InstrInfo::isPureIUnitALU(MI.getOpcode()))
    return false;

  // Require exactly one physical non-reserved, non-constant, non-dead GR def
  // and no RegMask or special-register defs.
  MCRegister FoundDef;
  for (const MachineOperand &MO : MI.operands()) {
    if (MO.isRegMask())
      return false;
    if (!MO.isReg())
      continue;
    if (!MO.getReg().isPhysical())
      return false;
    MCRegister Reg = MO.getReg().asMCReg();
    if (MO.isDef()) {
      if (MO.isDead() || isConstantHardwiredReg(Reg) || MRI.isReserved(Reg) ||
          !IA64::GRRegClass.contains(Reg) || Reg == IA64::R1 ||
          Reg == IA64::R12 || Reg == IA64::R13)
        return false;
      if (FoundDef.isValid())
        return false;
      FoundDef = Reg;
    } else if (MO.isUndef() && MO.isImplicit()) {
      continue;
    } else if (Reg == IA64::AR36 || Reg == IA64::AR40 || Reg == IA64::AR64 ||
               Reg == IA64::AR65 || Reg == IA64::AR66) {
      return false;
    }
  }

  if (!FoundDef.isValid())
    return false;
  OutDefReg = FoundDef;
  return true;
}

/// Return true if MI is a post-call GP restore (`adds r1 = 0, rSave`, qp=p0).
bool isPostCallGPRestore(const MachineInstr &MI) {
  return MI.getOpcode() == IA64::ADDS &&
         !MI.getFlag(MachineInstr::FrameSetup) &&
         !MI.getFlag(MachineInstr::FrameDestroy) &&
         MI.getNumOperands() >= 3 && MI.getOperand(0).isReg() &&
         MI.getOperand(0).isDef() && MI.getOperand(0).getReg() == IA64::R1 &&
         MI.getOperand(1).isImm() && MI.getOperand(1).getImm() == 0 &&
         MI.getOperand(2).isReg() && extractInstQP(MI) == IA64::P0;
}

/// Return true if MI is eligible for non-speculative hoisting into a single
/// fallthrough predecessor's trailing open NOP slot.
bool isSafeFallthroughHoistOp(const MachineInstr &MI) {
  const uint64_t TS = MI.getDesc().TSFlags;
  const unsigned Opc = MI.getOpcode();
  if (MI.hasUnmodeledSideEffects() || MI.isBranch() || MI.isCall() ||
      MI.isReturn() || MI.isTerminator() || MI.getDesc().isTrap() ||
      MI.isInlineAsm() || MI.isPseudo() ||
      MI.getFlag(MachineInstr::FrameSetup) ||
      MI.getFlag(MachineInstr::FrameDestroy) || IA64::isPlaceFirst(TS) ||
      IA64::isPlaceLast(TS) || IA64::isPlaceSlot2(TS) ||
      (TS & IA64::TSFlagsPlaceStopBefore) != 0 ||
      (TS & IA64::TSFlagsPlaceStopAfter) != 0 || IA64::isNopOrHint(TS) ||
      isMemFenceOpc(Opc) || isSerializationOpc(Opc) ||
      IA64::getUnitKind(TS) == IA64::UnitX ||
      IA64::getUnitKind(TS) == IA64::UnitB ||
      IA64::getUnitKind(TS) == IA64::UnitNone ||
      IA64::getUnitKind(TS) == IA64::UnitL ||
      IA64::isCheckLoad(TS) ||
      IA64::getCheckKind(TS) != IA64::Check_None ||
      isNonStoreALAT(IA64::getALATKind(TS)))
    return false;
  if (MI.mayLoadOrStore()) {
    for (const MachineMemOperand *MMO : MI.memoperands())
      if (!MMO->isUnordered() || MMO->isVolatile())
        return false;
  }
  for (const MachineOperand &MO : MI.operands()) {
    if (MO.isRegMask())
      return false;
    if (MO.isReg() && MO.isDef() && MO.isDead())
      return false;
  }
  return true;
}

/// Return true if two instructions have any register (RAW/WAR/WAW), memory,
/// or implicit architectural state conflict that prevents hoisting Later above
/// Earlier inside the same block.
bool opsConflictForHoist(const MachineInstr &Earlier, const MachineInstr &Later,
                         const TargetRegisterInfo &TRI,
                         BatchAAResults *BatchAA) {
  const uint64_t TSE = Earlier.getDesc().TSFlags;
  const uint64_t TSL = Later.getDesc().TSFlags;
  const unsigned OpcE = Earlier.getOpcode();
  const unsigned OpcL = Later.getOpcode();

  // Conservatively block hoisting past unmodeled side effects, ALAT check/inval
  // ops, or CFM/RSE state modifiers.
  if (Earlier.hasUnmodeledSideEffects() || Later.hasUnmodeledSideEffects() ||
      isNonStoreALAT(IA64::getALATKind(TSE)) ||
      isNonStoreALAT(IA64::getALATKind(TSL)) || OpcE == IA64::ALLOC ||
      OpcL == IA64::ALLOC || OpcE == IA64::FLUSHRS || OpcL == IA64::FLUSHRS ||
      OpcE == IA64::LOADRS || OpcL == IA64::LOADRS || OpcE == IA64::COVER ||
      OpcL == IA64::COVER)
    return true;

  // Whole-PR readers/writers (mov r = pr / mov pr = r) conflict with any PR
  // reader/writer.
  auto touchesWholePR = [](unsigned Opc) {
    return Opc == IA64::MOV_FROM_PR || Opc == IA64::MOV_TO_PR ||
           Opc == IA64::MOV_TO_PR_ROT;
  };
  auto touchesAnyPR = [&](const MachineInstr &MI) {
    if (touchesWholePR(MI.getOpcode()))
      return true;
    for (const MachineOperand &MO : MI.operands())
      if (MO.isReg() && MO.getReg().isPhysical() &&
          IA64::PRRegClass.contains(MO.getReg()) && MO.getReg() != IA64::P0)
        return true;
    return false;
  };
  if ((touchesWholePR(OpcE) && touchesAnyPR(Later)) ||
      (touchesWholePR(OpcL) && touchesAnyPR(Earlier)))
    return true;

  // UNAT state (st8.spill / ld8.fill / ar.unat).
  auto touchesUNAT = [](const MachineInstr &MI) {
    unsigned Opc = MI.getOpcode();
    if (isSt8SpillOpc(Opc) || isLd8FillOpc(Opc))
      return true;
    for (const MachineOperand &MO : MI.operands())
      if (MO.isReg() && MO.getReg() == IA64::AR36)
        return true;
    return false;
  };
  if (touchesUNAT(Earlier) && touchesUNAT(Later))
    return true;

  // FPSR control/status flags (ar.fpsr vs FP arithmetic sticky-flag writers).
  auto touchesFPSRCtrl = [](const MachineInstr &MI) {
    unsigned Opc = MI.getOpcode();
    if (Opc == IA64::FSETC_S0 || Opc == IA64::FSETC_S1 ||
        Opc == IA64::FSETC_S2 || Opc == IA64::FSETC_S3 ||
        Opc == IA64::FCLRF_S0 || Opc == IA64::FCLRF_S1 ||
        Opc == IA64::FCLRF_S2 || Opc == IA64::FCLRF_S3 ||
        Opc == IA64::FCHKF_S0 || Opc == IA64::FCHKF_S1 ||
        Opc == IA64::FCHKF_S2 || Opc == IA64::FCHKF_S3)
      return true;
    for (const MachineOperand &MO : MI.operands())
      if (MO.isReg() && MO.getReg() == IA64::AR40)
        return true;
    return false;
  };
  const bool FPFlagE = IA64::isFPArithFlagWriter(TSE);
  const bool FPFlagL = IA64::isFPArithFlagWriter(TSL);
  const bool FPSRCtrlE = touchesFPSRCtrl(Earlier);
  const bool FPSRCtrlL = touchesFPSRCtrl(Later);
  if ((FPSRCtrlE && (FPSRCtrlL || FPFlagL)) ||
      (FPSRCtrlL && (FPSRCtrlE || FPFlagE)))
    return true;

  if (Earlier.mayLoadOrStore() && Later.mayLoadOrStore()) {
    if (Earlier.mayStore() || Later.mayStore()) {
      if (Earlier.mayAlias(BatchAA, Later, /*UseTBAA=*/true))
        return true;
    }
  }
  const bool BothFPFlagWriters = FPFlagE && FPFlagL;
  for (const MachineOperand &ME : Earlier.operands()) {
    if (ME.isRegMask())
      return true;
    if (!ME.isReg() || !ME.getReg().isPhysical())
      continue;
    MCRegister RE = ME.getReg().asMCReg();
    if (isConstantHardwiredReg(RE))
      continue;
    for (const MachineOperand &ML : Later.operands()) {
      if (ML.isRegMask())
        return true;
      if (!ML.isReg() || !ML.getReg().isPhysical())
        continue;
      MCRegister RL = ML.getReg().asMCReg();
      if (isConstantHardwiredReg(RL))
        continue;
      if (BothFPFlagWriters && RE == IA64::AR40 && RL == IA64::AR40)
        continue;
      if ((ME.isDef() || ML.isDef()) && TRI.regsOverlap(RE, RL))
        return true;
    }
  }
  return false;
}


//===----------------------------------------------------------------------===//
// Post-Bundling Prefetch & Branch-Hint Classification Helpers
//===----------------------------------------------------------------------===//

bool isLFetchOpc(unsigned Opc) {
  switch (Opc) {
  case IA64::LFETCH:
  case IA64::LFETCH_NT1:
  case IA64::LFETCH_NT2:
  case IA64::LFETCH_NTA:
  case IA64::LFETCH_D4:
  case IA64::LFETCH_D5:
  case IA64::LFETCH_D6:
  case IA64::LFETCH_D7:
  case IA64::LFETCH_REG:
  case IA64::LFETCH_NT1_REG:
  case IA64::LFETCH_NT2_REG:
  case IA64::LFETCH_NTA_REG:
  case IA64::LFETCH_D4_REG:
  case IA64::LFETCH_D5_REG:
  case IA64::LFETCH_D6_REG:
  case IA64::LFETCH_D7_REG:
  case IA64::LFETCH_IMM:
  case IA64::LFETCH_NT1_IMM:
  case IA64::LFETCH_NT2_IMM:
  case IA64::LFETCH_NTA_IMM:
  case IA64::LFETCH_D4_IMM:
  case IA64::LFETCH_D5_IMM:
  case IA64::LFETCH_D6_IMM:
  case IA64::LFETCH_D7_IMM:
  case IA64::LFETCH_EXCL:
  case IA64::LFETCH_EXCL_NT1:
  case IA64::LFETCH_EXCL_NT2:
  case IA64::LFETCH_EXCL_NTA:
  case IA64::LFETCH_EXCL_D4:
  case IA64::LFETCH_EXCL_D5:
  case IA64::LFETCH_EXCL_D6:
  case IA64::LFETCH_EXCL_D7:
  case IA64::LFETCH_EXCL_REG:
  case IA64::LFETCH_EXCL_NT1_REG:
  case IA64::LFETCH_EXCL_NT2_REG:
  case IA64::LFETCH_EXCL_NTA_REG:
  case IA64::LFETCH_EXCL_D4_REG:
  case IA64::LFETCH_EXCL_D5_REG:
  case IA64::LFETCH_EXCL_D6_REG:
  case IA64::LFETCH_EXCL_D7_REG:
  case IA64::LFETCH_EXCL_IMM:
  case IA64::LFETCH_EXCL_NT1_IMM:
  case IA64::LFETCH_EXCL_NT2_IMM:
  case IA64::LFETCH_EXCL_NTA_IMM:
  case IA64::LFETCH_EXCL_D4_IMM:
  case IA64::LFETCH_EXCL_D5_IMM:
  case IA64::LFETCH_EXCL_D6_IMM:
  case IA64::LFETCH_EXCL_D7_IMM:
  case IA64::LFETCH_FAULT:
  case IA64::LFETCH_FAULT_NT1:
  case IA64::LFETCH_FAULT_NT2:
  case IA64::LFETCH_FAULT_NTA:
  case IA64::LFETCH_FAULT_D4:
  case IA64::LFETCH_FAULT_D5:
  case IA64::LFETCH_FAULT_D6:
  case IA64::LFETCH_FAULT_D7:
  case IA64::LFETCH_FAULT_REG:
  case IA64::LFETCH_FAULT_NT1_REG:
  case IA64::LFETCH_FAULT_NT2_REG:
  case IA64::LFETCH_FAULT_NTA_REG:
  case IA64::LFETCH_FAULT_D4_REG:
  case IA64::LFETCH_FAULT_D5_REG:
  case IA64::LFETCH_FAULT_D6_REG:
  case IA64::LFETCH_FAULT_D7_REG:
  case IA64::LFETCH_FAULT_IMM:
  case IA64::LFETCH_FAULT_NT1_IMM:
  case IA64::LFETCH_FAULT_NT2_IMM:
  case IA64::LFETCH_FAULT_NTA_IMM:
  case IA64::LFETCH_FAULT_D4_IMM:
  case IA64::LFETCH_FAULT_D5_IMM:
  case IA64::LFETCH_FAULT_D6_IMM:
  case IA64::LFETCH_FAULT_D7_IMM:
  case IA64::LFETCH_FAULT_EXCL:
  case IA64::LFETCH_FAULT_EXCL_NT1:
  case IA64::LFETCH_FAULT_EXCL_NT2:
  case IA64::LFETCH_FAULT_EXCL_NTA:
  case IA64::LFETCH_FAULT_EXCL_D4:
  case IA64::LFETCH_FAULT_EXCL_D5:
  case IA64::LFETCH_FAULT_EXCL_D6:
  case IA64::LFETCH_FAULT_EXCL_D7:
  case IA64::LFETCH_FAULT_EXCL_REG:
  case IA64::LFETCH_FAULT_EXCL_NT1_REG:
  case IA64::LFETCH_FAULT_EXCL_NT2_REG:
  case IA64::LFETCH_FAULT_EXCL_NTA_REG:
  case IA64::LFETCH_FAULT_EXCL_D4_REG:
  case IA64::LFETCH_FAULT_EXCL_D5_REG:
  case IA64::LFETCH_FAULT_EXCL_D6_REG:
  case IA64::LFETCH_FAULT_EXCL_D7_REG:
  case IA64::LFETCH_FAULT_EXCL_IMM:
  case IA64::LFETCH_FAULT_EXCL_NT1_IMM:
  case IA64::LFETCH_FAULT_EXCL_NT2_IMM:
  case IA64::LFETCH_FAULT_EXCL_NTA_IMM:
  case IA64::LFETCH_FAULT_EXCL_D4_IMM:
  case IA64::LFETCH_FAULT_EXCL_D5_IMM:
  case IA64::LFETCH_FAULT_EXCL_D6_IMM:
  case IA64::LFETCH_FAULT_EXCL_D7_IMM:
  case IA64::LFETCH_COUNT:
  case IA64::LFETCH_COUNT_NT1:
  case IA64::LFETCH_COUNT_NT2:
  case IA64::LFETCH_COUNT_NTA:
  case IA64::LFETCH_COUNT_D4:
  case IA64::LFETCH_COUNT_D5:
  case IA64::LFETCH_COUNT_D6:
  case IA64::LFETCH_COUNT_D7:
    return true;
  default:
    return false;
  }
}

bool isChkSOrChkA(const MachineInstr &MI) {
  if (isChkSPseudoOpc(MI.getOpcode()))
    return true;
  return IA64::getCheckKind(MI.getDesc().TSFlags) != IA64::Check_None;
}

bool isValidStreamPtrReg(MCRegister Reg) {
  if (Reg < IA64::R0 || Reg > IA64::R127)
    return false;
  return Reg != IA64::R0 && Reg != IA64::R1 && Reg != IA64::R12 &&
         Reg != IA64::R13;
}

bool isStackOrStaticMemOp(const MachineInstr &MI) {
  for (const MachineMemOperand *MMO : MI.memoperands()) {
    if (const PseudoSourceValue *PSV = MMO->getPseudoValue()) {
      if (PSV->isStack() || PSV->kind() == PseudoSourceValue::FixedStack ||
          PSV->isGOT() || PSV->isConstantPool() || PSV->isJumpTable())
        return true;
    }
  }
  return false;
}

bool isSpillOrFillOpc(unsigned Opc) {
  if (isSt8SpillOpc(Opc) || isLd8FillOpc(Opc))
    return true;
  switch (Opc) {
  case IA64::STF_SPILL:
  case IA64::STF_SPILL_NTA:
  case IA64::STF_SPILL_IMM:
  case IA64::STF_SPILL_NTA_IMM:
  case IA64::LDF_FILL:
  case IA64::LDF_FILL_NT1:
  case IA64::LDF_FILL_NTA:
  case IA64::LDF_FILL_REG:
  case IA64::LDF_FILL_NT1_REG:
  case IA64::LDF_FILL_NTA_REG:
  case IA64::LDF_FILL_IMM:
  case IA64::LDF_FILL_NT1_IMM:
  case IA64::LDF_FILL_NTA_IMM:
    return true;
  default:
    return false;
  }
}

int64_t getLdfpPostIncStride(unsigned Opc) {
  switch (Opc) {
  case IA64::LDFPS_INC:
  case IA64::LDFPS_NT1_INC:
  case IA64::LDFPS_NTA_INC:
  case IA64::LDFPS_S_INC:
  case IA64::LDFPS_S_NT1_INC:
  case IA64::LDFPS_S_NTA_INC:
  case IA64::LDFPS_A_INC:
  case IA64::LDFPS_A_NT1_INC:
  case IA64::LDFPS_A_NTA_INC:
  case IA64::LDFPS_SA_INC:
  case IA64::LDFPS_SA_NT1_INC:
  case IA64::LDFPS_SA_NTA_INC:
  case IA64::LDFPS_C_CLR_INC:
  case IA64::LDFPS_C_CLR_NT1_INC:
  case IA64::LDFPS_C_CLR_NTA_INC:
  case IA64::LDFPS_C_NC_INC:
  case IA64::LDFPS_C_NC_NT1_INC:
  case IA64::LDFPS_C_NC_NTA_INC:
    return 8;
  default:
    return 16;
  }
}

MCRegister getMemBasePtrReg(const MachineInstr &MI) {
  if (!MI.mayLoadOrStore() || (MI.mayLoad() && MI.mayStore()))
    return MCRegister();
  const uint64_t TS = MI.getDesc().TSFlags;
  if (IA64::getUnitKind(TS) != IA64::UnitM ||
      isSpillOrFillOpc(MI.getOpcode()) || isStackOrStaticMemOp(MI))
    return MCRegister();
  IA64::PostIncKind PIK = IA64::getPostIncKind(TS);
  unsigned BaseIdx = 0;
  if (MI.mayLoad()) {
    if (IA64::isLdfp(TS))
      BaseIdx = (PIK == IA64::PostInc_Imm) ? 3U : 2U;
    else
      BaseIdx = (PIK != IA64::PostInc_None) ? 2U : 1U;
  } else {
    BaseIdx = (PIK != IA64::PostInc_None) ? 1U : 0U;
  }
  if (BaseIdx < MI.getNumOperands() && MI.getOperand(BaseIdx).isReg() &&
      MI.getOperand(BaseIdx).getReg().isPhysical()) {
    MCRegister Reg = MI.getOperand(BaseIdx).getReg().asMCReg();
    if (isValidStreamPtrReg(Reg))
      return Reg;
  }
  return MCRegister();
}


bool isBranchClrOpc(unsigned Opc) {
  switch (Opc) {
  case IA64::BR_COND_SPTK_FEW_CLR:
  case IA64::BR_COND_SPTK_MANY_CLR:
  case IA64::BR_COND_SPNT_FEW_CLR:
  case IA64::BR_COND_SPNT_MANY_CLR:
  case IA64::BR_COND_DPTK_FEW_CLR:
  case IA64::BR_COND_DPTK_MANY_CLR:
  case IA64::BR_COND_DPNT_FEW_CLR:
  case IA64::BR_COND_DPNT_MANY_CLR:
  case IA64::BR_RET_SPTK_FEW_CLR:
  case IA64::BR_RET_SPTK_MANY_CLR:
  case IA64::BR_RET_SPNT_FEW_CLR:
  case IA64::BR_RET_SPNT_MANY_CLR:
  case IA64::BR_RET_DPTK_FEW_CLR:
  case IA64::BR_RET_DPTK_MANY_CLR:
  case IA64::BR_RET_DPNT_FEW_CLR:
  case IA64::BR_RET_DPNT_MANY_CLR:
  case IA64::BR_CLOOP_SPTK_FEW_CLR:
  case IA64::BR_CLOOP_SPTK_MANY_CLR:
  case IA64::BR_CLOOP_SPNT_FEW_CLR:
  case IA64::BR_CLOOP_SPNT_MANY_CLR:
  case IA64::BR_CLOOP_DPTK_FEW_CLR:
  case IA64::BR_CLOOP_DPTK_MANY_CLR:
  case IA64::BR_CLOOP_DPNT_FEW_CLR:
  case IA64::BR_CLOOP_DPNT_MANY_CLR:
  case IA64::BR_CTOP_SPTK_FEW_CLR:
  case IA64::BR_CTOP_SPTK_MANY_CLR:
  case IA64::BR_CTOP_SPNT_FEW_CLR:
  case IA64::BR_CTOP_SPNT_MANY_CLR:
  case IA64::BR_CTOP_DPTK_FEW_CLR:
  case IA64::BR_CTOP_DPTK_MANY_CLR:
  case IA64::BR_CTOP_DPNT_FEW_CLR:
  case IA64::BR_CTOP_DPNT_MANY_CLR:
  case IA64::BR_WTOP_SPTK_FEW_CLR:
  case IA64::BR_WTOP_SPTK_MANY_CLR:
  case IA64::BR_WTOP_SPNT_FEW_CLR:
  case IA64::BR_WTOP_SPNT_MANY_CLR:
  case IA64::BR_WTOP_DPTK_FEW_CLR:
  case IA64::BR_WTOP_DPTK_MANY_CLR:
  case IA64::BR_WTOP_DPNT_FEW_CLR:
  case IA64::BR_WTOP_DPNT_MANY_CLR:
    return true;
  default:
    return false;
  }
}

unsigned getBrCondOpc(BrWhetherHint WH, BrPrefetchHint PH) {
  switch (WH) {
  case BrWhetherHint::SPTK:
    return PH == BrPrefetchHint::Few ? IA64::BR_COND_SPTK_FEW
                                     : IA64::BR_COND_SPTK_MANY;
  case BrWhetherHint::DPTK:
    return PH == BrPrefetchHint::Few ? IA64::BR_COND_DPTK_FEW
                                     : IA64::BR_COND_DPTK_MANY;
  case BrWhetherHint::DPNT:
    return PH == BrPrefetchHint::Few ? IA64::BR_COND_DPNT_FEW
                                     : IA64::BR_COND_DPNT_MANY;
  }
  return IA64::BR_COND_SPTK_FEW;
}

unsigned getBrlCondOpc(BrWhetherHint WH, BrPrefetchHint PH) {
  switch (WH) {
  case BrWhetherHint::SPTK:
    return PH == BrPrefetchHint::Few ? IA64::BRL_COND_SPTK_FEW
                                     : IA64::BRL_COND_SPTK_MANY;
  case BrWhetherHint::DPTK:
    return PH == BrPrefetchHint::Few ? IA64::BRL_COND_DPTK_FEW
                                     : IA64::BRL_COND_DPTK_MANY;
  case BrWhetherHint::DPNT:
    return PH == BrPrefetchHint::Few ? IA64::BRL_COND_DPNT_FEW
                                     : IA64::BRL_COND_DPNT_MANY;
  }
  return IA64::BRL_COND_SPTK_FEW;
}

bool isBrlCondNonClrOpc(unsigned Opc) {
  switch (Opc) {
  case IA64::BRL_COND_SPTK_FEW:
  case IA64::BRL_COND_SPTK_MANY:
  case IA64::BRL_COND_SPNT_FEW:
  case IA64::BRL_COND_SPNT_MANY:
  case IA64::BRL_COND_DPTK_FEW:
  case IA64::BRL_COND_DPTK_MANY:
  case IA64::BRL_COND_DPNT_FEW:
  case IA64::BRL_COND_DPNT_MANY:
    return true;
  default:
    return false;
  }
}

bool isBrCtopNonClrOpc(unsigned Opc) {
  switch (Opc) {
  case IA64::BR_CTOP_SPTK_FEW:
  case IA64::BR_CTOP_SPTK_MANY:
  case IA64::BR_CTOP_SPNT_FEW:
  case IA64::BR_CTOP_SPNT_MANY:
  case IA64::BR_CTOP_DPTK_FEW:
  case IA64::BR_CTOP_DPTK_MANY:
  case IA64::BR_CTOP_DPNT_FEW:
  case IA64::BR_CTOP_DPNT_MANY:
    return true;
  default:
    return false;
  }
}

bool isBrWtopNonClrOpc(unsigned Opc) {
  switch (Opc) {
  case IA64::BR_WTOP_SPTK_FEW:
  case IA64::BR_WTOP_SPTK_MANY:
  case IA64::BR_WTOP_SPNT_FEW:
  case IA64::BR_WTOP_SPNT_MANY:
  case IA64::BR_WTOP_DPTK_FEW:
  case IA64::BR_WTOP_DPTK_MANY:
  case IA64::BR_WTOP_DPNT_FEW:
  case IA64::BR_WTOP_DPNT_MANY:
    return true;
  default:
    return false;
  }
}

bool isGRBitSet(const std::array<uint64_t, 2> &Mask, MCRegister R) {
  if (R < IA64::R0 || R > IA64::R127)
    return false;
  unsigned Idx = static_cast<unsigned>(R - IA64::R0);
  return (Mask[Idx >> 6] & (1ULL << (Idx & 63U))) != 0ULL;
}


SmallSet<MCRegister, 32>
collectGlobalSaveRegs(const IA64MachineFunctionInfo *IA64MFI) {
  SmallSet<MCRegister, 32> GlobalSaveRegs;
  if (IA64MFI) {
    IA64ScopeRSEInfo Info = IA64MFI->getScopeRSEInfo(nullptr);
    auto addIfValid = [&](MCRegister R) {
      if (R.isValid())
        GlobalSaveRegs.insert(R);
    };
    addIfValid(Info.SavePfsReg);
    addIfValid(Info.SaveRpReg);
    addIfValid(Info.SaveGpReg);
    addIfValid(Info.SaveSpReg);
    addIfValid(Info.SaveUnatReg);
    addIfValid(Info.SavePriUnatReg);
    addIfValid(Info.SavePrReg);
    addIfValid(Info.SaveLcReg);
    addIfValid(Info.ScratchBRReg);
  }
  return GlobalSaveRegs;
}


static bool testGRNaT(const GRNaTMask &M, MCRegister Reg) {
  if (Reg < IA64::R0 || Reg > IA64::R127)
    return false;
  unsigned Idx = static_cast<unsigned>(Reg - IA64::R0);
  return (M[Idx >> 6] & (1ULL << (Idx & 63))) != 0ULL;
}

static void setGRNaT(GRNaTMask &M, MCRegister Reg) {
  if (Reg < IA64::R2 || Reg > IA64::R127 || Reg == IA64::R12 ||
      Reg == IA64::R13)
    return;
  unsigned Idx = static_cast<unsigned>(Reg - IA64::R0);
  M[Idx >> 6] |= (1ULL << (Idx & 63));
}

static void clearGRNaT(GRNaTMask &M, MCRegister Reg) {
  if (Reg < IA64::R0 || Reg > IA64::R127)
    return;
  unsigned Idx = static_cast<unsigned>(Reg - IA64::R0);
  M[Idx >> 6] &= ~(1ULL << (Idx & 63));
}

static GRNaTMask makeAllGRNaTMask() {
  GRNaTMask M = {~0ULL, ~0ULL};
  clearGRNaT(M, IA64::R0);
  clearGRNaT(M, IA64::R1);
  clearGRNaT(M, IA64::R12);
  clearGRNaT(M, IA64::R13);
  return M;
}

static bool isChainRegChkSOpc(unsigned Opc) {
  return Opc == IA64::PSEUDO_CHK_S_CHAIN_REG_GR ||
         Opc == IA64::PSEUDO_CHK_S_CHAIN_REG_M ||
         Opc == IA64::PSEUDO_CHK_S_CHAIN_REG_I;
}

/// Advance flow-sensitive may-be-NaT GR bitmask across a single instruction.
/// Called only when the function contains control-speculative loads, so any
/// non-constant FR read (e.g. `getf.*` after `setf.*` on a NaT GR) is treated
/// conservatively as potentially producing NaT.
static void stepGRNaTState(GRNaTMask &CurNaT, const MachineInstr &MI) {
  if (isTransparentMeta(MI))
    return;
  if (MI.isInlineAsm() || MI.isBundle()) {
    CurNaT = makeAllGRNaTMask();
    return;
  }

  const uint64_t TS = MI.getDesc().TSFlags;
  const unsigned Opc = MI.getOpcode();
  const bool IsUnpred = (extractInstQP(MI) == IA64::P0);

  // Modulo-scheduled rotating branches rotate r32..r(32+sor-1); conservatively
  // taint all stacked registers so NaT propagation across rotations is sound.
  if (IA64::isModSchedBranch(TS)) {
    for (unsigned R = IA64::R32; R <= IA64::R127; ++R)
      setGRNaT(CurNaT, R);
    return;
  }

  // An unpredicated control-speculation check ONLY tests Operand 0 ($dst/$val),
  // never its recovery $base (Op 2) or $other (Op 3). For chained register
  // checks, cold replay combines $val with $other, so only clear Op 0 when
  // $other is itself proven non-NaT.
  const IA64::CheckKind CK = IA64::getCheckKind(TS);
  if (isChkSPseudoOpc(Opc) || CK == IA64::Check_ChkSM ||
      CK == IA64::Check_ChkSI) {
    if (IsUnpred && MI.getNumOperands() >= 1 && MI.getOperand(0).isReg() &&
        MI.getOperand(0).getReg().isPhysical() &&
        IA64::GRRegClass.contains(MI.getOperand(0).getReg())) {
      bool OtherMayBeNaT = false;
      if (isChainRegChkSOpc(Opc) && MI.getNumOperands() >= 4 &&
          MI.getOperand(3).isReg() && MI.getOperand(3).getReg().isPhysical())
        OtherMayBeNaT = testGRNaT(CurNaT, MI.getOperand(3).getReg().asMCReg());
      if (!OtherMayBeNaT)
        clearGRNaT(CurNaT, MI.getOperand(0).getReg().asMCReg());
    }
    return;
  }

  // Calls: taint every GR clobbered by RegMask (a predicated or void call may
  // leave scratch registers with NaT), then clear only explicit/implicit
  // non-dead return-value defs in r8..r11 on unpredicated calls (so probe calls
  // like `__chkstk` that preserve r8..r11 never falsely clear a live NaT).
  if (MI.isCall()) {
    for (const MachineOperand &MO : MI.operands()) {
      if (!MO.isRegMask())
        continue;
      for (unsigned R = IA64::R2; R <= IA64::R127; ++R) {
        if (R == IA64::R12 || R == IA64::R13)
          continue;
        if (MO.clobbersPhysReg(R))
          setGRNaT(CurNaT, R);
      }
    }
    if (IsUnpred) {
      for (const MachineOperand &MO : MI.operands()) {
        if (!MO.isReg() || !MO.isDef() || MO.isDead() ||
            !MO.getReg().isPhysical())
          continue;
        MCRegister R = MO.getReg().asMCReg();
        if (R >= IA64::R8 && R <= IA64::R11)
          clearGRNaT(CurNaT, R);
      }
    }
    return;
  }

  const auto SK = IA64::getSpecKind(TS);
  bool ProducesNaT = (SK == IA64::Spec_Control ||
                      SK == IA64::Spec_ControlData || isLd8FillOpc(Opc) ||
                      MI.isPseudo());
  if (!ProducesNaT) {
    for (const MachineOperand &MO : MI.operands()) {
      if (!MO.isReg() || !MO.isUse() || (MO.isImplicit() && MO.isUndef()) ||
          !MO.getReg().isPhysical())
        continue;
      MCRegister R = MO.getReg().asMCReg();
      if (IA64::GRRegClass.contains(R) && testGRNaT(CurNaT, R)) {
        ProducesNaT = true;
        break;
      }
      // `setf.*` converts a NaT GR into a NaTVal FR even without FP `ld.s`,
      // and `getf.*` converts NaTVal back into a NaT GR.
      if (IA64::FRRegClass.contains(R) && !isConstantHardwiredReg(R)) {
        ProducesNaT = true;
        break;
      }
    }
  }

  for (const MachineOperand &MO : MI.operands()) {
    if (!MO.isReg() || !MO.isDef() || !MO.getReg().isPhysical())
      continue;
    MCRegister DReg = MO.getReg().asMCReg();
    if (!IA64::GRRegClass.contains(DReg))
      continue;
    if (ProducesNaT)
      setGRNaT(CurNaT, DReg);
    else if (IsUnpred)
      clearGRNaT(CurNaT, DReg);
  }
}

/// Compute flow-sensitive per-MBB entry may-be-NaT GR bitmasks across \p MF.
/// Only executed when \p MF actually contains control-speculative GR loads.
DenseMap<const MachineBasicBlock *, GRNaTMask>
computeGRNaTEntryMasks(const MachineFunction &MF) {
  DenseMap<const MachineBasicBlock *, GRNaTMask> EntryNaT;
  SmallVector<const MachineBasicBlock *, 32> Worklist;
  SmallPtrSet<const MachineBasicBlock *, 32> InWL;
  const GRNaTMask AllGR = makeAllGRNaTMask();

  for (const MachineBasicBlock &MBB : MF) {
    GRNaTMask Init = {0ULL, 0ULL};
    if (&MBB != &MF.front() && (MBB.pred_empty() || MBB.isEHPad()))
      Init = AllGR;
    EntryNaT[&MBB] = Init;
    Worklist.push_back(&MBB);
    InWL.insert(&MBB);
  }

  while (!Worklist.empty()) {
    const MachineBasicBlock *MBB = Worklist.pop_back_val();
    InWL.erase(MBB);
    GRNaTMask Cur = EntryNaT[MBB];
    for (const MachineInstr &MI : *MBB)
      stepGRNaTState(Cur, MI);
    for (const MachineBasicBlock *Succ : MBB->successors()) {
      GRNaTMask &S = EntryNaT[Succ];
      GRNaTMask Merged = {S[0] | Cur[0], S[1] | Cur[1]};
      if (Merged != S) {
        S = Merged;
        if (InWL.insert(Succ).second)
          Worklist.push_back(Succ);
      }
    }
  }
  return EntryNaT;
}

/// Return true if GR \p SrcR is proven to have NaT == 0 immediately before
/// \p CurIt inside \p MBB. Uses flow-sensitive \p EntryGRNaT when available,
/// falling back to local intra-block provenance.
bool isGRProvenNonNaTAt(
    const MachineBasicBlock &MBB, MachineBasicBlock::const_iterator CurIt,
    MCRegister SrcR, const TargetRegisterInfo &TRI,
    const DenseMap<const MachineBasicBlock *, GRNaTMask> *EntryGRNaT) {
  if (SrcR == IA64::R0 || SrcR == IA64::R1 || SrcR == IA64::R12 ||
      SrcR == IA64::R13)
    return true;
  if (EntryGRNaT) {
    auto EIt = EntryGRNaT->find(&MBB);
    if (EIt != EntryGRNaT->end()) {
      GRNaTMask Cur = EIt->second;
      for (auto It = MBB.begin(); It != CurIt; ++It)
        stepGRNaTState(Cur, *It);
      return !testGRNaT(Cur, SrcR);
    }
  }
  for (auto Back = CurIt; Back != MBB.begin();) {
    --Back;
    if (isTransparentMeta(*Back))
      continue;
    if (Back->isInlineAsm() || Back->isBundle())
      return false;
    const uint64_t TS = Back->getDesc().TSFlags;
    const unsigned BOpc = Back->getOpcode();
    const IA64::CheckKind BCK = IA64::getCheckKind(TS);
    if ((isChkSPseudoOpc(BOpc) || BCK == IA64::Check_ChkSM ||
         BCK == IA64::Check_ChkSI) &&
        !isChainRegChkSOpc(BOpc) && extractInstQP(*Back) == IA64::P0 &&
        Back->getNumOperands() >= 1 && Back->getOperand(0).isReg() &&
        Back->getOperand(0).getReg() == SrcR)
      return true;
    if (!Back->modifiesRegister(SrcR, &TRI))
      continue;
    if (extractInstQP(*Back) != IA64::P0)
      return false;
    if (Back->isCall()) {
      for (const MachineOperand &MO : Back->operands()) {
        if (MO.isReg() && MO.isDef() && !MO.isDead() &&
            MO.getReg() == SrcR && SrcR >= IA64::R8 && SrcR <= IA64::R11)
          return true;
      }
      return false;
    }
    if (Back->mayLoad()) {
      auto SK = IA64::getSpecKind(TS);
      return SK != IA64::Spec_Control && SK != IA64::Spec_ControlData &&
             !isLd8FillOpc(BOpc);
    }
    if (BOpc == IA64::MOVL || BOpc == IA64::DEP_Z_IMM || BOpc == IA64::ALLOC ||
        BOpc == IA64::MOV_FROM_BR || BOpc == IA64::MOV_FROM_AR_I ||
        BOpc == IA64::MOV_FROM_AR_M || BOpc == IA64::MOV_FROM_PR)
      return true;
    if ((BOpc == IA64::ADDS || BOpc == IA64::ADDL) &&
        Back->getNumOperands() >= 3 && Back->getOperand(2).isReg() &&
        Back->getOperand(2).getReg() == IA64::R0)
      return true;
    return false;
  }
  return false;
}

/// De-predicate pure non-trapping GR ALU/move instructions `(p) rd = op(...)`

/// Return true if physical register \p Reg is live upon entry to \p MBB
/// (either read before being unconditionally overwritten, or live-out).
static bool isRegLiveAtStartOfMBB(const MachineBasicBlock &MBB, MCRegister Reg,
                                  const TargetRegisterInfo &TRI,
                                  const LivePhysRegs &LiveOut) {
  const bool IsNonConstPR = (Reg >= IA64::P1 && Reg <= IA64::P63);
  bool SeenTerminator = false;
  for (const MachineInstr &MI : MBB) {
    if (MI.isDebugInstr() || MI.isKill() || MI.isCFIInstruction() ||
        MI.isEHLabel() || MI.isPosition() || MI.isTransient())
      continue;
    if (MI.isImplicitDef()) {
      if (!SeenTerminator && MI.definesRegister(Reg, &TRI))
        return false;
      continue;
    }
    if (MI.isMetaInstruction())
      continue;
    if (MI.readsRegister(Reg, &TRI))
      return true;
    // MOV_FROM_PR reads all predicate registers P1..P63 implicitly.
    if (IsNonConstPR && MI.getOpcode() == IA64::MOV_FROM_PR)
      return true;
    if (MI.isTerminator() || MI.isBranch() || MI.isReturn()) {
      SeenTerminator = true;
      continue;
    }
    if (SeenTerminator)
      continue;
    if (MI.isBundle() || MI.isInlineAsm() ||
        (MI.isPseudo() && !isChkSPseudoOpc(MI.getOpcode())))
      return true;
    const uint64_t TS = MI.getDesc().TSFlags;
    const bool HasNonZeroQP =
        IA64::isPredicated(TS) && extractInstQP(MI) != IA64::P0;
    const bool IsPred = isPredicatedNonUncond(MI) ||
                        IA64::getParallelCmpKind(TS) != IA64::ParCmpNone ||
                        IA64::getCheckKind(TS) != IA64::Check_None;
    if (IsPred)
      continue;
    const bool IsCondFRDef = HasNonZeroQP && IA64::isUncondPredWriter(TS) &&
                             IA64::FRRegClass.contains(Reg);
    if (!IsCondFRDef && MI.modifiesRegister(Reg, &TRI))
      return false;
  }
  return LiveOut.contains(Reg);
}

/// Incrementally update \p SuccBB's live-in set after hoisting \p HoistedMI
/// from \p SuccBB into its sole predecessor.
void updateSuccLiveInsAfterHoist(MachineBasicBlock &SuccBB,
                                        const MachineInstr &HoistedMI,
                                        const TargetRegisterInfo &TRI,
                                        const MachineRegisterInfo &MRI) {
  LivePhysRegs LiveOut(TRI);
  LiveOut.addLiveOuts(SuccBB);

  SmallVector<MCRegister, 4> LiveDefs;
  SmallVector<MCRegister, 6> Uses;
  for (const MachineOperand &MO : HoistedMI.operands()) {
    if (!MO.isReg() || !MO.getReg().isPhysical())
      continue;
    MCRegister Reg = MO.getReg().asMCReg();
    if (isConstantHardwiredReg(Reg) || MRI.isReserved(Reg))
      continue;
    if (MO.isDef()) {
      if (!MO.isDead())
        LiveDefs.push_back(Reg);
    } else if (MO.readsReg()) {
      Uses.push_back(Reg);
    }
  }

  // For a hoisted call, remove any live-in clobbered by its RegMask unless
  // re-defined by the call and still live in SuccBB.
  for (const MachineOperand &MO : HoistedMI.operands()) {
    if (!MO.isRegMask())
      continue;
    SmallVector<MCRegister, 16> ClobberedLiveIns;
    for (const auto &LI : SuccBB.liveins()) {
      if (MO.clobbersPhysReg(LI.PhysReg))
        ClobberedLiveIns.push_back(LI.PhysReg);
    }
    for (MCRegister R : ClobberedLiveIns)
      SuccBB.removeLiveIn(R);
  }

  // Any value defined by HoistedMI that is live at the start of SuccBB must
  // now be listed as live-in to SuccBB.
  for (MCRegister DReg : LiveDefs) {
    if (!SuccBB.isLiveIn(DReg) &&
        isRegLiveAtStartOfMBB(SuccBB, DReg, TRI, LiveOut))
      SuccBB.addLiveIn(DReg);
  }

  // Any value read by HoistedMI that is no longer live at the start of SuccBB
  // can be dropped from SuccBB's live-in list.
  for (MCRegister UReg : Uses) {
    if (SuccBB.isLiveIn(UReg) &&
        !isRegLiveAtStartOfMBB(SuccBB, UReg, TRI, LiveOut))
      SuccBB.removeLiveIn(UReg);
  }
}

/// Collect the contiguous trailing real terminators of \p MBB (ignoring
/// transparent meta/debug instructions). Returns false if the tail is blocked
/// by barriers, FrameSetup/FrameDestroy, or unsupported branch forms.
bool collectTrailingTerminators(
    MachineBasicBlock &MBB, SmallVectorImpl<MachineInstr *> &Terms,
    MachineBasicBlock::iterator &InsertBefore, bool &HasUncondBranch,
    bool &HasReturn) {
  Terms.clear();
  HasUncondBranch = false;
  HasReturn = false;
  InsertBefore = MBB.end();

  if (MBB.empty())
    return false;

  // Walk backward from the end over trailing terminators.
  auto It = MBB.end();
  while (It != MBB.begin()) {
    --It;
    MachineInstr &MI = *It;
    if (isTransparentMeta(MI))
      continue;
    if (isHardRegionBarrier(MI) || MI.getOpcode() == IA64::STOP ||
        MI.getOpcode() == IA64::STOP_TERM)
      return false;
    if (!MI.isTerminator())
      break;
    if (MI.getFlag(MachineInstr::FrameSetup) ||
        MI.getFlag(MachineInstr::FrameDestroy) || MI.isPseudo() ||
        MI.getDesc().isTrap())
      return false;
    const uint64_t TS = MI.getDesc().TSFlags;
    const IA64::UnitKind U = IA64::getUnitKind(TS);
    if (U != IA64::UnitB || IA64::isCountedBranch(TS) ||
        IA64::isModSchedBranch(TS) || IA64::isPlaceFirst(TS) ||
        IA64::isPlaceLast(TS) || IA64::isPlaceSlot2(TS) ||
        (TS & IA64::TSFlagsPlaceStopBefore) != 0 ||
        (TS & IA64::TSFlagsPlaceStopAfter) != 0 ||
        MI.getOpcode() == IA64::RFI ||
        (MI.isIndirectBranch() && !MI.isReturn()))
      return false;
    if (MI.isCall())
      return false; // Tail calls have RegMasks/ABI constraints; skip.
    // Reject sibling tail-call branches targeting a symbol rather than an MBB
    // (e.g. `(p) br.cond @callee` from PSEUDO_TAIL_CALL): they exit the
    // function without appearing in MBB's CFG successor list.
    if (MI.isBranch() && !MI.isReturn() &&
        (MI.getNumOperands() < 1 || !MI.getOperand(0).isMBB()))
      return false;
    if (MI.isReturn())
      HasReturn = true;
    if (extractInstQP(MI) == IA64::P0)
      HasUncondBranch = true;
    Terms.push_back(&MI);
    InsertBefore = It;
  }
  std::reverse(Terms.begin(), Terms.end());
  return true;
}


unsigned getPostRAHoistSlotCost(const MachineInstr &MI) {
  return (MI.getOpcode() == IA64::MOVL) ? 2U : 1U;
}

unsigned estimatePostRAHoistLatency(const MachineInstr &MI,
                                           const TargetSchedModel &SchedModel) {
  if (MI.isCompare() || MI.isBranch() || MI.isCall() || MI.isReturn())
    return 1U;
  unsigned Lat = SchedModel.computeInstrLatency(&MI);
  return std::clamp(Lat, 1U, 6U);
}

void recordPredTailOpTiming(PredTailSummary &S, const MachineInstr &MI,
                                   unsigned EstCyc, bool IsBranchTerm,
                                   const TargetRegisterInfo &TRI,
                                   const TargetSchedModel &SchedModel) {
  S.PredSlotCost += getPostRAHoistSlotCost(MI);
  if (IA64::getSlotClass(MI.getDesc().TSFlags) == IA64::SlotI0Only)
    ++S.UsedI0Only;
  if (EstCyc > S.PredCritCycle)
    S.PredCritCycle = EstCyc;
  if (IsBranchTerm)
    return;
  if (EstCyc >= S.SlotsInCycle.size())
    S.SlotsInCycle.resize(EstCyc + 1U, 0U);
  S.SlotsInCycle[EstCyc] += getPostRAHoistSlotCost(MI);
  unsigned Lat = estimatePostRAHoistLatency(MI, SchedModel);
  const bool IsIntCmp = MI.isCompare() && !IA64::isFP(MI.getDesc().TSFlags);
  unsigned Opc = MI.getOpcode();
  if (Opc == IA64::MOV_TO_PR || Opc == IA64::MOV_TO_PR_ROT ||
      Opc == IA64::CLRRRB || Opc == IA64::CLRRRB_PR) {
    unsigned StartP = (Opc == IA64::MOV_TO_PR) ? IA64::P1 : IA64::P16;
    for (unsigned P = StartP; P <= IA64::P63; ++P) {
      S.PredTailDefs.addReg(P);
      for (MCRegUnit U : TRI.regunits(P)) {
        S.RegAvailCycle[U] = std::max(S.RegAvailCycle.lookup(U), EstCyc + Lat);
        S.RegLastDefCycle[U] = std::max(S.RegLastDefCycle.lookup(U), EstCyc);
      }
    }
  }
  for (const MachineOperand &MO : MI.operands()) {
    if (!MO.isReg() || !MO.isDef() || !MO.getReg().isPhysical())
      continue;
    MCRegister R = MO.getReg().asMCReg();
    if (isConstantHardwiredReg(R))
      continue;
    S.PredTailDefs.addReg(R);
    for (MCRegUnit U : TRI.regunits(R)) {
      unsigned Avail =
          (IsIntCmp && IA64::PRRegClass.contains(R)) ? EstCyc : EstCyc + Lat;
      S.RegAvailCycle[U] = std::max(S.RegAvailCycle.lookup(U), Avail);
      S.RegLastDefCycle[U] = std::max(S.RegLastDefCycle.lookup(U), EstCyc);
    }
  }
}

void updatePredProvenBaseRegs(PredTailSummary &S,
                                     const MachineInstr &MI) {
  unsigned Opc = MI.getOpcode();
  if (extractInstQP(MI) == IA64::P0 &&
      (Opc == IA64::MOVL || Opc == IA64::DEP_Z_IMM)) {
    if (MI.getNumOperands() >= 1 && MI.getOperand(0).isReg() &&
        MI.getOperand(0).isDef() && MI.getOperand(0).getReg().isPhysical()) {
      MCRegister Dst = MI.getOperand(0).getReg().asMCReg();
      S.ProvenNonNaTGRs.insert(Dst);
      if (Dst != IA64::R1)
        S.ProvenConstGPBase.erase(Dst);
      if (Dst != IA64::R12)
        S.ProvenConstStackBase.erase(Dst);
    }
  } else if (extractInstQP(MI) == IA64::P0 &&
             (Opc == IA64::ADDS || Opc == IA64::ADDL)) {
    if (MI.getNumOperands() >= 3 && MI.getOperand(0).isReg() &&
        MI.getOperand(0).isDef() && MI.getOperand(0).getReg().isPhysical() &&
        MI.getOperand(2).isReg() && MI.getOperand(2).getReg().isPhysical()) {
      MCRegister Dst = MI.getOperand(0).getReg().asMCReg();
      MCRegister Src = MI.getOperand(2).getReg().asMCReg();
      if (S.ProvenNonNaTGRs.contains(Src))
        S.ProvenNonNaTGRs.insert(Dst);
      else
        S.ProvenNonNaTGRs.erase(Dst);
      if (S.ProvenConstGPBase.contains(Src))
        S.ProvenConstGPBase.insert(Dst);
      else if (Dst != IA64::R1)
        S.ProvenConstGPBase.erase(Dst);
      if (S.ProvenConstStackBase.contains(Src))
        S.ProvenConstStackBase.insert(Dst);
      else if (Dst != IA64::R12)
        S.ProvenConstStackBase.erase(Dst);
    }
  } else {
    for (const MachineOperand &MO : MI.all_defs()) {
      if (MO.isReg() && MO.getReg().isPhysical()) {
        MCRegister R = MO.getReg().asMCReg();
        if (R != IA64::R0 && R != IA64::R1 && R != IA64::R12 && R != IA64::R13)
          S.ProvenNonNaTGRs.erase(R);
        if (R != IA64::R1)
          S.ProvenConstGPBase.erase(R);
        if (R != IA64::R12)
          S.ProvenConstStackBase.erase(R);
      }
    }
  }
}

bool analyzePredTailSummary(
    MachineBasicBlock &PredBB, const IA64InstrInfo &TII,
    const TargetRegisterInfo &TRI, const TargetSchedModel &SchedModel,
    const IA64MachineFunctionInfo *IA64MFI,
    const SmallSet<MCRegister, 32> &GlobalSaveRegs, unsigned ReservedCallSlots,
    PredTailSummary &S) {
  S.BB = &PredBB;
  if (PredBB.empty() || PredBB.succ_empty() || PredBB.hasEHPadSuccessor())
    return false;

  if (!collectTrailingTerminators(PredBB, S.Terms, S.InsertBefore,
                                  S.HasUncondBr, S.HasReturn))
    return false;
  if (S.Terms.empty() && PredBB.succ_size() != 1)
    return false;

  for (auto Back = S.InsertBefore; Back != PredBB.begin();) {
    --Back;
    MachineInstr &MI = *Back;
    if (isTransparentMeta(MI))
      continue;
    if (MI.getFlag(MachineInstr::FrameSetup) && MI.isCall()) {
      S.TailHasFrameSetupCall = true;
      break;
    }
    if (isHardRegionBarrier(MI) || MI.getOpcode() == IA64::STOP ||
        MI.getOpcode() == IA64::STOP_TERM ||
        (MI.isCall() && !MI.isTerminator()))
      break;
    const IA64::UnitKind U = IA64::getUnitKind(MI.getDesc().TSFlags);
    if (U == IA64::UnitNone || U == IA64::UnitL)
      break;
    if (MI.getFlag(MachineInstr::FrameSetup))
      S.TailHasFrameSetup = true;
    if (MI.getFlag(MachineInstr::FrameDestroy))
      S.TailHasFrameDestroy = true;
    if (MI.definesRegister(IA64::R12, &TRI))
      S.TailModifiesR12 = true;
    if (MI.hasOrderedMemoryRef() || isOrderedMemoryOp(MI, TII))
      S.TailHasOrderedMem = true;
    if (MI.mayStore())
      S.TailStores.push_back(&MI);
    S.TailInsts.push_back(&MI);
    if (S.TailInsts.size() >= MaxRegionInsts - 16)
      break;
  }
  if (S.TailHasFrameSetupCall || S.TailHasFrameDestroy ||
      S.TailInsts.size() + S.Terms.size() >= MaxRegionInsts - 12)
    return false;

  std::reverse(S.TailInsts.begin(), S.TailInsts.end());

  for (const MachineInstr *TMI : S.TailInsts) {
    unsigned Est = 0;
    for (const MachineOperand &MO : TMI->operands()) {
      if (!MO.isReg() || !MO.getReg().isPhysical())
        continue;
      MCRegister R = MO.getReg().asMCReg();
      if (isConstantHardwiredReg(R))
        continue;
      if (MO.readsReg()) {
        for (MCRegUnit U : TRI.regunits(R))
          Est = std::max(Est, S.RegAvailCycle.lookup(U));
      } else if (MO.isDef()) {
        for (MCRegUnit U : TRI.regunits(R)) {
          if (auto It = S.RegLastDefCycle.find(U); It != S.RegLastDefCycle.end())
            Est = std::max(Est, It->second + 1U);
        }
      }
    }
    recordPredTailOpTiming(S, *TMI, Est, /*IsBranchTerm=*/false, TRI,
                           SchedModel);
  }
  for (const MachineInstr *BrMI : S.Terms) {
    unsigned Est = S.PredCritCycle;
    for (const MachineOperand &MO : BrMI->operands()) {
      if (MO.isReg() && MO.readsReg() && MO.getReg().isPhysical()) {
        MCRegister R = MO.getReg().asMCReg();
        if (!isConstantHardwiredReg(R)) {
          for (MCRegUnit U : TRI.regunits(R))
            Est = std::max(Est, S.RegAvailCycle.lookup(U));
        }
      }
    }
    recordPredTailOpTiming(S, *BrMI, Est, /*IsBranchTerm=*/true, TRI,
                           SchedModel);
  }

  const unsigned WidthCycles =
      (S.PredSlotCost + ReservedCallSlots + MaxCycleOps - 1U) / MaxCycleOps;
  S.PredCycles = std::max({S.PredCritCycle + 1U, WidthCycles, S.UsedI0Only});
  S.EffectiveCritCycle = S.PredCycles - 1U;
  if (S.EffectiveCritCycle >= S.SlotsInCycle.size())
    S.SlotsInCycle.resize(S.EffectiveCritCycle + 1U, 0U);
  S.SlotsInCycle[S.EffectiveCritCycle] +=
      static_cast<unsigned>(S.Terms.size()) + ReservedCallSlots;
  const unsigned TotalSlotBudget = MaxCycleOps * S.PredCycles;
  S.OpenSlots = (S.PredSlotCost + ReservedCallSlots < TotalSlotBudget)
                    ? (TotalSlotBudget - S.PredSlotCost - ReservedCallSlots)
                    : 0U;

  S.ProvenNonNaTGRs.insert(IA64::R0);
  S.ProvenNonNaTGRs.insert(IA64::R1);
  S.ProvenNonNaTGRs.insert(IA64::R12);
  S.ProvenNonNaTGRs.insert(IA64::R13);
  S.ProvenConstGPBase.insert(IA64::R1);
  S.ProvenConstStackBase.insert(IA64::R12);
  for (const MachineInstr *TMI : S.TailInsts)
    updatePredProvenBaseRegs(S, *TMI);

  S.ForbiddenDefs = GlobalSaveRegs;
  if (IA64MFI) {
    IA64ScopeRSEInfo ScopeInfo = IA64MFI->getScopeRSEInfoForMBB(PredBB);
    auto addScopeReg = [&](MCRegister R) {
      if (R.isValid())
        S.ForbiddenDefs.insert(R);
    };
    addScopeReg(ScopeInfo.SavePfsReg);
    addScopeReg(ScopeInfo.SaveRpReg);
    addScopeReg(ScopeInfo.SaveGpReg);
    addScopeReg(ScopeInfo.SaveSpReg);
    addScopeReg(ScopeInfo.SaveUnatReg);
    addScopeReg(ScopeInfo.SavePriUnatReg);
    addScopeReg(ScopeInfo.SavePrReg);
    addScopeReg(ScopeInfo.SaveLcReg);
    addScopeReg(ScopeInfo.ScratchBRReg);
  }
  return true;
}

void populateOtherExitLive(const MachineBasicBlock &PredBB,
                                  const MachineBasicBlock &TargetSucc,
                                  ArrayRef<MachineInstr *> Terms,
                                  const SmallSet<MCRegister, 32> &CSRSet,
                                  LivePhysRegs &OtherExitLive) {
  OtherExitLive.clear();
  for (const MachineBasicBlock *AltSucc : PredBB.successors()) {
    if (AltSucc != &TargetSucc)
      OtherExitLive.addLiveIns(*AltSucc);
  }
  for (const MachineInstr *TermMI : Terms) {
    for (const MachineOperand &MO : TermMI->operands()) {
      if (MO.isReg() && MO.readsReg() && MO.getReg().isPhysical())
        OtherExitLive.addReg(MO.getReg().asMCReg());
    }
    if (TermMI->isReturn()) {
      for (MCRegister CSR : CSRSet)
        OtherExitLive.addReg(CSR);
      for (unsigned R = IA64::R8; R <= IA64::R11; ++R)
        OtherExitLive.addReg(R);
      for (unsigned F = IA64::F8; F <= IA64::F15; ++F)
        OtherExitLive.addReg(F);
      OtherExitLive.addReg(IA64::B0);
      OtherExitLive.addReg(IA64::AR64);
      OtherExitLive.addReg(IA64::AR65);
      OtherExitLive.addReg(IA64::AR36);
    }
  }
}

SmallSet<MCRegister, 32>
collectCSRSet(const MachineFunction &MF, const TargetRegisterInfo &TRI) {
  SmallSet<MCRegister, 32> CSRSet;
  if (const MCPhysReg *CSRs = TRI.getCalleeSavedRegs(&MF)) {
    for (const MCPhysReg *R = CSRs; *R; ++R)
      CSRSet.insert(*R);
  }
  return CSRSet;
}

bool isPackableDirectUnitBBranch(const MachineInstr &MI) {
  const uint64_t TS = MI.getDesc().TSFlags;
  return MI.isBranch() && !MI.isReturn() && !MI.isCall() &&
         !MI.isIndirectBranch() && !MI.isPseudo() &&
         !MI.getFlag(MachineInstr::FrameSetup) &&
         !MI.getFlag(MachineInstr::FrameDestroy) &&
         IA64::getUnitKind(TS) == IA64::UnitB && !IA64::isCountedBranch(TS) &&
         !IA64::isModSchedBranch(TS) && !IA64::isPlaceFirst(TS) &&
         !IA64::isPlaceLast(TS) && !IA64::isPlaceSlot2(TS) &&
         (TS & (IA64::TSFlagsPlaceStopBefore | IA64::TSFlagsPlaceStopAfter)) ==
             0 &&
         MI.getNumOperands() >= 1 && MI.getOperand(0).isMBB();
}

bool isPackableCountedLoopBranch(const MachineInstr &MI) {
  const uint64_t TS = MI.getDesc().TSFlags;
  return MI.isBranch() && !MI.isReturn() && !MI.isCall() &&
         !MI.isIndirectBranch() && !MI.isPseudo() &&
         !MI.getFlag(MachineInstr::FrameSetup) &&
         !MI.getFlag(MachineInstr::FrameDestroy) &&
         IA64::getUnitKind(TS) == IA64::UnitB && IA64::isCountedBranch(TS) &&
         !IA64::isModSchedBranch(TS) && !IA64::isPlaceFirst(TS) &&
         !IA64::isPlaceLast(TS) &&
         (TS & (IA64::TSFlagsPlaceStopBefore | IA64::TSFlagsPlaceStopAfter)) ==
             0 &&
         MI.getNumOperands() >= 1 && MI.getOperand(0).isMBB();
}


bool verifyBranchOnlyBlockSuccessors(
    const MachineBasicBlock &BB, ArrayRef<MachineInstr *> Branches,
    bool EndsWithUncondBr, const MachineFunction &MF) {
  SmallPtrSet<const MachineBasicBlock *, 4> Expected;
  for (const MachineInstr *Br : Branches) {
    const MachineBasicBlock *Tgt = Br->getOperand(0).getMBB();
    if (!Tgt || Tgt == &BB || !BB.isSuccessor(Tgt))
      return false;
    Expected.insert(Tgt);
  }
  if (!EndsWithUncondBr) {
    auto NextIt = std::next(BB.getIterator());
    if (NextIt != MF.end())
      Expected.insert(&*NextIt);
  }
  for (const MachineBasicBlock *Succ : BB.successors()) {
    if (!Expected.contains(Succ))
      return false;
  }
  return true;
}


} // namespace llvm::ia64_vliw
