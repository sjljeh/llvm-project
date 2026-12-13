//===-- IA64VLIWBundlerScheduler.cpp - Unified IA-64 EPIC Scheduler/Bundler ===//
//
// Part of the LLVM Project, under the Apache License v2.0 with LLVM Exceptions.
// See https://llvm.org/LICENSE.txt for license information.
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
//
//===----------------------------------------------------------------------===//
//
// Unified post-RA cycle-by-cycle 6-wide (2-bundle) EPIC scheduler, stop-bit
// legality engine, and 128-bit TargetOpcode::BUNDLE packetizer for Intel
// Itanium (IA-64):
//   - Partitioning per MBB at hard barriers (inline asm, EH labels, pre-bundled
//     packets) and SCRA prologue FrameSetup boundaries while tracking
//     transparent meta/debug instructions via anchor MIs
//   - Per-region dependency DAG with exact TargetSchedModel latencies
//     (CompleteModel = 1), AliasAnalysis / MachineMemOperand disambiguation,
//     IA-64 0-cycle architectural bypasses (int cmp -> br, mov b -> br,
//     mov ar.pfs -> br.ret, ld.c -> use, call/ret ABI setup), and
//     MachinePredicateGraph (PPG) WAW/WAR suppression
//   - Cycle-by-cycle 6-wide 2-bundle dispersal & template automaton driven by
//     TableGen IA64DispersalTable and IA64TemplateTable across Itanium 1
//     (2M+2I+2F+3B), Itanium 2 / Montecito / Tukwila (4M+2I+2F+3B with dynamic
//     A->M steering), and Poulson (2M+2I+2A+2F+3B with A9 MM-ALU I-slot rules)
//   - Same-cycle A-type M<->I slot swapping and hard 6-op (<= 2-bundle) cycle
//     cap eliminating oversized stop groups and 3-bundle spills
//   - Multi-way branch packing (.mbb / .bbb) preserving exact B0 -> B1 -> B2
//     priority order
//   - Post-scheduling mid-bundle stop fusion (.m;mi and .mi;i, honoring Poulson
//     .mi;i restrictions) with multi-bundle peeling and 3-cycle lookahead
//   - Cross-block single-predecessor NOP-slot filling with live-in/kill safety
//   - Authoritative architectural legality checking via IA64MCChecker
//   - Strict program-order packing at -O0 / optnone and in FrameSetup prologues
//   - Trailing 16-byte sentinel bundle for functions/funclets ending in a call
//
// Supports both Legacy Pass Manager and LLVM 24 New Pass Manager (NPM).
//
//===----------------------------------------------------------------------===//

#include "IA64.h"
#include "IA64InstrInfo.h"
#include "IA64MCInstLower.h"
#include "IA64MachineFunctionInfo.h"
#include "IA64RegisterInfo.h"
#include "IA64ScratchRegRenamer.h"
#include "IA64Subtarget.h"
#include "MCTargetDesc/IA64BaseInfo.h"
#include "MCTargetDesc/IA64MCChecker.h"
#include "llvm/ADT/ArrayRef.h"
#include "llvm/ADT/BitmaskEnum.h"
#include "llvm/ADT/DenseMap.h"
#include "llvm/ADT/PostOrderIterator.h"
#include "llvm/ADT/SmallSet.h"
#include "llvm/ADT/SmallVector.h"
#include "llvm/ADT/Statistic.h"
#include "llvm/Analysis/AliasAnalysis.h"
#include "llvm/CodeGen/LivePhysRegs.h"
#include "llvm/CodeGen/LiveRegUnits.h"
#include "llvm/CodeGen/MFPropsModifier.h"
#include "llvm/CodeGen/MachineBasicBlock.h"
#include "llvm/CodeGen/MachineBranchProbabilityInfo.h"
#include "llvm/CodeGen/MachineFrameInfo.h"
#include "llvm/CodeGen/MachineFunction.h"
#include "llvm/CodeGen/MachineFunctionPass.h"
#include "llvm/CodeGen/MachineInstrBuilder.h"
#include "llvm/CodeGen/MachineInstrBundle.h"
#include "llvm/CodeGen/MachineLoopInfo.h"
#include "llvm/CodeGen/MachineMemOperand.h"
#include "llvm/CodeGen/MachinePassManager.h"
#include "llvm/CodeGen/MachinePredicateAnalysis.h"
#include "llvm/CodeGen/MachineRegisterInfo.h"
#include "llvm/CodeGen/PseudoSourceValue.h"
#include "llvm/CodeGen/TargetFrameLowering.h"
#include "llvm/CodeGen/TargetSchedule.h"
#include "llvm/IR/Function.h"
#include "llvm/IR/PassManager.h"
#include "llvm/InitializePasses.h"
#include "llvm/MC/MCInst.h"
#include "llvm/PassRegistry.h"
#include "llvm/Support/BranchProbability.h"
#include "llvm/Support/CodeGen.h"
#include "llvm/Support/CommandLine.h"
#include "llvm/Support/ErrorHandling.h"
#include "llvm/Target/TargetMachine.h"
#include <algorithm>
#include <array>
#include <bit>
#include <cassert>
#include <cstdint>
#include <iterator>
#include <limits>
#include <memory>
#include <string>
#include <utility>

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

static cl::opt<bool> EnablePostRACrossBranchHoist(
    "ia64-enable-postra-cross-branch-hoist", cl::init(true), cl::Hidden,
    cl::desc("Enable post-RA cross-branch global wavefront hoisting"));
static cl::opt<bool> EnablePostRAJoinBlockHoist(
    "ia64-enable-postra-join-hoist", cl::init(true), cl::Hidden,
    cl::desc("Enable multi-predecessor join-block compensation hoisting"));
static cl::opt<unsigned> JoinBlockHoistMaxPreds(
    "ia64-join-hoist-max-preds", cl::init(3), cl::Hidden,
    cl::desc("Maximum predecessors for join-block compensation hoisting"));
static cl::opt<unsigned> JoinBlockHoistMaxOps(
    "ia64-join-hoist-max-ops", cl::init(6), cl::Hidden,
    cl::desc("Maximum ops hoisted per join block"));
static cl::opt<bool> EnableTinyEpilogueDup(
    "ia64-enable-tiny-epilogue-dup", cl::init(true), cl::Hidden,
    cl::desc("Enable tiny shared epilogue tail-duplication"));
static cl::opt<unsigned> TinyEpilogueMaxOps(
    "ia64-tiny-epilogue-max-ops", cl::init(5), cl::Hidden,
    cl::desc("Maximum real ops in a tiny shared epilogue for tail-duplication"));
static cl::opt<unsigned> EpilogueUncondDupMaxOps(
    "ia64-epilogue-uncond-dup-max-ops", cl::init(5), cl::Hidden,
    cl::desc("Maximum real ops in an epilogue for general unconditional-jump "
             "tail-duplication"));
static cl::opt<unsigned> EpilogueUncondDupMaxPreds(
    "ia64-epilogue-uncond-dup-max-preds", cl::init(8), cl::Hidden,
    cl::desc("Maximum predecessors of a shared (>3-op) epilogue for general "
             "unconditional-jump tail-duplication"));
static cl::opt<bool> EnableTinyJumpTargetDup(
    "ia64-enable-tiny-jump-dup", cl::init(true), cl::Hidden,
    cl::desc("Enable tail-duplication of tiny unconditional-branch target blocks"));
static cl::opt<unsigned> TinyJumpTargetMaxOps(
    "ia64-tiny-jump-max-ops", cl::init(3), cl::Hidden,
    cl::desc("Maximum real ops in a non-epilogue jump target for "
             "tail-duplication"));
static cl::opt<bool> EnableDeferEpilogueSpRestore(
    "ia64-defer-epilogue-sp-restore", cl::init(true), cl::Hidden,
    cl::desc("Defer FrameDestroy SP restore into the return cycle"));
static cl::opt<bool> EnableHoistSuffixSlotCheck(
    "ia64-hoist-suffix-slot-check", cl::init(true), cl::Hidden,
    cl::desc("Enforce per-suffix-cycle 6-op cap during cross-branch hoisting"));
static cl::opt<bool> EnableFoldEmptyTrampolines(
    "ia64-enable-fold-empty-trampolines", cl::init(true), cl::Hidden,
    cl::desc("Fold single-instruction fallthrough unconditional branch blocks"));
static cl::opt<bool> EnableLeafReturnFold(
    "ia64-enable-leaf-ret-fold", cl::init(true), cl::Hidden,
    cl::desc("Fold conditional/fallthrough branches to zero-frame br.ret blocks"));
static cl::opt<bool> EnableEpilogueRestoreHoist(
    "ia64-enable-epilogue-restore-hoist", cl::init(true), cl::Hidden,
    cl::desc("Pre-hoist I0-only epilogue restores (mov.ret b0/mov pr/ar.pfs)"));
static cl::opt<unsigned> EpilogueHoistMaxPreds(
    "ia64-epilogue-hoist-max-preds", cl::init(8), cl::Hidden,
    cl::desc("Maximum predecessors for epilogue I0-only restore pre-hoisting"));
static cl::opt<bool> EnablePostRABranchCallCoIssue(
    "ia64-enable-postra-br-call-coissue", cl::init(true), cl::Hidden,
    cl::desc("Enable fallthrough br.call co-issue with conditional branches"));
static cl::opt<unsigned> CrossBranchMinProbPct(
    "ia64-cross-branch-min-prob", cl::init(0), cl::Hidden,
    cl::desc("Minimum edge probability (%) for post-RA speculative hoisting"));
static cl::opt<unsigned> CrossBranchMaxHoistPerEdge(
    "ia64-cross-branch-max-hoist", cl::init(8), cl::Hidden,
    cl::desc("Maximum ops hoisted per edge in post-RA cross-branch hoisting"));
static cl::opt<unsigned> CrossBranchMaxHops(
    "ia64-cross-branch-max-hops", cl::init(3), cl::Hidden,
    cl::desc("Maximum cross-branch hoist hops per instruction"));
static cl::opt<bool> EnableCrossBranchSafeLoads(
    "ia64-cross-branch-safe-loads", cl::init(true), cl::Hidden,
    cl::desc("Allow hoisting guaranteed-safe stack/GOT/CP loads across branches"));
static cl::opt<bool> EnableCrossBranchHoistLdS(
    "ia64-cross-branch-hoist-lds", cl::init(true), cl::Hidden,
    cl::desc("Allow hoisting already-speculative ld.s across branches"));
static cl::opt<bool> EnableCrossBranchPRRename(
    "ia64-cross-branch-pr-rename", cl::init(true), cl::Hidden,
    cl::desc("Enable on-demand volatile PR/FR renaming during cross-branch hoist"));
static cl::opt<bool> EnableCrossBranchCoalesce4Op(
    "ia64-coalesce-4op-cycles", cl::init(true), cl::Hidden,
    cl::desc("Allow balanceCyclesBeforeDP to coalesce 2+2 into 4-op branch cycles"));
static cl::opt<bool> EnableCoalesce13Cycles(
    "ia64-coalesce-13-cycles", cl::init(true), cl::Hidden,
    cl::desc("Allow balanceCyclesBeforeDP to coalesce 1+3 and 3+1 into 4-op cycles"));
static cl::opt<bool> EnableCoalesce22Cycles(
    "ia64-coalesce-22-cycles", cl::init(true), cl::Hidden,
    cl::desc("Allow balanceCyclesBeforeDP to coalesce 2+2 into 4-op cycles at zero bundle cost"));

namespace llvm::IA64 {

struct DispersalTableEntry {
  uint8_t ArchID;
  uint8_t MaxBundlesPerCycle;
  uint8_t MaxM;
  uint8_t MaxTrueM;
  uint8_t MaxMLoad;
  uint8_t MaxMStore;
  uint8_t MaxI;
  uint8_t MaxTrueI;
  uint8_t MaxALU;
  uint8_t MaxF;
  uint8_t MaxB;
  bool DynamicAToM;
  bool PreferMMALUInI;
  bool FourthBundleBranchOnly;
  bool AvoidEvenMII;
};

struct TemplateTableEntry {
  uint8_t Template;
  uint8_t Slot0;
  uint8_t Slot1;
  uint8_t Slot2;
  uint8_t MidStopKind;
  bool EndStop;
  uint8_t Priority;
};

#define GET_IA64DispersalTable_DECL
#define GET_IA64DispersalTable_IMPL
#define GET_IA64TemplateTable_DECL
#define GET_IA64TemplateTable_IMPL
#include "IA64GenSearchableTables.inc"

} // namespace llvm::IA64

namespace {

// Hard compile-time bounds for region DAG construction and ready-queue scan.
constexpr unsigned MaxRegionInsts = 256;
constexpr unsigned MaxReadyScan = 64;
constexpr unsigned MaxCycleOps = 6;
constexpr unsigned MaxCycleBundles = 2;

//===----------------------------------------------------------------------===//
// Subtarget Dispersal Parameters (from TableGen IA64DispersalTable)
//===----------------------------------------------------------------------===//

struct DispersalLimits {
  unsigned MaxBundlesPerCycle = 2;
  unsigned MaxM = 4;
  unsigned MaxTrueM = 4;
  unsigned MaxMLoad = 2;
  unsigned MaxMStore = 2;
  unsigned MaxI = 2;
  unsigned MaxTrueI = 2;
  unsigned MaxALU = 6;
  unsigned MaxF = 2;
  unsigned MaxB = 3;
  bool DynamicAToM = true;
  bool PreferMMALUInI = false;
  bool AvoidEvenMII = false;
};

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
static uint64_t getWholePRWriteMask(const MachineInstr &MI) {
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

//===----------------------------------------------------------------------===//
// Instruction Metadata & Per-Region Dependency DAG
//===----------------------------------------------------------------------===//

struct PendingMeta {
  MachineInstr *MI = nullptr;
  MachineInstr *AnchorMI = nullptr;
  MachineInstr *NextMI = nullptr;
  unsigned OrigRegionPos = 0; // Index in RegionInsts immediately following meta
};

struct DAGNode {
  unsigned Index = 0;
  MachineInstr *MI = nullptr;
  MCInst TempMC;
  uint64_t TSFlags = 0;
  IA64::UnitKind Unit = IA64::UnitNone;
  IA64::SlotClass SlotCls = IA64::SlotAny;
  IA64::ALATKind ALAT = IA64::ALAT_None;
  MCRegister QP = IA64::P0;
  unsigned QPIdx = 0;

  bool MustBeFirst = false;
  bool MustBeLast = false;
  bool MustBeSlot2 = false;
  bool StopBefore = false;
  bool MustCloseCycle = false;
  bool StopAfter = false;
  bool IsChkS = false;
  bool IsMemFence = false;
  bool IsIntLoad = false;
  bool IsStore = false;
  bool IsA9MMALU = false;
  bool IsRealBranch = false;
  bool IsUncondBranch = false;
  bool IsUncondPred = false;
  bool IsIntPredWriter = false;
  bool IsFPPredWriter = false;
  bool IsMovToBR = false;
  bool IsIndirectBrTargetMov = false;
  bool IsCheckLoad = false;
  bool IsFrameSetup = false;
  bool IsFrameDestroy = false;
  bool IsEarlyEpilogueRestore = false;
  bool FeedsBranch = false;
  bool WritesAnyPR = false;

  unsigned SchedLatency = 1;
  unsigned Height = 0;
  unsigned BTargetHeight = 0;
  unsigned MinCycle = 0;
  unsigned LatencyReadyCycle = 0;
  unsigned ScheduledCycle = 0;
  unsigned NumPredsLeft = 0;
  bool Scheduled = false;

  // Directed edges: (TargetNodeIdx, Latency, IsHardOrder).
  struct Edge {
    unsigned Succ;
    uint16_t Latency;
    bool IsDataDep;
  };
  SmallVector<Edge, 8> Succs;
  SmallVector<unsigned, 4> ZeroCyclePreds;

  // Fast register-unit summaries for intra-cycle order checking.
  SmallVector<MCRegUnit, 6> DefUnits;
  SmallVector<MCRegUnit, 8> UseUnits;
  bool HasRegMask = false;
  bool TouchesAllPRs = false;
  bool TouchesUNAT = false;
  bool TouchesFPSR = false;
  bool TouchesCFMRSE = false;
};

/// Return true if returning inside a post-chk.s tail must be disallowed
/// because the function allocates a stack frame (so `.text$zy`/`.text.cold`
/// cloned unwind describes a live stack frame that may already be restored)
/// or the region contains a FrameDestroy SP/memory restore.
bool disallowReturnInChkTail(ArrayRef<DAGNode> Nodes,
                             const TargetRegisterInfo &TRI) {
  if (!Nodes.empty()) {
    const MachineFunction &MF = *Nodes[0].MI->getMF();
    const MachineFrameInfo &MFI = MF.getFrameInfo();
    const IA64MachineFunctionInfo &IA64MFI =
        *MF.getInfo<IA64MachineFunctionInfo>();
    if (MFI.getStackSize() > 0 || IA64MFI.getFixedFrameSize() > 0 ||
        MF.getSubtarget().getFrameLowering()->hasFP(MF))
      return true;
  }
  for (const DAGNode &Node : Nodes) {
    if (Node.IsFrameDestroy &&
        (Node.MI->mayLoadOrStore() ||
         Node.MI->definesRegister(IA64::R12, &TRI)))
      return true;
  }
  return false;
}

/// Return true if \p N can legally execute AFTER a front-loaded chk.s in the
/// same cycle (Resume-at-Bundle-0 recovery reloads DstReg in cold code with zero
/// tail-op replay and re-enters Bundle 0 directly, so br.call, br.ret,
/// FrameDestroy, additional chk.s ops, counted branches, etc. all execute in
/// hot `.text`).
bool isLegalAfterFrontLoadedChkS(const DAGNode &N) {
  const MachineInstr &MI = *N.MI;
  return !N.MustBeFirst && !N.StopBefore && !N.IsMemFence && !N.IsFrameSetup &&
         !MI.isInlineAsm();
}

/// Return true if \p N can legally execute AFTER a chk.s in the same cycle
/// (replayed in the cold recovery stub if chk.s traps on NaT).
bool isLegalPostChkSTailOp(const DAGNode &N, const IA64InstrInfo &TII,
                           bool DisallowReturnInChkTail) {
  const MachineInstr &MI = *N.MI;
  unsigned Opc = MI.getOpcode();
  if (N.IsChkS || N.HasRegMask || MI.isCall() || MI.isInlineAsm() ||
      MI.isPseudo() || MI.getFlag(MachineInstr::FrameSetup) ||
      N.IsFrameDestroy || MI.getDesc().isTrap() ||
      IA64::isCountedBranch(N.TSFlags) || IA64::isModSchedBranch(N.TSFlags))
    return false;
  if (N.MustBeFirst || N.MustBeLast || N.MustBeSlot2 || N.StopBefore ||
      N.MustCloseCycle || N.IsMemFence || isSerializationOpc(Opc) ||
      Opc == IA64::FWB || Opc == IA64::SYNC_I || Opc == IA64::MOV_FROM_IP)
    return false;
  if (N.Unit == IA64::UnitX || N.Unit == IA64::UnitNone ||
      N.Unit == IA64::UnitL)
    return false;
  if (N.TouchesAllPRs || N.TouchesUNAT)
    return false;
  if (N.ALAT != IA64::ALAT_None && N.ALAT != IA64::ALAT_Store)
    return false;
  if (MI.mayLoadOrStore()) {
    if ((MI.mayLoad() && MI.mayStore()) ||
        isAcquireReleaseOrAtomicOpc(MI, TII) || MI.hasOrderedMemoryRef())
      return false;
    for (const MachineMemOperand *MMO : MI.memoperands())
      if (!MMO->isUnordered() || MMO->isVolatile())
        return false;
  }
  if (MI.isBranch() && !MI.isReturn() && MI.getNumOperands() >= 1 &&
      !MI.getOperand(0).isMBB())
    return false;
  if (MI.isIndirectBranch() && !MI.isReturn())
    return false;
  if (MI.isReturn() && DisallowReturnInChkTail)
    return false;
  if (N.TouchesCFMRSE && !MI.isReturn())
    return false;
  if (MI.hasUnmodeledSideEffects() && !MI.isBranch() && !MI.isReturn() &&
      !IA64::isNopOrHint(N.TSFlags))
    return false;
  return true;
}

struct RegionDAG {
  SmallVector<DAGNode, 32> Nodes;

  void addEdge(unsigned From, unsigned To, unsigned Latency, bool IsDataDep) {
    if (From == To)
      return;
    assert(From < To && "RegionDAG must remain strictly acyclic");
    for (DAGNode::Edge &E : Nodes[From].Succs) {
      if (E.Succ == To) {
        if (Latency > E.Latency)
          E.Latency = static_cast<uint16_t>(Latency);
        E.IsDataDep |= IsDataDep;
        return;
      }
    }
    Nodes[From].Succs.push_back(
        {To, static_cast<uint16_t>(Latency), IsDataDep});
    ++Nodes[To].NumPredsLeft;
    if (Latency == 0)
      Nodes[To].ZeroCyclePreds.push_back(From);
  }

  void build(ArrayRef<MachineInstr *> Insts, ArrayRef<PendingMeta> Metas,
             const IA64Subtarget &STI, const IA64InstrInfo &TII,
             const TargetRegisterInfo &TRI, const TargetSchedModel &SchedModel,
             const MachinePredicateGraph &MPG, BatchAAResults *BatchAA);

  void computeHeights();
};

void RegionDAG::build(ArrayRef<MachineInstr *> Insts,
                      ArrayRef<PendingMeta> Metas, const IA64Subtarget &STI,
                      const IA64InstrInfo &TII, const TargetRegisterInfo &TRI,
                      const TargetSchedModel &SchedModel,
                      const MachinePredicateGraph &MPG,
                      BatchAAResults *BatchAA) {
  const unsigned N = static_cast<unsigned>(Insts.size());
  Nodes.clear();
  Nodes.resize(N);

  // 1. Initialize per-node architectural metadata.
  for (unsigned I = 0; I < N; ++I) {
    MachineInstr *MI = Insts[I];
    DAGNode &Node = Nodes[I];
    Node.Index = I;
    Node.MI = MI;
    IA64MCInstLower::lowerToTempMCInst(*MI, Node.TempMC);

    const uint64_t TS = MI->getDesc().TSFlags;
    const unsigned Opc = MI->getOpcode();
    Node.TSFlags = TS;
    Node.Unit = IA64::getUnitKind(TS);
    Node.SlotCls = IA64::getSlotClass(TS);
    Node.ALAT = IA64::getALATKind(TS);
    Node.QP = extractInstQP(*MI);
    Node.QPIdx = getPRIndexOrZero(Node.QP);

    Node.MustBeFirst = IA64::isPlaceFirst(TS);
    Node.MustBeLast = IA64::isPlaceLast(TS);
    Node.MustBeSlot2 = IA64::isPlaceSlot2(TS);
    Node.StopBefore =
        Node.MustBeFirst || (TS & IA64::TSFlagsPlaceStopBefore) != 0;
    Node.IsChkS = isChkSPseudoOpc(Opc);
    Node.IsMemFence = isMemFenceOpc(Opc);
    Node.MustCloseCycle = Node.MustBeLast ||
                          (TS & IA64::TSFlagsPlaceStopAfter) != 0 ||
                          Node.IsMemFence;
    Node.IsRealBranch = (MI->isBranch() || MI->isCall() || MI->isReturn());
    Node.IsUncondBranch =
        (Node.IsRealBranch && !IA64::isModSchedBranch(TS) &&
         !IA64::isCountedBranch(TS) && Node.QP == IA64::P0);
    Node.StopAfter = Node.MustCloseCycle || Node.IsRealBranch;
    Node.IsIntLoad =
        (Node.Unit == IA64::UnitM && MI->mayLoad() && !MI->mayStore() &&
         !Node.IsChkS &&
         ((!IA64::isFP(TS) && !isFPLoadInstr(*MI)) || IA64::isLdfp(TS)));
    Node.IsStore = (Node.Unit == IA64::UnitM && MI->mayStore());
    Node.IsA9MMALU = (Node.Unit == IA64::UnitA && IA64::isA9MMALU(TS));
    Node.IsUncondPred = IA64::isUncondPredWriter(TS);
    Node.IsFPPredWriter =
        IA64::isFP(TS) && (MI->getDesc().isCompare() || Node.IsUncondPred);
    Node.IsIntPredWriter = (!Node.IsFPPredWriter && MI->getDesc().isCompare());
    Node.IsMovToBR = isMovToBROpc(Opc);
    Node.IsCheckLoad = IA64::isCheckLoad(TS);
    Node.IsFrameSetup = MI->getFlag(MachineInstr::FrameSetup);
    Node.IsFrameDestroy = MI->getFlag(MachineInstr::FrameDestroy);
    // Prioritize early scheduling of FrameDestroy I0-only epilogue restores
    // (`mov.ret b0`, `mov.i ar.lc`, `mov pr`) so they overlap earlier body
    // cycles instead of colliding on I0 with `mov.i ar.pfs` at the return
    // bundle. Keep `mov.i ar.pfs` at natural height so its 0-cycle bypass stays
    // packed with `br.ret`. Pre-hoisted `mov.ret b0` (FrameDestroy cleared) is
    // promoted below only when the region actually has >= 2 SlotI0Only ops.
    Node.IsEarlyEpilogueRestore =
        Node.IsFrameDestroy && !MI->mayLoadOrStore() &&
        !MI->definesRegister(IA64::R12, &TRI) &&
        Node.SlotCls == IA64::SlotI0Only &&
        !(Opc == IA64::MOV_TO_AR_I && MI->definesRegister(IA64::AR64, &TRI));

    unsigned Lat = SchedModel.computeInstrLatency(MI);
    Node.SchedLatency = std::max(1U, Lat);

    Node.TouchesAllPRs =
        (Opc == IA64::MOV_TO_PR || Opc == IA64::MOV_TO_PR_ROT ||
         Opc == IA64::MOV_FROM_PR || IA64::isModSchedBranch(TS) ||
         Opc == IA64::CLRRRB || Opc == IA64::CLRRRB_PR || Opc == IA64::RFI);
    Node.TouchesUNAT = isSt8SpillOpc(Opc) || isLd8FillOpc(Opc);
    Node.TouchesFPSR = IA64::isFPArithFlagWriter(TS) ||
                       Opc == IA64::FSETC_S0 || Opc == IA64::FSETC_S1 ||
                       Opc == IA64::FSETC_S2 || Opc == IA64::FSETC_S3 ||
                       Opc == IA64::FCLRF_S0 || Opc == IA64::FCLRF_S1 ||
                       Opc == IA64::FCLRF_S2 || Opc == IA64::FCLRF_S3 ||
                       Opc == IA64::FCHKF_S0 || Opc == IA64::FCHKF_S1 ||
                       Opc == IA64::FCHKF_S2 || Opc == IA64::FCHKF_S3;
    Node.TouchesCFMRSE =
        (Opc == IA64::ALLOC || MI->isCall() || MI->isReturn() ||
         IA64::isModSchedBranch(TS) || Opc == IA64::FLUSHRS ||
         Opc == IA64::LOADRS || Opc == IA64::COVER || Opc == IA64::CLRRRB ||
         Opc == IA64::CLRRRB_PR || Opc == IA64::RFI);

    for (const MachineOperand &MO : MI->operands()) {
      if (MO.isRegMask()) {
        Node.HasRegMask = true;
        continue;
      }
      if (!MO.isReg() || !MO.getReg().isPhysical())
        continue;
      MCRegister Reg = MO.getReg().asMCReg();
      if (isConstantHardwiredReg(Reg))
        continue;
      if (Reg == IA64::AR36)
        Node.TouchesUNAT = true;
      if (Reg == IA64::AR40)
        Node.TouchesFPSR = true;
      if (MO.isDef()) {
        if (IA64::PRRegClass.contains(Reg))
          Node.WritesAnyPR = true;
        for (MCRegUnit U : TRI.regunits(Reg))
          Node.DefUnits.push_back(U);
      } else if (!MO.isUndef() || !MO.isImplicit()) {
        // Explicit undef uses are still lowered to real MCInst source operands
        // and checked architecturally by IA64MCChecker / llvm-ias.
        for (MCRegUnit U : TRI.regunits(Reg))
          Node.UseUnits.push_back(U);
      }
    }
  }

  // Promote pre-hoisted `mov.ret b0` (whose FrameDestroy flag was cleared) to
  // IsEarlyEpilogueRestore only when the region contains >= 2 SlotI0Only ops
  // (e.g., after epilogue duplication merges `mov.i ar.pfs; br.ret` into the
  // same region), avoiding unnecessary I0 stealing in single-I0 regions.
  unsigned RegionI0OnlyCount = 0;
  for (const DAGNode &Node : Nodes) {
    if (Node.SlotCls == IA64::SlotI0Only)
      ++RegionI0OnlyCount;
  }
  if (RegionI0OnlyCount >= 2) {
    for (DAGNode &Node : Nodes) {
      if (isMovRetToBROpc(Node.MI->getOpcode()))
        Node.IsEarlyEpilogueRestore = true;
    }
  }

  // 2. Register dependency tracking (RAW / WAR / WAW with PPG pruning and
  //    exact IA-64 0-cycle architectural bypasses).
  struct RegAccess {
    unsigned NodeIdx;
    unsigned OpIdx;
    MCRegister Reg;
    bool IsImplicit;
  };
  DenseMap<MCRegUnit, SmallVector<RegAccess, 4>> LastDefs;
  DenseMap<MCRegUnit, SmallVector<RegAccess, 4>> LastUses;

  auto canSuppressViaPPG = [&](unsigned U, unsigned V) -> bool {
    if (Nodes[U].IsUncondPred || Nodes[V].IsUncondPred)
      return false;
    return MPG.areInstsDisjoint(*Nodes[U].MI, *Nodes[V].MI);
  };

  auto computeRawLatency = [&](const RegAccess &DefA,
                               const RegAccess &UseA) -> unsigned {
    const DAGNode &DefN = Nodes[DefA.NodeIdx];
    const DAGNode &UseN = Nodes[UseA.NodeIdx];
    const MachineInstr &DefMI = *DefN.MI;
    const MachineInstr &UseMI = *UseN.MI;

    // 0-cycle bypass 1: Integer compare/test -> branch qualifying predicate.
    if (DefN.IsIntPredWriter && UseN.IsRealBranch && !UseA.IsImplicit &&
        UseA.Reg == UseN.QP && UseN.QP != IA64::P0)
      return 0;

    // 0-cycle bypass 2: mov bX = rY -> indirect branch / call / return.
    if (DefN.IsMovToBR && isIndirectBranchOrCall(UseMI) &&
        IA64::BRRegClass.contains(UseA.Reg))
      return 0;

    // 0-cycle bypass 3: mov.i ar.pfs = rY -> br.ret.
    if ((DefMI.getOpcode() == IA64::MOV_TO_AR_I ||
         DefMI.getOpcode() == IA64::MOV_IMM_TO_AR_I) &&
        DefA.Reg == IA64::AR64 && UseMI.isReturn() &&
        UseMI.getOpcode() != IA64::RFI && UseA.Reg == IA64::AR64)
      return 0;

    // ALAT advanced-load -> check-load only requires 1-cycle ALAT allocation
    // separation (not the full 6-cycle FP load latency).
    if (DefN.ALAT == IA64::ALAT_Alloc && UseN.IsCheckLoad && UseA.IsImplicit)
      return 1;

    // 0-cycle bypass 4: Check-load data destination -> consumer (excluding
    // post-increment base register writeback).
    if (DefN.IsCheckLoad) {
      bool IsChkData = (DefA.OpIdx == 0) ||
                       (IA64::isLdfp(DefN.TSFlags) && DefA.OpIdx == 1);
      if (IsChkData)
        return 0;
    }

    // 0-cycle bypass 5: Call/return implicit ABI argument/return/GP setup.
    // On IA-64, br.call/br.ret ends the instruction group, so writing out0..7 /
    // r8 / f8 / r1 in M/I slots of the same cycle before the B-slot is legal.
    if ((UseMI.isCall() || UseMI.isReturn()) && UseA.IsImplicit &&
        (IA64::GRRegClass.contains(UseA.Reg) ||
         IA64::FRRegClass.contains(UseA.Reg)))
      return 0;

    // 0-cycle bypass 6: st8.spill -> st8.spill partial-update on ar.unat
    // (SDM Vol. 3 Table 5-1: multiple st8.spill in same group is WAW: NONE).
    if (DefA.Reg == IA64::AR36 && isSt8SpillOpc(DefMI.getOpcode()) &&
        isSt8SpillOpc(UseMI.getOpcode()))
      return 0;

    // 0-cycle bypass 7: Control-speculation check (chk.s) -> consumer of rD.
    // Architecturally chk.s only reads rD (does not write on the hot path);
    // when front-loaded at Bundle 0, Resume-at-Bundle-0 recovery reloads rD
    // and re-enters Bundle 0 directly (unlocking br.call, br.ret, FrameDestroy,
    // multi-chk.s, etc.); non-front-loaded cycles still enforce
    // isLegalPostChkSTailOp during cycle verification.
    if (DefN.IsChkS)
      return isLegalAfterFrontLoadedChkS(UseN) ? 0U : 1U;

    // 0-cycle bypass 8: Parallel compare -> same-combiner parallel compare
    // implicit preservation use (e.g., two cmp.or.andcm targeting the same
    // predicate pair in one cycle; SDM Vol. 3 Table 5-1 WAW: NONE).
    if (UseA.IsImplicit && IA64::PRRegClass.contains(UseA.Reg) &&
        IA64::getParallelCmpKind(DefN.TSFlags) != IA64::ParCmpNone &&
        IA64::getParallelCmpKind(UseN.TSFlags) != IA64::ParCmpNone) {
      for (unsigned UOp = 0; UOp < 2 && UOp < UseMI.getNumOperands(); ++UOp) {
        const MachineOperand &UDO = UseMI.getOperand(UOp);
        if (UDO.isReg() && UDO.isDef() && UDO.getReg() == UseA.Reg &&
            areSameParallelCombiner(DefN.TSFlags, DefA.OpIdx, UseN.TSFlags,
                                    UOp))
          return 0;
      }
    }

    // General RAW: query exact TargetSchedModel operand latency.
    unsigned Lat = 0;
    if (!DefA.IsImplicit && !UseA.IsImplicit)
      Lat = SchedModel.computeOperandLatency(&DefMI, DefA.OpIdx, &UseMI,
                                             UseA.OpIdx);
    if (Lat == 0)
      Lat = DefN.SchedLatency;
    return std::max(1U, Lat);
  };

  auto computeWawLatency = [&](const RegAccess &PrevDef,
                               const RegAccess &CurDef) -> unsigned {
    const DAGNode &PrevN = Nodes[PrevDef.NodeIdx];
    const DAGNode &CurN = Nodes[CurDef.NodeIdx];
    // Implicit defs on br.call/brl.call (e.g., r1, r8, r12) model callee
    // clobbers in subsequent cycles after the call's stop bit, not same-group
    // writes by the call instruction itself (only ar.pfs and b0/bX are written
    // in the call's instruction group).
    if (CurDef.IsImplicit && CurN.MI->isCall() && CurDef.Reg != IA64::AR64 &&
        !IA64::BRRegClass.contains(CurDef.Reg))
      return 0;
    // Multiple br.call writing b0/ar.pfs in the same cycle is WAW: NONE
    // (SDM Vol. 3, Table 5-1: first taken call terminates the group).
    if (PrevN.MI->isCall() && CurN.MI->isCall() &&
        (CurDef.Reg == IA64::AR64 || IA64::BRRegClass.contains(CurDef.Reg)))
      return 0;
    if (IA64::PRRegClass.contains(CurDef.Reg) &&
        areSameParallelCombiner(PrevN.TSFlags, PrevDef.OpIdx, CurN.TSFlags,
                                CurDef.OpIdx))
      return 0;
    if (CurDef.Reg == IA64::AR36 && isSt8SpillOpc(PrevN.MI->getOpcode()) &&
        isSt8SpillOpc(CurN.MI->getOpcode()))
      return 0;
    if (CurDef.Reg == IA64::AR40 &&
        IA64::isFPArithFlagWriter(PrevN.TSFlags) &&
        IA64::isFPArithFlagWriter(CurN.TSFlags))
      return 0;
    // chk.s does not modify rD on the hot path (tied def models recovery);
    // a subsequent write to rD in the same cycle is architecturally WAR: NONE.
    if (PrevN.IsChkS && isLegalAfterFrontLoadedChkS(CurN))
      return 0;
    // Modulo-scheduled branches (br.ctop / br.wtop) rotate GRs/FRs/PRs at the
    // end of the instruction group; their implicit rotating-reg defs have zero
    // WAW latency with same-group writes (only PR63 has an architectural WAW).
    if (IA64::isModSchedBranch(CurN.TSFlags) && CurDef.IsImplicit &&
        CurDef.Reg != IA64::P63 &&
        ((CurDef.Reg >= IA64::R32 && CurDef.Reg <= IA64::R127) ||
         (CurDef.Reg >= IA64::F32 && CurDef.Reg <= IA64::F127) ||
         (CurDef.Reg >= IA64::P16 && CurDef.Reg <= IA64::P62)))
      return 0;
    return 1;
  };

  // Track special architectural state writers/readers that may not appear as
  // explicit MachineOperands (whole-PR/masked-PR moves, UNAT, FPSR, CFM/RSE).
  SmallVector<std::pair<unsigned, uint64_t>, 8> LastPRWriters;
  SmallVector<std::pair<unsigned, uint64_t>, 8> LastPRReaders;
  SmallVector<unsigned, 4> LastUNATWriters;
  SmallVector<unsigned, 4> LastUNATReaders;
  SmallVector<unsigned, 4> LastFPSRCtrlWriters;
  SmallVector<unsigned, 4> LastFPSRFlagWriters;
  SmallVector<unsigned, 4> LastFPSRReaders;
  SmallVector<unsigned, 4> LastCFMWriters;

  // Track IMPLICIT_DEF positions so we never hoist a later use of R above an
  // earlier use/def of R across an IMPLICIT_DEF $R.
  DenseMap<unsigned, SmallVector<MCRegister, 2>> ImpDefsBeforePos;
  for (const PendingMeta &PM : Metas) {
    if (PM.MI->isImplicitDef() && PM.MI->getNumOperands() >= 1 &&
        PM.MI->getOperand(0).isReg() &&
        PM.MI->getOperand(0).getReg().isPhysical()) {
      MCRegister Reg = PM.MI->getOperand(0).getReg().asMCReg();
      if (!isConstantHardwiredReg(Reg))
        ImpDefsBeforePos[PM.OrigRegionPos].push_back(Reg);
    }
  }
  DenseMap<MCRegUnit, SmallVector<unsigned, 4>> ImpDefBarriers;

  for (unsigned I = 0; I < N; ++I) {
    // Record IMPLICIT_DEF barriers positioned right before Insts[I].
    if (auto It = ImpDefsBeforePos.find(I); It != ImpDefsBeforePos.end()) {
      for (MCRegister Reg : It->second) {
        for (MCRegUnit U : TRI.regunits(Reg)) {
          auto &Bar = ImpDefBarriers[U];
          for (const RegAccess &A : LastDefs[U])
            Bar.push_back(A.NodeIdx);
          for (const RegAccess &A : LastUses[U])
            Bar.push_back(A.NodeIdx);
        }
      }
    }

    const MachineInstr &MI = *Insts[I];
    const DAGNode &CurN = Nodes[I];
    const unsigned Opc = MI.getOpcode();

    // First process uses of MI (RAW from LastDefs). Explicit undef uses are
    // lowered to real MCInst source operands, so track them architecturally.
    for (unsigned OpIdx = 0, E = MI.getNumOperands(); OpIdx < E; ++OpIdx) {
      const MachineOperand &MO = MI.getOperand(OpIdx);
      if (!MO.isReg() || !MO.isUse() || (MO.isUndef() && MO.isImplicit()) ||
          !MO.getReg().isPhysical())
        continue;
      MCRegister Reg = MO.getReg().asMCReg();
      if (isConstantHardwiredReg(Reg))
        continue;
      RegAccess UseA{I, OpIdx, Reg, MO.isImplicit()};
      for (MCRegUnit U : TRI.regunits(Reg)) {
        for (const RegAccess &DefA : LastDefs[U]) {
          if (DefA.NodeIdx == I)
            continue;
          if (canSuppressViaPPG(DefA.NodeIdx, I)) {
            // Keep a 0-cycle ordering edge rather than deleting the edge so
            // MachineVerifier never sees a predicated use (or IfConversion's
            // implicit preservation use) hoisted above its first def, while
            // still permitting same-cycle co-issue when IA64MCChecker proves
            // mutual exclusion.
            ++NumPPGEdgesSuppressed;
            addEdge(DefA.NodeIdx, I, /*Latency=*/0, /*IsDataDep=*/false);
            continue;
          }
          unsigned Lat = computeRawLatency(DefA, UseA);
          addEdge(DefA.NodeIdx, I, Lat, /*IsDataDep=*/true);
        }
        for (unsigned PrevIdx : ImpDefBarriers[U])
          addEdge(PrevIdx, I, /*Latency=*/1, /*IsDataDep=*/false);
      }
    }

    // Process defs of MI (WAW from LastDefs, WAR from LastUses).
    for (unsigned OpIdx = 0, E = MI.getNumOperands(); OpIdx < E; ++OpIdx) {
      const MachineOperand &MO = MI.getOperand(OpIdx);
      if (!MO.isReg() || !MO.isDef() || !MO.getReg().isPhysical())
        continue;
      MCRegister Reg = MO.getReg().asMCReg();
      if (isConstantHardwiredReg(Reg))
        continue;
      RegAccess DefA{I, OpIdx, Reg, MO.isImplicit()};
      for (MCRegUnit U : TRI.regunits(Reg)) {
        for (const RegAccess &PrevDef : LastDefs[U]) {
          if (PrevDef.NodeIdx == I)
            continue;
          if (canSuppressViaPPG(PrevDef.NodeIdx, I)) {
            ++NumPPGEdgesSuppressed;
            continue;
          }
          unsigned Lat = computeWawLatency(PrevDef, DefA);
          addEdge(PrevDef.NodeIdx, I, Lat, /*IsDataDep=*/true);
        }
        for (const RegAccess &PrevUse : LastUses[U]) {
          if (PrevUse.NodeIdx == I)
            continue;
          if (canSuppressViaPPG(PrevUse.NodeIdx, I)) {
            ++NumPPGEdgesSuppressed;
            continue;
          }
          // Sole architectural WAR: branch reading p63 before mod-sched branch.
          unsigned WarLat = 0;
          if (IA64::isModSchedBranch(CurN.TSFlags) &&
              Nodes[PrevUse.NodeIdx].IsRealBranch &&
              PrevUse.Reg == IA64::P63)
            WarLat = 1;
          addEdge(PrevUse.NodeIdx, I, WarLat, /*IsDataDep=*/true);
        }
        for (unsigned PrevIdx : ImpDefBarriers[U])
          addEdge(PrevIdx, I, /*Latency=*/1, /*IsDataDep=*/false);
      }
    }

    // Process RegMask clobbers (calls): 0-cycle order edges from any prior
    // access to a clobbered register (callee executes in a later cycle).
    if (CurN.HasRegMask) {
      for (const MachineOperand &MO : MI.operands()) {
        if (!MO.isRegMask())
          continue;
        const uint32_t *Mask = MO.getRegMask();
        auto checkClobberedMap = [&](auto &Map) {
          for (auto &Entry : Map) {
            for (const RegAccess &A : Entry.second) {
              if (A.NodeIdx != I && MachineOperand::clobbersPhysReg(Mask, A.Reg))
                addEdge(A.NodeIdx, I, /*Latency=*/0, /*IsDataDep=*/false);
            }
          }
        };
        checkClobberedMap(LastDefs);
        checkClobberedMap(LastUses);
      }
    }

    // Whole-PR / masked-PR instructions (MOV_TO_PR / MOV_FROM_PR /
    // MOV_TO_PR_ROT / CLRRRB / mod-sched branches). Using MOV_TO_PR's exact
    // 17-bit mask matches IA64MCChecker 1:1 so `mov pr = rSave, 0x1003e`
    // (p1..p5, p16..p63) can co-issue freely with volatile p6..p15 compares
    // and branches. Always check and record CurPRReadMask independently of
    // CurWholePRWriteMask so predicated whole-PR writers (e.g. `(p6) mov pr`)
    // preserve exact RAW and WAR ordering on their qualifying predicate.
    const uint64_t CurWholePRWriteMask = getWholePRWriteMask(MI);
    const bool ReadsWholePR = (Opc == IA64::MOV_FROM_PR);
    uint64_t CurPRWriteMask = 0ULL;
    uint64_t CurPRReadMask = ReadsWholePR ? ~1ULL : 0ULL;
    for (const MachineOperand &MO : MI.operands()) {
      if (MO.isReg() && MO.getReg().isPhysical() &&
          IA64::PRRegClass.contains(MO.getReg()) && MO.getReg() != IA64::P0) {
        const uint64_t Bit = 1ULL << (MO.getReg().asMCReg() - IA64::P0);
        if (MO.isDef())
          CurPRWriteMask |= Bit;
        if (MO.readsReg())
          CurPRReadMask |= Bit;
      }
    }

    // 1. Check reads (including QP of predicated whole-PR writers and
    //    MOV_FROM_PR) against prior whole-PR / regular PR writers.
    if (CurPRReadMask != 0ULL) {
      for (const auto &[Prev, PrevMask] : LastPRWriters) {
        if ((PrevMask & CurPRReadMask) == 0ULL)
          continue;
        if (ReadsWholePR || getWholePRWriteMask(*Nodes[Prev].MI) != 0ULL)
          addEdge(Prev, I, /*Latency=*/1, /*IsDataDep=*/true);
      }
    }

    // 2. Check writes against prior writers (WAW) and readers (WAR).
    if (CurWholePRWriteMask != 0ULL) {
      const bool IsModSched = IA64::isModSchedBranch(CurN.TSFlags);
      for (const auto &[Prev, PrevMask] : LastPRWriters) {
        if ((PrevMask & CurWholePRWriteMask) == 0ULL)
          continue;
        // Modulo-scheduled branches (br.ctop / br.wtop) allow same-group
        // non-whole-PR compares (e.g. `(p17) cmp.eq.unc p0, p16 = ...` feeding
        // `(p16) br.wtop`) via the 0-cycle cmp->br bypass, except writes to
        // p63 or prior whole-PR writers which require Latency = 1.
        const bool AllowZeroLat =
            IsModSched && (PrevMask & (1ULL << 63)) == 0ULL &&
            getWholePRWriteMask(*Nodes[Prev].MI) == 0ULL;
        addEdge(Prev, I, AllowZeroLat ? 0U : 1U, /*IsDataDep=*/true);
      }
      for (const auto &[Prev, PrevMask] : LastPRReaders) {
        if ((PrevMask & CurWholePRWriteMask) != 0ULL)
          addEdge(Prev, I, /*Latency=*/0, /*IsDataDep=*/true);
      }
      if (!isPredicatedNonUncond(MI) && !IsModSched) {
        const uint64_t KeepMask = ~CurWholePRWriteMask;
        for (auto &Entry : LastPRWriters)
          Entry.second &= KeepMask;
        llvm::erase_if(LastPRWriters,
                       [](const auto &E) { return E.second == 0ULL; });
        for (auto &Entry : LastPRReaders)
          Entry.second &= KeepMask;
        llvm::erase_if(LastPRReaders,
                       [](const auto &E) { return E.second == 0ULL; });
      }
      LastPRWriters.push_back({I, CurWholePRWriteMask});
    } else if (CurPRWriteMask != 0ULL) {
      for (const auto &[Prev, PrevMask] : LastPRWriters) {
        if (getWholePRWriteMask(*Nodes[Prev].MI) != 0ULL &&
            (PrevMask & CurPRWriteMask) != 0ULL)
          addEdge(Prev, I, /*Latency=*/1, /*IsDataDep=*/true);
      }
      for (const auto &[Prev, PrevMask] : LastPRReaders) {
        (void)PrevMask;
        if (Nodes[Prev].MI->getOpcode() == IA64::MOV_FROM_PR)
          addEdge(Prev, I, /*Latency=*/0, /*IsDataDep=*/true);
      }
      LastPRWriters.push_back({I, CurPRWriteMask});
    }

    // 3. Always record PR readers (including predicated whole-PR writers' QP).
    if (CurPRReadMask != 0ULL)
      LastPRReaders.push_back({I, CurPRReadMask});

    // AR.UNAT implicit tracking (st8.spill / ld8.fill / mov ar.unat).
    // Note: st8.spill carries an implicit-use of AR36 solely to preserve the
    // other 63 UNAT bits; architecturally multiple st8.spill ops can co-issue.
    bool WritesUNAT = isSt8SpillOpc(Opc);
    bool ReadsUNAT = isLd8FillOpc(Opc);
    if (!isSt8SpillOpc(Opc)) {
      for (const MachineOperand &MO : MI.operands()) {
        if (MO.isReg() && MO.getReg() == IA64::AR36) {
          if (MO.isDef())
            WritesUNAT = true;
          else if (!MO.isUndef())
            ReadsUNAT = true;
        }
      }
    }
    if (ReadsUNAT) {
      for (unsigned Prev : LastUNATWriters)
        addEdge(Prev, I, /*Latency=*/1, /*IsDataDep=*/true);
    }
    if (WritesUNAT) {
      for (unsigned Prev : LastUNATWriters) {
        unsigned Lat = (isSt8SpillOpc(Opc) &&
                        isSt8SpillOpc(Nodes[Prev].MI->getOpcode()))
                           ? 0U
                           : 1U;
        addEdge(Prev, I, Lat, /*IsDataDep=*/true);
      }
      for (unsigned Prev : LastUNATReaders)
        addEdge(Prev, I, /*Latency=*/0, /*IsDataDep=*/true);
      if (!isSt8SpillOpc(Opc))
        LastUNATWriters.clear();
      LastUNATWriters.push_back(I);
    }
    if (ReadsUNAT)
      LastUNATReaders.push_back(I);

    // AR.FPSR implicit tracking (fsetc / fclrf / fchkf / FP arith flags).
    bool WritesFPSRCtrl =
        (Opc == IA64::FSETC_S0 || Opc == IA64::FSETC_S1 ||
         Opc == IA64::FSETC_S2 || Opc == IA64::FSETC_S3);
    bool WritesFPSRFlags =
        (Opc == IA64::FCLRF_S0 || Opc == IA64::FCLRF_S1 ||
         Opc == IA64::FCLRF_S2 || Opc == IA64::FCLRF_S3 ||
         IA64::isFPArithFlagWriter(CurN.TSFlags));
    bool ReadsFPSRCtrl = IA64::isFPArithFlagWriter(CurN.TSFlags);
    bool ReadsFPSRFlags =
        (Opc == IA64::FCHKF_S0 || Opc == IA64::FCHKF_S1 ||
         Opc == IA64::FCHKF_S2 || Opc == IA64::FCHKF_S3);
    for (const MachineOperand &MO : MI.operands()) {
      if (MO.isReg() && MO.getReg() == IA64::AR40) {
        if (MO.isDef()) {
          WritesFPSRCtrl = true;
          WritesFPSRFlags = true;
        } else if (!MO.isUndef()) {
          ReadsFPSRCtrl = true;
          ReadsFPSRFlags = true;
        }
      }
    }
    if (ReadsFPSRCtrl) {
      for (unsigned Prev : LastFPSRCtrlWriters)
        addEdge(Prev, I, /*Latency=*/1, /*IsDataDep=*/true);
    }
    if (ReadsFPSRFlags) {
      for (unsigned Prev : LastFPSRFlagWriters)
        addEdge(Prev, I, /*Latency=*/1, /*IsDataDep=*/true);
    }
    if (WritesFPSRCtrl) {
      for (unsigned Prev : LastFPSRCtrlWriters)
        addEdge(Prev, I, /*Latency=*/1, /*IsDataDep=*/true);
      for (unsigned Prev : LastFPSRReaders)
        addEdge(Prev, I, /*Latency=*/0, /*IsDataDep=*/true);
      LastFPSRCtrlWriters.clear();
      LastFPSRCtrlWriters.push_back(I);
    }
    if (WritesFPSRFlags) {
      for (unsigned Prev : LastFPSRFlagWriters) {
        bool BothFPArith = IA64::isFPArithFlagWriter(CurN.TSFlags) &&
                           IA64::isFPArithFlagWriter(Nodes[Prev].TSFlags);
        if (!BothFPArith)
          addEdge(Prev, I, /*Latency=*/1, /*IsDataDep=*/true);
      }
      for (unsigned Prev : LastFPSRReaders)
        addEdge(Prev, I, /*Latency=*/0, /*IsDataDep=*/true);
      if (!IA64::isFPArithFlagWriter(CurN.TSFlags))
        LastFPSRFlagWriters.clear();
      LastFPSRFlagWriters.push_back(I);
    }
    if (ReadsFPSRCtrl || ReadsFPSRFlags)
      LastFPSRReaders.push_back(I);

    // CFM / RSE implicit serialization (alloc / call / ret / mod-sched / cover).
    // Multiple call/ret instructions in a multi-way .mbb/.bbb group are WAW:
    // NONE on CFM/RSE since the first taken branch ends the group.
    if (CurN.TouchesCFMRSE) {
      bool CurCallOrRet = (MI.isCall() || MI.isReturn());
      for (unsigned Prev : LastCFMWriters) {
        const MachineInstr &PrevMI = *Nodes[Prev].MI;
        bool BothCallOrRet =
            CurCallOrRet && (PrevMI.isCall() || PrevMI.isReturn());
        addEdge(Prev, I, BothCallOrRet ? 0U : 1U, /*IsDataDep=*/true);
      }
      LastCFMWriters.push_back(I);
    }

    // Update LastDefs / LastUses for MI's register operands.
    // Parallel compares (.or.andcm / .and / .or) are partial conditional
    // updates even when qp == p0, so preserve prior LastDefs entries.
    const bool CurIsPred =
        isPredicatedNonUncond(MI) ||
        IA64::getParallelCmpKind(CurN.TSFlags) != IA64::ParCmpNone;
    for (unsigned OpIdx = 0, E = MI.getNumOperands(); OpIdx < E; ++OpIdx) {
      const MachineOperand &MO = MI.getOperand(OpIdx);
      if (!MO.isReg() || !MO.getReg().isPhysical())
        continue;
      MCRegister Reg = MO.getReg().asMCReg();
      if (isConstantHardwiredReg(Reg))
        continue;
      if (MO.isDef()) {
        RegAccess DefA{I, OpIdx, Reg, MO.isImplicit()};
        for (MCRegUnit U : TRI.regunits(Reg)) {
          if (!CurIsPred) {
            const bool IsChkData =
                CurN.IsCheckLoad &&
                (OpIdx == 0 || (IA64::isLdfp(CurN.TSFlags) && OpIdx == 1));
            if (IsChkData) {
              // Keep any paired ALAT_Alloc (ld*.a / ld*.sa) in LastDefs so
              // downstream consumers still observe the true load latency (e.g.
              // 6 cycles for FP loads) alongside ld*.c's 0-cycle bypass.
              llvm::erase_if(LastDefs[U], [&](const RegAccess &A) {
                return Nodes[A.NodeIdx].ALAT != IA64::ALAT_Alloc;
              });
            } else {
              LastDefs[U].clear();
            }
            LastUses[U].clear();
          }
          LastDefs[U].push_back(DefA);
        }
      } else if (!MO.isUndef() || !MO.isImplicit()) {
        RegAccess UseA{I, OpIdx, Reg, MO.isImplicit()};
        for (MCRegUnit U : TRI.regunits(Reg))
          LastUses[U].push_back(UseA);
      }
    }
  }

  // 3. Memory & ALAT dependency edges.
  SmallVector<unsigned, 16> PrevStores;
  SmallVector<unsigned, 16> PrevLoads;
  SmallVector<unsigned, 8> PrevALATNonStore;
  unsigned LastOrderedMem = N;
  bool HasOrderedMem = false;

  auto isALATCheck = [](IA64::ALATKind K) {
    return K == IA64::ALAT_CheckClear || K == IA64::ALAT_CheckNC;
  };
  auto sharesALATTargetReg = [](const MachineInstr &A,
                                const MachineInstr &B) -> bool {
    auto collectRegs = [](const MachineInstr &MI,
                          SmallVectorImpl<MCRegister> &Out) {
      if (MI.getNumOperands() >= 1 && MI.getOperand(0).isReg() &&
          MI.getOperand(0).getReg().isPhysical())
        Out.push_back(MI.getOperand(0).getReg().asMCReg());
      if (IA64::isLdfp(MI.getDesc().TSFlags) && MI.getNumOperands() >= 2 &&
          MI.getOperand(1).isReg() && MI.getOperand(1).getReg().isPhysical())
        Out.push_back(MI.getOperand(1).getReg().asMCReg());
    };
    SmallVector<MCRegister, 2> RegsA, RegsB;
    collectRegs(A, RegsA);
    collectRegs(B, RegsB);
    for (MCRegister RA : RegsA)
      if (llvm::is_contained(RegsB, RA))
        return true;
    return false;
  };

  auto isInvariantPureLoad = [](const MachineInstr &LoadMI) -> bool {
    if (!LoadMI.mayLoad() || LoadMI.mayStore() || LoadMI.memoperands_empty())
      return false;
    for (const MachineMemOperand *MMO : LoadMI.memoperands()) {
      if (!MMO->isLoad() || MMO->isStore() || !MMO->isInvariant() ||
          !MMO->isUnordered() || MMO->isVolatile())
        return false;
    }
    return true;
  };

  for (unsigned I = 0; I < N; ++I) {
    const MachineInstr &MI = *Insts[I];
    const DAGNode &CurN = Nodes[I];
    const bool IsOrdered = isOrderedMemoryOp(MI, TII);
    const bool IsALATNonStore = isNonStoreALAT(CurN.ALAT);

    if (IsOrdered) {
      unsigned BarrierLat = MI.isCall() ? 0U : 1U;
      if (HasOrderedMem)
        addEdge(LastOrderedMem, I, BarrierLat, /*IsDataDep=*/false);
      for (unsigned S : PrevStores)
        addEdge(S, I, BarrierLat, /*IsDataDep=*/false);
      for (unsigned L : PrevLoads)
        addEdge(L, I, BarrierLat, /*IsDataDep=*/false);
      for (unsigned A : PrevALATNonStore)
        addEdge(A, I, BarrierLat, /*IsDataDep=*/false);
      PrevStores.clear();
      PrevLoads.clear();
      PrevALATNonStore.clear();
      LastOrderedMem = I;
      HasOrderedMem = true;
      continue;
    }

    if (IsALATNonStore) {
      if (HasOrderedMem)
        addEdge(LastOrderedMem, I, 1U, /*IsDataDep=*/false);
      const bool CurInvLoad = isInvariantPureLoad(MI);
      for (unsigned S : PrevStores) {
        if (canSuppressViaPPG(S, I))
          continue;
        if (CurN.ALAT == IA64::ALAT_Alloc) {
          if (!CurInvLoad && Insts[S]->mayAlias(BatchAA, MI, /*UseTBAA=*/true))
            addEdge(S, I, 1U, /*IsDataDep=*/false);
        } else {
          // Hardware ALAT RAW: st -> ld.c / chk.a / invala* always requires ;;.
          addEdge(S, I, 1U, /*IsDataDep=*/false);
        }
      }
      for (unsigned A : PrevALATNonStore) {
        if (canSuppressViaPPG(A, I))
          continue;
        // Independent ld.a / ld.c targeting distinct registers can co-issue in
        // the same cycle on Itanium 2+; serialize only same-register ALAT ops,
        // invala, or Itanium 1 Alloc->Check.
        if (Nodes[A].ALAT == IA64::ALAT_InvalAll ||
            CurN.ALAT == IA64::ALAT_InvalAll ||
            (STI.isItanium1() && Nodes[A].ALAT == IA64::ALAT_Alloc &&
             isALATCheck(CurN.ALAT)) ||
            sharesALATTargetReg(*Insts[A], MI))
          addEdge(A, I, 1U, /*IsDataDep=*/false);
      }
      PrevALATNonStore.push_back(I);
    }

    if (MI.mayStore()) {
      if (HasOrderedMem)
        addEdge(LastOrderedMem, I, 1U, /*IsDataDep=*/false);
      for (unsigned A : PrevALATNonStore) {
        if (A == I || canSuppressViaPPG(A, I))
          continue;
        if (Nodes[A].ALAT == IA64::ALAT_Alloc ||
            (STI.isItanium1() && isALATCheck(Nodes[A].ALAT)))
          addEdge(A, I, 1U, /*IsDataDep=*/false);
        else
          addEdge(A, I, 0U, /*IsDataDep=*/false);
      }
      for (unsigned S : PrevStores) {
        if (!canSuppressViaPPG(S, I) &&
            Insts[S]->mayAlias(BatchAA, MI, /*UseTBAA=*/true))
          // IA-64 executes stores within an instruction group in slot order
          // with zero architectural DV (SDM Vol. 3 Ch. 5).
          addEdge(S, I, /*Latency=*/0, /*IsDataDep=*/false);
      }
      for (unsigned L : PrevLoads) {
        if (!canSuppressViaPPG(L, I) && !isInvariantPureLoad(*Insts[L]) &&
            Insts[L]->mayAlias(BatchAA, MI, /*UseTBAA=*/true))
          addEdge(L, I, /*Latency=*/0, /*IsDataDep=*/false);
      }
      PrevStores.push_back(I);
    } else if (MI.mayLoad()) {
      if (HasOrderedMem)
        addEdge(LastOrderedMem, I, 1U, /*IsDataDep=*/false);
      if (!isInvariantPureLoad(MI)) {
        for (unsigned S : PrevStores) {
          if (!canSuppressViaPPG(S, I) &&
              Insts[S]->mayAlias(BatchAA, MI, /*UseTBAA=*/true)) {
            // Exact same-slot stack spill->reload gets a 1-cycle store-forward
            // separation; conservative may-alias st->ld executes legally in slot
            // order within the same cycle (SDM Vol. 3 Ch. 5).
            unsigned Lat = areSameStackObjectOverlap(*Insts[S], MI) ? 1U : 0U;
            addEdge(S, I, Lat, /*IsDataDep=*/false);
          }
        }
      }
      PrevLoads.push_back(I);
    }
  }

  // 4. Barrier, placement, and region-terminator ordering.
  for (unsigned I = 0; I < N; ++I) {
    const MachineInstr &MI = *Insts[I];
    const DAGNode &CurN = Nodes[I];

    if (isFullOrderBarrier(MI)) {
      unsigned PreLat =
          (CurN.StopBefore || CurN.IsMemFence || isSerializationOpc(MI.getOpcode()))
              ? 1U
              : 0U;
      unsigned PostLat =
          (CurN.StopAfter || CurN.IsMemFence || isSerializationOpc(MI.getOpcode()))
              ? 1U
              : 0U;
      for (unsigned J = 0; J < I; ++J)
        addEdge(J, I, PreLat, /*IsDataDep=*/false);
      for (unsigned J = I + 1; J < N; ++J)
        addEdge(I, J, PostLat, /*IsDataDep=*/false);
    }

    // SCRA prologue unwind invariants when FrameSetup ops interleave with entry
    // body instructions:
    //  1. Fixed-frame SP allocation (`adds r12 = -N, r12`) strictly precedes
    //     all FrameSetup CSR spill stores (`Latency = 1`).
    //  2. All FrameSetup ops complete strictly before any non-FrameSetup
    //     branch/call/return (SCRA §11.4.2.1: regular calls/branches must not
    //     execute inside `.prologue`), chk.s (whose cold recovery stub assumes
    //     a finished prologue), FrameDestroy epilogue op (so `.body` always
    //     opens before `.restore sp`), or trap.
    if (CurN.IsFrameSetup) {
      const bool DefinesR12 = MI.definesRegister(IA64::R12, &TRI);
      for (unsigned J = I + 1; J < N; ++J) {
        const DAGNode &LaterN = Nodes[J];
        if (DefinesR12 && LaterN.IsFrameSetup && Insts[J]->mayLoadOrStore())
          addEdge(I, J, /*Latency=*/1, /*IsDataDep=*/false);
        if (!LaterN.IsFrameSetup &&
            (LaterN.IsChkS || LaterN.IsFrameDestroy || LaterN.IsRealBranch ||
             Insts[J]->getDesc().isTrap()))
          addEdge(I, J, /*Latency=*/1, /*IsDataDep=*/false);
      }
    }

    // Never hoist any FrameDestroy epilogue op above an earlier branch/call.
    if (CurN.IsFrameDestroy) {
      for (unsigned J = 0; J < I; ++J) {
        if (Nodes[J].IsRealBranch)
          addEdge(J, I, /*Latency=*/1, /*IsDataDep=*/false);
      }
    }

    // FrameDestroy epilogue SP restore (.restore sp) must never be hoisted
    // above any preceding stack load/store, ordered op, or CSR fill because
    // IA-64 has no red zone below r12 and SCRA unwind descriptors rely on
    // .restore sp occurring after all frame memory accesses complete.
    // For fixed-frame `adds r12 = imm, r12`, ordinary unordered loads/stores
    // (including CSR fills and final stores) can co-issue in the same cycle
    // via a 0-cycle ordering edge that forces them into strictly earlier slots
    // than `.restore sp` (WAR on r12 is WAR: NONE, synchronous faults suppress
    // later slots, and SCRA records the exact `.restore sp` slot). Ordered
    // memory ops, barriers, and variable-frame SP restores keep Latency = 1.
    if (CurN.IsFrameDestroy && MI.definesRegister(IA64::R12, &TRI)) {
      const bool FixedSpRestore = isFixedFrameSpRestore(MI);
      for (unsigned J = 0; J < I; ++J) {
        const MachineInstr &PrevMI = *Insts[J];
        if (Nodes[J].IsChkS) {
          // A front-loaded chk.s executes before `.restore sp` (on NaT it traps
          // while SP is still intact and resumes at Bundle 0); keep a 0-cycle
          // ordering edge so chk.s strictly precedes `.restore sp` in slot
          // order.
          addEdge(J, I, /*Latency=*/0, /*IsDataDep=*/false);
        } else if (isOrderedMemoryOp(PrevMI, TII) ||
                   isFullOrderBarrier(PrevMI)) {
          addEdge(J, I, /*Latency=*/1, /*IsDataDep=*/false);
        } else if (PrevMI.mayLoadOrStore()) {
          addEdge(J, I, FixedSpRestore ? 0U : 1U, /*IsDataDep=*/false);
        }
      }
    }

    // Region-ending branch/call/return/terminator must never execute in a cycle
    // earlier than any preceding instruction in the region.
    if (isRegionTerminatingOp(MI)) {
      for (unsigned J = 0; J < I; ++J)
        addEdge(J, I, /*Latency=*/0, /*IsDataDep=*/false);
    }
  }

  computeHeights();
}

void RegionDAG::computeHeights() {
  for (int I = static_cast<int>(Nodes.size()) - 1; I >= 0; --I) {
    DAGNode &Node = Nodes[I];
    unsigned H = Node.SchedLatency;
    bool FeedsBr = Node.IsRealBranch;
    bool IsIndBrTgtMov = false;
    unsigned BTH = 0;
    const bool IsNonRetMovToBR =
        Node.IsMovToBR && !isMovRetToBROpc(Node.MI->getOpcode());
    for (const DAGNode::Edge &E : Node.Succs) {
      const DAGNode &SuccN = Nodes[E.Succ];
      unsigned CandH = SuccN.Height + E.Latency;
      if (CandH > H)
        H = CandH;
      if (E.IsDataDep && SuccN.FeedsBranch)
        FeedsBr = true;
      if (E.IsDataDep && E.Latency == 0 && IsNonRetMovToBR &&
          isIndirectBranchOrCall(*SuccN.MI)) {
        IsIndBrTgtMov = true;
        // Model Itanium 2 / Montecito / Poulson 6-cycle B-unit target-resteer
        // lead time as a scheduling priority boost without distorting true
        // architectural Node.Height (used for RemainingCrit / stall bounds).
        BTH = std::max(BTH, SuccN.Height + 6U);
      }
      if (E.IsDataDep && !Node.IsRealBranch && !Node.IsFrameSetup &&
          SuccN.BTargetHeight > 0) {
        BTH = std::max(BTH, SuccN.BTargetHeight + E.Latency);
      }
    }
    Node.Height = H;
    Node.FeedsBranch = FeedsBr;
    Node.IsIndirectBrTargetMov = IsIndBrTgtMov;
    Node.BTargetHeight = BTH;
  }
}

//===----------------------------------------------------------------------===//
// 2-Bundle 6-Wide Dispersal & Template Automaton
//===----------------------------------------------------------------------===//

struct CyclePlan {
  unsigned NumBundles = 0;
  uint8_t Templates[MaxCycleBundles] = {0x09, 0x09};
  unsigned NumSlots[MaxCycleBundles] = {3, 3};
  // Index into CycleOps (0..K-1), or -1 for canonical NOP.
  int8_t SlotOpIdx[MaxCycleBundles][3] = {{-1, -1, -1}, {-1, -1, -1}};
  int Score = std::numeric_limits<int>::min();
};

/// Return true if every chk.s in \p Plan resides in Bundle 0 (with no mid-stop)
/// and precedes every non-NOP, non-chk.s real instruction in slot order,
/// enabling Resume-at-Bundle-0 cold recovery with zero tail-op replay.
/// When \p OutEmitsPreLabel is non-null, sets it to true iff IA64AsmPrinter
/// emits `$Lchk_res:` BEFORE Bundle 0 (rather than after a standalone 1-chk.s
/// bundle with zero post-chk.s ops), matching IA64AsmPrinter::UseResumeAtBundle0
/// 1:1.
bool isFrontLoadedChkSPlan(ArrayRef<const DAGNode *> Ops, const CyclePlan &Plan,
                           bool StartsWithFusedBundle = false,
                           bool *OutEmitsPreLabel = nullptr) {
  if (OutEmitsPreLabel)
    *OutEmitsPreLabel = false;
  if (StartsWithFusedBundle || Plan.NumBundles == 0)
    return false;
  const IA64::TemplateInfo &TI0 = IA64::getTemplateInfo(Plan.Templates[0]);
  if (TI0.MidStopSlot >= 0)
    return false;
  unsigned ChkCount = 0;
  bool SawNonChkReal = false;
  bool HasPostChkReal = false;
  for (unsigned B = 0; B < Plan.NumBundles; ++B) {
    for (unsigned S = 0; S < Plan.NumSlots[B]; ++S) {
      int8_t Idx = Plan.SlotOpIdx[B][S];
      if (Idx < 0)
        continue;
      if (Ops[Idx]->IsChkS) {
        if (B > 0 || SawNonChkReal)
          return false;
        ++ChkCount;
      } else if (!IA64::isNopOrHint(Ops[Idx]->TSFlags)) {
        SawNonChkReal = true;
        if (ChkCount > 0)
          HasPostChkReal = true;
      }
    }
  }
  if (ChkCount == 0)
    return false;
  if (OutEmitsPreLabel)
    *OutEmitsPreLabel = (ChkCount > 1 || HasPostChkReal || Plan.NumBundles > 1);
  return true;
}

bool emitsPreCycleChkResumeLabel(ArrayRef<const DAGNode *> Ops,
                                 const CyclePlan &Plan,
                                 bool StartsWithFusedBundle = false) {
  bool EmitsPreLabel = false;
  isFrontLoadedChkSPlan(Ops, Plan, StartsWithFusedBundle, &EmitsPreLabel);
  return EmitsPreLabel;
}

// Base (even) non-mid-stop templates for single-cycle packing (including
// multi-way branch templates .mbb and .bbb).
// Priority order comes from TableGen IA64TemplateTable.
constexpr uint8_t BaseNormalTemplates[] = {
    0x08, // .mmi (Priority 1)
    0x00, // .mii (Priority 2)
    0x0C, // .mfi (Priority 3)
    0x0E, // .mmf (Priority 4)
    0x10, // .mib (Priority 5)
    0x18, // .mmb (Priority 5)
    0x1C, // .mfb (Priority 6)
    0x12, // .mbb (Priority 7)
    0x16, // .bbb (Priority 8)
    0x04, // .mlx (Priority 9)
};

unsigned countTemplateUnit(uint8_t BaseT, IA64::UnitKind U) {
  const IA64::TemplateInfo &TI = IA64::getTemplateInfo(BaseT);
  if (TI.SlotUnits[1] == IA64::UnitL)
    return (U == IA64::UnitM || U == IA64::UnitX) ? 1U : 0U;
  unsigned Cnt = 0;
  for (unsigned S = 0; S < 3; ++S)
    if (TI.SlotUnits[S] == U)
      ++Cnt;
  return Cnt;
}

bool templateHasUnit(uint8_t BaseT, IA64::UnitKind U) {
  return countTemplateUnit(BaseT, U) > 0;
}

bool fitsCycleDispersal(ArrayRef<const DAGNode *> Ops, const CyclePlan &Plan,
                        const DispersalLimits &Limits,
                        bool Bundle0PostMidStop = false) {
  if (Plan.NumBundles == 0 || Plan.NumBundles > Limits.MaxBundlesPerCycle)
    return false;

  unsigned TemplateM = 0;
  unsigned TemplateI = 0;
  unsigned TrueM = 0;
  unsigned IntLoad = 0;
  unsigned Store = 0;
  unsigned TrueI = 0;
  unsigned SteerableAInI = 0;
  unsigned UsedMMALU = 0;
  unsigned TotalALU = 0;
  unsigned UsedF = 0;
  unsigned UsedB = 0;
  unsigned UsedM0Only = 0;
  unsigned UsedI0Only = 0;
  unsigned UsedB0Only = 0;

  auto accountSlotClass = [&](const DAGNode *N) {
    if (!N)
      return;
    switch (N->SlotCls) {
    case IA64::SlotM0Only:
      // On Itanium 2+, chk.s.m / chk.s (FP) execute on any M-port (M0..M3);
      // only Itanium 1 restricts them to M0.
      if (!N->IsChkS || !Limits.DynamicAToM)
        ++UsedM0Only;
      break;
    case IA64::SlotI0Only:
      // On Itanium 2+, chk.s.i executes on any I-port (I0..I1); only Itanium 1
      // restricts it to I0.
      if (!N->IsChkS || !Limits.DynamicAToM)
        ++UsedI0Only;
      break;
    case IA64::SlotB0Only:
      // Real branch/call/ret ops execute across B0..B2 on Itanium 2/Poulson;
      // only B-unit system instructions (rfi/bsw/clrrrb/epc) are B0-only.
      if (!N->IsRealBranch || N->MI->getOpcode() == IA64::RFI)
        ++UsedB0Only;
      break;
    default:
      break;
    }
  };

  for (unsigned B = 0; B < Plan.NumBundles; ++B) {
    const IA64::TemplateInfo &TI = IA64::getTemplateInfo(Plan.Templates[B]);
    const bool IsMLX = (TI.SlotUnits[1] == IA64::UnitL);

    if (IsMLX) {
      ++TemplateM;
      if (int8_t Idx0 = Plan.SlotOpIdx[B][0]; Idx0 >= 0) {
        const DAGNode *N = Ops[Idx0];
        accountSlotClass(N);
        if (N->Unit == IA64::UnitM ||
            (N->IsChkS && N->Unit == IA64::UnitA)) {
          ++TrueM;
          if (N->IsChkS && N->Unit == IA64::UnitA && !Limits.DynamicAToM)
            ++UsedM0Only;
          if (N->IsIntLoad)
            ++IntLoad;
          if (N->IsStore)
            ++Store;
        }
        if (N->Unit == IA64::UnitM || N->Unit == IA64::UnitA)
          ++TotalALU;
        if (N->IsA9MMALU)
          ++UsedMMALU;
      }
      if (int8_t Idx1 = Plan.SlotOpIdx[B][1]; Idx1 >= 0) {
        const DAGNode *N = Ops[Idx1];
        accountSlotClass(N);
        if (N->IsRealBranch) {
          ++UsedB;
        } else {
          ++TemplateI;
          ++TrueI;
          ++TotalALU;
        }
      }
      continue;
    }

    // Determine active slot range for this cycle within Bundle B:
    //  - Bundle 0 starting after a mid-bundle stop uses [MidStopSlot+1 .. 3).
    //  - A trailing bundle ending at a mid-bundle stop uses [0 .. MidStopSlot+1).
    unsigned SlotBegin = 0;
    unsigned SlotEnd = 3;
    if (B == 0 && Bundle0PostMidStop && TI.MidStopSlot >= 0) {
      SlotBegin = static_cast<unsigned>(TI.MidStopSlot + 1);
    } else if (TI.MidStopSlot >= 0) {
      SlotEnd = static_cast<unsigned>(TI.MidStopSlot + 1);
    }

    for (unsigned S = SlotBegin; S < SlotEnd; ++S) {
      IA64::UnitKind SU = TI.SlotUnits[S];
      int8_t Idx = Plan.SlotOpIdx[B][S];
      const DAGNode *N = (Idx >= 0) ? Ops[Idx] : nullptr;
      accountSlotClass(N);

      switch (SU) {
      case IA64::UnitM:
        ++TemplateM;
        if (N) {
          if (N->Unit == IA64::UnitM ||
              (N->IsChkS && N->Unit == IA64::UnitA)) {
            ++TrueM;
            if (N->IsChkS && N->Unit == IA64::UnitA && !Limits.DynamicAToM)
              ++UsedM0Only;
            if (N->IsIntLoad)
              ++IntLoad;
            if (N->IsStore)
              ++Store;
          }
          if (N->IsA9MMALU)
            ++UsedMMALU;
          ++TotalALU;
        }
        break;
      case IA64::UnitI:
        ++TemplateI;
        if (N) {
          if (N->Unit == IA64::UnitI ||
              (N->IsChkS && N->Unit == IA64::UnitA)) {
            ++TrueI;
            if (N->IsChkS && N->Unit == IA64::UnitA && !Limits.DynamicAToM)
              ++UsedI0Only;
          } else if (N->Unit == IA64::UnitA) {
            ++SteerableAInI;
          }
          if (N->IsA9MMALU)
            ++UsedMMALU;
          ++TotalALU;
        }
        break;
      case IA64::UnitF:
        if (N)
          ++UsedF;
        break;
      case IA64::UnitB:
        if (N)
          ++UsedB;
        break;
      default:
        break;
      }
    }
  }

  if (TrueM > Limits.MaxTrueM || IntLoad > Limits.MaxMLoad ||
      Store > Limits.MaxMStore)
    return false;
  if (TrueI > Limits.MaxTrueI || TotalALU > Limits.MaxALU)
    return false;
  if (UsedF > Limits.MaxF || UsedB > Limits.MaxB)
    return false;
  if (UsedM0Only > 1 || UsedI0Only > 1 || UsedB0Only > 1)
    return false;

  if (!Limits.DynamicAToM) {
    // Itanium 1 (Merced): strict 2M + 2I template slot dispersal.
    if (TemplateM > Limits.MaxM || TemplateI > Limits.MaxI)
      return false;
  } else if (Limits.PreferMMALUInI) {
    // Poulson (Itanium 9500): A9 MM-ALU shares the 4 I+A ports (I0,I1,A0,A1)
    // with TrueI ops and cannot execute on M0/M1.
    if (TrueI + UsedMMALU > 4)
      return false;
  } else {
    // Itanium 2 / Montecito / Tukwila (Doc. 251110 §3.4.3): up to 4M + 2I
    // template slots, plus dynamic A->M steering when an A-unit op in an I-slot
    // can overflow onto a free M2/M3 port.
    if (TemplateM > Limits.MaxM)
      return false;
    if (TemplateI > Limits.MaxI) {
      unsigned ExcessI = TemplateI - Limits.MaxI;
      unsigned FreeM = Limits.MaxM - TemplateM;
      if (ExcessI > SteerableAInI || ExcessI > FreeM)
        return false;
    }
  }

  return true;
}

int scoreCyclePlan(ArrayRef<const DAGNode *> Ops, const CyclePlan &Plan,
                   const DispersalLimits &Limits) {
  int Score = 0;

  // Strongly prefer 1 bundle over 2 bundles whenever the ops fit cleanly.
  if (Plan.NumBundles == 1)
    Score += 4000;

  unsigned RealF = 0;
  unsigned RealB = 0;
  for (const DAGNode *N : Ops) {
    if (N->Unit == IA64::UnitF)
      ++RealF;
    if (N->IsRealBranch)
      ++RealB;
  }

  for (unsigned B = 0; B < Plan.NumBundles; ++B) {
    const uint8_t BaseT = Plan.Templates[B] & 0xFE;
    const IA64::TemplateInfo &TI = IA64::getTemplateInfo(BaseT);
    const bool IsMLX = (TI.SlotUnits[1] == IA64::UnitL);

    // TableGen IA64TemplateTable canonical priority.
    if (const IA64::TemplateTableEntry *TE = IA64::lookupTemplateEntry(BaseT))
      Score += (16 - static_cast<int>(TE->Priority)) * 8;

    // Microarchitecture template preference tie-breakers.
    if (BaseT == 0x08) // .mmi
      Score += Limits.DynamicAToM ? 40 : 10;
    else if (BaseT == 0x00) // .mii
      Score += Limits.DynamicAToM ? 20 : 35;
    else if (BaseT == 0x18 && Limits.DynamicAToM) // .mmb saves scarce I-port
      Score += 15;

    // Penalize synthetic nop.f (used only as Itanium 1 2M+2I fallback).
    if (!IsMLX && templateHasUnit(BaseT, IA64::UnitF) && RealF == 0)
      Score -= 500;
    if (!IsMLX && templateHasUnit(BaseT, IA64::UnitB) && RealB == 0)
      Score -= 400;

    // Poulson: prefer A9 MM-ALU instructions in I-slots over M-slots.
    if (Limits.PreferMMALUInI && !IsMLX) {
      for (unsigned S = 0; S < 3; ++S) {
        int8_t Idx = Plan.SlotOpIdx[B][S];
        if (Idx >= 0 && Ops[Idx]->IsA9MMALU && TI.SlotUnits[S] == IA64::UnitI)
          Score += 60;
      }
    }

    // Prefer lower slots for non-B instructions so NOPs trail cleanly.
    // Front-loaded chk.s in Bundle 0 enables zero-tail Resume-at-Bundle-0
    // recovery; prefer lower slots for chk.s as well (and keep I-slot routing
    // preference for non-front-loaded dual-unit chk.s).
    if (!IsMLX) {
      for (unsigned S = 0; S < 3; ++S) {
        int8_t Idx = Plan.SlotOpIdx[B][S];
        if (Idx >= 0) {
          if (Ops[Idx]->Unit == IA64::UnitB) {
            Score += static_cast<int>(S) * 4;
          } else if (Ops[Idx]->IsChkS) {
            Score -= static_cast<int>(S) * 2;
            if (Ops[Idx]->Unit == IA64::UnitA && TI.SlotUnits[S] == IA64::UnitI)
              Score += 15;
          } else {
            Score -= static_cast<int>(S) * 2;
          }
        }
      }
    }
  }

  // Reward front-loaded Bundle-0 chk.s placement (Resume-at-Bundle-0 recovery
  // eliminates all cold tail-op replay while keeping 1-bundle +4000 dominant).
  if (isFrontLoadedChkSPlan(Ops, Plan))
    Score += 250;

  // Mid-bundle stop fusion synergy: when a 2-bundle cycle ends with a sparse
  // Bundle 1 (1 or 2 non-branch ops), prefer placing an M/A op in Slot 0 (or
  // M/A + I/A in Slots 0..1) so Bundle 1 fuses cleanly via .m;mi or .mi;i with
  // the subsequent cycle.
  if (Plan.NumBundles == 2) {
    const uint8_t TailBase = Plan.Templates[1] & 0xFE;
    const IA64::TemplateInfo &TailTI = IA64::getTemplateInfo(TailBase);
    if (TailTI.SlotUnits[1] != IA64::UnitL && TailTI.MidStopSlot < 0) {
      SmallVector<const DAGNode *, 3> TailOps;
      for (unsigned S = 0; S < 3; ++S)
        if (int8_t Idx = Plan.SlotOpIdx[1][S]; Idx >= 0)
          TailOps.push_back(Ops[Idx]);
      if (TailOps.size() == 1 && !TailOps[0]->IsRealBranch &&
          !TailOps[0]->MustCloseCycle &&
          IA64::unitFitsSlot(TailOps[0]->Unit, IA64::UnitM)) {
        Score += 30;
      } else if (TailOps.size() == 2 && !Limits.AvoidEvenMII &&
                 !TailOps[0]->IsRealBranch && !TailOps[1]->IsRealBranch &&
                 !TailOps[0]->MustCloseCycle && !TailOps[1]->MustCloseCycle &&
                 IA64::unitFitsSlot(TailOps[0]->Unit, IA64::UnitM) &&
                 IA64::unitFitsSlot(TailOps[1]->Unit, IA64::UnitI)) {
        Score += 15;
      }
    }
  }

  return Score;
}

// Backtracking exact slot matcher for a fixed 1- or 2-bundle template sequence.
bool tryMatchTemplateSequence(ArrayRef<const DAGNode *> Ops,
                              const std::array<uint8_t, MaxCycleOps> &PredMask,
                              unsigned NumBundles,
                              const uint8_t (&BaseTemplates)[MaxCycleBundles],
                              const DispersalLimits &Limits, CyclePlan &Out,
                              bool RequireFrontLoadedChkS = false) {
  const unsigned K = static_cast<unsigned>(Ops.size());
  assert(K >= 1 && K <= MaxCycleOps);

  struct FlatSlot {
    uint8_t BundleIdx;
    uint8_t SlotInBundle;
    IA64::UnitKind Unit;
    bool IsMLXSlot;
    bool IsMidStopMOnly; // Slot 0 of 0x0A (.m;mi) for M-unit PlaceLast
    bool IsAfterMidStop; // Slots 1..2 of 0x0A must remain NOP
  };

  FlatSlot Slots[6];
  unsigned TotalSlots = 0;
  unsigned AvailM = 0, AvailI = 0, AvailF = 0, AvailB = 0, AvailX = 0;

  for (unsigned B = 0; B < NumBundles; ++B) {
    const IA64::TemplateInfo &TI = IA64::getTemplateInfo(BaseTemplates[B]);
    const bool IsMLX = (TI.SlotUnits[1] == IA64::UnitL);
    if (IsMLX) {
      Slots[TotalSlots++] = {static_cast<uint8_t>(B), 0, IA64::UnitM, true,
                             false, false};
      Slots[TotalSlots++] = {static_cast<uint8_t>(B), 1, IA64::UnitX, true,
                             false, false};
      ++AvailM;
      ++AvailX;
    } else if (TI.MidStopSlot == 0) {
      // Architectural .m;mi bundle dedicated to a PlaceLast M-unit op in Slot 0.
      Slots[TotalSlots++] = {static_cast<uint8_t>(B), 0, IA64::UnitM, false,
                             true, false};
      Slots[TotalSlots++] = {static_cast<uint8_t>(B), 1, IA64::UnitM, false,
                             false, true};
      Slots[TotalSlots++] = {static_cast<uint8_t>(B), 2, IA64::UnitI, false,
                             false, true};
      ++AvailM;
    } else {
      for (unsigned S = 0; S < 3; ++S) {
        IA64::UnitKind U = TI.SlotUnits[S];
        Slots[TotalSlots++] = {static_cast<uint8_t>(B), static_cast<uint8_t>(S),
                               U, false, false, false};
        if (U == IA64::UnitM)
          ++AvailM;
        else if (U == IA64::UnitI)
          ++AvailI;
        else if (U == IA64::UnitF)
          ++AvailF;
        else if (U == IA64::UnitB)
          ++AvailB;
      }
    }
  }

  // O(1) unit capacity pre-check before backtracking.
  unsigned NeedTrueM = 0, NeedTrueI = 0, NeedA = 0, NeedF = 0, NeedB = 0,
           NeedX = 0;
  for (const DAGNode *N : Ops) {
    switch (N->Unit) {
    case IA64::UnitM:
      ++NeedTrueM;
      break;
    case IA64::UnitI:
      ++NeedTrueI;
      break;
    case IA64::UnitA:
      ++NeedA;
      break;
    case IA64::UnitF:
      ++NeedF;
      break;
    case IA64::UnitB:
      ++NeedB;
      break;
    case IA64::UnitX:
      ++NeedX;
      break;
    default:
      return false;
    }
  }

  if (NeedTrueM > AvailM || NeedTrueI > AvailI ||
      (NeedTrueM + NeedTrueI + NeedA) > (AvailM + AvailI) ||
      NeedF > AvailF || NeedB > AvailB || NeedX > AvailX)
    return false;

  // Count active (non-after-mid-stop) slots available for placing ops.
  unsigned ActiveSlots = 0;
  for (unsigned S = 0; S < TotalSlots; ++S)
    if (!Slots[S].IsAfterMidStop)
      ++ActiveSlots;
  if (K > ActiveSlots)
    return false;

  // Setup target CyclePlan skeleton.
  CyclePlan Trial;
  Trial.NumBundles = NumBundles;
  for (unsigned B = 0; B < NumBundles; ++B) {
    bool IsLastBundle = (B + 1 == NumBundles);
    Trial.Templates[B] =
        static_cast<uint8_t>(BaseTemplates[B] | (IsLastBundle ? 1U : 0U));
    const IA64::TemplateInfo &TI = IA64::getTemplateInfo(BaseTemplates[B]);
    Trial.NumSlots[B] = (TI.SlotUnits[1] == IA64::UnitL) ? 2U : 3U;
    Trial.SlotOpIdx[B][0] = -1;
    Trial.SlotOpIdx[B][1] = -1;
    Trial.SlotOpIdx[B][2] = -1;
  }

  // Determine whether an op is strictly required to occupy the final active
  // slot or a specific slot.
  const unsigned LastBundleIdx = NumBundles - 1;
  const unsigned LastActiveSlot = ActiveSlots - 1;
  const uint8_t AllOpsMask = static_cast<uint8_t>((1U << K) - 1U);
  uint8_t ChkMask = 0;
  for (unsigned I = 0; I < K; ++I)
    if (Ops[I]->IsChkS)
      ChkMask |= static_cast<uint8_t>(1U << I);
  const uint8_t NonChkMask = static_cast<uint8_t>(AllOpsMask & ~ChkMask);
  if (RequireFrontLoadedChkS && ChkMask != 0 &&
      IA64::getTemplateInfo(BaseTemplates[0]).MidStopSlot >= 0)
    return false;

  auto opFitsFlatSlot = [&](unsigned OpIdx, unsigned FlatIdx,
                            uint8_t AssignedMask) -> bool {
    const DAGNode *N = Ops[OpIdx];
    const FlatSlot &FS = Slots[FlatIdx];
    if (FS.IsAfterMidStop)
      return false;
    if (!IA64::unitFitsSlot(N->Unit, FS.Unit))
      return false;
    if (RequireFrontLoadedChkS && ChkMask != 0) {
      if (N->IsChkS) {
        if (FS.BundleIdx != 0 || (AssignedMask & NonChkMask) != 0)
          return false;
      } else if ((ChkMask & ~AssignedMask) != 0) {
        return false;
      }
    }
    if (N->MustBeFirst && FlatIdx != 0)
      return false;
    if (N->MustBeSlot2 && (FS.IsMLXSlot || FS.SlotInBundle != 2 ||
                           FS.BundleIdx != LastBundleIdx))
      return false;
    if (N->IsRealBranch && FS.BundleIdx != LastBundleIdx)
      return false;
    if (N->MustBeLast) {
      // Must be the very last real instruction placed in the cycle.
      if ((AssignedMask | static_cast<uint8_t>(1U << OpIdx)) != AllOpsMask)
        return false;
      if (N->Unit == IA64::UnitM) {
        if (!FS.IsMidStopMOnly || FS.BundleIdx != LastBundleIdx)
          return false;
      } else if (N->Unit == IA64::UnitX) {
        if (!FS.IsMLXSlot || FS.SlotInBundle != 1 ||
            FS.BundleIdx != LastBundleIdx)
          return false;
      } else {
        if (FS.IsMLXSlot || FS.SlotInBundle != 2 ||
            FS.BundleIdx != LastBundleIdx)
          return false;
      }
    }
    if (FS.IsMidStopMOnly && (!N->MustBeLast || N->Unit != IA64::UnitM))
      return false;
    return true;
  };

  auto dfs = [&](auto &&Self, unsigned FlatIdx, uint8_t AssignedMask,
                 unsigned PlacedCount) -> bool {
    if (PlacedCount == K)
      return fitsCycleDispersal(Ops, Trial, Limits);
    if (FlatIdx >= ActiveSlots)
      return false;

    unsigned RemainingSlots = ActiveSlots - FlatIdx;
    unsigned RemainingOps = K - PlacedCount;
    if (RemainingOps > RemainingSlots)
      return false;

    const FlatSlot &FS = Slots[FlatIdx];

    // Collect candidate unplaced ops whose intra-cycle predecessors are placed.
    SmallVector<unsigned, MaxCycleOps> Cands;
    for (unsigned I = 0; I < K; ++I) {
      if (AssignedMask & (1U << I))
        continue;
      if ((PredMask[I] & ~AssignedMask) != 0)
        continue;
      if (!opFitsFlatSlot(I, FlatIdx, AssignedMask))
        continue;
      Cands.push_back(I);
    }

    // Order candidates to find a dispersal-valid assignment immediately:
    //  1. MustBeFirst at slot 0
    //  2. On Poulson, prefer A9 MM-ALU in I-slots and non-MM-ALU in M-slots
    //  3. Strict unit match (UnitM in M, UnitI in I) before flexible UnitA
    //     (unless DynamicAToM with I-slot overflow prefers UnitA in I)
    //  4. Non-branch before branch unless this is the final active slot
    std::stable_sort(Cands.begin(), Cands.end(), [&](unsigned A, unsigned B) {
      const DAGNode *NA = Ops[A];
      const DAGNode *NB = Ops[B];
      if (NA->MustBeFirst != NB->MustBeFirst)
        return NA->MustBeFirst;
      if (NA->IsChkS != NB->IsChkS)
        return NA->IsChkS;
      if (Limits.PreferMMALUInI && FS.Unit == IA64::UnitI &&
          NA->IsA9MMALU != NB->IsA9MMALU)
        return NA->IsA9MMALU;
      if (Limits.PreferMMALUInI && FS.Unit == IA64::UnitM &&
          NA->IsA9MMALU != NB->IsA9MMALU)
        return !NA->IsA9MMALU;
      bool ExactA = (NA->Unit == FS.Unit);
      bool ExactB = (NB->Unit == FS.Unit);
      if (ExactA != ExactB)
        return ExactA;
      // Prefer SlotI0Only ops for the first I-slot in multi-I cycles to avoid
      // Itanium 2 I0-only dispersal splits.
      if (FS.Unit == IA64::UnitI &&
          (NA->SlotCls == IA64::SlotI0Only) !=
              (NB->SlotCls == IA64::SlotI0Only))
        return NA->SlotCls == IA64::SlotI0Only;
      if (FlatIdx != LastActiveSlot && NA->IsRealBranch != NB->IsRealBranch)
        return !NA->IsRealBranch;
      return A < B;
    });

    // Try placing a candidate instruction in this slot.
    for (unsigned OpIdx : Cands) {
      Trial.SlotOpIdx[FS.BundleIdx][FS.SlotInBundle] =
          static_cast<int8_t>(OpIdx);
      if (Self(Self, FlatIdx + 1,
               static_cast<uint8_t>(AssignedMask | (1U << OpIdx)),
               PlacedCount + 1))
        return true;
      Trial.SlotOpIdx[FS.BundleIdx][FS.SlotInBundle] = -1;
    }

    // Try leaving this slot as a NOP (if enough slots remain and slot 0 is not
    // required by a MustBeFirst op).
    if (RemainingOps < RemainingSlots && !FS.IsMidStopMOnly) {
      bool NeedFirstHere = false;
      if (FlatIdx == 0) {
        for (unsigned I = 0; I < K; ++I)
          if (!(AssignedMask & (1U << I)) && Ops[I]->MustBeFirst)
            NeedFirstHere = true;
      }
      if (!NeedFirstHere) {
        if (Self(Self, FlatIdx + 1, AssignedMask, PlacedCount))
          return true;
      }
    }

    return false;
  };

  if (!dfs(dfs, 0, 0, 0))
    return false;

  Trial.Score = scoreCyclePlan(Ops, Trial, Limits);
  Out = Trial;
  return true;
}

bool tryAssignTwoBundleTemplates(
    ArrayRef<const DAGNode *> Ops,
    const std::array<uint8_t, MaxCycleOps> &PredMask,
    const DispersalLimits &Limits, CyclePlan &BestPlan,
    bool AllowTwoBundles = true, bool AllowMultiBranch = true,
    bool RequireFrontLoadedChkS = false) {
  const unsigned K = static_cast<unsigned>(Ops.size());
  if (K == 0 || K > MaxCycleOps)
    return false;

  unsigned NumF = 0, NumB = 0, NumX = 0, NumTrueM = 0, NumTrueI = 0,
           NumIntLd = 0, NumSt = 0, NumMMALU = 0;
  bool HasPlaceLastM = false;
  for (const DAGNode *N : Ops) {
    if (N->Unit == IA64::UnitF)
      ++NumF;
    if (N->Unit == IA64::UnitB)
      ++NumB;
    if (N->Unit == IA64::UnitX)
      ++NumX;
    if (N->Unit == IA64::UnitM) {
      ++NumTrueM;
      if (N->IsIntLoad)
        ++NumIntLd;
      if (N->IsStore)
        ++NumSt;
      if (N->MustBeLast)
        HasPlaceLastM = true;
    }
    if (N->Unit == IA64::UnitI)
      ++NumTrueI;
    if (N->IsA9MMALU)
      ++NumMMALU;
  }

  // Hard 6-slot (<= 2-bundle) cap; up to Limits.MaxB (3) compatible branches.
  const unsigned MaxBAllowed = AllowMultiBranch ? Limits.MaxB : 1U;
  if (K + NumX > 6 || NumX > MaxCycleBundles)
    return false;
  if (NumB > MaxBAllowed || NumF > Limits.MaxF)
    return false;
  if (NumTrueM > Limits.MaxTrueM || NumIntLd > Limits.MaxMLoad ||
      NumSt > Limits.MaxMStore || NumTrueI > Limits.MaxTrueI)
    return false;
  if (Limits.PreferMMALUInI && (NumTrueI + NumMMALU > 4))
    return false;

  // Build filtered candidate template lists for bundle 0 and the final bundle.
  auto collectCandidates = [&](bool IsLastBundle, bool AllowIt1SyntheticF,
                               SmallVectorImpl<uint8_t> &OutTmpls) {
    if (IsLastBundle && HasPlaceLastM) {
      OutTmpls.push_back(0x0A); // .m;mi (mandatory for PlaceLast M-unit)
      return;
    }
    for (uint8_t BaseT : BaseNormalTemplates) {
      if (BaseT == 0x04 && NumX == 0)
        continue;
      unsigned BSlots = countTemplateUnit(BaseT, IA64::UnitB);
      if (!IsLastBundle && BSlots > 0)
        continue; // Never place a B-template in Bundle 0 of a 2-bundle cycle.
      if (BSlots > 0 && NumB == 0)
        continue;
      if (BaseT == 0x12 && NumB < 2) // .mbb only for >= 2 branches
        continue;
      if (BaseT == 0x16 && NumB < 3) // .bbb only for 3 branches
        continue;
      if (templateHasUnit(BaseT, IA64::UnitF) && NumF == 0) {
        if (!AllowIt1SyntheticF || BaseT != 0x0C) // Only .mfi on Itanium 1
          continue;
      }
      OutTmpls.push_back(BaseT);
    }
  };

  bool Found = false;
  auto consider = [&](const CyclePlan &Cand) {
    if (!Found || Cand.Score > BestPlan.Score) {
      Found = true;
      BestPlan = Cand;
    }
  };

  // Phase 1: Try single-bundle templates first (optimal density & 0 extra bdl).
  if (K + NumX <= 3 && (!HasPlaceLastM || K == 1)) {
    SmallVector<uint8_t, 10> SingleTmpls;
    collectCandidates(/*IsLastBundle=*/true, /*AllowIt1SyntheticF=*/false,
                      SingleTmpls);
    for (uint8_t T0 : SingleTmpls) {
      if (NumB > 0 && countTemplateUnit(T0, IA64::UnitB) < NumB)
        continue;
      uint8_t Pair[MaxCycleBundles] = {T0, 0x08};
      CyclePlan Cand;
      if (tryMatchTemplateSequence(Ops, PredMask, /*NumBundles=*/1, Pair,
                                   Limits, Cand, RequireFrontLoadedChkS))
        consider(Cand);
    }
    if (Found)
      return true;
  }

  // Phase 2: Try 2-bundle template pairs (T0, T1) for 2..6 ops.
  if (!AllowTwoBundles || Limits.MaxBundlesPerCycle < 2)
    return false;

  const bool AllowIt1SyntheticF = (!Limits.DynamicAToM && K >= 4);
  SmallVector<uint8_t, 10> T0List;
  SmallVector<uint8_t, 10> T1List;
  collectCandidates(/*IsLastBundle=*/false, AllowIt1SyntheticF, T0List);
  collectCandidates(/*IsLastBundle=*/true, AllowIt1SyntheticF, T1List);

  for (uint8_t T0 : T0List) {
    for (uint8_t T1 : T1List) {
      // Quick MLX count check: need at least NumX MLX bundles.
      unsigned MLXCount = (T0 == 0x04 ? 1U : 0U) + (T1 == 0x04 ? 1U : 0U);
      if (MLXCount != NumX)
        continue;
      // Quick B-slot check: T1 must carry enough B slots for all branches.
      if (NumB > 0 && countTemplateUnit(T1, IA64::UnitB) < NumB)
        continue;

      uint8_t Pair[MaxCycleBundles] = {T0, T1};
      CyclePlan Cand;
      if (tryMatchTemplateSequence(Ops, PredMask, /*NumBundles=*/2, Pair,
                                   Limits, Cand, RequireFrontLoadedChkS))
        consider(Cand);
    }
  }

  return Found;
}

// Compute the 6-bit intra-cycle ordering mask for a candidate set of cycle ops.
// Bit J is set in Mask[I] (J < I) whenever Ops[J] must precede Ops[I] in final
// bundle/slot order to preserve WAR, 0-cycle RAW, memory, and placement safety.
void computeIntraCyclePredMask(ArrayRef<const DAGNode *> Ops,
                               const IA64MCChecker &Checker,
                               BatchAAResults *BatchAA,
                               bool PreserveExactOrder,
                               std::array<uint8_t, MaxCycleOps> &Mask) {
  Mask.fill(0);
  const unsigned K = static_cast<unsigned>(Ops.size());
  assert(K <= MaxCycleOps && "Cycle cannot exceed MaxCycleOps");
  if (K > MaxCycleOps)
    return;
  if (PreserveExactOrder) {
    for (unsigned I = 0; I < K; ++I)
      Mask[I] = static_cast<uint8_t>((1U << I) - 1U);
    return;
  }

  auto unitsOverlap = [](ArrayRef<MCRegUnit> A, ArrayRef<MCRegUnit> B) -> bool {
    for (MCRegUnit UA : A)
      for (MCRegUnit UB : B)
        if (UA == UB)
          return true;
    return false;
  };

  for (unsigned J = 0; J < K; ++J) {
    const DAGNode *NJ = Ops[J];
    for (unsigned I = J + 1; I < K; ++I) {
      const DAGNode *NI = Ops[I];
      bool MustOrder = false;

      // 1. Direct DAG edge J -> I or I -> J (evaluated first so reverse DAG
      //    edges never collide with Steps 2..4 and create cycles in Mask).
      bool FoundRevEdge = false;
      for (const DAGNode::Edge &E : NJ->Succs) {
        if (E.Succ == NI->Index) {
          MustOrder = true;
          break;
        }
      }
      if (!MustOrder) {
        for (const DAGNode::Edge &E : NI->Succs) {
          if (E.Succ == NJ->Index) {
            Mask[J] |= static_cast<uint8_t>(1U << I);
            FoundRevEdge = true;
            break;
          }
        }
      }
      if (FoundRevEdge)
        continue;

      // 2. Placement / branch / call / side-effect / RegMask / predicate-def
      //    ordering (never reorder a predicate writer across a predicated op in
      //    the same cycle, since IA64MCChecker invalidates prior mutex relations
      //    and group-write QPs at the slot where a predicate is overwritten).
      if (!MustOrder &&
          (NJ->MustBeFirst || NI->MustBeLast ||
           NI->IsRealBranch || NJ->IsRealBranch || NJ->HasRegMask ||
           NI->HasRegMask ||
           (NJ->TouchesAllPRs &&
            (NI->TouchesAllPRs || NI->WritesAnyPR || NI->QPIdx != 0)) ||
           (NI->TouchesAllPRs &&
            (NJ->TouchesAllPRs || NJ->WritesAnyPR || NJ->QPIdx != 0)) ||
           (NI->WritesAnyPR && NJ->QPIdx != 0) ||
           (NJ->WritesAnyPR && NI->QPIdx != 0) ||
           (NJ->TouchesUNAT && NI->TouchesUNAT) ||
           (NJ->TouchesFPSR && NI->TouchesFPSR) ||
           (NJ->TouchesCFMRSE && NI->TouchesCFMRSE))) {
        MustOrder = true;
      }

      // 3. Direct physical register overlap (WAR/RAW/WAW safety even if PPG
      //    suppressed a DAG edge that IA64MCChecker cannot prove mutex).
      if (!MustOrder) {
        bool RegConflict = unitsOverlap(NJ->UseUnits, NI->DefUnits) ||
                           unitsOverlap(NJ->DefUnits, NI->UseUnits) ||
                           unitsOverlap(NJ->DefUnits, NI->DefUnits);
        if (RegConflict) {
          bool CheckerMutex =
              (!NJ->IsUncondPred && !NI->IsUncondPred && NJ->QPIdx != 0 &&
               NI->QPIdx != 0 && Checker.arePredsMutex(NJ->QPIdx, NI->QPIdx));
          if (!CheckerMutex)
            MustOrder = true;
        }
      }

      // 4. Memory / ALAT ordering: preserve slot order between aliasing memory
      //    ops or non-store ALAT instructions (ld.a / ld.c / chk.a / invala).
      if (!MustOrder &&
          (NJ->MI->mayLoadOrStore() || isNonStoreALAT(NJ->ALAT)) &&
          (NI->MI->mayLoadOrStore() || isNonStoreALAT(NI->ALAT))) {
        bool ALATInteract =
            (isNonStoreALAT(NJ->ALAT) &&
             (isNonStoreALAT(NI->ALAT) || NI->MI->mayStore())) ||
            (isNonStoreALAT(NI->ALAT) &&
             (isNonStoreALAT(NJ->ALAT) || NJ->MI->mayStore()));
        if (ALATInteract ||
            NJ->MI->mayAlias(BatchAA, *NI->MI, /*UseTBAA=*/true))
          MustOrder = true;
      }

      if (MustOrder)
        Mask[I] |= static_cast<uint8_t>(1U << J);
    }
  }

  // Transitive closure (Floyd-Warshall) over K <= 6 elements.
  for (unsigned KMid = 0; KMid < K; ++KMid) {
    for (unsigned I = 0; I < K; ++I) {
      if (Mask[I] & (1U << KMid))
        Mask[I] |= Mask[KMid];
    }
  }
}

//===----------------------------------------------------------------------===//
// Bundle Finalization & Liveness Fixup
//===----------------------------------------------------------------------===//

/// Finalize a 128-bit IA-64 bundle while preserving EPIC group-level liveness
/// (handling mutually-exclusive predicated defs/uses cleanly for LLVM's
/// linear MachineVerifier).
MachineInstr *finalizeIA64Bundle(MachineFunction &MF, MachineBasicBlock &MBB,
                                 MachineBasicBlock::instr_iterator First,
                                 MachineBasicBlock::instr_iterator Last,
                                 uint8_t Template,
                                 const TargetRegisterInfo *TRI) {
  const IA64::TemplateInfo &TI = IA64::getTemplateInfo(Template);
  const int MidStopSlot = TI.MidStopSlot;

  auto groupOfSlot = [MidStopSlot](int SlotIdx) -> unsigned {
    return (MidStopSlot >= 0 && SlotIdx > MidStopSlot) ? 1U : 0U;
  };

  SmallVector<std::pair<MCRegister, MCRegister>, 8> CurGroupDefs;
  SmallVector<MCRegister, 8> PreStopLiveDefs;
  SmallVector<MCRegister, 8> PostStopLiveDefs;
  SmallVector<MCRegister, 8> PostStopKills;

  unsigned CurGroup = 0;
  int SlotIdx = 0;
  for (auto I = First; I != Last; ++I) {
    if (I->isDebugInstr())
      continue;
    unsigned G = groupOfSlot(SlotIdx);
    if (G != CurGroup) {
      CurGroup = G;
      CurGroupDefs.clear();
    }

    MCRegister CurQP = extractInstQP(*I);

    for (unsigned OpIdx = 0, E = I->getNumOperands(); OpIdx < E; ++OpIdx) {
      MachineOperand &MO = I->getOperand(OpIdx);
      if (!MO.isReg() || !MO.isUse() || MO.isUndef() ||
          !MO.getReg().isPhysical())
        continue;
      MCRegister UReg = MO.getReg().asMCReg();
      if (isConstantHardwiredReg(UReg) || !MO.isKill())
        continue;

      bool ClearKill = false;
      for (auto [DReg, DefQP] : CurGroupDefs) {
        if (TRI->regsOverlap(UReg, DReg) && DefQP != IA64::P0 &&
            CurQP != IA64::P0 && CurQP != DefQP) {
          ClearKill = true;
          break;
        }
      }

      if (!ClearKill) {
        int JSlot = SlotIdx + 1;
        for (auto J = std::next(I); J != Last && !ClearKill; ++J) {
          if (J->isDebugInstr())
            continue;
          if (groupOfSlot(JSlot++) != G)
            break;
          for (const MachineOperand &JMO : J->operands()) {
            if (JMO.isReg() && JMO.isUse() && !JMO.isUndef() &&
                JMO.getReg().isPhysical() &&
                TRI->regsOverlap(UReg, JMO.getReg().asMCReg())) {
              ClearKill = true;
              break;
            }
          }
        }
      }

      if (ClearKill)
        MO.setIsKill(false);
      else if (G == 1)
        PostStopKills.push_back(UReg);
    }

    for (const MachineOperand &MO : I->operands()) {
      if (!MO.isReg() || !MO.isDef() || !MO.getReg().isPhysical())
        continue;
      MCRegister DReg = MO.getReg().asMCReg();
      if (isConstantHardwiredReg(DReg))
        continue;
      CurGroupDefs.emplace_back(DReg, CurQP);
      if (!MO.isDead()) {
        if (G == 0)
          PreStopLiveDefs.push_back(DReg);
        else
          PostStopLiveDefs.push_back(DReg);
      }
    }
    ++SlotIdx;
  }

  finalizeBundle(MBB, First, Last);

  MachineBasicBlock::instr_iterator HeaderIt = std::prev(First);
  assert(HeaderIt->isBundle() && "Expected TargetOpcode::BUNDLE header");

  auto isSurvivingLiveDef = [&](MCRegister HReg) -> bool {
    for (MCRegister LReg : PostStopLiveDefs)
      if (TRI->regsOverlap(HReg, LReg))
        return true;
    for (MCRegister LReg : PreStopLiveDefs) {
      if (!TRI->regsOverlap(HReg, LReg))
        continue;
      bool KilledPostStop = false;
      for (MCRegister KReg : PostStopKills) {
        if (TRI->regsOverlap(LReg, KReg)) {
          KilledPostStop = true;
          break;
        }
      }
      if (!KilledPostStop)
        return true;
    }
    return false;
  };

  for (MachineOperand &MO : HeaderIt->operands()) {
    if (!MO.isReg() || !MO.isDef() || !MO.isDead() || !MO.getReg().isPhysical())
      continue;
    if (isSurvivingLiveDef(MO.getReg().asMCReg()))
      MO.setIsDead(false);
  }

  HeaderIt->addOperand(MF, MachineOperand::CreateImm(Template));
  assert(HeaderIt->getOperand(0).isImm() &&
         HeaderIt->getOperand(0).getImm() == Template &&
         "5-bit template must reside at Operand 0 of TargetOpcode::BUNDLE");
  ++NumBundlesEmitted;
  return &*HeaderIt;
}

/// Predicate-aware backward kill-flag recomputation over an unbundled MBB
/// after instruction reordering. Never marks predicated defs as killing
/// incoming live ranges, and preserves live ranges across INLINEASM,
/// CLEANUPRET/CATCHRET, and pre-existing BUNDLE instructions.
void fixupKillsPredicatedSafe(MachineBasicBlock &MBB,
                              const MachineRegisterInfo &MRI,
                              const TargetRegisterInfo &TRI) {
  if (!MRI.tracksLiveness()) {
    for (MachineInstr &MI : MBB) {
      if (MI.isDebugInstr() || MI.isMetaInstruction() || MI.isBundle() ||
          MI.isInlineAsm())
        continue;
      for (MachineOperand &MO : MI.operands()) {
        if (MO.isReg() && MO.isUse() && MO.isKill())
          MO.setIsKill(false);
      }
    }
    return;
  }

  LiveRegUnits LiveRegs(TRI);
  LiveRegs.addLiveOuts(MBB);
  SmallVector<MachineInstr *, 4> StaleKills;

  // Detect any non-terminator call positioned after a conditional terminator
  // (e.g., `(p) br.cond Target; br.call callee` scheduled into one .mbb/.bbb
  // cycle). Its RegMask/defs execute only on the fallthrough path and must not
  // kill values that remain live-in along taken terminator edges.
  SmallPtrSet<const MachineInstr *, 2> PostTermCalls;
  bool SawTerminator = false;
  for (const MachineInstr &MI : MBB) {
    if (MI.isDebugInstr() || MI.isMetaInstruction() || MI.isCFIInstruction() ||
        MI.isEHLabel() || MI.isPosition() || MI.isTransient())
      continue;
    if (MI.isTerminator())
      SawTerminator = true;
    else if (SawTerminator && MI.isCall())
      PostTermCalls.insert(&MI);
  }

  for (MachineInstr &MI : llvm::reverse(MBB)) {
    if (MI.isKill()) {
      StaleKills.push_back(&MI);
      continue;
    }
    if (MI.isDebugInstr() || MI.isMetaInstruction() || MI.isCFIInstruction() ||
        MI.isEHLabel() || MI.isPosition() || MI.isTransient())
      continue;

    // Pre-existing BUNDLEs and pseudo/inline-asm barriers still define,
    // clobber, and read physical registers; update LiveRegs across them
    // without mutating their internal kill flags. Control-speculation check
    // pseudos are real scheduled ops whose kill flags MUST be kept accurate.
    const bool PreserveKillFlags =
        MI.isBundle() || MI.isInlineAsm() ||
        (MI.isPseudo() && !isChkSPseudoOpc(MI.getOpcode()));
    const uint64_t TS = MI.getDesc().TSFlags;
    const bool HasNonZeroQP =
        !PreserveKillFlags && IA64::isPredicated(TS) &&
        extractInstQP(MI) != IA64::P0;
    const bool IsUncondPredOnly = HasNonZeroQP && IA64::isUncondPredWriter(TS);
    const bool IsPred =
        !PreserveKillFlags &&
        (isPredicatedNonUncond(MI) ||
         IA64::getParallelCmpKind(TS) != IA64::ParCmpNone ||
         PostTermCalls.contains(&MI));

    // Step backward across defs and RegMask clobbers (only unconditional defs
    // and unconditional RegMasks terminate incoming live ranges; note that
    // predicated `frcpa`/`frsqrta` write PR unconditionally but FR
    // conditionally).
    for (const MachineOperand &MO : MI.operands()) {
      if (MO.isReg()) {
        if (!MO.isDef() || !MO.getReg().isPhysical())
          continue;
        const bool IsCondFRDef =
            IsUncondPredOnly && IA64::FRRegClass.contains(MO.getReg());
        if (!IsPred && !IsCondFRDef && !MI.isBundle())
          LiveRegs.removeReg(MO.getReg());
      } else if (MO.isRegMask()) {
        if (!IsPred && !MI.isBundle())
          LiveRegs.removeRegsNotPreserved(MO.getRegMask());
      }
    }

    // Update kill flags on register uses for scheduled unbundled instructions.
    if (!PreserveKillFlags) {
      for (MachineOperand &MO : MI.operands()) {
        if (!MO.isReg() || !MO.readsReg() || !MO.getReg().isPhysical())
          continue;
        MCRegister Reg = MO.getReg().asMCReg();
        if (isConstantHardwiredReg(Reg) || MRI.isReserved(Reg)) {
          MO.setIsKill(false);
          continue;
        }
        bool IsKill = LiveRegs.available(Reg);
        MO.setIsKill(IsKill);
      }
    }

    // Add all non-undef reads to LiveRegs.
    for (const MachineOperand &MO : MI.operands()) {
      if (!MO.isReg() || !MO.readsReg() || !MO.getReg().isPhysical())
        continue;
      MCRegister Reg = MO.getReg().asMCReg();
      if (!isConstantHardwiredReg(Reg))
        LiveRegs.addReg(Reg);
    }
  }

  for (MachineInstr *KillMI : StaleKills)
    KillMI->eraseFromParent();
}

/// Return true if Plan emits instructions in a different order than the
/// pick-order sequence [0 .. NumOps-1].
bool planReordersOps(const CyclePlan &Plan, unsigned NumOps) {
  unsigned Expected = 0;
  for (unsigned B = 0; B < Plan.NumBundles; ++B) {
    for (unsigned S = 0; S < Plan.NumSlots[B]; ++S) {
      int8_t Idx = Plan.SlotOpIdx[B][S];
      if (Idx < 0)
        continue;
      if (static_cast<unsigned>(Idx) != Expected++)
        return true;
    }
  }
  return Expected != NumOps;
}

/// Replay a candidate CyclePlan in its exact final emitted slot order against
/// BaseChecker, ensuring 100% architectural DV equivalence with llvm-ias.
bool verifyPlanInEmittedSlotOrder(const IA64MCChecker &BaseChecker,
                                  ArrayRef<const DAGNode *> Ops,
                                  const CyclePlan &Plan,
                                  const IA64InstrInfo &TII,
                                  IA64MCChecker *OutChecker = nullptr) {
  IA64MCChecker Replay = BaseChecker;
  SmallVector<std::string, 2> Diags;
  for (unsigned B = 0; B < Plan.NumBundles; ++B) {
    for (unsigned S = 0; S < Plan.NumSlots[B]; ++S) {
      int8_t Idx = Plan.SlotOpIdx[B][S];
      if (Idx < 0)
        continue;
      const MCInst &MC = Ops[Idx]->TempMC;
      if (Replay.hasInstructionsInGroup()) {
        if (Replay.requiresStopAfterPrev())
          return false;
        Diags.clear();
        if (Replay.checkInstruction(MC, TII, Diags))
          return false;
      }
      Replay.recordInstruction(MC, TII);
    }
  }
  if (OutChecker)
    *OutChecker = std::move(Replay);
  return true;
}

/// Return true if BundleHeader contains an unconditional, non-dead def of Reg.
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
    const SmallPtrSetImpl<const MachineInstr *> *Pattern2Calls = nullptr) {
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

class IA64VLIWBundlerScheduler {
  MachineFunction &MF;
  const IA64Subtarget &STI;
  const IA64InstrInfo &TII;
  const TargetRegisterInfo &TRI;
  const MachineRegisterInfo &MRI;
  const DispersalLimits Limits;
  TargetSchedModel SchedModel;
  AliasAnalysis *AA;
  const MachineBranchProbabilityInfo *MBPI;
  MachineLoopInfo *MLI;
  bool OptNone;
  bool CFGChanged = false;
  SmallPtrSet<const MachineInstr *, 16> Pattern2CoIssueCalls;

  struct PlannedBundle {
    uint8_t Template = 0x09;
    unsigned NumSlots = 3;
    uint32_t RegionID = 0;
    MachineInstr *Slots[3] = {nullptr, nullptr, nullptr};
    bool IsNopSlot[3] = {false, false, false};
    bool HasTerminator = false;
    bool IsFrameSetup = false;
    bool IsFrameDestroy = false;
  };

  struct ScheduledCycle {
    CyclePlan Plan;
    SmallVector<const DAGNode *, MaxCycleOps> Ops;
    unsigned IssueTime = 0;
    // When true, Bundle 0 of Plan is a fused mid-stop bundle (.m;mi or .mi;i)
    // whose pre-stop slots (0..MidStopSlot) belong to the preceding cycle.
    bool StartsWithFusedBundle = false;
    const DAGNode *FusedPreSlots[2] = {nullptr, nullptr};
    // True when Bundle 0 of this cycle continues a FrameSetup CarryOver group.
    bool IsCarryOverBody = false;
  };

  struct RegionEmitRecord {
    unsigned BundleStartIdx = 0;
    unsigned BundleEndIdx = 0;
    SmallVector<PendingMeta, 8> Metas;
    SmallVector<MachineInstr *, 16> OrigInsts;
  };

  struct MBBScheduleState {
    SmallVector<PlannedBundle, 32> Bundles;
    DenseMap<const MachineInstr *, unsigned> MIToBundleIdx;
    SmallVector<RegionEmitRecord, 8> EmitRecords;
    uint32_t NextRegionID = 0;
    bool AnyReordered = false;
    bool HasLeadingBarrier = false;
    bool HasLeadingEHLabel = false;
    bool HasTrailingBarrier = false;
  };

  struct PrologueCarryOver {
    bool Active = false;
    unsigned BundleIdx = 0;
    uint8_t BaseTemplate = 0x08;
    int8_t MidStopSlot = -1;
    SmallVector<DAGNode, 3> Ops;
    SmallVector<int8_t, 3> SlotOpIdx;
  };

  bool scheduleRegion(MachineBasicBlock &MBB,
                      SmallVectorImpl<MachineInstr *> &RegionInsts,
                      SmallVectorImpl<PendingMeta> &RegionMetas,
                      MachineBasicBlock::instr_iterator RunEnd,
                      bool PreserveOrder, bool IsFrameSetupRegion,
                      bool FollowedByBody, PrologueCarryOver &CarryOver,
                      const MachinePredicateGraph &MPG,
                      IA64MCChecker &Checker, BatchAAResults *BatchAA,
                      MBBScheduleState &State);

  void scheduleCyclesInOrder(const RegionDAG &DAG, IA64MCChecker &Checker,
                             BatchAAResults *BatchAA,
                             bool AllowIntraCycleSlotFit,
                             SmallVectorImpl<ScheduledCycle> &EmittedCycles);

  void scheduleCyclesOptimized(RegionDAG &DAG, const MachinePredicateGraph &MPG,
                               IA64MCChecker &Checker, BatchAAResults *BatchAA,
                               PrologueCarryOver &CarryOver,
                               SmallVectorImpl<PlannedBundle> &MBBBundles,
                               SmallVectorImpl<ScheduledCycle> &EmittedCycles);

  void balanceCyclesBeforeDP(const RegionDAG &DAG,
                             SmallVectorImpl<ScheduledCycle> &Cycles,
                             ArrayRef<PendingMeta> RegionMetas,
                             const MachinePredicateGraph &MPG,
                             const IA64MCChecker &RegionStartChecker,
                             IA64MCChecker &RegionEndChecker,
                             BatchAAResults *BatchAA);

  void fuseMidBundleStops(SmallVectorImpl<ScheduledCycle> &Cycles,
                          ArrayRef<PendingMeta> RegionMetas,
                          bool PreserveOrder,
                          const IA64MCChecker &RegionStartChecker,
                          IA64MCChecker &RegionEndChecker,
                          BatchAAResults *BatchAA);

  struct CoIssuedCallRecord {
    MachineBasicBlock *FallBB = nullptr;
    MachineInstr *CallMI = nullptr;
    MachineInstr *ReplacedCondBr = nullptr; // Non-null for Pattern 2 ((p) br.call | br.cond)
    MachineInstr *PairedTermBr = nullptr;   // Uncond br.cond for Pattern 2
    SmallVector<MachineBasicBlock::RegisterMaskPair, 16> OrigFallLiveIns;
    SmallVector<std::pair<MachineInstr *, unsigned>, 2> OrigPredChkSOpcs;
  };

  bool foldEmptyBranchTrampolines();

  bool foldEarlyExitBranchAndCountedLoops(
      const DenseMap<MachineBasicBlock *, CoIssuedCallRecord> &CoIssuedCalls,
      const DenseMap<const MachineBasicBlock *, std::array<uint64_t, 2>>
          *EntryGRNaT,
      bool HasAnyControlSpecGR, bool HasAnyControlSpecFP);

  bool foldLeafReturns();

  bool preHoistEpilogueRestores(bool HasInlineAsm, bool HasBodyWholePROp);

  bool tailDuplicateTinyJumpTargets();

  bool tailDuplicateTinyEpilogues();

  bool hoistAcrossBranchesGlobal(BatchAAResults *BatchAA,
                                 bool HasAnyControlSpecGR,
                                 bool HasAnyControlSpecFP,
                                 bool AllowHighFRRename);

  bool hoistJoinBlocksAllPreds(BatchAAResults *BatchAA,
                               bool HasAnyControlSpecGR,
                               bool HasAnyControlSpecFP,
                               bool AllowHighFRRename);

  bool coIssueFallthroughCalls(
      DenseMap<MachineBasicBlock *, CoIssuedCallRecord> &CoIssuedCalls);

  bool fillPredecessorNopSlots(
      DenseMap<MachineBasicBlock *, MBBScheduleState> &MBBStates,
      BatchAAResults *BatchAA);

  bool postBundlePrefetchLoops(
      DenseMap<MachineBasicBlock *, MBBScheduleState> &MBBStates);

  bool calibrateBranchHints(
      const DenseMap<MachineBasicBlock *, MBBScheduleState> &MBBStates);

  void finalizeMBB(MachineBasicBlock &MBB, MBBScheduleState &State);

  void emitTrailingCallSentinels(bool &Changed);

public:
  IA64VLIWBundlerScheduler(MachineFunction &MF, AliasAnalysis *AA,
                           const MachineBranchProbabilityInfo *MBPI,
                           MachineLoopInfo *MLI)
      : MF(MF), STI(MF.getSubtarget<IA64Subtarget>()), TII(*STI.getInstrInfo()),
        TRI(*STI.getRegisterInfo()), MRI(MF.getRegInfo()),
        Limits(getDispersalLimits(STI)), AA(AA), MBPI(MBPI), MLI(MLI),
        OptNone(MF.getFunction().hasOptNone() ||
                MF.getTarget().getOptLevel() == CodeGenOptLevel::None) {
    SchedModel.init(&STI);
  }

  bool didModifyCFG() const { return CFGChanged; }

  bool run();
};

void IA64VLIWBundlerScheduler::scheduleCyclesInOrder(
    const RegionDAG &DAG, IA64MCChecker &Checker, BatchAAResults *BatchAA,
    bool AllowIntraCycleSlotFit,
    SmallVectorImpl<ScheduledCycle> &EmittedCycles) {
  SmallVector<const DAGNode *, MaxCycleOps> CurOps;
  CyclePlan CurPlan;
  SmallVector<std::string, 2> Diags;
  IA64MCChecker CycleStartChecker = Checker;
  bool CurPlanReordered = false;

  auto flushCycle = [&]() {
    if (CurOps.empty())
      return;
    if (CurPlanReordered)
      verifyPlanInEmittedSlotOrder(CycleStartChecker, CurOps, CurPlan, TII,
                                   &Checker);
    ++NumCyclesScheduled;
    if (CurOps.size() == 6)
      ++NumSixOpCycles;
    ScheduledCycle SC;
    SC.Plan = CurPlan;
    SC.Ops = CurOps;
    SC.IssueTime = static_cast<unsigned>(EmittedCycles.size());
    EmittedCycles.push_back(std::move(SC));
    CurOps.clear();
    CurPlanReordered = false;
    Checker.resetGroup();
    CycleStartChecker = Checker;
  };

  for (const DAGNode &Node : DAG.Nodes) {
    bool CanAdd = !CurOps.empty() && CurOps.size() < MaxCycleOps;
    if (CanAdd) {
      if (Node.StopBefore || Node.IsMemFence || Checker.requiresStopAfterPrev())
        CanAdd = false;
      if (CanAdd && Node.IsChkS) {
        // Never co-issue chk.s with a branch or a positive-latency producer
        // (such as a definition of its reload base address rBase).
        for (const DAGNode *Prev : CurOps) {
          if (Prev->IsRealBranch) {
            CanAdd = false;
            break;
          }
          for (const DAGNode::Edge &E : Prev->Succs) {
            if (E.Succ == Node.Index && E.Latency > 0) {
              CanAdd = false;
              break;
            }
          }
          if (!CanAdd)
            break;
        }
      }
    }

    if (CanAdd) {
      Diags.clear();
      if (Checker.checkInstruction(Node.TempMC, TII, Diags))
        CanAdd = false;
    }

    if (CanAdd) {
      SmallVector<const DAGNode *, MaxCycleOps> TrialOps = CurOps;
      TrialOps.push_back(&Node);
      std::array<uint8_t, MaxCycleOps> PredMask;
      computeIntraCyclePredMask(TrialOps, Checker, BatchAA,
                                /*PreserveExactOrder=*/!AllowIntraCycleSlotFit,
                                PredMask);
      CyclePlan TrialPlan;
      if (tryAssignTwoBundleTemplates(TrialOps, PredMask, Limits, TrialPlan,
                                      /*AllowTwoBundles=*/true,
                                      /*AllowMultiBranch=*/false)) {
        bool Reorders =
            planReordersOps(TrialPlan, static_cast<unsigned>(TrialOps.size()));
        if (!Reorders || verifyPlanInEmittedSlotOrder(
                             CycleStartChecker, TrialOps, TrialPlan, TII)) {
          CurOps.push_back(&Node);
          CurPlan = TrialPlan;
          CurPlanReordered = Reorders;
          Checker.recordInstruction(Node.TempMC, TII);
          if (Node.StopAfter || Node.IsChkS) {
            flushCycle();
            if (Node.IsChkS)
              Checker.clearPredRelations();
          }
          continue;
        }
      }
    }

    // Start a fresh cycle with Node.
    flushCycle();
    CurOps.push_back(&Node);
    std::array<uint8_t, MaxCycleOps> SingleMask;
    SingleMask.fill(0);
    bool OK = tryAssignTwoBundleTemplates(CurOps, SingleMask, Limits, CurPlan,
                                          /*AllowTwoBundles=*/true,
                                          /*AllowMultiBranch=*/false);
    assert(OK && "Every single valid IA-64 instruction must match a template");
    (void)OK;
    Checker.recordInstruction(Node.TempMC, TII);
    if (Node.StopAfter || Node.IsChkS) {
      flushCycle();
      if (Node.IsChkS)
        Checker.clearPredRelations();
    }
  }

  flushCycle();
}

void IA64VLIWBundlerScheduler::scheduleCyclesOptimized(
    RegionDAG &DAG, const MachinePredicateGraph &MPG, IA64MCChecker &Checker,
    BatchAAResults *BatchAA, PrologueCarryOver &CarryOver,
    SmallVectorImpl<PlannedBundle> &MBBBundles,
    SmallVectorImpl<ScheduledCycle> &EmittedCycles) {
  const unsigned N = static_cast<unsigned>(DAG.Nodes.size());
  const bool DisallowReturnInChkTail = disallowReturnInChkTail(DAG.Nodes, TRI);
  SmallVector<unsigned, 32> Ready;
  for (unsigned I = 0; I < N; ++I) {
    if (DAG.Nodes[I].NumPredsLeft == 0)
      Ready.push_back(I);
  }

  unsigned ScheduledCount = 0;
  unsigned CurCycle = 0;
  unsigned MaxInFlightFinish = 0;
  SmallVector<std::string, 2> Diags;

  auto releaseSuccessors = [&](unsigned NodeIdx, unsigned IssueCycle) {
    DAGNode &Node = DAG.Nodes[NodeIdx];
    Node.Scheduled = true;
    Node.ScheduledCycle = IssueCycle;
    ++ScheduledCount;
    if (IssueCycle + Node.Height > MaxInFlightFinish)
      MaxInFlightFinish = IssueCycle + Node.Height;

    for (const DAGNode::Edge &E : Node.Succs) {
      DAGNode &Succ = DAG.Nodes[E.Succ];
      unsigned ReqMinCycle = IssueCycle + (E.Latency > 0 ? 1U : 0U);
      unsigned ReqLatCycle = IssueCycle + E.Latency;
      if (ReqMinCycle > Succ.MinCycle)
        Succ.MinCycle = ReqMinCycle;
      if (ReqLatCycle > Succ.LatencyReadyCycle)
        Succ.LatencyReadyCycle = ReqLatCycle;
      assert(Succ.NumPredsLeft > 0);
      if (--Succ.NumPredsLeft == 0)
        Ready.push_back(E.Succ);
    }
  };

  // Optional 1-bundle continuation from an immediately preceding 1-bundle
  // FrameSetup prologue cycle (including post-stop ops of a fused .m;mi/.mi;i
  // prologue bundle): lets Body Bundle 0 co-issue in the same 2-bundle cycle
  // without mixing FrameSetup and body ops inside the same 128-bit bundle.
  if (CarryOver.Active && Limits.MaxBundlesPerCycle >= 2 && N > 0) {
    const unsigned CarryOps = static_cast<unsigned>(CarryOver.Ops.size());
    const unsigned MaxBodyOps =
        std::min<unsigned>(3U, MaxCycleOps - CarryOps);
    SmallVector<const DAGNode *, MaxCycleOps> BodyOps;
    CyclePlan BodyPlan;
    bool BodyClosed = false;
    bool BodyPlanReordered = false;
    SmallVector<const DAGNode *, 3> BodyBranches;
    IA64MCChecker CarryBaseChecker = Checker;

    auto fitsCombinedTwoBundle = [&](ArrayRef<const DAGNode *> TrialBodyOps,
                                     const CyclePlan &TrialBodyPlan) -> bool {
      if (TrialBodyPlan.NumBundles != 1)
        return false;
      SmallVector<const DAGNode *, MaxCycleOps> CombinedOps;
      for (const DAGNode &CN : CarryOver.Ops)
        CombinedOps.push_back(&CN);
      for (const DAGNode *BN : TrialBodyOps)
        CombinedOps.push_back(BN);

      CyclePlan CombinedPlan;
      CombinedPlan.NumBundles = 2;
      CombinedPlan.Templates[0] = CarryOver.BaseTemplate;
      CombinedPlan.Templates[1] = TrialBodyPlan.Templates[0];
      const IA64::TemplateInfo &TI0 =
          IA64::getTemplateInfo(CarryOver.BaseTemplate);
      CombinedPlan.NumSlots[0] = (TI0.SlotUnits[1] == IA64::UnitL) ? 2U : 3U;
      CombinedPlan.NumSlots[1] = TrialBodyPlan.NumSlots[0];
      for (unsigned S = 0; S < 3; ++S) {
        CombinedPlan.SlotOpIdx[0][S] =
            (S < CarryOver.SlotOpIdx.size()) ? CarryOver.SlotOpIdx[S] : -1;
        int8_t BIdx = TrialBodyPlan.SlotOpIdx[0][S];
        CombinedPlan.SlotOpIdx[1][S] =
            (BIdx >= 0) ? static_cast<int8_t>(CarryOps + BIdx) : -1;
      }
      return fitsCycleDispersal(CombinedOps, CombinedPlan, Limits,
                                /*Bundle0PostMidStop=*/CarryOver.MidStopSlot >=
                                    0);
    };

    while (!BodyClosed && BodyOps.size() < MaxBodyOps) {
      SmallVector<unsigned, 32> Cands;
      for (unsigned Idx : Ready) {
        const DAGNode &Node = DAG.Nodes[Idx];
        if (Node.MinCycle > 0 || Node.LatencyReadyCycle > 0 ||
            Node.StopBefore || Node.IsMemFence || Node.IsChkS)
          continue;
        if (!BodyBranches.empty()) {
          bool PackableWithAll = true;
          for (const DAGNode *PrevBr : BodyBranches) {
            if (!areBranchesPackableTogether(*PrevBr, Node, MPG, Checker,
                                             &Pattern2CoIssueCalls)) {
              PackableWithAll = false;
              break;
            }
          }
          if (!PackableWithAll)
            continue;
        }
        Cands.push_back(Idx);
      }
      if (Cands.empty())
        break;
      std::stable_sort(Cands.begin(), Cands.end(), [&](unsigned A, unsigned B) {
        const DAGNode &NA = DAG.Nodes[A];
        const DAGNode &NB = DAG.Nodes[B];
        bool ClosesA = (NA.IsRealBranch || NA.MustCloseCycle);
        bool ClosesB = (NB.IsRealBranch || NB.MustCloseCycle);
        if (ClosesA != ClosesB)
          return !ClosesA;
        unsigned EffHA = std::max(NA.Height, NA.BTargetHeight);
        unsigned EffHB = std::max(NB.Height, NB.BTargetHeight);
        if (EffHA != EffHB)
          return EffHA > EffHB;
        return NA.Index < NB.Index;
      });

      bool Picked = false;
      for (unsigned Idx : Cands) {
        const DAGNode &Node = DAG.Nodes[Idx];
        if (Checker.requiresStopAfterPrev())
          break;
        Diags.clear();
        if (Checker.checkInstruction(Node.TempMC, TII, Diags))
          continue;
        SmallVector<const DAGNode *, MaxCycleOps> TrialOps = BodyOps;
        TrialOps.push_back(&Node);
        std::array<uint8_t, MaxCycleOps> PredMask;
        computeIntraCyclePredMask(TrialOps, Checker, BatchAA,
                                  /*PreserveExactOrder=*/false, PredMask);
        CyclePlan TrialPlan;
        if (!tryAssignTwoBundleTemplates(TrialOps, PredMask, Limits, TrialPlan,
                                         /*AllowTwoBundles=*/false,
                                         /*AllowMultiBranch=*/true))
          continue;
        if (!fitsCombinedTwoBundle(TrialOps, TrialPlan))
          continue;
        bool Reorders =
            planReordersOps(TrialPlan, static_cast<unsigned>(TrialOps.size()));
        if (Reorders && !verifyPlanInEmittedSlotOrder(
                            CarryBaseChecker, TrialOps, TrialPlan, TII))
          continue;

        BodyOps.push_back(&Node);
        BodyPlan = TrialPlan;
        BodyPlanReordered = Reorders;
        Checker.recordInstruction(Node.TempMC, TII);
        auto RIt = llvm::find(Ready, Idx);
        assert(RIt != Ready.end());
        Ready.erase(RIt);
        releaseSuccessors(Idx, /*IssueCycle=*/0);
        Picked = true;
        if (Node.MustCloseCycle || Node.IsUncondBranch || Node.MustBeSlot2) {
          BodyClosed = true;
        } else if (Node.IsRealBranch) {
          BodyBranches.push_back(&Node);
          if (BodyBranches.size() >= Limits.MaxB)
            BodyClosed = true;
        }
        break;
      }
      if (!Picked)
        break;
    }

    if (!BodyOps.empty()) {
      if (BodyPlanReordered)
        verifyPlanInEmittedSlotOrder(CarryBaseChecker, BodyOps, BodyPlan, TII,
                                     &Checker);
      // Clear EndStop on the preceding FrameSetup bundle so both bundles form
      // one legal 2-bundle instruction group!
      MBBBundles[CarryOver.BundleIdx].Template &= static_cast<uint8_t>(~1U);
      if (CarryOps + BodyOps.size() == 6)
        ++NumSixOpCycles;
      if (BodyBranches.size() >= 2)
        ++NumMultiWayBranchCycles;
      ScheduledCycle SC;
      SC.Plan = BodyPlan;
      SC.Ops = BodyOps;
      SC.IsCarryOverBody = true;
      EmittedCycles.push_back(std::move(SC));
      CurCycle = 1;
    }
    Checker.resetGroup();
    CarryOver.Active = false;
  }

  while (ScheduledCount < N) {
    assert(!Ready.empty() && "Acyclic RegionDAG cannot deadlock");
    if (Ready.empty())
      break;

    // Two-pass order-independent cycle advance: first ensure at least one
    // ready node has MinCycle <= CurCycle, then advance to earliest latency.
    unsigned EarliestMin = std::numeric_limits<unsigned>::max();
    for (unsigned Idx : Ready)
      EarliestMin = std::min(EarliestMin, DAG.Nodes[Idx].MinCycle);
    if (EarliestMin > CurCycle)
      CurCycle = EarliestMin;
    unsigned EarliestLat = std::numeric_limits<unsigned>::max();
    for (unsigned Idx : Ready) {
      const DAGNode &Node = DAG.Nodes[Idx];
      if (Node.MinCycle <= CurCycle)
        EarliestLat = std::min(EarliestLat, Node.LatencyReadyCycle);
    }
    if (EarliestLat > CurCycle)
      CurCycle = EarliestLat;

    SmallVector<const DAGNode *, MaxCycleOps> CurOps;
    CyclePlan CurPlan;
    IA64MCChecker CycleStartChecker = Checker;
    bool CurPlanReordered = false;
    unsigned MaxPktHeight = 0;
    unsigned MaxPktInternalHeight = 0;
    unsigned CycleStall = 0;
    bool CycleClosed = false;
    bool CycleHasChkS = false;
    SmallVector<const DAGNode *, 3> BranchesInCycle;

    auto verifyPostChkSTailInSlotOrder =
        [&](ArrayRef<const DAGNode *> TrialOps,
            const CyclePlan &TrialPlan) -> bool {
      IA64MCChecker TailChk;
      TailChk.setItanium1(STI.isItanium1());
      SmallVector<std::string, 2> TailDiags;
      bool SawChk = false;
      for (unsigned B = 0; B < TrialPlan.NumBundles; ++B) {
        for (unsigned S = 0; S < TrialPlan.NumSlots[B]; ++S) {
          int8_t Idx = TrialPlan.SlotOpIdx[B][S];
          if (Idx < 0)
            continue;
          const DAGNode *N = TrialOps[Idx];
          if (!SawChk) {
            if (N->IsChkS)
              SawChk = true;
            continue;
          }
          if (!isLegalPostChkSTailOp(*N, TII, DisallowReturnInChkTail))
            return false;
          if (TailChk.hasInstructionsInGroup()) {
            if (TailChk.requiresStopAfterPrev())
              return false;
            TailDiags.clear();
            if (TailChk.checkInstruction(N->TempMC, TII, TailDiags))
              return false;
          }
          TailChk.recordInstruction(N->TempMC, TII);
        }
      }
      return true;
    };

    auto hasPositiveLatSucc = [](const DAGNode &N) -> bool {
      for (const DAGNode::Edge &E : N.Succs)
        if (E.Latency > 0)
          return true;
      return false;
    };

    while (!CycleClosed && CurOps.size() < MaxCycleOps) {
      // Compute current lower bound on region finish cycle across ready ops so
      // we can co-issue short-stall ops whenever stalling CurOps adds zero
      // cycles to the region's critical path. Use EffectiveCurCycle so 0-cycle
      // successors released after a stalled op (e.g. fcmp -> br1 -> br2) stay
      // eligible to co-issue in the same stalled cycle.
      const unsigned EffectiveCurCycle = CurCycle + CycleStall;
      unsigned RemainingCrit = MaxInFlightFinish;
      SmallVector<unsigned, 32> Cands;
      for (unsigned Idx : Ready) {
        const DAGNode &Node = DAG.Nodes[Idx];
        unsigned ReadyAt = std::max(EffectiveCurCycle, Node.LatencyReadyCycle);
        if (ReadyAt + Node.Height > RemainingCrit)
          RemainingCrit = ReadyAt + Node.Height;
        if (Node.MinCycle > EffectiveCurCycle)
          continue;
        if (!CurOps.empty() && (Node.StopBefore || Node.IsMemFence))
          continue;
        if (CycleHasChkS && !isLegalAfterFrontLoadedChkS(Node))
          continue;
        if (!BranchesInCycle.empty()) {
          if (Node.IsChkS)
            continue;
          bool PackableWithAll = true;
          for (const DAGNode *PrevBr : BranchesInCycle) {
            if (!areBranchesPackableTogether(*PrevBr, Node, MPG, Checker,
                                             &Pattern2CoIssueCalls)) {
              PackableWithAll = false;
              break;
            }
          }
          if (!PackableWithAll)
            continue;
        }
        Cands.push_back(Idx);
      }
      if (Cands.empty())
        break;

      std::stable_sort(Cands.begin(), Cands.end(), [&](unsigned A, unsigned B) {
        const DAGNode &NA = DAG.Nodes[A];
        const DAGNode &NB = DAG.Nodes[B];
        // 1. PlaceFirst highest priority when starting a cycle.
        if (CurOps.empty() && NA.MustBeFirst != NB.MustBeFirst)
          return NA.MustBeFirst;
        // 2. Zero-stall latency-ready ops strictly before stalled ops.
        bool ReadyA = (NA.LatencyReadyCycle <= EffectiveCurCycle);
        bool ReadyB = (NB.LatencyReadyCycle <= EffectiveCurCycle);
        if (ReadyA != ReadyB)
          return ReadyA;
        // 3. Complete SCRA prologue FrameSetup ops early (Cycles 0..2) so
        //    `.prologue` stays compact while body ops pack the remaining slots.
        if (NA.IsFrameSetup != NB.IsFrameSetup)
          return NA.IsFrameSetup;
        // 4. Non-closing ops (including chk.s) before cycle-closing branches /
        //    PlaceLast ops. Front-loaded chk.s at Bundle 0 uses Resume-at-
        //    Bundle-0 recovery with zero cold tail-op replay, so scheduling
        //    chk.s alongside other non-closing ops immediately releases its
        //    0-cycle consumers (cmp, mov b6, br.call, br.ret, chained chk.s).
        auto closingRank = [](const DAGNode &N) -> unsigned {
          if (N.IsRealBranch || N.MustCloseCycle)
            return 1;
          return 0;
        };
        unsigned RankA = closingRank(NA);
        unsigned RankB = closingRank(NB);
        if (RankA != RankB)
          return RankA < RankB;
        // 5. Critical-path Height (longest latency path to exit first), with
        //    BTargetHeight hoisting `mov b6` and its producer chain ahead of
        //    non-critical argument setup to avoid 6-cycle B-unit resteers, and
        //    a small SlotI0Only epilogue-restore priority nudge for `mov.ret b0`
        //    (Itanium 2 TAR prefetch lead time + avoiding I0 collision with
        //    `mov.i ar.pfs`) without ever outranking longer critical-path ops.
        auto effectiveHeight = [](const DAGNode &N) -> unsigned {
          unsigned H = std::max(N.Height, N.BTargetHeight);
          if (N.IsEarlyEpilogueRestore)
            H += N.IsMovToBR ? 2U : 1U;
          return H;
        };
        unsigned EffHA = effectiveHeight(NA);
        unsigned EffHB = effectiveHeight(NB);
        if (EffHA != EffHB)
          return EffHA > EffHB;
        // 6. Loads & multi-cycle ops early to maximize latency hiding, then
        //    chk.s (to release its 0-cycle consumers before cycle fill), then
        //    branch-feeding ops.
        bool LoadA = NA.MI->mayLoad() && !NA.IsChkS;
        bool LoadB = NB.MI->mayLoad() && !NB.IsChkS;
        if (LoadA != LoadB)
          return LoadA;
        if (NA.IsChkS != NB.IsChkS)
          return NA.IsChkS;
        if (NA.FeedsBranch != NB.FeedsBranch)
          return NA.FeedsBranch;
        if (NA.SchedLatency != NB.SchedLatency)
          return NA.SchedLatency > NB.SchedLatency;
        // 7. Deterministic original program order tie-breaker.
        return NA.Index < NB.Index;
      });

      bool PickedAny = false;
      unsigned ScanLimit =
          std::min<unsigned>(static_cast<unsigned>(Cands.size()), MaxReadyScan);

      for (unsigned CI = 0; CI < ScanLimit; ++CI) {
        unsigned Idx = Cands[CI];
        const DAGNode &Node = DAG.Nodes[Idx];

        // Defer a non-critical branch-feeding chk.s (zero positive-latency
        // successors) when adding it would spill a full 1-bundle cycle (3 ops)
        // into 2 bundles while the region still has a later cycle with plenty
        // of room (<= 5 remaining ops) to co-issue chk.s + cmp + br.cond.
        if (Node.IsChkS && Node.FeedsBranch && CurOps.size() == 3 &&
            !CycleHasChkS && !hasPositiveLatSucc(Node) &&
            RemainingCrit > EffectiveCurCycle + 1 &&
            (N - ScheduledCount) <= 5)
          continue;

        // Defer a non-critical leaf SlotI0Only op (e.g. a pre-hoisted
        // `mov.ret b0 = rSave`) when adding it would spill a full 1-bundle
        // cycle (3 ops, 0 NOPs) into 2 bundles while a later cycle is
        // guaranteed (critical path or saturated load/store ports) with <= 3
        // total remaining ops and no other unscheduled SlotI0Only op.
        if (Node.SlotCls == IA64::SlotI0Only && !Node.IsFrameSetup &&
            !Node.IsFrameDestroy && !Node.IsRealBranch &&
            !Node.MustCloseCycle && CurOps.size() == 3 &&
            CurPlan.NumBundles == 1 && !hasPositiveLatSucc(Node) &&
            (N - ScheduledCount) >= 2 && (N - ScheduledCount) <= 3) {
          bool NextCycleGuaranteed = (RemainingCrit > EffectiveCurCycle + 1);
          unsigned UnschedI0 = 0;
          unsigned CurStores = 0, CurLoads = 0;
          unsigned UnschedStores = 0, UnschedLoads = 0;
          if (!NextCycleGuaranteed) {
            for (const DAGNode *Op : CurOps) {
              if (Op->IsStore)
                ++CurStores;
              else if (Op->IsIntLoad)
                ++CurLoads;
            }
          }
          for (unsigned K = 0; K < N; ++K) {
            if (!DAG.Nodes[K].Scheduled) {
              if (DAG.Nodes[K].SlotCls == IA64::SlotI0Only)
                ++UnschedI0;
              if (DAG.Nodes[K].IsStore)
                ++UnschedStores;
              else if (DAG.Nodes[K].IsIntLoad)
                ++UnschedLoads;
            }
          }
          if ((UnschedStores > 0 && CurStores >= Limits.MaxMStore) ||
              (UnschedLoads > 0 && CurLoads >= Limits.MaxMLoad))
            NextCycleGuaranteed = true;
          if (NextCycleGuaranteed && UnschedI0 == 1)
            continue;
        }

        // Defer a FrameDestroy SP restore (`adds r12 = N, r12`) with no
        // positive-latency consumers when a later cycle containing `br.ret` is
        // guaranteed and has room: packing `.restore sp` directly into the
        // final `{ .mib adds r12; mov.i ar.pfs; br.ret ;; }` return bundle
        // raises return-cycle IPC, eliminates trailing 1-NOP return bundles,
        // and unlocks `.mi;i` fusion of earlier `mov.ret b0 ;; mov pr ;;`
        // cycles while keeping SCRA `.restore sp` tight against `br.ret`.
        if (EnableDeferEpilogueSpRestore && Node.IsFrameDestroy &&
            !Node.IsRealBranch && !Node.MustCloseCycle && !CurOps.empty() &&
            !Node.MI->mayLoadOrStore() && Node.QP == IA64::P0 &&
            Node.MI->definesRegister(IA64::R12, &TRI) &&
            !hasPositiveLatSucc(Node)) {
          bool CurHasRet = false;
          bool CurHasI0 = false;
          unsigned CurStores = 0, CurLoads = 0;
          for (const DAGNode *Op : CurOps) {
            if (Op->MI->isReturn())
              CurHasRet = true;
            if (Op->SlotCls == IA64::SlotI0Only)
              CurHasI0 = true;
            if (Op->IsStore)
              ++CurStores;
            else if (Op->IsIntLoad)
              ++CurLoads;
          }
          if (!CurHasRet) {
            bool HasUnschedRet = false;
            unsigned UnschedI0 = 0;
            unsigned UnschedStores = 0, UnschedLoads = 0;
            for (unsigned K = 0; K < N; ++K) {
              if (!DAG.Nodes[K].Scheduled) {
                if (DAG.Nodes[K].MI->isReturn())
                  HasUnschedRet = true;
                if (DAG.Nodes[K].SlotCls == IA64::SlotI0Only)
                  ++UnschedI0;
                if (DAG.Nodes[K].IsStore)
                  ++UnschedStores;
                else if (DAG.Nodes[K].IsIntLoad)
                  ++UnschedLoads;
              }
            }
            unsigned CritFuture =
                (RemainingCrit > EffectiveCurCycle + 1)
                    ? (RemainingCrit - EffectiveCurCycle - 1)
                    : 0U;
            unsigned I0Future =
                CurHasI0 ? UnschedI0 : (UnschedI0 > 1 ? UnschedI0 - 1 : 0U);
            unsigned MemFuture =
                ((UnschedStores > 0 && CurStores >= Limits.MaxMStore) ||
                 (UnschedLoads > 0 && CurLoads >= Limits.MaxMLoad))
                    ? 1U
                    : 0U;
            unsigned MinFutureCycles =
                std::max({CritFuture, I0Future, MemFuture});
            if (HasUnschedRet && MinFutureCycles >= 1 &&
                (N - ScheduledCount) <= MaxCycleOps * MinFutureCycles)
              continue;
          }
        }

        // Co-issue a non-latency-ready op whenever stalling CurOps adds zero
        // cycles to the region's critical path:
        //  - For a 1-cycle stall, only ops in CurOps with an in-region
        //    positive-latency consumer (MaxPktInternalHeight) can delay region
        //    completion; a live-out load or store with no in-region consumer
        //    does not delay region exit when paired with a 1-cycle-stall op.
        //  - For longer stalls (>= 2), compare against full MaxPktHeight.
        unsigned NodeStall = (Node.LatencyReadyCycle > CurCycle)
                                 ? (Node.LatencyReadyCycle - CurCycle)
                                 : 0U;
        unsigned EffectivePktHeight =
            (NodeStall == 1) ? MaxPktInternalHeight : MaxPktHeight;
        if (!CurOps.empty() && NodeStall > CycleStall &&
            Node.Height < EffectivePktHeight && (ScheduledCount + 1 < N)) {
          bool ZeroCritImpact =
              (NodeStall <= 2 &&
               (CurCycle + NodeStall + EffectivePktHeight) <= RemainingCrit);
          if (!ZeroCritImpact)
            continue;
        }

        // Architectural DV gate via shared IA64MCChecker.
        if (!CurOps.empty()) {
          if (Checker.requiresStopAfterPrev())
            break;
          Diags.clear();
          if (Checker.checkInstruction(Node.TempMC, TII, Diags))
            continue;
        }

        // Subtarget-exact 2-bundle dispersal & template check with A-type M<->I
        // swapping, multi-way .mbb/.bbb packing, and intra-cycle ordering.
        SmallVector<const DAGNode *, MaxCycleOps> TrialOps = CurOps;
        TrialOps.push_back(&Node);
        const bool TrialHasChkS = CycleHasChkS || Node.IsChkS;
        IA64MCChecker FreshChk;
        FreshChk.setItanium1(STI.isItanium1());
        std::array<uint8_t, MaxCycleOps> PredMask;
        computeIntraCyclePredMask(TrialOps, TrialHasChkS ? FreshChk : Checker,
                                  BatchAA, /*PreserveExactOrder=*/false,
                                  PredMask);
        CyclePlan TrialPlan;
        if (!tryAssignTwoBundleTemplates(TrialOps, PredMask, Limits, TrialPlan,
                                         /*AllowTwoBundles=*/true,
                                         /*AllowMultiBranch=*/true))
          continue;

        // If template slot assignment reordered ops relative to pick order,
        // replay the exact emitted slot sequence through IA64MCChecker to
        // guarantee 100% DV equivalence with llvm-ias.
        bool Reorders =
            planReordersOps(TrialPlan, static_cast<unsigned>(TrialOps.size()));
        if (TrialHasChkS) {
          unsigned ChkCount = 0;
          for (const DAGNode *Op : TrialOps)
            if (Op->IsChkS)
              ++ChkCount;
          bool EmitsPreLabel = false;
          bool FrontLoaded =
              isFrontLoadedChkSPlan(TrialOps, TrialPlan, false, &EmitsPreLabel);
          if (!FrontLoaded &&
              (ChkCount > 1 ||
               !verifyPostChkSTailInSlotOrder(TrialOps, TrialPlan))) {
            CyclePlan FrontPlan;
            if (!tryAssignTwoBundleTemplates(TrialOps, PredMask, Limits,
                                             FrontPlan,
                                             /*AllowTwoBundles=*/true,
                                             /*AllowMultiBranch=*/true,
                                             /*RequireFrontLoadedChkS=*/true))
              continue;
            TrialPlan = FrontPlan;
            FrontLoaded = isFrontLoadedChkSPlan(TrialOps, TrialPlan, false,
                                                &EmitsPreLabel);
            Reorders = planReordersOps(TrialPlan,
                                       static_cast<unsigned>(TrialOps.size()));
          }
          if (EmitsPreLabel) {
            // Front-loaded chk.s emits `$Lchk_res:` before Bundle 0, which
            // resets predicate-mutex state in llvm-ias; verify the full cycle
            // from a fresh IA64MCChecker.
            if (!verifyPlanInEmittedSlotOrder(FreshChk, TrialOps, TrialPlan,
                                              TII))
              continue;
          } else if (Reorders && !verifyPlanInEmittedSlotOrder(
                                     CycleStartChecker, TrialOps, TrialPlan,
                                     TII)) {
            continue;
          }
        } else if (Reorders && !verifyPlanInEmittedSlotOrder(
                                   CycleStartChecker, TrialOps, TrialPlan,
                                   TII)) {
          continue;
        }

        // Commit Node to the current cycle!
        // If NodeStall extends CycleStall, update downstream ready cycles of
        // already-committed ops in CurOps to reflect the true issue cycle.
        if (NodeStall > CycleStall) {
          unsigned NewIssueCycle = CurCycle + NodeStall;
          for (const DAGNode *PrevN : CurOps) {
            DAGNode &MutPrev = DAG.Nodes[PrevN->Index];
            MutPrev.ScheduledCycle = NewIssueCycle;
            if (NewIssueCycle + MutPrev.Height > MaxInFlightFinish)
              MaxInFlightFinish = NewIssueCycle + MutPrev.Height;
            for (const DAGNode::Edge &E : MutPrev.Succs) {
              if (E.Latency == 0)
                continue;
              DAGNode &Succ = DAG.Nodes[E.Succ];
              if (Succ.Scheduled)
                continue;
              Succ.MinCycle = std::max(Succ.MinCycle, NewIssueCycle + 1U);
              Succ.LatencyReadyCycle =
                  std::max(Succ.LatencyReadyCycle, NewIssueCycle + E.Latency);
            }
          }
          CycleStall = NodeStall;
        }

        CurOps.push_back(&Node);
        CurPlan = TrialPlan;
        CurPlanReordered = Reorders;
        if (Node.Height > MaxPktHeight)
          MaxPktHeight = Node.Height;
        if (hasPositiveLatSucc(Node) && Node.Height > MaxPktInternalHeight)
          MaxPktInternalHeight = Node.Height;
        Checker.recordInstruction(Node.TempMC, TII);

        // Remove Idx from Ready and immediately release any 0-cycle successors
        // (e.g., cmp -> br, mov b -> br, multi-way br -> br, arg -> call, WAR)
        // into this cycle.
        auto RIt = llvm::find(Ready, Idx);
        assert(RIt != Ready.end());
        Ready.erase(RIt);
        releaseSuccessors(Idx, CurCycle + CycleStall);

        PickedAny = true;
        if (Node.IsChkS)
          CycleHasChkS = true;
        if (Node.MustCloseCycle || Node.IsUncondBranch || Node.MustBeSlot2) {
          CycleClosed = true;
        } else if (Node.IsRealBranch) {
          BranchesInCycle.push_back(&Node);
          if (BranchesInCycle.size() >= Limits.MaxB)
            CycleClosed = true;
        }
        break;
      }

      if (!PickedAny)
        break;
    }

    assert(!CurOps.empty() && "Scheduler must make progress every cycle");
    const bool PreLabelChkS =
        CycleHasChkS && emitsPreCycleChkResumeLabel(CurOps, CurPlan);
    if (PreLabelChkS) {
      IA64MCChecker FreshChk;
      FreshChk.setItanium1(STI.isItanium1());
      verifyPlanInEmittedSlotOrder(FreshChk, CurOps, CurPlan, TII, &Checker);
    } else if (CurPlanReordered) {
      verifyPlanInEmittedSlotOrder(CycleStartChecker, CurOps, CurPlan, TII,
                                   &Checker);
    }
    ++NumCyclesScheduled;
    if (CurOps.size() == 6)
      ++NumSixOpCycles;
    if (BranchesInCycle.size() >= 2)
      ++NumMultiWayBranchCycles;

    ScheduledCycle SC;
    SC.Plan = CurPlan;
    SC.Ops = CurOps;
    SC.IssueTime = CurCycle + CycleStall;
    EmittedCycles.push_back(std::move(SC));

    Checker.resetGroup();
    if (CycleHasChkS && !PreLabelChkS)
      Checker.clearPredRelations();
    CurCycle += CycleStall + 1;
  }
}

void IA64VLIWBundlerScheduler::balanceCyclesBeforeDP(
    const RegionDAG &DAG, SmallVectorImpl<ScheduledCycle> &Cycles,
    ArrayRef<PendingMeta> RegionMetas, const MachinePredicateGraph &MPG,
    const IA64MCChecker &RegionStartChecker, IA64MCChecker &RegionEndChecker,
    BatchAAResults *BatchAA) {
  if (Cycles.size() < 2)
    return;

  auto hasMetaBarrierBetween = [&](const ScheduledCycle &C0,
                                   const ScheduledCycle &C1) -> bool {
    if (RegionMetas.empty())
      return false;
    unsigned MinAll = std::numeric_limits<unsigned>::max();
    unsigned MaxAll = 0;
    for (const DAGNode *N : C0.Ops) {
      MinAll = std::min(MinAll, N->Index);
      MaxAll = std::max(MaxAll, N->Index);
    }
    for (const DAGNode *N : C1.Ops) {
      MinAll = std::min(MinAll, N->Index);
      MaxAll = std::max(MaxAll, N->Index);
    }
    for (const PendingMeta &PM : RegionMetas) {
      if (!PM.MI->isImplicitDef() && !PM.MI->isCFIInstruction())
        continue;
      if (PM.OrigRegionPos > MinAll && PM.OrigRegionPos <= MaxAll)
        return true;
    }
    return false;
  };

  auto cycleHasChkS = [](const ScheduledCycle &C) -> bool {
    for (const DAGNode *N : C.Ops)
      if (N->IsChkS)
        return true;
    return false;
  };

  auto cycleClosesEarly = [](const ScheduledCycle &C) -> bool {
    for (const DAGNode *N : C.Ops)
      if (N->IsRealBranch || N->MustCloseCycle || N->StopAfter)
        return true;
    return false;
  };

  auto isMovableOp = [](const DAGNode *N) -> bool {
    return !N->MustBeFirst && !N->MustBeLast && !N->MustCloseCycle &&
           !N->StopAfter && !N->StopBefore && !N->IsRealBranch &&
           !N->IsMemFence && !N->IsChkS && !N->IsFrameSetup &&
           !N->IsFrameDestroy && !N->HasRegMask && !N->TouchesAllPRs;
  };

  auto tryBuildCycle = [&](ArrayRef<const DAGNode *> Ops,
                           const IA64MCChecker &StartChk, CyclePlan &OutPlan,
                           IA64MCChecker &OutChk) -> bool {
    if (Ops.empty() || Ops.size() > MaxCycleOps)
      return false;
    bool HasChkS = false;
    // Validate multi-way branch packability if >= 2 branches coexist.
    SmallVector<const DAGNode *, 3> Brs;
    for (const DAGNode *N : Ops) {
      if (N->IsChkS)
        HasChkS = true;
      if (N->IsRealBranch) {
        for (const DAGNode *PrevBr : Brs)
          if (!areBranchesPackableTogether(*PrevBr, *N, MPG, StartChk,
                                           &Pattern2CoIssueCalls))
            return false;
        Brs.push_back(N);
      }
    }
    if (HasChkS) {
      for (const DAGNode *N : Ops)
        if (!N->IsChkS && !isLegalAfterFrontLoadedChkS(*N))
          return false;
    }
    IA64MCChecker BaseChk = StartChk;
    if (HasChkS)
      BaseChk.clearPredRelations();
    std::array<uint8_t, MaxCycleOps> PredMask;
    computeIntraCyclePredMask(Ops, BaseChk, BatchAA,
                              /*PreserveExactOrder=*/false, PredMask);
    if (!tryAssignTwoBundleTemplates(Ops, PredMask, Limits, OutPlan,
                                     /*AllowTwoBundles=*/true,
                                     /*AllowMultiBranch=*/true,
                                     /*RequireFrontLoadedChkS=*/HasChkS))
      return false;
    bool EmitsPreLabel = false;
    if (HasChkS && !isFrontLoadedChkSPlan(Ops, OutPlan, false, &EmitsPreLabel))
      return false;
    if (!verifyPlanInEmittedSlotOrder(BaseChk, Ops, OutPlan, TII, &OutChk))
      return false;
    OutChk.resetGroup();
    if (HasChkS && !EmitsPreLabel)
      OutChk.clearPredRelations();
    return true;
  };

  auto verifySuffix = [&](unsigned StartIdx, IA64MCChecker Chk) -> bool {
    for (unsigned I = StartIdx; I < Cycles.size(); ++I) {
      const bool HasChk = cycleHasChkS(Cycles[I]);
      const bool PreLabel =
          HasChk && emitsPreCycleChkResumeLabel(Cycles[I].Ops, Cycles[I].Plan,
                                                Cycles[I].StartsWithFusedBundle);
      if (PreLabel)
        Chk.clearPredRelations();
      if (!verifyPlanInEmittedSlotOrder(Chk, Cycles[I].Ops, Cycles[I].Plan,
                                        TII, &Chk))
        return false;
      Chk.resetGroup();
      if (HasChk && !PreLabel)
        Chk.clearPredRelations();
    }
    return true;
  };

  // Precompute reverse DAG edges (Preds[To] = {(From, Latency)}) so canPullUpOp
  // verifies predecessor latencies across ALL earlier cycles 0..K in O(deg).
  SmallVector<SmallVector<std::pair<unsigned, uint16_t>, 4>, 32> NodePreds(
      DAG.Nodes.size());
  for (unsigned U = 0, E = static_cast<unsigned>(DAG.Nodes.size()); U < E; ++U) {
    for (const DAGNode::Edge &Edge : DAG.Nodes[U].Succs)
      NodePreds[Edge.Succ].push_back({U, Edge.Latency});
  }

  SmallVector<unsigned, 32> NodeToCycle(DAG.Nodes.size(), 0);
  auto rebuildNodeToCycle = [&]() {
    for (unsigned C = 0; C < Cycles.size(); ++C)
      for (const DAGNode *N : Cycles[C].Ops)
        NodeToCycle[N->Index] = C;
  };

  auto canDeferOp = [&](unsigned K, unsigned OpPos) -> bool {
    const DAGNode *X = Cycles[K].Ops[OpPos];
    if (!isMovableOp(X))
      return false;
    const unsigned NextIssue = Cycles[K + 1].IssueTime;
    for (const DAGNode::Edge &E : X->Succs) {
      unsigned SuccCyc = NodeToCycle[E.Succ];
      if (SuccCyc == K)
        return false;
      if (SuccCyc == K + 1) {
        if (E.Latency > 0)
          return false;
      } else if (SuccCyc > K + 1 && E.Latency > 0) {
        if (Cycles[SuccCyc].IssueTime < NextIssue + E.Latency)
          return false;
      }
    }
    return true;
  };

  auto canPullUpOp = [&](unsigned K, unsigned OpPos) -> bool {
    if (cycleClosesEarly(Cycles[K]))
      return false;
    const DAGNode *Y = Cycles[K + 1].Ops[OpPos];
    if (!isMovableOp(Y))
      return false;
    const unsigned TargetIssue = Cycles[K].IssueTime;
    for (auto [PredIdx, Lat] : NodePreds[Y->Index]) {
      unsigned PredCyc = NodeToCycle[PredIdx];
      if (PredCyc == K + 1)
        return false; // Cannot jump above an intra-cycle predecessor in K+1.
      if (PredCyc == K) {
        if (Lat > 0)
          return false;
      } else if (PredCyc < K && Lat > 0) {
        if (Cycles[PredCyc].IssueTime + Lat > TargetIssue)
          return false; // Would stall Cycle K waiting on an earlier producer.
      }
    }
    return true;
  };

  auto isIndirectBrTargetFedInNextCycle = [&](const DAGNode *X,
                                              unsigned K) -> bool {
    if (!X->IsIndirectBrTargetMov)
      return false;
    for (const DAGNode::Edge &E : X->Succs) {
      if (E.IsDataDep && E.Latency == 0 && NodeToCycle[E.Succ] == K + 1 &&
          isIndirectBranchOrCall(*DAG.Nodes[E.Succ].MI))
        return true;
    }
    return false;
  };

  auto wouldCollapseIndirectBrTarget = [&](unsigned K) -> bool {
    for (const DAGNode *X : Cycles[K].Ops)
      if (isIndirectBrTargetFedInNextCycle(X, K))
        return true;
    return false;
  };

  // Run up to 2 sweeps so cascading 1-op eliminations converge cleanly in O(M).
  for (unsigned Pass = 0; Pass < 2; ++Pass) {
    bool PassChanged = false;
    rebuildNodeToCycle();
    IA64MCChecker RunningChk = RegionStartChecker;

    for (unsigned K = 0; K + 1 < Cycles.size();) {
      ScheduledCycle &C0 = Cycles[K];
      ScheduledCycle &C1 = Cycles[K + 1];

      auto advanceRunningChk = [&]() {
        const bool HasChk = cycleHasChkS(Cycles[K]);
        const bool PreLabel =
            HasChk && emitsPreCycleChkResumeLabel(
                          Cycles[K].Ops, Cycles[K].Plan,
                          Cycles[K].StartsWithFusedBundle);
        if (PreLabel)
          RunningChk.clearPredRelations();
        verifyPlanInEmittedSlotOrder(RunningChk, Cycles[K].Ops, Cycles[K].Plan,
                                     TII, &RunningChk);
        RunningChk.resetGroup();
        if (HasChk && !PreLabel)
          RunningChk.clearPredRelations();
        ++K;
      };

      if (C0.IsCarryOverBody || C1.IsCarryOverBody ||
          C0.StartsWithFusedBundle || C1.StartsWithFusedBundle ||
          hasMetaBarrierBetween(C0, C1)) {
        advanceRunningChk();
        continue;
      }

      const unsigned K0 = static_cast<unsigned>(C0.Ops.size());
      const unsigned K1 = static_cast<unsigned>(C1.Ops.size());
      const bool MergedHasChkS = cycleHasChkS(C0) || cycleHasChkS(C1);
      bool DidMove = false;

      // 0. Coalesce two adjacent cycles (K0 + K1 <= 6) into one single cycle
      //    with zero latency regression and <= OrigBdls bundles (including
      //    1+1/1+2/2+1 bundle-saving merges, 2+2 -> 4, 1+3 / 3+1 -> 4, 2+3 -> 5,
      //    3+3 -> 6, and front-loaded chk.s merges).
      if (!DidMove && K0 + K1 <= MaxCycleOps) {
        bool AllCanMerge = true;
        bool AnyPRWriterInC0 = false;
        bool AnyLiveOutLoadInC0 = false;
        const unsigned NextIssue = C1.IssueTime;
        for (const DAGNode *X : C0.Ops) {
          bool MovableNonR12Epi =
              X->IsFrameDestroy && !X->IsEarlyEpilogueRestore &&
              !X->MustBeFirst && !X->MustBeLast && !X->MustCloseCycle &&
              !X->StopAfter && !X->StopBefore && !X->IsRealBranch &&
              !X->IsMemFence && !X->HasRegMask && !X->TouchesAllPRs &&
              !X->MI->definesRegister(IA64::R12, &TRI);
          if (!isMovableOp(X) && !X->IsChkS && !MovableNonR12Epi) {
            AllCanMerge = false;
            break;
          }
          if (X->WritesAnyPR)
            AnyPRWriterInC0 = true;
          bool HasInRegionPosLatSucc = false;
          for (const DAGNode::Edge &E : X->Succs) {
            unsigned SuccCyc = NodeToCycle[E.Succ];
            if (SuccCyc == K)
              continue;
            if (SuccCyc == K + 1) {
              if (E.Latency > 0) {
                AllCanMerge = false;
                break;
              }
            } else if (SuccCyc > K + 1 && E.Latency > 0) {
              if (E.IsDataDep)
                HasInRegionPosLatSucc = true;
              if (Cycles[SuccCyc].IssueTime < NextIssue + E.Latency) {
                AllCanMerge = false;
                break;
              }
            }
          }
          if (X->MI->mayLoad() && !X->IsChkS && !HasInRegionPosLatSucc)
            AnyLiveOutLoadInC0 = true;
          if (!AllCanMerge)
            break;
        }
        if (AllCanMerge) {
          SmallVector<const DAGNode *, MaxCycleOps> MergedOps(C0.Ops.begin(),
                                                              C0.Ops.end());
          MergedOps.append(C1.Ops.begin(), C1.Ops.end());
          CyclePlan MergedPlan;
          IA64MCChecker AfterC1Chk;
          if (tryBuildCycle(MergedOps, RunningChk, MergedPlan, AfterC1Chk)) {
            unsigned OrigBdls = C0.Plan.NumBundles + C1.Plan.NumBundles;
            bool SavesBundle = MergedPlan.NumBundles < OrigBdls;
            bool Allow4Op =
                (EnableCrossBranchCoalesce4Op && cycleClosesEarly(C1)) ||
                (EnableCoalesce13Cycles && (K0 == 1 || K1 == 1)) ||
                (EnableCoalesce22Cycles && K0 == 2 && K1 == 2);
            unsigned MinMergeOps = Allow4Op ? 4U : 5U;
            bool SavesCycle = (MergedPlan.NumBundles == OrigBdls) &&
                              (K0 + K1 >= MinMergeOps) && !AnyLiveOutLoadInC0;
            // Preserve `mov b6` separation when C1 already sits in a multi-cycle
            // latency shadow behind C0 (hoisting is free in hardware cycles).
            bool BlockShadowB6Collapse =
                C1.IssueTime > C0.IssueTime + 1 &&
                wouldCollapseIndirectBrTarget(K);
            if (!BlockShadowB6Collapse && (SavesBundle || SavesCycle) &&
                (!(AnyPRWriterInC0 || MergedHasChkS) ||
                 verifySuffix(K + 2, AfterC1Chk))) {
              C1.Ops = std::move(MergedOps);
              C1.Plan = MergedPlan;
              Cycles.erase(Cycles.begin() + K);
              rebuildNodeToCycle();
              ++NumCycleBalanceMoves;
              PassChanged = true;
              DidMove = true;
              continue;
            }
          }
        }
      }

      // 0b. Pull all ops of C1 (including a branch/call/ret tail) up into C0
      //     when every op in C1 is already latency-ready at C0.IssueTime and
      //     the merged cycle saves a bundle or turns two cycles into one
      //     4..6-op cycle with zero latency regression.
      if (!DidMove && K0 + K1 <= MaxCycleOps && !cycleClosesEarly(C0)) {
        bool AllCanPull = true;
        bool AnyPRWriterInC1 = false;
        const unsigned TargetIssue = C0.IssueTime;
        for (const DAGNode *Y : C1.Ops) {
          if (Y->MustBeFirst || Y->StopBefore || Y->IsMemFence ||
              Y->IsFrameSetup || Y->TouchesAllPRs) {
            AllCanPull = false;
            break;
          }
          if (Y->WritesAnyPR)
            AnyPRWriterInC1 = true;
          for (auto [PredIdx, Lat] : NodePreds[Y->Index]) {
            unsigned PredCyc = NodeToCycle[PredIdx];
            if (PredCyc == K + 1)
              continue; // Moving together with its intra-cycle predecessor.
            if (PredCyc == K) {
              if (Lat > 0) {
                AllCanPull = false;
                break;
              }
            } else if (PredCyc < K && Lat > 0) {
              if (Cycles[PredCyc].IssueTime + Lat > TargetIssue) {
                AllCanPull = false;
                break;
              }
            }
          }
          if (!AllCanPull)
            break;
        }
        if (AllCanPull) {
          SmallVector<const DAGNode *, MaxCycleOps> MergedOps(C0.Ops.begin(),
                                                              C0.Ops.end());
          MergedOps.append(C1.Ops.begin(), C1.Ops.end());
          CyclePlan MergedPlan;
          IA64MCChecker AfterC0Chk;
          if (tryBuildCycle(MergedOps, RunningChk, MergedPlan, AfterC0Chk)) {
            unsigned OrigBdls = C0.Plan.NumBundles + C1.Plan.NumBundles;
            bool SavesBundle = MergedPlan.NumBundles < OrigBdls;
            bool Allow4Op =
                (EnableCrossBranchCoalesce4Op && cycleClosesEarly(C1)) ||
                (EnableCoalesce13Cycles && (K0 == 1 || K1 == 1)) ||
                (EnableCoalesce22Cycles && K0 == 2 && K1 == 2);
            unsigned MinMergeOps = Allow4Op ? 4U : 5U;
            bool SavesCycle = (MergedPlan.NumBundles == OrigBdls) &&
                              (K0 + K1 >= MinMergeOps);
            bool BlockShadowB6Collapse =
                C1.IssueTime > C0.IssueTime + 1 &&
                wouldCollapseIndirectBrTarget(K);
            if (!BlockShadowB6Collapse && (SavesBundle || SavesCycle) &&
                (!(AnyPRWriterInC1 || MergedHasChkS) ||
                 verifySuffix(K + 2, AfterC0Chk))) {
              C0.Ops = std::move(MergedOps);
              C0.Plan = MergedPlan;
              Cycles.erase(Cycles.begin() + K + 1);
              rebuildNodeToCycle();
              ++NumCycleBalanceMoves;
              PassChanged = true;
              DidMove = true;
              continue;
            }
          }
        }
      }

      if (MergedHasChkS) {
        advanceRunningChk();
        continue;
      }

      // 1. Eliminate a 1-op C0 completely by deferring its sole op into C1
      //    without increasing C1's bundle count (saves 1 bundle + 1 cycle).
      if (!DidMove && K0 == 1 && K1 < MaxCycleOps && canDeferOp(K, 0) &&
          !(isIndirectBrTargetFedInNextCycle(C0.Ops[0], K) &&
            C1.IssueTime > C0.IssueTime + 1)) {
        const DAGNode *X = C0.Ops[0];
        SmallVector<const DAGNode *, MaxCycleOps> NewOps1;
        NewOps1.push_back(X);
        NewOps1.append(C1.Ops.begin(), C1.Ops.end());
        CyclePlan NewPlan1;
        IA64MCChecker AfterC1Chk;
        if (tryBuildCycle(NewOps1, RunningChk, NewPlan1, AfterC1Chk) &&
            NewPlan1.NumBundles <= C1.Plan.NumBundles &&
            (!X->WritesAnyPR || verifySuffix(K + 2, AfterC1Chk))) {
          C1.Ops = std::move(NewOps1);
          C1.Plan = NewPlan1;
          Cycles.erase(Cycles.begin() + K);
          rebuildNodeToCycle();
          ++NumCycleBalanceMoves;
          PassChanged = true;
          DidMove = true;
          continue; // Re-inspect new Cycles[K] at same RunningChk!
        }
      }

      // 2. Eliminate a 1-op C1 completely by pulling its sole op up into C0
      //    without increasing C0's bundle count (saves 1 bundle + 1 cycle).
      if (!DidMove && K1 == 1 && K0 < MaxCycleOps && canPullUpOp(K, 0)) {
        const DAGNode *Y = C1.Ops[0];
        SmallVector<const DAGNode *, MaxCycleOps> NewOps0(C0.Ops.begin(),
                                                          C0.Ops.end());
        NewOps0.push_back(Y);
        CyclePlan NewPlan0;
        IA64MCChecker AfterC0Chk;
        if (tryBuildCycle(NewOps0, RunningChk, NewPlan0, AfterC0Chk) &&
            NewPlan0.NumBundles <= C0.Plan.NumBundles &&
            (!Y->WritesAnyPR || verifySuffix(K + 2, AfterC0Chk))) {
          C0.Ops = std::move(NewOps0);
          C0.Plan = NewPlan0;
          Cycles.erase(Cycles.begin() + K + 1);
          rebuildNodeToCycle();
          ++NumCycleBalanceMoves;
          PassChanged = true;
          DidMove = true;
          continue; // Re-inspect expanded Cycles[K] with new Cycles[K+1]!
        }
      }

      // 3. Shrink a 2-bundle C0 (2..4 ops) down to 1 bundle by deferring 1 op
      //    into C1 without growing C1's bundle count (saves 1 full bundle).
      if (!DidMove && C0.Plan.NumBundles == 2 && K0 >= 2 && K0 <= 4 &&
          K1 < MaxCycleOps) {
        for (unsigned I = 0; I < K0; ++I) {
          if (!canDeferOp(K, I) ||
              isIndirectBrTargetFedInNextCycle(C0.Ops[I], K))
            continue;
          const DAGNode *X = C0.Ops[I];
          SmallVector<const DAGNode *, MaxCycleOps> NewOps0;
          for (unsigned J = 0; J < K0; ++J)
            if (J != I)
              NewOps0.push_back(C0.Ops[J]);
          SmallVector<const DAGNode *, MaxCycleOps> NewOps1;
          NewOps1.push_back(X);
          NewOps1.append(C1.Ops.begin(), C1.Ops.end());
          CyclePlan NewPlan0, NewPlan1;
          IA64MCChecker AfterC0Chk, AfterC1Chk;
          if (tryBuildCycle(NewOps0, RunningChk, NewPlan0, AfterC0Chk) &&
              NewPlan0.NumBundles == 1 &&
              tryBuildCycle(NewOps1, AfterC0Chk, NewPlan1, AfterC1Chk) &&
              NewPlan1.NumBundles <= C1.Plan.NumBundles &&
              (!X->WritesAnyPR || verifySuffix(K + 2, AfterC1Chk))) {
            C0.Ops = std::move(NewOps0);
            C0.Plan = NewPlan0;
            C1.Ops = std::move(NewOps1);
            C1.Plan = NewPlan1;
            NodeToCycle[X->Index] = K + 1;
            ++NumCycleBalanceMoves;
            PassChanged = true;
            DidMove = true;
            break;
          }
        }
      }

      // 4. Shrink a 2-bundle C1 (2..4 ops) down to 1 bundle by pulling 1 op up
      //    into C0 without growing C0's bundle count (saves 1 full bundle).
      //    Try indirect-branch `mov b6` ops first to increase B-unit lead time.
      if (!DidMove && C1.Plan.NumBundles == 2 && K1 >= 2 && K1 <= 4 &&
          K0 < MaxCycleOps) {
        for (unsigned Phase = 0; Phase < 2 && !DidMove; ++Phase) {
          for (unsigned I = 0; I < K1; ++I) {
            if ((Phase == 0) != C1.Ops[I]->IsIndirectBrTargetMov)
              continue;
            if (!canPullUpOp(K, I))
              continue;
            const DAGNode *Y = C1.Ops[I];
            SmallVector<const DAGNode *, MaxCycleOps> NewOps0(C0.Ops.begin(),
                                                              C0.Ops.end());
            NewOps0.push_back(Y);
            SmallVector<const DAGNode *, MaxCycleOps> NewOps1;
            for (unsigned J = 0; J < K1; ++J)
              if (J != I)
                NewOps1.push_back(C1.Ops[J]);
            CyclePlan NewPlan0, NewPlan1;
            IA64MCChecker AfterC0Chk, AfterC1Chk;
            if (tryBuildCycle(NewOps0, RunningChk, NewPlan0, AfterC0Chk) &&
                NewPlan0.NumBundles <= C0.Plan.NumBundles &&
                tryBuildCycle(NewOps1, AfterC0Chk, NewPlan1, AfterC1Chk) &&
                NewPlan1.NumBundles == 1 &&
                (!Y->WritesAnyPR || verifySuffix(K + 2, AfterC1Chk))) {
              C0.Ops = std::move(NewOps0);
              C0.Plan = NewPlan0;
              C1.Ops = std::move(NewOps1);
              C1.Plan = NewPlan1;
              NodeToCycle[Y->Index] = K;
              ++NumCycleBalanceMoves;
              PassChanged = true;
              DidMove = true;
              break;
            }
          }
        }
      }

      // 4b. Shrink a 2-bundle C0 (4..5 ops) + 1-op C1 down to 2 full/compact
      //     1-bundle cycles (e.g. 5+1 -> 3+3, 4+1 -> 2+3) by deferring 2
      //     independent movable ops with zero latency slip (saves 1 bundle).
      if (!DidMove && C0.Plan.NumBundles == 2 && C1.Plan.NumBundles == 1 &&
          (K0 == 4 || K0 == 5) && K1 == 1) {
        for (unsigned I = 0; I < K0 && !DidMove; ++I) {
          if (!canDeferOp(K, I) ||
              isIndirectBrTargetFedInNextCycle(C0.Ops[I], K))
            continue;
          for (unsigned J = I + 1; J < K0; ++J) {
            if (!canDeferOp(K, J) ||
                isIndirectBrTargetFedInNextCycle(C0.Ops[J], K))
              continue;
            const DAGNode *XI = C0.Ops[I];
            const DAGNode *XJ = C0.Ops[J];
            SmallVector<const DAGNode *, MaxCycleOps> NewOps0;
            for (unsigned P = 0; P < K0; ++P)
              if (P != I && P != J)
                NewOps0.push_back(C0.Ops[P]);
            SmallVector<const DAGNode *, MaxCycleOps> NewOps1;
            NewOps1.push_back(XI);
            NewOps1.push_back(XJ);
            NewOps1.append(C1.Ops.begin(), C1.Ops.end());
            CyclePlan NewPlan0, NewPlan1;
            IA64MCChecker AfterC0Chk, AfterC1Chk;
            if (tryBuildCycle(NewOps0, RunningChk, NewPlan0, AfterC0Chk) &&
                NewPlan0.NumBundles == 1 &&
                tryBuildCycle(NewOps1, AfterC0Chk, NewPlan1, AfterC1Chk) &&
                NewPlan1.NumBundles == 1 &&
                ((!XI->WritesAnyPR && !XJ->WritesAnyPR) ||
                 verifySuffix(K + 2, AfterC1Chk))) {
              C0.Ops = std::move(NewOps0);
              C0.Plan = NewPlan0;
              C1.Ops = std::move(NewOps1);
              C1.Plan = NewPlan1;
              NodeToCycle[XI->Index] = K + 1;
              NodeToCycle[XJ->Index] = K + 1;
              ++NumCycleBalanceMoves;
              PassChanged = true;
              DidMove = true;
              break;
            }
          }
        }
      }

      // 4c. Mirror of 4b: shrink 1-op C0 + 2-bundle C1 (4..5 ops) down to
      //     two 1-bundle cycles (e.g. 1+5 -> 3+3, 1+4 -> 3+2) by pulling 2
      //     independent movable ops up into C0 (saves 1 full bundle).
      if (!DidMove && C0.Plan.NumBundles == 1 && C1.Plan.NumBundles == 2 &&
          K0 == 1 && (K1 == 4 || K1 == 5)) {
        for (unsigned I = 0; I < K1 && !DidMove; ++I) {
          if (!canPullUpOp(K, I))
            continue;
          for (unsigned J = I + 1; J < K1; ++J) {
            if (!canPullUpOp(K, J))
              continue;
            const DAGNode *YI = C1.Ops[I];
            const DAGNode *YJ = C1.Ops[J];
            SmallVector<const DAGNode *, MaxCycleOps> NewOps0(C0.Ops.begin(),
                                                              C0.Ops.end());
            NewOps0.push_back(YI);
            NewOps0.push_back(YJ);
            SmallVector<const DAGNode *, MaxCycleOps> NewOps1;
            for (unsigned P = 0; P < K1; ++P)
              if (P != I && P != J)
                NewOps1.push_back(C1.Ops[P]);
            CyclePlan NewPlan0, NewPlan1;
            IA64MCChecker AfterC0Chk, AfterC1Chk;
            if (tryBuildCycle(NewOps0, RunningChk, NewPlan0, AfterC0Chk) &&
                NewPlan0.NumBundles == 1 &&
                tryBuildCycle(NewOps1, AfterC0Chk, NewPlan1, AfterC1Chk) &&
                NewPlan1.NumBundles == 1 &&
                ((!YI->WritesAnyPR && !YJ->WritesAnyPR) ||
                 verifySuffix(K + 2, AfterC1Chk))) {
              C0.Ops = std::move(NewOps0);
              C0.Plan = NewPlan0;
              C1.Ops = std::move(NewOps1);
              C1.Plan = NewPlan1;
              NodeToCycle[YI->Index] = K;
              NodeToCycle[YJ->Index] = K;
              ++NumCycleBalanceMoves;
              PassChanged = true;
              DidMove = true;
              break;
            }
          }
        }
      }

      // 5. Unlock 0-NOP `.m;mi` fusion on (2-op C0) + (1-op M-only C1):
      //    deferring 1 I/A op from C0 into C1 turns `[M/A, I/A] + [M]` (2 bdl,
      //    unbridgeable via `.mi;i`) into `[M/A] + [M, I/A]` -> 1 `.m;mi` bdl!
      if (!DidMove && C0.Plan.NumBundles == 1 && C1.Plan.NumBundles == 1 &&
          K0 == 2 && K1 == 1 && C1.Ops[0]->Unit == IA64::UnitM &&
          !C1.Ops[0]->MustBeFirst && !C1.Ops[0]->MustCloseCycle &&
          !C1.Ops[0]->MustBeSlot2 && !C1.Ops[0]->IsRealBranch) {
        for (unsigned I = 0; I < 2; ++I) {
          const DAGNode *X = C0.Ops[I];
          const DAGNode *Keep = C0.Ops[1 - I];
          if (!IA64::unitFitsSlot(X->Unit, IA64::UnitI) ||
              !IA64::unitFitsSlot(Keep->Unit, IA64::UnitM) ||
              Keep->IsRealBranch || Keep->MustCloseCycle ||
              Keep->MustBeSlot2 || Keep->Unit == IA64::UnitX)
            continue;
          if (!canDeferOp(K, I))
            continue;
          // Ensure X has no 0-cycle ordering edge or PR-ordering constraint
          // forcing X before UnitM C1.Ops[0] (which prevents [M, I/A] `.m;mi`).
          if ((X->WritesAnyPR && C1.Ops[0]->QPIdx != 0) ||
              (C1.Ops[0]->WritesAnyPR && X->QPIdx != 0))
            continue;
          bool HasZeroEdgeToC1 = false;
          for (const DAGNode::Edge &E : X->Succs) {
            if (E.Succ == C1.Ops[0]->Index) {
              HasZeroEdgeToC1 = true;
              break;
            }
          }
          if (HasZeroEdgeToC1)
            continue;
          SmallVector<const DAGNode *, MaxCycleOps> NewOps0 = {Keep};
          SmallVector<const DAGNode *, MaxCycleOps> NewOps1 = {X, C1.Ops[0]};
          CyclePlan NewPlan0, NewPlan1;
          IA64MCChecker AfterC0Chk, AfterC1Chk;
          if (tryBuildCycle(NewOps0, RunningChk, NewPlan0, AfterC0Chk) &&
              NewPlan0.NumBundles == 1 &&
              tryBuildCycle(NewOps1, AfterC0Chk, NewPlan1, AfterC1Chk) &&
              NewPlan1.NumBundles == 1 && NewPlan1.SlotOpIdx[0][0] == 1 &&
              (!X->WritesAnyPR || verifySuffix(K + 2, AfterC1Chk))) {
            C0.Ops = std::move(NewOps0);
            C0.Plan = NewPlan0;
            C1.Ops = std::move(NewOps1);
            C1.Plan = NewPlan1;
            NodeToCycle[X->Index] = K + 1;
            ++NumCycleBalanceMoves;
            PassChanged = true;
            DidMove = true;
            break;
          }
        }
      }

      advanceRunningChk();
    }

    if (!PassChanged)
      break;
  }

  // Keep RegionEndChecker exact in case balancing collapsed Cycles down to 1.
  IA64MCChecker FinalChk = RegionStartChecker;
  for (const ScheduledCycle &C : Cycles) {
    const bool HasChk = cycleHasChkS(C);
    const bool PreLabel =
        HasChk &&
        emitsPreCycleChkResumeLabel(C.Ops, C.Plan, C.StartsWithFusedBundle);
    if (PreLabel)
      FinalChk.clearPredRelations();
    verifyPlanInEmittedSlotOrder(FinalChk, C.Ops, C.Plan, TII, &FinalChk);
    FinalChk.resetGroup();
    if (HasChk && !PreLabel)
      FinalChk.clearPredRelations();
  }
  RegionEndChecker = std::move(FinalChk);
}

void IA64VLIWBundlerScheduler::fuseMidBundleStops(
    SmallVectorImpl<ScheduledCycle> &Cycles, ArrayRef<PendingMeta> RegionMetas,
    bool PreserveOrder, const IA64MCChecker &RegionStartChecker,
    IA64MCChecker &RegionEndChecker, BatchAAResults *BatchAA) {
  const unsigned NumCycles = static_cast<unsigned>(Cycles.size());
  if (NumCycles < 2)
    return;

  enum class BridgeMode : uint8_t {
    Clean = 0,  // Ended cleanly on a 16-byte bundle boundary (`;;`)
    TailM = 1,  // 1 M/A op carried into Slot 0 of `.m;mi` (0x0A/0x0B)
    TailMI = 2, // 2 [M/A, I/A] or 1 [nop.m, I] op carried into `.mi;i` (0x02/0x03)
    NumModes = 3
  };
  constexpr unsigned NumModes = static_cast<unsigned>(BridgeMode::NumModes);

  struct FusionCost {
    unsigned Bundles = 0;
    unsigned Nops = 0;
    unsigned PartialBundles = 0;
    unsigned MidStops = 0;

    bool operator<(const FusionCost &RHS) const {
      if (Bundles != RHS.Bundles)
        return Bundles < RHS.Bundles;
      if (Nops != RHS.Nops)
        return Nops < RHS.Nops;
      if (PartialBundles != RHS.PartialBundles)
        return PartialBundles < RHS.PartialBundles;
      return MidStops < RHS.MidStops;
    }

    FusionCost operator+(const FusionCost &RHS) const {
      return {Bundles + RHS.Bundles, Nops + RHS.Nops,
              PartialBundles + RHS.PartialBundles, MidStops + RHS.MidStops};
    }
  };

  struct CarriedTail {
    uint8_t BaseMidT = 0;
    const DAGNode *PreSlots[2] = {nullptr, nullptr};
  };

  struct StepPlan {
    CyclePlan Plan;
    bool StartsWithFusedBundle = false;
    const DAGNode *FusedPreSlots[2] = {nullptr, nullptr};
    CarriedTail OutTail;
  };

  struct DPState {
    bool Reachable = false;
    FusionCost Cost;
    uint8_t PrevMode = 0;
    StepPlan Step;
  };

  auto addBundleCost = [](FusionCost &C, unsigned RealOps, unsigned MaxSlots,
                          bool IsMidStop) {
    C.Bundles += 1;
    unsigned Nops = (MaxSlots > RealOps) ? (MaxSlots - RealOps) : 0U;
    C.Nops += Nops;
    if (Nops > 0)
      C.PartialBundles += 1;
    if (IsMidStop)
      C.MidStops += 1;
  };

  auto computePlanCost = [&](const CyclePlan &Plan,
                             bool StartsWithFused,
                             const DAGNode *const FusedPre[2]) -> FusionCost {
    FusionCost C;
    for (unsigned B = 0; B < Plan.NumBundles; ++B) {
      const IA64::TemplateInfo &TI = IA64::getTemplateInfo(Plan.Templates[B]);
      unsigned RealOps = 0;
      for (unsigned S = 0; S < Plan.NumSlots[B]; ++S) {
        if (B == 0 && StartsWithFused && TI.MidStopSlot >= 0 &&
            static_cast<int>(S) <= TI.MidStopSlot) {
          if (FusedPre[S] != nullptr)
            ++RealOps;
        } else if (Plan.SlotOpIdx[B][S] >= 0) {
          ++RealOps;
        }
      }
      addBundleCost(C, RealOps, Plan.NumSlots[B], TI.MidStopSlot >= 0);
    }
    return C;
  };

  auto hasMetaBarrierBetween = [&](const ScheduledCycle &C0,
                                   const ScheduledCycle &C1) -> bool {
    if (RegionMetas.empty())
      return false;
    unsigned MinAll = std::numeric_limits<unsigned>::max();
    unsigned MaxAll = 0;
    for (const DAGNode *N : C0.Ops) {
      MinAll = std::min(MinAll, N->Index);
      MaxAll = std::max(MaxAll, N->Index);
    }
    for (const DAGNode *N : C1.Ops) {
      MinAll = std::min(MinAll, N->Index);
      MaxAll = std::max(MaxAll, N->Index);
    }
    for (const PendingMeta &PM : RegionMetas) {
      if (!PM.MI->isImplicitDef() && !PM.MI->isCFIInstruction())
        continue;
      if (PM.OrigRegionPos > MinAll && PM.OrigRegionPos <= MaxAll)
        return true;
    }
    return false;
  };

  auto cycleHasChkS = [](const ScheduledCycle &C) -> bool {
    for (const DAGNode *N : C.Ops)
      if (N->IsChkS)
        return true;
    return false;
  };

  auto isTailEligible = [](const DAGNode *N) -> bool {
    return !N->IsRealBranch && !N->MustCloseCycle && !N->MustBeSlot2 &&
           N->Unit != IA64::UnitX;
  };

  auto isPeelableOp = [](const DAGNode *N) -> bool {
    // STRICT SAFETY: Never fuse PlaceFirst (alloc/flushrs/loadrs),
    // PlaceLast/StopAfter/memfence, PlaceSlot2, branches, or X-unit into
    // post-stop slots 1..2 of a mid-stop bundle.
    return !N->MustBeFirst && !N->MustCloseCycle && !N->MustBeSlot2 &&
           !N->IsRealBranch && N->Unit != IA64::UnitX;
  };

  auto replayNode = [&](const DAGNode *N, IA64MCChecker &Chk) -> bool {
    SmallVector<std::string, 2> Diags;
    if (Chk.hasInstructionsInGroup()) {
      if (Chk.requiresStopAfterPrev())
        return false;
      Diags.clear();
      if (Chk.checkInstruction(N->TempMC, TII, Diags))
        return false;
    }
    Chk.recordInstruction(N->TempMC, TII);
    return true;
  };

  auto replayBundleSlots = [&](const CyclePlan &Plan, unsigned B,
                               unsigned SlotBegin, ArrayRef<const DAGNode *> Ops,
                               IA64MCChecker &Chk) -> bool {
    for (unsigned S = SlotBegin; S < Plan.NumSlots[B]; ++S) {
      int8_t Idx = Plan.SlotOpIdx[B][S];
      if (Idx >= 0 && !replayNode(Ops[Idx], Chk))
        return false;
    }
    return true;
  };

  auto isSuffixMask = [](uint8_t TailMask, unsigned CK,
                         const std::array<uint8_t, MaxCycleOps> &PredMask) {
    for (unsigned I = 0; I < CK; ++I) {
      if ((TailMask & (1U << I)) == 0 && (PredMask[I] & TailMask) != 0)
        return false;
    }
    return true;
  };

  std::vector<std::array<DPState, NumModes>> DP(NumCycles + 1);
  DP[0][static_cast<unsigned>(BridgeMode::Clean)].Reachable = true;

  // Keep only 6 rolling IA64MCChecker instances total (O(1) space).
  std::array<IA64MCChecker, NumModes> CurCheckers;
  std::array<IA64MCChecker, NumModes> NextCheckers;
  CurCheckers[static_cast<unsigned>(BridgeMode::Clean)] = RegionStartChecker;

  // Track the final cycle containing any FrameSetup op so mid-bundle stop
  // fusion never bridges across the SCRA `.prologue` -> `.body` boundary (which
  // must open on a clean 16-byte bundle boundary before any `.restore sp`).
  int LastFrameSetupCycle = -1;
  for (unsigned K = 0; K < NumCycles; ++K) {
    for (const DAGNode *N : Cycles[K].Ops) {
      if (N->IsFrameSetup) {
        LastFrameSetupCycle = static_cast<int>(K);
        break;
      }
    }
  }

  for (unsigned K = 0; K < NumCycles; ++K) {
    const ScheduledCycle &CK = Cycles[K];
    const unsigned NumOps = static_cast<unsigned>(CK.Ops.size());
    const bool HasChkS = cycleHasChkS(CK);

    bool CanBridgeOut = (K + 1 < NumCycles) && !CK.IsCarryOverBody &&
                        static_cast<int>(K) != LastFrameSetupCycle &&
                        !HasChkS && !cycleHasChkS(Cycles[K + 1]) &&
                        !hasMetaBarrierBetween(CK, Cycles[K + 1]);
    if (CanBridgeOut) {
      for (const DAGNode *N : CK.Ops) {
        if (N->IsRealBranch || N->MustCloseCycle || N->StopAfter) {
          CanBridgeOut = false;
          break;
        }
      }
    }

    auto relax = [&](BridgeMode OutMode, const FusionCost &CandCost,
                     unsigned InM, const StepPlan &Step,
                     const IA64MCChecker &PostChk) {
      unsigned OutM = static_cast<unsigned>(OutMode);
      DPState &Dst = DP[K + 1][OutM];
      if (!Dst.Reachable || CandCost < Dst.Cost) {
        Dst.Reachable = true;
        Dst.Cost = CandCost;
        Dst.PrevMode = static_cast<uint8_t>(InM);
        Dst.Step = Step;
        NextCheckers[OutM] = PostChk;
      }
    };

    for (unsigned InM = 0; InM < NumModes; ++InM) {
      const DPState &Src = DP[K][InM];
      if (!Src.Reachable)
        continue;

      const IA64MCChecker &BaseChk = CurCheckers[InM];

      if (InM == static_cast<unsigned>(BridgeMode::Clean)) {
        // Transition 1: Clean -> Clean (keep existing optimal CyclePlan).
        {
          IA64MCChecker PostChk = BaseChk;
          const bool PreLabel =
              HasChkS && emitsPreCycleChkResumeLabel(CK.Ops, CK.Plan);
          if (PreLabel)
            PostChk.clearPredRelations();
          bool OK = true;
          for (unsigned B = 0; B < CK.Plan.NumBundles && OK; ++B)
            OK = replayBundleSlots(CK.Plan, B, 0, CK.Ops, PostChk);
          if (OK) {
            PostChk.resetGroup();
            if (HasChkS && !PreLabel)
              PostChk.clearPredRelations();
            StepPlan SP;
            SP.Plan = CK.Plan;
            const DAGNode *NoPre[2] = {nullptr, nullptr};
            FusionCost Delta = computePlanCost(SP.Plan, false, NoPre);
            relax(BridgeMode::Clean, Src.Cost + Delta, InM, SP, PostChk);
          }
        }

        // Transition 2: Clean -> TailM / TailMI (carry 1 or 2 suffix ops out).
        if (CanBridgeOut && NumOps >= 1 && NumOps <= 5) {
          std::array<uint8_t, MaxCycleOps> PredMaskK;
          computeIntraCyclePredMask(CK.Ops, BaseChk, BatchAA, PreserveOrder,
                                    PredMaskK);

          auto tryEmitCleanToTail = [&](BridgeMode OutMode, uint8_t BaseMidT,
                                        uint8_t TailMask, int8_t PreIdx0,
                                        int8_t PreIdx1) {
            if (!isSuffixMask(TailMask, NumOps, PredMaskK))
              return;
            SmallVector<const DAGNode *, MaxCycleOps> PrefixOps;
            SmallVector<unsigned, MaxCycleOps> PrefixOrig;
            for (unsigned I = 0; I < NumOps; ++I) {
              if ((TailMask & (1U << I)) == 0) {
                PrefixOps.push_back(CK.Ops[I]);
                PrefixOrig.push_back(I);
              }
            }
            if (PrefixOps.size() > 3)
              return;
            // PreIdx1 always lands in Slot 1 of `.mi;i`, so MustBeFirst is
            // never legal there; PreIdx0 lands in Slot 0 only when PrefixOps
            // is empty.
            if (PreIdx1 >= 0 && CK.Ops[PreIdx1]->MustBeFirst)
              return;
            if (!PrefixOps.empty() && PreIdx0 >= 0 &&
                CK.Ops[PreIdx0]->MustBeFirst)
              return;

            StepPlan SP;
            SP.OutTail.BaseMidT = BaseMidT;
            SP.OutTail.PreSlots[0] = (PreIdx0 >= 0) ? CK.Ops[PreIdx0] : nullptr;
            SP.OutTail.PreSlots[1] = (PreIdx1 >= 0) ? CK.Ops[PreIdx1] : nullptr;

            IA64MCChecker PostChk = BaseChk;
            FusionCost Delta;

            if (PrefixOps.empty()) {
              SP.Plan.NumBundles = 0;
              // Single-bundle dispersal check for pre-stop tail alone.
              CyclePlan DispPlan;
              DispPlan.NumBundles = 1;
              DispPlan.Templates[0] = BaseMidT;
              DispPlan.NumSlots[0] = 3;
              DispPlan.SlotOpIdx[0][0] = PreIdx0;
              DispPlan.SlotOpIdx[0][1] = PreIdx1;
              DispPlan.SlotOpIdx[0][2] = -1;
              if (!fitsCycleDispersal(CK.Ops, DispPlan, Limits))
                return;
            } else {
              std::array<uint8_t, MaxCycleOps> PrefMask;
              PrefMask.fill(0);
              for (unsigned PI = 0; PI < PrefixOps.size(); ++PI)
                for (unsigned PJ = 0; PJ < PrefixOps.size(); ++PJ)
                  if (PJ != PI &&
                      (PredMaskK[PrefixOrig[PI]] & (1U << PrefixOrig[PJ])))
                    PrefMask[PI] |= static_cast<uint8_t>(1U << PJ);

              CyclePlan PrefPlan;
              if (!tryAssignTwoBundleTemplates(PrefixOps, PrefMask, Limits,
                                               PrefPlan,
                                               /*AllowTwoBundles=*/false,
                                               /*AllowMultiBranch=*/false))
                return;
              assert(PrefPlan.NumBundles == 1);

              // Remap prefix slot indices into CK.Ops and clear EndStop.
              SP.Plan.NumBundles = 1;
              SP.Plan.Templates[0] =
                  static_cast<uint8_t>(PrefPlan.Templates[0] & 0xFE);
              SP.Plan.NumSlots[0] = PrefPlan.NumSlots[0];
              for (unsigned S = 0; S < 3; ++S) {
                int8_t PIdx = PrefPlan.SlotOpIdx[0][S];
                SP.Plan.SlotOpIdx[0][S] =
                    (PIdx >= 0) ? static_cast<int8_t>(PrefixOrig[PIdx]) : -1;
              }

              // Verify combined 2-bundle dispersal [Prefix, OutBridge(pre-stop)].
              CyclePlan DispPlan = SP.Plan;
              DispPlan.NumBundles = 2;
              DispPlan.Templates[1] = BaseMidT;
              DispPlan.NumSlots[1] = 3;
              DispPlan.SlotOpIdx[1][0] = PreIdx0;
              DispPlan.SlotOpIdx[1][1] = PreIdx1;
              DispPlan.SlotOpIdx[1][2] = -1;
              if (!fitsCycleDispersal(CK.Ops, DispPlan, Limits))
                return;

              if (!replayBundleSlots(SP.Plan, 0, 0, CK.Ops, PostChk))
                return;
              const DAGNode *NoPre[2] = {nullptr, nullptr};
              Delta = computePlanCost(SP.Plan, false, NoPre);
            }

            if (PreIdx0 >= 0 && !replayNode(CK.Ops[PreIdx0], PostChk))
              return;
            if (PreIdx1 >= 0 && !replayNode(CK.Ops[PreIdx1], PostChk))
              return;
            PostChk.resetGroup();
            relax(OutMode, Src.Cost + Delta, InM, SP, PostChk);
          };

          // 2a. OutMode = TailM (.m;mi, 1 M/A op in Slot 0).
          if (NumOps <= 4) {
            for (unsigned I = 0; I < NumOps; ++I) {
              if (!isTailEligible(CK.Ops[I]) ||
                  !IA64::unitFitsSlot(CK.Ops[I]->Unit, IA64::UnitM))
                continue;
              tryEmitCleanToTail(BridgeMode::TailM, 0x0A,
                                 static_cast<uint8_t>(1U << I),
                                 static_cast<int8_t>(I), -1);
            }
          }

          // 2b. OutMode = TailMI (.mi;i, gated on !Limits.AvoidEvenMII).
          if (!Limits.AvoidEvenMII) {
            // 2-op tail [M/A, I/A] in Slots 0..1.
            if (NumOps >= 2) {
              for (unsigned I = 0; I < NumOps; ++I) {
                if (!isTailEligible(CK.Ops[I]) ||
                    !IA64::unitFitsSlot(CK.Ops[I]->Unit, IA64::UnitM))
                  continue;
                for (unsigned J = 0; J < NumOps; ++J) {
                  if (J == I || !isTailEligible(CK.Ops[J]) ||
                      !IA64::unitFitsSlot(CK.Ops[J]->Unit, IA64::UnitI))
                    continue;
                  if (PredMaskK[I] & (1U << J))
                    continue; // J must precede I -> cannot put I before J.
                  tryEmitCleanToTail(
                      BridgeMode::TailMI, 0x02,
                      static_cast<uint8_t>((1U << I) | (1U << J)),
                      static_cast<int8_t>(I), static_cast<int8_t>(J));
                }
              }
            }
            // 1-op true UnitI tail [nop.m, I] in Slot 1.
            if (NumOps <= 4) {
              for (unsigned I = 0; I < NumOps; ++I) {
                if (!isTailEligible(CK.Ops[I]) ||
                    CK.Ops[I]->Unit != IA64::UnitI)
                  continue;
                tryEmitCleanToTail(BridgeMode::TailMI, 0x02,
                                   static_cast<uint8_t>(1U << I), -1,
                                   static_cast<int8_t>(I));
              }
            }
          }
        }
        continue;
      }

      // Incoming bridge (TailM or TailMI): cannot bridge into a chk.s cycle.
      if (HasChkS || NumOps == 0)
        continue;

      const CarriedTail &InTail = Src.Step.OutTail;
      std::array<uint8_t, MaxCycleOps> PredMaskK;
      computeIntraCyclePredMask(CK.Ops, BaseChk, BatchAA, PreserveOrder,
                                PredMaskK);

      struct PeelOption {
        int8_t Slot1Idx = -1;
        int8_t Slot2Idx = -1;
        uint8_t PeeledMask = 0;
      };
      SmallVector<PeelOption, 20> PeelOptions;

      if (InTail.BaseMidT == 0x0A) {
        // .m;mi: peel 2 ops (Slot 1 = M/A, Slot 2 = I/A), or 1 op.
        for (unsigned I = 0; I < NumOps; ++I) {
          if (PredMaskK[I] != 0 || !isPeelableOp(CK.Ops[I]) ||
              !IA64::unitFitsSlot(CK.Ops[I]->Unit, IA64::UnitM))
            continue;
          uint8_t MaskI = static_cast<uint8_t>(1U << I);
          for (unsigned J = 0; J < NumOps; ++J) {
            if (J == I)
              continue;
            if ((PredMaskK[J] & ~MaskI) != 0 || !isPeelableOp(CK.Ops[J]) ||
                !IA64::unitFitsSlot(CK.Ops[J]->Unit, IA64::UnitI))
              continue;
            PeelOptions.push_back(
                {static_cast<int8_t>(I), static_cast<int8_t>(J),
                 static_cast<uint8_t>(MaskI | (1U << J))});
          }
        }
        for (unsigned I = 0; I < NumOps; ++I) {
          if (PredMaskK[I] != 0 || !isPeelableOp(CK.Ops[I]))
            continue;
          uint8_t MaskI = static_cast<uint8_t>(1U << I);
          if (IA64::unitFitsSlot(CK.Ops[I]->Unit, IA64::UnitM))
            PeelOptions.push_back({static_cast<int8_t>(I), -1, MaskI});
          else if (IA64::unitFitsSlot(CK.Ops[I]->Unit, IA64::UnitI))
            PeelOptions.push_back({-1, static_cast<int8_t>(I), MaskI});
        }
      } else {
        // .mi;i: peel 1 op into Slot 2 (I/A).
        for (unsigned I = 0; I < NumOps; ++I) {
          if (PredMaskK[I] != 0 || !isPeelableOp(CK.Ops[I]) ||
              !IA64::unitFitsSlot(CK.Ops[I]->Unit, IA64::UnitI))
            continue;
          PeelOptions.push_back(
              {-1, static_cast<int8_t>(I), static_cast<uint8_t>(1U << I)});
        }
      }

      for (const PeelOption &PO : PeelOptions) {
        SmallVector<const DAGNode *, MaxCycleOps> RemOps;
        SmallVector<unsigned, MaxCycleOps> RemOrig;
        for (unsigned I = 0; I < NumOps; ++I) {
          if ((PO.PeeledMask & (1U << I)) == 0) {
            RemOps.push_back(CK.Ops[I]);
            RemOrig.push_back(I);
          }
        }

        // Transition 3: (TailM | TailMI) -> Clean.
        if (RemOps.empty()) {
          StepPlan SP;
          SP.StartsWithFusedBundle = true;
          SP.FusedPreSlots[0] = InTail.PreSlots[0];
          SP.FusedPreSlots[1] = InTail.PreSlots[1];
          SP.Plan.NumBundles = 1;
          SP.Plan.Templates[0] = static_cast<uint8_t>(InTail.BaseMidT | 1U);
          SP.Plan.NumSlots[0] = 3;
          SP.Plan.SlotOpIdx[0][0] = -1;
          SP.Plan.SlotOpIdx[0][1] = PO.Slot1Idx;
          SP.Plan.SlotOpIdx[0][2] = PO.Slot2Idx;
          if (fitsCycleDispersal(CK.Ops, SP.Plan, Limits,
                                 /*Bundle0PostMidStop=*/true)) {
            IA64MCChecker PostChk = BaseChk;
            unsigned PostStart =
                static_cast<unsigned>(
                    IA64::getTemplateInfo(InTail.BaseMidT).MidStopSlot + 1);
            if (replayBundleSlots(SP.Plan, 0, PostStart, CK.Ops, PostChk)) {
              PostChk.resetGroup();
              FusionCost Delta =
                  computePlanCost(SP.Plan, true, SP.FusedPreSlots);
              relax(BridgeMode::Clean, Src.Cost + Delta, InM, SP, PostChk);
            }
          }
        } else if (RemOps.size() <= 3) {
          std::array<uint8_t, MaxCycleOps> RemMask;
          RemMask.fill(0);
          for (unsigned RI = 0; RI < RemOps.size(); ++RI)
            for (unsigned RJ = 0; RJ < RemOps.size(); ++RJ)
              if (RJ != RI && (PredMaskK[RemOrig[RI]] & (1U << RemOrig[RJ])))
                RemMask[RI] |= static_cast<uint8_t>(1U << RJ);

          CyclePlan RemPlan;
          if (tryAssignTwoBundleTemplates(RemOps, RemMask, Limits, RemPlan,
                                          /*AllowTwoBundles=*/false,
                                          /*AllowMultiBranch=*/!PreserveOrder)) {
            StepPlan SP;
            SP.StartsWithFusedBundle = true;
            SP.FusedPreSlots[0] = InTail.PreSlots[0];
            SP.FusedPreSlots[1] = InTail.PreSlots[1];
            SP.Plan.NumBundles = 2;
            SP.Plan.Templates[0] = InTail.BaseMidT; // No EndStop; continues.
            SP.Plan.Templates[1] = RemPlan.Templates[0];
            SP.Plan.NumSlots[0] = 3;
            SP.Plan.NumSlots[1] = RemPlan.NumSlots[0];
            SP.Plan.SlotOpIdx[0][0] = -1;
            SP.Plan.SlotOpIdx[0][1] = PO.Slot1Idx;
            SP.Plan.SlotOpIdx[0][2] = PO.Slot2Idx;
            for (unsigned S = 0; S < 3; ++S) {
              int8_t RIdx = RemPlan.SlotOpIdx[0][S];
              SP.Plan.SlotOpIdx[1][S] =
                  (RIdx >= 0) ? static_cast<int8_t>(RemOrig[RIdx]) : -1;
            }
            if (fitsCycleDispersal(CK.Ops, SP.Plan, Limits,
                                   /*Bundle0PostMidStop=*/true)) {
              IA64MCChecker PostChk = BaseChk;
              unsigned PostStart =
                  static_cast<unsigned>(
                      IA64::getTemplateInfo(InTail.BaseMidT).MidStopSlot + 1);
              if (replayBundleSlots(SP.Plan, 0, PostStart, CK.Ops, PostChk) &&
                  replayBundleSlots(SP.Plan, 1, 0, CK.Ops, PostChk)) {
                PostChk.resetGroup();
                FusionCost Delta =
                    computePlanCost(SP.Plan, true, SP.FusedPreSlots);
                relax(BridgeMode::Clean, Src.Cost + Delta, InM, SP, PostChk);
              }
            }
          }
        }

        // Transition 4: (TailM | TailMI) -> (TailM | TailMI) (chained peeling!
        // e.g. 2+2+2 -> .mi;i + .m;mi, 1+3+3+2 -> .m;mi + .m;mi + .m;mi).
        if (CanBridgeOut && (RemOps.size() == 1 || RemOps.size() == 2)) {
          bool AllTailOK = true;
          for (const DAGNode *RN : RemOps) {
            if (!isTailEligible(RN) || RN->MustBeFirst) {
              AllTailOK = false;
              break;
            }
          }
          if (!AllTailOK)
            continue;

          auto tryChainBridge = [&](BridgeMode OutMode, uint8_t OutBaseMidT,
                                    int8_t OutPre0, int8_t OutPre1) {
            StepPlan SP;
            SP.StartsWithFusedBundle = true;
            SP.FusedPreSlots[0] = InTail.PreSlots[0];
            SP.FusedPreSlots[1] = InTail.PreSlots[1];
            SP.Plan.NumBundles = 1;
            SP.Plan.Templates[0] = InTail.BaseMidT; // No EndStop; continues!
            SP.Plan.NumSlots[0] = 3;
            SP.Plan.SlotOpIdx[0][0] = -1;
            SP.Plan.SlotOpIdx[0][1] = PO.Slot1Idx;
            SP.Plan.SlotOpIdx[0][2] = PO.Slot2Idx;
            SP.OutTail.BaseMidT = OutBaseMidT;
            SP.OutTail.PreSlots[0] = (OutPre0 >= 0) ? CK.Ops[OutPre0] : nullptr;
            SP.OutTail.PreSlots[1] = (OutPre1 >= 0) ? CK.Ops[OutPre1] : nullptr;

            // Verify 2-bundle dispersal [InBridge(post-stop), OutBridge(pre-stop)].
            CyclePlan DispPlan = SP.Plan;
            DispPlan.NumBundles = 2;
            DispPlan.Templates[1] = OutBaseMidT;
            DispPlan.NumSlots[1] = 3;
            DispPlan.SlotOpIdx[1][0] = OutPre0;
            DispPlan.SlotOpIdx[1][1] = OutPre1;
            DispPlan.SlotOpIdx[1][2] = -1;
            if (!fitsCycleDispersal(CK.Ops, DispPlan, Limits,
                                    /*Bundle0PostMidStop=*/true))
              return;

            IA64MCChecker PostChk = BaseChk;
            unsigned PostStart =
                static_cast<unsigned>(
                    IA64::getTemplateInfo(InTail.BaseMidT).MidStopSlot + 1);
            if (!replayBundleSlots(SP.Plan, 0, PostStart, CK.Ops, PostChk))
              return;
            if (OutPre0 >= 0 && !replayNode(CK.Ops[OutPre0], PostChk))
              return;
            if (OutPre1 >= 0 && !replayNode(CK.Ops[OutPre1], PostChk))
              return;
            PostChk.resetGroup();

            FusionCost Delta = computePlanCost(SP.Plan, true, SP.FusedPreSlots);
            relax(OutMode, Src.Cost + Delta, InM, SP, PostChk);
          };

          if (RemOps.size() == 1) {
            int8_t R0 = static_cast<int8_t>(RemOrig[0]);
            if (IA64::unitFitsSlot(RemOps[0]->Unit, IA64::UnitM))
              tryChainBridge(BridgeMode::TailM, 0x0A, R0, -1);
            else if (!Limits.AvoidEvenMII && RemOps[0]->Unit == IA64::UnitI)
              tryChainBridge(BridgeMode::TailMI, 0x02, -1, R0);
          } else if (RemOps.size() == 2 && !Limits.AvoidEvenMII) {
            unsigned I0 = RemOrig[0];
            unsigned I1 = RemOrig[1];
            if ((PredMaskK[I0] & (1U << I1)) == 0 &&
                IA64::unitFitsSlot(CK.Ops[I0]->Unit, IA64::UnitM) &&
                IA64::unitFitsSlot(CK.Ops[I1]->Unit, IA64::UnitI))
              tryChainBridge(BridgeMode::TailMI, 0x02, static_cast<int8_t>(I0),
                             static_cast<int8_t>(I1));
            if ((PredMaskK[I1] & (1U << I0)) == 0 &&
                IA64::unitFitsSlot(CK.Ops[I1]->Unit, IA64::UnitM) &&
                IA64::unitFitsSlot(CK.Ops[I0]->Unit, IA64::UnitI))
              tryChainBridge(BridgeMode::TailMI, 0x02, static_cast<int8_t>(I1),
                             static_cast<int8_t>(I0));
          }
        }
      }
    }

    CurCheckers = NextCheckers;
  }

  const unsigned CleanIdx = static_cast<unsigned>(BridgeMode::Clean);
  if (!DP[NumCycles][CleanIdx].Reachable)
    return;

  // Backtrack winning per-cycle plans from DP[NumCycles][Clean].
  SmallVector<const StepPlan *, 16> Winning(NumCycles, nullptr);
  unsigned CurM = CleanIdx;
  for (unsigned K = NumCycles; K > 0; --K) {
    const DPState &Node = DP[K][CurM];
    Winning[K - 1] = &Node.Step;
    CurM = Node.PrevMode;
  }

  for (unsigned K = 0; K < NumCycles; ++K) {
    const StepPlan &SP = *Winning[K];
    Cycles[K].Plan = SP.Plan;
    Cycles[K].StartsWithFusedBundle = SP.StartsWithFusedBundle;
    Cycles[K].FusedPreSlots[0] = SP.FusedPreSlots[0];
    Cycles[K].FusedPreSlots[1] = SP.FusedPreSlots[1];
    if (SP.StartsWithFusedBundle && SP.Plan.NumBundles > 0) {
      if ((SP.Plan.Templates[0] & 0xFE) == 0x0A)
        ++NumMidStopFusionsMMI;
      else if ((SP.Plan.Templates[0] & 0xFE) == 0x02)
        ++NumMidStopFusionsMII;
    }
  }

  RegionEndChecker = CurCheckers[CleanIdx];
}

bool IA64VLIWBundlerScheduler::scheduleRegion(
    MachineBasicBlock &MBB, SmallVectorImpl<MachineInstr *> &RegionInsts,
    SmallVectorImpl<PendingMeta> &RegionMetas,
    MachineBasicBlock::instr_iterator RunEnd, bool PreserveOrder,
    bool IsFrameSetupRegion, bool FollowedByBody, PrologueCarryOver &CarryOver,
    const MachinePredicateGraph &MPG, IA64MCChecker &Checker,
    BatchAAResults *BatchAA, MBBScheduleState &State) {
  if (RegionInsts.empty()) {
    RegionMetas.clear();
    return false;
  }

  // Park transparent metas at RunEnd while we reorder and materialize NOPs.
  for (const PendingMeta &PM : RegionMetas)
    MBB.splice(RunEnd, &MBB, PM.MI->getIterator());
  MachineBasicBlock::instr_iterator InsertBefore =
      RegionMetas.empty() ? RunEnd : RegionMetas.front().MI->getIterator();

  RegionDAG DAG;
  DAG.build(RegionInsts, RegionMetas, STI, TII, TRI, SchedModel, MPG, BatchAA);

  IA64MCChecker RegionStartChecker = Checker;
  SmallVector<ScheduledCycle, 16> Cycles;
  if (PreserveOrder) {
    CarryOver.Active = false;
    scheduleCyclesInOrder(DAG, Checker, BatchAA,
                          /*AllowIntraCycleSlotFit=*/!OptNone, Cycles);
  } else {
    scheduleCyclesOptimized(DAG, MPG, Checker, BatchAA, CarryOver,
                            State.Bundles, Cycles);
  }

  // If PrologueCarryOver was active on entry but no body op co-issued with the
  // prologue bundle, the prologue kept its EndStop (`;;`) so the body starts a
  // fresh instruction group for mid-bundle stop fusion.
  if (Cycles.empty() || !Cycles[0].IsCarryOverBody)
    RegionStartChecker.resetGroup();

  // Pre-DP cross-cycle 1-op balancing (defer/pull-up with zero latency slip
  // to eliminate 4th-op spill bundles, standalone 1-op cycles, and unlock
  // 0-NOP `.m;mi` fusions).
  if (!OptNone && !PreserveOrder && Cycles.size() >= 2)
    balanceCyclesBeforeDP(DAG, Cycles, RegionMetas, MPG, RegionStartChecker,
                          Checker, BatchAA);

  // Run exact linear-time DP mid-bundle stop fusion (.m;mi and .mi;i) within
  // this region (skipped at -O0; preserves strict order in FrameSetup prologues).
  if (!OptNone && Cycles.size() >= 2)
    fuseMidBundleStops(Cycles, RegionMetas, PreserveOrder, RegionStartChecker,
                       Checker, BatchAA);

  bool Reordered = false;
  unsigned PrevOrigIdx = 0;
  bool FirstReal = true;

  const uint32_t CurRegionID = State.NextRegionID++;
  RegionEmitRecord Rec;
  Rec.BundleStartIdx = static_cast<unsigned>(State.Bundles.size());
  Rec.OrigInsts.assign(RegionInsts.begin(), RegionInsts.end());

  // Splice real instructions in exact bundle/slot order and materialize
  // canonical NOPs for empty slots.
  for (const ScheduledCycle &SC : Cycles) {
    for (unsigned B = 0; B < SC.Plan.NumBundles; ++B) {
      PlannedBundle PB;
      PB.Template = SC.Plan.Templates[B];
      PB.NumSlots = SC.Plan.NumSlots[B];
      PB.RegionID = CurRegionID;
      PB.IsFrameSetup = IsFrameSetupRegion;
      const IA64::TemplateInfo &TI = IA64::getTemplateInfo(PB.Template);
      const bool IsMLX = (TI.SlotUnits[1] == IA64::UnitL);
      const unsigned CurBIdx = static_cast<unsigned>(State.Bundles.size());

      for (unsigned S = 0; S < PB.NumSlots; ++S) {
        const DAGNode *Node = nullptr;
        if (B == 0 && SC.StartsWithFusedBundle && TI.MidStopSlot >= 0 &&
            static_cast<int>(S) <= TI.MidStopSlot) {
          Node = SC.FusedPreSlots[S];
        } else if (int8_t OpIdx = SC.Plan.SlotOpIdx[B][S]; OpIdx >= 0) {
          Node = SC.Ops[OpIdx];
        }

        if (Node) {
          MachineInstr *MI = Node->MI;
          if (!FirstReal && Node->Index < PrevOrigIdx)
            Reordered = true;
          PrevOrigIdx = Node->Index;
          FirstReal = false;

          MBB.splice(InsertBefore, &MBB, MI->getIterator());
          if (MI->getOpcode() == IA64::PSEUDO_CHK_S_GR ||
              MI->getOpcode() == IA64::PSEUDO_CHK_S_CHAIN_IMM_GR ||
              MI->getOpcode() == IA64::PSEUDO_CHK_S_CHAIN_REG_GR) {
            IA64::UnitKind SlotUnit =
                (IsMLX && S == 1) ? IA64::UnitX : TI.SlotUnits[S];
            assert((SlotUnit == IA64::UnitM || SlotUnit == IA64::UnitI) &&
                   "PSEUDO_CHK_S_*_GR must land in an M or I slot");
            unsigned Opc = MI->getOpcode();
            if (SlotUnit == IA64::UnitI) {
              unsigned IOpc = (Opc == IA64::PSEUDO_CHK_S_GR)
                                  ? IA64::PSEUDO_CHK_S_I
                                  : (Opc == IA64::PSEUDO_CHK_S_CHAIN_IMM_GR
                                         ? IA64::PSEUDO_CHK_S_CHAIN_IMM_I
                                         : IA64::PSEUDO_CHK_S_CHAIN_REG_I);
              MI->setDesc(TII.get(IOpc));
              ++NumChkSIEmitted;
            } else {
              unsigned MOpc = (Opc == IA64::PSEUDO_CHK_S_GR)
                                  ? IA64::PSEUDO_CHK_S_M
                                  : (Opc == IA64::PSEUDO_CHK_S_CHAIN_IMM_GR
                                         ? IA64::PSEUDO_CHK_S_CHAIN_IMM_M
                                         : IA64::PSEUDO_CHK_S_CHAIN_REG_M);
              MI->setDesc(TII.get(MOpc));
              ++NumChkSMEmitted;
            }
          } else if (MI->getOpcode() == IA64::PSEUDO_CHK_S_FR) {
            ++NumChkSFPEmitted;
          }
          PB.Slots[S] = MI;
          PB.IsNopSlot[S] = false;
          State.MIToBundleIdx[MI] = CurBIdx;
          if (MI->isTerminator())
            PB.HasTerminator = true;
          if (MI->getFlag(MachineInstr::FrameSetup))
            PB.IsFrameSetup = true;
          if (MI->getFlag(MachineInstr::FrameDestroy))
            PB.IsFrameDestroy = true;
        } else {
          IA64::UnitKind SlotUnit =
              (IsMLX && S == 1) ? IA64::UnitX : TI.SlotUnits[S];
          unsigned NopOpc = getNopOpcodeForUnit(SlotUnit);
          MachineInstr *NopMI =
              BuildMI(MBB, InsertBefore, DebugLoc(), TII.get(NopOpc))
                  .addImm(0)
                  .addReg(IA64::P0);
          PB.Slots[S] = NopMI;
          PB.IsNopSlot[S] = true;
        }
      }

      State.Bundles.push_back(PB);
    }
  }

  Rec.BundleEndIdx = static_cast<unsigned>(State.Bundles.size());

  // Protect all bundles inside an interleaved SCRA `.prologue` span (from
  // region start through the final FrameSetup bundle) from post-bundling slot
  // mutations that could shift `.save`/`.fframe` slot offsets.
  int LastFrameSetupBIdx = -1;
  for (unsigned BIdx = Rec.BundleStartIdx; BIdx < Rec.BundleEndIdx; ++BIdx) {
    if (State.Bundles[BIdx].IsFrameSetup)
      LastFrameSetupBIdx = static_cast<int>(BIdx);
  }
  for (int BIdx = static_cast<int>(Rec.BundleStartIdx);
       BIdx <= LastFrameSetupBIdx; ++BIdx)
    State.Bundles[BIdx].IsFrameSetup = true;

  // If a FrameSetup prologue region ends with a 1-bundle cycle (including a
  // fused .m;mi or .mi;i prologue bundle whose post-stop ops don't close the
  // cycle) and is immediately followed by body code in the same MBB, record
  // carry-over state so Body Bundle 0 co-issues in the same 2-bundle cycle
  // while keeping FrameSetup and body ops in separate 128-bit bundles.
  CarryOver.Active = false;
  if (IsFrameSetupRegion && FollowedByBody && !OptNone && !Cycles.empty()) {
    const ScheduledCycle *LastNonEmpty = nullptr;
    for (int I = static_cast<int>(Cycles.size()) - 1; I >= 0; --I) {
      if (Cycles[I].Plan.NumBundles > 0) {
        LastNonEmpty = &Cycles[I];
        break;
      }
    }
    if (LastNonEmpty && LastNonEmpty->Plan.NumBundles == 1 &&
        !LastNonEmpty->Ops.empty()) {
      const uint8_t BaseT = LastNonEmpty->Plan.Templates[0] & 0xFE;
      const IA64::TemplateInfo &TI = IA64::getTemplateInfo(BaseT);
      bool HasStopAfterOp = false;
      for (const DAGNode *N : LastNonEmpty->Ops) {
        if (N->StopAfter || N->IsMemFence) {
          HasStopAfterOp = true;
          break;
        }
      }
      bool IsValidMidCarry =
          (TI.MidStopSlot < 0) || LastNonEmpty->StartsWithFusedBundle;
      if (!HasStopAfterOp && !templateHasUnit(BaseT, IA64::UnitB) &&
          IsValidMidCarry) {
        CarryOver.Active = true;
        CarryOver.BundleIdx = Rec.BundleEndIdx - 1;
        CarryOver.BaseTemplate = BaseT;
        CarryOver.MidStopSlot = TI.MidStopSlot;
        CarryOver.Ops.clear();
        CarryOver.SlotOpIdx.clear();
        unsigned SlotBegin =
            (TI.MidStopSlot >= 0) ? static_cast<unsigned>(TI.MidStopSlot + 1)
                                  : 0U;
        for (unsigned S = 0; S < LastNonEmpty->Plan.NumSlots[0]; ++S) {
          if (S < SlotBegin) {
            CarryOver.SlotOpIdx.push_back(-1);
            continue;
          }
          int8_t Idx = LastNonEmpty->Plan.SlotOpIdx[0][S];
          if (Idx >= 0) {
            int8_t LocalIdx = static_cast<int8_t>(CarryOver.Ops.size());
            CarryOver.Ops.push_back(*LastNonEmpty->Ops[Idx]);
            CarryOver.SlotOpIdx.push_back(LocalIdx);
            Checker.recordInstruction(LastNonEmpty->Ops[Idx]->TempMC, TII);
          } else {
            CarryOver.SlotOpIdx.push_back(-1);
          }
        }
      }
    }
  }

  // Erase stale TargetOpcode::KILL metas in reordered regions (kill flags on
  // real instructions are recomputed accurately via fixupKillsPredicatedSafe).
  for (const PendingMeta &PM : RegionMetas) {
    if (Reordered && PM.MI->isKill()) {
      PM.MI->eraseFromParent();
      continue;
    }
    Rec.Metas.push_back(PM);
  }

  if (!Rec.Metas.empty())
    State.EmitRecords.push_back(std::move(Rec));

  // Clear predicate relations across call boundaries to match IA64MCChecker.
  if (RegionInsts.back()->isCall())
    Checker.clearPredRelations();

  RegionInsts.clear();
  RegionMetas.clear();
  return Reordered;
}

bool IA64VLIWBundlerScheduler::fillPredecessorNopSlots(
    DenseMap<MachineBasicBlock *, MBBScheduleState> &MBBStates,
    BatchAAResults *BatchAA) {
  if (OptNone || !MRI.tracksLiveness())
    return false;

  bool Changed = false;

  // Shared helper: try fusing two standalone 1-bundle cycles (First + Second)
  // into a single 0- or 1-NOP mid-stop bundle (.m;mi 0x0B or .mi;i 0x03).
  // Validates placement rules, unit fit, Poulson AvoidEvenMII, dispersal, and
  // IA64MCChecker across both pre-stop and post-stop groups.
  auto tryFuseTwoStandaloneBundles =
      [&](const PlannedBundle &First, const PlannedBundle &Second,
          uint8_t &OutTemplate, MachineInstr *OutSlots[3]) -> bool {
    if (First.IsFrameSetup || Second.IsFrameSetup || First.NumSlots != 3 ||
        Second.NumSlots != 3)
      return false;
    if ((First.Template & 1U) == 0 || (Second.Template & 1U) == 0)
      return false;
    const IA64::TemplateInfo &FTI = IA64::getTemplateInfo(First.Template);
    const IA64::TemplateInfo &STI2 = IA64::getTemplateInfo(Second.Template);
    if (FTI.SlotUnits[1] == IA64::UnitL || FTI.MidStopSlot >= 0 ||
        STI2.SlotUnits[1] == IA64::UnitL || STI2.MidStopSlot >= 0)
      return false;

    SmallVector<DAGNode, 3> PreNodes;
    SmallVector<DAGNode, 3> PostNodes;
    for (unsigned S = 0; S < 3; ++S) {
      if (!First.IsNopSlot[S]) {
        DAGNode N = makeLightweightNode(*First.Slots[S]);
        if (N.IsChkS || N.IsRealBranch || N.MustCloseCycle || N.MustBeSlot2 ||
            N.Unit == IA64::UnitX)
          return false;
        PreNodes.push_back(std::move(N));
      }
      if (!Second.IsNopSlot[S]) {
        DAGNode N = makeLightweightNode(*Second.Slots[S]);
        if (N.IsChkS || N.IsRealBranch || N.MustBeFirst || N.MustCloseCycle ||
            N.MustBeSlot2 || N.Unit == IA64::UnitX)
          return false;
        PostNodes.push_back(std::move(N));
      }
    }
    if (PreNodes.empty() || PostNodes.empty() ||
        PreNodes.size() + PostNodes.size() > 3)
      return false;

    auto verifyFused = [&](uint8_t Tmpl, const DAGNode *S0, const DAGNode *S1,
                           const DAGNode *S2) -> bool {
      const IA64::TemplateInfo &TI = IA64::getTemplateInfo(Tmpl);
      const DAGNode *Arr[3] = {S0, S1, S2};
      IA64MCChecker Chk;
      Chk.setItanium1(STI.isItanium1());
      SmallVector<std::string, 2> Diags;
      auto checkAndRec = [&](const DAGNode *N) -> bool {
        if (!N)
          return true;
        if (Chk.hasInstructionsInGroup()) {
          if (Chk.requiresStopAfterPrev())
            return false;
          Diags.clear();
          if (Chk.checkInstruction(N->TempMC, TII, Diags))
            return false;
        }
        Chk.recordInstruction(N->TempMC, TII);
        return true;
      };
      for (int S = 0; S <= TI.MidStopSlot; ++S)
        if (!checkAndRec(Arr[S]))
          return false;
      Chk.resetGroup();
      for (int S = TI.MidStopSlot + 1; S < 3; ++S)
        if (!checkAndRec(Arr[S]))
          return false;

      // Verify both pre-stop and post-stop dispersal via fitsCycleDispersal.
      SmallVector<const DAGNode *, 3> PreList;
      CyclePlan PrePlan;
      PrePlan.NumBundles = 1;
      PrePlan.Templates[0] = Tmpl;
      PrePlan.NumSlots[0] = 3;
      PrePlan.SlotOpIdx[0][0] = -1;
      PrePlan.SlotOpIdx[0][1] = -1;
      PrePlan.SlotOpIdx[0][2] = -1;
      for (int S = 0; S <= TI.MidStopSlot; ++S) {
        if (Arr[S]) {
          PrePlan.SlotOpIdx[0][S] = static_cast<int8_t>(PreList.size());
          PreList.push_back(Arr[S]);
        }
      }
      if (!fitsCycleDispersal(PreList, PrePlan, Limits,
                              /*Bundle0PostMidStop=*/false))
        return false;

      SmallVector<const DAGNode *, 3> PostList;
      CyclePlan PostPlan;
      PostPlan.NumBundles = 1;
      PostPlan.Templates[0] = Tmpl;
      PostPlan.NumSlots[0] = 3;
      PostPlan.SlotOpIdx[0][0] = -1;
      PostPlan.SlotOpIdx[0][1] = -1;
      PostPlan.SlotOpIdx[0][2] = -1;
      for (int S = TI.MidStopSlot + 1; S < 3; ++S) {
        if (Arr[S]) {
          PostPlan.SlotOpIdx[0][S] = static_cast<int8_t>(PostList.size());
          PostList.push_back(Arr[S]);
        }
      }
      if (!fitsCycleDispersal(PostList, PostPlan, Limits,
                              /*Bundle0PostMidStop=*/true))
        return false;

      OutTemplate = Tmpl;
      OutSlots[0] = S0 ? S0->MI : nullptr;
      OutSlots[1] = S1 ? S1->MI : nullptr;
      OutSlots[2] = S2 ? S2->MI : nullptr;
      return true;
    };

    // Option 1: .m;mi (0x0B) with 1 M/A pre-stop op and 1..2 post-stop ops.
    if (PreNodes.size() == 1 &&
        IA64::unitFitsSlot(PreNodes[0].Unit, IA64::UnitM)) {
      if (PostNodes.size() == 2) {
        if (IA64::unitFitsSlot(PostNodes[0].Unit, IA64::UnitM) &&
            IA64::unitFitsSlot(PostNodes[1].Unit, IA64::UnitI) &&
            verifyFused(0x0B, &PreNodes[0], &PostNodes[0], &PostNodes[1]))
          return true;
        if (!opsConflictForHoist(*PostNodes[0].MI, *PostNodes[1].MI, TRI,
                                 BatchAA) &&
            IA64::unitFitsSlot(PostNodes[1].Unit, IA64::UnitM) &&
            IA64::unitFitsSlot(PostNodes[0].Unit, IA64::UnitI) &&
            verifyFused(0x0B, &PreNodes[0], &PostNodes[1], &PostNodes[0]))
          return true;
      } else if (PostNodes.size() == 1) {
        if (IA64::unitFitsSlot(PostNodes[0].Unit, IA64::UnitM) &&
            verifyFused(0x0B, &PreNodes[0], &PostNodes[0], nullptr))
          return true;
        if (IA64::unitFitsSlot(PostNodes[0].Unit, IA64::UnitI) &&
            verifyFused(0x0B, &PreNodes[0], nullptr, &PostNodes[0]))
          return true;
      }
    }

    // Option 2: .mi;i (0x03, gated on !Limits.AvoidEvenMII) with 1 I/A post op.
    if (!Limits.AvoidEvenMII && PostNodes.size() == 1 &&
        IA64::unitFitsSlot(PostNodes[0].Unit, IA64::UnitI)) {
      if (PreNodes.size() == 2) {
        if (IA64::unitFitsSlot(PreNodes[0].Unit, IA64::UnitM) &&
            IA64::unitFitsSlot(PreNodes[1].Unit, IA64::UnitI) &&
            verifyFused(0x03, &PreNodes[0], &PreNodes[1], &PostNodes[0]))
          return true;
        if (!PreNodes[0].MustBeFirst &&
            !opsConflictForHoist(*PreNodes[0].MI, *PreNodes[1].MI, TRI,
                                 BatchAA) &&
            IA64::unitFitsSlot(PreNodes[1].Unit, IA64::UnitM) &&
            IA64::unitFitsSlot(PreNodes[0].Unit, IA64::UnitI) &&
            verifyFused(0x03, &PreNodes[1], &PreNodes[0], &PostNodes[0]))
          return true;
      } else if (PreNodes.size() == 1 && PreNodes[0].Unit == IA64::UnitI &&
                 !PreNodes[0].MustBeFirst) {
        if (verifyFused(0x03, nullptr, &PreNodes[0], &PostNodes[0]))
          return true;
      }
    }

    return false;
  };

  for (MachineBasicBlock &B : MF) {
    if (B.pred_size() != 1 || B.isEHPad() || B.isEHFuncletEntry() ||
        B.isEHScopeEntry() || B.hasAddressTaken() ||
        B.isInlineAsmBrIndirectTarget() || B.isBeginSection())
      continue;

    MachineBasicBlock *Pred = *B.pred_begin();
    if (!Pred || Pred == &B || Pred->getSectionID() != B.getSectionID())
      continue;

    auto ItPred = MBBStates.find(Pred);
    auto ItB = MBBStates.find(&B);
    if (ItPred == MBBStates.end() || ItB == MBBStates.end())
      continue;

    MBBScheduleState &PredState = ItPred->second;
    MBBScheduleState &BState = ItB->second;
    if (PredState.Bundles.empty() || BState.Bundles.empty() ||
        PredState.HasTrailingBarrier || BState.HasLeadingBarrier)
      continue;

    // Never hoist into PredPB if an earlier bundle in Pred already contains a
    // terminator (e.g. a multi-branch tail that split across 2 cycles): taking
    // the earlier branch could jump directly to B and skip PredPB.
    bool EarlierBundleHasTerminator = false;
    for (size_t BI = 0, BE = PredState.Bundles.size() - 1; BI < BE; ++BI) {
      if (PredState.Bundles[BI].HasTerminator) {
        EarlierBundleHasTerminator = true;
        break;
      }
    }
    if (EarlierBundleHasTerminator)
      continue;

    // Never touch FrameSetup / FrameDestroy / MLX / mid-stop bundles on Pred.
    PlannedBundle &PredPB = PredState.Bundles.back();
    if (PredPB.IsFrameSetup || PredPB.IsFrameDestroy || PredPB.NumSlots != 3)
      continue;
    const IA64::TemplateInfo &PredTI = IA64::getTemplateInfo(PredPB.Template);
    if (PredTI.SlotUnits[1] == IA64::UnitL || PredTI.MidStopSlot >= 0)
      continue;

    // Helper to count open non-B NOP slots in a bundle.
    auto countOpenNonBNopSlots = [](const PlannedBundle &PB) -> unsigned {
      const IA64::TemplateInfo &TI = IA64::getTemplateInfo(PB.Template);
      unsigned Cnt = 0;
      for (unsigned S = 0; S < PB.NumSlots; ++S)
        if (PB.IsNopSlot[S] && TI.SlotUnits[S] != IA64::UnitB)
          ++Cnt;
      return Cnt;
    };

    // Inspect PredPB's existing instructions to determine Case A (unconditional
    // fallthrough / single successor) vs Case B (conditional branch + layout
    // fallthrough).
    bool PredHasDisallowed = false;
    unsigned PredBranchCount = 0;
    MachineInstr *PredBranchMI = nullptr;
    for (unsigned S = 0; S < 3; ++S) {
      if (PredPB.IsNopSlot[S])
        continue;
      MachineInstr *PMI = PredPB.Slots[S];
      const uint64_t PTS = PMI->getDesc().TSFlags;
      if (PMI->isCall() || PMI->isReturn() || IA64::isPlaceLast(PTS) ||
          IA64::isPlaceSlot2(PTS) || (PTS & IA64::TSFlagsPlaceStopAfter) != 0 ||
          IA64::getCheckKind(PTS) != IA64::Check_None ||
          isMemFenceOpc(PMI->getOpcode()) ||
          isSerializationOpc(PMI->getOpcode()) ||
          PMI->getDesc().isIndirectBranch() || IA64::isModSchedBranch(PTS) ||
          IA64::isCountedBranch(PTS) ||
          (PMI->isBranch() &&
           (PMI->getNumOperands() < 1 || !PMI->getOperand(0).isMBB()))) {
        PredHasDisallowed = true;
        break;
      }
      if (PMI->isBranch()) {
        ++PredBranchCount;
        PredBranchMI = PMI;
      }
    }
    if (PredHasDisallowed || PredBranchCount > 1)
      continue;

    bool IsSpeculativeCondBr = false;
    LiveRegUnits LiveInTarget(TRI);
    SmallVector<MachineBasicBlock *, 2> NonEHSuccs;
    for (MachineBasicBlock *Succ : Pred->successors())
      if (!Succ->isEHPad())
        NonEHSuccs.push_back(Succ);

    if (Pred->succ_size() == 1) {
      // Case A: Pred unconditionally transfers to B (either direct fallthrough
      // or single unconditional branch to B).
      if (*Pred->succ_begin() != &B)
        continue;
    } else if (NonEHSuccs.size() == 1 && NonEHSuccs[0] == &B &&
               PredBranchCount == 0 && Pred->isLayoutSuccessor(&B)) {
      // Case A (invoke normal-dest fallthrough): Pred's throwing call was in
      // an earlier bundle and PredPB (e.g. post-call GP restore) has no
      // branch/call and unconditionally falls through to B.
    } else if (Pred->succ_size() == 2 && PredBranchCount == 1 &&
               PredBranchMI && Pred->isLayoutSuccessor(&B)) {
      // Case B: Pred ends in `(p) br.cond Target` and falls through to B.
      // Only allow pure non-trapping GR-def ops whose def is dead on Target.
      if (extractInstQP(*PredBranchMI) == IA64::P0)
        continue;
      MachineBasicBlock *Target = nullptr;
      for (MachineBasicBlock *Succ : Pred->successors()) {
        if (Succ != &B) {
          Target = Succ;
          break;
        }
      }
      if (!Target)
        continue;
      LiveInTarget.addLiveIns(*Target);
      IsSpeculativeCondBr = true;
    } else {
      continue;
    }

    // Check if B's bundle 0 has any non-debug meta anchored to it; if so,
    // conservatively skip hoisting out of B's bundle 0.
    bool B0HasPinnedMeta = false;
    for (const RegionEmitRecord &Rec : BState.EmitRecords) {
      if (Rec.BundleStartIdx > 0)
        continue;
      for (const PendingMeta &PM : Rec.Metas) {
        if (!PM.MI->isDebugInstr()) {
          B0HasPinnedMeta = true;
          break;
        }
      }
      if (B0HasPinnedMeta)
        break;
    }
    if (B0HasPinnedMeta)
      continue;

    const PlannedBundle *PredPrevPB = nullptr;
    if (PredState.Bundles.size() >= 2) {
      const PlannedBundle &Prev =
          PredState.Bundles[PredState.Bundles.size() - 2];
      if ((Prev.Template & 1U) == 0)
        PredPrevPB = &Prev;
    }
    if (PredPrevPB) {
      for (unsigned S = 0; S < PredPrevPB->NumSlots; ++S) {
        if (!PredPrevPB->IsNopSlot[S] &&
            isChkSPseudoOpc(PredPrevPB->Slots[S]->getOpcode())) {
          PredHasDisallowed = true;
          break;
        }
      }
      if (PredHasDisallowed)
        continue;
    }

    // Case A (unconditional fallthrough) 1-op Sink: if Pred's final bundle is
    // a standalone 1-op non-branch bundle (e.g. post-call `mov r1 = rSave`)
    // and B's first bundle has an open non-B NOP slot, sinking Pred's single
    // op into B's first bundle eliminates PredPB entirely (-16B, -1 SG, -3 NOP).
    const bool PredSoleBundlePinned =
        PredState.Bundles.size() <= 1 &&
        (Pred == &MF.front() || Pred->isEHPad() || Pred->isEHFuncletEntry() ||
         Pred->isEHScopeEntry() || Pred->hasAddressTaken() ||
         Pred->isInlineAsmBrIndirectTarget() || Pred->isBeginSection() ||
         PredState.HasLeadingEHLabel || PredState.HasLeadingBarrier);
    if (!IsSpeculativeCondBr && PredBranchCount == 0 && !PredPrevPB &&
        Pred->isLayoutSuccessor(&B) && !PredSoleBundlePinned) {
      SmallVector<MachineInstr *, 3> PredRealOps;
      for (unsigned PS = 0; PS < 3; ++PS)
        if (!PredPB.IsNopSlot[PS])
          PredRealOps.push_back(PredPB.Slots[PS]);

      const unsigned PredLastIdx =
          static_cast<unsigned>(PredState.Bundles.size() - 1);
      bool PredLastHasMeta = false;
      for (const RegionEmitRecord &Rec : PredState.EmitRecords) {
        if (Rec.BundleEndIdx > PredLastIdx && !Rec.Metas.empty()) {
          PredLastHasMeta = true;
          break;
        }
      }

      if (PredRealOps.size() == 1 && !PredLastHasMeta &&
          !BState.Bundles.empty()) {
        MachineInstr *SinkMI = PredRealOps[0];
        PlannedBundle &FirstPB = BState.Bundles.front();
        const IA64::TemplateInfo &FirstTI =
            IA64::getTemplateInfo(FirstPB.Template);
        MCRegister DummyDef;
        bool SinkOpSafe =
            (extractInstQP(*SinkMI) == IA64::P0) &&
            !IA64::isPlaceFirst(SinkMI->getDesc().TSFlags) &&
            (BState.HasLeadingEHLabel
                 ? (isPostCallGPRestore(*SinkMI) ||
                    isPureSpeculativeHoistOp(*SinkMI, MRI, DummyDef))
                 : isSafeFallthroughHoistOp(*SinkMI));
        const PlannedBundle *BSecondPBCheck =
            (BState.Bundles.size() >= 2 && (FirstPB.Template & 1U) == 0)
                ? &BState.Bundles[1]
                : nullptr;
        bool CycleHasFrameDestroy =
            FirstPB.IsFrameDestroy ||
            (BSecondPBCheck && BSecondPBCheck->IsFrameDestroy);
        bool CanSinkIntoFrameDestroy =
            !CycleHasFrameDestroy ||
            (isPostCallGPRestore(*SinkMI) ||
             (!SinkMI->mayLoadOrStore() &&
              !SinkMI->readsRegister(IA64::R12, &TRI) &&
              !SinkMI->definesRegister(IA64::R12, &TRI)));
        if (SinkOpSafe && !FirstPB.IsFrameSetup && CanSinkIntoFrameDestroy &&
            FirstPB.NumSlots == 3 && FirstTI.SlotUnits[1] != IA64::UnitL &&
            FirstTI.MidStopSlot < 0 && countOpenNonBNopSlots(FirstPB) >= 1) {
          SmallVector<DAGNode, 4> B0Nodes;
          B0Nodes.push_back(makeLightweightNode(*SinkMI));
          bool MemConflict = false;
          for (unsigned BS = 0; BS < 3; ++BS) {
            if (FirstPB.IsNopSlot[BS])
              continue;
            MachineInstr *BMI = FirstPB.Slots[BS];
            if (isChkSPseudoOpc(BMI->getOpcode())) {
              MemConflict = true;
              break;
            }
            if (SinkMI->mayLoadOrStore() && BMI->mayLoadOrStore() &&
                (SinkMI->mayStore() || BMI->mayStore()) &&
                SinkMI->mayAlias(BatchAA, *BMI, /*UseTBAA=*/true)) {
              MemConflict = true;
              break;
            }
            B0Nodes.push_back(makeLightweightNode(*BMI));
          }

          if (!MemConflict && B0Nodes.size() <= 3) {
            SmallVector<const DAGNode *, 3> B0Ptrs;
            for (const DAGNode &N : B0Nodes)
              B0Ptrs.push_back(&N);
            std::array<uint8_t, MaxCycleOps> ExactMask;
            ExactMask.fill(0);
            for (unsigned I = 0; I < B0Ptrs.size(); ++I)
              ExactMask[I] = static_cast<uint8_t>((1U << I) - 1U);

            CyclePlan NewB0Plan;
            if (tryAssignTwoBundleTemplates(B0Ptrs, ExactMask, Limits,
                                            NewB0Plan,
                                            /*AllowTwoBundles=*/false,
                                            /*AllowMultiBranch=*/true)) {
              // Include SecondPB if FirstPB continues a 2-bundle cycle in B.
              const PlannedBundle *BSecondPB =
                  (BState.Bundles.size() >= 2 && (FirstPB.Template & 1U) == 0)
                      ? &BState.Bundles[1]
                      : nullptr;
              SmallVector<DAGNode, 6> FullNodes;
              for (const DAGNode &N : B0Nodes)
                FullNodes.push_back(N);
              SmallVector<int8_t, 3> SecSlotMap(3, -1);
              bool SecOK = true;
              if (BSecondPB) {
                const IA64::TemplateInfo &SecTI =
                    IA64::getTemplateInfo(BSecondPB->Template);
                unsigned SecEnd =
                    (SecTI.MidStopSlot >= 0)
                        ? static_cast<unsigned>(SecTI.MidStopSlot + 1)
                        : BSecondPB->NumSlots;
                for (unsigned SS = 0; SS < SecEnd; ++SS) {
                  if (!BSecondPB->IsNopSlot[SS]) {
                    if (isChkSPseudoOpc(BSecondPB->Slots[SS]->getOpcode())) {
                      SecOK = false;
                      break;
                    }
                    if (SinkMI->mayLoadOrStore() &&
                        BSecondPB->Slots[SS]->mayLoadOrStore() &&
                        (SinkMI->mayStore() ||
                         BSecondPB->Slots[SS]->mayStore()) &&
                        SinkMI->mayAlias(BatchAA, *BSecondPB->Slots[SS],
                                         /*UseTBAA=*/true)) {
                      SecOK = false;
                      break;
                    }
                    SecSlotMap[SS] = static_cast<int8_t>(FullNodes.size());
                    FullNodes.push_back(
                        makeLightweightNode(*BSecondPB->Slots[SS]));
                  }
                }
              }

              if (SecOK && FullNodes.size() <= MaxCycleOps) {
                SmallVector<const DAGNode *, MaxCycleOps> FullPtrs;
                for (const DAGNode &N : FullNodes)
                  FullPtrs.push_back(&N);
                CyclePlan FullPlan;
                if (BSecondPB) {
                  FullPlan.NumBundles = 2;
                  FullPlan.Templates[0] =
                      static_cast<uint8_t>(NewB0Plan.Templates[0] & 0xFE);
                  FullPlan.Templates[1] = BSecondPB->Template;
                  FullPlan.NumSlots[0] = 3;
                  FullPlan.NumSlots[1] = BSecondPB->NumSlots;
                  for (unsigned PS = 0; PS < 3; ++PS) {
                    FullPlan.SlotOpIdx[0][PS] = NewB0Plan.SlotOpIdx[0][PS];
                    FullPlan.SlotOpIdx[1][PS] = SecSlotMap[PS];
                  }
                } else {
                  FullPlan = NewB0Plan;
                }

                IA64MCChecker FreshChk;
                FreshChk.setItanium1(STI.isItanium1());
                if (fitsCycleDispersal(FullPtrs, FullPlan, Limits) &&
                    verifyPlanInEmittedSlotOrder(FreshChk, FullPtrs, FullPlan,
                                                 TII)) {
                  // COMMIT SINK!
                  MachineBasicBlock::instr_iterator B0After =
                      std::next(FirstPB.Slots[2]->getIterator());
                  SmallVector<MachineInstr *, 3> OldB0Nops;
                  for (unsigned BS = 0; BS < 3; ++BS)
                    if (FirstPB.IsNopSlot[BS])
                      OldB0Nops.push_back(FirstPB.Slots[BS]);

                  uint8_t OrigEndStop = FirstPB.Template & 1U;
                  FirstPB.Template = static_cast<uint8_t>(
                      (NewB0Plan.Templates[0] & 0xFE) | OrigEndStop);
                  FirstPB.NumSlots = 3;
                  FirstPB.HasTerminator = false;
                  const IA64::TemplateInfo &NewB0TI =
                      IA64::getTemplateInfo(FirstPB.Template);
                  for (unsigned BS = 0; BS < 3; ++BS) {
                    int8_t LIdx = NewB0Plan.SlotOpIdx[0][BS];
                    if (LIdx >= 0) {
                      MachineInstr *SMI = B0Nodes[LIdx].MI;
                      B.splice(B0After, SMI->getParent(), SMI->getIterator());
                      FirstPB.Slots[BS] = SMI;
                      FirstPB.IsNopSlot[BS] = false;
                      BState.MIToBundleIdx[SMI] = 0;
                      if (SMI->isTerminator())
                        FirstPB.HasTerminator = true;
                    } else {
                      unsigned NopOpc =
                          getNopOpcodeForUnit(NewB0TI.SlotUnits[BS]);
                      MachineInstr *NewNop =
                          BuildMI(B, B0After, DebugLoc(), TII.get(NopOpc))
                              .addImm(0)
                              .addReg(IA64::P0);
                      FirstPB.Slots[BS] = NewNop;
                      FirstPB.IsNopSlot[BS] = true;
                    }
                  }
                  for (MachineInstr *OldNop : OldB0Nops)
                    OldNop->eraseFromParent();

                  // Delete the emptied PredPB from Pred.
                  PredState.MIToBundleIdx.erase(SinkMI);
                  for (unsigned PS = 0; PS < 3; ++PS)
                    if (PredPB.IsNopSlot[PS])
                      PredPB.Slots[PS]->eraseFromParent();
                  PredState.Bundles.pop_back();

                  // Update B's live-ins: remove pure defs of SinkMI (unless
                  // also read by SinkMI), then add non-reserved reads of
                  // SinkMI.
                  SmallVector<MCRegister, 4> SinkUses;
                  for (const MachineOperand &MO : SinkMI->operands()) {
                    if (MO.isReg() && MO.readsReg() && MO.getReg().isPhysical())
                      SinkUses.push_back(MO.getReg().asMCReg());
                  }
                  for (const MachineOperand &MO : SinkMI->operands()) {
                    if (MO.isReg() && MO.isDef() && MO.getReg().isPhysical()) {
                      MCRegister DReg = MO.getReg().asMCReg();
                      if (!isConstantHardwiredReg(DReg) &&
                          !MRI.isReserved(DReg) &&
                          !llvm::is_contained(SinkUses, DReg) &&
                          B.isLiveIn(DReg))
                        B.removeLiveIn(DReg);
                    }
                  }
                  for (MCRegister UReg : SinkUses) {
                    if (!isConstantHardwiredReg(UReg) &&
                        !MRI.isReserved(UReg) && !B.isLiveIn(UReg))
                      B.addLiveIn(UReg);
                  }

                  PredState.AnyReordered = true;
                  BState.AnyReordered = true;
                  ++NumPredNopFills;
                  ++NumPredEmptyBundlesDeleted;
                  Changed = true;
                  continue;
                }
              }
            }
          }
        }
      }
      // Case A (unconditional single-predecessor layout fallthrough) Cross-Block
      // Mid-Stop Fusion: when PredPB could not co-issue into B's FirstPB (e.g.
      // due to a RAW dependency like post-call `mov r1 = rSave` -> `addl r14 =
      // @ltoff(...), r1`), fuse PredPB + FirstPB into a single `.m;mi` / `.mi;i`
      // bundle inside B and delete PredPB (-16B, +1 full mid-stop bundle!).
      if (!PredLastHasMeta && !BState.HasLeadingEHLabel &&
          !BState.Bundles.empty() && !PredRealOps.empty() &&
          PredRealOps.size() <= 2) {
        bool AllPredOpsSafe = true;
        for (const MachineInstr *PMI : PredRealOps) {
          if (!isSafeFallthroughHoistOp(*PMI) && !isPostCallGPRestore(*PMI)) {
            AllPredOpsSafe = false;
            break;
          }
        }
        PlannedBundle &FirstPB = BState.Bundles.front();
        uint8_t FusedTmpl = 0;
        MachineInstr *FusedSlots[3] = {nullptr, nullptr, nullptr};
        if (AllPredOpsSafe &&
            tryFuseTwoStandaloneBundles(PredPB, FirstPB, FusedTmpl,
                                        FusedSlots)) {
          MachineBasicBlock::instr_iterator B0After =
              std::next(FirstPB.Slots[2]->getIterator());
          SmallVector<MachineInstr *, 3> OldB0Nops;
          for (unsigned BS = 0; BS < 3; ++BS)
            if (FirstPB.IsNopSlot[BS])
              OldB0Nops.push_back(FirstPB.Slots[BS]);

          FirstPB.Template = FusedTmpl;
          FirstPB.NumSlots = 3;
          FirstPB.HasTerminator = false;
          const IA64::TemplateInfo &FusedTI = IA64::getTemplateInfo(FusedTmpl);
          for (unsigned BS = 0; BS < 3; ++BS) {
            if (FusedSlots[BS]) {
              MachineInstr *SMI = FusedSlots[BS];
              B.splice(B0After, SMI->getParent(), SMI->getIterator());
              FirstPB.Slots[BS] = SMI;
              FirstPB.IsNopSlot[BS] = false;
              BState.MIToBundleIdx[SMI] = 0;
              if (SMI->isTerminator())
                FirstPB.HasTerminator = true;
              if (SMI->getFlag(MachineInstr::FrameDestroy))
                FirstPB.IsFrameDestroy = true;
            } else {
              unsigned NopOpc = getNopOpcodeForUnit(FusedTI.SlotUnits[BS]);
              MachineInstr *NewNop =
                  BuildMI(B, B0After, DebugLoc(), TII.get(NopOpc))
                      .addImm(0)
                      .addReg(IA64::P0);
              FirstPB.Slots[BS] = NewNop;
              FirstPB.IsNopSlot[BS] = true;
            }
          }
          for (MachineInstr *OldNop : OldB0Nops)
            OldNop->eraseFromParent();

          // Delete emptied PredPB from Pred.
          for (MachineInstr *PMI : PredRealOps)
            PredState.MIToBundleIdx.erase(PMI);
          for (unsigned PS = 0; PS < 3; ++PS)
            if (PredPB.IsNopSlot[PS])
              PredPB.Slots[PS]->eraseFromParent();
          PredState.Bundles.pop_back();

          // Update B's live-ins in reverse execution order across the moved
          // pre-stop instructions (so upward-exposed uses and killed defs are
          // exact even if two pre-stop ops have an intra-group def/use).
          const IA64::TemplateInfo &PreFusedTI =
              IA64::getTemplateInfo(FusedTmpl);
          for (int S = PreFusedTI.MidStopSlot; S >= 0; --S) {
            MachineInstr *PMI = FusedSlots[S];
            if (!PMI)
              continue;
            const uint64_t PTS = PMI->getDesc().TSFlags;
            const bool HasNonZeroQP = (extractInstQP(*PMI) != IA64::P0);
            if (!isPredicatedNonUncond(*PMI) &&
                IA64::getParallelCmpKind(PTS) == IA64::ParCmpNone) {
              for (const MachineOperand &MO : PMI->operands()) {
                if (MO.isReg() && MO.isDef() && MO.getReg().isPhysical()) {
                  MCRegister DReg = MO.getReg().asMCReg();
                  const bool IsCondFRDef = HasNonZeroQP &&
                                           IA64::isUncondPredWriter(PTS) &&
                                           IA64::FRRegClass.contains(DReg);
                  if (!IsCondFRDef && !isConstantHardwiredReg(DReg) &&
                      !MRI.isReserved(DReg) && B.isLiveIn(DReg))
                    B.removeLiveIn(DReg);
                }
              }
            }
            for (const MachineOperand &MO : PMI->operands()) {
              if (MO.isReg() && MO.readsReg() && MO.getReg().isPhysical()) {
                MCRegister UReg = MO.getReg().asMCReg();
                if (!isConstantHardwiredReg(UReg) && !MRI.isReserved(UReg) &&
                    !B.isLiveIn(UReg))
                  B.addLiveIn(UReg);
              }
            }
          }

          PredState.AnyReordered = true;
          BState.AnyReordered = true;
          ++NumPredNopFills;
          ++NumPredEmptyBundlesDeleted;
          if ((FusedTmpl & 0xFE) == 0x0A)
            ++NumMidStopFusionsMMI;
          else
            ++NumMidStopFusionsMII;
          Changed = true;
          continue;
        }
      }

      // Case A (unconditional single-predecessor layout fallthrough) 2-Bundle
      // Cross-Block Cycle Coalescing: when PredPB (1..3 ops) + B's standalone
      // FirstPB (1..3 ops) total 4..6 ops, move PredPB to the front of B and
      // clear its end-stop so both bundles form one 4..6-op cycle at zero
      // bundle cost (-1 full stop group, 0 extra bytes).
      if (!PredLastHasMeta && !BState.HasLeadingEHLabel &&
          !BState.Bundles.empty() && !PredRealOps.empty() &&
          (PredPB.Template & 1U) != 0 &&
          !templateHasUnit(PredPB.Template & 0xFE, IA64::UnitB)) {
        PlannedBundle &FirstPB = BState.Bundles.front();
        const IA64::TemplateInfo &FirstTI =
            IA64::getTemplateInfo(FirstPB.Template);
        bool B0HasTermDebugMeta = false;
        if (FirstPB.HasTerminator) {
          for (const RegionEmitRecord &Rec : BState.EmitRecords) {
            if (Rec.BundleStartIdx == 0 && !Rec.Metas.empty()) {
              B0HasTermDebugMeta = true;
              break;
            }
          }
        }
        if (!B0HasTermDebugMeta && !FirstPB.IsFrameSetup &&
            FirstPB.NumSlots == 3 && (FirstPB.Template & 1U) != 0 &&
            FirstTI.SlotUnits[1] != IA64::UnitL && FirstTI.MidStopSlot < 0) {
          SmallVector<MachineInstr *, 3> FirstRealOps;
          bool FirstHasNonFixedR12 = false;
          bool PairSafe = true;
          for (unsigned BS = 0; BS < 3; ++BS) {
            if (FirstPB.IsNopSlot[BS])
              continue;
            MachineInstr *BMI = FirstPB.Slots[BS];
            const uint64_t BTS = BMI->getDesc().TSFlags;
            if (isChkSPseudoOpc(BMI->getOpcode()) || IA64::isPlaceFirst(BTS) ||
                (BTS & IA64::TSFlagsPlaceStopBefore) != 0 ||
                isMemFenceOpc(BMI->getOpcode()) ||
                isSerializationOpc(BMI->getOpcode()) ||
                BMI->getFlag(MachineInstr::FrameSetup) ||
                (!BMI->isCall() && isOrderedMemoryOp(*BMI, TII))) {
              PairSafe = false;
              break;
            }
            if (BMI->getFlag(MachineInstr::FrameDestroy) &&
                BMI->definesRegister(IA64::R12, &TRI) &&
                !isFixedFrameSpRestore(*BMI))
              FirstHasNonFixedR12 = true;
            FirstRealOps.push_back(BMI);
          }
          const unsigned TotalOps =
              static_cast<unsigned>(PredRealOps.size() + FirstRealOps.size());
          if (PairSafe && !FirstRealOps.empty() && TotalOps >= 4 &&
              TotalOps <= MaxCycleOps) {
            for (const MachineInstr *PMI : PredRealOps) {
              if (extractInstQP(*PMI) != IA64::P0 ||
                  (!isSafeFallthroughHoistOp(*PMI) &&
                   !isPostCallGPRestore(*PMI)) ||
                  isOrderedMemoryOp(*PMI, TII) || isFullOrderBarrier(*PMI) ||
                  (FirstHasNonFixedR12 && PMI->mayLoadOrStore())) {
                PairSafe = false;
                break;
              }
            }
          } else {
            PairSafe = false;
          }

          if (PairSafe) {
            // Check cross-bundle memory/ALAT ordering rules requiring `;;`.
            for (const MachineInstr *PMI : PredRealOps) {
              const IA64::ALATKind PAK =
                  IA64::getALATKind(PMI->getDesc().TSFlags);
              for (const MachineInstr *BMI : FirstRealOps) {
                const IA64::ALATKind BAK =
                    IA64::getALATKind(BMI->getDesc().TSFlags);
                if (PMI->mayStore() &&
                    (BAK == IA64::ALAT_CheckClear || BAK == IA64::ALAT_CheckNC ||
                     BAK == IA64::ALAT_InvalAll ||
                     BAK == IA64::ALAT_InvalEntry ||
                     (BAK == IA64::ALAT_Alloc &&
                      PMI->mayAlias(BatchAA, *BMI, /*UseTBAA=*/true)))) {
                  PairSafe = false;
                  break;
                }
                if (PAK == IA64::ALAT_Alloc &&
                    (BMI->mayStore() || BAK == IA64::ALAT_CheckClear ||
                     BAK == IA64::ALAT_CheckNC || BAK == IA64::ALAT_InvalAll ||
                     BAK == IA64::ALAT_InvalEntry)) {
                  PairSafe = false;
                  break;
                }
                if (PMI->mayStore() && BMI->mayLoad() &&
                    areSameStackObjectOverlap(*PMI, *BMI)) {
                  PairSafe = false;
                  break;
                }
              }
              if (!PairSafe)
                break;
            }
          }

          if (PairSafe) {
            SmallVector<DAGNode, MaxCycleOps> FullNodes;
            CyclePlan FullPlan;
            FullPlan.NumBundles = 2;
            FullPlan.Templates[0] =
                static_cast<uint8_t>(PredPB.Template & 0xFE);
            FullPlan.Templates[1] = FirstPB.Template;
            FullPlan.NumSlots[0] = 3;
            FullPlan.NumSlots[1] = 3;
            for (unsigned S = 0; S < 3; ++S) {
              if (!PredPB.IsNopSlot[S]) {
                FullPlan.SlotOpIdx[0][S] = static_cast<int8_t>(FullNodes.size());
                FullNodes.push_back(makeLightweightNode(*PredPB.Slots[S]));
              } else {
                FullPlan.SlotOpIdx[0][S] = -1;
              }
            }
            for (unsigned S = 0; S < 3; ++S) {
              if (!FirstPB.IsNopSlot[S]) {
                FullPlan.SlotOpIdx[1][S] = static_cast<int8_t>(FullNodes.size());
                FullNodes.push_back(makeLightweightNode(*FirstPB.Slots[S]));
              } else {
                FullPlan.SlotOpIdx[1][S] = -1;
              }
            }
            SmallVector<const DAGNode *, MaxCycleOps> FullPtrs;
            for (const DAGNode &N : FullNodes)
              FullPtrs.push_back(&N);

            IA64MCChecker FreshChk;
            FreshChk.setItanium1(STI.isItanium1());
            if (fitsCycleDispersal(FullPtrs, FullPlan, Limits) &&
                verifyPlanInEmittedSlotOrder(FreshChk, FullPtrs, FullPlan,
                                             TII)) {
              // COMMIT: move PredPB to front of B before FirstPB with EndStop
              // cleared so both bundles issue in one 4..6-op cycle.
              MachineBasicBlock::instr_iterator BInsertBefore =
                  FirstPB.Slots[0]->getIterator();
              for (unsigned PS = 0; PS < 3; ++PS)
                B.splice(BInsertBefore, Pred, PredPB.Slots[PS]->getIterator());

              PlannedBundle MovedPB = PredPB;
              MovedPB.Template = static_cast<uint8_t>(PredPB.Template & 0xFE);
              MovedPB.RegionID = FirstPB.RegionID;
              MovedPB.HasTerminator = false;

              for (auto &KV : BState.MIToBundleIdx)
                KV.second += 1;
              for (RegionEmitRecord &Rec : BState.EmitRecords) {
                Rec.BundleStartIdx += 1;
                Rec.BundleEndIdx += 1;
              }
              for (MachineInstr *PMI : PredRealOps) {
                PredState.MIToBundleIdx.erase(PMI);
                BState.MIToBundleIdx[PMI] = 0;
              }
              BState.Bundles.insert(BState.Bundles.begin(), MovedPB);
              PredState.Bundles.pop_back();

              // Update B's live-ins in reverse slot order across moved ops.
              for (int PI = static_cast<int>(PredRealOps.size()) - 1; PI >= 0;
                   --PI) {
                MachineInstr *PMI = PredRealOps[PI];
                if (!isPredicatedNonUncond(*PMI) &&
                    IA64::getParallelCmpKind(PMI->getDesc().TSFlags) ==
                        IA64::ParCmpNone) {
                  for (const MachineOperand &MO : PMI->operands()) {
                    if (MO.isReg() && MO.isDef() && MO.getReg().isPhysical()) {
                      MCRegister DReg = MO.getReg().asMCReg();
                      if (!isConstantHardwiredReg(DReg) &&
                          !MRI.isReserved(DReg) && B.isLiveIn(DReg))
                        B.removeLiveIn(DReg);
                    }
                  }
                }
                for (const MachineOperand &MO : PMI->operands()) {
                  if (MO.isReg() && MO.readsReg() && MO.getReg().isPhysical()) {
                    MCRegister UReg = MO.getReg().asMCReg();
                    if (!isConstantHardwiredReg(UReg) &&
                        !MRI.isReserved(UReg) && !B.isLiveIn(UReg))
                      B.addLiveIn(UReg);
                  }
                }
              }

              PredState.AnyReordered = true;
              BState.AnyReordered = true;
              ++NumPredNopFills;
              Changed = true;
              continue;
            }
          }
        }
      }
    }

    if (countOpenNonBNopSlots(PredPB) == 0)
      continue;

    // Try hoisting up to 2 leading ops from B's first bundle into PredPB.
    bool AnyHoistedFromB = false;
    for (unsigned Attempt = 0; Attempt < 2; ++Attempt) {
      if (BState.Bundles.empty() || countOpenNonBNopSlots(PredPB) == 0)
        break;
      PlannedBundle &FirstPB = BState.Bundles.front();
      if (FirstPB.IsFrameSetup || FirstPB.IsFrameDestroy ||
          FirstPB.NumSlots != 3)
        break;
      const IA64::TemplateInfo &FirstTI =
          IA64::getTemplateInfo(FirstPB.Template);
      if (FirstTI.SlotUnits[1] == IA64::UnitL)
        break;
      // Collect any registers checked by chk.s in B's first cycle so we never
      // hoist chk.s itself, anything after chk.s in FirstPB, or any op
      // touching a checked register.
      SmallVector<MCRegister, 2> FirstCycleChkRegs;
      auto recordChkReg = [&](const MachineInstr &CMI) {
        if (CMI.getNumOperands() >= 1 && CMI.getOperand(0).isReg() &&
            CMI.getOperand(0).getReg().isPhysical())
          FirstCycleChkRegs.push_back(CMI.getOperand(0).getReg().asMCReg());
      };
      unsigned FirstGroupEnd =
          (FirstTI.MidStopSlot >= 0)
              ? static_cast<unsigned>(FirstTI.MidStopSlot + 1)
              : 3U;
      for (unsigned S = 0; S < FirstGroupEnd; ++S) {
        if (!FirstPB.IsNopSlot[S] &&
            isChkSPseudoOpc(FirstPB.Slots[S]->getOpcode())) {
          recordChkReg(*FirstPB.Slots[S]);
          FirstGroupEnd = S;
          break;
        }
      }
      if (BState.Bundles.size() >= 2 && (FirstPB.Template & 1U) == 0) {
        const PlannedBundle &SecPB = BState.Bundles[1];
        for (unsigned S = 0; S < SecPB.NumSlots; ++S) {
          if (!SecPB.IsNopSlot[S] &&
              isChkSPseudoOpc(SecPB.Slots[S]->getOpcode()))
            recordChkReg(*SecPB.Slots[S]);
        }
      }
      if (FirstGroupEnd == 0)
        break;

      SmallVector<MachineInstr *, 3> EarlierUnhoisted;
      bool HoistedOne = false;

      for (unsigned S = 0; S < FirstGroupEnd; ++S) {
        if (FirstPB.IsNopSlot[S])
          continue;
        MachineInstr *CandMI = FirstPB.Slots[S];

        bool TouchesChkReg = false;
        for (MCRegister ChkR : FirstCycleChkRegs) {
          if (CandMI->readsRegister(ChkR, &TRI) ||
              CandMI->modifiesRegister(ChkR, &TRI)) {
            TouchesChkReg = true;
            break;
          }
        }
        if (TouchesChkReg) {
          EarlierUnhoisted.push_back(CandMI);
          continue;
        }

        // Verify CandMI does not conflict with earlier unhoisted ops in B0.
        bool ConflictsEarlier = false;
        for (const MachineInstr *EarlyMI : EarlierUnhoisted) {
          if (opsConflictForHoist(*EarlyMI, *CandMI, TRI, BatchAA)) {
            ConflictsEarlier = true;
            break;
          }
        }
        if (ConflictsEarlier) {
          EarlierUnhoisted.push_back(CandMI);
          continue;
        }

        // Check Case A vs Case B instruction safety. Across a leading EH_LABEL
        // in B, only pure non-trapping register ALU ops may hoist.
        MCRegister SpecDefReg;
        if (IsSpeculativeCondBr) {
          if (!isPureSpeculativeHoistOp(*CandMI, MRI, SpecDefReg) ||
              !LiveInTarget.available(SpecDefReg)) {
            EarlierUnhoisted.push_back(CandMI);
            continue;
          }
        } else if (BState.HasLeadingEHLabel) {
          if (!isPureSpeculativeHoistOp(*CandMI, MRI, SpecDefReg)) {
            EarlierUnhoisted.push_back(CandMI);
            continue;
          }
        } else {
          if (!isSafeFallthroughHoistOp(*CandMI)) {
            EarlierUnhoisted.push_back(CandMI);
            continue;
          }
        }

        // Build candidate full-cycle node list for Pred's final cycle
        // (PredPrevPB if 2-bundle + PredPB existing real ops + CandMI) and
        // check both fitsCycleDispersal and IA64MCChecker in exact slot order!
        SmallVector<DAGNode, 6> PrevNodes;
        SmallVector<int8_t, 3> PrevSlotMap(3, -1);
        bool PrevPostMid = false;
        if (PredPrevPB) {
          const IA64::TemplateInfo &PrevTI =
              IA64::getTemplateInfo(PredPrevPB->Template);
          unsigned PStart =
              (PrevTI.MidStopSlot >= 0)
                  ? static_cast<unsigned>(PrevTI.MidStopSlot + 1)
                  : 0U;
          PrevPostMid = (PrevTI.MidStopSlot >= 0);
          for (unsigned PS = PStart; PS < PredPrevPB->NumSlots; ++PS) {
            if (!PredPrevPB->IsNopSlot[PS]) {
              PrevSlotMap[PS] = static_cast<int8_t>(PrevNodes.size());
              PrevNodes.push_back(makeLightweightNode(*PredPrevPB->Slots[PS]));
            }
          }
        }

        // Collect PredPB's existing real ops (separating non-branch from
        // branch) and append CandMI BEFORE any trailing branch so B stays in
        // Slot 2 and CandMI executes after existing non-branch ops.
        SmallVector<DAGNode, 4> CurBdlNodes;
        SmallVector<DAGNode, 1> CurBrNodes;
        for (unsigned PS = 0; PS < 3; ++PS) {
          if (PredPB.IsNopSlot[PS])
            continue;
          DAGNode N = makeLightweightNode(*PredPB.Slots[PS]);
          if (N.IsRealBranch)
            CurBrNodes.push_back(std::move(N));
          else
            CurBdlNodes.push_back(std::move(N));
        }
        DAGNode CandNode = makeLightweightNode(*CandMI);

        // In Case A, if CandMI accesses memory, ensure no aliasing memory op
        // in Pred's final cycle conflicts with hoisting.
        if (CandMI->mayLoadOrStore()) {
          bool MemConflict = false;
          auto checkMemList = [&](ArrayRef<DAGNode> List) {
            for (const DAGNode &PN : List) {
              if (PN.MI->mayLoadOrStore() &&
                  (PN.MI->mayStore() || CandMI->mayStore()) &&
                  PN.MI->mayAlias(BatchAA, *CandMI, /*UseTBAA=*/true)) {
                MemConflict = true;
                return;
              }
            }
          };
          checkMemList(PrevNodes);
          checkMemList(CurBdlNodes);
          if (MemConflict) {
            EarlierUnhoisted.push_back(CandMI);
            continue;
          }
        }

        CurBdlNodes.push_back(std::move(CandNode));
        for (DAGNode &BN : CurBrNodes)
          CurBdlNodes.push_back(std::move(BN));

        if (PrevNodes.size() + CurBdlNodes.size() > MaxCycleOps ||
            CurBdlNodes.size() > 3) {
          EarlierUnhoisted.push_back(CandMI);
          continue;
        }

        // Solve single-bundle template for PredPB with CandMI added (preserving
        // exact order of PredPB's ops so no new intra-bundle WAR/RAW arises).
        SmallVector<const DAGNode *, 3> BdlPtrs;
        for (const DAGNode &N : CurBdlNodes)
          BdlPtrs.push_back(&N);
        std::array<uint8_t, MaxCycleOps> ExactMask;
        ExactMask.fill(0);
        for (unsigned I = 0; I < BdlPtrs.size(); ++I)
          ExactMask[I] = static_cast<uint8_t>((1U << I) - 1U);

        CyclePlan NewLastPlan;
        if (!tryAssignTwoBundleTemplates(BdlPtrs, ExactMask, Limits,
                                         NewLastPlan,
                                         /*AllowTwoBundles=*/false,
                                         /*AllowMultiBranch=*/false)) {
          EarlierUnhoisted.push_back(CandMI);
          continue;
        }

        // Verify combined 1- or 2-bundle dispersal for Pred's final cycle.
        SmallVector<const DAGNode *, MaxCycleOps> FullCyclePtrs;
        for (const DAGNode &N : PrevNodes)
          FullCyclePtrs.push_back(&N);
        for (const DAGNode &N : CurBdlNodes)
          FullCyclePtrs.push_back(&N);

        CyclePlan FullPlan;
        if (PredPrevPB) {
          FullPlan.NumBundles = 2;
          FullPlan.Templates[0] = PredPrevPB->Template;
          FullPlan.Templates[1] = NewLastPlan.Templates[0];
          FullPlan.NumSlots[0] = PredPrevPB->NumSlots;
          FullPlan.NumSlots[1] = NewLastPlan.NumSlots[0];
          for (unsigned PS = 0; PS < 3; ++PS) {
            FullPlan.SlotOpIdx[0][PS] = PrevSlotMap[PS];
            int8_t LIdx = NewLastPlan.SlotOpIdx[0][PS];
            FullPlan.SlotOpIdx[1][PS] =
                (LIdx >= 0) ? static_cast<int8_t>(PrevNodes.size() + LIdx) : -1;
          }
        } else {
          FullPlan = NewLastPlan;
        }

        if (!fitsCycleDispersal(FullCyclePtrs, FullPlan, Limits, PrevPostMid)) {
          EarlierUnhoisted.push_back(CandMI);
          continue;
        }

        // Authoritative IA64MCChecker check from a fresh (zero-mutex) state to
        // guarantee 100% DV safety with llvm-ias -N so.
        IA64MCChecker FreshChecker;
        FreshChecker.setItanium1(STI.isItanium1());
        if (!verifyPlanInEmittedSlotOrder(FreshChecker, FullCyclePtrs, FullPlan,
                                          TII)) {
          EarlierUnhoisted.push_back(CandMI);
          continue;
        }

        // COMMIT HOIST!
        // 1. Replace CandMI's slot in B's FirstPB with a canonical NOP.
        IA64::UnitKind OldUnit = FirstTI.SlotUnits[S];
        MachineInstr *RepNop =
            BuildMI(B, CandMI->getIterator(), DebugLoc(),
                    TII.get(getNopOpcodeForUnit(OldUnit)))
                .addImm(0)
                .addReg(IA64::P0);
        FirstPB.Slots[S] = RepNop;
        FirstPB.IsNopSlot[S] = true;
        BState.MIToBundleIdx.erase(CandMI);

        // 2. Rebuild PredPB in Pred at its exact insertion point, erasing its
        //    old synthetic NOPs and splicing real ops + new NOPs cleanly.
        MachineBasicBlock::instr_iterator PredAfter =
            std::next(PredPB.Slots[2]->getIterator());
        SmallVector<MachineInstr *, 3> OldPredNops;
        for (unsigned PS = 0; PS < 3; ++PS)
          if (PredPB.IsNopSlot[PS])
            OldPredNops.push_back(PredPB.Slots[PS]);

        PredPB.Template = NewLastPlan.Templates[0];
        PredPB.NumSlots = 3;
        PredPB.HasTerminator = false;
        const IA64::TemplateInfo &NewTI =
            IA64::getTemplateInfo(PredPB.Template);
        const unsigned PredLastBIdx =
            static_cast<unsigned>(PredState.Bundles.size() - 1);

        for (unsigned PS = 0; PS < 3; ++PS) {
          int8_t LIdx = NewLastPlan.SlotOpIdx[0][PS];
          if (LIdx >= 0) {
            MachineInstr *SlotMI = CurBdlNodes[LIdx].MI;
            Pred->splice(PredAfter, SlotMI->getParent(), SlotMI->getIterator());
            PredPB.Slots[PS] = SlotMI;
            PredPB.IsNopSlot[PS] = false;
            PredState.MIToBundleIdx[SlotMI] = PredLastBIdx;
            if (SlotMI->isTerminator())
              PredPB.HasTerminator = true;
          } else {
            unsigned NopOpc = getNopOpcodeForUnit(NewTI.SlotUnits[PS]);
            MachineInstr *NewNop =
                BuildMI(*Pred, PredAfter, DebugLoc(), TII.get(NopOpc))
                    .addImm(0)
                    .addReg(IA64::P0);
            PredPB.Slots[PS] = NewNop;
            PredPB.IsNopSlot[PS] = true;
          }
        }
        for (MachineInstr *OldNop : OldPredNops)
          OldNop->eraseFromParent();

        // 3. Update B's live-ins for any physical register defined by CandMI.
        for (const MachineOperand &MO : CandMI->operands()) {
          if (MO.isReg() && MO.isDef() && !MO.isDead() &&
              MO.getReg().isPhysical()) {
            MCRegister DefReg = MO.getReg().asMCReg();
            if (!isConstantHardwiredReg(DefReg) && !MRI.isReserved(DefReg) &&
                !B.isLiveIn(DefReg))
              B.addLiveIn(DefReg);
          }
        }

        // 4. Clean up orphaned mid-stop on B's FirstPB if hoisting emptied its
        //    pre-stop half (e.g. `.m;mi nop.m ;; ld ; nop.i` -> `.mmi ld ; ...`),
        //    verifying 2-bundle dispersal if FirstPB continues into SecondPB.
        if (FirstTI.MidStopSlot >= 0) {
          bool PreStopEmpty = true;
          for (int PS = 0; PS <= FirstTI.MidStopSlot; ++PS)
            if (!FirstPB.IsNopSlot[PS])
              PreStopEmpty = false;
          if (PreStopEmpty) {
            uint8_t ClearedTmpl =
                static_cast<uint8_t>(FirstPB.Template & static_cast<uint8_t>(~2U));
            bool CanClearMidStop = ((FirstPB.Template & 1U) != 0);
            if (!CanClearMidStop && BState.Bundles.size() >= 2) {
              const PlannedBundle &SecPB = BState.Bundles[1];
              const IA64::TemplateInfo &SecTI =
                  IA64::getTemplateInfo(SecPB.Template);
              SmallVector<DAGNode, 6> DispNodes;
              CyclePlan DispPlan;
              DispPlan.NumBundles = 2;
              DispPlan.Templates[0] = ClearedTmpl;
              DispPlan.Templates[1] = SecPB.Template;
              DispPlan.NumSlots[0] = FirstPB.NumSlots;
              DispPlan.NumSlots[1] = SecPB.NumSlots;
              for (unsigned DS = 0; DS < 3; ++DS) {
                if (!FirstPB.IsNopSlot[DS]) {
                  DispPlan.SlotOpIdx[0][DS] =
                      static_cast<int8_t>(DispNodes.size());
                  DispNodes.push_back(makeLightweightNode(*FirstPB.Slots[DS]));
                } else {
                  DispPlan.SlotOpIdx[0][DS] = -1;
                }
              }
              unsigned SecEnd =
                  (SecTI.MidStopSlot >= 0)
                      ? static_cast<unsigned>(SecTI.MidStopSlot + 1)
                      : SecPB.NumSlots;
              for (unsigned DS = 0; DS < 3; ++DS) {
                if (DS < SecEnd && !SecPB.IsNopSlot[DS]) {
                  DispPlan.SlotOpIdx[1][DS] =
                      static_cast<int8_t>(DispNodes.size());
                  DispNodes.push_back(makeLightweightNode(*SecPB.Slots[DS]));
                } else {
                  DispPlan.SlotOpIdx[1][DS] = -1;
                }
              }
              SmallVector<const DAGNode *, 6> DispPtrs;
              for (const DAGNode &DN : DispNodes)
                DispPtrs.push_back(&DN);
              CanClearMidStop =
                  DispPtrs.size() <= MaxCycleOps &&
                  fitsCycleDispersal(DispPtrs, DispPlan, Limits);
            }
            if (CanClearMidStop) {
              // Clear bit 1: 0x0A->0x08, 0x0B->0x09 (.mmi), 0x02->0x00,
              // 0x03->0x01 (.mii), preserving exact slot units.
              FirstPB.Template = ClearedTmpl;
              if ((FirstPB.Template & 0xFE) == 0x08 && FirstPB.IsNopSlot[0] &&
                  !FirstPB.IsNopSlot[1]) {
                B.splice(FirstPB.Slots[0]->getIterator(), &B,
                         FirstPB.Slots[1]->getIterator());
                std::swap(FirstPB.Slots[0], FirstPB.Slots[1]);
                std::swap(FirstPB.IsNopSlot[0], FirstPB.IsNopSlot[1]);
              }
            }
          }
        }

        // 5. If hoisting emptied B's FirstPB completely, delete the empty
        //    bundle and stop hoisting from B (never cross from an emptied
        //    bundle into a subsequent bundle that may follow an intervening
        //    barrier/INLINEASM/EH_LABEL/meta). Otherwise if FirstPB continues
        //    into SecondPB (2-bundle cycle) and total remaining ops <= 3,
        //    compact them into 1 bundle!
        bool EmptiedFirstPB = false;
        bool FirstPBEmpty =
            FirstPB.IsNopSlot[0] && FirstPB.IsNopSlot[1] && FirstPB.IsNopSlot[2];
        if (FirstPBEmpty) {
          EmptiedFirstPB = true;
          bool CanDelete = !(BState.HasLeadingEHLabel && BState.Bundles.size() <= 1);
          for (const RegionEmitRecord &Rec : BState.EmitRecords) {
            if (Rec.BundleStartIdx == 0 && Rec.BundleEndIdx <= 1 &&
                !Rec.Metas.empty()) {
              CanDelete = false;
              break;
            }
          }
          if (CanDelete) {
            for (unsigned DS = 0; DS < 3; ++DS)
              FirstPB.Slots[DS]->eraseFromParent();
            BState.Bundles.erase(BState.Bundles.begin());
            for (auto &KV : BState.MIToBundleIdx)
              if (KV.second > 0)
                --KV.second;
            for (RegionEmitRecord &Rec : BState.EmitRecords) {
              if (Rec.BundleStartIdx > 0)
                --Rec.BundleStartIdx;
              if (Rec.BundleEndIdx > 0)
                --Rec.BundleEndIdx;
            }
            ++NumPredEmptyBundlesDeleted;
          }
        } else if (BState.Bundles.size() >= 2 &&
                   (FirstPB.Template & 1U) == 0 &&
                   IA64::getTemplateInfo(FirstPB.Template).MidStopSlot < 0) {
          PlannedBundle &SecondPB = BState.Bundles[1];
          const IA64::TemplateInfo &SecTI =
              IA64::getTemplateInfo(SecondPB.Template);
          if (!SecondPB.IsFrameSetup && !SecondPB.IsFrameDestroy &&
              SecondPB.NumSlots == 3 && SecTI.SlotUnits[1] != IA64::UnitL &&
              SecTI.MidStopSlot < 0) {
            SmallVector<DAGNode, 6> CombNodes;
            for (unsigned CS = 0; CS < 3; ++CS)
              if (!FirstPB.IsNopSlot[CS])
                CombNodes.push_back(makeLightweightNode(*FirstPB.Slots[CS]));
            for (unsigned CS = 0; CS < 3; ++CS)
              if (!SecondPB.IsNopSlot[CS])
                CombNodes.push_back(makeLightweightNode(*SecondPB.Slots[CS]));
            if (!CombNodes.empty() && CombNodes.size() <= 3) {
              SmallVector<const DAGNode *, 3> CombPtrs;
              for (const DAGNode &CN : CombNodes)
                CombPtrs.push_back(&CN);
              std::array<uint8_t, MaxCycleOps> CombMask;
              CombMask.fill(0);
              for (unsigned I = 0; I < CombPtrs.size(); ++I)
                CombMask[I] = static_cast<uint8_t>((1U << I) - 1U);
              CyclePlan CompactPlan;
              if (tryAssignTwoBundleTemplates(CombPtrs, CombMask, Limits,
                                              CompactPlan,
                                              /*AllowTwoBundles=*/false,
                                              /*AllowMultiBranch=*/true)) {
                IA64MCChecker CmpChk;
                CmpChk.setItanium1(STI.isItanium1());
                if (verifyPlanInEmittedSlotOrder(CmpChk, CombPtrs, CompactPlan,
                                                 TII)) {
                  MachineBasicBlock::instr_iterator AfterSec =
                      std::next(SecondPB.Slots[2]->getIterator());
                  SmallVector<MachineInstr *, 6> OldNops;
                  for (unsigned CS = 0; CS < 3; ++CS) {
                    if (FirstPB.IsNopSlot[CS])
                      OldNops.push_back(FirstPB.Slots[CS]);
                    if (SecondPB.IsNopSlot[CS])
                      OldNops.push_back(SecondPB.Slots[CS]);
                  }
                  uint8_t EndStopBit = SecondPB.Template & 1U;
                  FirstPB.Template = static_cast<uint8_t>(
                      (CompactPlan.Templates[0] & 0xFE) | EndStopBit);
                  FirstPB.NumSlots = 3;
                  FirstPB.HasTerminator = false;
                  const IA64::TemplateInfo &CmpTI =
                      IA64::getTemplateInfo(FirstPB.Template);
                  for (unsigned CS = 0; CS < 3; ++CS) {
                    int8_t CIdx = CompactPlan.SlotOpIdx[0][CS];
                    if (CIdx >= 0) {
                      MachineInstr *SMI = CombNodes[CIdx].MI;
                      B.splice(AfterSec, &B, SMI->getIterator());
                      FirstPB.Slots[CS] = SMI;
                      FirstPB.IsNopSlot[CS] = false;
                      BState.MIToBundleIdx[SMI] = 0;
                      if (SMI->isTerminator())
                        FirstPB.HasTerminator = true;
                    } else {
                      unsigned NopOpc =
                          getNopOpcodeForUnit(CmpTI.SlotUnits[CS]);
                      MachineInstr *NewNop =
                          BuildMI(B, AfterSec, DebugLoc(), TII.get(NopOpc))
                              .addImm(0)
                              .addReg(IA64::P0);
                      FirstPB.Slots[CS] = NewNop;
                      FirstPB.IsNopSlot[CS] = true;
                    }
                  }
                  for (MachineInstr *ON : OldNops)
                    ON->eraseFromParent();
                  BState.Bundles.erase(BState.Bundles.begin() + 1);
                  for (auto &KV : BState.MIToBundleIdx)
                    if (KV.second > 1)
                      --KV.second;
                  for (RegionEmitRecord &Rec : BState.EmitRecords) {
                    if (Rec.BundleStartIdx > 1)
                      --Rec.BundleStartIdx;
                    if (Rec.BundleEndIdx > 1)
                      --Rec.BundleEndIdx;
                  }
                  ++NumPredEmptyBundlesDeleted;
                }
              }
            }
          }
        }

        PredState.AnyReordered = true;
        BState.AnyReordered = true;
        ++NumPredNopFills;
        Changed = true;
        AnyHoistedFromB = true;
        HoistedOne = !EmptiedFirstPB;
        break;
      }

      if (!HoistedOne)
        break;
    }

    // Post-hoist intra-MBB mid-stop re-fusion: if hoisting left B's FirstPB as
    // a sparse standalone bundle (e.g., after stripping the pre-stop op of a
    // `.m;mi` bundle), re-fuse B.Bundles[0] + B.Bundles[1] into 1 mid-stop
    // bundle when they belong to the same scheduling region with no pinned meta.
    if (AnyHoistedFromB && BState.Bundles.size() >= 2) {
      PlannedBundle &B0 = BState.Bundles[0];
      PlannedBundle &B1 = BState.Bundles[1];
      bool HasMetaBetweenB0B1 = false;
      for (const RegionEmitRecord &Rec : BState.EmitRecords) {
        if (Rec.BundleStartIdx <= 1 && !Rec.Metas.empty()) {
          for (const PendingMeta &PM : Rec.Metas) {
            if (PM.MI->isImplicitDef() || PM.MI->isCFIInstruction()) {
              HasMetaBetweenB0B1 = true;
              break;
            }
          }
        }
        if (HasMetaBetweenB0B1)
          break;
      }
      uint8_t ReFusedTmpl = 0;
      MachineInstr *ReFusedSlots[3] = {nullptr, nullptr, nullptr};
      if (!HasMetaBetweenB0B1 && B0.RegionID == B1.RegionID &&
          tryFuseTwoStandaloneBundles(B0, B1, ReFusedTmpl, ReFusedSlots)) {
        MachineBasicBlock::instr_iterator AfterB1 =
            std::next(B1.Slots[2]->getIterator());
        SmallVector<MachineInstr *, 6> OldNops;
        for (unsigned S = 0; S < 3; ++S) {
          if (B0.IsNopSlot[S])
            OldNops.push_back(B0.Slots[S]);
          if (B1.IsNopSlot[S])
            OldNops.push_back(B1.Slots[S]);
        }
        B0.Template = ReFusedTmpl;
        B0.NumSlots = 3;
        B0.HasTerminator = false;
        B0.IsFrameDestroy |= B1.IsFrameDestroy;
        const IA64::TemplateInfo &ReTI = IA64::getTemplateInfo(ReFusedTmpl);
        for (unsigned S = 0; S < 3; ++S) {
          if (ReFusedSlots[S]) {
            MachineInstr *SMI = ReFusedSlots[S];
            B.splice(AfterB1, &B, SMI->getIterator());
            B0.Slots[S] = SMI;
            B0.IsNopSlot[S] = false;
            BState.MIToBundleIdx[SMI] = 0;
            if (SMI->isTerminator())
              B0.HasTerminator = true;
          } else {
            unsigned NopOpc = getNopOpcodeForUnit(ReTI.SlotUnits[S]);
            MachineInstr *NewNop =
                BuildMI(B, AfterB1, DebugLoc(), TII.get(NopOpc))
                    .addImm(0)
                    .addReg(IA64::P0);
            B0.Slots[S] = NewNop;
            B0.IsNopSlot[S] = true;
          }
        }
        for (MachineInstr *ON : OldNops)
          ON->eraseFromParent();
        BState.Bundles.erase(BState.Bundles.begin() + 1);
        for (auto &KV : BState.MIToBundleIdx)
          if (KV.second > 1)
            --KV.second;
        for (RegionEmitRecord &Rec : BState.EmitRecords) {
          if (Rec.BundleStartIdx > 1)
            --Rec.BundleStartIdx;
          if (Rec.BundleEndIdx > 1)
            --Rec.BundleEndIdx;
        }
        ++NumPredEmptyBundlesDeleted;
        if ((ReFusedTmpl & 0xFE) == 0x0A)
          ++NumMidStopFusionsMMI;
        else
          ++NumMidStopFusionsMII;
      }
    }
  }

  return Changed;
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

enum class BrWhetherHint : uint8_t { SPTK, DPTK, DPNT };
enum class BrPrefetchHint : uint8_t { Few, Many };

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

bool IA64VLIWBundlerScheduler::postBundlePrefetchLoops(
    DenseMap<MachineBasicBlock *, MBBScheduleState> &MBBStates) {
  if (OptNone || !MRI.tracksLiveness() || !MLI)
    return false;

  // Candidate volatile scratch GR pool (non-argument, non-return, non-stacked).
  static constexpr std::array<MCRegister, 20> ScratchGRPool = {
      IA64::R14, IA64::R15, IA64::R16, IA64::R17, IA64::R18,
      IA64::R19, IA64::R20, IA64::R21, IA64::R22, IA64::R23,
      IA64::R24, IA64::R25, IA64::R26, IA64::R27, IA64::R28,
      IA64::R29, IA64::R30, IA64::R31, IA64::R2,  IA64::R3};
  constexpr uint32_t AllScratchMask = (1U << ScratchGRPool.size()) - 1U;
  constexpr unsigned MaxPrefetchesPerLoop = 2;

  struct FlatSlotInfo {
    unsigned BIdx = 0;
    unsigned Slot = 0;
    unsigned CycleIdx = 0;
    uint32_t RegionID = 0;
    IA64::UnitKind SlotUnit = IA64::UnitNone;
  };

  struct CycleSpan {
    uint32_t RegionID = 0;
    unsigned NumBundles = 0;
    unsigned BundleIdxs[MaxCycleBundles] = {0, 0};
    unsigned SlotBegin[MaxCycleBundles] = {0, 0};
    unsigned SlotEnd[MaxCycleBundles] = {0, 0};
    unsigned FlatStart = 0;
    unsigned FlatEnd = 0;
    bool Bundle0PostMidStop = false;
    bool HasUnsafeOp = false;
    bool HasTerminator = false;
  };

  struct StrideStream {
    MCRegister PtrReg;
    int64_t Stride = 0;
    bool IsWrite = false;
    unsigned CycleIdx = 0;
    uint32_t RegionID = 0;
  };

  auto buildCycles = [&](const MBBScheduleState &State,
                         SmallVectorImpl<FlatSlotInfo> &FlatSlots,
                         SmallVectorImpl<CycleSpan> &Cycles) {
    FlatSlots.clear();
    Cycles.clear();
    if (State.Bundles.empty())
      return;

    auto startCycle = [&](uint32_t RegID, unsigned FlatPos) -> unsigned {
      CycleSpan CS;
      CS.RegionID = RegID;
      CS.FlatStart = FlatPos;
      CS.FlatEnd = FlatPos;
      Cycles.push_back(CS);
      return static_cast<unsigned>(Cycles.size() - 1);
    };

    auto markBundleHazards = [&](CycleSpan &CS, const PlannedBundle &PB) {
      if (PB.IsFrameSetup || PB.IsFrameDestroy || PB.NumSlots != 3) {
        CS.HasUnsafeOp = true;
        return;
      }
      const IA64::TemplateInfo &TI = IA64::getTemplateInfo(PB.Template);
      if (TI.SlotUnits[1] == IA64::UnitL) {
        CS.HasUnsafeOp = true;
        return;
      }
      if (PB.HasTerminator)
        CS.HasTerminator = true;
      for (unsigned S = 0; S < PB.NumSlots; ++S) {
        if (PB.IsNopSlot[S])
          continue;
        const MachineInstr &MI = *PB.Slots[S];
        const unsigned Opc = MI.getOpcode();
        const uint64_t TS = MI.getDesc().TSFlags;
        if (isChkSOrChkA(MI) || MI.isCall() || MI.getDesc().isTrap() ||
            isMemFenceOpc(Opc) || isSerializationOpc(Opc) ||
            Opc == IA64::ALLOC || IA64::isModSchedBranch(TS)) {
          CS.HasUnsafeOp = true;
        }
        if (MI.isBranch() || MI.isReturn() || MI.isTerminator())
          CS.HasTerminator = true;
      }
    };

    auto appendBundleSlice = [&](CycleSpan &CS, unsigned BIdx, unsigned BeginS,
                                 unsigned EndS, bool PostMid) {
      if (CS.NumBundles >= MaxCycleBundles) {
        CS.HasUnsafeOp = true;
        return;
      }
      if (CS.NumBundles == 0)
        CS.Bundle0PostMidStop = PostMid;
      CS.BundleIdxs[CS.NumBundles] = BIdx;
      CS.SlotBegin[CS.NumBundles] = BeginS;
      CS.SlotEnd[CS.NumBundles] = EndS;
      ++CS.NumBundles;
      markBundleHazards(CS, State.Bundles[BIdx]);
    };

    unsigned CurC = startCycle(State.Bundles[0].RegionID, 0);
    bool CycleOpen = false;

    for (unsigned BIdx = 0, E = State.Bundles.size(); BIdx < E; ++BIdx) {
      const PlannedBundle &PB = State.Bundles[BIdx];
      const IA64::TemplateInfo &TI = IA64::getTemplateInfo(PB.Template);
      if (CycleOpen && Cycles[CurC].RegionID != PB.RegionID) {
        CurC = startCycle(PB.RegionID, static_cast<unsigned>(FlatSlots.size()));
        CycleOpen = false;
      }
      if (!CycleOpen) {
        Cycles[CurC].RegionID = PB.RegionID;
        Cycles[CurC].FlatStart = static_cast<unsigned>(FlatSlots.size());
        CycleOpen = true;
      }

      if (PB.NumSlots == 3 && TI.MidStopSlot >= 0) {
        unsigned MidEnd = static_cast<unsigned>(TI.MidStopSlot + 1);
        appendBundleSlice(Cycles[CurC], BIdx, 0, MidEnd, false);
        for (unsigned S = 0; S < MidEnd; ++S)
          FlatSlots.push_back({BIdx, S, CurC, PB.RegionID, TI.SlotUnits[S]});
        Cycles[CurC].FlatEnd = static_cast<unsigned>(FlatSlots.size());

        // Start post-mid-stop cycle.
        CurC = startCycle(PB.RegionID, static_cast<unsigned>(FlatSlots.size()));
        appendBundleSlice(Cycles[CurC], BIdx, MidEnd, 3, true);
        for (unsigned S = MidEnd; S < 3; ++S)
          FlatSlots.push_back({BIdx, S, CurC, PB.RegionID, TI.SlotUnits[S]});
        Cycles[CurC].FlatEnd = static_cast<unsigned>(FlatSlots.size());
      } else {
        appendBundleSlice(Cycles[CurC], BIdx, 0, PB.NumSlots, false);
        for (unsigned S = 0; S < PB.NumSlots; ++S)
          FlatSlots.push_back({BIdx, S, CurC, PB.RegionID, TI.SlotUnits[S]});
        Cycles[CurC].FlatEnd = static_cast<unsigned>(FlatSlots.size());
      }

      if ((PB.Template & 1U) != 0 && BIdx + 1 < E) {
        CurC = startCycle(State.Bundles[BIdx + 1].RegionID,
                          static_cast<unsigned>(FlatSlots.size()));
        CycleOpen = false;
      }
    }
  };

  auto computeLivenessAndDefs =
      [&](const MachineBasicBlock &MBB, const MBBScheduleState &State,
          ArrayRef<FlatSlotInfo> FlatSlots,
          SmallVectorImpl<uint32_t> &ScratchBusyAtSlot,
          SmallVectorImpl<std::array<uint64_t, 2>> &DefinedGRAtSlot,
          SmallVectorImpl<std::array<uint64_t, 2>> &LiveGRBeforeSlot) {
        const unsigned NumFlat = static_cast<unsigned>(FlatSlots.size());
        ScratchBusyAtSlot.assign(NumFlat, AllScratchMask);
        DefinedGRAtSlot.assign(NumFlat, {0ULL, 0ULL});
        LiveGRBeforeSlot.assign(NumFlat, {0ULL, 0ULL});

        DenseMap<const MachineInstr *, unsigned> MIToFlat;
        MIToFlat.reserve(NumFlat * 2);
        for (unsigned F = 0; F < NumFlat; ++F) {
          const PlannedBundle &PB = State.Bundles[FlatSlots[F].BIdx];
          MIToFlat[PB.Slots[FlatSlots[F].Slot]] = F;
        }

        // Forward pass: track defined physical GRs (r0..r127) from MBB live-ins.
        // Skip parked meta/debug/transient instructions (e.g. IMPLICIT_DEF /
        // KILL parked at RunEnd until finalizeMBB re-attaches them).
        std::array<uint64_t, 2> DefGR = {0ULL, 0ULL};
        auto setDefGR = [&](MCRegister R) {
          if (R >= IA64::R0 && R <= IA64::R127) {
            unsigned Idx = static_cast<unsigned>(R - IA64::R0);
            DefGR[Idx >> 6] |= (1ULL << (Idx & 63U));
          }
        };
        auto clearDefGR = [&](MCRegister R) {
          if (R >= IA64::R1 && R <= IA64::R127) {
            unsigned Idx = static_cast<unsigned>(R - IA64::R0);
            DefGR[Idx >> 6] &= ~(1ULL << (Idx & 63U));
          }
        };
        setDefGR(IA64::R0);
        setDefGR(IA64::R1);
        setDefGR(IA64::R12);
        setDefGR(IA64::R13);
        for (const MachineBasicBlock::RegisterMaskPair &LI : MBB.liveins())
          setDefGR(LI.PhysReg);

        for (const MachineInstr &MI : MBB) {
          auto ItF = MIToFlat.find(&MI);
          if (ItF != MIToFlat.end())
            DefinedGRAtSlot[ItF->second] = DefGR;
          if (MI.isDebugInstr() || MI.isMetaInstruction() ||
              MI.isCFIInstruction() || MI.isEHLabel() || MI.isPosition() ||
              MI.isTransient())
            continue;
          const bool IsPred = isPredicatedNonUncond(MI);
          for (const MachineOperand &MO : MI.operands()) {
            if (MO.isRegMask()) {
              for (unsigned R = 1; R < 128; ++R) {
                if (MO.clobbersPhysReg(IA64::R0 + R))
                  DefGR[R >> 6] &= ~(1ULL << (R & 63U));
              }
            } else if (MO.isReg() && MO.isDef() && MO.getReg().isPhysical()) {
              MCRegister Reg = MO.getReg().asMCReg();
              if (MO.isDead())
                clearDefGR(Reg);
              else if (!IsPred)
                setDefGR(Reg);
            }
          }
        }

        // Backward pass: predicated-safe LiveRegUnits over volatile scratch GRs
        // and full GR live-before sets (guaranteeing stream pointers are live
        // and non-dead at every candidate prefetch slot).
        LiveRegUnits LiveRegs(TRI);
        LiveRegs.addLiveOuts(MBB);
        uint32_t PendingBarrierBusy = 0;

        auto sampleLiveScratch = [&]() -> uint32_t {
          uint32_t Mask = 0;
          for (unsigned K = 0; K < ScratchGRPool.size(); ++K) {
            if (!LiveRegs.available(ScratchGRPool[K]))
              Mask |= (1U << K);
          }
          return Mask;
        };

        auto sampleLiveGRs = [&]() -> std::array<uint64_t, 2> {
          std::array<uint64_t, 2> Mask = {0ULL, 0ULL};
          for (unsigned R = 1; R < 128; ++R) {
            if (!LiveRegs.available(IA64::R0 + R))
              Mask[R >> 6] |= (1ULL << (R & 63U));
          }
          return Mask;
        };

        auto touchMaskForMI = [&](const MachineInstr &MI) -> uint32_t {
          if (MI.isCall() || MI.isInlineAsm() || isChkSOrChkA(MI) ||
              MI.isBundle())
            return AllScratchMask;
          uint32_t Mask = 0;
          for (const MachineOperand &MO : MI.operands()) {
            if (MO.isRegMask())
              return AllScratchMask;
            if (!MO.isReg() || !MO.getReg().isPhysical())
              continue;
            MCRegister R = MO.getReg().asMCReg();
            for (unsigned K = 0; K < ScratchGRPool.size(); ++K) {
              if (ScratchGRPool[K] == R) {
                Mask |= (1U << K);
                break;
              }
            }
          }
          return Mask;
        };

        for (const MachineInstr &MI : llvm::reverse(MBB)) {
          // Skip parked meta instructions (IMPLICIT_DEF, KILL, DBG_VALUE, etc.)
          // matching fixupKillsPredicatedSafe so parked metas at RunEnd never
          // prematurely kill live-out registers.
          if (MI.isDebugInstr() || MI.isMetaInstruction() ||
              MI.isCFIInstruction() || MI.isEHLabel() || MI.isPosition() ||
              MI.isTransient())
            continue;

          uint32_t AfterMask = sampleLiveScratch();
          uint32_t TouchMask = touchMaskForMI(MI);

          const bool PreserveDefs =
              MI.isBundle() || MI.isInlineAsm() ||
              (MI.isPseudo() && !isChkSPseudoOpc(MI.getOpcode()));
          const bool IsPred =
              !PreserveDefs &&
              (isPredicatedNonUncond(MI) ||
               IA64::getParallelCmpKind(MI.getDesc().TSFlags) !=
                   IA64::ParCmpNone);

          // Only unconditional non-opaque defs terminate incoming live ranges.
          if (!PreserveDefs && !IsPred) {
            for (const MachineOperand &MO : MI.operands()) {
              if (MO.isReg()) {
                if (MO.isDef() && MO.getReg().isPhysical())
                  LiveRegs.removeReg(MO.getReg());
              } else if (MO.isRegMask()) {
                LiveRegs.removeRegsNotPreserved(MO.getRegMask());
              }
            }
          }
          for (const MachineOperand &MO : MI.operands()) {
            if (!MO.isReg() || !MO.readsReg() || !MO.getReg().isPhysical())
              continue;
            MCRegister Reg = MO.getReg().asMCReg();
            if (!isConstantHardwiredReg(Reg))
              LiveRegs.addReg(Reg);
          }

          uint32_t BeforeMask = sampleLiveScratch();
          uint32_t SlotBusy =
              AfterMask | BeforeMask | TouchMask | PendingBarrierBusy;

          auto ItF = MIToFlat.find(&MI);
          if (ItF != MIToFlat.end()) {
            ScratchBusyAtSlot[ItF->second] = SlotBusy;
            LiveGRBeforeSlot[ItF->second] = sampleLiveGRs();
            PendingBarrierBusy = 0;
          } else {
            PendingBarrierBusy |= TouchMask;
          }
        }
      };

  auto validateCycleWithReplacement =
      [&](const MBBScheduleState &State, const CycleSpan &Cycle,
          unsigned TargetBIdx, unsigned TargetS, MachineInstr &TentativeMI,
          bool SwapIntoSlot0, bool IsLFetch) -> bool {
    if (Cycle.HasUnsafeOp || Cycle.NumBundles == 0 ||
        Cycle.NumBundles > MaxCycleBundles)
      return false;

    SmallVector<DAGNode, MaxCycleOps> Nodes;
    CyclePlan Plan;
    Plan.NumBundles = Cycle.NumBundles;
    unsigned MemReadOrLFetch = 0;
    unsigned MSlotOrdinal = 0;
    bool SawCloser = false;
    // Itanium 2 / Montecito / Tukwila (Doc. 251110 §3.4.3): M-slots disperse
    // positionally to M0..M3 and only M0/M1 execute loads (SlotM0M1) & lfetch.
    const bool EnforceIt2M0M1Port = Limits.DynamicAToM && !Limits.PreferMMALUInI;

    for (unsigned B = 0; B < Cycle.NumBundles; ++B) {
      unsigned BIdx = Cycle.BundleIdxs[B];
      const PlannedBundle &PB = State.Bundles[BIdx];
      Plan.Templates[B] = PB.Template;
      Plan.NumSlots[B] = PB.NumSlots;
      for (unsigned S = 0; S < 3; ++S)
        Plan.SlotOpIdx[B][S] = -1;

      const IA64::TemplateInfo &TI = IA64::getTemplateInfo(PB.Template);
      for (unsigned S = Cycle.SlotBegin[B]; S < Cycle.SlotEnd[B]; ++S) {
        const bool IsMSlot = (TI.SlotUnits[S] == IA64::UnitM);
        const unsigned CurMOrd = MSlotOrdinal;
        if (IsMSlot)
          ++MSlotOrdinal;

        MachineInstr *SlotMI = nullptr;
        bool IsInsertedOrShifted = false;
        if (BIdx == TargetBIdx && SwapIntoSlot0 && S == 0) {
          SlotMI = &TentativeMI;
          IsInsertedOrShifted = true;
        } else if (BIdx == TargetBIdx && SwapIntoSlot0 && S == 1) {
          SlotMI = PB.Slots[0];
          IsInsertedOrShifted = true;
        } else if (BIdx == TargetBIdx && !SwapIntoSlot0 && S == TargetS) {
          SlotMI = &TentativeMI;
          IsInsertedOrShifted = true;
        } else if (!PB.IsNopSlot[S]) {
          SlotMI = PB.Slots[S];
        }
        if (!SlotMI)
          continue;

        if (SawCloser)
          return false;

        if (Nodes.size() >= MaxCycleOps)
          return false;
        DAGNode DN = makeLightweightNode(*SlotMI);
        if (!IA64::unitFitsSlot(DN.Unit, TI.SlotUnits[S]))
          return false;
        if (S != 0 && DN.MustBeFirst)
          return false;
        if (DN.MustBeSlot2 && S != 2)
          return false;
        if (EnforceIt2M0M1Port && IsMSlot && IsInsertedOrShifted &&
            CurMOrd >= 2 &&
            (isLFetchOpc(SlotMI->getOpcode()) ||
             DN.SlotCls == IA64::SlotM0M1))
          return false;
        if (SlotMI->mayLoad() || isLFetchOpc(SlotMI->getOpcode()))
          ++MemReadOrLFetch;
        if (DN.MustCloseCycle || DN.IsRealBranch)
          SawCloser = true;

        Plan.SlotOpIdx[B][S] = static_cast<int8_t>(Nodes.size());
        Nodes.push_back(std::move(DN));
      }
    }

    if (IsLFetch && MemReadOrLFetch > Limits.MaxMLoad)
      return false;

    SmallVector<const DAGNode *, MaxCycleOps> NodePtrs;
    for (const DAGNode &DN : Nodes)
      NodePtrs.push_back(&DN);
    if (!fitsCycleDispersal(NodePtrs, Plan, Limits, Cycle.Bundle0PostMidStop))
      return false;

    // Replay the complete cycle in emitted slot order through a fresh
    // IA64MCChecker (matching `llvm-ias -N so` with zero cross-group state).
    IA64MCChecker Chk;
    Chk.setItanium1(STI.isItanium1());
    SmallVector<std::string, 2> Diags;
    for (unsigned B = 0; B < Plan.NumBundles; ++B) {
      for (unsigned S = Cycle.SlotBegin[B]; S < Cycle.SlotEnd[B]; ++S) {
        int8_t Idx = Plan.SlotOpIdx[B][S];
        if (Idx < 0)
          continue;
        const DAGNode *N = NodePtrs[Idx];
        if (Chk.hasInstructionsInGroup()) {
          if (Chk.requiresStopAfterPrev())
            return false;
          Diags.clear();
          if (Chk.checkInstruction(N->TempMC, TII, Diags))
            return false;
        }
        Chk.recordInstruction(N->TempMC, TII);
      }
    }
    return true;
  };

  auto cycleModifiesGR = [&](const MBBScheduleState &State,
                             const CycleSpan &CS, MCRegister Reg) -> bool {
    for (unsigned B = 0; B < CS.NumBundles; ++B) {
      const PlannedBundle &PB = State.Bundles[CS.BundleIdxs[B]];
      for (unsigned S = CS.SlotBegin[B]; S < CS.SlotEnd[B]; ++S) {
        if (PB.IsNopSlot[S])
          continue;
        if (PB.Slots[S]->modifiesRegister(Reg, &TRI))
          return true;
      }
    }
    return false;
  };

  // Collect innermost natural loops (1..4 blocks).
  SmallVector<const MachineLoop *, 16> InnerLoops;
  auto collectInnerLoops = [&](auto &&Self, const MachineLoop *L) -> void {
    if (L->isInnermost()) {
      if (L->getNumBlocks() >= 1 && L->getNumBlocks() <= 4)
        InnerLoops.push_back(L);
      return;
    }
    for (const MachineLoop *Sub : *L)
      Self(Self, Sub);
  };
  for (const MachineLoop *TopL : *MLI)
    collectInnerLoops(collectInnerLoops, TopL);

  bool Changed = false;

  for (const MachineLoop *L : InnerLoops) {
    // Scan raw MBB->instrs() (not just State.Bundles) so hard region barriers
    // like INLINEASM and pre-existing BUNDLEs are reliably detected, along with
    // rotating-register SWP branches (br.ctop/br.wtop) and pre-existing lfetch.
    bool SkipLoop = false;
    unsigned PrefetchesInLoop = 0;
    SmallVector<MCRegister, 4> PrefetchedPtrs;

    for (MachineBasicBlock *MBB : L->getBlocks()) {
      if (MBB->isEHPad()) {
        SkipLoop = true;
        break;
      }
      for (const MachineInstr &MI : MBB->instrs()) {
        if (MI.isDebugInstr() || MI.isMetaInstruction() ||
            MI.isCFIInstruction() || MI.isEHLabel() || MI.isPosition() ||
            MI.isTransient())
          continue;
        if (MI.isInlineAsm() || MI.isBundle() ||
            IA64::isModSchedBranch(MI.getDesc().TSFlags)) {
          SkipLoop = true;
          break;
        }
        if (isLFetchOpc(MI.getOpcode())) {
          ++PrefetchesInLoop;
          if (MI.getNumOperands() >= 1 && MI.getOperand(0).isReg() &&
              MI.getOperand(0).getReg().isPhysical())
            PrefetchedPtrs.push_back(MI.getOperand(0).getReg().asMCReg());
        }
      }
      if (SkipLoop)
        break;
    }
    if (SkipLoop || PrefetchesInLoop >= MaxPrefetchesPerLoop)
      continue;

    // Order loop blocks with header first.
    SmallVector<MachineBasicBlock *, 4> LoopBBs;
    if (MachineBasicBlock *Hdr = L->getHeader())
      LoopBBs.push_back(Hdr);
    for (MachineBasicBlock *MBB : L->getBlocks()) {
      if (MBB != L->getHeader())
        LoopBBs.push_back(MBB);
    }

    for (MachineBasicBlock *MBB : LoopBBs) {
      if (PrefetchesInLoop >= MaxPrefetchesPerLoop)
        break;
      auto ItS = MBBStates.find(MBB);
      if (ItS == MBBStates.end())
        continue;
      MBBScheduleState &State = ItS->second;
      if (State.Bundles.size() < 2)
        continue;

      SmallVector<FlatSlotInfo, 64> FlatSlots;
      SmallVector<CycleSpan, 32> Cycles;
      buildCycles(State, FlatSlots, Cycles);
      if (Cycles.size() < 2)
        continue;

      // Record loop-carried live-ins of MBB so we only prefetch genuine
      // loop-carried streaming pointers (not local fixed-struct field bumps).
      std::array<uint64_t, 2> MBBLiveInGR = {0ULL, 0ULL};
      for (const MachineBasicBlock::RegisterMaskPair &LI : MBB->liveins()) {
        if (LI.PhysReg >= IA64::R0 && LI.PhysReg <= IA64::R127) {
          unsigned Idx = static_cast<unsigned>(LI.PhysReg - IA64::R0);
          MBBLiveInGR[Idx >> 6] |= (1ULL << (Idx & 63U));
        }
      }

      // Map memory base pointers used in this MBB (for pointer-bump ADDS).
      DenseMap<MCRegister, bool> AddrPtrIsWrite;
      for (const FlatSlotInfo &FS : FlatSlots) {
        const PlannedBundle &PB = State.Bundles[FS.BIdx];
        if (PB.IsNopSlot[FS.Slot])
          continue;
        const MachineInstr &MI = *PB.Slots[FS.Slot];
        if (extractInstQP(MI) != IA64::P0)
          continue;
        IA64::SpecKind SK = IA64::getSpecKind(MI.getDesc().TSFlags);
        if (SK == IA64::Spec_Control || SK == IA64::Spec_ControlData)
          continue;
        if (MCRegister Base = getMemBasePtrReg(MI)) {
          auto ItW = AddrPtrIsWrite.find(Base);
          if (ItW == AddrPtrIsWrite.end())
            AddrPtrIsWrite[Base] = MI.mayStore();
          else if (MI.mayStore())
            ItW->second = true;
        }
      }

      // Discover stride-bearing read/write streams in this MBB.
      SmallVector<StrideStream, 8> Streams;
      for (const FlatSlotInfo &FS : FlatSlots) {
        const PlannedBundle &PB = State.Bundles[FS.BIdx];
        if (PB.IsNopSlot[FS.Slot] || PB.IsFrameSetup || PB.IsFrameDestroy)
          continue;
        const MachineInstr &MI = *PB.Slots[FS.Slot];
        if (extractInstQP(MI) != IA64::P0)
          continue;
        const unsigned Opc = MI.getOpcode();
        const uint64_t TS = MI.getDesc().TSFlags;

        MCRegister Ptr;
        int64_t Stride = 0;
        bool IsWrite = false;

        if (IA64::getPostIncKind(TS) == IA64::PostInc_Imm &&
            MI.mayLoadOrStore() && !(MI.mayLoad() && MI.mayStore()) &&
            !isSpillOrFillOpc(Opc) && !isStackOrStaticMemOp(MI)) {
          IA64::SpecKind SK = IA64::getSpecKind(TS);
          if (SK == IA64::Spec_Control || SK == IA64::Spec_ControlData)
            continue;
          if (MI.mayLoad()) {
            if (IA64::isLdfp(TS)) {
              if (MI.getNumOperands() >= 4 && MI.getOperand(3).isReg() &&
                  MI.getOperand(3).getReg().isPhysical()) {
                Ptr = MI.getOperand(3).getReg().asMCReg();
                Stride = getLdfpPostIncStride(Opc);
              }
            } else if (MI.getNumOperands() >= 5 && MI.getOperand(2).isReg() &&
                       MI.getOperand(2).getReg().isPhysical() &&
                       MI.getOperand(3).isImm()) {
              Ptr = MI.getOperand(2).getReg().asMCReg();
              Stride = MI.getOperand(3).getImm();
            }
          } else {
            IsWrite = true;
            if (MI.getNumOperands() >= 5 && MI.getOperand(1).isReg() &&
                MI.getOperand(1).getReg().isPhysical() &&
                MI.getOperand(3).isImm()) {
              Ptr = MI.getOperand(1).getReg().asMCReg();
              Stride = MI.getOperand(3).getImm();
            }
          }
        } else if (Opc == IA64::ADDS && MI.getNumOperands() >= 4 &&
                   MI.getOperand(0).isReg() && MI.getOperand(1).isImm() &&
                   MI.getOperand(2).isReg() &&
                   MI.getOperand(0).getReg().isPhysical() &&
                   MI.getOperand(0).getReg() == MI.getOperand(2).getReg()) {
          MCRegister Cand = MI.getOperand(0).getReg().asMCReg();
          auto ItW = AddrPtrIsWrite.find(Cand);
          if (ItW != AddrPtrIsWrite.end()) {
            Ptr = Cand;
            Stride = MI.getOperand(1).getImm();
            IsWrite = ItW->second;
          }
        }

        if (!isValidStreamPtrReg(Ptr) || Stride <= 0 || Stride > 256)
          continue;
        // Require the pointer to be live-in to MBB (loop-carried stream).
        if (!isGRBitSet(MBBLiveInGR, Ptr))
          continue;
        if (llvm::is_contained(PrefetchedPtrs, Ptr))
          continue;
        bool AlreadyQueued = false;
        for (const StrideStream &Prev : Streams) {
          if (Prev.PtrReg == Ptr) {
            AlreadyQueued = true;
            break;
          }
        }
        if (!AlreadyQueued)
          Streams.push_back({Ptr, Stride, IsWrite, FS.CycleIdx, FS.RegionID});
      }

      if (Streams.empty())
        continue;

      SmallVector<uint32_t, 64> ScratchBusyAtSlot;
      SmallVector<std::array<uint64_t, 2>, 64> DefinedGRAtSlot;
      SmallVector<std::array<uint64_t, 2>, 64> LiveGRBeforeSlot;
      bool LivenessDirty = true;

      for (const StrideStream &Stream : Streams) {
        if (PrefetchesInLoop >= MaxPrefetchesPerLoop)
          break;
        if (llvm::is_contained(PrefetchedPtrs, Stream.PtrReg))
          continue;
        if (LivenessDirty) {
          computeLivenessAndDefs(*MBB, State, FlatSlots, ScratchBusyAtSlot,
                                 DefinedGRAtSlot, LiveGRBeforeSlot);
          LivenessDirty = false;
        }

        const unsigned LFetchOpc = Stream.IsWrite ? IA64::LFETCH_EXCL_NT1
                                                  : IA64::LFETCH_NT1;
        const int64_t Lookahead = (Stream.Stride >= 64) ? 256 : 128;

        // Option 1: 2-slot zero-cost lookahead prefetch using a dead volatile
        // scratch GR `rDead` across cycles `c1 < c2` in the same RegionID:
        //   c1 (M/I NOP): adds rDead = Lookahead, rPtr
        //   c2 (M NOP):   lfetch[.excl].nt1 [rDead]
        bool Inserted = false;
        unsigned BestDist = std::numeric_limits<unsigned>::max();
        int BestISlotPriority = -1; // Prefer I-slot over M-slot for ADDS.
        unsigned BestF1 = 0, BestF2 = 0;
        MCRegister BestDead;
        bool BestSwapSlot0 = false;

        for (unsigned C1 = 0; C1 < Cycles.size(); ++C1) {
          const CycleSpan &CS1 = Cycles[C1];
          if (CS1.RegionID != Stream.RegionID || CS1.HasUnsafeOp ||
              CS1.HasTerminator)
            continue;

          // Ensure Stream.PtrReg is not overwritten between C1 and
          // Stream.CycleIdx (so C1 reads the actual stream pointer value).
          bool PtrClobberedBetween = false;
          unsigned LoC = std::min(C1, Stream.CycleIdx);
          unsigned HiC = std::max(C1, Stream.CycleIdx);
          for (unsigned MidC = LoC; MidC < HiC; ++MidC) {
            if (MidC == Stream.CycleIdx)
              continue;
            if (cycleModifiesGR(State, Cycles[MidC], Stream.PtrReg)) {
              PtrClobberedBetween = true;
              break;
            }
          }
          if (PtrClobberedBetween)
            continue;

          // Collect candidate free M/I NOP slots in C1 (preferring I-slots).
          SmallVector<std::pair<unsigned, bool>, 4> CandF1s;
          for (unsigned F1 = CS1.FlatStart; F1 < CS1.FlatEnd; ++F1) {
            const FlatSlotInfo &FS1 = FlatSlots[F1];
            const PlannedBundle &PB1 = State.Bundles[FS1.BIdx];
            if (!PB1.IsNopSlot[FS1.Slot])
              continue;
            if (FS1.SlotUnit != IA64::UnitM && FS1.SlotUnit != IA64::UnitI)
              continue;
            if (isGRBitSet(DefinedGRAtSlot[F1], Stream.PtrReg) &&
                isGRBitSet(LiveGRBeforeSlot[F1], Stream.PtrReg))
              CandF1s.push_back({F1, false});

            // Allow Slot0/Slot1 swap inside a non-mid-stop .mmi/.mmb/.mmf
            // bundle when Slot1 is nop.m and Slot0 is a non-MustBeFirst op
            // (e.g., post-inc load) so ADDS can execute before the post-inc.
            if (FS1.Slot == 1 && FS1.SlotUnit == IA64::UnitM &&
                !PB1.IsNopSlot[0] &&
                IA64::getTemplateInfo(PB1.Template).MidStopSlot < 0 &&
                IA64::getTemplateInfo(PB1.Template).SlotUnits[0] ==
                    IA64::UnitM) {
              const MachineInstr &Slot0MI = *PB1.Slots[0];
              const uint64_t S0TS = Slot0MI.getDesc().TSFlags;
              if (!IA64::isPlaceFirst(S0TS) &&
                  IA64::getSlotClass(S0TS) != IA64::SlotM0Only &&
                  !isChkSOrChkA(Slot0MI) && F1 > CS1.FlatStart &&
                  isGRBitSet(DefinedGRAtSlot[F1 - 1], Stream.PtrReg) &&
                  isGRBitSet(LiveGRBeforeSlot[F1 - 1], Stream.PtrReg))
                CandF1s.push_back({F1, true});
            }
          }
          if (CandF1s.empty())
            continue;

          for (unsigned C2 = C1 + 1; C2 < Cycles.size(); ++C2) {
            const CycleSpan &CS2 = Cycles[C2];
            if (CS2.RegionID != Stream.RegionID)
              break;
            if (CS2.HasUnsafeOp)
              continue;
            unsigned Dist = C2 - C1;
            if (Dist > BestDist)
              break;

            // Find a scratch GR completely dead & untouched across [C1 .. C2].
            uint32_t BusyMask = 0;
            for (unsigned F = CS1.FlatStart; F < CS2.FlatEnd; ++F)
              BusyMask |= ScratchBusyAtSlot[F];
            if ((BusyMask & AllScratchMask) == AllScratchMask)
              continue;

            MCRegister DeadReg;
            for (unsigned K = 0; K < ScratchGRPool.size(); ++K) {
              if ((BusyMask & (1U << K)) != 0U)
                continue;
              MCRegister Cand = ScratchGRPool[K];
              if (Cand == Stream.PtrReg || MRI.isReserved(Cand))
                continue;
              DeadReg = Cand;
              break;
            }
            if (!DeadReg)
              continue;

            // Find a valid M-NOP slot in C2 for lfetch[.excl].nt1 [rDead].
            MachineInstr *TentativeLF =
                BuildMI(MF, DebugLoc(), TII.get(LFetchOpc))
                    .addReg(DeadReg)
                    .addReg(IA64::P0);
            unsigned ValidF2 = std::numeric_limits<unsigned>::max();
            for (unsigned F2 = CS2.FlatStart; F2 < CS2.FlatEnd; ++F2) {
              const FlatSlotInfo &FS2 = FlatSlots[F2];
              const PlannedBundle &PB2 = State.Bundles[FS2.BIdx];
              if (!PB2.IsNopSlot[FS2.Slot] || FS2.SlotUnit != IA64::UnitM)
                continue;
              if (validateCycleWithReplacement(State, CS2, FS2.BIdx, FS2.Slot,
                                               *TentativeLF,
                                               /*SwapIntoSlot0=*/false,
                                               /*IsLFetch=*/true)) {
                ValidF2 = F2;
                break;
              }
            }
            MF.deleteMachineInstr(TentativeLF);
            if (ValidF2 == std::numeric_limits<unsigned>::max())
              continue;

            // Validate ADDS in C1.
            MachineInstr *TentativeAdds =
                BuildMI(MF, DebugLoc(), TII.get(IA64::ADDS), DeadReg)
                    .addImm(Lookahead)
                    .addReg(Stream.PtrReg)
                    .addReg(IA64::P0);
            for (auto [F1, Swap0] : CandF1s) {
              const FlatSlotInfo &FS1 = FlatSlots[F1];
              int Prio = (FS1.SlotUnit == IA64::UnitI) ? 2 : (Swap0 ? 0 : 1);
              if (Dist == BestDist && Prio <= BestISlotPriority)
                continue;
              if (validateCycleWithReplacement(State, CS1, FS1.BIdx, FS1.Slot,
                                               *TentativeAdds, Swap0,
                                               /*IsLFetch=*/false)) {
                BestDist = Dist;
                BestISlotPriority = Prio;
                BestF1 = F1;
                BestF2 = ValidF2;
                BestDead = DeadReg;
                BestSwapSlot0 = Swap0;
                Inserted = true;
              }
            }
            MF.deleteMachineInstr(TentativeAdds);
          }
        }

        if (Inserted) {
          const FlatSlotInfo &FS1 = FlatSlots[BestF1];
          const FlatSlotInfo &FS2 = FlatSlots[BestF2];
          PlannedBundle &PB1 = State.Bundles[FS1.BIdx];
          PlannedBundle &PB2 = State.Bundles[FS2.BIdx];

          if (BestSwapSlot0) {
            MachineInstr *OldNop1 = PB1.Slots[1];
            MachineInstr *NewAdds =
                BuildMI(*MBB, PB1.Slots[0]->getIterator(), DebugLoc(),
                        TII.get(IA64::ADDS), BestDead)
                    .addImm(Lookahead)
                    .addReg(Stream.PtrReg)
                    .addReg(IA64::P0);
            PB1.Slots[1] = PB1.Slots[0];
            PB1.IsNopSlot[1] = false;
            PB1.Slots[0] = NewAdds;
            PB1.IsNopSlot[0] = false;
            State.MIToBundleIdx[NewAdds] = FS1.BIdx;
            OldNop1->eraseFromParent();
          } else {
            MachineInstr *OldNop1 = PB1.Slots[FS1.Slot];
            MachineInstr *NewAdds =
                BuildMI(*MBB, OldNop1->getIterator(), DebugLoc(),
                        TII.get(IA64::ADDS), BestDead)
                    .addImm(Lookahead)
                    .addReg(Stream.PtrReg)
                    .addReg(IA64::P0);
            PB1.Slots[FS1.Slot] = NewAdds;
            PB1.IsNopSlot[FS1.Slot] = false;
            State.MIToBundleIdx[NewAdds] = FS1.BIdx;
            OldNop1->eraseFromParent();
          }

          MachineInstr *OldNop2 = PB2.Slots[FS2.Slot];
          MachineInstr *NewLF =
              BuildMI(*MBB, OldNop2->getIterator(), DebugLoc(),
                      TII.get(LFetchOpc))
                  .addReg(BestDead)
                  .addReg(IA64::P0);
          PB2.Slots[FS2.Slot] = NewLF;
          PB2.IsNopSlot[FS2.Slot] = false;
          State.MIToBundleIdx[NewLF] = FS2.BIdx;
          OldNop2->eraseFromParent();

          State.AnyReordered = true;
          LivenessDirty = true;
          PrefetchedPtrs.push_back(Stream.PtrReg);
          ++PrefetchesInLoop;
          if (Stream.IsWrite)
            ++NumFreeSlotLFetchWrite;
          else
            ++NumFreeSlotLFetchRead;
          Changed = true;
          continue;
        }

        // Option 2: 1-slot direct prefetch `lfetch[.excl].nt1 [rPtr]` in a
        // later cycle `c2 > Stream.CycleIdx` after a large stride (>= 32B)
        // post-increment, before any subsequent dereference or redefinition
        // of `rPtr`.
        if (Stream.Stride < 32)
          continue;

        MachineInstr *TentativeDirect =
            BuildMI(MF, DebugLoc(), TII.get(LFetchOpc))
                .addReg(Stream.PtrReg)
                .addReg(IA64::P0);
        unsigned DirectF2 = std::numeric_limits<unsigned>::max();

        for (unsigned C2 = Stream.CycleIdx + 1; C2 < Cycles.size(); ++C2) {
          const CycleSpan &CS2 = Cycles[C2];
          if (CS2.RegionID != Stream.RegionID)
            break;
          bool PtrReloadedOrRedefined = false;
          for (unsigned F = CS2.FlatStart; F < CS2.FlatEnd; ++F) {
            const FlatSlotInfo &FS = FlatSlots[F];
            const PlannedBundle &PB = State.Bundles[FS.BIdx];
            if (PB.IsNopSlot[FS.Slot])
              continue;
            const MachineInstr &CurMI = *PB.Slots[FS.Slot];
            if (getMemBasePtrReg(CurMI) == Stream.PtrReg ||
                CurMI.modifiesRegister(Stream.PtrReg, &TRI)) {
              PtrReloadedOrRedefined = true;
              break;
            }
          }
          if (PtrReloadedOrRedefined)
            break;
          if (CS2.HasUnsafeOp)
            continue;
          for (unsigned F2 = CS2.FlatStart; F2 < CS2.FlatEnd; ++F2) {
            const FlatSlotInfo &FS2 = FlatSlots[F2];
            const PlannedBundle &PB2 = State.Bundles[FS2.BIdx];
            if (!PB2.IsNopSlot[FS2.Slot] || FS2.SlotUnit != IA64::UnitM)
              continue;
            if (!isGRBitSet(DefinedGRAtSlot[F2], Stream.PtrReg) ||
                !isGRBitSet(LiveGRBeforeSlot[F2], Stream.PtrReg))
              continue;
            if (validateCycleWithReplacement(State, CS2, FS2.BIdx, FS2.Slot,
                                             *TentativeDirect,
                                             /*SwapIntoSlot0=*/false,
                                             /*IsLFetch=*/true)) {
              DirectF2 = F2;
              break;
            }
          }
          if (DirectF2 != std::numeric_limits<unsigned>::max())
            break;
        }
        MF.deleteMachineInstr(TentativeDirect);

        if (DirectF2 != std::numeric_limits<unsigned>::max()) {
          const FlatSlotInfo &FS2 = FlatSlots[DirectF2];
          PlannedBundle &PB2 = State.Bundles[FS2.BIdx];
          MachineInstr *OldNop2 = PB2.Slots[FS2.Slot];
          MachineInstr *NewLF =
              BuildMI(*MBB, OldNop2->getIterator(), DebugLoc(),
                      TII.get(LFetchOpc))
                  .addReg(Stream.PtrReg)
                  .addReg(IA64::P0);
          PB2.Slots[FS2.Slot] = NewLF;
          PB2.IsNopSlot[FS2.Slot] = false;
          State.MIToBundleIdx[NewLF] = FS2.BIdx;
          OldNop2->eraseFromParent();

          State.AnyReordered = true;
          LivenessDirty = true;
          PrefetchedPtrs.push_back(Stream.PtrReg);
          ++PrefetchesInLoop;
          if (Stream.IsWrite)
            ++NumFreeSlotLFetchWrite;
          else
            ++NumFreeSlotLFetchRead;
          Changed = true;
        }
      }
    }
  }

  return Changed;
}

bool IA64VLIWBundlerScheduler::calibrateBranchHints(
    const DenseMap<MachineBasicBlock *, MBBScheduleState> &MBBStates) {
  if (OptNone)
    return false;

  auto getTargetBundles = [&](const MachineBasicBlock *Tgt) -> unsigned {
    if (!Tgt)
      return 0;
    auto It = MBBStates.find(Tgt);
    if (It == MBBStates.end())
      return 0;
    return static_cast<unsigned>(It->second.Bundles.size());
  };

  auto isLoopBackedge = [&](const MachineBasicBlock &Src,
                            const MachineBasicBlock &Dst) -> bool {
    if (&Src == &Dst)
      return true;
    if (!MLI)
      return false;
    const MachineLoop *L = MLI->getLoopFor(&Src);
    while (L) {
      if (L->getHeader() == &Dst)
        return true;
      L = L->getParentLoop();
    }
    return false;
  };

  auto isColdOrReturnBlock = [](const MachineBasicBlock &Tgt) -> bool {
    return Tgt.isEHPad() || Tgt.succ_empty();
  };

  // Itanium 2 Doc. 251110 §4.2.2: use .few for tight targets (<= 6 bundles)
  // and .many only for large hot loop headers (> 6 bundles) or large hot
  // straight-line targets (> 8 bundles).
  constexpr unsigned LoopManyThreshold = 6;
  constexpr unsigned HotTargetManyThreshold = 8;
  const BranchProbability ProbHigh(3, 4);
  const BranchProbability ProbHalf(1, 2);
  const BranchProbability ProbLow(1, 4);

  auto classifyDirectBranch =
      [&](const MachineBasicBlock &Src, const MachineBasicBlock &Dst,
          MCRegister QP) -> std::pair<BrWhetherHint, BrPrefetchHint> {
    const unsigned TgtBdls = getTargetBundles(&Dst);
    const bool Backedge = isLoopBackedge(Src, Dst);
    const bool IsLoopHdr = Backedge || (MLI && MLI->isLoopHeader(&Dst));
    const bool ColdOrRet = isColdOrReturnBlock(Dst);

    if (QP == IA64::P0) {
      BrPrefetchHint PH = ((IsLoopHdr && TgtBdls > LoopManyThreshold) ||
                           (!ColdOrRet && TgtBdls > HotTargetManyThreshold))
                              ? BrPrefetchHint::Many
                              : BrPrefetchHint::Few;
      return {BrWhetherHint::SPTK, PH};
    }

    BranchProbability P = ProbHalf;
    if (MBPI && Src.isSuccessor(&Dst))
      P = MBPI->getEdgeProbability(&Src, &Dst);

    BrWhetherHint WH;
    if (Backedge || P >= ProbHigh)
      WH = BrWhetherHint::DPTK;
    else if (P < ProbLow)
      WH = BrWhetherHint::DPNT;
    else if (ColdOrRet && P <= ProbHalf)
      WH = BrWhetherHint::DPNT;
    else if (P >= ProbHalf)
      WH = BrWhetherHint::DPTK;
    else
      WH = BrWhetherHint::DPNT;

    BrPrefetchHint PH =
        ((Backedge && TgtBdls > LoopManyThreshold) ||
         (WH == BrWhetherHint::DPTK && P >= ProbHigh && !ColdOrRet &&
          TgtBdls > HotTargetManyThreshold))
            ? BrPrefetchHint::Many
            : BrPrefetchHint::Few;
    return {WH, PH};
  };

  bool Changed = false;
  for (MachineBasicBlock &MBB : MF) {
    auto ItS = MBBStates.find(&MBB);
    if (ItS == MBBStates.end())
      continue;
    for (const PlannedBundle &PB : ItS->second.Bundles) {
      for (unsigned S = 0; S < PB.NumSlots; ++S) {
        if (PB.IsNopSlot[S])
          continue;
        MachineInstr &MI = *PB.Slots[S];
        const unsigned Opc = MI.getOpcode();
        if (isBranchClrOpc(Opc))
          continue;
        const uint64_t TS = MI.getDesc().TSFlags;
        unsigned NewOpc = Opc;

        if (Opc == IA64::BR_UNCOND_SPTK_FEW ||
            Opc == IA64::BR_UNCOND_SPTK_MANY) {
          if (MI.getNumOperands() >= 1 && MI.getOperand(0).isMBB()) {
            const MachineBasicBlock *Dst = MI.getOperand(0).getMBB();
            auto [WH, PH] = classifyDirectBranch(MBB, *Dst, IA64::P0);
            (void)WH;
            NewOpc = (PH == BrPrefetchHint::Many) ? IA64::BR_UNCOND_SPTK_MANY
                                                  : IA64::BR_UNCOND_SPTK_FEW;
          }
        } else if (IA64::isDirectBrCond(TS)) {
          // Leave sibling tail calls (GlobalAddress / ExternalSymbol targets)
          // untouched as br.cond.sptk.many.
          if (MI.getNumOperands() >= 1 && MI.getOperand(0).isMBB()) {
            const MachineBasicBlock *Dst = MI.getOperand(0).getMBB();
            auto [WH, PH] =
                classifyDirectBranch(MBB, *Dst, extractInstQP(MI));
            NewOpc = getBrCondOpc(WH, PH);
          }
        } else if (isBrlCondNonClrOpc(Opc)) {
          if (MI.getNumOperands() >= 1 && MI.getOperand(0).isMBB()) {
            const MachineBasicBlock *Dst = MI.getOperand(0).getMBB();
            auto [WH, PH] =
                classifyDirectBranch(MBB, *Dst, extractInstQP(MI));
            NewOpc = getBrlCondOpc(WH, PH);
          }
        } else if (MI.isReturn() && !MI.isCall() && Opc != IA64::RFI) {
          MCRegister QP = extractInstQP(MI);
          if (QP == IA64::P0)
            NewOpc = IA64::BR_RET_SPTK_MANY;
          else if (Opc == IA64::BR_RET_DPTK_MANY ||
                   Opc == IA64::BR_RET_DPNT_MANY)
            NewOpc = Opc; // Preserve MBPI-calibrated hint from foldLeafReturns.
          else
            NewOpc = MBB.succ_empty() ? IA64::BR_RET_DPTK_MANY
                                      : IA64::BR_RET_DPNT_MANY;
        } else if (IA64::isCountedBranch(TS)) {
          if (MI.getNumOperands() >= 1 && MI.getOperand(0).isMBB()) {
            unsigned TgtBdls = getTargetBundles(MI.getOperand(0).getMBB());
            NewOpc = (TgtBdls > LoopManyThreshold) ? IA64::BR_CLOOP_DPTK_MANY
                                                   : IA64::BR_CLOOP_DPTK_FEW;
          }
        } else if (IA64::isModSchedBranch(TS)) {
          if (MI.getNumOperands() >= 1 && MI.getOperand(0).isMBB()) {
            unsigned TgtBdls = getTargetBundles(MI.getOperand(0).getMBB());
            if (isBrCtopNonClrOpc(Opc))
              NewOpc = (TgtBdls > LoopManyThreshold) ? IA64::BR_CTOP_DPTK_MANY
                                                     : IA64::BR_CTOP_DPTK_FEW;
            else if (isBrWtopNonClrOpc(Opc))
              NewOpc = (TgtBdls > LoopManyThreshold) ? IA64::BR_WTOP_DPTK_MANY
                                                     : IA64::BR_WTOP_DPTK_FEW;
          }
        }

        if (NewOpc != Opc) {
          MI.setDesc(TII.get(NewOpc));
          ++NumBranchesCalibrated;
          Changed = true;
        }
      }
    }
  }

  return Changed;
}

void IA64VLIWBundlerScheduler::finalizeMBB(MachineBasicBlock &MBB,
                                           MBBScheduleState &State) {
  if (State.Bundles.empty())
    return;

  // Recompute kill flags safely across the reordered unbundled MBB BEFORE
  // finalizing TargetOpcode::BUNDLE headers.
  if (State.AnyReordered)
    fixupKillsPredicatedSafe(MBB, MRI, TRI);

  // Finalize all planned 128-bit bundles in MBB.
  SmallVector<MachineInstr *, 32> BundleHeaders;
  BundleHeaders.reserve(State.Bundles.size());
  MachineInstr *FirstTermB = nullptr;
  unsigned FirstTermIdx = static_cast<unsigned>(State.Bundles.size());

  for (unsigned BIdx = 0, E = State.Bundles.size(); BIdx < E; ++BIdx) {
    const PlannedBundle &PB = State.Bundles[BIdx];
    MachineBasicBlock::instr_iterator First = PB.Slots[0]->getIterator();
    MachineBasicBlock::instr_iterator Last =
        std::next(PB.Slots[PB.NumSlots - 1]->getIterator());
    MachineInstr *Header =
        finalizeIA64Bundle(MF, MBB, First, Last, PB.Template, &TRI);
    BundleHeaders.push_back(Header);
    if (PB.HasTerminator && !FirstTermB) {
      FirstTermB = Header;
      FirstTermIdx = BIdx;
    }
  }

  // Re-attach transparent meta/debug instructions cleanly around their
  // finalized bundles, clamping non-debug/non-terminator metas strictly
  // before FirstTermB and placing IMPLICIT_DEF before its earliest consumer.
  for (const RegionEmitRecord &Rec : State.EmitRecords) {
    const unsigned RStart = Rec.BundleStartIdx;
    const unsigned REnd = Rec.BundleEndIdx;
    if (RStart >= REnd || REnd > BundleHeaders.size())
      continue;

    SmallVector<MachineBasicBlock::instr_iterator, 16> NextBundleStart;
    NextBundleStart.reserve(REnd - RStart + 1);
    for (unsigned B = RStart; B < REnd; ++B)
      NextBundleStart.push_back(BundleHeaders[B]->getIterator());
    NextBundleStart.push_back(
        getBundleEnd(BundleHeaders[REnd - 1]->getIterator()));

    for (const PendingMeta &PM : Rec.Metas) {
      MachineInstr *MetaMI = PM.MI;
      auto AnchorIt = State.MIToBundleIdx.find(PM.AnchorMI);
      unsigned BIdx =
          (AnchorIt != State.MIToBundleIdx.end()) ? AnchorIt->second : RStart;
      unsigned LocalBIdx =
          (BIdx >= RStart && BIdx < REnd) ? (BIdx - RStart) : 0U;

      if (MetaMI->isImplicitDef() && MetaMI->getNumOperands() >= 1 &&
          MetaMI->getOperand(0).isReg() &&
          MetaMI->getOperand(0).getReg().isPhysical()) {
        MCRegister DefReg = MetaMI->getOperand(0).getReg().asMCReg();

        unsigned EarliestUseBIdx = REnd;
        for (unsigned Pos = PM.OrigRegionPos, E = Rec.OrigInsts.size();
             Pos < E; ++Pos) {
          const MachineInstr *OrigMI = Rec.OrigInsts[Pos];
          if (!OrigMI->readsRegister(DefReg, &TRI))
            continue;
          auto ItB = State.MIToBundleIdx.find(OrigMI);
          if (ItB != State.MIToBundleIdx.end() && ItB->second < EarliestUseBIdx)
            EarliestUseBIdx = ItB->second;
        }

        if (EarliestUseBIdx < REnd) {
          unsigned TargetIdx = std::min(EarliestUseBIdx, FirstTermIdx);
          MBB.splice(BundleHeaders[TargetIdx]->getIterator(), &MBB,
                     MetaMI->getIterator());
          continue;
        }

        if (bundleHasUncondNonDeadDef(*BundleHeaders[BIdx], DefReg, TRI)) {
          MetaMI->eraseFromParent();
          continue;
        }

        unsigned LatestPriorBIdx = BIdx;
        for (unsigned Pos = 0; Pos < PM.OrigRegionPos; ++Pos) {
          const MachineInstr *OrigMI = Rec.OrigInsts[Pos];
          if (!OrigMI->readsRegister(DefReg, &TRI) &&
              !OrigMI->definesRegister(DefReg, &TRI))
            continue;
          auto ItB = State.MIToBundleIdx.find(OrigMI);
          if (ItB != State.MIToBundleIdx.end() && ItB->second > LatestPriorBIdx)
            LatestPriorBIdx = ItB->second;
        }
        if (FirstTermB && LatestPriorBIdx >= FirstTermIdx) {
          MBB.splice(FirstTermB->getIterator(), &MBB, MetaMI->getIterator());
        } else {
          unsigned TargetLocal =
              (LatestPriorBIdx >= RStart && LatestPriorBIdx < REnd)
                  ? (LatestPriorBIdx - RStart)
                  : LocalBIdx;
          MBB.splice(NextBundleStart[TargetLocal + 1], &MBB,
                     MetaMI->getIterator());
        }
        continue;
      }

      if (MetaMI->isTerminator()) {
        MBB.splice(NextBundleStart[LocalBIdx + 1], &MBB,
                   MetaMI->getIterator());
        continue;
      }

      if (MetaMI->isDebugInstr()) {
        if (FirstTermB && BIdx >= FirstTermIdx)
          MBB.splice(FirstTermB->getIterator(), &MBB, MetaMI->getIterator());
        else
          MBB.splice(NextBundleStart[LocalBIdx + 1], &MBB,
                     MetaMI->getIterator());
        continue;
      }

      if (MetaMI->isKill()) {
        bool RedefinedInBundle = false;
        for (const MachineOperand &MO : MetaMI->operands()) {
          if (MO.isReg() && MO.getReg().isPhysical() &&
              BundleHeaders[BIdx]->definesRegister(MO.getReg(), &TRI)) {
            RedefinedInBundle = true;
            break;
          }
        }
        if (RedefinedInBundle || (FirstTermB && BIdx >= FirstTermIdx)) {
          MetaMI->eraseFromParent();
          continue;
        }
      }

      if (FirstTermB && BIdx >= FirstTermIdx) {
        MBB.splice(FirstTermB->getIterator(), &MBB, MetaMI->getIterator());
      } else {
        MBB.splice(NextBundleStart[LocalBIdx + 1], &MBB,
                   MetaMI->getIterator());
      }
    }
  }
}

void IA64VLIWBundlerScheduler::emitTrailingCallSentinels(bool &Changed) {
  // Per Intel SDM Vol. 3 (`br.call`/`brl.call` sets b0 = bundle_ip + 16) and
  // SCRA §11.4 (unwind lookup requires Begin <= b0 < End), emit a trailing
  // 16-byte sentinel bundle whenever a procedure or WinEH funclet's final
  // emitted bundle contains a non-tail call instruction.
  auto bundleContainsNonTailCall = [](const MachineBasicBlock &MBB,
                                      const MachineInstr &MI) -> bool {
    if (MI.isCall() && !MI.isReturn())
      return true;
    if (!MI.isBundle())
      return false;
    for (auto MII = std::next(MI.getIterator()), MIE = MBB.instr_end();
         MII != MIE && MII->isInsideBundle(); ++MII) {
      if (MII->isCall() && !MII->isReturn())
        return true;
    }
    return false;
  };

  for (auto RegionBegin = MF.begin(), MFEnd = MF.end(); RegionBegin != MFEnd;) {
    auto RegionEnd = std::next(RegionBegin);
    while (RegionEnd != MFEnd && !RegionEnd->isEHFuncletEntry() &&
           !RegionEnd->isBeginSection())
      ++RegionEnd;

    bool LastIsCall = false;
    bool FoundAny = false;
    for (auto MBBI = RegionEnd; MBBI != RegionBegin && !FoundAny;) {
      --MBBI;
      for (auto MII = MBBI->rbegin(), MIE = MBBI->rend(); MII != MIE; ++MII) {
        const MachineInstr &MI = *MII;
        if (MI.isMetaInstruction() || MI.isDebugInstr() ||
            MI.isCFIInstruction() || MI.isPosition() || MI.isImplicitDef() ||
            MI.isKill() || MI.isTransient())
          continue;
        FoundAny = true;
        LastIsCall = bundleContainsNonTailCall(*MBBI, MI);
        break;
      }
    }

    if (LastIsCall) {
      MachineBasicBlock &TailMBB = *std::prev(RegionEnd);
      auto B0 = BuildMI(TailMBB, TailMBB.end(), DebugLoc(),
                        TII.get(IA64::BREAK_M))
                    .addImm(0)
                    .addReg(IA64::P0);
      BuildMI(TailMBB, TailMBB.end(), DebugLoc(), TII.get(IA64::NOP_M))
          .addImm(0)
          .addReg(IA64::P0);
      auto B2 = BuildMI(TailMBB, TailMBB.end(), DebugLoc(),
                        TII.get(IA64::NOP_I))
                    .addImm(0)
                    .addReg(IA64::P0);
      finalizeIA64Bundle(MF, TailMBB, B0->getIterator(),
                         std::next(B2->getIterator()), 0x09, &TRI);
      Changed = true;
    }

    RegionBegin = RegionEnd;
  }
}

static SmallSet<MCRegister, 32>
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

/// Return true if \p Reg is a remapped parent-scope outgoing call-argument
/// stacked GR (`out0..out{NumOuts-1}` mapped to `r(32 + sol + k)`). When
/// `sol + k >= 80` (`r112..r127`), MRI marks the register reserved for the
/// register allocator, yet it behaves as a normal outgoing argument slot.
static bool isRemappedOutArgGR(MCRegister Reg, const MachineBasicBlock &MBB,
                               const IA64MachineFunctionInfo *IA64MFI,
                               const SmallSet<MCRegister, 32> &GlobalSaveRegs) {
  if (!IA64MFI || !IA64MFI->getUsesAlloc())
    return false;
  const MachineBasicBlock *ScopeEntry = IA64MFI->getScopeEntryForMBB(MBB);
  if (ScopeEntry && ScopeEntry != &MBB.getParent()->front())
    return false;
  const unsigned FirstOut = IA64::R32 + IA64MFI->getSol();
  const unsigned EndOut = FirstOut + IA64MFI->getNumOuts();
  return Reg.id() >= FirstOut && Reg.id() < EndOut &&
         !GlobalSaveRegs.contains(Reg);
}

/// Return true if \p MI is a predicated pure non-trapping GR ALU/move
/// instruction eligible for dead-path de-predication, outputting its single
/// destination GR and non-P0 qualifying predicate.
static bool isSafeDepredicateALU(
    const MachineInstr &MI, const MachineBasicBlock &MBB,
    const MachineRegisterInfo &MRI, const IA64MachineFunctionInfo *IA64MFI,
    const SmallSet<MCRegister, 32> &GlobalSaveRegs, MCRegister &OutDefReg,
    MCRegister &OutQualPred) {
  const uint64_t TS = MI.getDesc().TSFlags;
  if (MI.mayLoadOrStore() || MI.hasUnmodeledSideEffects() || MI.isBranch() ||
      MI.isCall() || MI.isReturn() || MI.isTerminator() ||
      MI.getDesc().isTrap() || MI.getDesc().isCompare() || MI.isInlineAsm() ||
      MI.isPseudo() || MI.isBundle() || MI.isMetaInstruction() ||
      MI.isDebugInstr() || MI.getFlag(MachineInstr::FrameSetup) ||
      MI.getFlag(MachineInstr::FrameDestroy) || MI.mayRaiseFPException() ||
      IA64::isFP(TS) || IA64::isPlaceFirst(TS) || IA64::isPlaceLast(TS) ||
      IA64::isPlaceSlot2(TS) || IA64::isNopOrHint(TS) ||
      IA64::isUncondPredWriter(TS) ||
      IA64::getParallelCmpKind(TS) != IA64::ParCmpNone ||
      IA64::getCheckKind(TS) != IA64::Check_None ||
      IA64::getALATKind(TS) != IA64::ALAT_None)
    return false;

  if (!IA64::isPredicated(TS) || !IA64::isPredicableTS(TS))
    return false;

  MCRegister QP = extractInstQP(MI);
  if (QP < IA64::P1 || QP > IA64::P63)
    return false;

  const unsigned Opc = MI.getOpcode();
  const IA64::UnitKind U = IA64::getUnitKind(TS);
  if (U == IA64::UnitA) {
    // All non-compare A-unit ops are pure non-trapping integer ALU.
  } else if (U == IA64::UnitI) {
    if (!IA64InstrInfo::isPureIUnitALU(Opc))
      return false;
  } else if (U == IA64::UnitX) {
    if (Opc != IA64::MOVL)
      return false;
  } else {
    return false;
  }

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
      const bool IsReservedNonOut =
          MRI.isReserved(Reg) &&
          !isRemappedOutArgGR(Reg, MBB, IA64MFI, GlobalSaveRegs);
      if (MO.isDead() || MO.isImplicit() || isConstantHardwiredReg(Reg) ||
          IsReservedNonOut || !IA64::GRRegClass.contains(Reg) ||
          Reg == IA64::R1 || Reg == IA64::R12 || Reg == IA64::R13)
        return false;
      if (FoundDef.isValid())
        return false;
      FoundDef = Reg;
    } else if (!MO.isImplicit()) {
      // Non-QP explicit register sources must be GRs.
      int PIdx = MI.findFirstPredOperandIdx();
      if (PIdx >= 0 && &MO == &MI.getOperand(PIdx))
        continue;
      if (!IA64::GRRegClass.contains(Reg))
        return false;
    } else if (MO.getReg() != FoundDef && !MO.isUndef()) {
      // Reject unexpected implicit register reads (e.g., AR/PR/FR).
      return false;
    }
  }

  if (!FoundDef.isValid())
    return false;
  OutDefReg = FoundDef;
  OutQualPred = QP;
  return true;
}

using GRNaTMask = std::array<uint64_t, 2>;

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
static DenseMap<const MachineBasicBlock *, GRNaTMask>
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
static bool isGRProvenNonNaTAt(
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
/// whose destination \p rd is proven dead along every `!p` execution path.
///
/// Removing the qualifying predicate breaks the 1-cycle RAW edge from the
/// compare defining `p`, allowing the ALU/move (such as outgoing call argument
/// setup or branch-arm constant materialization) to co-issue with earlier
/// loads or with `cmp + (p) br`, eliminating standalone 1-op `cmp.unc` stop
/// groups.
static bool depredicateDeadPathALU(
    MachineBasicBlock &MBB, const IA64InstrInfo &TII,
    const TargetRegisterInfo &TRI, const MachineRegisterInfo &MRI,
    const IA64MachineFunctionInfo *IA64MFI,
    const SmallSet<MCRegister, 32> &GlobalSaveRegs,
    const DenseMap<const MachineBasicBlock *, GRNaTMask> *EntryGRNaT,
    bool HasAnyControlSpecGR, bool HasAnyControlSpecFP) {
  if (MBB.size() < 2)
    return false;

  const MachineFunction &MF = *MBB.getParent();
  SmallSet<MCRegister, 16> CSRSet;
  if (const MCPhysReg *CSRs = TRI.getCalleeSavedRegs(&MF)) {
    for (const MCPhysReg *R = CSRs; *R; ++R)
      CSRSet.insert(*R);
  }

  const MachineBasicBlock *NextMBB = nullptr;
  if (auto NextIt = std::next(MBB.getIterator()); NextIt != MF.end())
    NextMBB = &*NextIt;

  auto isRegLiveInMBB = [&](const MachineBasicBlock &B, MCRegister Reg) -> bool {
    for (const auto &LI : B.liveins()) {
      if (TRI.regsOverlap(LI.PhysReg, Reg))
        return true;
    }
    return false;
  };

  auto extractDirectBranchTarget =
      [&](const MachineInstr &MI) -> const MachineBasicBlock * {
    unsigned Opc = MI.getOpcode();
    if ((Opc == IA64::BR_UNCOND_SPTK_FEW || Opc == IA64::BR_UNCOND_SPTK_MANY ||
         IA64::isDirectBrCond(MI.getDesc().TSFlags) ||
         isBrlCondNonClrOpc(Opc)) &&
        MI.getNumOperands() >= 1 && MI.getOperand(0).isMBB())
      return MI.getOperand(0).getMBB();
    return nullptr;
  };

  // Discover an exact complement predicate CompP for P (where P | CompP == 1
  // and P & CompP == 0) from an earlier unpredicated dual-complement compare
  // (or `.or.andcm` chain) in MBB whose sources are not unchecked speculative
  // loads.
  auto findExactComplementPred =
      [&](MachineBasicBlock::iterator CurIt, MCRegister P) -> MCRegister {
    MCRegister ChainComp;
    SmallPtrSet<const MachineInstr *, 4> ChainParCmps;
    SmallVector<const MachineInstr *, 4> CmpChain;
    auto DefIt = CurIt;
    while (DefIt != MBB.begin()) {
      --DefIt;
      if (isTransparentMeta(*DefIt))
        continue;
      if (DefIt->isCall() || DefIt->isInlineAsm() ||
          TII.isPredicateBarrier(*DefIt))
        return MCRegister();
      if (!DefIt->modifiesRegister(P, &TRI))
        continue;

      if (IA64::getParallelCmpKind(DefIt->getDesc().TSFlags) ==
              IA64::ParCmpOrAndCm &&
          extractInstQP(*DefIt) == IA64::P0 && DefIt->getNumOperands() >= 2 &&
          DefIt->getOperand(0).isReg() && DefIt->getOperand(1).isReg() &&
          DefIt->getOperand(0).getReg().isPhysical() &&
          DefIt->getOperand(1).getReg().isPhysical()) {
        MCRegister Op0 = DefIt->getOperand(0).getReg().asMCReg();
        MCRegister Op1 = DefIt->getOperand(1).getReg().asMCReg();
        MCRegister Comp = (Op0 == P) ? Op1 : ((Op1 == P) ? Op0 : MCRegister());
        if (Comp >= IA64::P1 && Comp <= IA64::P63 && Comp != P &&
            (!ChainComp || ChainComp == Comp)) {
          ChainComp = Comp;
          ChainParCmps.insert(&*DefIt);
          CmpChain.push_back(&*DefIt);
          continue;
        }
        return MCRegister();
      }

      if (IA64InstrInfo::isDualComplementCompare(*DefIt) &&
          extractInstQP(*DefIt) == IA64::P0 && DefIt->getNumOperands() >= 2 &&
          DefIt->getOperand(0).isReg() && DefIt->getOperand(1).isReg() &&
          DefIt->getOperand(0).getReg().isPhysical() &&
          DefIt->getOperand(1).getReg().isPhysical()) {
        MCRegister Op0 = DefIt->getOperand(0).getReg().asMCReg();
        MCRegister Op1 = DefIt->getOperand(1).getReg().asMCReg();
        MCRegister Comp = (Op0 == P) ? Op1 : ((Op1 == P) ? Op0 : MCRegister());
        if (Comp < IA64::P1 || Comp > IA64::P63 || Comp == P ||
            (ChainComp && ChainComp != Comp))
          return MCRegister();
        // Verify Comp is unmodified between DefIt and CurIt (ignoring chain).
        for (auto Fwd = std::next(DefIt); Fwd != CurIt; ++Fwd) {
          if (isTransparentMeta(*Fwd) || ChainParCmps.contains(&*Fwd))
            continue;
          if (Fwd->isCall() || Fwd->isInlineAsm() ||
              TII.isPredicateBarrier(*Fwd) || Fwd->modifiesRegister(Comp, &TRI))
            return MCRegister();
        }
        CmpChain.push_back(&*DefIt);

        // Guard against speculative NaT / NaTVal inputs to any compare in
        // CmpChain: on IA-64, comparing a NaT GR or NaTVal FR clears BOTH P
        // and Comp to 0 (violating P | Comp == 1).
        for (const MachineInstr *CMI : CmpChain) {
          if (IA64::isFP(CMI->getDesc().TSFlags)) {
            if (HasAnyControlSpecFP || HasAnyControlSpecGR)
              return MCRegister();
            continue;
          }
          if (!HasAnyControlSpecGR)
            continue;
          for (unsigned I = 2, E = CMI->getNumOperands(); I < E; ++I) {
            const MachineOperand &MO = CMI->getOperand(I);
            if (!MO.isReg() || MO.isDef() || MO.isImplicit() ||
                !MO.getReg().isPhysical() ||
                !IA64::GRRegClass.contains(MO.getReg()) ||
                MO.getReg() == IA64::R0)
              continue;
            if (!isGRProvenNonNaTAt(MBB, CMI->getIterator(),
                                    MO.getReg().asMCReg(), TRI, EntryGRNaT))
              return MCRegister();
          }
        }
        return Comp;
      }
      return MCRegister();
    }
    return MCRegister();
  };

  bool AnyChanged = false;
  for (unsigned Round = 0; Round < 6; ++Round) {
    // Track GRs guaranteed to be architecturally initialized along all paths
    // entering each instruction (live-ins + architectural fixed regs +
    // unpredicated defs), ensuring de-predicated ops never depend on a
    // P-predicated producer or read uninitialized registers.
    LivePhysRegs AlwaysDef(TRI);
    AlwaysDef.addLiveIns(MBB);
    AlwaysDef.addReg(IA64::R1);
    AlwaysDef.addReg(IA64::R12);
    AlwaysDef.addReg(IA64::R13);

    bool Changed = false;
    for (auto It = MBB.begin(), End = MBB.end(); It != End; ++It) {
      MachineInstr &MI = *It;
      if (isTransparentMeta(MI))
        continue;

      MCRegister DstReg, P;
      if (!isSafeDepredicateALU(MI, MBB, MRI, IA64MFI, GlobalSaveRegs, DstReg,
                                P)) {
        if (MI.isInlineAsm()) {
          AlwaysDef.clear();
          AlwaysDef.addReg(IA64::R1);
          AlwaysDef.addReg(IA64::R12);
          AlwaysDef.addReg(IA64::R13);
        } else if (extractInstQP(MI) == IA64::P0) {
          if (MI.isCall()) {
            for (const MachineOperand &MO : MI.operands()) {
              if (!MO.isRegMask())
                continue;
              for (unsigned R = IA64::R2; R <= IA64::R127; ++R) {
                if (R == IA64::R12 || R == IA64::R13)
                  continue;
                if (MO.clobbersPhysReg(R))
                  AlwaysDef.removeReg(R);
              }
            }
          }
          for (const MachineOperand &MO : MI.defs()) {
            if (!MO.isReg() || !MO.getReg().isPhysical() ||
                !IA64::GRRegClass.contains(MO.getReg()))
              continue;
            MCRegister Reg = MO.getReg().asMCReg();
            if (Reg == IA64::R0 || Reg == IA64::R1 || Reg == IA64::R12 ||
                Reg == IA64::R13)
              continue;
            if (MO.isDead())
              AlwaysDef.removeReg(Reg);
            else
              AlwaysDef.addReg(Reg);
          }
        }
        continue;
      }

      // All explicit GR sources must already be initialized on all paths.
      // Hardwired constant registers (r0) are never stored in LivePhysRegs
      // (TRI->isConstantPhysReg returns true) and are always defined.
      bool AllSourcesAlwaysDef = true;
      int PIdx = MI.findFirstPredOperandIdx();
      for (unsigned I = 0, E = MI.getNumOperands(); I < E; ++I) {
        if (static_cast<int>(I) == PIdx)
          continue;
        const MachineOperand &MO = MI.getOperand(I);
        if (!MO.isReg() || MO.isDef() || MO.isImplicit())
          continue;
        MCRegister SrcR = MO.getReg().asMCReg();
        if (!isConstantHardwiredReg(SrcR) && !AlwaysDef.contains(SrcR)) {
          AllSourcesAlwaysDef = false;
          break;
        }
      }
      if (!AllSourcesAlwaysDef)
        continue;

      MCRegister CompP = findExactComplementPred(It, P);

      // Avoid introducing a WAW stall with an earlier mutually-exclusive write
      // to DstReg in the same scheduling region (e.g., `(CompP) r19 = 1`).
      bool EarlierMutexWrite = false;
      if (CompP.isValid()) {
        for (auto Back = It; Back != MBB.begin();) {
          --Back;
          if (isTransparentMeta(*Back))
            continue;
          if (Back->getOpcode() == IA64::STOP ||
              Back->getOpcode() == IA64::STOP_TERM ||
              isHardRegionBarrier(*Back) || Back->isCall() ||
              Back->isTerminator())
            break;
          if (Back->modifiesRegister(DstReg, &TRI) &&
              extractInstQP(*Back) == CompP) {
            EarlierMutexWrite = true;
            break;
          }
        }
      }
      if (EarlierMutexWrite)
        continue;

      // Track whether DstReg may hold a live definition along the `!P` path
      // (live-in to MBB or defined by any non-current-P instruction prior to
      // It). Walk backward so any earlier def predicated on an older value of
      // P (prior to a redefinition of P) is conservatively treated as `!P`.
      bool DefOnNotP = AlwaysDef.contains(DstReg);
      if (!DefOnNotP && CompP.isValid()) {
        bool PStillSame = true;
        for (auto Back = It; Back != MBB.begin();) {
          --Back;
          if (isTransparentMeta(*Back))
            continue;
          if (Back->isInlineAsm() || Back->isBundle()) {
            DefOnNotP = true;
            break;
          }
          if (Back->isCall() || TII.isPredicateBarrier(*Back))
            PStillSame = false;
          if (Back->modifiesRegister(DstReg, &TRI)) {
            const bool StrictlyCurrentP =
                PStillSame && extractInstQP(*Back) == P &&
                !TII.isUncondPredicateDef(*Back);
            if (!StrictlyCurrentP) {
              DefOnNotP = true;
              break;
            }
          }
          if (Back->modifiesRegister(P, &TRI))
            PStillSame = false;
        }
      }

      // Forward dataflow proof: verify DstReg is dead along every `!P` path.
      bool PValid = true;
      bool CompValid = CompP.isValid();
      bool DeadOnNotP = true;
      bool TerminatedOnNotP = false;
      SmallPtrSet<const MachineBasicBlock *, 4> POnlyBranchTargets;
      SmallPtrSet<const MachineBasicBlock *, 4> OtherBranchTargets;

      for (auto Fwd = std::next(It); Fwd != End; ++Fwd) {
        const MachineInstr &J = *Fwd;
        if (isTransparentMeta(J))
          continue;
        if (J.isInlineAsm() || J.isBundle() || J.isEHLabel() ||
            J.isEHScopeReturn() || J.getDesc().isTrap() ||
            IA64::isModSchedBranch(J.getDesc().TSFlags) ||
            IA64::isCountedBranch(J.getDesc().TSFlags) ||
            (J.isIndirectBranch() && !J.isReturn())) {
          DeadOnNotP = false;
          break;
        }

        const MCRegister JQ = extractInstQP(J);
        const bool JIsUnc = TII.isUncondPredicateDef(J);

        // Case 1: Instruction predicated by P (never executes when !P).
        if (PValid && JQ == P && !JIsUnc) {
          if (const MachineBasicBlock *Tgt = extractDirectBranchTarget(J))
            POnlyBranchTargets.insert(Tgt);
          continue;
        }

        // Case 2: Instruction predicated by CompP == !P (always runs on !P).
        if (CompValid && JQ == CompP && !JIsUnc) {
          if (J.readsRegister(DstReg, &TRI)) {
            bool IsCallPreservationTieOnly = false;
            if (!DefOnNotP && J.isCall() && !MBB.hasEHPadSuccessor() &&
                J.modifiesRegister(DstReg, &TRI)) {
              IsCallPreservationTieOnly = true;
              for (const MachineOperand &MO : J.operands()) {
                if (MO.isReg() && MO.readsReg() && MO.getReg().isPhysical() &&
                    TRI.regsOverlap(MO.getReg().asMCReg(), DstReg) &&
                    !MO.isImplicit()) {
                  IsCallPreservationTieOnly = false;
                  break;
                }
              }
            }
            if (!IsCallPreservationTieOnly) {
              DeadOnNotP = false;
              break;
            }
            TerminatedOnNotP = true;
            break;
          }
          if (J.isReturn()) {
            if (CSRSet.contains(DstReg))
              DeadOnNotP = false;
            TerminatedOnNotP = true;
            break;
          }
          if (J.isBranch()) {
            const MachineBasicBlock *Tgt = extractDirectBranchTarget(J);
            if (!Tgt || isRegLiveInMBB(*Tgt, DstReg))
              DeadOnNotP = false;
            TerminatedOnNotP = true;
            break;
          }
          if (J.isCall()) {
            if (!MBB.hasEHPadSuccessor() && J.modifiesRegister(DstReg, &TRI)) {
              TerminatedOnNotP = true;
              break;
            }
          }
          // Avoid introducing a 1-cycle WAW stall against a later mutually-
          // exclusive `(CompP)` non-call write to DstReg (which otherwise
          // co-issues 0-cycle via PPG).
          if (J.modifiesRegister(DstReg, &TRI)) {
            DeadOnNotP = false;
            break;
          }
          if (TII.isPredicateBarrier(J) || J.modifiesRegister(P, &TRI))
            PValid = false;
          if (TII.isPredicateBarrier(J) || J.modifiesRegister(CompP, &TRI))
            CompValid = false;
          continue;
        }

        // Case 3: Unpredicated or other-predicated instruction (may run on !P).
        if (J.readsRegister(DstReg, &TRI)) {
          DeadOnNotP = false;
          break;
        }

        if (J.isReturn()) {
          if (CSRSet.contains(DstReg)) {
            DeadOnNotP = false;
            break;
          }
          if (JQ == IA64::P0) {
            TerminatedOnNotP = true;
            break;
          }
          continue;
        }

        if (J.isBranch()) {
          const MachineBasicBlock *Tgt = extractDirectBranchTarget(J);
          if (!Tgt) {
            DeadOnNotP = false;
            break;
          }
          if (isRegLiveInMBB(*Tgt, DstReg)) {
            DeadOnNotP = false;
            break;
          }
          OtherBranchTargets.insert(Tgt);
          if (JQ == IA64::P0 && J.isUnconditionalBranch()) {
            TerminatedOnNotP = true;
            break;
          }
          continue;
        }

        if (J.isCall()) {
          if (JQ == IA64::P0 && !MBB.hasEHPadSuccessor() &&
              J.modifiesRegister(DstReg, &TRI)) {
            TerminatedOnNotP = true;
            break;
          }
          if (J.modifiesRegister(DstReg, &TRI))
            DefOnNotP = true;
          if (TII.isPredicateBarrier(J) || J.modifiesRegister(P, &TRI))
            PValid = false;
          if (CompValid &&
              (TII.isPredicateBarrier(J) || J.modifiesRegister(CompP, &TRI)))
            CompValid = false;
          continue;
        }

        // Unpredicated full overwrite of DstReg (excluding chk.s tied def).
        if (JQ == IA64::P0 &&
            IA64::getCheckKind(J.getDesc().TSFlags) == IA64::Check_None &&
            J.modifiesRegister(DstReg, &TRI)) {
          TerminatedOnNotP = true;
          break;
        }
        if (J.modifiesRegister(DstReg, &TRI))
          DefOnNotP = true;

        if (TII.isPredicateBarrier(J) || J.modifiesRegister(P, &TRI))
          PValid = false;
        if (CompValid &&
            (TII.isPredicateBarrier(J) || J.modifiesRegister(CompP, &TRI)))
          CompValid = false;
      }

      if (!DeadOnNotP)
        continue;

      if (!TerminatedOnNotP) {
        // Check every successor reachable on `!P` (everything except targets
        // reached strictly by `(P) br.cond` that are not also fallthrough or
        // reached by another branch).
        for (const MachineBasicBlock *Succ : MBB.successors()) {
          bool StrictlyPOnly = POnlyBranchTargets.contains(Succ) &&
                               !OtherBranchTargets.contains(Succ) &&
                               Succ != NextMBB && !Succ->isEHPad();
          if (StrictlyPOnly)
            continue;
          if (isRegLiveInMBB(*Succ, DstReg)) {
            DeadOnNotP = false;
            break;
          }
        }
        if (!DeadOnNotP)
          continue;
      }

      // Safe to de-predicate! Set qualifying predicate to P0 and remove any
      // predicate-preservation implicit use of DstReg.
      MachineOperand &QPOp = MI.getOperand(PIdx);
      QPOp.setReg(IA64::P0);
      QPOp.setIsKill(false);
      QPOp.setIsUndef(false);
      for (unsigned I = MI.getNumOperands(); I > 0; --I) {
        const MachineOperand &MO = MI.getOperand(I - 1);
        if (MO.isReg() && MO.isImplicit() && !MO.isDef() &&
            MO.getReg() == DstReg)
          MI.removeOperand(I - 1);
      }
      AlwaysDef.addReg(DstReg);
      Changed = true;
      AnyChanged = true;
    }

    if (!Changed)
      break;
  }

  return AnyChanged;
}

/// Promote the non-parallel anchor compare of a `.or.andcm` reduction chain
/// into a dependency-free `cmp.eq.unc pF, pT = r0, r0` initializer plus a
/// parallel `.or.andcm` compare whenever the anchor compare depends on an
/// earlier local load/ALU in the same scheduling region.
///
/// Without pre-initialization, `cmp.unc` and `cmp.or.andcm` suffer a 1-cycle
/// architectural WAW stall on `(pT, pF)`, stranding the anchor compare in a
/// separate stop group. Pre-initializing `(pT, pF)` with zero-dependency
/// `cmp.eq.unc pF, pT = r0, r0` hides initialization alongside earlier loads
/// or ALU work so all `.or.andcm` terms and the trailing branch co-issue in a
/// single cycle.
static bool promoteParallelCompareInits(MachineBasicBlock &MBB,
                                        const IA64InstrInfo &TII,
                                        const TargetRegisterInfo &TRI,
                                        const MachineRegisterInfo &MRI,
                                        bool HasAnyControlSpecGR) {
  if (MBB.size() < 3)
    return false;

  LivePhysRegs LiveOut(TRI);
  LiveOut.addLiveOuts(MBB);

  auto isPredDeadAfter = [&](MachineBasicBlock::iterator AfterIt,
                             MCRegister PReg) -> bool {
    if (!PReg.isValid() || PReg == IA64::P0)
      return true;
    for (auto It = AfterIt, End = MBB.end(); It != End; ++It) {
      if (It->isDebugInstr() || It->isMetaInstruction())
        continue;
      if (It->isBundle() || It->readsRegister(PReg, &TRI) ||
          TII.isPredicateBarrier(*It))
        return false;
      if (It->isCall()) {
        // Only an unpredicated call unconditionally clobbers PReg via RegMask.
        if (!TII.isPredicated(*It) && It->modifiesRegister(PReg, &TRI))
          return true;
        continue;
      }
      if (!TII.isPredicated(*It) && !TII.isParallelPredicateDef(*It) &&
          It->modifiesRegister(PReg, &TRI))
        return true;
    }
    return !LiveOut.contains(PReg);
  };

  auto isRegionBreak = [&](const MachineInstr &MI) -> bool {
    return MI.getOpcode() == IA64::STOP || MI.getOpcode() == IA64::STOP_TERM ||
           isHardRegionBarrier(MI) || MI.isCall() || MI.isTerminator() ||
           MI.getFlag(MachineInstr::FrameSetup) ||
           MI.getFlag(MachineInstr::FrameDestroy) ||
           TII.isPredicateBarrier(MI);
  };

  bool Changed = false;
  for (auto It = MBB.begin(), End = MBB.end(); It != End; ++It) {
    MachineInstr &ParMI = *It;
    if (isTransparentMeta(ParMI) || isRegionBreak(ParMI))
      continue;
    IA64::ParallelCmpKind ChainKind =
        IA64::getParallelCmpKind(ParMI.getDesc().TSFlags);
    if (ChainKind != IA64::ParCmpOrAndCm && ChainKind != IA64::ParCmpOr &&
        ChainKind != IA64::ParCmpAnd)
      continue;
    if (ParMI.getNumOperands() < 2 || !ParMI.getOperand(0).isReg() ||
        !ParMI.getOperand(1).isReg() ||
        !ParMI.getOperand(0).getReg().isPhysical() ||
        !ParMI.getOperand(1).getReg().isPhysical())
      continue;

    MCRegister PT = ParMI.getOperand(0).getReg().asMCReg();
    MCRegister PF = ParMI.getOperand(1).getReg().asMCReg();
    if (PT == PF || (PT == IA64::P0 && PF == IA64::P0))
      continue;
    // Single-target `.or` / `.and` chains write `(PT, p0)`.
    if ((ChainKind == IA64::ParCmpOr || ChainKind == IA64::ParCmpAnd) &&
        (PT == IA64::P0 || PF != IA64::P0))
      continue;
    MCRegister ParQP = extractInstQP(ParMI);
    if (ChainKind == IA64::ParCmpOrAndCm && ParQP != IA64::P0)
      continue;
    if (ParQP != IA64::P0 && (ParQP == PT || ParQP == PF))
      continue;

    // Scan backward within the same scheduling region to locate the anchor
    // non-parallel compare initializing (PT, PF).
    MachineInstr *AnchorMI = nullptr;
    bool ValidChain = true;
    for (auto Back = It; Back != MBB.begin();) {
      --Back;
      if (isTransparentMeta(*Back))
        continue;
      if (isRegionBreak(*Back)) {
        ValidChain = false;
        break;
      }
      bool ModPT = (PT != IA64::P0) && Back->modifiesRegister(PT, &TRI);
      bool ModPF = (PF != IA64::P0) && Back->modifiesRegister(PF, &TRI);
      bool ReadPT = (PT != IA64::P0) && Back->readsRegister(PT, &TRI);
      bool ReadPF = (PF != IA64::P0) && Back->readsRegister(PF, &TRI);
      if (!ModPT && !ModPF && !ReadPT && !ReadPF)
        continue;

      // Another matching parallel compare in the same chain: keep walking back
      // to the anchor.
      MCRegister BackQP = extractInstQP(*Back);
      if (IA64::getParallelCmpKind(Back->getDesc().TSFlags) == ChainKind &&
          (ChainKind != IA64::ParCmpOrAndCm || BackQP == IA64::P0) &&
          (BackQP == IA64::P0 || (BackQP != PT && BackQP != PF)) &&
          Back->getNumOperands() >= 2 && Back->getOperand(0).isReg() &&
          Back->getOperand(1).isReg() && Back->getOperand(0).getReg() == PT &&
          Back->getOperand(1).getReg() == PF)
        continue;

      // Must be an unpredicated non-parallel compare defining PT/PF.
      if (!Back->isCompare() || Back->isPseudo() ||
          extractInstQP(*Back) != IA64::P0 ||
          TII.isParallelPredicateDef(*Back) || Back->getNumOperands() < 4 ||
          !Back->getOperand(0).isReg() || !Back->getOperand(1).isReg() ||
          !Back->getOperand(0).getReg().isPhysical() ||
          !Back->getOperand(1).getReg().isPhysical()) {
        ValidChain = false;
        break;
      }
      AnchorMI = &*Back;
      break;
    }
    if (!ValidChain || !AnchorMI)
      continue;

    // Verify AnchorMI defines (PT, PF) with matching polarity and no live
    // extra predicate sibling that would be dropped.
    MCRegister A0 = AnchorMI->getOperand(0).getReg().asMCReg();
    MCRegister A1 = AnchorMI->getOperand(1).getReg().asMCReg();
    MCRegister FoldPred;
    bool InvertCond = false;
    MCRegister DroppedSibling;

    if (ChainKind == IA64::ParCmpOr || ChainKind == IA64::ParCmpAnd) {
      if (A0 == PT) {
        FoldPred = PT;
        DroppedSibling = (A1 != IA64::P0) ? A1 : MCRegister();
      } else if (A1 == PT) {
        FoldPred = PT;
        DroppedSibling = (A0 != IA64::P0) ? A0 : MCRegister();
      } else {
        continue;
      }
      InvertCond = false;
    } else if (PT != IA64::P0 && PF != IA64::P0) {
      if ((A0 == PT && A1 == PF) || (A0 == PF && A1 == PT)) {
        FoldPred = PT;
        InvertCond = false;
      } else {
        continue;
      }
    } else if (PT != IA64::P0) {
      if (A0 == PT) {
        FoldPred = PT;
        DroppedSibling = (A1 != IA64::P0) ? A1 : MCRegister();
      } else if (A1 == PT) {
        FoldPred = PT;
        DroppedSibling = (A0 != IA64::P0) ? A0 : MCRegister();
      } else {
        continue;
      }
      InvertCond = false;
    } else {
      // AND-only mode (PT == P0, PF != P0).
      if (A0 == PF) {
        FoldPred = PF;
        DroppedSibling = (A1 != IA64::P0) ? A1 : MCRegister();
      } else if (A1 == PF) {
        FoldPred = PF;
        DroppedSibling = (A0 != IA64::P0) ? A0 : MCRegister();
      } else {
        continue;
      }
      InvertCond = true;
    }

    if (DroppedSibling.isValid() &&
        !isPredDeadAfter(std::next(AnchorMI->getIterator()), DroppedSibling))
      continue;

    if (!TII.canFoldToParallelCmp(*AnchorMI, FoldPred, InvertCond))
      continue;

    // Collect explicit non-constant GR sources of AnchorMI.
    SmallVector<MCRegister, 2> AnchorSrcGRs;
    for (unsigned I = 2, E = AnchorMI->getNumOperands(); I < E; ++I) {
      const MachineOperand &MO = AnchorMI->getOperand(I);
      if (MO.isReg() && !MO.isDef() && !MO.isImplicit() &&
          MO.getReg().isPhysical() && IA64::GRRegClass.contains(MO.getReg()) &&
          MO.getReg() != IA64::R0)
        AnchorSrcGRs.push_back(MO.getReg().asMCReg());
    }
    if (AnchorSrcGRs.empty())
      continue;

    // On IA-64, normal `cmp.unc` clears both predicates on NaT while parallel
    // compares leave targets unchanged (preserving pre-init values). When MF
    // contains control-speculative GR loads, require every source of AnchorMI
    // to be locally proven non-NaT.
    if (HasAnyControlSpecGR) {
      bool AllNonNaT = true;
      for (MCRegister SrcR : AnchorSrcGRs) {
        if (!isGRProvenNonNaTAt(
                MBB, MachineBasicBlock::const_iterator(AnchorMI->getIterator()),
                SrcR, TRI, /*EntryGRNaT=*/nullptr)) {
          AllNonNaT = false;
          break;
        }
      }
      if (!AllNonNaT)
        continue;
    }

    // Walk backward from AnchorMI to find the earliest clean insertion point
    // for zero-dependency `cmp.eq.unc` init and confirm AnchorMI has a real >=1
    // cycle local producer in that span so the init hides in an earlier cycle.
    auto InsertPt = AnchorMI->getIterator();
    bool HasLocalProducer = false;
    for (auto Back = AnchorMI->getIterator(); Back != MBB.begin();) {
      --Back;
      if (isTransparentMeta(*Back))
        continue;
      if (isRegionBreak(*Back))
        break;
      if ((PT != IA64::P0 && (Back->readsRegister(PT, &TRI) ||
                              Back->modifiesRegister(PT, &TRI))) ||
          (PF != IA64::P0 && (Back->readsRegister(PF, &TRI) ||
                              Back->modifiesRegister(PF, &TRI))))
        break;
      InsertPt = Back;
      const uint64_t BackTS = Back->getDesc().TSFlags;
      auto BackSK = IA64::getSpecKind(BackTS);
      if (IA64::getCheckKind(BackTS) == IA64::Check_None &&
          BackSK != IA64::Spec_Control && BackSK != IA64::Spec_ControlData) {
        for (MCRegister SrcR : AnchorSrcGRs) {
          if (Back->modifiesRegister(SrcR, &TRI)) {
            HasLocalProducer = true;
            break;
          }
        }
      }
    }
    if (!HasLocalProducer)
      continue;

    // Rewrite AnchorMI into the matching parallel compare kind and insert the
    // zero-dependency `cmp.eq.unc` pre-initializer:
    //   - ParCmpOrAndCm: `cmp.eq.unc PF, PT = r0, r0` (PF=1, PT=0)
    //   - ParCmpOr:      `cmp.eq.unc p0, PT = r0, r0` (PT=0)
    //   - ParCmpAnd:     `cmp.eq.unc PT, p0 = r0, r0` (PT=1)
    MCRegister TargetTrue = (PT != IA64::P0) ? PT : MCRegister();
    MCRegister TargetFalse = (PF != IA64::P0) ? PF : MCRegister();
    if (!TII.foldToParallelCmp(*AnchorMI, FoldPred, ChainKind, TargetTrue,
                               TargetFalse, MCRegister(), InvertCond))
      continue;

    MCRegister InitOneDest =
        (ChainKind == IA64::ParCmpAnd) ? PT : PF;
    MCRegister InitZeroDest =
        (ChainKind == IA64::ParCmpAnd) ? IA64::P0 : PT;
    BuildMI(MBB, InsertPt, AnchorMI->getDebugLoc(), TII.get(IA64::CMP_EQ_UNC))
        .addReg(InitOneDest,
                RegState::Define | getDeadRegState(InitOneDest == IA64::P0))
        .addReg(InitZeroDest,
                RegState::Define | getDeadRegState(InitZeroDest == IA64::P0))
        .addReg(IA64::R0)
        .addReg(IA64::R0)
        .addReg(IA64::P0);
    Changed = true;
  }

  return Changed;
}

//===----------------------------------------------------------------------===//
// Post-RA Cross-Branch Global Wavefront Hoisting & Fallthrough Call Co-Issue
//===----------------------------------------------------------------------===//

static bool isVolatileScratchGR(MCRegister Reg) {
  return (Reg >= IA64::R14 && Reg <= IA64::R31) ||
         (Reg >= IA64::R2 && Reg <= IA64::R3) ||
         (Reg >= IA64::R8 && Reg <= IA64::R11);
}

static bool isVolatileScratchFR(MCRegister Reg, bool AllowHighFRRename) {
  return (Reg >= IA64::F6 && Reg <= IA64::F15) ||
         (AllowHighFRRename && Reg >= IA64::F32 && Reg <= IA64::F127);
}

static bool isRenamableLocalPR(MCRegister Reg) {
  return Reg >= IA64::P1 && Reg <= IA64::P15;
}

static bool isMovToNonRetBROpc(unsigned Opc) {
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

static bool isPureNonTrappingFPUOpc(unsigned Opc) {
  switch (Opc) {
  case IA64::FMERGE_S:
  case IA64::FMERGE_NS:
  case IA64::FMERGE_SE:
  case IA64::FPMERGE_S:
  case IA64::FPMERGE_NS:
  case IA64::FPMERGE_SE:
  case IA64::FAND:
  case IA64::FANDCM:
  case IA64::FOR:
  case IA64::FXOR:
  case IA64::FSWAP:
  case IA64::FSWAP_NL:
  case IA64::FSWAP_NR:
  case IA64::FMIX_LR:
  case IA64::FMIX_R:
  case IA64::FMIX_L:
  case IA64::FSXT_R:
  case IA64::FSXT_L:
  case IA64::FSELECT:
  case IA64::FCVT_XF:
  case IA64::XMA_L:
  case IA64::XMA_H:
  case IA64::XMA_HU:
    return true;
  default:
    return false;
  }
}

static bool isPureSetfGetfOpc(unsigned Opc, bool HasAnyControlSpecFP) {
  switch (Opc) {
  case IA64::SETF_SIG:
  case IA64::SETF_EXP:
  case IA64::SETF_S:
  case IA64::SETF_D:
    return true;
  case IA64::GETF_SIG:
  case IA64::GETF_EXP:
  case IA64::GETF_S:
  case IA64::GETF_D:
    return !HasAnyControlSpecFP;
  default:
    return false;
  }
}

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
static void updateSuccLiveInsAfterHoist(MachineBasicBlock &SuccBB,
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
static bool collectTrailingTerminators(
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

/// Extract the raw physical GR base pointer operand of a single-def,
/// non-post-increment M-unit load without stream-prefetch filtering.
static MCRegister getRawLoadBasePtrReg(const MachineInstr &MI) {
  if (!MI.mayLoad() || MI.mayStore() || MI.getNumDefs() != 1 ||
      MI.getNumOperands() < 2)
    return MCRegister();
  const MachineOperand &BaseMO = MI.getOperand(1);
  if (!BaseMO.isReg() || BaseMO.isDef() || !BaseMO.getReg().isPhysical())
    return MCRegister();
  MCRegister BaseR = BaseMO.getReg().asMCReg();
  if (!IA64::GRRegClass.contains(BaseR))
    return MCRegister();
  return BaseR;
}

/// Return true if \p MI is a guaranteed non-trapping post-RA instruction safe
/// to execute speculatively across a conditional branch (when its defs are
/// dead on all alternate exits), or non-speculatively when \p AllowNonSpecLoads
/// is true (unconditional single-successor edge with no preceding trap barrier).
/// Sets \p OutIsSafeLoad and \p OutIsInvariantLoad when \p MI is a load.
static bool isSpeculativelySafePostRAHoistOp(
    const MachineInstr &MI, const IA64InstrInfo &TII,
    const MachineRegisterInfo &MRI, const MachineFrameInfo &MFI,
    const SmallSet<MCRegister, 32> &ForbiddenDefs,
    const SmallSet<MCRegister, 16> &ProvenNonNaTGRs,
    const SmallSet<MCRegister, 16> &ProvenConstGPBase,
    const SmallSet<MCRegister, 16> &ProvenConstStackBase, bool AllowSafeLoads,
    bool AllowSpecControlLoads, bool AllowNonSpecLoads,
    bool PredTailAllowsStackLoad, bool HasAnyControlSpecGR,
    bool HasAnyControlSpecFP, bool &OutIsSafeLoad, bool &OutIsInvariantLoad) {
  OutIsSafeLoad = false;
  OutIsInvariantLoad = false;

  const uint64_t TS = MI.getDesc().TSFlags;
  const unsigned Opc = MI.getOpcode();
  if (MI.hasUnmodeledSideEffects() || MI.isBranch() || MI.isCall() ||
      MI.isReturn() || MI.isTerminator() || MI.getDesc().isTrap() ||
      MI.isInlineAsm() || MI.isPseudo() || MI.isBundle() ||
      MI.isMetaInstruction() || MI.isDebugInstr() ||
      MI.getFlag(MachineInstr::FrameSetup) ||
      MI.getFlag(MachineInstr::FrameDestroy) || MI.mayRaiseFPException() ||
      IA64::isPlaceFirst(TS) || IA64::isPlaceLast(TS) ||
      IA64::isPlaceSlot2(TS) || (TS & IA64::TSFlagsPlaceStopBefore) != 0 ||
      (TS & IA64::TSFlagsPlaceStopAfter) != 0 || IA64::isNopOrHint(TS) ||
      IA64::getCheckKind(TS) != IA64::Check_None ||
      IA64::getALATKind(TS) != IA64::ALAT_None ||
      IA64::getParallelCmpKind(TS) != IA64::ParCmpNone)
    return false;

  // Must be unpredicated (qp == p0).
  if (extractInstQP(MI) != IA64::P0)
    return false;

  const IA64::UnitKind U = IA64::getUnitKind(TS);
  if (MI.mayStore())
    return false;

  if (MI.mayLoad()) {
    if (U != IA64::UnitM || MI.hasOrderedMemoryRef() ||
        isOrderedMemoryOp(MI, TII) || isLd8FillOpc(Opc) || IA64::isLdfp(TS) ||
        MI.getNumDefs() != 1)
      return false;

    const auto SpecKind = IA64::getSpecKind(TS);
    if (SpecKind == IA64::Spec_Control) {
      // Hardware control-speculative loads (`ld*.s`) defer all data faults and
      // NaT consumption into NaT/NaTVal on the destination register. Require
      // unordered non-volatile memory semantics and SP stability.
      if (!AllowSpecControlLoads || !PredTailAllowsStackLoad)
        return false;
      for (const MachineMemOperand *MMO : MI.memoperands()) {
        if (!MMO->isLoad() || MMO->isStore() || MMO->isVolatile() ||
            MMO->isAtomic() || !MMO->isUnordered())
          return false;
      }
      OutIsSafeLoad = true;
      OutIsInvariantLoad = false;
    } else if (SpecKind != IA64::Spec_None) {
      return false;
    } else {
      bool ProvenSafe = false;
      bool AllInvariant = true;
      if (AllowSafeLoads && !MI.memoperands_empty()) {
        MCRegister BaseR = getRawLoadBasePtrReg(MI);
        if (BaseR.isValid()) {
          ProvenSafe = true;
          for (const MachineMemOperand *MMO : MI.memoperands()) {
            if (!MMO->isLoad() || MMO->isStore() || MMO->isVolatile() ||
                MMO->isAtomic() || !MMO->getSize().hasValue()) {
              ProvenSafe = false;
              break;
            }
            const uint64_t AccessBytes = MMO->getSize().getValue();
            if (AccessBytes == 0 || AccessBytes > 8 ||
                !isPowerOf2_64(AccessBytes) ||
                MMO->getAlign().value() < AccessBytes) {
              ProvenSafe = false;
              break;
            }
            const PseudoSourceValue *PSV = MMO->getPseudoValue();
            if (!PSV) {
              ProvenSafe = false;
              break;
            }
            if (PSV->isGOT()) {
              if (!ProvenConstGPBase.contains(BaseR)) {
                ProvenSafe = false;
                break;
              }
              continue;
            }
            if (PSV->isConstantPool()) {
              if (!ProvenConstGPBase.contains(BaseR) || MMO->getOffset() < 0) {
                ProvenSafe = false;
                break;
              }
              continue;
            }
            AllInvariant = false;
            if (PredTailAllowsStackLoad && ProvenConstStackBase.contains(BaseR)) {
              if (const auto *FSV =
                      dyn_cast<FixedStackPseudoSourceValue>(PSV)) {
                int FI = FSV->getFrameIndex();
                int64_t Off = MMO->getOffset();
                int64_t ObjSize = MFI.getObjectSize(FI);
                if (!MFI.isVariableSizedObjectIndex(FI) &&
                    !MFI.isDeadObjectIndex(FI) && Off >= 0 && ObjSize > 0 &&
                    static_cast<uint64_t>(Off) + AccessBytes <=
                        static_cast<uint64_t>(ObjSize))
                  continue;
              }
            }
            ProvenSafe = false;
            break;
          }
        }
      }
      if (ProvenSafe) {
        OutIsSafeLoad = true;
        OutIsInvariantLoad = AllInvariant;
      } else if (AllowNonSpecLoads && PredTailAllowsStackLoad) {
        // Non-speculative unconditional edge: allow regular unordered loads
        // subject to full store-alias disambiguation.
        for (const MachineMemOperand *MMO : MI.memoperands()) {
          if (!MMO->isLoad() || MMO->isStore() || MMO->isVolatile() ||
              MMO->isAtomic() || !MMO->isUnordered())
            return false;
        }
        OutIsSafeLoad = true;
        OutIsInvariantLoad = false;
      } else {
        return false;
      }
    }
  } else {
    bool OpcAllowed = false;
    if (U == IA64::UnitA) {
      // Pure integer ALU and non-parallel integer compares (`cmp*.unc`).
      OpcAllowed = !IA64::isFP(TS);
    } else if (U == IA64::UnitI) {
      if (IA64InstrInfo::isPureIUnitALU(Opc))
        OpcAllowed = true;
      else if (MI.getDesc().isCompare() && !IA64::isFP(TS))
        OpcAllowed = true; // tbit*.unc / tnat*.unc
      else if (isMovToNonRetBROpc(Opc)) {
        // Intel SDM Vol. 3: `mov bX = rY` raises Register NaT Consumption if
        // GR[rY].nat == 1; guard with ProvenNonNaTGRs when ld*.s is present.
        if (!HasAnyControlSpecGR) {
          OpcAllowed = true;
        } else if (MI.getNumOperands() >= 2 && MI.getOperand(1).isReg() &&
                   MI.getOperand(1).getReg().isPhysical() &&
                   ProvenNonNaTGRs.contains(
                       MI.getOperand(1).getReg().asMCReg())) {
          OpcAllowed = true;
        }
      }
    } else if (U == IA64::UnitX) {
      OpcAllowed = (Opc == IA64::MOVL);
    } else if (U == IA64::UnitM) {
      OpcAllowed = isPureSetfGetfOpc(Opc, HasAnyControlSpecFP);
    } else if (U == IA64::UnitF) {
      OpcAllowed = isPureNonTrappingFPUOpc(Opc);
    }
    if (!OpcAllowed)
      return false;
  }

  // Validate ALL operands: physical regs only, no RegMasks, no special AR
  // accesses, and EVERY non-constant def (including `dead` defs, which still
  // physically overwrite the register!) must be legal & non-forbidden.
  bool HasLiveDef = false;
  for (const MachineOperand &MO : MI.operands()) {
    if (MO.isRegMask())
      return false;
    if (!MO.isReg())
      continue;
    if (!MO.getReg().isPhysical())
      return false;
    MCRegister Reg = MO.getReg().asMCReg();
    if (MO.isDef()) {
      if (isConstantHardwiredReg(Reg))
        continue;
      if (MRI.isReserved(Reg) || ForbiddenDefs.contains(Reg) ||
          Reg == IA64::R1 || Reg == IA64::R12 || Reg == IA64::R13 ||
          (Reg >= IA64::AR0 && Reg <= IA64::AR127))
        return false;
      if (IA64::BRRegClass.contains(Reg) && Reg != IA64::B6 &&
          Reg != IA64::B7)
        return false;
      if (!MO.isDead())
        HasLiveDef = true;
    } else if (MO.isUndef() && MO.isImplicit()) {
      continue;
    } else {
      if (Reg == IA64::AR36 || Reg == IA64::AR40 || Reg == IA64::AR64 ||
          Reg == IA64::AR65 || Reg == IA64::AR66)
        return false;
    }
  }

  return HasLiveDef;
}

static bool isRenamableLocalGR(MCRegister Reg) {
  return isVolatileScratchGR(Reg) || (Reg >= IA64::R32 && Reg <= IA64::R127);
}

static bool isRenamableLocalFR(MCRegister Reg, bool AllowHighFRRename) {
  return isVolatileScratchFR(Reg, AllowHighFRRename);
}

/// On-demand anti-dependency scratch GR/FR renamer for cross-branch hoisting:
/// when a single-def candidate \p *MIIt writes a block-local GR or volatile FR
/// \p DefReg that is live on an alternate exit or read by a skipped earlier op
/// in \p SuccBB, attempt to rename \p DefReg's block-local live range in
/// \p SuccBB to a free volatile scratch register at zero RSE sof cost.
static MCRegister tryRenameLocalScratchDefForHoist(
    MachineBasicBlock &SuccBB, MachineBasicBlock::iterator MIIt,
    MCRegister DefReg, bool AllowHighFRRename, const IA64InstrInfo &TII,
    const TargetRegisterInfo &TRI, const MachineRegisterInfo &MRI,
    const LivePhysRegs &OtherExitLive, const LivePhysRegs &SuccLiveIn,
    const LivePhysRegs &SuccLiveOut, const LiveRegUnits &BlockedInSucc,
    const LiveRegUnits &PredTailDefs,
    const SmallSet<MCRegister, 32> &ForbiddenDefs) {
  const bool IsGR = isRenamableLocalGR(DefReg);
  const bool IsFR = !IsGR && isRenamableLocalFR(DefReg, AllowHighFRRename);
  if ((!IsGR && !IsFR) || MRI.isReserved(DefReg) ||
      ForbiddenDefs.contains(DefReg))
    return MCRegister();
  const bool OrigIsStacked = IsGR && (DefReg >= IA64::R32 && DefReg <= IA64::R127);

  MachineInstr &DefMI = *MIIt;
  int DefOpIdx = -1;
  for (unsigned I = 0, E = DefMI.getNumOperands(); I < E; ++I) {
    const MachineOperand &MO = DefMI.getOperand(I);
    if (!MO.isReg() || !MO.getReg().isPhysical())
      continue;
    if (MO.isDef()) {
      if (MO.isImplicit() || MO.isTied() || MO.isDead() ||
          MO.getReg() != Register(DefReg) || DefOpIdx != -1)
        return MCRegister();
      DefOpIdx = static_cast<int>(I);
    } else if (MO.isImplicit() && MO.getReg() == Register(DefReg)) {
      return MCRegister();
    }
  }
  if (DefOpIdx < 0)
    return MCRegister();

  const TargetRegisterClass *DefRC = TII.getRegClass(DefMI.getDesc(), DefOpIdx);
  if (!DefRC)
    return MCRegister();

  // Trace the complete local live range of DefReg in SuccBB after MIIt.
  SmallVector<std::pair<MachineInstr *, unsigned>, 8> UseOps;
  SmallVector<std::pair<MachineInstr *, unsigned>, 4> DebugOps;
  SmallVector<const TargetRegisterClass *, 4> ReqRCs;
  ReqRCs.push_back(DefRC);

  LiveRegUnits UsedInSpan(TRI);
  auto markInstRegs = [&](const MachineInstr &J) {
    if (J.isDebugInstr() || J.isKill())
      return;
    for (const MachineOperand &MO : J.operands()) {
      if (MO.isReg() && MO.getReg().isPhysical())
        UsedInSpan.addReg(MO.getReg().asMCReg());
      else if (MO.isRegMask()) {
        if (IsGR) {
          for (unsigned R = IA64::R2; R <= IA64::R31; ++R)
            if (isVolatileScratchGR(R) && MO.clobbersPhysReg(R))
              UsedInSpan.addReg(R);
        } else {
          for (unsigned F = IA64::F6; F <= IA64::F15; ++F)
            if (MO.clobbersPhysReg(F))
              UsedInSpan.addReg(F);
          if (AllowHighFRRename) {
            for (unsigned F = IA64::F32; F <= IA64::F127; ++F)
              if (MO.clobbersPhysReg(F))
                UsedInSpan.addReg(F);
          }
        }
      }
    }
  };

  // Mark all regs touched before and at MIIt in SuccBB.
  for (auto PreIt = SuccBB.begin(); PreIt != std::next(MIIt); ++PreIt)
    markInstRegs(*PreIt);

  bool ClosedInBlock = false;
  bool SeenControlExit = false;
  for (auto It = std::next(MIIt), End = SuccBB.end(); It != End; ++It) {
    MachineInstr &J = *It;
    if (J.isDebugInstr()) {
      for (unsigned I = 0, E = J.getNumOperands(); I < E; ++I) {
        const MachineOperand &MO = J.getOperand(I);
        if (MO.isReg() && MO.isUse() && MO.getReg() == Register(DefReg))
          DebugOps.push_back({&J, I});
      }
      continue;
    }
    if (J.isKill() || J.isCFIInstruction() || J.isEHLabel() || J.isPosition() ||
        J.isTransient())
      continue;
    if (J.isImplicitDef()) {
      if (!SeenControlExit && J.definesRegister(DefReg, &TRI)) {
        ClosedInBlock = true;
        break;
      }
      continue;
    }
    if (J.isMetaInstruction())
      continue;

    if (J.isBundle() || J.isInlineAsm() ||
        (J.isPseudo() && !isChkSPseudoOpc(J.getOpcode())) ||
        J.getFlag(MachineInstr::FrameSetup) ||
        J.getFlag(MachineInstr::FrameDestroy) ||
        IA64::isModSchedBranch(J.getDesc().TSFlags))
      return MCRegister();
    // Stacked GRs are call-preserved while replacement volatile scratch GRs
    // are call-clobbered; never extend a stacked-to-scratch rename across call.
    if (OrigIsStacked && J.isCall())
      return MCRegister();

    const bool IsControlExit = J.isTerminator() || J.isBranch() || J.isReturn();
    if (IsControlExit)
      SeenControlExit = true;
    bool KillsDefReg = false;
    const uint64_t JTS = J.getDesc().TSFlags;
    const bool JIsPred = isPredicatedNonUncond(J) ||
                         IA64::getCheckKind(JTS) != IA64::Check_None;
    bool TouchesDefRegUse = false;
    for (unsigned I = 0, E = J.getNumOperands(); I < E; ++I) {
      const MachineOperand &MO = J.getOperand(I);
      if (MO.isReg() && MO.getReg().isPhysical() &&
          MO.getReg() == Register(DefReg)) {
        if (MO.isUse()) {
          if (MO.isImplicit() || MO.isTied())
            return MCRegister(); // Never rewrite ABI implicit or chk.s tied use
          const TargetRegisterClass *RC = TII.getRegClass(J.getDesc(), I);
          if (!RC)
            return MCRegister();
          ReqRCs.push_back(RC);
          UseOps.push_back({&J, I});
          TouchesDefRegUse = true;
        } else if (MO.isDef()) {
          if (SeenControlExit || MO.isTied() || JIsPred)
            return MCRegister();
          KillsDefReg = true;
        }
      } else if (MO.isRegMask()) {
        if (MO.clobbersPhysReg(DefReg)) {
          if (SeenControlExit)
            return MCRegister();
          if (!JIsPred)
            KillsDefReg = true;
        }
      }
    }

    if (TouchesDefRegUse || !KillsDefReg)
      markInstRegs(J);

    if (KillsDefReg) {
      ClosedInBlock = true;
      break;
    }
  }

  if (UseOps.empty())
    return MCRegister();
  if (!ClosedInBlock && SuccLiveOut.contains(DefReg))
    return MCRegister();

  auto tryCandidate = [&](MCRegister Cand) -> bool {
    if (Cand == DefReg || MRI.isReserved(Cand) || ForbiddenDefs.contains(Cand))
      return false;
    if (OtherExitLive.contains(Cand) || SuccLiveIn.contains(Cand) ||
        !BlockedInSucc.available(Cand) || !PredTailDefs.available(Cand) ||
        !UsedInSpan.available(Cand))
      return false;
    for (const TargetRegisterClass *RC : ReqRCs) {
      if (!RC->contains(Cand))
        return false;
    }
    DefMI.getOperand(DefOpIdx).setReg(Cand);
    for (auto [UseMI, OpIdx] : UseOps)
      UseMI->getOperand(OpIdx).setReg(Cand);
    for (auto [DbgMI, OpIdx] : DebugOps)
      DbgMI->getOperand(OpIdx).setReg(Cand);
    return true;
  };

  if (IsGR) {
    static constexpr MCPhysReg GRCandidatePool[] = {
        IA64::R18, IA64::R19, IA64::R20, IA64::R21, IA64::R22, IA64::R23,
        IA64::R24, IA64::R25, IA64::R26, IA64::R27, IA64::R28, IA64::R29,
        IA64::R30, IA64::R31, IA64::R2,  IA64::R3,  IA64::R14, IA64::R15,
        IA64::R16, IA64::R17, IA64::R8,  IA64::R9,  IA64::R10, IA64::R11,
    };
    for (MCRegister Cand : GRCandidatePool) {
      if (tryCandidate(Cand))
        return Cand;
    }
  } else {
    static constexpr MCPhysReg LowFRPool[] = {
        IA64::F10, IA64::F11, IA64::F12, IA64::F13, IA64::F14, IA64::F15,
        IA64::F6,  IA64::F7,  IA64::F8,  IA64::F9,
    };
    for (MCRegister Cand : LowFRPool) {
      if (tryCandidate(Cand))
        return Cand;
    }
    if (AllowHighFRRename) {
      for (unsigned F = IA64::F32; F <= IA64::F127; ++F) {
        if (tryCandidate(F))
          return MCRegister(F);
      }
    }
  }

  return MCRegister();
}

/// On-demand volatile predicate register renamer for cross-branch hoisting:
/// when an unpredicated non-parallel compare/test (`cmp*.unc` / `tbit*.unc`) in
/// \p SuccBB defines one or two non-P0 predicate registers that conflict with
/// \p PredBB's branch predicate or skipped ops, rename each conflicting
/// block-local PR live range to a distinct free volatile PR (`p6..p15`), or
/// sink a dead PR def to `p0`. Commits atomically only if all defs succeed.
static bool tryRenameLocalScratchPRsForHoist(
    MachineBasicBlock &SuccBB, MachineBasicBlock::iterator MIIt,
    SmallVectorImpl<MCRegister> &AllDefRegs, const IA64InstrInfo &TII,
    const TargetRegisterInfo &TRI, const MachineRegisterInfo &MRI,
    const LivePhysRegs &OtherExitLive, const LivePhysRegs &SuccLiveIn,
    const LivePhysRegs &SuccLiveOut, const LiveRegUnits &BlockedInSucc,
    const LiveRegUnits &PredTailDefs, const LiveRegUnits &SkippedDefs,
    const SmallSet<MCRegister, 32> &ForbiddenDefs) {
  MachineInstr &DefMI = *MIIt;
  if (!EnableCrossBranchPRRename || AllDefRegs.empty() ||
      AllDefRegs.size() > 2 || extractInstQP(DefMI) != IA64::P0 ||
      IA64::getParallelCmpKind(DefMI.getDesc().TSFlags) != IA64::ParCmpNone)
    return false;

  for (MCRegister R : AllDefRegs) {
    if (!isRenamableLocalPR(R) || MRI.isReserved(R) ||
        ForbiddenDefs.contains(R) || !SkippedDefs.available(R))
      return false;
  }

  // Reject if SuccBB touches whole-PR state or opaque constructs anywhere.
  for (const MachineInstr &J : SuccBB) {
    if (J.isDebugInstr() || J.isKill())
      continue;
    unsigned Opc = J.getOpcode();
    if (Opc == IA64::MOV_FROM_PR || Opc == IA64::MOV_TO_PR ||
        Opc == IA64::MOV_TO_PR_ROT || Opc == IA64::CLRRRB ||
        Opc == IA64::CLRRRB_PR || J.isBundle() || J.isInlineAsm() ||
        J.getFlag(MachineInstr::FrameSetup) ||
        J.getFlag(MachineInstr::FrameDestroy))
      return false;
  }

  struct PRRenamePlan {
    unsigned DefOpIdx = 0;
    MCRegister OrigReg;
    MCRegister NewReg;
    bool IsDeadSink = false;
    SmallVector<std::pair<MachineInstr *, unsigned>, 8> UseOps;
    SmallVector<std::pair<MachineInstr *, unsigned>, 4> DebugOps;
  };
  SmallVector<PRRenamePlan, 2> Plans;
  SmallSet<MCRegister, 4> ChosenCands;

  for (unsigned OpIdx = 0, E = DefMI.getNumOperands(); OpIdx < E; ++OpIdx) {
    const MachineOperand &MO = DefMI.getOperand(OpIdx);
    if (!MO.isReg() || !MO.isDef() || !MO.getReg().isPhysical())
      continue;
    MCRegister DefReg = MO.getReg().asMCReg();
    if (isConstantHardwiredReg(DefReg))
      continue;
    if (MO.isImplicit() || MO.isTied() || !isRenamableLocalPR(DefReg))
      return false;
    const TargetRegisterClass *DefRC = TII.getRegClass(DefMI.getDesc(), OpIdx);
    if (!DefRC)
      return false;

    PRRenamePlan Plan;
    Plan.DefOpIdx = OpIdx;
    Plan.OrigReg = DefReg;

    if (MO.isDead()) {
      if (!DefRC->contains(IA64::P0))
        return false;
      Plan.NewReg = IA64::P0;
      Plan.IsDeadSink = true;
      Plans.push_back(std::move(Plan));
      continue;
    }

    const bool OrigIsCalleeSaved = (DefReg >= IA64::P1 && DefReg <= IA64::P5);
    SmallVector<const TargetRegisterClass *, 4> ReqRCs;
    ReqRCs.push_back(DefRC);
    LiveRegUnits UsedInSpan(TRI);
    auto markPRs = [&](const MachineInstr &J) {
      if (J.isDebugInstr() || J.isKill())
        return;
      for (const MachineOperand &JMO : J.operands()) {
        if (JMO.isReg() && JMO.getReg().isPhysical()) {
          MCRegister R = JMO.getReg().asMCReg();
          if (IA64::PRRegClass.contains(R))
            UsedInSpan.addReg(R);
        } else if (JMO.isRegMask()) {
          for (unsigned P = IA64::P6; P <= IA64::P15; ++P)
            if (JMO.clobbersPhysReg(P))
              UsedInSpan.addReg(P);
        }
      }
    };
    for (auto PreIt = SuccBB.begin(); PreIt != std::next(MIIt); ++PreIt)
      markPRs(*PreIt);

    bool ClosedInBlock = false;
    bool SeenControlExit = false;
    for (auto It = std::next(MIIt), End = SuccBB.end(); It != End; ++It) {
      MachineInstr &J = *It;
      if (J.isDebugInstr()) {
        for (unsigned I = 0, JE = J.getNumOperands(); I < JE; ++I) {
          const MachineOperand &JMO = J.getOperand(I);
          if (JMO.isReg() && JMO.isUse() && JMO.getReg() == Register(DefReg))
            Plan.DebugOps.push_back({&J, I});
        }
        continue;
      }
      if (J.isKill() || J.isCFIInstruction() || J.isEHLabel() ||
          J.isPosition() || J.isTransient())
        continue;
      if (J.isImplicitDef()) {
        if (!SeenControlExit && J.definesRegister(DefReg, &TRI)) {
          ClosedInBlock = true;
          break;
        }
        continue;
      }
      if (J.isMetaInstruction())
        continue;
      if ((J.isPseudo() && !isChkSPseudoOpc(J.getOpcode())) ||
          IA64::isModSchedBranch(J.getDesc().TSFlags))
        return false;
      if (OrigIsCalleeSaved && J.isCall())
        return false;

      const bool IsControlExit =
          J.isTerminator() || J.isBranch() || J.isReturn();
      if (IsControlExit)
        SeenControlExit = true;
      const uint64_t JTS = J.getDesc().TSFlags;
      const bool JIsPred =
          isPredicatedNonUncond(J) ||
          IA64::getCheckKind(JTS) != IA64::Check_None ||
          IA64::getParallelCmpKind(JTS) != IA64::ParCmpNone;
      bool KillsDefReg = false;
      bool TouchesDefUse = false;
      for (unsigned I = 0, JE = J.getNumOperands(); I < JE; ++I) {
        const MachineOperand &JMO = J.getOperand(I);
        if (JMO.isReg() && JMO.getReg().isPhysical() &&
            JMO.getReg() == Register(DefReg)) {
          if (JMO.isUse()) {
            if (JMO.isImplicit() || JMO.isTied())
              return false;
            const TargetRegisterClass *RC = TII.getRegClass(J.getDesc(), I);
            if (!RC)
              return false;
            ReqRCs.push_back(RC);
            Plan.UseOps.push_back({&J, I});
            TouchesDefUse = true;
          } else if (JMO.isDef()) {
            if (SeenControlExit || JMO.isTied() || JIsPred)
              return false;
            KillsDefReg = true;
          }
        } else if (JMO.isRegMask()) {
          if (JMO.clobbersPhysReg(DefReg)) {
            if (SeenControlExit)
              return false;
            if (!JIsPred)
              KillsDefReg = true;
          }
        }
      }
      if (TouchesDefUse || !KillsDefReg)
        markPRs(J);
      if (KillsDefReg) {
        ClosedInBlock = true;
        break;
      }
    }

    if (Plan.UseOps.empty())
      return false;
    if (!ClosedInBlock && SuccLiveOut.contains(DefReg))
      return false;

    static constexpr MCPhysReg PRCandidatePool[] = {
        IA64::P7,  IA64::P8,  IA64::P9,  IA64::P10, IA64::P11,
        IA64::P12, IA64::P13, IA64::P14, IA64::P15, IA64::P6,
    };
    MCRegister Chosen;
    for (MCRegister Cand : PRCandidatePool) {
      if (Cand == DefReg || ChosenCands.contains(Cand) ||
          MRI.isReserved(Cand) || ForbiddenDefs.contains(Cand))
        continue;
      if (OtherExitLive.contains(Cand) || SuccLiveIn.contains(Cand) ||
          !BlockedInSucc.available(Cand) || !PredTailDefs.available(Cand) ||
          !UsedInSpan.available(Cand))
        continue;
      bool FitsAll = true;
      for (const TargetRegisterClass *RC : ReqRCs) {
        if (!RC->contains(Cand)) {
          FitsAll = false;
          break;
        }
      }
      if (FitsAll) {
        Chosen = Cand;
        break;
      }
    }
    if (!Chosen.isValid())
      return false;
    Plan.NewReg = Chosen;
    ChosenCands.insert(Chosen);
    Plans.push_back(std::move(Plan));
  }

  if (Plans.empty())
    return false;

  // Commit all PR rewrites atomically and refresh AllDefRegs.
  AllDefRegs.clear();
  for (const PRRenamePlan &Plan : Plans) {
    MachineOperand &DefMO = DefMI.getOperand(Plan.DefOpIdx);
    DefMO.setReg(Plan.NewReg);
    if (Plan.IsDeadSink) {
      DefMO.setIsRenamable(false);
      DefMO.setIsDead(true);
    } else {
      for (auto [UseMI, OpIdx] : Plan.UseOps)
        UseMI->getOperand(OpIdx).setReg(Plan.NewReg);
      for (auto [DbgMI, OpIdx] : Plan.DebugOps)
        DbgMI->getOperand(OpIdx).setReg(Plan.NewReg);
      AllDefRegs.push_back(Plan.NewReg);
    }
  }
  return true;
}

/// Compute a deterministic post-order traversal of all MBBs in \p MF so
/// cross-branch hoisting visits successors before predecessors (enabling
/// natural multi-hop hoisting in a single bottom-up sweep).
static SmallVector<MachineBasicBlock *, 32>
computePostOrderMBBs(MachineFunction &MF) {
  SmallVector<MachineBasicBlock *, 32> Order;
  Order.reserve(MF.size());
  SmallPtrSet<MachineBasicBlock *, 32> Visited;
  if (!MF.empty()) {
    for (MachineBasicBlock *MBB : post_order(&MF.front())) {
      Order.push_back(MBB);
      Visited.insert(MBB);
    }
  }
  for (MachineBasicBlock &MBB : MF) {
    if (!Visited.contains(&MBB))
      Order.push_back(&MBB);
  }
  return Order;
}

/// Predecessor tail-region analysis summary shared by single-predecessor
/// cross-branch hoisting and multi-predecessor join-block compensation hoisting.
struct PredTailSummary {
  MachineBasicBlock *BB = nullptr;
  SmallVector<MachineInstr *, 4> Terms;
  MachineBasicBlock::iterator InsertBefore;
  bool HasUncondBr = false;
  bool HasReturn = false;
  SmallVector<MachineInstr *, 32> TailInsts;
  bool TailHasFrameSetup = false;
  bool TailHasFrameSetupCall = false;
  bool TailHasFrameDestroy = false;
  bool TailModifiesR12 = false;
  bool TailHasOrderedMem = false;
  SmallVector<const MachineInstr *, 8> TailStores;

  DenseMap<MCRegUnit, unsigned> RegAvailCycle;
  DenseMap<MCRegUnit, unsigned> RegLastDefCycle;
  LiveRegUnits PredTailDefs;
  unsigned PredCritCycle = 0;
  unsigned PredSlotCost = 0;
  unsigned UsedI0Only = 0;
  unsigned PredCycles = 1;
  unsigned EffectiveCritCycle = 0;
  unsigned OpenSlots = 0;
  SmallVector<unsigned, 8> SlotsInCycle;

  bool hasSuffixSlotRoom(unsigned StartCyc, unsigned SlotCost) const {
    if (!EnableHoistSuffixSlotCheck)
      return true;
    if (StartCyc > EffectiveCritCycle)
      return false;
    unsigned SuffixSlots = SlotCost;
    for (unsigned C = StartCyc; C <= EffectiveCritCycle; ++C) {
      if (C < SlotsInCycle.size())
        SuffixSlots += SlotsInCycle[C];
    }
    unsigned SuffixBudget = MaxCycleOps * (EffectiveCritCycle - StartCyc + 1U);
    return SuffixSlots <= SuffixBudget;
  }

  SmallSet<MCRegister, 16> ProvenNonNaTGRs;
  SmallSet<MCRegister, 16> ProvenConstGPBase;
  SmallSet<MCRegister, 16> ProvenConstStackBase;
  SmallSet<MCRegister, 32> ForbiddenDefs;
  LivePhysRegs OtherExitLive;

  PredTailSummary(const TargetRegisterInfo &TRI)
      : PredTailDefs(TRI), OtherExitLive(TRI) {}
};

static unsigned getPostRAHoistSlotCost(const MachineInstr &MI) {
  return (MI.getOpcode() == IA64::MOVL) ? 2U : 1U;
}

static unsigned estimatePostRAHoistLatency(const MachineInstr &MI,
                                           const TargetSchedModel &SchedModel) {
  if (MI.isCompare() || MI.isBranch() || MI.isCall() || MI.isReturn())
    return 1U;
  unsigned Lat = SchedModel.computeInstrLatency(&MI);
  return std::clamp(Lat, 1U, 6U);
}

static void recordPredTailOpTiming(PredTailSummary &S, const MachineInstr &MI,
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

static void updatePredProvenBaseRegs(PredTailSummary &S,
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

static bool analyzePredTailSummary(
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

static void populateOtherExitLive(const MachineBasicBlock &PredBB,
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

static SmallSet<MCRegister, 32>
collectCSRSet(const MachineFunction &MF, const TargetRegisterInfo &TRI) {
  SmallSet<MCRegister, 32> CSRSet;
  if (const MCPhysReg *CSRs = TRI.getCalleeSavedRegs(&MF)) {
    for (const MCPhysReg *R = CSRs; *R; ++R)
      CSRSet.insert(*R);
  }
  return CSRSet;
}

static bool isPackableDirectUnitBBranch(const MachineInstr &MI) {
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

static bool isPackableCountedLoopBranch(const MachineInstr &MI) {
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

static void replaceFallthroughSuccessor(MachineBasicBlock &PredBB,
                                        MachineBasicBlock &FallBB) {
  const bool HasProbs = PredBB.hasSuccessorProbabilities();
  BranchProbability FallProb = BranchProbability::getZero();
  if (HasProbs) {
    auto FIt = llvm::find(PredBB.successors(), &FallBB);
    if (FIt != PredBB.succ_end())
      FallProb = PredBB.getSuccProbability(FIt);
  }
  SmallVector<std::pair<MachineBasicBlock *, BranchProbability>, 4> FallSuccs;
  const bool FallHasProbs = FallBB.hasSuccessorProbabilities();
  for (auto SI = FallBB.succ_begin(), SE = FallBB.succ_end(); SI != SE; ++SI) {
    BranchProbability SP =
        FallHasProbs
            ? FallBB.getSuccProbability(SI)
            : BranchProbability(1, std::max<unsigned>(1, FallBB.succ_size()));
    FallSuccs.push_back({*SI, SP});
  }
  PredBB.removeSuccessor(&FallBB);
  for (auto [Succ, SP] : FallSuccs) {
    BranchProbability Scaled = FallProb * SP;
    auto Existing = llvm::find(PredBB.successors(), Succ);
    if (Existing != PredBB.succ_end()) {
      if (HasProbs) {
        uint64_t SumN =
            static_cast<uint64_t>(
                PredBB.getSuccProbability(Existing).getNumerator()) +
            static_cast<uint64_t>(Scaled.getNumerator());
        uint32_t Clamped = static_cast<uint32_t>(
            std::min<uint64_t>(SumN, BranchProbability::getDenominator()));
        PredBB.setSuccProbability(Existing,
                                  BranchProbability::getRaw(Clamped));
      }
    } else if (HasProbs) {
      PredBB.addSuccessor(Succ, Scaled);
    } else {
      PredBB.addSuccessorWithoutProb(Succ);
    }
  }
  if (HasProbs && !PredBB.succ_empty())
    PredBB.normalizeSuccProbs();
}

static void eraseFoldedTrampolineBlock(MachineBasicBlock &DeadBB,
                                       MachineLoopInfo *MLI,
                                       IA64MachineFunctionInfo *IA64MFI) {
  while (!DeadBB.succ_empty())
    DeadBB.removeSuccessor(DeadBB.succ_begin());
  if (MLI && MLI->getLoopFor(&DeadBB))
    MLI->removeBlock(&DeadBB);
  if (IA64MFI)
    IA64MFI->eraseBlockFromScopeMap(&DeadBB);
  DeadBB.eraseFromParent();
}

static bool verifyBranchOnlyBlockSuccessors(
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

bool IA64VLIWBundlerScheduler::foldEmptyBranchTrampolines() {
  if (OptNone || !EnableFoldEmptyTrampolines || !MRI.tracksLiveness() ||
      MF.size() < 2)
    return false;

  IA64MachineFunctionInfo *IA64MFI = MF.getInfo<IA64MachineFunctionInfo>();
  auto sameWinEHScope = [&](const MachineBasicBlock &A,
                            const MachineBasicBlock &B) -> bool {
    return !IA64MFI ||
           IA64MFI->getScopeEntryForMBB(A) == IA64MFI->getScopeEntryForMBB(B);
  };

  bool Changed = false;
  for (auto It = MF.begin(), End = MF.end(); It != End;) {
    MachineBasicBlock &PredBB = *It++;
    while (It != End) {
      MachineBasicBlock &FallBB = *It;
      if (PredBB.empty() || PredBB.hasEHPadSuccessor() ||
          !PredBB.isSuccessor(&FallBB) || FallBB.isEHPad() ||
          FallBB.isEHFuncletEntry() || FallBB.isEHScopeEntry() ||
          FallBB.isBeginSection() || FallBB.hasEHPadSuccessor() ||
          FallBB.getSectionID() != PredBB.getSectionID() ||
          !sameWinEHScope(PredBB, FallBB) ||
          FallBB.getAlignment() > Align(16) ||
          (MLI && MLI->isLoopHeader(&FallBB)))
        break;

      SmallVector<MachineInstr *, 4> Terms;
      MachineBasicBlock::iterator InsertBefore;
      bool HasUncondBr = false;
      bool HasReturn = false;
      if (!collectTrailingTerminators(PredBB, Terms, InsertBefore, HasUncondBr,
                                      HasReturn))
        break;
      if (Terms.empty() || HasUncondBr || Terms.size() >= Limits.MaxB)
        break;

      // Ensure none of PredBB's conditional branches target FallBB directly.
      bool TargetsFall = false;
      for (const MachineInstr *TMI : Terms) {
        if (TMI->isBranch() && TMI->getNumOperands() >= 1 &&
            TMI->getOperand(0).isMBB() &&
            TMI->getOperand(0).getMBB() == &FallBB) {
          TargetsFall = true;
          break;
        }
      }
      if (TargetsFall)
        break;

      // Collect all real instructions in FallBB: require strictly 1..2 direct
      // UnitB branches (no non-branch ops, no barriers/meta/FrameSetup/Destroy).
      SmallVector<MachineInstr *, 3> FallBrs;
      bool FallHasUncondBr = false;
      bool FallValid = true;
      for (MachineInstr &MI : FallBB) {
        if (MI.isDebugInstr() || MI.isKill())
          continue;
        if (MI.isMetaInstruction() || MI.isCFIInstruction() ||
            MI.isPosition() || MI.isEHLabel() || isHardRegionBarrier(MI) ||
            MI.getOpcode() == IA64::STOP ||
            MI.getOpcode() == IA64::STOP_TERM || FallHasUncondBr) {
          FallValid = false;
          break;
        }
        if (isPackableDirectUnitBBranch(MI) &&
            FallBrs.size() < Limits.MaxB) {
          if (extractInstQP(MI) == IA64::P0)
            FallHasUncondBr = true;
          FallBrs.push_back(&MI);
        } else {
          FallValid = false;
          break;
        }
      }
      if (!FallValid || FallBrs.empty() ||
          Terms.size() + FallBrs.size() > Limits.MaxB ||
          !verifyBranchOnlyBlockSuccessors(FallBB, FallBrs, FallHasUncondBr, MF))
        break;

      const bool SinglePredErasable =
          (FallBB.pred_size() == 1 && !FallBB.hasAddressTaken() &&
           !FallBB.isInlineAsmBrIndirectTarget());

      if (SinglePredErasable) {
        // Case 1: Single-predecessor fallthrough 1..2-branch block (uncond or
        // cond): splice directly into PredBB so all branches pack into one
        // .mbb/.bbb cycle and delete FallBB cleanly.
        MachineBasicBlock::iterator InsertPos =
            std::next(Terms.back()->getIterator());
        for (MachineInstr *BrMI : FallBrs) {
          for (MachineOperand &MO : BrMI->operands()) {
            if (MO.isReg() && MO.isUse())
              MO.setIsKill(false);
          }
          PredBB.splice(InsertPos, &FallBB, BrMI->getIterator());
        }
        replaceFallthroughSuccessor(PredBB, FallBB);
        ++It; // Advance past FallBB before erasing it.
        eraseFoldedTrampolineBlock(FallBB, MLI, IA64MFI);
        fixupKillsPredicatedSafe(PredBB, MRI, TRI);
        ++NumEmptyTrampolinesFolded;
        CFGChanged = true;
        Changed = true;
        // Loop to inspect the new layout successor of PredBB for 3-way cascades.
        continue;
      }

      // Case 2: Shared (pred_size >= 2) 1-op unconditional trampoline: clone
      // `br.cond TargetBB` directly into PredBB's trailing branch slot so
      // fallthrough execution packs into .mbb/.bbb (0 extra SGs).
      if (FallBrs.size() == 1 && FallHasUncondBr && FallBB.succ_size() == 1) {
        MachineInstr *SoleBr = FallBrs[0];
        MachineInstr *CloneBr = MF.CloneMachineInstr(SoleBr);
        for (MachineOperand &MO : CloneBr->operands()) {
          if (MO.isReg() && MO.isUse())
            MO.setIsKill(false);
        }
        PredBB.insert(std::next(Terms.back()->getIterator()), CloneBr);
        replaceFallthroughSuccessor(PredBB, FallBB);
        fixupKillsPredicatedSafe(PredBB, MRI, TRI);
        ++NumEmptyTrampolinesFolded;
        CFGChanged = true;
        Changed = true;
      }
      break;
    }
  }
  return Changed;
}

bool IA64VLIWBundlerScheduler::foldEarlyExitBranchAndCountedLoops(
    const DenseMap<MachineBasicBlock *, CoIssuedCallRecord> &CoIssuedCalls,
    const DenseMap<const MachineBasicBlock *, GRNaTMask> *EntryGRNaT,
    bool HasAnyControlSpecGR, bool HasAnyControlSpecFP) {
  if (OptNone || !EnableFoldEmptyTrampolines || !MRI.tracksLiveness() ||
      MF.size() < 2)
    return false;

  IA64MachineFunctionInfo *IA64MFI = MF.getInfo<IA64MachineFunctionInfo>();
  auto sameWinEHScope = [&](const MachineBasicBlock &A,
                            const MachineBasicBlock &B) -> bool {
    return !IA64MFI ||
           IA64MFI->getScopeEntryForMBB(A) == IA64MFI->getScopeEntryForMBB(B);
  };

  SmallPtrSet<const MachineBasicBlock *, 16> BlockedBBs;
  for (const auto &[Pred, Rec] : CoIssuedCalls) {
    BlockedBBs.insert(Pred);
    if (Rec.FallBB)
      BlockedBBs.insert(Rec.FallBB);
  }

  auto isRegLiveInMBB = [&](const MachineBasicBlock &B, MCRegister Reg) -> bool {
    for (const auto &LI : B.liveins()) {
      if (TRI.regsOverlap(LI.PhysReg, Reg))
        return true;
    }
    return false;
  };

  // Inspect a single-predecessor branch/br.cloop-only successor block.
  struct BranchOnlyInfo {
    bool Valid = false;
    bool IsCloop = false;
    bool EndsWithUncondBr = false;
    SmallVector<MachineInstr *, 2> Branches;
  };
  auto classifyBranchOrCloopOnlyBB =
      [&](MachineBasicBlock &BB, bool AllowRegularBranches) -> BranchOnlyInfo {
    BranchOnlyInfo Info;
    for (MachineInstr &MI : BB) {
      if (MI.isDebugInstr() || MI.isKill())
        continue;
      if (MI.isMetaInstruction() || MI.isCFIInstruction() || MI.isPosition() ||
          MI.isEHLabel() || isHardRegionBarrier(MI) ||
          MI.getOpcode() == IA64::STOP || MI.getOpcode() == IA64::STOP_TERM ||
          Info.EndsWithUncondBr)
        return {};
      if (isPackableCountedLoopBranch(MI)) {
        if (!Info.Branches.empty())
          return {};
        Info.IsCloop = true;
        Info.Branches.push_back(&MI);
      } else if (isPackableDirectUnitBBranch(MI)) {
        const bool IsUncond = (extractInstQP(MI) == IA64::P0);
        if (Info.IsCloop) {
          // Only allow a single trailing unpredicated exit branch after br.cloop.
          if (!IsUncond || Info.Branches.size() != 1)
            return {};
          Info.EndsWithUncondBr = true;
          Info.Branches.push_back(&MI);
        } else {
          if (!AllowRegularBranches || Info.Branches.size() >= Limits.MaxB)
            return {};
          if (IsUncond)
            Info.EndsWithUncondBr = true;
          Info.Branches.push_back(&MI);
        }
      } else {
        return {};
      }
    }
    if (Info.Branches.empty())
      return {};
    if (!verifyBranchOnlyBlockSuccessors(BB, Info.Branches,
                                         Info.EndsWithUncondBr, MF))
      return {};
    Info.Valid = true;
    return Info;
  };

  auto isCandidateTargetBB = [&](const MachineBasicBlock &PredBB,
                                 const MachineBasicBlock &TgtBB) -> bool {
    return &TgtBB != &PredBB && &TgtBB != &MF.front() &&
           TgtBB.pred_size() == 1 && !BlockedBBs.contains(&TgtBB) &&
           !TgtBB.hasAddressTaken() && !TgtBB.isInlineAsmBrIndirectTarget() &&
           !TgtBB.isEHPad() && !TgtBB.isEHFuncletEntry() &&
           !TgtBB.isEHScopeEntry() && !TgtBB.isBeginSection() &&
           !TgtBB.hasEHPadSuccessor() &&
           TgtBB.getSectionID() == PredBB.getSectionID() &&
           sameWinEHScope(PredBB, TgtBB) &&
           TgtBB.getAlignment() <= Align(16) &&
           !(MLI && MLI->isLoopHeader(&TgtBB));
  };

  // Obtain an exact complement predicate for P (either an already-live
  // complement predicate CompP from the defining dual-complement compare, or
  // by swapping Op0 <-> Op1 of a single-use dead-complement compare).
  auto findOrInvertPredForBranch =
      [&](MachineBasicBlock &PredBB, MachineInstr &CondBr, MCRegister P,
          const MachineBasicBlock &NextBB, const MachineBasicBlock &ExitBB,
          MachineInstr *&OutSwapCmp, MachineInstr *&OutClearDeadCmp,
          MCRegister &OutInvP) -> bool {
    OutSwapCmp = nullptr;
    OutClearDeadCmp = nullptr;
    OutInvP = MCRegister();

    bool SawEarlierReadOfP = false;
    MachineBasicBlock::iterator DefIt(CondBr);
    while (DefIt != PredBB.begin()) {
      --DefIt;
      if (isTransparentMeta(*DefIt))
        continue;
      if (DefIt->isCall() || DefIt->isInlineAsm() || DefIt->isBundle() ||
          TII.isPredicateBarrier(*DefIt))
        return false;
      if (!DefIt->modifiesRegister(P, &TRI)) {
        if (DefIt->readsRegister(P, &TRI))
          SawEarlierReadOfP = true;
        continue;
      }

      if (!IA64InstrInfo::isDualComplementCompare(*DefIt) ||
          extractInstQP(*DefIt) != IA64::P0 || DefIt->getNumOperands() < 2 ||
          !DefIt->getOperand(0).isReg() || !DefIt->getOperand(1).isReg() ||
          !DefIt->getOperand(0).getReg().isPhysical() ||
          !DefIt->getOperand(1).getReg().isPhysical())
        return false;

      // Guard against NaT / NaTVal inputs where both predicates clear to 0.
      // Because `setf.*` converts a NaT GR into a NaTVal FR, reject FP
      // compares whenever either FP or GR control speculation exists in MF.
      if (IA64::isFP(DefIt->getDesc().TSFlags)) {
        if (HasAnyControlSpecFP || HasAnyControlSpecGR)
          return false;
      } else if (HasAnyControlSpecGR) {
        for (unsigned I = 2, E = DefIt->getNumOperands(); I < E; ++I) {
          const MachineOperand &MO = DefIt->getOperand(I);
          if (!MO.isReg() || MO.isDef() || MO.isImplicit() ||
              !MO.getReg().isPhysical() ||
              !IA64::GRRegClass.contains(MO.getReg()) ||
              MO.getReg() == IA64::R0)
            continue;
          if (!isGRProvenNonNaTAt(PredBB, DefIt, MO.getReg().asMCReg(), TRI,
                                  EntryGRNaT))
            return false;
        }
      }

      MCRegister Op0 = DefIt->getOperand(0).getReg().asMCReg();
      MCRegister Op1 = DefIt->getOperand(1).getReg().asMCReg();
      if (Op0 != P && Op1 != P)
        return false;
      MCRegister Other = (Op0 == P) ? Op1 : Op0;

      // Option 1: Reuse existing live complement predicate CompP unmodified.
      if (Other >= IA64::P1 && Other <= IA64::P63 && Other != P) {
        bool CompClobbered = false;
        for (auto Fwd = std::next(DefIt);
             Fwd != MachineBasicBlock::iterator(CondBr); ++Fwd) {
          if (isTransparentMeta(*Fwd))
            continue;
          if (Fwd->isCall() || Fwd->isInlineAsm() || Fwd->isBundle() ||
              TII.isPredicateBarrier(*Fwd) ||
              Fwd->modifiesRegister(Other, &TRI)) {
            CompClobbered = true;
            break;
          }
        }
        if (!CompClobbered) {
          OutClearDeadCmp = &*DefIt;
          OutInvP = Other;
          return true;
        }
        return false;
      }

      // Option 2: Swap (P, P0) <-> (P0, P) when P is strictly single-use dead.
      if (Other == IA64::P0 && !SawEarlierReadOfP &&
          !isRegLiveInMBB(ExitBB, P)) {
        for (const MachineInstr &NMI : NextBB) {
          if (!isTransparentMeta(NMI) && NMI.readsRegister(P, &TRI))
            return false;
        }
        for (const MachineBasicBlock *Succ : NextBB.successors()) {
          if (isRegLiveInMBB(*Succ, P))
            return false;
        }
        OutSwapCmp = &*DefIt;
        OutInvP = P;
        return true;
      }
      return false;
    }
    return false;
  };

  bool Changed = false;
  for (auto It = MF.begin(), End = MF.end(); It != End;) {
    MachineBasicBlock &PredBB = *It++;
    if (PredBB.empty() || PredBB.hasEHPadSuccessor() ||
        BlockedBBs.contains(&PredBB))
      continue;

    SmallVector<MachineInstr *, 4> Terms;
    MachineBasicBlock::iterator InsertBefore;
    bool HasUncondBr = false;
    bool HasReturn = false;
    if (!collectTrailingTerminators(PredBB, Terms, InsertBefore, HasUncondBr,
                                    HasReturn))
      continue;
    if (Terms.empty() || HasReturn)
      continue;

    // Pattern A: Fallthrough `br.cloop` co-issue.
    //   `PredBB: ...; (p) br.cond ExitBB` falling through to single-pred
    //   `FallBB: br.cloop Header [; br.cond LoopExitBB]`
    // Packs `(p) br.cond ExitBB` (Slot 1) + `br.cloop Header` (Slot 2) into one
    // `.mbb` bundle inside the hot loop (zero duplication of `br.cloop`).
    if (!HasUncondBr && Terms.size() < Limits.MaxB && It != End) {
      MachineBasicBlock &FallBB = *It;
      if (PredBB.isSuccessor(&FallBB) && isCandidateTargetBB(PredBB, FallBB)) {
        bool TargetsFall = false;
        for (const MachineInstr *TMI : Terms) {
          if (TMI->isBranch() && TMI->getNumOperands() >= 1 &&
              TMI->getOperand(0).isMBB() &&
              TMI->getOperand(0).getMBB() == &FallBB) {
            TargetsFall = true;
            break;
          }
        }
        if (!TargetsFall) {
          BranchOnlyInfo Info =
              classifyBranchOrCloopOnlyBB(FallBB, /*AllowRegularBranches=*/false);
          if (Info.Valid && Info.IsCloop &&
              (!MLI || MLI->getLoopFor(&PredBB) == MLI->getLoopFor(&FallBB))) {
            MachineBasicBlock::iterator InsertPos =
                std::next(Terms.back()->getIterator());
            for (MachineInstr *BrMI : Info.Branches) {
              for (MachineOperand &MO : BrMI->operands()) {
                if (MO.isReg() && MO.isUse())
                  MO.setIsKill(false);
              }
              PredBB.splice(InsertPos, &FallBB, BrMI->getIterator());
            }
            replaceFallthroughSuccessor(PredBB, FallBB);
            ++It; // Advance past FallBB before erasing it.
            eraseFoldedTrampolineBlock(FallBB, MLI, IA64MFI);
            fixupKillsPredicatedSafe(PredBB, MRI, TRI);
            ++NumEarlyExitCountedLoopsFolded;
            CFGChanged = true;
            Changed = true;
            continue;
          }
        }
      }
    }

    // Pattern B: Jump-over-exit branch inversion.
    //   `PredBB: ...; (p) br.cond NextBB; br.cond ExitBB`
    //   `NextBB: br.cloop Header [; br.cond LoopExitBB]`
    //     OR `NextBB: (p2) br.cond T2 [; br.cond T3]`
    // Inverted to:
    //   `PredBB: ...; (~p) br.cond ExitBB; <NextBB branches>`
    // Eliminates both the unconditional `br.cond ExitBB` and the standalone
    // 1-op `br.cloop` / `(p2) br.cond` block so both co-issue in `.mbb`/`.bbb`!
    if (HasUncondBr && Terms.size() == 2 &&
        isPackableDirectUnitBBranch(*Terms[0]) &&
        isPackableDirectUnitBBranch(*Terms[1]) &&
        Terms[0]->findFirstPredOperandIdx() >= 0 &&
        extractInstQP(*Terms[1]) == IA64::P0) {
      MCRegister P = extractInstQP(*Terms[0]);
      if (P < IA64::P1 || P > IA64::P63)
        continue;
      MachineBasicBlock *NextBB = Terms[0]->getOperand(0).getMBB();
      MachineBasicBlock *ExitBB = Terms[1]->getOperand(0).getMBB();
      if (!NextBB || !ExitBB || NextBB == ExitBB ||
          !PredBB.isSuccessor(NextBB) || !isCandidateTargetBB(PredBB, *NextBB))
        continue;

      // Ensure no other instruction in PredBB references NextBB.
      bool HasOtherRef = false;
      for (const MachineInstr &PMI : PredBB) {
        if (&PMI == Terms[0])
          continue;
        for (const MachineOperand &MO : PMI.operands()) {
          if (MO.isMBB() && MO.getMBB() == NextBB) {
            HasOtherRef = true;
            break;
          }
        }
        if (HasOtherRef)
          break;
      }
      if (HasOtherRef)
        continue;

      BranchOnlyInfo Info =
          classifyBranchOrCloopOnlyBB(*NextBB, /*AllowRegularBranches=*/true);
      if (!Info.Valid)
        continue;
      if (Info.IsCloop && MLI &&
          MLI->getLoopFor(&PredBB) != MLI->getLoopFor(NextBB))
        continue;
      if (!Info.IsCloop && 1U + Info.Branches.size() > Limits.MaxB)
        continue;
      if (!Info.EndsWithUncondBr && !PredBB.isLayoutSuccessor(NextBB))
        continue;

      MachineInstr *SwapCmp = nullptr;
      MachineInstr *ClearDeadCmp = nullptr;
      MCRegister InvP;
      if (!findOrInvertPredForBranch(PredBB, *Terms[0], P, *NextBB, *ExitBB,
                                     SwapCmp, ClearDeadCmp, InvP))
        continue;

      if (SwapCmp) {
        MachineOperand &MO0 = SwapCmp->getOperand(0);
        MachineOperand &MO1 = SwapCmp->getOperand(1);
        MCRegister R0 = MO0.getReg().asMCReg();
        MCRegister R1 = MO1.getReg().asMCReg();
        MO0.setReg(R1);
        MO1.setReg(R0);
        MO0.setIsDead(R1 == IA64::P0);
        MO1.setIsDead(R0 == IA64::P0);
      } else if (ClearDeadCmp) {
        for (unsigned OpIdx = 0; OpIdx < 2; ++OpIdx) {
          MachineOperand &MO = ClearDeadCmp->getOperand(OpIdx);
          if (MO.isReg() && MO.isDef() && MO.getReg() == InvP)
            MO.setIsDead(false);
        }
      }

      Terms[0]->getOperand(0).setMBB(ExitBB);
      int PIdx = Terms[0]->findFirstPredOperandIdx();
      Terms[0]->getOperand(PIdx).setReg(InvP);
      Terms[0]->getOperand(PIdx).setIsKill(false);
      Terms[0]->getOperand(PIdx).setIsUndef(false);
      Terms[1]->eraseFromParent();

      MachineBasicBlock::iterator InsertPos =
          std::next(Terms[0]->getIterator());
      for (MachineInstr *BrMI : Info.Branches) {
        for (MachineOperand &MO : BrMI->operands()) {
          if (MO.isReg() && MO.isUse())
            MO.setIsKill(false);
        }
        PredBB.splice(InsertPos, NextBB, BrMI->getIterator());
      }
      replaceFallthroughSuccessor(PredBB, *NextBB);
      if (It != End && &*It == NextBB)
        ++It;
      eraseFoldedTrampolineBlock(*NextBB, MLI, IA64MFI);
      fixupKillsPredicatedSafe(PredBB, MRI, TRI);
      ++NumEarlyExitCountedLoopsFolded;
      CFGChanged = true;
      Changed = true;
    }
  }

  return Changed;
}

bool IA64VLIWBundlerScheduler::foldLeafReturns() {
  if (OptNone || !EnableLeafReturnFold || !MRI.tracksLiveness() ||
      MF.size() < 2)
    return false;

  const MachineFrameInfo &MFI = MF.getFrameInfo();
  IA64MachineFunctionInfo *IA64MFI = MF.getInfo<IA64MachineFunctionInfo>();
  // Restrict strictly to zero-frame functions so SCRA unwind `.restore sp`
  // epilogue tracking is never perturbed.
  if (MFI.hasVarSizedObjects() || MFI.getStackSize() > 0 ||
      (IA64MFI && IA64MFI->getFixedFrameSize() > 0) ||
      MF.getSubtarget().getFrameLowering()->hasFP(MF))
    return false;

  auto sameWinEHScope = [&](const MachineBasicBlock &A,
                            const MachineBasicBlock &B) -> bool {
    if (!IA64MFI)
      return true;
    return IA64MFI->getScopeEntryForMBB(A) == IA64MFI->getScopeEntryForMBB(B);
  };

  auto isPredTailSafeForLeafRet =
      [&](const MachineBasicBlock &PredBB,
          MachineBasicBlock::iterator InsertBefore) -> bool {
    for (auto Back = InsertBefore; Back != PredBB.begin();) {
      --Back;
      const MachineInstr &MI = *Back;
      if (isTransparentMeta(MI))
        continue;
      if (MI.getFlag(MachineInstr::FrameSetup) && MI.isCall())
        return false;
      if (isHardRegionBarrier(MI) || MI.getOpcode() == IA64::STOP ||
          MI.getOpcode() == IA64::STOP_TERM ||
          (MI.isCall() && !MI.isTerminator()))
        break;
      if (MI.getFlag(MachineInstr::FrameDestroy))
        return false;
    }
    return true;
  };

  auto buildFoldedRet = [&](MachineBasicBlock &PredBB,
                            MachineBasicBlock::iterator InsertPos,
                            const DebugLoc &DL, MCRegister QP,
                            const MachineInstr &OrigRet,
                            bool PreferTakenHint) {
    unsigned RetOpc = IA64::BR_RET_SPTK_MANY;
    if (QP != IA64::P0)
      RetOpc = PreferTakenHint ? IA64::BR_RET_DPTK_MANY
                               : IA64::BR_RET_DPNT_MANY;
    const MCInstrDesc &NewDesc = TII.get(RetOpc);
    auto NewRet = BuildMI(PredBB, InsertPos, DL, NewDesc)
                      .addReg(IA64::B0)
                      .addReg(QP);
    // Copy extra implicit operands (e.g. return-value regs $r8/$f8) without
    // duplicating TableGen-implicit uses/defs already added by BuildMI (such
    // as $ar64).
    const unsigned ExtraStart =
        static_cast<unsigned>(OrigRet.getDesc().getNumOperands() +
                              OrigRet.getDesc().implicit_defs().size() +
                              OrigRet.getDesc().implicit_uses().size());
    for (unsigned OpI = ExtraStart, OpE = OrigRet.getNumOperands();
         OpI < OpE; ++OpI) {
      MachineOperand MO = OrigRet.getOperand(OpI);
      if (MO.isReg() && MO.isUse())
        MO.setIsKill(false);
      NewRet.add(MO);
    }
  };

  const SmallSet<MCRegister, 32> CSRSet = collectCSRSet(MF, TRI);
  const SmallSet<MCRegister, 32> GlobalSaveRegs =
      collectGlobalSaveRegs(IA64MFI);
  bool Changed = false;
  SmallVector<MachineBasicBlock *, 8> DeadRetBBs;

  for (MachineBasicBlock &LeafRetBB : MF) {
    if (&LeafRetBB == &MF.front() || LeafRetBB.empty() ||
        !LeafRetBB.succ_empty() || LeafRetBB.pred_empty() ||
        LeafRetBB.isEHPad() || LeafRetBB.isEHFuncletEntry() ||
        LeafRetBB.isEHScopeEntry() || LeafRetBB.isBeginSection() ||
        (MLI && MLI->getLoopFor(&LeafRetBB)))
      continue;

    // Validate LeafRetBB as either:
    //  1. A pure single-instruction unpredicated `br.ret b0`, OR
    //  2. A 2-instruction constant-return leaf block (`adds/addl/mov rD = imm, r0`
    //     writing a single non-reserved GR/FR from hardwired constants, followed
    //     by unpredicated `br.ret b0`).
    const MachineInstr *DefMI = nullptr;
    MCRegister ConstDstReg;
    const MachineInstr *RetMI = nullptr;
    bool ValidLeafRet = true;
    for (const MachineInstr &MI : LeafRetBB) {
      if (MI.isDebugInstr() || MI.isKill())
        continue;
      if (RetMI || MI.isMetaInstruction() || MI.isCFIInstruction() ||
          MI.isPosition() || MI.isEHLabel() || isHardRegionBarrier(MI) ||
          MI.getOpcode() == IA64::STOP || MI.getOpcode() == IA64::STOP_TERM ||
          MI.getFlag(MachineInstr::FrameSetup) ||
          MI.getFlag(MachineInstr::FrameDestroy) || MI.isPseudo() ||
          MI.isBundle() || MI.isInlineAsm()) {
        ValidLeafRet = false;
        break;
      }
      const uint64_t TS = MI.getDesc().TSFlags;
      if (MI.isReturn() && !MI.isCall() && MI.getOpcode() != IA64::RFI &&
          IA64::getUnitKind(TS) == IA64::UnitB &&
          extractInstQP(MI) == IA64::P0 && !IA64::isPlaceFirst(TS) &&
          !IA64::isPlaceLast(TS) && !IA64::isPlaceSlot2(TS) &&
          (TS & (IA64::TSFlagsPlaceStopBefore | IA64::TSFlagsPlaceStopAfter)) ==
              0 &&
          IA64::isPredicableTS(TS) && MI.findFirstPredOperandIdx() >= 0 &&
          MI.getNumOperands() >= 2 && MI.getOperand(0).isReg() &&
          MI.getOperand(0).getReg() == IA64::B0) {
        RetMI = &MI;
      } else if (!DefMI && !MI.isBranch() && !MI.isCall() && !MI.isReturn() &&
                 !MI.isTerminator() && !MI.isCompare() && !MI.mayLoadOrStore() &&
                 !MI.hasUnmodeledSideEffects() &&
                 !isChkSPseudoOpc(MI.getOpcode()) &&
                 IA64::getCheckKind(TS) == IA64::Check_None &&
                 extractInstQP(MI) == IA64::P0 &&
                 getPostRAHoistSlotCost(MI) == 1 &&
                 !IA64::isPlaceFirst(TS) && !IA64::isPlaceLast(TS) &&
                 !IA64::isPlaceSlot2(TS) &&
                 (TS & (IA64::TSFlagsPlaceStopBefore |
                        IA64::TSFlagsPlaceStopAfter)) == 0 &&
                 (IA64::getUnitKind(TS) == IA64::UnitA ||
                  IA64::getUnitKind(TS) == IA64::UnitM ||
                  IA64::getUnitKind(TS) == IA64::UnitI)) {
        MCRegister Dst;
        bool DefValid = true;
        for (const MachineOperand &MO : MI.operands()) {
          if (MO.isRegMask()) {
            DefValid = false;
            break;
          }
          if (!MO.isReg())
            continue;
          if (!MO.getReg().isPhysical()) {
            DefValid = false;
            break;
          }
          MCRegister R = MO.getReg().asMCReg();
          if (MO.isDef()) {
            if (isConstantHardwiredReg(R) || MRI.isReserved(R) ||
                R == IA64::R1 || R == IA64::R12 || R == IA64::R13 ||
                CSRSet.contains(R) ||
                !(IA64::GRRegClass.contains(R) ||
                  IA64::FRRegClass.contains(R)) ||
                Dst.isValid()) {
              DefValid = false;
              break;
            }
            Dst = R;
          } else if (!MO.isUndef() || !MO.isImplicit()) {
            if (!isConstantHardwiredReg(R)) {
              DefValid = false;
              break;
            }
          }
        }
        if (DefValid && Dst.isValid()) {
          DefMI = &MI;
          ConstDstReg = Dst;
        } else {
          ValidLeafRet = false;
          break;
        }
      } else {
        ValidLeafRet = false;
        break;
      }
    }
    if (!ValidLeafRet || !RetMI)
      continue;

    // Phase A: Fold taken direct branches `(p) br.cond LeafRetBB` (and uncond
    // `br.cond LeafRetBB`) directly into `(p) br.ret b0` (plus unpredicated
    // constant-return materialization when ConstDstReg is dead on all other
    // exits).
    SmallVector<MachineBasicBlock *, 8> Preds;
    SmallPtrSet<MachineBasicBlock *, 8> SeenPreds;
    for (MachineBasicBlock *P : LeafRetBB.predecessors()) {
      if (SeenPreds.insert(P).second)
        Preds.push_back(P);
    }

    for (MachineBasicBlock *PredBB : Preds) {
      if (!PredBB || PredBB == &LeafRetBB || PredBB->empty() ||
          PredBB->hasEHPadSuccessor() ||
          PredBB->getSectionID() != LeafRetBB.getSectionID() ||
          !sameWinEHScope(*PredBB, LeafRetBB))
        continue;

      SmallVector<MachineInstr *, 4> Terms;
      MachineBasicBlock::iterator InsertBefore;
      bool HasUncondBr = false;
      bool HasReturn = false;
      if (!collectTrailingTerminators(*PredBB, Terms, InsertBefore, HasUncondBr,
                                      HasReturn))
        continue;
      if (Terms.empty())
        continue;
      if (!HasUncondBr && PredBB->isLayoutSuccessor(&LeafRetBB))
        continue;
      if (!isPredTailSafeForLeafRet(*PredBB, InsertBefore))
        continue;

      SmallVector<MachineInstr *, 4> MatchedBrs;
      SmallPtrSet<const MachineInstr *, 4> MatchedSet;
      for (MachineInstr *TMI : Terms) {
        if (TMI->isBranch() && !TMI->isReturn() && !TMI->isCall() &&
            !TMI->isIndirectBranch() && TMI->getNumOperands() >= 1 &&
            TMI->getOperand(0).isMBB() &&
            TMI->getOperand(0).getMBB() == &LeafRetBB) {
          MatchedBrs.push_back(TMI);
          MatchedSet.insert(TMI);
        }
      }
      if (MatchedBrs.empty())
        continue;

      // Preserve Pattern 2 fallthrough call co-issue (`(p) br.call | br.cond`)
      // when Terms[0] branches to a layout-adjacent FallBB starting with a
      // predicable `br.call` and Terms[1] is the unconditional jump to
      // LeafRetBB: replacing Terms[1] with `br.ret b0` would introduce a `b0`
      // RAW hazard preventing `(p) br.call` and `br.ret` from co-issuing.
      if (EnablePostRABranchCallCoIssue && HasUncondBr && Terms.size() == 2 &&
          MatchedBrs.size() == 1 && MatchedBrs[0] == Terms[1] &&
          Terms[0]->isBranch() && extractInstQP(*Terms[0]) != IA64::P0 &&
          Terms[0]->getNumOperands() >= 1 && Terms[0]->getOperand(0).isMBB()) {
        MachineBasicBlock *AltBB = Terms[0]->getOperand(0).getMBB();
        if (AltBB && AltBB != &LeafRetBB && PredBB->isLayoutSuccessor(AltBB) &&
            AltBB->pred_size() == 1 && !AltBB->hasEHPadSuccessor()) {
          bool AltStartsWithPredCall = false;
          for (const MachineInstr &AMI : *AltBB) {
            if (AMI.isDebugInstr() || AMI.isKill())
              continue;
            if (AMI.isMetaInstruction() || isHardRegionBarrier(AMI) ||
                AMI.getOpcode() == IA64::STOP ||
                AMI.getOpcode() == IA64::STOP_TERM)
              break;
            if (AMI.isCall() && !AMI.isReturn() && !AMI.isTerminator() &&
                !AMI.isPseudo() &&
                IA64::getUnitKind(AMI.getDesc().TSFlags) == IA64::UnitB &&
                extractInstQP(AMI) == IA64::P0 &&
                IA64::isPredicableTS(AMI.getDesc().TSFlags) &&
                AMI.findFirstPredOperandIdx() >= 0) {
              AltStartsWithPredCall = true;
              break;
            }
            if (AMI.mayLoadOrStore() || AMI.isBranch() || AMI.isReturn() ||
                AMI.isTerminator() || AMI.isPseudo())
              break;
          }
          if (AltStartsWithPredCall)
            continue;
        }
      }

      // Ensure no other instruction in PredBB references LeafRetBB.
      bool HasOtherRef = false;
      for (const MachineInstr &PMI : *PredBB) {
        if (MatchedSet.contains(&PMI))
          continue;
        for (const MachineOperand &MO : PMI.operands()) {
          if (MO.isMBB() && MO.getMBB() == &LeafRetBB) {
            HasOtherRef = true;
            break;
          }
        }
        if (HasOtherRef)
          break;
      }
      if (HasOtherRef)
        continue;

      if (DefMI) {
        // For 2-op constant-return blocks, require ConstDstReg to be dead on
        // every other exit of PredBB, untouched by PredBB's terminators, not
        // modified in PredBB's final scheduling region (zero WAW latency), and
        // absorbable into an existing open slot of PredBB (zero added cycles).
        LivePhysRegs OtherExitLive(TRI);
        populateOtherExitLive(*PredBB, LeafRetBB, Terms, CSRSet, OtherExitLive);
        if (OtherExitLive.contains(ConstDstReg))
          continue;
        bool TermTouchesDst = false;
        for (const MachineInstr *TMI : Terms) {
          if (TMI->readsRegister(ConstDstReg, &TRI) ||
              TMI->modifiesRegister(ConstDstReg, &TRI)) {
            TermTouchesDst = true;
            break;
          }
        }
        if (TermTouchesDst)
          continue;
        PredTailSummary P(TRI);
        if (!analyzePredTailSummary(*PredBB, TII, TRI, SchedModel, IA64MFI,
                                    GlobalSaveRegs, /*ReservedCallSlots=*/0,
                                    P) ||
            P.TailHasFrameSetup || P.TailHasFrameDestroy || P.OpenSlots == 0 ||
            P.ForbiddenDefs.contains(ConstDstReg) ||
            !P.PredTailDefs.available(ConstDstReg))
          continue;
        if (IA64::getSlotClass(DefMI->getDesc().TSFlags) == IA64::SlotI0Only &&
            P.UsedI0Only >= P.PredCycles)
          continue;
        bool TailTouchesDst = false;
        for (const MachineInstr *TMI : P.TailInsts) {
          if (TMI->modifiesRegister(ConstDstReg, &TRI) ||
              TMI->readsRegister(ConstDstReg, &TRI)) {
            TailTouchesDst = true;
            break;
          }
        }
        if (TailTouchesDst)
          continue;

        MachineInstr *CloneDef = MF.CloneMachineInstr(DefMI);
        for (MachineOperand &MO : CloneDef->operands()) {
          if (MO.isReg() && MO.isUse())
            MO.setIsKill(false);
        }
        PredBB->insert(InsertBefore, CloneDef);
      }

      const bool PreferTakenHint =
          MBPI &&
          MBPI->getEdgeProbability(PredBB, &LeafRetBB) >
              BranchProbability(1, 2);
      for (MachineInstr *BrMI : MatchedBrs) {
        MCRegister QP = extractInstQP(*BrMI);
        buildFoldedRet(*PredBB, BrMI->getIterator(), BrMI->getDebugLoc(), QP,
                       *RetMI, PreferTakenHint);
        BrMI->eraseFromParent();
        ++NumLeafReturnsFolded;
      }
      while (PredBB->isSuccessor(&LeafRetBB))
        PredBB->removeSuccessor(&LeafRetBB);
      fixupKillsPredicatedSafe(*PredBB, MRI, TRI);
      CFGChanged = true;
      Changed = true;
    }

    // Phase B: If LeafRetBB (pure 1-op br.ret) now has a single predecessor
    // that ends in 1..2 conditional branches and falls through directly to
    // LeafRetBB, append `br.ret b0` to PredBB so both pack into one
    // `.mbb`/`.bbb` cycle and LeafRetBB is deleted cleanly.
    if (!DefMI && LeafRetBB.pred_size() == 1) {
      MachineBasicBlock *PredBB = *LeafRetBB.pred_begin();
      if (PredBB && PredBB != &LeafRetBB && !PredBB->empty() &&
          !PredBB->hasEHPadSuccessor() &&
          PredBB->getSectionID() == LeafRetBB.getSectionID() &&
          sameWinEHScope(*PredBB, LeafRetBB) &&
          PredBB->isLayoutSuccessor(&LeafRetBB)) {
        SmallVector<MachineInstr *, 4> Terms;
        MachineBasicBlock::iterator InsertBefore;
        bool HasUncondBr = false;
        bool HasReturn = false;
        if (collectTrailingTerminators(*PredBB, Terms, InsertBefore,
                                       HasUncondBr, HasReturn) &&
            !Terms.empty() && Terms.size() < Limits.MaxB && !HasUncondBr &&
            !HasReturn && isPredTailSafeForLeafRet(*PredBB, InsertBefore)) {
          bool AnyRefToLeaf = false;
          for (const MachineInstr &PMI : *PredBB) {
            for (const MachineOperand &MO : PMI.operands()) {
              if (MO.isMBB() && MO.getMBB() == &LeafRetBB) {
                AnyRefToLeaf = true;
                break;
              }
            }
            if (AnyRefToLeaf)
              break;
          }
          if (!AnyRefToLeaf) {
            // Final preEmit2 pass invariant: analyzeBranch treats BR_RET_* as
            // unanalyzable and collectTrailingTerminators keys off qp == P0,
            // so appending an unpredicated br.ret after conditional branches
            // is safe even when a conditional target becomes layout-adjacent.
            buildFoldedRet(*PredBB, std::next(Terms.back()->getIterator()),
                           Terms.back()->getDebugLoc(), IA64::P0, *RetMI,
                           /*PreferTakenHint=*/false);
            while (PredBB->isSuccessor(&LeafRetBB))
              PredBB->removeSuccessor(&LeafRetBB);
            fixupKillsPredicatedSafe(*PredBB, MRI, TRI);
            ++NumLeafReturnsFolded;
            CFGChanged = true;
            Changed = true;
          }
        }
      }
    }

    if (LeafRetBB.pred_empty() && !LeafRetBB.hasAddressTaken() &&
        !LeafRetBB.isInlineAsmBrIndirectTarget())
      DeadRetBBs.push_back(&LeafRetBB);
  }

  for (MachineBasicBlock *DeadBB : DeadRetBBs) {
    assert((!MLI || !MLI->getLoopFor(DeadBB)) &&
           "Leaf return block must not belong to a loop");
    if (IA64MFI)
      IA64MFI->eraseBlockFromScopeMap(DeadBB);
    DeadBB->eraseFromParent();
  }

  return Changed;
}

bool IA64VLIWBundlerScheduler::preHoistEpilogueRestores(
    bool HasInlineAsm, bool HasBodyWholePROp) {
  if (OptNone || !EnableEpilogueRestoreHoist || !MRI.tracksLiveness() ||
      MF.size() < 2)
    return false;

  const IA64MachineFunctionInfo *IA64MFI =
      MF.getInfo<IA64MachineFunctionInfo>();
  if (!IA64MFI)
    return false;

  const BitVector Pristines = MF.getFrameInfo().getPristineRegs(MF);
  const SmallSet<MCRegister, 32> CSRSet = collectCSRSet(MF, TRI);
  const SmallSet<MCRegister, 32> GlobalSaveRegs = collectGlobalSaveRegs(IA64MFI);
  const bool HasRotSWP = IA64MFI->getHasRotatingSWP();

  auto sameWinEHScope = [&](const MachineBasicBlock &A,
                            const MachineBasicBlock &B) -> bool {
    return IA64MFI->getScopeEntryForMBB(A) == IA64MFI->getScopeEntryForMBB(B);
  };

  // Detect whether PredBB's layout fallthrough (other than EpiBB) starts with
  // a br.call that coIssueFallthroughCalls() will later pack into PredBB's
  // 1-cycle branch bundle (where hoisting `mov.ret b0` would introduce a b0
  // WAW cycle split against `br.call`).
  auto predFallthroughHasCoIssueCall =
      [&](const MachineBasicBlock &PredBB, const MachineBasicBlock &EpiBB,
          const PredTailSummary &P) -> bool {
    if (!EnablePostRABranchCallCoIssue || P.Terms.empty() ||
        PredBB.hasEHPadSuccessor())
      return false;
    auto NextIt = std::next(PredBB.getIterator());
    if (NextIt == MF.end())
      return false;
    const MachineBasicBlock &FallBB = *NextIt;
    if (&FallBB == &EpiBB || !PredBB.isSuccessor(&FallBB) ||
        FallBB.pred_size() != 1 || FallBB.hasEHPadSuccessor())
      return false;
    for (const MachineInstr &MI : FallBB) {
      if (MI.isDebugInstr() || MI.isKill())
        continue;
      if (MI.isMetaInstruction() || isHardRegionBarrier(MI) ||
          MI.getOpcode() == IA64::STOP || MI.getOpcode() == IA64::STOP_TERM)
        return false;
      if (MI.isCall() && !MI.isReturn() && !MI.isTerminator() &&
          !MI.isPseudo() &&
          IA64::getUnitKind(MI.getDesc().TSFlags) == IA64::UnitB &&
          extractInstQP(MI) == IA64::P0)
        return true;
      if (MI.mayLoadOrStore() || MI.isBranch() || MI.isReturn() ||
          MI.isTerminator() || MI.isPseudo())
        return false;
    }
    return false;
  };

  // Verify SaveReg is live and unmodified at PredBB's InsertBefore position.
  // When P.TailHasFrameSetup is true (allowed exclusively for RK_Rp on the
  // parent entry block), require SaveReg to be defined once by a FrameSetup
  // `mov SaveReg = b0` before InsertBefore and never redefined afterward.
  auto isSaveRegLiveAtInsert = [&](const MachineBasicBlock &PredBB,
                                   const PredTailSummary &P,
                                   const MachineBasicBlock *ScopeEntry,
                                   MCRegister SaveReg,
                                   bool AllowFrameSetupRpDef) -> bool {
    if (!SaveReg.isValid())
      return false;
    if (P.TailHasFrameSetup) {
      if (!AllowFrameSetupRpDef || &PredBB != ScopeEntry)
        return false;
      unsigned DefCount = 0;
      for (auto It = PredBB.begin(); It != P.InsertBefore; ++It) {
        if (It->isDebugInstr() || It->isMetaInstruction())
          continue;
        if (It->modifiesRegister(SaveReg, &TRI)) {
          if (!It->definesRegister(SaveReg, &TRI) ||
              !It->getFlag(MachineInstr::FrameSetup) ||
              It->getOpcode() != IA64::MOV_FROM_BR ||
              It->getNumOperands() < 2 || !It->getOperand(1).isReg() ||
              It->getOperand(1).getReg() != IA64::B0)
            return false;
          ++DefCount;
        }
      }
      return DefCount == 1;
    }
    if (!P.PredTailDefs.available(SaveReg))
      return false;
    if (PredBB.isLiveIn(SaveReg)) {
      for (auto It = PredBB.begin(); It != P.InsertBefore; ++It) {
        if (It->isDebugInstr() || It->isMetaInstruction())
          continue;
        if (It->modifiesRegister(SaveReg, &TRI))
          return false;
      }
      return true;
    }
    if (&PredBB != ScopeEntry)
      return false;
    bool SeenDef = false;
    for (auto It = PredBB.begin(); It != P.InsertBefore; ++It) {
      if (It->isDebugInstr() || It->isMetaInstruction())
        continue;
      if (It->modifiesRegister(SaveReg, &TRI)) {
        if (!It->definesRegister(SaveReg, &TRI) ||
            !It->getFlag(MachineInstr::FrameSetup))
          return false;
        SeenDef = true;
      }
    }
    return SeenDef;
  };

  auto instTouchesPRMask = [&](const MachineInstr &MI, uint64_t Mask) -> bool {
    unsigned Opc = MI.getOpcode();
    if (Opc == IA64::MOV_FROM_PR)
      return Mask != 0ULL;
    if ((getWholePRWriteMask(MI) & Mask) != 0ULL)
      return true;
    for (const MachineOperand &MO : MI.operands()) {
      if (MO.isReg() && MO.getReg().isPhysical() &&
          IA64::PRRegClass.contains(MO.getReg()) && MO.getReg() != IA64::P0) {
        uint64_t Bit = 1ULL << (MO.getReg().asMCReg() - IA64::P0);
        if ((Mask & Bit) != 0ULL)
          return true;
      }
    }
    return false;
  };

  enum RestoreKind : unsigned {
    RK_Rp = 0,  // mov.ret b0 = SaveRpReg (highest priority: TAR lead time)
    RK_Pr = 1,  // mov pr = SavePrReg, 0x1003E
    RK_Lc = 2,  // mov.i ar.lc = SaveLcReg
    RK_Pfs = 3, // mov.i ar.pfs = SavePfsReg (lowest: 0-cyc bypass with br.ret)
  };
  struct EpilogueRestoreCand {
    MachineInstr *MI = nullptr;
    RestoreKind Kind = RK_Rp;
    MCRegister SaveReg;
    MCRegister DstReg;
    uint64_t PRMask = 0ULL;
  };

  SmallPtrSet<MachineBasicBlock *, 32> ModifiedMBBs;
  bool AnyChanged = false;

  for (MachineBasicBlock &EpiBB : MF) {
    if (&EpiBB == &MF.front() || EpiBB.empty() || !EpiBB.isReturnBlock() ||
        !EpiBB.succ_empty() || EpiBB.pred_empty() ||
        EpiBB.pred_size() > EpilogueHoistMaxPreds || EpiBB.isEHPad() ||
        EpiBB.isEHFuncletEntry() || EpiBB.isEHScopeEntry() ||
        EpiBB.hasAddressTaken() || EpiBB.isInlineAsmBrIndirectTarget() ||
        EpiBB.isBeginSection() || (MLI && MLI->getLoopFor(&EpiBB)))
      continue;

    const IA64ScopeRSEInfo ScopeInfo = IA64MFI->getScopeRSEInfoForMBB(EpiBB);
    const MachineBasicBlock *ScopeEntry = IA64MFI->getScopeEntryForMBB(EpiBB);
    if (!ScopeEntry)
      ScopeEntry = &MF.front();

    // Scan EpiBB up to its terminating return: collect I0-only restore
    // candidates and compute minimum non-I0 cycle count so we hoist ONLY when
    // an actual I0 bottleneck exists in EpiBB.
    SmallVector<MachineInstr *, 16> EpiOps;
    SmallVector<EpilogueRestoreCand, 4> Cands;
    unsigned RemainingI0Only = 0;
    bool EpiValid = true;
    bool SawRet = false;

    for (MachineInstr &MI : EpiBB) {
      if (MI.isDebugInstr() || MI.isKill())
        continue;
      if (SawRet || MI.isMetaInstruction() || MI.isCFIInstruction() ||
          MI.isPosition() || MI.isEHLabel() || isHardRegionBarrier(MI) ||
          MI.getOpcode() == IA64::STOP || MI.getOpcode() == IA64::STOP_TERM ||
          MI.isInlineAsm() || MI.isCall() || MI.getDesc().isTrap() ||
          MI.getFlag(MachineInstr::FrameSetup) || isChkSPseudoOpc(MI.getOpcode()) ||
          IA64::getCheckKind(MI.getDesc().TSFlags) != IA64::Check_None) {
        EpiValid = false;
        break;
      }
      if (MI.isReturn()) {
        if (MI.getOpcode() == IA64::RFI) {
          EpiValid = false;
          break;
        }
        if (MI.isPseudo() && MI.getOpcode() != IA64::CLEANUPRET) {
          EpiValid = false;
          break;
        }
        if (!MI.isPseudo() && (extractInstQP(MI) != IA64::P0 ||
                               IA64::getUnitKind(MI.getDesc().TSFlags) !=
                                   IA64::UnitB)) {
          EpiValid = false;
          break;
        }
        SawRet = true;
        EpiOps.push_back(&MI);
        continue;
      }
      if (MI.isBranch() || MI.isTerminator() || MI.isPseudo()) {
        EpiValid = false;
        break;
      }

      const uint64_t TS = MI.getDesc().TSFlags;
      if (IA64::getSlotClass(TS) == IA64::SlotI0Only)
        ++RemainingI0Only;

      if (MI.getFlag(MachineInstr::FrameDestroy) && !MI.mayLoadOrStore() &&
          !MI.definesRegister(IA64::R12, &TRI) &&
          extractInstQP(MI) == IA64::P0 &&
          IA64::getSlotClass(TS) == IA64::SlotI0Only) {
        unsigned Opc = MI.getOpcode();
        if (isMovToBROpc(Opc) && ScopeInfo.SaveRpReg.isValid() &&
            MI.getNumOperands() >= 2 && MI.getOperand(0).isReg() &&
            MI.getOperand(0).isDef() && MI.getOperand(0).getReg() == IA64::B0 &&
            MI.getOperand(1).isReg() && MI.getOperand(1).readsReg() &&
            MI.getOperand(1).getReg() == Register(ScopeInfo.SaveRpReg)) {
          Cands.push_back(
              {&MI, RK_Rp, ScopeInfo.SaveRpReg, IA64::B0, 0ULL});
        } else if (Opc == IA64::MOV_TO_PR && ScopeInfo.SavePrReg.isValid() &&
                   MI.getNumOperands() >= 2 && MI.getOperand(0).isReg() &&
                   MI.getOperand(0).readsReg() &&
                   MI.getOperand(0).getReg() == Register(ScopeInfo.SavePrReg) &&
                   MI.getOperand(1).isImm()) {
          uint64_t PRMask = getWholePRWriteMask(MI);
          if (PRMask != 0ULL)
            Cands.push_back(
                {&MI, RK_Pr, ScopeInfo.SavePrReg, MCRegister(), PRMask});
        } else if (Opc == IA64::MOV_TO_AR_I && ScopeInfo.SaveLcReg.isValid() &&
                   MI.getNumOperands() >= 2 && MI.getOperand(0).isReg() &&
                   MI.getOperand(0).isDef() &&
                   MI.getOperand(0).getReg() == IA64::AR65 &&
                   MI.getOperand(1).isReg() && MI.getOperand(1).readsReg() &&
                   MI.getOperand(1).getReg() == Register(ScopeInfo.SaveLcReg)) {
          Cands.push_back(
              {&MI, RK_Lc, ScopeInfo.SaveLcReg, IA64::AR65, 0ULL});
        } else if (Opc == IA64::MOV_TO_AR_I && ScopeInfo.SavePfsReg.isValid() &&
                   MI.getNumOperands() >= 2 && MI.getOperand(0).isReg() &&
                   MI.getOperand(0).isDef() &&
                   MI.getOperand(0).getReg() == IA64::AR64 &&
                   MI.getOperand(1).isReg() && MI.getOperand(1).readsReg() &&
                   MI.getOperand(1).getReg() == Register(ScopeInfo.SavePfsReg)) {
          Cands.push_back(
              {&MI, RK_Pfs, ScopeInfo.SavePfsReg, IA64::AR64, 0ULL});
        }
      }
      EpiOps.push_back(&MI);
    }

    if (!EpiValid || !SawRet || Cands.empty() || RemainingI0Only < 2)
      continue;

    // Estimate EpiBB's minimum non-I0 cycle count (accounting for RAW/WAW
    // latencies and ordered-mem / variable-frame R12 Lat=1 rules).
    DenseMap<MCRegUnit, unsigned> EpiAvail;
    DenseMap<MCRegUnit, unsigned> EpiLastDef;
    unsigned MaxMemCycle = 0;
    unsigned MaxOrdMemCycle = 0;
    bool SawMemOp = false;
    bool SawOrdMemOp = false;
    unsigned EpiCritCycle = 0;
    unsigned EpiSlotCost = 0;
    for (const MachineInstr *EMI : EpiOps) {
      if (EMI->isReturn())
        continue;
      EpiSlotCost += getPostRAHoistSlotCost(*EMI);
      unsigned Est = 0;
      if (EMI->getFlag(MachineInstr::FrameDestroy) &&
          EMI->definesRegister(IA64::R12, &TRI)) {
        if (SawOrdMemOp)
          Est = std::max(Est, MaxOrdMemCycle + 1U);
        if (!isFixedFrameSpRestore(*EMI) && SawMemOp)
          Est = std::max(Est, MaxMemCycle + 1U);
      }
      for (const MachineOperand &MO : EMI->operands()) {
        if (!MO.isReg() || !MO.getReg().isPhysical())
          continue;
        MCRegister R = MO.getReg().asMCReg();
        if (isConstantHardwiredReg(R))
          continue;
        if (MO.readsReg()) {
          for (MCRegUnit U : TRI.regunits(R))
            Est = std::max(Est, EpiAvail.lookup(U));
        } else if (MO.isDef()) {
          for (MCRegUnit U : TRI.regunits(R)) {
            if (auto It = EpiLastDef.find(U); It != EpiLastDef.end())
              Est = std::max(Est, It->second + 1U);
          }
        }
      }
      if (Est > EpiCritCycle)
        EpiCritCycle = Est;
      if (isOrderedMemoryOp(*EMI, TII) || isFullOrderBarrier(*EMI)) {
        SawOrdMemOp = true;
        MaxOrdMemCycle = std::max(MaxOrdMemCycle, Est);
      }
      if (EMI->mayLoadOrStore()) {
        SawMemOp = true;
        MaxMemCycle = std::max(MaxMemCycle, Est);
      }
      unsigned Lat = estimatePostRAHoistLatency(*EMI, SchedModel);
      for (const MachineOperand &MO : EMI->operands()) {
        if (!MO.isReg() || !MO.isDef() || !MO.getReg().isPhysical())
          continue;
        MCRegister R = MO.getReg().asMCReg();
        if (isConstantHardwiredReg(R))
          continue;
        for (MCRegUnit U : TRI.regunits(R)) {
          EpiAvail[U] = std::max(EpiAvail.lookup(U), Est + Lat);
          EpiLastDef[U] = std::max(EpiLastDef.lookup(U), Est);
        }
      }
    }
    const unsigned EpiWidthCycles =
        (EpiSlotCost + 1U + MaxCycleOps - 1U) / MaxCycleOps;
    const unsigned EpiMinCycles = std::max(EpiCritCycle + 1U, EpiWidthCycles);
    if (RemainingI0Only <= EpiMinCycles)
      continue;

    // Collect and validate ALL unique predecessors of EpiBB.
    SmallPtrSet<MachineBasicBlock *, 8> SeenPreds;
    SmallVector<std::unique_ptr<PredTailSummary>, 8> Preds;
    bool AllPredsValid = true;
    bool AllPredsUncond = true;
    unsigned PredsWithExistingCycle = 0;

    for (MachineBasicBlock *PredBB : EpiBB.predecessors()) {
      if (!PredBB || PredBB == &EpiBB) {
        AllPredsValid = false;
        break;
      }
      if (!SeenPreds.insert(PredBB).second)
        continue;
      if (PredBB->isEHPad() || PredBB->isEHScopeEntry() ||
          PredBB->hasEHPadSuccessor() ||
          PredBB->getSectionID() != EpiBB.getSectionID() ||
          !sameWinEHScope(*PredBB, EpiBB) ||
          (MLI && MLI->getLoopFor(PredBB) != nullptr)) {
        AllPredsValid = false;
        break;
      }
      Preds.push_back(std::make_unique<PredTailSummary>(TRI));
      PredTailSummary &P = *Preds.back();
      if (!analyzePredTailSummary(*PredBB, TII, TRI, SchedModel, IA64MFI,
                                  GlobalSaveRegs, /*ReservedCallSlots=*/0, P) ||
          P.TailHasFrameSetupCall || P.TailHasFrameDestroy ||
          P.OpenSlots == 0 || P.UsedI0Only >= P.PredCycles) {
        AllPredsValid = false;
        break;
      }
      if (P.TailHasFrameSetup &&
          (PredBB->isEHFuncletEntry() || P.PredCycles < 2)) {
        AllPredsValid = false;
        break;
      }
      if (P.PredSlotCost > 0)
        ++PredsWithExistingCycle;
      if ((P.TailHasFrameSetup || P.PredCycles <= 1 || P.OpenSlots <= 1) &&
          predFallthroughHasCoIssueCall(*PredBB, EpiBB, P)) {
        AllPredsValid = false;
        break;
      }
      populateOtherExitLive(*PredBB, EpiBB, P.Terms, CSRSet, P.OtherExitLive);
      if (!(PredBB->succ_size() == 1 && !P.HasReturn && P.Terms.size() <= 1))
        AllPredsUncond = false;
    }
    if (!AllPredsValid || Preds.empty() || PredsWithExistingCycle == 0)
      continue;

    std::stable_sort(Cands.begin(), Cands.end(),
                     [](const EpilogueRestoreCand &A,
                        const EpilogueRestoreCand &B) {
                       return A.Kind < B.Kind;
                     });

    for (const EpilogueRestoreCand &Cand : Cands) {
      if (RemainingI0Only <= EpiMinCycles)
        break;

      // Code-size gate for multi-pred shared epilogues: hoisting into a
      // predecessor with free NOP slots across its existing cycles adds 0
      // bytes, while EpiBB shrinks by 1 bundle. Cap extra pred bundles at 1 so
      // net static .text growth stays <= 0 bytes.
      if (Preds.size() >= 2) {
        unsigned ExtraPredBundles = 0;
        for (const std::unique_ptr<PredTailSummary> &PPtr : Preds) {
          const unsigned MinExistingBundles =
              std::max(PPtr->PredCycles, (PPtr->PredSlotCost + 2U) / 3U);
          if (PPtr->PredSlotCost == 0 ||
              PPtr->PredSlotCost >= 3U * MinExistingBundles)
            ++ExtraPredBundles;
        }
        if (ExtraPredBundles > 1)
          continue;
      }

      // Reserved ARs (ar.pfs, ar.lc) are not tracked in LivePhysRegs
      // OtherExitLive; restrict hoisting them strictly to unconditional edges.
      if ((Cand.Kind == RK_Pfs || Cand.Kind == RK_Lc) &&
          (!AllPredsUncond || HasRotSWP || HasInlineAsm))
        continue;
      if (Cand.Kind == RK_Pr && !AllPredsUncond &&
          (HasInlineAsm || HasRotSWP || HasBodyWholePROp))
        continue;

      // Verify no earlier instruction in EpiBB interferes with Cand.MI.
      bool BlockedInEpi = false;
      for (const MachineInstr &PrevMI : EpiBB) {
        if (&PrevMI == Cand.MI)
          break;
        if (PrevMI.isDebugInstr() || PrevMI.isKill())
          continue;
        if (PrevMI.definesRegister(Cand.SaveReg, &TRI)) {
          BlockedInEpi = true;
          break;
        }
        if (Cand.Kind == RK_Pr) {
          if (instTouchesPRMask(PrevMI, Cand.PRMask)) {
            BlockedInEpi = true;
            break;
          }
        } else {
          if (PrevMI.readsRegister(Cand.DstReg, &TRI) ||
              PrevMI.definesRegister(Cand.DstReg, &TRI)) {
            BlockedInEpi = true;
            break;
          }
        }
      }
      if (BlockedInEpi)
        continue;

      // Validate safety and I0/slot availability across EVERY predecessor.
      bool AllPredsAccept = true;
      for (const std::unique_ptr<PredTailSummary> &PPtr : Preds) {
        const PredTailSummary &P = *PPtr;
        if (P.OpenSlots == 0 || P.UsedI0Only >= P.PredCycles) {
          AllPredsAccept = false;
          break;
        }
        if (P.TailHasFrameSetup && Cand.Kind != RK_Rp) {
          AllPredsAccept = false;
          break;
        }
        if (!isSaveRegLiveAtInsert(*P.BB, P, ScopeEntry, Cand.SaveReg,
                                   /*AllowFrameSetupRpDef=*/Cand.Kind ==
                                       RK_Rp)) {
          AllPredsAccept = false;
          break;
        }

        if (Cand.Kind == RK_Rp) {
          if (P.OtherExitLive.contains(IA64::B0) ||
              !P.PredTailDefs.available(IA64::B0)) {
            AllPredsAccept = false;
            break;
          }
          if (P.TailHasFrameSetup) {
            unsigned ReadEst = 0;
            for (MCRegUnit U : TRI.regunits(Cand.SaveReg))
              ReadEst = std::max(ReadEst, P.RegAvailCycle.lookup(U));
            if (ReadEst > P.EffectiveCritCycle) {
              AllPredsAccept = false;
              break;
            }
          }
          for (const MachineInstr *TMI : P.TailInsts) {
            if (P.TailHasFrameSetup &&
                TMI->getFlag(MachineInstr::FrameSetup) &&
                TMI->getOpcode() == IA64::MOV_FROM_BR &&
                TMI->definesRegister(Cand.SaveReg, &TRI))
              continue;
            if (TMI->readsRegister(IA64::B0, &TRI) ||
                TMI->definesRegister(IA64::B0, &TRI)) {
              AllPredsAccept = false;
              break;
            }
          }
          if (!AllPredsAccept)
            break;
          for (const MachineInstr *TMI : P.Terms) {
            if (TMI->readsRegister(IA64::B0, &TRI) ||
                TMI->definesRegister(IA64::B0, &TRI)) {
              AllPredsAccept = false;
              break;
            }
          }
        } else if (Cand.Kind == RK_Pr) {
          for (const MachineInstr *TMI : P.TailInsts) {
            if (instTouchesPRMask(*TMI, Cand.PRMask)) {
              AllPredsAccept = false;
              break;
            }
          }
          if (!AllPredsAccept)
            break;
          for (const MachineInstr *TMI : P.Terms) {
            if (instTouchesPRMask(*TMI, Cand.PRMask)) {
              AllPredsAccept = false;
              break;
            }
          }
          if (!AllPredsAccept)
            break;
          // Pristine callee-saved PRs are never modified in MF, so restoring
          // them from SavePrReg is a value-preserving no-op; verify every
          // non-pristine PR in the mask is strictly dead on alternate exits.
          for (unsigned Bit = 1; Bit <= 63; ++Bit) {
            if ((Cand.PRMask & (1ULL << Bit)) == 0ULL)
              continue;
            MCRegister PReg = IA64::P0 + Bit;
            if (!Pristines.test(PReg) && P.OtherExitLive.contains(PReg)) {
              AllPredsAccept = false;
              break;
            }
          }
        } else {
          // RK_Lc (AR65) or RK_Pfs (AR64), already gated to AllPredsUncond.
          for (const MachineInstr *TMI : P.TailInsts) {
            if (TMI->readsRegister(Cand.DstReg, &TRI) ||
                TMI->definesRegister(Cand.DstReg, &TRI) ||
                (Cand.Kind == RK_Pfs && TMI->getOpcode() == IA64::ALLOC)) {
              AllPredsAccept = false;
              break;
            }
          }
          if (!AllPredsAccept)
            break;
          for (const MachineInstr *TMI : P.Terms) {
            if (TMI->readsRegister(Cand.DstReg, &TRI) ||
                TMI->definesRegister(Cand.DstReg, &TRI)) {
              AllPredsAccept = false;
              break;
            }
          }
        }
        if (!AllPredsAccept)
          break;
      }
      if (!AllPredsAccept)
        continue;

      // Commit hoist: clone Cand.MI into every predecessor (clearing
      // FrameDestroy so PredBB's bundle & subsequent Phase 0 passes remain
      // unencumbered while SCRA unwind still keys solely off SP restore in
      // EpiBB) and remove Cand.MI from EpiBB.
      for (const std::unique_ptr<PredTailSummary> &PPtr : Preds) {
        PredTailSummary &P = *PPtr;
        unsigned ReadEst = 0;
        for (MCRegUnit U : TRI.regunits(Cand.SaveReg))
          ReadEst = std::max(ReadEst, P.RegAvailCycle.lookup(U));
        MachineInstr *Clone = MF.CloneMachineInstr(Cand.MI);
        Clone->clearFlag(MachineInstr::FrameDestroy);
        for (MachineOperand &MO : Clone->operands()) {
          if (MO.isReg() && MO.isUse())
            MO.setIsKill(false);
        }
        P.BB->insert(P.InsertBefore, Clone);
        recordPredTailOpTiming(P, *Clone, ReadEst, /*IsBranchTerm=*/false, TRI,
                               SchedModel);
        P.TailInsts.push_back(Clone);
        P.OpenSlots -= 1U;
        ModifiedMBBs.insert(P.BB);
      }

      EpiBB.remove(Cand.MI);
      updateSuccLiveInsAfterHoist(EpiBB, *Cand.MI, TRI, MRI);
      MF.deleteMachineInstr(Cand.MI);
      --RemainingI0Only;
      ++NumEpilogueRestoresHoisted;
      ModifiedMBBs.insert(&EpiBB);
      AnyChanged = true;
    }
  }

  for (MachineBasicBlock *MBB : ModifiedMBBs)
    fixupKillsPredicatedSafe(*MBB, MRI, TRI);

  return AnyChanged;
}

bool IA64VLIWBundlerScheduler::tailDuplicateTinyJumpTargets() {
  if (OptNone || !EnableTinyJumpTargetDup || !MRI.tracksLiveness() ||
      MF.size() < 2)
    return false;

  IA64MachineFunctionInfo *IA64MFI = MF.getInfo<IA64MachineFunctionInfo>();

  auto sameWinEHScope = [&](const MachineBasicBlock &A,
                            const MachineBasicBlock &B) -> bool {
    if (!IA64MFI)
      return true;
    return IA64MFI->getScopeEntryForMBB(A) == IA64MFI->getScopeEntryForMBB(B);
  };

  bool Changed = false;
  SmallVector<MachineBasicBlock *, 8> DeadTgtBBs;

  for (MachineBasicBlock &TgtBB : MF) {
    if (&TgtBB == &MF.front() || TgtBB.empty() || TgtBB.succ_empty() ||
        TgtBB.pred_empty() || TgtBB.isEHPad() || TgtBB.isEHFuncletEntry() ||
        TgtBB.isEHScopeEntry() || TgtBB.isBeginSection() ||
        TgtBB.hasEHPadSuccessor() || TgtBB.isSuccessor(&TgtBB) ||
        (MLI && MLI->isLoopHeader(&TgtBB)))
      continue;

    SmallVector<MachineInstr *, 4> TgtTerms;
    MachineBasicBlock::iterator TgtInsertBefore;
    bool TgtHasUncondBr = false;
    bool TgtHasReturn = false;
    if (!collectTrailingTerminators(TgtBB, TgtTerms, TgtInsertBefore,
                                    TgtHasUncondBr, TgtHasReturn))
      continue;
    if (!TgtHasUncondBr || TgtHasReturn || TgtTerms.empty() ||
        TgtTerms.size() > Limits.MaxB)
      continue;

    SmallPtrSet<const MachineBasicBlock *, 4> TgtTermTargets;
    bool TgtTermsValid = true;
    for (const MachineInstr *TMI : TgtTerms) {
      const uint64_t TS = TMI->getDesc().TSFlags;
      if (!TMI->isBranch() || TMI->isIndirectBranch() || TMI->isCall() ||
          TMI->isReturn() || TMI->isPseudo() ||
          IA64::getUnitKind(TS) != IA64::UnitB ||
          IA64::isCountedBranch(TS) || IA64::isModSchedBranch(TS) ||
          IA64::isPlaceFirst(TS) || IA64::isPlaceLast(TS) ||
          IA64::isPlaceSlot2(TS) ||
          (TS & (IA64::TSFlagsPlaceStopBefore | IA64::TSFlagsPlaceStopAfter)) !=
              0 ||
          TMI->getNumOperands() < 1 || !TMI->getOperand(0).isMBB()) {
        TgtTermsValid = false;
        break;
      }
      const MachineBasicBlock *SuccMBB = TMI->getOperand(0).getMBB();
      if (!SuccMBB || SuccMBB == &TgtBB || !TgtBB.isSuccessor(SuccMBB)) {
        TgtTermsValid = false;
        break;
      }
      TgtTermTargets.insert(SuccMBB);
    }
    if (!TgtTermsValid || TgtTermTargets.size() != TgtBB.succ_size())
      continue;

    const bool CanEraseTgtIfEmpty =
        !TgtBB.hasAddressTaken() && !TgtBB.isInlineAsmBrIndirectTarget();
    const bool IsSinglePredTgt =
        (TgtBB.pred_size() == 1 && CanEraseTgtIfEmpty);
    const unsigned MaxAllowedInsts =
        IsSinglePredTgt ? 12U : static_cast<unsigned>(TinyJumpTargetMaxOps);
    const unsigned MaxAllowedSlots = IsSinglePredTgt ? 16U : 4U;

    SmallVector<const MachineInstr *, 12> TgtInsts;
    SmallPtrSet<const MachineInstr *, 4> TgtTermSet(TgtTerms.begin(),
                                                    TgtTerms.end());
    unsigned TgtSlotCost = 0;
    unsigned TgtLoads = 0;
    unsigned TgtStores = 0;
    bool TgtValid = true;
    for (const MachineInstr &MI : TgtBB) {
      if (MI.isDebugInstr() || MI.isKill())
        continue;
      if (MI.isMetaInstruction() || MI.isCFIInstruction() || MI.isPosition() ||
          MI.isEHLabel() || isHardRegionBarrier(MI) ||
          MI.getOpcode() == IA64::STOP || MI.getOpcode() == IA64::STOP_TERM ||
          MI.isPseudo() || MI.isBundle() || MI.isInlineAsm() || MI.isCall() ||
          MI.isReturn() || MI.getDesc().isTrap() ||
          MI.getFlag(MachineInstr::FrameSetup) ||
          MI.getFlag(MachineInstr::FrameDestroy) ||
          isChkSPseudoOpc(MI.getOpcode()) ||
          IA64::getCheckKind(MI.getDesc().TSFlags) != IA64::Check_None ||
          (MI.hasUnmodeledSideEffects() && !MI.isBranch()) ||
          isMemFenceOpc(MI.getOpcode()) || isSerializationOpc(MI.getOpcode()) ||
          (!IsSinglePredTgt &&
           (MI.getOpcode() == IA64::MOV_TO_PR ||
            MI.getOpcode() == IA64::MOV_TO_PR_ROT ||
            MI.getOpcode() == IA64::MOV_FROM_PR ||
            MI.getOpcode() == IA64::CLRRRB ||
            MI.getOpcode() == IA64::CLRRRB_PR)) ||
          (MI.mayLoadOrStore() &&
           (MI.hasOrderedMemoryRef() ||
            isAcquireReleaseOrAtomicOpc(MI, TII)))) {
        TgtValid = false;
        break;
      }
      if (!TgtTermSet.contains(&MI) && (MI.isBranch() || MI.isTerminator())) {
        TgtValid = false;
        break;
      }
      if (MI.mayLoadOrStore()) {
        if (!IsSinglePredTgt) {
          if (MI.mayLoad() && ++TgtLoads > 1) {
            TgtValid = false;
            break;
          }
          if (MI.mayStore() && ++TgtStores > 1) {
            TgtValid = false;
            break;
          }
        }
        for (const MachineMemOperand *MMO : MI.memoperands()) {
          if (MMO->isVolatile() || MMO->isAtomic() || !MMO->isUnordered()) {
            TgtValid = false;
            break;
          }
        }
        if (!TgtValid)
          break;
      }
      const uint64_t TS = MI.getDesc().TSFlags;
      const IA64::UnitKind U = IA64::getUnitKind(TS);
      if (U == IA64::UnitNone || U == IA64::UnitL ||
          IA64::isPlaceFirst(TS) || IA64::isPlaceLast(TS) ||
          IA64::isPlaceSlot2(TS) ||
          (TS & (IA64::TSFlagsPlaceStopBefore | IA64::TSFlagsPlaceStopAfter)) !=
              0) {
        TgtValid = false;
        break;
      }
      TgtInsts.push_back(&MI);
      TgtSlotCost += getPostRAHoistSlotCost(MI);
      if (TgtInsts.size() > MaxAllowedInsts || TgtSlotCost > MaxAllowedSlots) {
        TgtValid = false;
        break;
      }
    }
    if (!TgtValid || TgtInsts.empty())
      continue;

    SmallVector<std::pair<MachineBasicBlock *, BranchProbability>, 4> TgtSuccs;
    for (auto SI = TgtBB.succ_begin(), SE = TgtBB.succ_end(); SI != SE; ++SI)
      TgtSuccs.push_back({*SI, TgtBB.getSuccProbability(SI)});

    // Precompute registers read/defined by TgtBB so shared-target duplication
    // only fires when TgtBB has zero RAW/WAW cycle split against PredBB's tail.
    LiveRegUnits TgtUsesDefs(TRI);
    for (const MachineInstr *TMI : TgtInsts) {
      for (const MachineOperand &MO : TMI->operands()) {
        if (!MO.isReg() || !MO.getReg().isPhysical())
          continue;
        MCRegister R = MO.getReg().asMCReg();
        if (isConstantHardwiredReg(R))
          continue;
        if (MO.isDef() || MO.readsReg())
          TgtUsesDefs.addReg(R);
      }
    }

    const MachineLoop *TgtLoop = MLI ? MLI->getLoopFor(&TgtBB) : nullptr;
    SmallVector<MachineBasicBlock *, 8> Preds(TgtBB.pred_begin(),
                                              TgtBB.pred_end());

    for (MachineBasicBlock *PredBB : Preds) {
      if (!PredBB || PredBB == &TgtBB || PredBB->succ_size() != 1 ||
          *PredBB->succ_begin() != &TgtBB || PredBB->hasEHPadSuccessor() ||
          TgtBB.isSuccessor(PredBB) ||
          PredBB->getSectionID() != TgtBB.getSectionID() ||
          !sameWinEHScope(*PredBB, TgtBB))
        continue;
      if (MLI && MLI->getLoopFor(PredBB) != TgtLoop)
        continue;

      SmallVector<MachineInstr *, 4> PredTerms;
      MachineBasicBlock::iterator PredInsertBefore;
      bool PredHasUncondBr = false;
      bool PredHasReturn = false;
      if (!collectTrailingTerminators(*PredBB, PredTerms, PredInsertBefore,
                                      PredHasUncondBr, PredHasReturn))
        continue;
      MachineInstr *UncondBr = nullptr;
      if (PredTerms.empty()) {
        if (!PredBB->isLayoutSuccessor(&TgtBB))
          continue;
      } else if (PredTerms.size() == 1 && PredHasUncondBr && !PredHasReturn &&
                 PredTerms[0]->isBranch() && !PredTerms[0]->isIndirectBranch() &&
                 PredTerms[0]->getNumOperands() >= 1 &&
                 PredTerms[0]->getOperand(0).isMBB() &&
                 PredTerms[0]->getOperand(0).getMBB() == &TgtBB) {
        UncondBr = PredTerms[0];
      } else {
        continue;
      }

      bool HasOtherRef = false;
      for (const MachineInstr &PMI : *PredBB) {
        if (&PMI == UncondBr)
          continue;
        for (const MachineOperand &MO : PMI.operands()) {
          if (MO.isMBB() && MO.getMBB() == &TgtBB) {
            HasOtherRef = true;
            break;
          }
        }
        if (HasOtherRef)
          break;
      }
      if (HasOtherRef)
        continue;

      unsigned TailOps = 0;
      bool TailUnsafe = false;
      bool HasTailDepWithTgt = false;
      for (auto Back = PredInsertBefore; Back != PredBB->begin();) {
        --Back;
        const MachineInstr &MI = *Back;
        if (isTransparentMeta(MI))
          continue;
        if (MI.getFlag(MachineInstr::FrameSetup) && MI.isCall()) {
          TailUnsafe = true;
          break;
        }
        if (isHardRegionBarrier(MI) || MI.getOpcode() == IA64::STOP ||
            MI.getOpcode() == IA64::STOP_TERM ||
            (MI.isCall() && !MI.isTerminator()))
          break;
        if (MI.getFlag(MachineInstr::FrameDestroy) ||
            MI.getFlag(MachineInstr::FrameSetup) ||
            isChkSPseudoOpc(MI.getOpcode()) ||
            IA64::getCheckKind(MI.getDesc().TSFlags) != IA64::Check_None) {
          TailUnsafe = true;
          break;
        }
        if (!HasTailDepWithTgt) {
          if (MI.mayStore() && TgtLoads > 0)
            HasTailDepWithTgt = true;
          for (const MachineOperand &MO : MI.operands()) {
            if (MO.isReg() && MO.isDef() && MO.getReg().isPhysical()) {
              MCRegister R = MO.getReg().asMCReg();
              if (!isConstantHardwiredReg(R) && !TgtUsesDefs.available(R)) {
                HasTailDepWithTgt = true;
                break;
              }
            }
          }
        }
        TailOps = std::min(TailOps + getPostRAHoistSlotCost(MI),
                           MaxCycleOps + 1U);
      }
      if (TailUnsafe)
        continue;

      const bool ZeroDepSingleCyclePack =
          !HasTailDepWithTgt && (TailOps + TgtSlotCost <= MaxCycleOps);
      const bool PureTrampoline = (TgtInsts.size() == 1);
      const bool SinglePredMerge =
          (TgtBB.pred_size() == 1 && CanEraseTgtIfEmpty);
      if (UncondBr) {
        if (!ZeroDepSingleCyclePack && !PureTrampoline && !SinglePredMerge)
          continue;
      } else {
        // Fallthrough predecessor: require single-pred merge (erases TgtBB) or
        // strictly zero bundle growth in PredBB (`TailOps + TgtSlotCost <= 3`,
        // guaranteed to fit inside PredBB's existing final bundle) with zero
        // cycle split.
        const bool ZeroBundleGrowthFT =
            ZeroDepSingleCyclePack && TailOps > 0 &&
            (TailOps + TgtSlotCost <= 3U);
        if (!SinglePredMerge && !ZeroBundleGrowthFT)
          continue;
      }

      MachineBasicBlock::iterator InsertPos =
          UncondBr ? UncondBr->getIterator() : PredBB->end();
      for (const MachineInstr *OrigMI : TgtInsts) {
        MachineInstr *Clone = MF.CloneMachineInstr(OrigMI);
        for (MachineOperand &MO : Clone->operands()) {
          if (MO.isReg() && MO.isUse())
            MO.setIsKill(false);
        }
        PredBB->insert(InsertPos, Clone);
      }
      if (UncondBr)
        UncondBr->eraseFromParent();

      PredBB->removeSuccessor(&TgtBB);
      for (const auto &[Succ, Prob] : TgtSuccs) {
        if (!PredBB->isSuccessor(Succ))
          PredBB->addSuccessor(Succ, Prob);
      }
      fixupKillsPredicatedSafe(*PredBB, MRI, TRI);
      ++NumTinyJumpTargetDups;
      CFGChanged = true;
      Changed = true;
    }

    if (TgtBB.pred_empty() && CanEraseTgtIfEmpty) {
      while (!TgtBB.succ_empty())
        TgtBB.removeSuccessor(TgtBB.succ_begin());
      DeadTgtBBs.push_back(&TgtBB);
    }
  }

  for (MachineBasicBlock *DeadBB : DeadTgtBBs) {
    while (!DeadBB->succ_empty())
      DeadBB->removeSuccessor(DeadBB->succ_begin());
    if (MLI && MLI->getLoopFor(DeadBB))
      MLI->removeBlock(DeadBB);
    if (IA64MFI)
      IA64MFI->eraseBlockFromScopeMap(DeadBB);
    DeadBB->eraseFromParent();
  }

  return Changed;
}

bool IA64VLIWBundlerScheduler::tailDuplicateTinyEpilogues() {
  if (OptNone || !EnableTinyEpilogueDup || !MRI.tracksLiveness() ||
      MF.size() < 2)
    return false;

  IA64MachineFunctionInfo *IA64MFI = MF.getInfo<IA64MachineFunctionInfo>();

  auto sameWinEHScope = [&](const MachineBasicBlock &A,
                            const MachineBasicBlock &B) -> bool {
    if (!IA64MFI)
      return true;
    return IA64MFI->getScopeEntryForMBB(A) == IA64MFI->getScopeEntryForMBB(B);
  };

  bool Changed = false;
  SmallVector<MachineBasicBlock *, 8> DeadEpiBBs;

  for (MachineBasicBlock &EpiBB : MF) {
    if (&EpiBB == &MF.front() || EpiBB.empty() || !EpiBB.succ_empty() ||
        EpiBB.pred_empty() || EpiBB.isEHPad() || EpiBB.isEHFuncletEntry() ||
        EpiBB.isEHScopeEntry() || EpiBB.isBeginSection() ||
        (MLI && MLI->getLoopFor(&EpiBB)))
      continue;

    // Validate EpiBB as a compact pure return epilogue (<= TinyEpilogueMaxOps
    // for shared epilogues, or up to 12 ops for single-predecessor epilogues
    // that merge cleanly with zero code duplication).
    const bool IsSinglePredEpi =
        (EpiBB.pred_size() == 1) && !EpiBB.hasAddressTaken() &&
        !EpiBB.isInlineAsmBrIndirectTarget();
    const unsigned MaxEpiAllowedOps =
        IsSinglePredEpi ? 12U : static_cast<unsigned>(TinyEpilogueMaxOps);
    SmallVector<const MachineInstr *, 12> EpiInsts;
    bool EpiValid = true;
    bool EpiHasFrameDestroy = false;
    bool SawRet = false;
    unsigned EpiLoads = 0;
    unsigned EpiStores = 0;
    unsigned EpiSlotCost = 0;
    for (const MachineInstr &MI : EpiBB) {
      if (MI.isDebugInstr() || MI.isKill())
        continue;
      if (SawRet || MI.isMetaInstruction() || MI.isCFIInstruction() ||
          MI.isPosition() || MI.isEHLabel() || isHardRegionBarrier(MI) ||
          MI.getOpcode() == IA64::STOP || MI.getOpcode() == IA64::STOP_TERM ||
          MI.isPseudo() || MI.isBundle() || MI.isInlineAsm() || MI.isCall() ||
          MI.getDesc().isTrap() || MI.getFlag(MachineInstr::FrameSetup) ||
          isChkSPseudoOpc(MI.getOpcode()) ||
          IA64::getCheckKind(MI.getDesc().TSFlags) != IA64::Check_None ||
          MI.getOpcode() == IA64::MOV_FROM_IP ||
          (MI.hasUnmodeledSideEffects() && !MI.isReturn() &&
           !MI.getFlag(MachineInstr::FrameDestroy) &&
           !isMovRetToBROpc(MI.getOpcode())) ||
          isMemFenceOpc(MI.getOpcode()) ||
          isSerializationOpc(MI.getOpcode()) ||
          (MI.mayLoadOrStore() &&
           (MI.hasOrderedMemoryRef() ||
            isAcquireReleaseOrAtomicOpc(MI, TII)))) {
        EpiValid = false;
        break;
      }
      if (MI.mayLoadOrStore()) {
        if (!IsSinglePredEpi) {
          if (MI.mayLoad() && ++EpiLoads > 1) {
            EpiValid = false;
            break;
          }
          if (MI.mayStore() && ++EpiStores > 1) {
            EpiValid = false;
            break;
          }
        }
        for (const MachineMemOperand *MMO : MI.memoperands()) {
          if (MMO->isVolatile() || MMO->isAtomic() || !MMO->isUnordered()) {
            EpiValid = false;
            break;
          }
        }
        if (!EpiValid)
          break;
      }
      if (MI.getFlag(MachineInstr::FrameDestroy))
        EpiHasFrameDestroy = true;
      const uint64_t TS = MI.getDesc().TSFlags;
      const IA64::UnitKind U = IA64::getUnitKind(TS);
      if (U == IA64::UnitNone || U == IA64::UnitL) {
        EpiValid = false;
        break;
      }
      if (MI.isReturn()) {
        if (extractInstQP(MI) != IA64::P0 || U != IA64::UnitB ||
            MI.getOpcode() == IA64::RFI) {
          EpiValid = false;
          break;
        }
        SawRet = true;
      } else if (MI.isBranch() || MI.isTerminator()) {
        EpiValid = false;
        break;
      }
      EpiInsts.push_back(&MI);
      EpiSlotCost += getPostRAHoistSlotCost(MI);
      if (EpiInsts.size() > MaxEpiAllowedOps) {
        EpiValid = false;
        break;
      }
    }
    if (!EpiValid || !SawRet || EpiInsts.empty())
      continue;

    const unsigned EpiOps = static_cast<unsigned>(EpiInsts.size());
    bool EpiDefinesR12 = false;
    bool EpiHasNonFixedSpRestore = false;
    unsigned EpiI0Only = 0;
    for (const MachineInstr *EMI : EpiInsts) {
      if (IA64::getSlotClass(EMI->getDesc().TSFlags) == IA64::SlotI0Only)
        ++EpiI0Only;
      if (EMI->getFlag(MachineInstr::FrameDestroy) &&
          EMI->definesRegister(IA64::R12, &TRI)) {
        EpiDefinesR12 = true;
        if (!isFixedFrameSpRestore(*EMI))
          EpiHasNonFixedSpRestore = true;
      }
    }

    struct EpiPredCand {
      MachineBasicBlock *PredBB = nullptr;
      MachineInstr *UncondBr = nullptr;
      unsigned TailOps = 0;
      unsigned TailSlotTotal = 0;
      unsigned TailCycles = 1;
      bool HasI0Collision = false;
      bool FitsI0InTailCycles = false;
      bool LastCycleHasMemBlockingR12 = false;
    };
    SmallVector<EpiPredCand, 8> EligiblePreds;
    SmallPtrSet<MachineBasicBlock *, 8> SeenPreds;
    unsigned UniquePredCount = 0;

    for (MachineBasicBlock *PredBB : EpiBB.predecessors()) {
      if (!PredBB || !SeenPreds.insert(PredBB).second)
        continue;
      ++UniquePredCount;
      if (PredBB == &EpiBB || PredBB->succ_size() != 1 ||
          *PredBB->succ_begin() != &EpiBB || PredBB->hasEHPadSuccessor() ||
          PredBB->getSectionID() != EpiBB.getSectionID() ||
          !sameWinEHScope(*PredBB, EpiBB))
        continue;
      if (EpiHasFrameDestroy && PredBB->isEHFuncletEntry())
        continue;

      SmallVector<MachineInstr *, 4> Terms;
      MachineBasicBlock::iterator InsertBefore;
      bool HasUncondBr = false;
      bool HasReturn = false;
      if (!collectTrailingTerminators(*PredBB, Terms, InsertBefore, HasUncondBr,
                                      HasReturn))
        continue;

      MachineInstr *UncondBr = nullptr;
      if (Terms.empty()) {
        if (!PredBB->isLayoutSuccessor(&EpiBB))
          continue;
      } else if (Terms.size() == 1 && HasUncondBr && !HasReturn &&
                 Terms[0]->isBranch() && !Terms[0]->isIndirectBranch() &&
                 Terms[0]->getNumOperands() >= 1 &&
                 Terms[0]->getOperand(0).isMBB() &&
                 Terms[0]->getOperand(0).getMBB() == &EpiBB) {
        UncondBr = Terms[0];
      } else {
        continue;
      }

      // Ensure no other instruction in PredBB references EpiBB directly.
      bool HasOtherRef = false;
      for (const MachineInstr &PMI : *PredBB) {
        if (&PMI == UncondBr)
          continue;
        for (const MachineOperand &MO : PMI.operands()) {
          if (MO.isMBB() && MO.getMBB() == &EpiBB) {
            HasOtherRef = true;
            break;
          }
        }
        if (HasOtherRef)
          break;
      }
      if (HasOtherRef)
        continue;

      // Inspect PredBB's final scheduling region (after last call/barrier).
      unsigned TailOps = 0;
      unsigned TailSlotTotal = 0;
      unsigned TailI0Only = 0;
      SmallVector<const MachineInstr *, 16> TailInsts;
      bool TailTruncated = false;
      bool TailUnsafe = false;
      for (auto Back = InsertBefore; Back != PredBB->begin();) {
        --Back;
        const MachineInstr &MI = *Back;
        if (isTransparentMeta(MI))
          continue;
        if (MI.getFlag(MachineInstr::FrameSetup) && MI.isCall()) {
          TailUnsafe = true;
          break;
        }
        if (isHardRegionBarrier(MI) || MI.getOpcode() == IA64::STOP ||
            MI.getOpcode() == IA64::STOP_TERM ||
            (MI.isCall() && !MI.isTerminator()))
          break;
        if (MI.getFlag(MachineInstr::FrameDestroy) ||
            (EpiHasFrameDestroy && MI.getFlag(MachineInstr::FrameSetup)) ||
            isChkSPseudoOpc(MI.getOpcode()) ||
            IA64::getCheckKind(MI.getDesc().TSFlags) != IA64::Check_None) {
          TailUnsafe = true;
          break;
        }
        if (IA64::getSlotClass(MI.getDesc().TSFlags) == IA64::SlotI0Only)
          ++TailI0Only;
        unsigned Cost = getPostRAHoistSlotCost(MI);
        TailSlotTotal += Cost;
        // Always complete the full region safety scan (do not break early at
        // TailOps > MaxCycleOps because UncondBr elimination ignores TailOps).
        TailOps = std::min(TailOps + Cost, MaxCycleOps + 1U);
        if (TailInsts.size() < 16)
          TailInsts.push_back(&MI);
        else
          TailTruncated = true;
      }
      if (TailUnsafe)
        continue;

      // Estimate PredBB's tail cycles and check I0-only / R12-memory overlap.
      unsigned TailCycles = std::max(
          {1U, TailI0Only, (TailSlotTotal + MaxCycleOps - 1U) / MaxCycleOps});
      bool LastCycleHasMemBlockingR12 = false;
      if (!TailInsts.empty() && !TailTruncated) {
        std::reverse(TailInsts.begin(), TailInsts.end());
        DenseMap<MCRegUnit, unsigned> Avail;
        unsigned Crit = 0;
        unsigned MaxMemEst = 0;
        bool AnyMem = false;
        for (const MachineInstr *TMI : TailInsts) {
          unsigned Est = 0;
          for (const MachineOperand &MO : TMI->operands()) {
            if (MO.isReg() && MO.readsReg() && MO.getReg().isPhysical()) {
              MCRegister R = MO.getReg().asMCReg();
              if (!isConstantHardwiredReg(R))
                for (MCRegUnit U : TRI.regunits(R))
                  Est = std::max(Est, Avail.lookup(U));
            }
          }
          Crit = std::max(Crit, Est);
          const bool BlocksR12 =
              isOrderedMemoryOp(*TMI, TII) || isFullOrderBarrier(*TMI) ||
              (EpiHasNonFixedSpRestore && TMI->mayLoadOrStore());
          if (BlocksR12) {
            AnyMem = true;
            MaxMemEst = std::max(MaxMemEst, Est);
          }
          unsigned Lat = estimatePostRAHoistLatency(*TMI, SchedModel);
          for (const MachineOperand &MO : TMI->operands()) {
            if (MO.isReg() && MO.isDef() && MO.getReg().isPhysical()) {
              MCRegister R = MO.getReg().asMCReg();
              if (!isConstantHardwiredReg(R))
                for (MCRegUnit U : TRI.regunits(R))
                  Avail[U] = std::max(Avail.lookup(U), Est + Lat);
            }
          }
        }
        TailCycles = std::max(TailCycles, Crit + 1U);
        if (EpiDefinesR12 && AnyMem && MaxMemEst + 1U >= TailCycles)
          LastCycleHasMemBlockingR12 = true;
      } else if (TailTruncated && EpiDefinesR12) {
        LastCycleHasMemBlockingR12 = true;
      }

      const bool HasI0Collision =
          (TailI0Only > 0 && EpiI0Only > 0 && EpiBB.pred_size() >= 2 &&
           TailI0Only + EpiI0Only > TailCycles);
      const bool FitsI0InTailCycles = (TailI0Only + EpiI0Only <= TailCycles);

      EligiblePreds.push_back({PredBB, UncondBr, TailOps, TailSlotTotal,
                               TailCycles, HasI0Collision, FitsI0InTailCycles,
                               LastCycleHasMemBlockingR12});
    }

    const bool AllPredsEligible =
        (EligiblePreds.size() == UniquePredCount) &&
        !EpiBB.hasAddressTaken() && !EpiBB.isInlineAsmBrIndirectTarget();
    bool AllDualPredsKillable = AllPredsEligible && UniquePredCount == 2 &&
                                EpiOps <= EpilogueUncondDupMaxOps;
    if (AllDualPredsKillable) {
      for (const EpiPredCand &Cand : EligiblePreds) {
        const bool ZeroGrowth =
            !Cand.HasI0Collision &&
            (Cand.UncondBr != nullptr && EpiSlotCost <= 3);
        const bool SinglePack =
            !Cand.HasI0Collision &&
            (Cand.TailOps + EpiSlotCost <= MaxCycleOps) &&
            (Cand.TailOps > 0 || Cand.UncondBr != nullptr);
        const bool DualKill =
            (Cand.UncondBr != nullptr) && Cand.FitsI0InTailCycles;
        if (!ZeroGrowth && !SinglePack && !DualKill) {
          AllDualPredsKillable = false;
          break;
        }
      }
    }

    for (const EpiPredCand &Cand : EligiblePreds) {
      // Profitability gate (strict zero-SG-regression discipline):
      //  1. Zero-growth jump elimination when EpiBB fits in 1 bundle (<= 3
      //     slots) and PredBB ends in an unconditional jump to EpiBB, OR
      //  2. Tail + EpiBB packs into a single <= 6-slot cycle, OR
      //  3. Single-predecessor / all-killable 2-pred epilogue merge (deletes
      //     EpiBB entirely, strictly saving bundles and stop groups), OR
      //  4. Multi-cycle zero-extra-SG absorption: PredBB already spans >= 2
      //     cycles with free I0 and total slot room so `mov.ret b0`/`mov pr`
      //     float into earlier cycles and the return cycle co-issues with
      //     PredBB's final cycle with zero added stop groups.
      const bool ZeroGrowthJumpElim =
          !Cand.HasI0Collision &&
          (Cand.UncondBr != nullptr && EpiSlotCost <= 3);
      const bool SingleCyclePack =
          !Cand.HasI0Collision &&
          (Cand.TailOps + EpiSlotCost <= MaxCycleOps) &&
          (Cand.TailOps > 0 || Cand.UncondBr != nullptr);
      const bool KillSmallEpi =
          (AllPredsEligible && UniquePredCount == 1 &&
           (Cand.UncondBr != nullptr || Cand.TailOps > 0)) ||
          AllDualPredsKillable;
      const bool MultiCycleZeroExtraSG =
          Cand.FitsI0InTailCycles && (Cand.UncondBr != nullptr) &&
          (EpiOps <= EpilogueUncondDupMaxOps) && (Cand.TailCycles >= 2) &&
          (Cand.TailSlotTotal + EpiSlotCost <= MaxCycleOps * Cand.TailCycles) &&
          !Cand.LastCycleHasMemBlockingR12 &&
          (AllPredsEligible || UniquePredCount <= EpilogueUncondDupMaxPreds);
      if (!ZeroGrowthJumpElim && !SingleCyclePack && !KillSmallEpi &&
          !MultiCycleZeroExtraSG)
        continue;

      MachineBasicBlock *PredBB = Cand.PredBB;
      MachineBasicBlock::iterator InsertPos =
          Cand.UncondBr ? Cand.UncondBr->getIterator() : PredBB->end();
      for (const MachineInstr *OrigMI : EpiInsts) {
        MachineInstr *Clone = MF.CloneMachineInstr(OrigMI);
        for (MachineOperand &MO : Clone->operands()) {
          if (MO.isReg() && MO.isUse())
            MO.setIsKill(false);
        }
        PredBB->insert(InsertPos, Clone);
      }
      if (Cand.UncondBr)
        Cand.UncondBr->eraseFromParent();
      PredBB->removeSuccessor(&EpiBB);
      fixupKillsPredicatedSafe(*PredBB, MRI, TRI);
      ++NumTinyEpilogueDups;
      CFGChanged = true;
      Changed = true;
    }

    if (EpiBB.pred_empty() && !EpiBB.hasAddressTaken() &&
        !EpiBB.isInlineAsmBrIndirectTarget())
      DeadEpiBBs.push_back(&EpiBB);
  }

  for (MachineBasicBlock *DeadBB : DeadEpiBBs) {
    assert((!MLI || !MLI->getLoopFor(DeadBB)) &&
           "Return epilogue must not belong to a loop");
    if (IA64MFI)
      IA64MFI->eraseBlockFromScopeMap(DeadBB);
    DeadBB->eraseFromParent();
  }

  return Changed;
}

bool IA64VLIWBundlerScheduler::hoistAcrossBranchesGlobal(
    BatchAAResults *BatchAA, bool HasAnyControlSpecGR,
    bool HasAnyControlSpecFP, bool AllowHighFRRename) {
  if (OptNone || !EnablePostRACrossBranchHoist || !MRI.tracksLiveness() ||
      MF.size() < 2)
    return false;

  const IA64MachineFunctionInfo *IA64MFI =
      MF.getInfo<IA64MachineFunctionInfo>();
  const MachineFrameInfo &MFI = MF.getFrameInfo();
  SmallSet<MCRegister, 32> CSRSet = collectCSRSet(MF, TRI);
  SmallSet<MCRegister, 32> GlobalSaveRegs = collectGlobalSaveRegs(IA64MFI);

  // Detect whether a layout fallthrough SuccBB starts with a br.call that
  // coIssueFallthroughCalls() will later pack into PredBB's branch cycle
  // (either Pattern 1 `(p) br.cond | br.call` or Pattern 2 `(p) br.call | br.cond`),
  // so we reserve 1 slot in PredBB's branch cycle budget and know hoisting
  // arg-setup ops out of SuccBB won't strand a 1-op br.call.
  auto succStartsWithCoIssueCall = [&](const MachineBasicBlock &PredBB,
                                       const MachineBasicBlock &SuccBB,
                                       ArrayRef<MachineInstr *> Terms,
                                       bool HasUncondBr) -> bool {
    if (!EnablePostRABranchCallCoIssue || Terms.empty() ||
        !PredBB.isLayoutSuccessor(&SuccBB) || PredBB.hasEHPadSuccessor() ||
        SuccBB.hasEHPadSuccessor() || SuccBB.getAlignment() > Align(16))
      return false;
    bool Pattern1 = (!HasUncondBr && Terms.size() < Limits.MaxB);
    bool Pattern2 =
        (HasUncondBr && Terms.size() == 2 &&
         Terms[0]->isBranch() && extractInstQP(*Terms[0]) != IA64::P0 &&
         Terms[0]->getNumOperands() >= 1 && Terms[0]->getOperand(0).isMBB() &&
         Terms[0]->getOperand(0).getMBB() == &SuccBB &&
         Terms[1]->isBranch() && extractInstQP(*Terms[1]) == IA64::P0 &&
         Terms[1]->getNumOperands() >= 1 && Terms[1]->getOperand(0).isMBB() &&
         Terms[1]->getOperand(0).getMBB() != &SuccBB);
    if (!Pattern1 && !Pattern2)
      return false;
    if (Pattern1) {
      for (const MachineInstr *TMI : Terms) {
        if (TMI->isBranch() && TMI->getNumOperands() >= 1 &&
            TMI->getOperand(0).isMBB() &&
            TMI->getOperand(0).getMBB() == &SuccBB)
          return false;
      }
    }
    for (const MachineInstr &MI : SuccBB) {
      if (MI.isDebugInstr() || MI.isKill())
        continue;
      if (MI.isMetaInstruction() || isHardRegionBarrier(MI) ||
          MI.getOpcode() == IA64::STOP || MI.getOpcode() == IA64::STOP_TERM)
        return false;
      if (MI.isCall() && !MI.isReturn() && !MI.isTerminator() &&
          !MI.isPseudo() &&
          IA64::getUnitKind(MI.getDesc().TSFlags) == IA64::UnitB &&
          extractInstQP(MI) == IA64::P0 &&
          (!Pattern2 || (IA64::isPredicableTS(MI.getDesc().TSFlags) &&
                         MI.findFirstPredOperandIdx() >= 0)))
        return true;
      // Look past up to a few pure arg-setup ops to see if a br.call follows.
      if (MI.mayLoadOrStore() || MI.isBranch() || MI.isReturn() ||
          MI.isTerminator() || MI.isPseudo())
        return false;
    }
    return false;
  };

  // Detect whether a single-predecessor layout fallthrough SuccBB consists of
  // <= 2 pure leading ops followed strictly by 1..2 packable UnitB branches
  // (direct br.cond or br.cloop) that foldEmptyBranchTrampolines /
  // foldEarlyExitBranchAndCountedLoops will fold into PredBB once the leading
  // ops are hoisted. Returns the number of trailing branches to reserve (0 if
  // ineligible).
  auto countFoldableFallthroughBranches =
      [&](const MachineBasicBlock &PredBB, const MachineBasicBlock &SuccBB,
          ArrayRef<MachineInstr *> Terms, bool HasUncondBr,
          bool HasReturn) -> unsigned {
    if (!EnableFoldEmptyTrampolines || Terms.empty() || HasUncondBr ||
        HasReturn || Terms.size() >= Limits.MaxB ||
        !PredBB.isLayoutSuccessor(&SuccBB) ||
        PredBB.hasEHPadSuccessor() || SuccBB.hasEHPadSuccessor() ||
        SuccBB.pred_size() != 1 || SuccBB.hasAddressTaken() ||
        SuccBB.isInlineAsmBrIndirectTarget() ||
        SuccBB.getAlignment() > Align(16) ||
        (MLI && MLI->isLoopHeader(&SuccBB)))
      return 0;
    for (const MachineInstr *TMI : Terms) {
      if (TMI->isBranch() && TMI->getNumOperands() >= 1 &&
          TMI->getOperand(0).isMBB() &&
          TMI->getOperand(0).getMBB() == &SuccBB)
        return 0;
    }
    unsigned LeadOps = 0;
    bool SawBranch = false;
    bool SawCloop = false;
    bool SawUncond = false;
    SmallVector<MachineInstr *, 2> SuccBrs;
    for (const MachineInstr &MI : SuccBB) {
      if (MI.isDebugInstr() || MI.isKill())
        continue;
      if (MI.isMetaInstruction() || MI.isCFIInstruction() || MI.isPosition() ||
          MI.isEHLabel() || isHardRegionBarrier(MI) ||
          MI.getOpcode() == IA64::STOP || MI.getOpcode() == IA64::STOP_TERM ||
          MI.getFlag(MachineInstr::FrameSetup) ||
          MI.getFlag(MachineInstr::FrameDestroy) || SawUncond)
        return 0;
      if (isPackableCountedLoopBranch(MI)) {
        if (SawBranch)
          return 0;
        SawBranch = true;
        SawCloop = true;
        SuccBrs.push_back(const_cast<MachineInstr *>(&MI));
      } else if (isPackableDirectUnitBBranch(MI)) {
        bool IsUncond = (extractInstQP(MI) == IA64::P0);
        if (SawCloop && (!IsUncond || SuccBrs.size() != 1))
          return 0;
        SawBranch = true;
        if (IsUncond)
          SawUncond = true;
        SuccBrs.push_back(const_cast<MachineInstr *>(&MI));
      } else {
        if (SawBranch || MI.isBranch() || MI.isCall() || MI.isReturn() ||
            MI.isTerminator() || MI.isPseudo() || MI.mayStore() ||
            ++LeadOps > 2)
          return 0;
      }
      if (Terms.size() + SuccBrs.size() > Limits.MaxB)
        return 0;
    }
    if (SuccBrs.empty() || LeadOps == 0)
      return 0;
    if (!verifyBranchOnlyBlockSuccessors(SuccBB, SuccBrs, SawUncond, MF))
      return 0;
    return static_cast<unsigned>(SuccBrs.size());
  };

  DenseMap<const MachineInstr *, unsigned> HoistHops;
  SmallPtrSet<MachineBasicBlock *, 32> ModifiedMBBs;
  const BranchProbability MinSpecProb(CrossBranchMinProbPct, 100);
  bool AnyChanged = false;

  SmallVector<MachineBasicBlock *, 32> PostOrder = computePostOrderMBBs(MF);

  for (MachineBasicBlock *PredBB : PostOrder) {
    if (PredBB->empty() || PredBB->succ_empty() || PredBB->hasEHPadSuccessor())
      continue;

    SmallVector<MachineInstr *, 4> PreviewTerms;
    MachineBasicBlock::iterator PreviewInsert;
    bool PreviewUncond = false;
    bool PreviewRet = false;
    if (!collectTrailingTerminators(*PredBB, PreviewTerms, PreviewInsert,
                                    PreviewUncond, PreviewRet))
      continue;
    if (PreviewTerms.empty() && PredBB->succ_size() != 1)
      continue;

    // Build list of eligible single-predecessor successors sorted by edge
    // probability descending (hotter arm gets priority on PredBB's open slots).
    const MachineLoop *PredLoop = MLI ? MLI->getLoopFor(PredBB) : nullptr;
    SmallVector<std::pair<MachineBasicBlock *, BranchProbability>, 2>
        CandSuccs;
    for (MachineBasicBlock *SuccBB : PredBB->successors()) {
      if (!SuccBB || SuccBB == PredBB || SuccBB->pred_size() != 1 ||
          SuccBB->empty() || SuccBB->isEHPad() || SuccBB->isEHFuncletEntry() ||
          SuccBB->isEHScopeEntry() || SuccBB->hasAddressTaken() ||
          SuccBB->isInlineAsmBrIndirectTarget() || SuccBB->isBeginSection() ||
          SuccBB->getSectionID() != PredBB->getSectionID() ||
          (IA64MFI && IA64MFI->getScopeEntryForMBB(*SuccBB) !=
                          IA64MFI->getScopeEntryForMBB(*PredBB)))
        continue;
      if (MLI && MLI->getLoopFor(SuccBB) != PredLoop)
        continue;
      BranchProbability Prob =
          MBPI ? MBPI->getEdgeProbability(PredBB, SuccBB)
               : BranchProbability(1, std::max<unsigned>(1, PredBB->succ_size()));
      const bool IsUncondEdge =
          (PredBB->succ_size() == 1 && !PreviewRet && PreviewTerms.size() <= 1);
      if (!IsUncondEdge && !PreviewRet && Prob < MinSpecProb)
        continue;
      CandSuccs.push_back({SuccBB, Prob});
    }
    if (CandSuccs.empty())
      continue;
    std::stable_sort(CandSuccs.begin(), CandSuccs.end(),
                     [](const auto &A, const auto &B) {
                       return A.second > B.second;
                     });

    // Reserve slots if PredBB's layout fallthrough starts with an eligible
    // br.call or foldable trailing branch trampoline so we don't crowd out
    // `(p) br.cond | br.call` / `(p) br.cond | br.cond` in a 6-op cycle.
    unsigned ReservedCallSlots = 0;
    for (auto [SuccBB, Prob] : CandSuccs) {
      (void)Prob;
      if (succStartsWithCoIssueCall(*PredBB, *SuccBB, PreviewTerms,
                                    PreviewUncond)) {
        ReservedCallSlots = std::max(ReservedCallSlots, 1U);
      }
      unsigned FoldBrs = countFoldableFallthroughBranches(
          *PredBB, *SuccBB, PreviewTerms, PreviewUncond, PreviewRet);
      if (FoldBrs > 0)
        ReservedCallSlots = std::max(ReservedCallSlots, FoldBrs);
    }

    PredTailSummary Pred(TRI);
    if (!analyzePredTailSummary(*PredBB, TII, TRI, SchedModel, IA64MFI,
                                GlobalSaveRegs, ReservedCallSlots, Pred) ||
        Pred.OpenSlots == 0)
      continue;

    const bool IsSingleUncondEdge =
        (PredBB->succ_size() == 1 && !Pred.HasReturn && Pred.Terms.size() <= 1);

    for (auto [SuccBB, Prob] : CandSuccs) {
      (void)Prob;
      if (Pred.OpenSlots == 0)
        break;

      populateOtherExitLive(*PredBB, *SuccBB, Pred.Terms, CSRSet,
                            Pred.OtherExitLive);

      LivePhysRegs SuccLiveIn(TRI);
      SuccLiveIn.addLiveIns(*SuccBB);
      LivePhysRegs SuccLiveOut(TRI);
      SuccLiveOut.addLiveOuts(*SuccBB);

      // Pre-scan SuccBB's leading scheduling region to prevent hollowing out a
      // compact 1-bundle branch/call block (e.g. `mov r48; mov r49; br.call`)
      // into a stranded 1-op 2-NOP bundle when the trailing branch/call cannot
      // co-issue into PredBB.
      const bool SuccEndsWithCoIssueCall =
          succStartsWithCoIssueCall(*PredBB, *SuccBB, Pred.Terms,
                                    Pred.HasUncondBr);
      const bool SuccEndsWithFoldableBr =
          countFoldableFallthroughBranches(*PredBB, *SuccBB, Pred.Terms,
                                           Pred.HasUncondBr,
                                           Pred.HasReturn) > 0;
      SmallVector<const MachineInstr *, 16> SuccLeadInsts;
      const MachineInstr *SuccFirstBrOrCall = nullptr;
      for (const MachineInstr &SMI : *SuccBB) {
        if (SMI.isDebugInstr() || SMI.isKill() || SMI.isImplicitDef() ||
            SMI.isMetaInstruction() || SMI.isTransient())
          continue;
        if (SMI.isCFIInstruction() || SMI.isPosition() || SMI.isEHLabel() ||
            isHardRegionBarrier(SMI) || SMI.getOpcode() == IA64::STOP ||
            SMI.getOpcode() == IA64::STOP_TERM ||
            SMI.getFlag(MachineInstr::FrameSetup) ||
            SMI.getFlag(MachineInstr::FrameDestroy))
          break;
        if (SMI.isBranch() || SMI.isCall() || SMI.isReturn() ||
            SMI.isTerminator()) {
          SuccFirstBrOrCall = &SMI;
          break;
        }
        SuccLeadInsts.push_back(&SMI);
        if (SuccLeadInsts.size() >= 16)
          break;
      }
      unsigned RemainingSuccLeadOps =
          static_cast<unsigned>(SuccLeadInsts.size());

      auto feedsRealConsumerInSucc = [&](const MachineInstr &CandMI) -> bool {
        SmallVector<MCRegister, 2> CandDefs;
        for (const MachineOperand &MO : CandMI.operands()) {
          if (MO.isReg() && MO.isDef() && !MO.isDead() &&
              MO.getReg().isPhysical()) {
            MCRegister R = MO.getReg().asMCReg();
            if (!isConstantHardwiredReg(R))
              CandDefs.push_back(R);
          }
        }
        if (CandDefs.empty())
          return false;
        if (isMovToNonRetBROpc(CandMI.getOpcode()))
          return true;
        bool SeenCand = false;
        for (const MachineInstr *SMI : SuccLeadInsts) {
          if (SMI == &CandMI) {
            SeenCand = true;
            continue;
          }
          if (!SeenCand)
            continue;
          for (MCRegister DReg : CandDefs) {
            if (SMI->readsRegister(DReg, &TRI))
              return true;
          }
        }
        return false;
      };

      LiveRegUnits SkippedDefs(TRI);
      LiveRegUnits SkippedUses(TRI);
      LiveRegUnits BlockedInSucc(TRI);
      SmallVector<const MachineInstr *, 8> SkippedStores;
      bool SkippedOrderedMem = false;
      bool SkippedTrapBarrier = false;
      unsigned ScannedOps = 0;
      unsigned HoistedOnEdge = 0;
      constexpr unsigned MaxScanWindow = 16;

      auto recordSkipped = [&](const MachineInstr &MI) {
        if (MI.mayStore())
          SkippedStores.push_back(&MI);
        if (MI.hasOrderedMemoryRef() || isOrderedMemoryOp(MI, TII))
          SkippedOrderedMem = true;
        if (MI.mayLoadOrStore() || MI.mayRaiseFPException() ||
            MI.getDesc().isTrap() || isChkSPseudoOpc(MI.getOpcode()) ||
            IA64::getCheckKind(MI.getDesc().TSFlags) != IA64::Check_None)
          SkippedTrapBarrier = true;
        unsigned Opc = MI.getOpcode();
        if (Opc == IA64::MOV_FROM_PR) {
          for (unsigned P = IA64::P1; P <= IA64::P63; ++P) {
            SkippedUses.addReg(P);
            BlockedInSucc.addReg(P);
          }
        } else if (Opc == IA64::MOV_TO_PR || Opc == IA64::MOV_TO_PR_ROT ||
                   Opc == IA64::CLRRRB || Opc == IA64::CLRRRB_PR) {
          unsigned StartP = (Opc == IA64::MOV_TO_PR) ? IA64::P1 : IA64::P16;
          for (unsigned P = StartP; P <= IA64::P63; ++P) {
            SkippedDefs.addReg(P);
            SkippedUses.addReg(P);
            BlockedInSucc.addReg(P);
          }
        }
        for (const MachineOperand &MO : MI.operands()) {
          if (MO.isReg() && MO.getReg().isPhysical()) {
            MCRegister R = MO.getReg().asMCReg();
            if (isConstantHardwiredReg(R))
              continue;
            BlockedInSucc.addReg(R);
            if (MO.isDef())
              SkippedDefs.addReg(R);
            if (MO.readsReg())
              SkippedUses.addReg(R);
          } else if (MO.isRegMask()) {
            for (unsigned R = IA64::R2; R <= IA64::R127; ++R)
              if (MO.clobbersPhysReg(R)) {
                SkippedDefs.addReg(R);
                BlockedInSucc.addReg(R);
              }
            for (unsigned F = IA64::F2; F <= IA64::F127; ++F)
              if (MO.clobbersPhysReg(F)) {
                SkippedDefs.addReg(F);
                BlockedInSucc.addReg(F);
              }
            for (unsigned P = IA64::P1; P <= IA64::P63; ++P)
              if (MO.clobbersPhysReg(P)) {
                SkippedDefs.addReg(P);
                BlockedInSucc.addReg(P);
              }
            for (unsigned B = IA64::B0; B <= IA64::B7; ++B)
              if (MO.clobbersPhysReg(B)) {
                SkippedDefs.addReg(B);
                BlockedInSucc.addReg(B);
              }
          }
        }
      };

      for (auto It = SuccBB->begin(), End = SuccBB->end();
           It != End && ScannedOps < MaxScanWindow &&
           HoistedOnEdge < CrossBranchMaxHoistPerEdge && Pred.OpenSlots > 0;) {
        auto CurIt = It++;
        MachineInstr &MI = *CurIt;

        if (MI.isDebugInstr() || MI.isKill())
          continue;
        if (MI.isImplicitDef()) {
          if (MI.getNumOperands() >= 1 && MI.getOperand(0).isReg() &&
              MI.getOperand(0).getReg().isPhysical()) {
            MCRegister R = MI.getOperand(0).getReg().asMCReg();
            SkippedDefs.addReg(R);
            BlockedInSucc.addReg(R);
          }
          continue;
        }
        if (MI.isCFIInstruction() || MI.isPosition() || MI.isEHLabel() ||
            isHardRegionBarrier(MI) || MI.getOpcode() == IA64::STOP ||
            MI.getOpcode() == IA64::STOP_TERM || MI.isBranch() || MI.isCall() ||
            MI.isReturn() || MI.isTerminator() ||
            MI.getFlag(MachineInstr::FrameSetup) ||
            MI.getFlag(MachineInstr::FrameDestroy))
          break;
        if (MI.isMetaInstruction() || MI.isTransient())
          continue;

        ++ScannedOps;

        const unsigned CurHops = HoistHops.lookup(&MI);
        const unsigned SlotCost = getPostRAHoistSlotCost(MI);
        if (CurHops >= CrossBranchMaxHops || SlotCost > Pred.OpenSlots) {
          recordSkipped(MI);
          continue;
        }

        bool IsSafeLoad = false;
        bool IsInvariantLoad = false;
        if (!isSpeculativelySafePostRAHoistOp(
                MI, TII, MRI, MFI, Pred.ForbiddenDefs, Pred.ProvenNonNaTGRs,
                Pred.ProvenConstGPBase, Pred.ProvenConstStackBase,
                EnableCrossBranchSafeLoads, EnableCrossBranchHoistLdS,
                /*AllowNonSpecLoads=*/IsSingleUncondEdge && !SkippedTrapBarrier,
                /*PredTailAllowsStackLoad=*/!Pred.TailHasFrameSetup &&
                    !Pred.TailModifiesR12,
                HasAnyControlSpecGR, HasAnyControlSpecFP, IsSafeLoad,
                IsInvariantLoad)) {
          recordSkipped(MI);
          continue;
        }

        // Memory disambiguation for non-invariant loads.
        if (IsSafeLoad && !IsInvariantLoad) {
          bool AliasConflict = SkippedOrderedMem || Pred.TailHasOrderedMem;
          if (!AliasConflict) {
            for (const MachineInstr *St : SkippedStores) {
              if (MI.mayAlias(BatchAA, *St, /*UseTBAA=*/true)) {
                AliasConflict = true;
                break;
              }
            }
          }
          if (!AliasConflict) {
            for (const MachineInstr *St : Pred.TailStores) {
              if (MI.mayAlias(BatchAA, *St, /*UseTBAA=*/true)) {
                AliasConflict = true;
                break;
              }
            }
          }
          if (AliasConflict) {
            recordSkipped(MI);
            continue;
          }
        }

        // Check RAW from skipped instructions in SuccBB.
        bool UsesBlocked = false;
        for (const MachineOperand &MO : MI.operands()) {
          if (!MO.isReg() || !MO.readsReg() || !MO.getReg().isPhysical())
            continue;
          MCRegister R = MO.getReg().asMCReg();
          if (!isConstantHardwiredReg(R) && !SkippedDefs.available(R)) {
            UsesBlocked = true;
            break;
          }
        }
        if (UsesBlocked) {
          recordSkipped(MI);
          continue;
        }

        if (SuccFirstBrOrCall && !SuccEndsWithCoIssueCall &&
            !SuccEndsWithFoldableBr && RemainingSuccLeadOps <= 2 &&
            !feedsRealConsumerInSucc(MI)) {
          recordSkipped(MI);
          continue;
        }

        unsigned ReadEstCyc = 0;
        for (const MachineOperand &MO : MI.operands()) {
          if (!MO.isReg() || !MO.readsReg() || !MO.getReg().isPhysical())
            continue;
          MCRegister R = MO.getReg().asMCReg();
          if (isConstantHardwiredReg(R))
            continue;
          for (MCRegUnit U : TRI.regunits(R))
            ReadEstCyc = std::max(ReadEstCyc, Pred.RegAvailCycle.lookup(U));
        }
        if (ReadEstCyc > Pred.EffectiveCritCycle ||
            !Pred.hasSuffixSlotRoom(ReadEstCyc, SlotCost)) {
          recordSkipped(MI);
          continue;
        }

        SmallVector<MCRegister, 2> AllDefRegs;
        bool DefConflict = false;
        bool HasDeadDef = false;
        unsigned EstCyc = ReadEstCyc;
        for (const MachineOperand &MO : MI.operands()) {
          if (!MO.isReg() || !MO.isDef() || !MO.getReg().isPhysical())
            continue;
          MCRegister R = MO.getReg().asMCReg();
          if (isConstantHardwiredReg(R))
            continue;
          AllDefRegs.push_back(R);
          if (MO.isDead())
            HasDeadDef = true;
          if (Pred.OtherExitLive.contains(R) || !SkippedDefs.available(R) ||
              !SkippedUses.available(R))
            DefConflict = true;
          for (MCRegUnit U : TRI.regunits(R)) {
            if (auto DIt = Pred.RegLastDefCycle.find(U);
                DIt != Pred.RegLastDefCycle.end())
              EstCyc = std::max(EstCyc, DIt->second + 1U);
          }
        }

        // On-demand block-local GR / FR / PR anti-dependency renaming to unlock
        // cross-branch hoisting at zero RSE sof cost.
        bool DidScratchRename = false;
        if (DefConflict || EstCyc > Pred.EffectiveCritCycle ||
            !Pred.hasSuffixSlotRoom(EstCyc, SlotCost)) {
          if (AllDefRegs.size() == 1 && !HasDeadDef &&
              (isRenamableLocalGR(AllDefRegs[0]) ||
               (EnableCrossBranchPRRename &&
                isRenamableLocalFR(AllDefRegs[0], AllowHighFRRename))) &&
              SkippedDefs.available(AllDefRegs[0])) {
            MCRegister Renamed = tryRenameLocalScratchDefForHoist(
                *SuccBB, CurIt, AllDefRegs[0], AllowHighFRRename, TII, TRI, MRI,
                Pred.OtherExitLive, SuccLiveIn, SuccLiveOut, BlockedInSucc,
                Pred.PredTailDefs, Pred.ForbiddenDefs);
            if (Renamed.isValid()) {
              AllDefRegs[0] = Renamed;
              DefConflict = false;
              EstCyc = ReadEstCyc;
              DidScratchRename = true;
            }
          } else if (!AllDefRegs.empty() && AllDefRegs.size() <= 2 &&
                     isRenamableLocalPR(AllDefRegs[0])) {
            if (tryRenameLocalScratchPRsForHoist(
                    *SuccBB, CurIt, AllDefRegs, TII, TRI, MRI,
                    Pred.OtherExitLive, SuccLiveIn, SuccLiveOut, BlockedInSucc,
                    Pred.PredTailDefs, SkippedDefs, Pred.ForbiddenDefs)) {
              DefConflict = false;
              EstCyc = ReadEstCyc;
              DidScratchRename = true;
            }
          }
        }
        if (DefConflict || EstCyc > Pred.EffectiveCritCycle ||
            !Pred.hasSuffixSlotRoom(EstCyc, SlotCost)) {
          recordSkipped(MI);
          continue;
        }

        // Commit hoist: splice MI from SuccBB into PredBB before InsertBefore.
        PredBB->splice(Pred.InsertBefore, SuccBB, CurIt);
        HoistHops[&MI] = CurHops + 1U;
        if (RemainingSuccLeadOps > 0)
          --RemainingSuccLeadOps;

        updateSuccLiveInsAfterHoist(*SuccBB, MI, TRI, MRI);
        SuccLiveIn.clear();
        SuccLiveIn.addLiveIns(*SuccBB);

        recordPredTailOpTiming(Pred, MI, EstCyc, /*IsBranchTerm=*/false, TRI,
                               SchedModel);
        updatePredProvenBaseRegs(Pred, MI);
        for (MCRegister DReg : AllDefRegs)
          BlockedInSucc.addReg(DReg);
        Pred.OpenSlots -= SlotCost;
        ++HoistedOnEdge;
        ++NumCrossBranchHoists;
        if (DidScratchRename)
          ++NumCrossBranchScratchRenames;
        ModifiedMBBs.insert(PredBB);
        ModifiedMBBs.insert(SuccBB);
        AnyChanged = true;
      }
    }
  }

  for (MachineBasicBlock *MBB : ModifiedMBBs)
    fixupKillsPredicatedSafe(*MBB, MRI, TRI);

  return AnyChanged;
}

bool IA64VLIWBundlerScheduler::hoistJoinBlocksAllPreds(
    BatchAAResults *BatchAA, bool HasAnyControlSpecGR,
    bool HasAnyControlSpecFP, bool AllowHighFRRename) {
  if (OptNone || !EnablePostRAJoinBlockHoist || !MRI.tracksLiveness() ||
      MF.size() < 3)
    return false;

  const IA64MachineFunctionInfo *IA64MFI =
      MF.getInfo<IA64MachineFunctionInfo>();
  const MachineFrameInfo &MFI = MF.getFrameInfo();
  SmallSet<MCRegister, 32> CSRSet = collectCSRSet(MF, TRI);
  SmallSet<MCRegister, 32> GlobalSaveRegs = collectGlobalSaveRegs(IA64MFI);

  SmallPtrSet<MachineBasicBlock *, 32> ModifiedMBBs;
  bool AnyChanged = false;

  SmallVector<MachineBasicBlock *, 32> PostOrder = computePostOrderMBBs(MF);

  for (MachineBasicBlock *JoinBB : PostOrder) {
    if (!JoinBB || JoinBB == &MF.front() || JoinBB->empty() ||
        JoinBB->pred_size() < 2 || JoinBB->pred_size() > JoinBlockHoistMaxPreds ||
        JoinBB->isEHPad() || JoinBB->isEHFuncletEntry() ||
        JoinBB->isEHScopeEntry() || JoinBB->hasAddressTaken() ||
        JoinBB->isInlineAsmBrIndirectTarget() || JoinBB->isBeginSection())
      continue;

    const MachineLoop *JoinLoop = MLI ? MLI->getLoopFor(JoinBB) : nullptr;
    SmallPtrSet<MachineBasicBlock *, 4> SeenPreds;
    SmallVector<std::unique_ptr<PredTailSummary>, 4> Preds;
    LivePhysRegs UnionOtherExitLive(TRI);
    LiveRegUnits UnionPredTailDefs(TRI);
    SmallSet<MCRegister, 32> UnionForbiddenDefs = GlobalSaveRegs;
    bool AllPredsEligible = true;
    bool AllPredsUncondToJoin = true;

    for (MachineBasicBlock *PredBB : JoinBB->predecessors()) {
      if (!PredBB || PredBB == JoinBB || !SeenPreds.insert(PredBB).second ||
          PredBB->isEHPad() || PredBB->isEHFuncletEntry() ||
          PredBB->isEHScopeEntry() ||
          PredBB->getSectionID() != JoinBB->getSectionID() ||
          (IA64MFI && IA64MFI->getScopeEntryForMBB(*PredBB) !=
                          IA64MFI->getScopeEntryForMBB(*JoinBB))) {
        AllPredsEligible = false;
        break;
      }
      if (MLI && MLI->getLoopFor(PredBB) != JoinLoop) {
        AllPredsEligible = false;
        break;
      }
      Preds.push_back(std::make_unique<PredTailSummary>(TRI));
      PredTailSummary &P = *Preds.back();
      if (!analyzePredTailSummary(*PredBB, TII, TRI, SchedModel, IA64MFI,
                                  GlobalSaveRegs, /*ReservedCallSlots=*/0, P) ||
          P.OpenSlots == 0) {
        AllPredsEligible = false;
        break;
      }
      populateOtherExitLive(*PredBB, *JoinBB, P.Terms, CSRSet, P.OtherExitLive);
      for (MCPhysReg R : P.OtherExitLive)
        UnionOtherExitLive.addReg(R);
      for (const MachineInstr *TMI : P.TailInsts) {
        unsigned TOpc = TMI->getOpcode();
        if (TOpc == IA64::MOV_TO_PR || TOpc == IA64::MOV_TO_PR_ROT ||
            TOpc == IA64::CLRRRB || TOpc == IA64::CLRRRB_PR) {
          unsigned StartP = (TOpc == IA64::MOV_TO_PR) ? IA64::P1 : IA64::P16;
          for (unsigned PR = StartP; PR <= IA64::P63; ++PR)
            UnionPredTailDefs.addReg(PR);
        }
        for (const MachineOperand &MO : TMI->all_defs()) {
          if (MO.isReg() && MO.getReg().isPhysical()) {
            MCRegister R = MO.getReg().asMCReg();
            if (!isConstantHardwiredReg(R))
              UnionPredTailDefs.addReg(R);
          }
        }
      }
      for (MCRegister FR : P.ForbiddenDefs)
        UnionForbiddenDefs.insert(FR);
      if (!(PredBB->succ_size() == 1 && !P.HasReturn && P.Terms.size() <= 1))
        AllPredsUncondToJoin = false;
    }
    if (!AllPredsEligible || Preds.size() < 2)
      continue;

    LivePhysRegs JoinLiveIn(TRI);
    JoinLiveIn.addLiveIns(*JoinBB);
    LivePhysRegs JoinLiveOut(TRI);
    JoinLiveOut.addLiveOuts(*JoinBB);

    // Pre-scan JoinBB's leading scheduling region to avoid hollowing out a
    // compact 1-bundle branch/call block without reducing critical depth.
    SmallVector<const MachineInstr *, 16> JoinLeadInsts;
    const MachineInstr *JoinFirstBrOrCall = nullptr;
    for (const MachineInstr &JMI : *JoinBB) {
      if (JMI.isDebugInstr() || JMI.isKill() || JMI.isImplicitDef() ||
          JMI.isMetaInstruction() || JMI.isTransient())
        continue;
      if (JMI.isCFIInstruction() || JMI.isPosition() || JMI.isEHLabel() ||
          isHardRegionBarrier(JMI) || JMI.getOpcode() == IA64::STOP ||
          JMI.getOpcode() == IA64::STOP_TERM ||
          JMI.getFlag(MachineInstr::FrameSetup) ||
          JMI.getFlag(MachineInstr::FrameDestroy))
        break;
      if (JMI.isBranch() || JMI.isCall() || JMI.isReturn() ||
          JMI.isTerminator()) {
        JoinFirstBrOrCall = &JMI;
        break;
      }
      JoinLeadInsts.push_back(&JMI);
      if (JoinLeadInsts.size() >= 16)
        break;
    }
    unsigned RemainingJoinLeadOps = static_cast<unsigned>(JoinLeadInsts.size());

    auto feedsRealConsumerInJoin = [&](const MachineInstr &CandMI) -> bool {
      SmallVector<MCRegister, 2> CandDefs;
      for (const MachineOperand &MO : CandMI.operands()) {
        if (MO.isReg() && MO.isDef() && !MO.isDead() &&
            MO.getReg().isPhysical()) {
          MCRegister R = MO.getReg().asMCReg();
          if (!isConstantHardwiredReg(R))
            CandDefs.push_back(R);
        }
      }
      if (CandDefs.empty())
        return false;
      if (isMovToNonRetBROpc(CandMI.getOpcode()))
        return true;
      bool SeenCand = false;
      for (const MachineInstr *JMI : JoinLeadInsts) {
        if (JMI == &CandMI) {
          SeenCand = true;
          continue;
        }
        if (!SeenCand)
          continue;
        for (MCRegister DReg : CandDefs) {
          if (JMI->readsRegister(DReg, &TRI))
            return true;
        }
      }
      return false;
    };

    LiveRegUnits SkippedDefs(TRI);
    LiveRegUnits SkippedUses(TRI);
    LiveRegUnits BlockedInJoin(TRI);
    SmallVector<const MachineInstr *, 8> SkippedStores;
    bool SkippedOrderedMem = false;
    bool SkippedTrapBarrier = false;
    unsigned ScannedOps = 0;
    unsigned HoistedFromJoin = 0;
    constexpr unsigned MaxScanWindow = 16;

    auto recordSkipped = [&](const MachineInstr &MI) {
      if (MI.mayStore())
        SkippedStores.push_back(&MI);
      if (MI.hasOrderedMemoryRef() || isOrderedMemoryOp(MI, TII))
        SkippedOrderedMem = true;
      if (MI.mayLoadOrStore() || MI.mayRaiseFPException() ||
          MI.getDesc().isTrap() || isChkSPseudoOpc(MI.getOpcode()) ||
          IA64::getCheckKind(MI.getDesc().TSFlags) != IA64::Check_None)
        SkippedTrapBarrier = true;
      unsigned Opc = MI.getOpcode();
      if (Opc == IA64::MOV_FROM_PR) {
        for (unsigned P = IA64::P1; P <= IA64::P63; ++P) {
          SkippedUses.addReg(P);
          BlockedInJoin.addReg(P);
        }
      } else if (Opc == IA64::MOV_TO_PR || Opc == IA64::MOV_TO_PR_ROT ||
                 Opc == IA64::CLRRRB || Opc == IA64::CLRRRB_PR) {
        unsigned StartP = (Opc == IA64::MOV_TO_PR) ? IA64::P1 : IA64::P16;
        for (unsigned P = StartP; P <= IA64::P63; ++P) {
          SkippedDefs.addReg(P);
          SkippedUses.addReg(P);
          BlockedInJoin.addReg(P);
        }
      }
      for (const MachineOperand &MO : MI.operands()) {
        if (MO.isReg() && MO.getReg().isPhysical()) {
          MCRegister R = MO.getReg().asMCReg();
          if (isConstantHardwiredReg(R))
            continue;
          BlockedInJoin.addReg(R);
          if (MO.isDef())
            SkippedDefs.addReg(R);
          if (MO.readsReg())
            SkippedUses.addReg(R);
        } else if (MO.isRegMask()) {
          for (unsigned R = IA64::R2; R <= IA64::R127; ++R)
            if (MO.clobbersPhysReg(R)) {
              SkippedDefs.addReg(R);
              BlockedInJoin.addReg(R);
            }
          for (unsigned F = IA64::F2; F <= IA64::F127; ++F)
            if (MO.clobbersPhysReg(F)) {
              SkippedDefs.addReg(F);
              BlockedInJoin.addReg(F);
            }
          for (unsigned P = IA64::P1; P <= IA64::P63; ++P)
            if (MO.clobbersPhysReg(P)) {
              SkippedDefs.addReg(P);
              BlockedInJoin.addReg(P);
            }
          for (unsigned B = IA64::B0; B <= IA64::B7; ++B)
            if (MO.clobbersPhysReg(B)) {
              SkippedDefs.addReg(B);
              BlockedInJoin.addReg(B);
            }
        }
      }
    };

    for (auto It = JoinBB->begin(), End = JoinBB->end();
         It != End && ScannedOps < MaxScanWindow &&
         HoistedFromJoin < JoinBlockHoistMaxOps;) {
      auto CurIt = It++;
      MachineInstr &MI = *CurIt;

      if (MI.isDebugInstr() || MI.isKill())
        continue;
      if (MI.isImplicitDef()) {
        if (MI.getNumOperands() >= 1 && MI.getOperand(0).isReg() &&
            MI.getOperand(0).getReg().isPhysical()) {
          MCRegister R = MI.getOperand(0).getReg().asMCReg();
          SkippedDefs.addReg(R);
          BlockedInJoin.addReg(R);
        }
        continue;
      }
      if (MI.isCFIInstruction() || MI.isPosition() || MI.isEHLabel() ||
          isHardRegionBarrier(MI) || MI.getOpcode() == IA64::STOP ||
          MI.getOpcode() == IA64::STOP_TERM || MI.isBranch() || MI.isCall() ||
          MI.isReturn() || MI.isTerminator() ||
          MI.getFlag(MachineInstr::FrameSetup) ||
          MI.getFlag(MachineInstr::FrameDestroy))
        break;
      if (MI.isMetaInstruction() || MI.isTransient())
        continue;

      ++ScannedOps;

      const unsigned SlotCost = getPostRAHoistSlotCost(MI);
      // Verify every predecessor has open slots in its existing cycles.
      bool AnyPredFull = false;
      bool AllHaveSlots = true;
      unsigned PredsWithNopRoom = 0;
      for (const std::unique_ptr<PredTailSummary> &PPtr : Preds) {
        const PredTailSummary &P = *PPtr;
        if (P.OpenSlots == 0) {
          AnyPredFull = true;
          break;
        }
        if (P.OpenSlots < SlotCost)
          AllHaveSlots = false;
        if ((P.PredSlotCost % 3U) != 0U)
          ++PredsWithNopRoom;
      }
      if (AnyPredFull)
        break;
      if (!AllHaveSlots) {
        recordSkipped(MI);
        continue;
      }

      // For 3-pred joins, require at least 2 predecessors to absorb MI into
      // existing NOP slots (keeping .text tight while eliminating cycles).
      if (Preds.size() >= 3 && PredsWithNopRoom < 2) {
        recordSkipped(MI);
        continue;
      }

      if (JoinFirstBrOrCall && RemainingJoinLeadOps <= 2 &&
          !feedsRealConsumerInJoin(MI)) {
        recordSkipped(MI);
        continue;
      }

      // Check RAW against skipped ops in JoinBB and verify every non-undef
      // source register is live-in to JoinBB.
      bool UsesBlocked = false;
      for (const MachineOperand &MO : MI.operands()) {
        if (!MO.isReg() || !MO.readsReg() || !MO.getReg().isPhysical())
          continue;
        MCRegister R = MO.getReg().asMCReg();
        if (isConstantHardwiredReg(R))
          continue;
        if (!SkippedDefs.available(R) ||
            (!MO.isUndef() && !MRI.isReserved(R) && !JoinLiveIn.contains(R))) {
          UsesBlocked = true;
          break;
        }
      }
      if (UsesBlocked) {
        recordSkipped(MI);
        continue;
      }

      // Validate MI safety, load aliasing, and source readiness independently
      // against EVERY predecessor Pi before checking def conflicts.
      SmallVector<unsigned, 3> PerPredReadEst(Preds.size(), 0);
      SmallVector<unsigned, 3> PerPredEstCyc(Preds.size(), 0);
      SmallVector<MCRegister, 2> AllDefRegs;
      bool HasDeadDef = false;
      bool AnyDefBlockedInJoin = false;
      for (const MachineOperand &MO : MI.operands()) {
        if (!MO.isReg() || !MO.isDef() || !MO.getReg().isPhysical())
          continue;
        MCRegister R = MO.getReg().asMCReg();
        if (isConstantHardwiredReg(R))
          continue;
        AllDefRegs.push_back(R);
        if (MO.isDead())
          HasDeadDef = true;
        if (!SkippedDefs.available(R) || !SkippedUses.available(R))
          AnyDefBlockedInJoin = true;
      }

      bool AllPredsSafe = true;
      bool AnyPredDefConflict = AnyDefBlockedInJoin;
      for (unsigned PI = 0, PE = static_cast<unsigned>(Preds.size()); PI < PE;
           ++PI) {
        const PredTailSummary &P = *Preds[PI];
        bool IsSafeLoad = false;
        bool IsInvariantLoad = false;
        if (!isSpeculativelySafePostRAHoistOp(
                MI, TII, MRI, MFI, P.ForbiddenDefs, P.ProvenNonNaTGRs,
                P.ProvenConstGPBase, P.ProvenConstStackBase,
                EnableCrossBranchSafeLoads, EnableCrossBranchHoistLdS,
                /*AllowNonSpecLoads=*/AllPredsUncondToJoin &&
                    !SkippedTrapBarrier,
                /*PredTailAllowsStackLoad=*/!P.TailHasFrameSetup &&
                    !P.TailModifiesR12,
                HasAnyControlSpecGR, HasAnyControlSpecFP, IsSafeLoad,
                IsInvariantLoad)) {
          AllPredsSafe = false;
          break;
        }

        if (IsSafeLoad && !IsInvariantLoad) {
          if (SkippedOrderedMem || P.TailHasOrderedMem) {
            AllPredsSafe = false;
            break;
          }
          for (const MachineInstr *St : SkippedStores) {
            if (MI.mayAlias(BatchAA, *St, /*UseTBAA=*/true)) {
              AllPredsSafe = false;
              break;
            }
          }
          if (!AllPredsSafe)
            break;
          for (const MachineInstr *St : P.TailStores) {
            if (MI.mayAlias(BatchAA, *St, /*UseTBAA=*/true)) {
              AllPredsSafe = false;
              break;
            }
          }
          if (!AllPredsSafe)
            break;
        }

        unsigned ReadEst = 0;
        for (const MachineOperand &MO : MI.operands()) {
          if (!MO.isReg() || !MO.readsReg() || !MO.getReg().isPhysical())
            continue;
          MCRegister R = MO.getReg().asMCReg();
          if (isConstantHardwiredReg(R))
            continue;
          for (MCRegUnit U : TRI.regunits(R))
            ReadEst = std::max(ReadEst, P.RegAvailCycle.lookup(U));
        }
        if (ReadEst > P.EffectiveCritCycle ||
            !P.hasSuffixSlotRoom(ReadEst, SlotCost)) {
          AllPredsSafe = false;
          break;
        }
        PerPredReadEst[PI] = ReadEst;

        unsigned EstCyc = ReadEst;
        for (MCRegister R : AllDefRegs) {
          if (P.OtherExitLive.contains(R))
            AnyPredDefConflict = true;
          for (MCRegUnit U : TRI.regunits(R)) {
            if (auto DIt = P.RegLastDefCycle.find(U);
                DIt != P.RegLastDefCycle.end())
              EstCyc = std::max(EstCyc, DIt->second + 1U);
          }
        }
        if (EstCyc > P.EffectiveCritCycle ||
            !P.hasSuffixSlotRoom(EstCyc, SlotCost))
          AnyPredDefConflict = true;
        PerPredEstCyc[PI] = EstCyc;
      }

      if (!AllPredsSafe) {
        recordSkipped(MI);
        continue;
      }

      // If blocked solely by a renamable block-local GR / FR / PR def conflict
      // across predecessors, try renaming in JoinBB to a free volatile scratch
      // register disjoint from ALL predecessors' OtherExitLive & TailDefs.
      bool DidScratchRename = false;
      if (AnyPredDefConflict) {
        if (AllDefRegs.size() == 1 && !HasDeadDef &&
            (isRenamableLocalGR(AllDefRegs[0]) ||
             (EnableCrossBranchPRRename &&
              isRenamableLocalFR(AllDefRegs[0], AllowHighFRRename))) &&
            SkippedDefs.available(AllDefRegs[0])) {
          MCRegister Renamed = tryRenameLocalScratchDefForHoist(
              *JoinBB, CurIt, AllDefRegs[0], AllowHighFRRename, TII, TRI, MRI,
              UnionOtherExitLive, JoinLiveIn, JoinLiveOut, BlockedInJoin,
              UnionPredTailDefs, UnionForbiddenDefs);
          if (Renamed.isValid()) {
            AllDefRegs[0] = Renamed;
            AnyPredDefConflict = false;
            PerPredEstCyc = PerPredReadEst;
            DidScratchRename = true;
          }
        } else if (!AllDefRegs.empty() && AllDefRegs.size() <= 2 &&
                   isRenamableLocalPR(AllDefRegs[0])) {
          if (tryRenameLocalScratchPRsForHoist(
                  *JoinBB, CurIt, AllDefRegs, TII, TRI, MRI,
                  UnionOtherExitLive, JoinLiveIn, JoinLiveOut, BlockedInJoin,
                  UnionPredTailDefs, SkippedDefs, UnionForbiddenDefs)) {
            AnyPredDefConflict = false;
            PerPredEstCyc = PerPredReadEst;
            DidScratchRename = true;
          }
        }
      }

      if (AnyPredDefConflict) {
        recordSkipped(MI);
        continue;
      }

      // Commit compensation-clone hoist: clone MI into every predecessor Pi
      // right before Pi.InsertBefore and remove MI from JoinBB.
      for (unsigned PI = 0, PE = static_cast<unsigned>(Preds.size()); PI < PE;
           ++PI) {
        PredTailSummary &P = *Preds[PI];
        MachineInstr *Clone = MF.CloneMachineInstr(&MI);
        for (MachineOperand &MO : Clone->operands()) {
          if (MO.isReg() && MO.isUse())
            MO.setIsKill(false);
        }
        P.BB->insert(P.InsertBefore, Clone);
        recordPredTailOpTiming(P, *Clone, PerPredEstCyc[PI],
                               /*IsBranchTerm=*/false, TRI, SchedModel);
        updatePredProvenBaseRegs(P, *Clone);
        P.OpenSlots -= SlotCost;
        ModifiedMBBs.insert(P.BB);
      }

      JoinBB->remove(&MI);
      updateSuccLiveInsAfterHoist(*JoinBB, MI, TRI, MRI);
      llvm::erase(JoinLeadInsts, &MI);
      MF.deleteMachineInstr(&MI);
      JoinLiveIn.clear();
      JoinLiveIn.addLiveIns(*JoinBB);
      for (MCRegister DReg : AllDefRegs) {
        BlockedInJoin.addReg(DReg);
        UnionPredTailDefs.addReg(DReg);
      }
      if (RemainingJoinLeadOps > 0)
        --RemainingJoinLeadOps;

      ++HoistedFromJoin;
      ++NumJoinBlockCompHoists;
      if (DidScratchRename)
        ++NumCrossBranchScratchRenames;
      ModifiedMBBs.insert(JoinBB);
      AnyChanged = true;
    }
  }

  for (MachineBasicBlock *MBB : ModifiedMBBs)
    fixupKillsPredicatedSafe(*MBB, MRI, TRI);

  return AnyChanged;
}

bool IA64VLIWBundlerScheduler::coIssueFallthroughCalls(
    DenseMap<MachineBasicBlock *, CoIssuedCallRecord> &CoIssuedCalls) {
  if (OptNone || !EnablePostRABranchCallCoIssue || !MRI.tracksLiveness() ||
      MF.size() < 2)
    return false;

  bool Changed = false;
  SmallPtrSet<MachineBasicBlock *, 32> ModifiedMBBs;

  for (MachineBasicBlock &PredBB : MF) {
    if (PredBB.empty() || PredBB.succ_empty() || PredBB.hasEHPadSuccessor())
      continue;

    SmallVector<MachineInstr *, 4> Terms;
    MachineBasicBlock::iterator InsertBefore;
    bool HasUncondBr = false;
    bool HasReturn = false;
    if (!collectTrailingTerminators(PredBB, Terms, InsertBefore, HasUncondBr,
                                    HasReturn))
      continue;

    // Pattern 1: 1..(MaxB - 1) conditional terminators + layout fallthrough
    //   `(p) br.cond Target` / `(p) br.ret` + `FallBB: br.call` ->
    //   `{ .mbb ...; (p) br.cond Target; br.call ;; }`
    // Pattern 2: `(p) br.cond FallBB; br.cond OtherBB` + `FallBB: br.call` ->
    //   `{ .mbb ...; (p) br.call; br.cond OtherBB ;; }`
    if (Terms.empty())
      continue;

    // Locate layout fallthrough successor FallBB.
    auto NextIt = std::next(PredBB.getIterator());
    if (NextIt == MF.end())
      continue;
    MachineBasicBlock &FallBB = *NextIt;
    if (!PredBB.isSuccessor(&FallBB) || FallBB.pred_size() != 1 ||
        FallBB.empty() || FallBB.isEHPad() || FallBB.isEHFuncletEntry() ||
        FallBB.isEHScopeEntry() || FallBB.hasAddressTaken() ||
        FallBB.isInlineAsmBrIndirectTarget() || FallBB.isBeginSection() ||
        FallBB.hasEHPadSuccessor() ||
        FallBB.getSectionID() != PredBB.getSectionID() ||
        FallBB.getAlignment() > Align(16))
      continue;

    bool IsPattern1 = (!HasUncondBr && Terms.size() < Limits.MaxB);
    bool IsPattern2 = false;
    if (IsPattern1) {
      // Ensure no conditional branch in Terms targets FallBB itself (taking it
      // would skip FallBB's br.call).
      for (const MachineInstr *TMI : Terms) {
        if (TMI->isBranch() && TMI->getNumOperands() >= 1 &&
            TMI->getOperand(0).isMBB() &&
            TMI->getOperand(0).getMBB() == &FallBB) {
          IsPattern1 = false;
          break;
        }
      }
    } else if (HasUncondBr && Terms.size() == 2 && Terms[0]->isBranch() &&
               extractInstQP(*Terms[0]) != IA64::P0 &&
               Terms[0]->getNumOperands() >= 1 &&
               Terms[0]->getOperand(0).isMBB() &&
               Terms[0]->getOperand(0).getMBB() == &FallBB &&
               Terms[1]->isBranch() && extractInstQP(*Terms[1]) == IA64::P0 &&
               Terms[1]->getNumOperands() >= 1 &&
               Terms[1]->getOperand(0).isMBB() &&
               Terms[1]->getOperand(0).getMBB() != &FallBB) {
      IsPattern2 = true;
    }
    if (!IsPattern1 && !IsPattern2)
      continue;

    // Ensure PredBB's final region contains no FrameSetup call or FrameDestroy,
    // and (for Pattern 2 full-rollback idempotency) no metas, STOP pseudos,
    // bundles, or inline asm in PredBB.
    bool PredTailUnsafe = false;
    for (auto Back = InsertBefore; Back != PredBB.begin();) {
      --Back;
      const MachineInstr &MI = *Back;
      if (isTransparentMeta(MI))
        continue;
      if (MI.getFlag(MachineInstr::FrameSetup) && MI.isCall()) {
        PredTailUnsafe = true;
        break;
      }
      if (isHardRegionBarrier(MI) || MI.getOpcode() == IA64::STOP ||
          MI.getOpcode() == IA64::STOP_TERM ||
          (MI.isCall() && !MI.isTerminator()))
        break;
      if (MI.getFlag(MachineInstr::FrameDestroy)) {
        PredTailUnsafe = true;
        break;
      }
    }
    if (!PredTailUnsafe && IsPattern2) {
      for (const MachineInstr &MI : PredBB) {
        if (isTransparentMeta(MI) ||
            MI.getOpcode() == IA64::STOP || MI.getOpcode() == IA64::STOP_TERM ||
            MI.isBundle() || MI.isInlineAsm()) {
          PredTailUnsafe = true;
          break;
        }
      }
    }
    if (PredTailUnsafe)
      continue;

    // Inspect FallBB's first non-debug, non-kill instruction: must be an
    // unpredicated UnitB br.call with no preceding meta/EH/barrier ops.
    MachineInstr *CallMI = nullptr;
    for (MachineInstr &MI : FallBB) {
      if (MI.isDebugInstr() || MI.isKill())
        continue;
      if (MI.isMetaInstruction() || isHardRegionBarrier(MI) ||
          MI.getOpcode() == IA64::STOP || MI.getOpcode() == IA64::STOP_TERM)
        break;
      const uint64_t TS = MI.getDesc().TSFlags;
      if (MI.isCall() && !MI.isReturn() && !MI.isTerminator() &&
          !MI.isPseudo() && IA64::getUnitKind(TS) == IA64::UnitB &&
          extractInstQP(MI) == IA64::P0 &&
          !MI.getFlag(MachineInstr::FrameSetup) &&
          !MI.getFlag(MachineInstr::FrameDestroy) && !IA64::isPlaceFirst(TS) &&
          (TS & IA64::TSFlagsPlaceStopBefore) == 0 &&
          (!IsPattern2 || (IA64::isPredicableTS(TS) &&
                           MI.findFirstPredOperandIdx() >= 0)))
        CallMI = &MI;
      break;
    }
    if (!CallMI)
      continue;

    // Verify MachineVerifier live-out invariant on all alternate successors:
    // non-allocatable, non-reserved live-ins of AltSucc must not be clobbered
    // by CallMI's RegMask or defs.
    bool AltSuccClobbered = false;
    for (const MachineBasicBlock *AltSucc : PredBB.successors()) {
      if (AltSucc == &FallBB)
        continue;
      for (const auto &LI : AltSucc->liveins()) {
        MCRegister R = LI.PhysReg;
        if (MRI.isReserved(R))
          continue;
        bool HasAliases = MCRegAliasIterator(R, &TRI, false).isValid();
        bool IsAlloc = MRI.isAllocatable(R);
        if (!HasAliases && !IsAlloc && CallMI->modifiesRegister(R, &TRI)) {
          AltSuccClobbered = true;
          break;
        }
      }
      if (AltSuccClobbered)
        break;
    }
    if (AltSuccClobbered)
      continue;

    // Record original FallBB live-ins so Phase 1 can roll back cleanly if
    // CallMI fails to pack into the same final bundle as PredBB's terminator.
    CoIssuedCallRecord Rec;
    Rec.FallBB = &FallBB;
    Rec.CallMI = CallMI;
    for (const auto &LI : FallBB.liveins())
      Rec.OrigFallLiveIns.push_back(LI);

    if (IsPattern1) {
      // Splice CallMI to the end of PredBB immediately after its conditional
      // terminator(s) so scheduleRegion packs `(p) br.cond | br.call` (or
      // `(p) br.ret | br.call`) into a single .mbb / .bbb cycle!
      PredBB.splice(PredBB.end(), &FallBB, CallMI->getIterator());
    } else {
      // Pattern 2: replace `(p) br.cond FallBB` with `(p) br.call` directly
      // before `br.cond OtherBB` so both pack into `{ .mbb ...; (p) br.call;
      // br.cond OtherBB ;; }`.
      MCRegister QP = extractInstQP(*Terms[0]);
      int PIdx = CallMI->findFirstPredOperandIdx();
      CallMI->getOperand(PIdx).setReg(QP);
      CallMI->getOperand(PIdx).setIsKill(false);
      CallMI->getOperand(PIdx).setIsUndef(false);
      Rec.ReplacedCondBr = Terms[0];
      Rec.PairedTermBr = Terms[1];
      for (MachineInstr &PMI : PredBB) {
        unsigned Opc = PMI.getOpcode();
        if (Opc == IA64::PSEUDO_CHK_S_GR ||
            Opc == IA64::PSEUDO_CHK_S_CHAIN_IMM_GR ||
            Opc == IA64::PSEUDO_CHK_S_CHAIN_REG_GR)
          Rec.OrigPredChkSOpcs.push_back({&PMI, Opc});
      }
      Pattern2CoIssueCalls.insert(CallMI);
      PredBB.splice(Terms[1]->getIterator(), &FallBB, CallMI->getIterator());
      PredBB.remove(Terms[0]);
    }
    CoIssuedCalls[&PredBB] = std::move(Rec);
    updateSuccLiveInsAfterHoist(FallBB, *CallMI, TRI, MRI);
    ModifiedMBBs.insert(&PredBB);
    ModifiedMBBs.insert(&FallBB);
    Changed = true;
  }

  for (MachineBasicBlock *MBB : ModifiedMBBs)
    fixupKillsPredicatedSafe(*MBB, MRI, TRI);

  return Changed;
}

bool IA64VLIWBundlerScheduler::run() {
  bool Changed = false;
  std::optional<BatchAAResults> BatchAA;
  if (AA)
    BatchAA.emplace(*AA);
  BatchAAResults *BAAPtr = BatchAA ? &*BatchAA : nullptr;

  DenseMap<MachineBasicBlock *, MBBScheduleState> MBBStates;

  // Normalize post-call GP restores across invoke EH_LABELs:
  // IA64ExpandPseudo expands invoke calls in-place to `br.call; mov r1 = rSave`
  // immediately before the invoke's closing `EH_LABEL`. Since `br.call` ends
  // its 128-bit bundle (`b0 = BundleIP + 16`) and `mov r1 = rSave` is a pure
  // non-trapping register copy executed only on normal return, hoisting the
  // closing `EH_LABEL` right after `br.call` (before `mov r1 = rSave`) keeps
  // `[L_begin, L_end)` exact around `br.call` while letting `mov r1 = rSave`
  // pack into the following instructions instead of a 1-op 2-NOP bundle.
  if (!OptNone) {
    for (MachineBasicBlock &MBB : MF) {
      for (auto It = MBB.begin(), End = MBB.end(); It != End;) {
        MachineInstr &CallMI = *It++;
        if (!CallMI.isCall() || CallMI.isReturn())
          continue;
        auto GPIt = It;
        while (GPIt != End && isTransparentMeta(*GPIt))
          ++GPIt;
        if (GPIt == End || !isPostCallGPRestore(*GPIt))
          continue;
        auto AfterGP = std::next(GPIt);
        while (AfterGP != End && isTransparentMeta(*AfterGP))
          ++AfterGP;
        if (AfterGP == End || !AfterGP->isEHLabel())
          continue;
        // Move contiguous EH_LABEL(s) immediately before the GP restore.
        auto EHIt = AfterGP;
        while (EHIt != End && EHIt->isEHLabel()) {
          auto NextEH = std::next(EHIt);
          MBB.splice(GPIt, &MBB, EHIt);
          Changed = true;
          EHIt = NextEH;
        }
        It = EHIt;
      }
    }
  }

  // Scan MF once for any control-speculative loads, inline asm, or body
  // whole-PR moves (e.g. llvm.ia64.getreg/setreg(768)) so complement-predicate,
  // parallel-compare pre-init, and epilogue restore safety checks are exact.
  bool HasAnyControlSpecGR = false;
  bool HasAnyControlSpecFP = false;
  bool HasAnyInlineAsm = false;
  bool HasBodyWholePROp = false;
  if (!OptNone) {
    for (const MachineBasicBlock &MBB : MF) {
      for (const MachineInstr &MI : MBB) {
        if (MI.isInlineAsm()) {
          HasAnyInlineAsm = true;
          HasAnyControlSpecGR = true;
          HasAnyControlSpecFP = true;
          HasBodyWholePROp = true;
          break;
        }
        if (!MI.getFlag(MachineInstr::FrameSetup) &&
            !MI.getFlag(MachineInstr::FrameDestroy)) {
          unsigned Opc = MI.getOpcode();
          if (Opc == IA64::MOV_FROM_PR || Opc == IA64::MOV_TO_PR ||
              Opc == IA64::MOV_TO_PR_ROT || Opc == IA64::CLRRRB ||
              Opc == IA64::CLRRRB_PR || Opc == IA64::RFI)
            HasBodyWholePROp = true;
        }
        const uint64_t TS = MI.getDesc().TSFlags;
        auto SK = IA64::getSpecKind(TS);
        if (SK == IA64::Spec_Control || SK == IA64::Spec_ControlData) {
          if (IA64::isFP(TS) || isFPLoadInstr(MI))
            HasAnyControlSpecFP = true;
          else
            HasAnyControlSpecGR = true;
        }
      }
      if (HasAnyInlineAsm && HasBodyWholePROp && HasAnyControlSpecGR &&
          HasAnyControlSpecFP)
        break;
    }
  }

  // Phase 0: Pre-scheduling post-RA global optimizations (all preserving exact
  // physical-register liveness and kill flags):
  //   0a. Dead-path de-predication across all MBBs (unlocks unpredicated ops
  //       for cross-branch hoisting).
  //   0b. Empty fallthrough unconditional-branch trampoline folding, zero-frame
  //       leaf return folding (`(p) br.cond LeafRetBB` -> `(p) br.ret b0`),
  //       epilogue I0-only restore pre-hoisting (`mov.ret b0`, `mov pr`,
  //       `mov.i ar.pfs`), and tiny shared return epilogue tail-duplication.
  //   0c. Bottom-up post-RA cross-branch wavefront hoisting (expanding 1-bundle
  //       branch cycles into 4..6-op 2-bundle branch cycles with zero added
  //       branch latency, including on-demand scratch GR/FR/PR anti-dep
  //       renaming and safe ld.s / unconditional-edge load hoisting).
  //   0d. Multi-predecessor join-block all-predecessor compensation hoisting.
  //   0e. Per-MBB local scratch GR/FR anti-dep renaming and parallel compare
  //       pre-initialization (runs on standard MIR before call co-issue).
  //   0f. Fallthrough br.call co-issue with conditional `(p) br.cond` /
  //       `(p) br.ret` into a single `.mbb` / `.bbb` branch cycle.
  DenseMap<MachineBasicBlock *, CoIssuedCallRecord> CoIssuedCalls;
  const bool AllowHighFRRename = !OptNone && canRenameIA64HighFRs(MF, STI);
  if (!OptNone) {
    const IA64MachineFunctionInfo *IA64MFI =
        MF.getInfo<IA64MachineFunctionInfo>();
    const SmallSet<MCRegister, 32> GlobalSaveRegs =
        collectGlobalSaveRegs(IA64MFI);
    DenseMap<const MachineBasicBlock *, GRNaTMask> EntryGRNaTStorage;
    const DenseMap<const MachineBasicBlock *, GRNaTMask> *EntryGRNaT = nullptr;
    if (HasAnyControlSpecGR && !HasAnyInlineAsm) {
      EntryGRNaTStorage = computeGRNaTEntryMasks(MF);
      EntryGRNaT = &EntryGRNaTStorage;
    }
    for (MachineBasicBlock &MBB : MF) {
      if (depredicateDeadPathALU(MBB, TII, TRI, MRI, IA64MFI, GlobalSaveRegs,
                                 EntryGRNaT, HasAnyControlSpecGR,
                                 HasAnyControlSpecFP)) {
        fixupKillsPredicatedSafe(MBB, MRI, TRI);
        Changed = true;
      }
    }

    if (foldEmptyBranchTrampolines())
      Changed = true;

    if (foldLeafReturns())
      Changed = true;

    if (preHoistEpilogueRestores(HasAnyInlineAsm, HasBodyWholePROp))
      Changed = true;

    if (tailDuplicateTinyJumpTargets())
      Changed = true;

    if (tailDuplicateTinyEpilogues()) {
      Changed = true;
      // Newly tail-duplicated single-predecessor epilogues (e.g. from a shared
      // epilogue whose other predecessors blocked Pass 1) can now pre-hoist
      // their `mov.ret b0` / `mov pr` directly into their predecessor.
      if (preHoistEpilogueRestores(HasAnyInlineAsm, HasBodyWholePROp))
        Changed = true;
    }

    if (hoistAcrossBranchesGlobal(BAAPtr, HasAnyControlSpecGR,
                                  HasAnyControlSpecFP, AllowHighFRRename))
      Changed = true;

    if (hoistJoinBlocksAllPreds(BAAPtr, HasAnyControlSpecGR,
                                HasAnyControlSpecFP, AllowHighFRRename))
      Changed = true;

    // Fold fallthrough branch trampolines and leaf returns newly emptied by
    // cross-branch and join-block hoisting into multi-way .mbb/.bbb cycles.
    if (foldEmptyBranchTrampolines())
      Changed = true;
    if (foldLeafReturns())
      Changed = true;

    for (MachineBasicBlock &MBB : MF) {
      bool LocalChanged =
          renameIA64LocalScratchRegs(MBB, TII, TRI, MRI, AllowHighFRRename);
      LocalChanged |=
          promoteParallelCompareInits(MBB, TII, TRI, MRI, HasAnyControlSpecGR);
      if (LocalChanged) {
        fixupKillsPredicatedSafe(MBB, MRI, TRI);
        Changed = true;
      }
    }

    if (coIssueFallthroughCalls(CoIssuedCalls))
      Changed = true;

    // Recompute exact flow-sensitive GR NaT masks after CFG/hoist mutations so
    // early-exit branch inversion proves non-NaT compare inputs precisely.
    if (HasAnyControlSpecGR && !HasAnyInlineAsm) {
      EntryGRNaTStorage = computeGRNaTEntryMasks(MF);
      EntryGRNaT = &EntryGRNaTStorage;
    }

    // Fold fallthrough early-exit `br.cloop` latches and invert jump-over-exit
    // branches targeting single-pred `br.cloop`/branch blocks into `.mbb`/`.bbb`.
    if (foldEarlyExitBranchAndCountedLoops(CoIssuedCalls, EntryGRNaT,
                                           HasAnyControlSpecGR,
                                           HasAnyControlSpecFP))
      Changed = true;
  }

  // Phase 1: Per-MBB cycle scheduling, multi-way branch packing, and
  // intra-region mid-bundle stop fusion (leaving bundles unfinalized so
  // cross-block predecessor NOP-slot filling can hoist cleanly).
  auto scheduleSingleMBB = [&](MachineBasicBlock &MBB) {
    MachinePredicateGraph MPG;
    if (!OptNone)
      MPG.build(MBB, TII, TRI);

    IA64MCChecker Checker;
    Checker.setItanium1(STI.isItanium1());

    SmallVector<MachineInstr *, 32> RegionInsts;
    SmallVector<PendingMeta, 8> RegionMetas;
    MBBScheduleState &State = MBBStates[&MBB];

    bool PrevWasFrameSetup = false;
    bool RegionHasFrameSetup = false;
    bool RegionHasFrameSetupCall = false;
    PrologueCarryOver CarryOver;

    auto flushRegion = [&](MachineBasicBlock::instr_iterator RunEnd,
                           bool FollowedByBody = false) {
      if (RegionInsts.empty()) {
        RegionMetas.clear();
        RegionHasFrameSetup = false;
        RegionHasFrameSetupCall = false;
        if (!FollowedByBody && CarryOver.Active) {
          CarryOver.Active = false;
          Checker.resetGroup();
        }
        return;
      }
      // At -O1+, interleave non-chkstk FrameSetup prologue ops with entry body
      // ops in a single scheduling region (SCRA unwind records exact per-slot
      // `when` offsets). Keep -O0/optnone and Windows `__chkstk` prologue
      // prefixes strictly isolated in program order.
      bool PreserveOrder = OptNone || RegionHasFrameSetupCall;
      bool IsIsolatedFrameSetup = RegionHasFrameSetup && PreserveOrder;
      bool Reordered = scheduleRegion(
          MBB, RegionInsts, RegionMetas, RunEnd, PreserveOrder,
          IsIsolatedFrameSetup, FollowedByBody, CarryOver, MPG, Checker, BAAPtr,
          State);
      RegionHasFrameSetup = false;
      RegionHasFrameSetupCall = false;
      State.AnyReordered |= Reordered;
      State.HasTrailingBarrier = false;
      Changed = true;
    };

    for (auto It = MBB.begin(), End = MBB.end(); It != End;) {
      MachineInstr &MI = *It++;

      if (MI.getOpcode() == IA64::STOP || MI.getOpcode() == IA64::STOP_TERM) {
        flushRegion(MI.getIterator());
        MI.eraseFromParent();
        Checker.resetGroup();
        Changed = true;
        continue;
      }

      if (isTransparentMeta(MI)) {
        if (!RegionInsts.empty())
          RegionMetas.push_back(
              {&MI, RegionInsts.back(), nullptr,
               static_cast<unsigned>(RegionInsts.size())});
        else if (State.Bundles.empty() && !MI.isDebugInstr())
          State.HasLeadingBarrier = true;
        continue;
      }

      if (isHardRegionBarrier(MI)) {
        flushRegion(MI.getIterator());
        if (State.Bundles.empty()) {
          if (MI.isEHLabel() && !MBB.isEHPad())
            State.HasLeadingEHLabel = true;
          else
            State.HasLeadingBarrier = true;
        }
        State.HasTrailingBarrier = true;
        // Reset both group and predicate-relation state across inline asm,
        // labels, and pre-bundled packets to match IA64AsmParser / llvm-ias.
        Checker.resetAll();
        continue;
      }

      const uint64_t TS = MI.getDesc().TSFlags;
      IA64::UnitKind Unit = IA64::getUnitKind(TS);
      if (Unit == IA64::UnitNone || Unit == IA64::UnitL) {
        // Non-slot pseudo (e.g., CLEANUPRET / CATCHRET): flush and reset all.
        flushRegion(MI.getIterator());
        if (State.Bundles.empty())
          State.HasLeadingBarrier = true;
        State.HasTrailingBarrier = true;
        Checker.resetAll();
        continue;
      }

      // At -O0/optnone, keep FrameSetup prologues isolated from body ops. At
      // -O1+, allow entry FrameSetup ops to interleave with the immediately
      // following body ops (flushing only if FrameSetup ever reappears after
      // body ops; Windows `__chkstk` calls flush automatically below).
      const bool CurIsFrameSetup = MI.getFlag(MachineInstr::FrameSetup);
      if (!RegionInsts.empty() && PrevWasFrameSetup != CurIsFrameSetup &&
          (OptNone || (!PrevWasFrameSetup && CurIsFrameSetup)))
        flushRegion(MI.getIterator(),
                    /*FollowedByBody=*/PrevWasFrameSetup && !CurIsFrameSetup);
      PrevWasFrameSetup = CurIsFrameSetup;

      // Enforce compile-time region size cap cleanly.
      if (RegionInsts.size() >= MaxRegionInsts)
        flushRegion(MI.getIterator());

      for (auto ItM = RegionMetas.rbegin(), EndM = RegionMetas.rend();
           ItM != EndM && ItM->NextMI == nullptr; ++ItM)
        ItM->NextMI = &MI;

      RegionInsts.push_back(&MI);
      if (CurIsFrameSetup) {
        RegionHasFrameSetup = true;
        if (MI.isCall())
          RegionHasFrameSetupCall = true;
      }

      // Keep consecutive terminators in the same scheduling region so up to 3
      // branches pack into .mbb/.bbb! Flush after a non-terminator call unless
      // the next real instruction is either a mutually-exclusive predicated
      // call (up to MaxB) or a trailing branch paired with a predicated call.
      if (MI.isCall() && !MI.isTerminator()) {
        bool NextIsPackableWithCall = false;
        if (!OptNone) {
          for (auto Look = It; Look != End; ++Look) {
            if (isTransparentMeta(*Look))
              continue;
            if (Look->isCall() && !Look->isTerminator()) {
              unsigned CallRunLen = 0;
              bool DisjointFromAll = true;
              for (auto RIt = RegionInsts.rbegin(), REnd = RegionInsts.rend();
                   RIt != REnd; ++RIt) {
                if (!(*RIt)->isCall() || (*RIt)->isTerminator())
                  break;
                ++CallRunLen;
                if (!MPG.areInstsDisjoint(**RIt, *Look)) {
                  DisjointFromAll = false;
                  break;
                }
              }
              if (DisjointFromAll && CallRunLen < Limits.MaxB)
                NextIsPackableWithCall = true;
            } else if (Pattern2CoIssueCalls.contains(&MI) &&
                       extractInstQP(MI) != IA64::P0 && Look->isBranch() &&
                       Look->isTerminator() &&
                       IA64::getUnitKind(Look->getDesc().TSFlags) ==
                           IA64::UnitB) {
              NextIsPackableWithCall = true;
            }
            break;
          }
        }
        if (!NextIsPackableWithCall)
          flushRegion(It.getInstrIterator());
      } else if (OptNone && isRegionTerminatingOp(MI)) {
        flushRegion(It.getInstrIterator());
      }
    }

    flushRegion(MBB.instr_end());
  };

  for (MachineBasicBlock &MBB : MF) {
    scheduleSingleMBB(MBB);

    // Transactional commit / rollback guard for co-issued fallthrough br.call:
    //   - Pattern 1 (`(p) br.cond | br.call`): CallMI must pack into the SAME
    //     final terminator bundle (`State.Bundles.back().HasTerminator`).
    //   - Pattern 2 (`(p) br.call | br.cond OtherBB`): CallMI and PairedTermBr
    //     must pack into the SAME final bundle (so CallMI returns directly to
    //     FallBB instead of landing on PairedTermBr!).
    if (auto CIt = CoIssuedCalls.find(&MBB); CIt != CoIssuedCalls.end()) {
      CoIssuedCallRecord &Rec = CIt->second;
      MBBScheduleState &State = MBBStates[&MBB];
      bool PackedTogether = false;
      if (!State.Bundles.empty() && State.Bundles.back().HasTerminator) {
        const PlannedBundle &LastPB = State.Bundles.back();
        bool HasCall = false;
        bool HasPaired = (Rec.PairedTermBr == nullptr);
        for (unsigned S = 0; S < LastPB.NumSlots; ++S) {
          if (LastPB.IsNopSlot[S])
            continue;
          if (LastPB.Slots[S] == Rec.CallMI)
            HasCall = true;
          if (Rec.PairedTermBr && LastPB.Slots[S] == Rec.PairedTermBr)
            HasPaired = true;
        }
        PackedTogether = HasCall && HasPaired;
      }

      if (PackedTogether) {
        ++NumCondBranchCallCoIssues;
        if (Rec.ReplacedCondBr) {
          MF.deleteMachineInstr(Rec.ReplacedCondBr);
          Rec.ReplacedCondBr = nullptr;
        }
      } else {
        auto restoreFallLiveIns = [&]() {
          auto FallInsertPt = Rec.FallBB->begin();
          while (FallInsertPt != Rec.FallBB->end() &&
                 FallInsertPt->isDebugInstr())
            ++FallInsertPt;
          Rec.FallBB->splice(FallInsertPt, &MBB, Rec.CallMI->getIterator());

          SmallVector<MCRegister, 16> CurFallLIs;
          for (const auto &LI : Rec.FallBB->liveins())
            CurFallLIs.push_back(LI.PhysReg);
          for (MCRegister R : CurFallLIs)
            Rec.FallBB->removeLiveIn(R);
          for (const auto &LI : Rec.OrigFallLiveIns)
            Rec.FallBB->addLiveIn(LI);
        };

        if (!Rec.ReplacedCondBr && !State.Bundles.empty()) {
          // Pattern 1 fast O(1) rollback: pop trailing CallMI-only bundle.
          PlannedBundle &LastPB = State.Bundles.back();
          bool SoleCallInLastBundle = false;
          unsigned OtherRealOps = 0;
          for (unsigned S = 0; S < LastPB.NumSlots; ++S) {
            if (LastPB.IsNopSlot[S])
              continue;
            if (LastPB.Slots[S] == Rec.CallMI)
              SoleCallInLastBundle = true;
            else
              ++OtherRealOps;
          }
          assert(SoleCallInLastBundle && OtherRealOps == 0 &&
                 "Co-issued br.call spilling past terminator must be sole op");
          if (SoleCallInLastBundle && OtherRealOps == 0) {
            const unsigned PoppedIdx =
                static_cast<unsigned>(State.Bundles.size() - 1);
            for (unsigned S = 0; S < LastPB.NumSlots; ++S)
              if (LastPB.IsNopSlot[S])
                LastPB.Slots[S]->eraseFromParent();
            State.MIToBundleIdx.erase(Rec.CallMI);
            State.Bundles.pop_back();

            if (!State.EmitRecords.empty() &&
                State.EmitRecords.back().BundleEndIdx == PoppedIdx + 1) {
              RegionEmitRecord &ER = State.EmitRecords.back();
              ER.BundleEndIdx = PoppedIdx;
              llvm::erase(ER.OrigInsts, Rec.CallMI);
              if (ER.BundleStartIdx >= ER.BundleEndIdx) {
                if (!ER.Metas.empty()) {
                  if (State.EmitRecords.size() >= 2) {
                    RegionEmitRecord &PrevER =
                        State.EmitRecords[State.EmitRecords.size() - 2];
                    MachineInstr *PrevAnchor = PrevER.OrigInsts.empty()
                                                   ? nullptr
                                                   : PrevER.OrigInsts.back();
                    unsigned PrevOrigPos =
                        static_cast<unsigned>(PrevER.OrigInsts.size());
                    for (PendingMeta &PM : ER.Metas) {
                      PM.AnchorMI = PrevAnchor;
                      PM.OrigRegionPos = PrevOrigPos;
                      PrevER.Metas.push_back(PM);
                    }
                  } else {
                    for (const PendingMeta &PM : ER.Metas)
                      if (PM.MI->isKill())
                        PM.MI->eraseFromParent();
                  }
                }
                State.EmitRecords.pop_back();
              }
            }

            restoreFallLiveIns();
            State.AnyReordered = true;
            fixupKillsPredicatedSafe(MBB, MRI, TRI);
            fixupKillsPredicatedSafe(*Rec.FallBB, MRI, TRI);
          }
        } else {
          // Pattern 2 full rollback: erase planned NOPs, reset any unit-routed
          // chk.s pseudos back to their dual-unit GR forms, restore original
          // `(p) br.cond FallBB`, return unpredicated CallMI to FallBB, and
          // re-schedule MBB cleanly.
          for (PlannedBundle &PB : State.Bundles) {
            for (unsigned S = 0; S < PB.NumSlots; ++S)
              if (PB.IsNopSlot[S])
                PB.Slots[S]->eraseFromParent();
          }
          for (auto [ChkMI, OrigOpc] : Rec.OrigPredChkSOpcs)
            ChkMI->setDesc(TII.get(OrigOpc));
          State = MBBScheduleState{};

          Pattern2CoIssueCalls.erase(Rec.CallMI);
          int PIdx = Rec.CallMI->findFirstPredOperandIdx();
          if (PIdx >= 0) {
            Rec.CallMI->getOperand(PIdx).setReg(IA64::P0);
            Rec.CallMI->getOperand(PIdx).setIsKill(false);
            Rec.CallMI->getOperand(PIdx).setIsUndef(false);
          }
          if (Rec.ReplacedCondBr && Rec.PairedTermBr) {
            MBB.insert(Rec.PairedTermBr->getIterator(), Rec.ReplacedCondBr);
            Rec.ReplacedCondBr = nullptr;
          }
          restoreFallLiveIns();
          fixupKillsPredicatedSafe(MBB, MRI, TRI);
          fixupKillsPredicatedSafe(*Rec.FallBB, MRI, TRI);
          scheduleSingleMBB(MBB);
        }
      }
    }
  }

  // Phase 2: Cross-block single-predecessor NOP-slot filling.
  if (fillPredecessorNopSlots(MBBStates, BAAPtr))
    Changed = true;

  // Phase 2.5a: Zero-cost post-bundling free-slot lfetch.nt1 / lfetch.excl.nt1
  // software prefetching inside innermost strided loops.
  if (postBundlePrefetchLoops(MBBStates))
    Changed = true;

  // Phase 2.5b: Branch-hint calibration (.few/.many, .sptk/.dptk/.dpnt) using
  // MachineBranchProbabilityInfo, MachineLoopInfo, and final bundle counts.
  if (calibrateBranchHints(MBBStates))
    Changed = true;

  // Phase 3: Per-MBB kill fixup, TargetOpcode::BUNDLE finalization, and
  // transparent meta re-attachment.
  for (MachineBasicBlock &MBB : MF) {
    auto It = MBBStates.find(&MBB);
    if (It != MBBStates.end())
      finalizeMBB(MBB, It->second);
  }

  // Phase 4: Trailing 16-byte sentinel bundle for call-ending regions.
  emitTrailingCallSentinels(Changed);
  return Changed;
}

//===----------------------------------------------------------------------===//
// Legacy Pass Manager & LLVM 24 New Pass Manager Entry Points
//===----------------------------------------------------------------------===//

class IA64VLIWBundlerSchedulerLegacy : public MachineFunctionPass {
public:
  static char ID;

  IA64VLIWBundlerSchedulerLegacy() : MachineFunctionPass(ID) {
    initializeIA64VLIWBundlerSchedulerLegacyPass(
        *PassRegistry::getPassRegistry());
  }

  StringRef getPassName() const override {
    return "IA-64 unified VLIW bundler and scheduler pass";
  }

  MachineFunctionProperties getRequiredProperties() const override {
    return MachineFunctionProperties().setNoVRegs();
  }

  void getAnalysisUsage(AnalysisUsage &AU) const override {
    AU.addRequired<AAResultsWrapperPass>();
    AU.addPreserved<AAResultsWrapperPass>();
    AU.addRequired<MachineBranchProbabilityInfoWrapperPass>();
    AU.addRequired<MachineLoopInfoWrapperPass>();
    MachineFunctionPass::getAnalysisUsage(AU);
  }

  bool runOnMachineFunction(MachineFunction &MF) override {
    AliasAnalysis *AA = &getAnalysis<AAResultsWrapperPass>().getAAResults();
    const MachineBranchProbabilityInfo *MBPI =
        &getAnalysis<MachineBranchProbabilityInfoWrapperPass>().getMBPI();
    MachineLoopInfo *MLI =
        &getAnalysis<MachineLoopInfoWrapperPass>().getLI();
    IA64VLIWBundlerScheduler Sched(MF, AA, MBPI, MLI);
    return Sched.run();
  }
};

} // end anonymous namespace

char IA64VLIWBundlerSchedulerLegacy::ID = 0;

INITIALIZE_PASS_BEGIN(IA64VLIWBundlerSchedulerLegacy,
                      "ia64-vliw-bundler-scheduler",
                      "IA-64 unified VLIW bundler and scheduler pass", false,
                      false)
INITIALIZE_PASS_DEPENDENCY(AAResultsWrapperPass)
INITIALIZE_PASS_DEPENDENCY(MachineBranchProbabilityInfoWrapperPass)
INITIALIZE_PASS_DEPENDENCY(MachineLoopInfoWrapperPass)
INITIALIZE_PASS_END(IA64VLIWBundlerSchedulerLegacy,
                    "ia64-vliw-bundler-scheduler",
                    "IA-64 unified VLIW bundler and scheduler pass", false, false)

FunctionPass *llvm::createIA64VLIWBundlerSchedulerPass() {
  return new IA64VLIWBundlerSchedulerLegacy();
}

PreservedAnalyses IA64VLIWBundlerSchedulerPass::run(
    MachineFunction &MF, MachineFunctionAnalysisManager &MFAM) {
  MFPropsModifier _(*this, MF);
  auto &FAM = MFAM.getResult<FunctionAnalysisManagerMachineFunctionProxy>(MF)
                  .getManager();
  AliasAnalysis *AA = &FAM.getResult<AAManager>(MF.getFunction());
  const bool OptNone = MF.getFunction().hasOptNone() ||
                       MF.getTarget().getOptLevel() == CodeGenOptLevel::None;
  const MachineBranchProbabilityInfo *MBPI =
      OptNone ? nullptr : &MFAM.getResult<MachineBranchProbabilityAnalysis>(MF);
  MachineLoopInfo *MLI =
      OptNone ? nullptr : &MFAM.getResult<MachineLoopAnalysis>(MF);

  IA64VLIWBundlerScheduler Sched(MF, AA, MBPI, MLI);
  if (!Sched.run())
    return PreservedAnalyses::all();

  auto PA = getMachineFunctionPassPreservedAnalyses();
  if (!Sched.didModifyCFG()) {
    PA.preserveSet<CFGAnalyses>();
    if (!OptNone) {
      PA.preserve<MachineBranchProbabilityAnalysis>();
      PA.preserve<MachineLoopAnalysis>();
    }
  }
  return PA;
}
