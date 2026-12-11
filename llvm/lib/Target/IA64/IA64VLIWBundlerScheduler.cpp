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
#include "IA64RegisterInfo.h"
#include "IA64Subtarget.h"
#include "MCTargetDesc/IA64BaseInfo.h"
#include "MCTargetDesc/IA64MCChecker.h"
#include "llvm/ADT/ArrayRef.h"
#include "llvm/ADT/BitmaskEnum.h"
#include "llvm/ADT/DenseMap.h"
#include "llvm/ADT/SmallVector.h"
#include "llvm/ADT/Statistic.h"
#include "llvm/Analysis/AliasAnalysis.h"
#include "llvm/CodeGen/LiveRegUnits.h"
#include "llvm/CodeGen/MFPropsModifier.h"
#include "llvm/CodeGen/MachineBasicBlock.h"
#include "llvm/CodeGen/MachineFunction.h"
#include "llvm/CodeGen/MachineFunctionPass.h"
#include "llvm/CodeGen/MachineInstrBuilder.h"
#include "llvm/CodeGen/MachineInstrBundle.h"
#include "llvm/CodeGen/MachineMemOperand.h"
#include "llvm/CodeGen/MachinePassManager.h"
#include "llvm/CodeGen/MachinePredicateAnalysis.h"
#include "llvm/CodeGen/MachineRegisterInfo.h"
#include "llvm/CodeGen/TargetSchedule.h"
#include "llvm/IR/Function.h"
#include "llvm/IR/PassManager.h"
#include "llvm/MC/MCInst.h"
#include "llvm/InitializePasses.h"
#include "llvm/PassRegistry.h"
#include "llvm/Support/CodeGen.h"
#include "llvm/Support/ErrorHandling.h"
#include "llvm/Target/TargetMachine.h"
#include <algorithm>
#include <array>
#include <bit>
#include <cassert>
#include <cstdint>
#include <iterator>
#include <limits>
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

using namespace llvm;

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
constexpr unsigned MaxReadyScan = 32;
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

bool isMovToBROpc(unsigned Opc) {
  switch (Opc) {
  case IA64::MOV_TO_BR:
  case IA64::MOV_TO_BR_SPTK:
  case IA64::MOV_TO_BR_DPTK:
  case IA64::MOV_TO_BR_IMP:
  case IA64::MOV_TO_BR_SPTK_IMP:
  case IA64::MOV_TO_BR_DPTK_IMP:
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
  return Opc == IA64::PSEUDO_CHK_S_GR || Opc == IA64::PSEUDO_CHK_S_M ||
         Opc == IA64::PSEUDO_CHK_S_I || Opc == IA64::PSEUDO_CHK_S_FR;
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
  bool IsCheckLoad = false;
  bool IsFrameDestroy = false;
  bool WritesAnyPR = false;

  unsigned SchedLatency = 1;
  unsigned Height = 0;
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

/// Return true if \p N can legally execute AFTER a chk.s in the same cycle
/// (replayed in the cold recovery stub if chk.s traps on NaT).
bool isLegalPostChkSTailOp(const DAGNode &N, bool RegionHasFrameDestroy) {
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
  if (MI.isIndirectBranch() && !MI.isReturn())
    return false;
  if (MI.isReturn() && RegionHasFrameDestroy)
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
    Node.IsIntLoad = (Node.Unit == IA64::UnitM && MI->mayLoad() &&
                      !MI->mayStore() && !IA64::isFP(TS) &&
                      !isFPLoadInstr(*MI) && !Node.IsChkS);
    Node.IsStore = (Node.Unit == IA64::UnitM && MI->mayStore());
    Node.IsA9MMALU = (Node.Unit == IA64::UnitA && IA64::isA9MMALU(TS));
    Node.IsUncondPred = IA64::isUncondPredWriter(TS);
    Node.IsFPPredWriter =
        IA64::isFP(TS) && (MI->getDesc().isCompare() || Node.IsUncondPred);
    Node.IsIntPredWriter = (!Node.IsFPPredWriter && MI->getDesc().isCompare());
    Node.IsMovToBR = isMovToBROpc(Opc);
    Node.IsCheckLoad = IA64::isCheckLoad(TS);
    Node.IsFrameDestroy = MI->getFlag(MachineInstr::FrameDestroy);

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

  bool RegionHasFrameDestroy = false;
  for (const DAGNode &Node : Nodes) {
    if (Node.IsFrameDestroy) {
      RegionHasFrameDestroy = true;
      break;
    }
  }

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
    // if chk.s traps on NaT, all post-chk.s ops in the cycle are replayed in
    // the cold recovery stub after reloading rD.
    if (DefN.IsChkS)
      return isLegalPostChkSTailOp(UseN, RegionHasFrameDestroy) ? 0U : 1U;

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
    // a subsequent write to rD in the same cycle is architecturally WAR: NONE
    // and is replayed after reload if chk.s traps.
    if (PrevN.IsChkS && isLegalPostChkSTailOp(CurN, RegionHasFrameDestroy))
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
  // explicit MachineOperands (whole-PR moves, UNAT, FPSR, CFM/RSE).
  SmallVector<unsigned, 4> LastPRWriters;
  SmallVector<unsigned, 4> LastPRReaders;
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

    // Whole-PR instructions (MOV_TO_PR / MOV_FROM_PR / MOV_TO_PR_ROT / CLRRRB).
    bool WritesWholePR =
        (Opc == IA64::MOV_TO_PR || Opc == IA64::MOV_TO_PR_ROT ||
         IA64::isModSchedBranch(CurN.TSFlags) || Opc == IA64::CLRRRB ||
         Opc == IA64::CLRRRB_PR || Opc == IA64::RFI);
    bool ReadsWholePR = (Opc == IA64::MOV_FROM_PR);
    bool TouchesAnyPR = false;
    bool WritesAnyPR = false;
    for (const MachineOperand &MO : MI.operands()) {
      if (MO.isReg() && MO.getReg().isPhysical() &&
          IA64::PRRegClass.contains(MO.getReg()) && MO.getReg() != IA64::P0) {
        TouchesAnyPR = true;
        if (MO.isDef())
          WritesAnyPR = true;
      }
    }
    if (WritesWholePR) {
      // Modulo-scheduled branches (br.ctop / br.wtop) allow same-group
      // compares (e.g. `(p17) cmp.eq.unc p0, p16 = ...` feeding `(p16) br.wtop`)
      // via the 0-cycle cmp->br bypass; only writes to p63 conflict (handled
      // by per-register WAW above).
      const unsigned WriterLat =
          IA64::isModSchedBranch(CurN.TSFlags) ? 0U : 1U;
      for (unsigned Prev : LastPRWriters)
        addEdge(Prev, I, WriterLat, /*IsDataDep=*/true);
      for (unsigned Prev : LastPRReaders)
        addEdge(Prev, I, /*Latency=*/0, /*IsDataDep=*/true);
      LastPRWriters.clear();
      LastPRReaders.clear();
      LastPRWriters.push_back(I);
    } else if (ReadsWholePR) {
      for (unsigned Prev : LastPRWriters)
        addEdge(Prev, I, /*Latency=*/1, /*IsDataDep=*/true);
      LastPRReaders.push_back(I);
    } else if (TouchesAnyPR) {
      for (unsigned Prev : LastPRWriters) {
        unsigned PrevOpc = Nodes[Prev].MI->getOpcode();
        if (PrevOpc == IA64::MOV_TO_PR || PrevOpc == IA64::MOV_TO_PR_ROT ||
            PrevOpc == IA64::CLRRRB || PrevOpc == IA64::CLRRRB_PR ||
            PrevOpc == IA64::RFI || IA64::isModSchedBranch(Nodes[Prev].TSFlags))
          addEdge(Prev, I, /*Latency=*/1, /*IsDataDep=*/true);
      }
      if (WritesAnyPR) {
        for (unsigned Prev : LastPRReaders) {
          if (Nodes[Prev].MI->getOpcode() == IA64::MOV_FROM_PR)
            addEdge(Prev, I, /*Latency=*/0, /*IsDataDep=*/true);
        }
        LastPRWriters.push_back(I);
      } else {
        LastPRReaders.push_back(I);
      }
    }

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
    const bool CurIsPred = isPredicatedNonUncond(MI);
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
        addEdge(A, I, 1U, /*IsDataDep=*/false);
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
      for (unsigned S : PrevStores) {
        if (canSuppressViaPPG(S, I))
          continue;
        if (CurN.ALAT == IA64::ALAT_Alloc) {
          if (Insts[S]->mayAlias(BatchAA, MI, /*UseTBAA=*/true))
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
        if (!canSuppressViaPPG(L, I) &&
            Insts[L]->mayAlias(BatchAA, MI, /*UseTBAA=*/true))
          addEdge(L, I, /*Latency=*/0, /*IsDataDep=*/false);
      }
      PrevStores.push_back(I);
    } else if (MI.mayLoad()) {
      if (HasOrderedMem)
        addEdge(LastOrderedMem, I, 1U, /*IsDataDep=*/false);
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

    // FrameDestroy epilogue SP restore (.restore sp) must never be hoisted
    // above any preceding stack load/store, ordered op, or CSR fill because
    // IA-64 has no red zone below r12 and SCRA unwind descriptors rely on
    // .restore sp occurring after all frame memory accesses complete.
    // Non-memory epilogue register restores (mov.ret b0, mov.i ar.pfs,
    // mov.m ar.unat, mov pr) do not access the stack and can freely co-issue.
    if (CurN.IsFrameDestroy && MI.definesRegister(IA64::R12, &TRI)) {
      for (unsigned J = 0; J < I; ++J) {
        const MachineInstr &PrevMI = *Insts[J];
        if (PrevMI.mayLoadOrStore() || isOrderedMemoryOp(PrevMI, TII) ||
            isFullOrderBarrier(PrevMI))
          addEdge(J, I, /*Latency=*/1, /*IsDataDep=*/false);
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
    for (const DAGNode::Edge &E : Node.Succs) {
      unsigned CandH = Nodes[E.Succ].Height + E.Latency;
      if (CandH > H)
        H = CandH;
    }
    Node.Height = H;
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
      ++UsedM0Only;
      break;
    case IA64::SlotI0Only:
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
        if (N->Unit == IA64::UnitM) {
          ++TrueM;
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
            if (N->IsChkS && N->Unit == IA64::UnitA)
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
            if (N->IsChkS && N->Unit == IA64::UnitA)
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
    // For dual-unit chk.s (PSEUDO_CHK_S_GR), prefer I-slots (chk.s.i) and
    // later slots to preserve M-unit bandwidth and minimize recovery tails.
    if (!IsMLX) {
      for (unsigned S = 0; S < 3; ++S) {
        int8_t Idx = Plan.SlotOpIdx[B][S];
        if (Idx >= 0) {
          if (Ops[Idx]->Unit == IA64::UnitB) {
            Score += static_cast<int>(S) * 4;
          } else if (Ops[Idx]->IsChkS) {
            Score += static_cast<int>(S) * 2;
            if (Ops[Idx]->Unit == IA64::UnitA && TI.SlotUnits[S] == IA64::UnitI)
              Score += 35;
          } else {
            Score -= static_cast<int>(S) * 2;
          }
        }
      }
    }
  }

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
                              const DispersalLimits &Limits, CyclePlan &Out) {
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

  auto opFitsFlatSlot = [&](unsigned OpIdx, unsigned FlatIdx,
                            uint8_t AssignedMask) -> bool {
    const DAGNode *N = Ops[OpIdx];
    const FlatSlot &FS = Slots[FlatIdx];
    if (FS.IsAfterMidStop)
      return false;
    if (!IA64::unitFitsSlot(N->Unit, FS.Unit))
      return false;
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
    bool AllowTwoBundles = true, bool AllowMultiBranch = true) {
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
                                   Limits, Cand))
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
                                   Limits, Cand))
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

      // 1. Placement / branch / call / side-effect / RegMask / predicate-def
      //    ordering (never reorder a predicate writer across a predicated op in
      //    the same cycle, since IA64MCChecker invalidates prior mutex relations
      //    and group-write QPs at the slot where a predicate is overwritten).
      if (NJ->MustBeFirst || NI->MustBeLast || NI->IsChkS || NJ->IsChkS ||
          NI->IsRealBranch || NJ->IsRealBranch || NJ->HasRegMask ||
          NI->HasRegMask ||
          NJ->TouchesAllPRs || NI->TouchesAllPRs ||
          (NI->WritesAnyPR && NJ->QPIdx != 0) ||
          (NJ->WritesAnyPR && NI->QPIdx != 0) ||
          NJ->TouchesUNAT || NI->TouchesUNAT ||
          NJ->TouchesFPSR || NI->TouchesFPSR ||
          NJ->TouchesCFMRSE || NI->TouchesCFMRSE) {
        MustOrder = true;
      }

      // 2. Direct DAG edge J -> I.
      if (!MustOrder) {
        for (const DAGNode::Edge &E : NJ->Succs) {
          if (E.Succ == NI->Index) {
            MustOrder = true;
            break;
          }
        }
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

  // Transitive closure over K <= 6 elements.
  for (unsigned KMid = 0; KMid < K; ++KMid) {
    for (unsigned I = KMid + 1; I < K; ++I) {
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

  for (MachineInstr &MI : llvm::reverse(MBB)) {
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
    const bool IsPred = !PreserveKillFlags && isPredicatedNonUncond(MI);

    // Step backward across defs and RegMask clobbers (only unconditional defs
    // and unconditional RegMasks terminate incoming live ranges).
    for (const MachineOperand &MO : MI.operands()) {
      if (MO.isReg()) {
        if (!MO.isDef() || !MO.getReg().isPhysical())
          continue;
        if (!IsPred && !MI.isBundle())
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
bool areBranchesPackableTogether(const DAGNode &PrevBr, const DAGNode &NewBr,
                                 const MachinePredicateGraph &MPG,
                                 const IA64MCChecker &Checker) {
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
  N.IsIntLoad = (N.Unit == IA64::UnitM && MI.mayLoad() && !MI.mayStore() &&
                 !IA64::isFP(TS) && !isFPLoadInstr(MI) && !N.IsChkS);
  N.IsStore = (N.Unit == IA64::UnitM && MI.mayStore());
  N.IsA9MMALU = (N.Unit == IA64::UnitA && IA64::isA9MMALU(TS));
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

  // Exclude I-unit system / AR / BR / PR / check instructions.
  if (U == IA64::UnitI &&
      (IA64::getSlotClass(TS) == IA64::SlotI0Only ||
       IA64::getCheckKind(TS) != IA64::Check_None))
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
  bool OptNone;

  struct PlannedBundle {
    uint8_t Template = 0x09;
    unsigned NumSlots = 3;
    MachineInstr *Slots[3] = {nullptr, nullptr, nullptr};
    bool IsNopSlot[3] = {false, false, false};
    bool HasTerminator = false;
    bool IsFrameSetup = false;
    bool IsFrameDestroy = false;
  };

  struct ScheduledCycle {
    CyclePlan Plan;
    SmallVector<const DAGNode *, MaxCycleOps> Ops;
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

  void fuseMidBundleStops(SmallVectorImpl<ScheduledCycle> &Cycles,
                          ArrayRef<PendingMeta> RegionMetas,
                          bool PreserveOrder,
                          const IA64MCChecker &RegionStartChecker,
                          BatchAAResults *BatchAA);

  bool fillPredecessorNopSlots(
      DenseMap<MachineBasicBlock *, MBBScheduleState> &MBBStates,
      BatchAAResults *BatchAA);

  void finalizeMBB(MachineBasicBlock &MBB, MBBScheduleState &State);

  void emitTrailingCallSentinels(bool &Changed);

public:
  IA64VLIWBundlerScheduler(MachineFunction &MF, AliasAnalysis *AA)
      : MF(MF), STI(MF.getSubtarget<IA64Subtarget>()), TII(*STI.getInstrInfo()),
        TRI(*STI.getRegisterInfo()), MRI(MF.getRegInfo()),
        Limits(getDispersalLimits(STI)), AA(AA),
        OptNone(MF.getFunction().hasOptNone() ||
                MF.getTarget().getOptLevel() == CodeGenOptLevel::None) {
    SchedModel.init(&STI);
  }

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
  bool RegionHasFrameDestroy = false;
  for (const DAGNode &Node : DAG.Nodes) {
    if (Node.IsFrameDestroy) {
      RegionHasFrameDestroy = true;
      break;
    }
  }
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
            if (!areBranchesPackableTogether(*PrevBr, Node, MPG, Checker)) {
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
        if (NA.Height != NB.Height)
          return NA.Height > NB.Height;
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
          if (!isLegalPostChkSTailOp(*N, RegionHasFrameDestroy))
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
      // cycles to the region's critical path.
      unsigned RemainingCrit = MaxInFlightFinish;
      SmallVector<unsigned, 32> Cands;
      for (unsigned Idx : Ready) {
        const DAGNode &Node = DAG.Nodes[Idx];
        unsigned ReadyAt = std::max(CurCycle, Node.LatencyReadyCycle);
        if (ReadyAt + Node.Height > RemainingCrit)
          RemainingCrit = ReadyAt + Node.Height;
        if (Node.MinCycle > CurCycle)
          continue;
        if (!CurOps.empty() && (Node.StopBefore || Node.IsMemFence))
          continue;
        if (CycleHasChkS &&
            !isLegalPostChkSTailOp(Node, RegionHasFrameDestroy))
          continue;
        if (!BranchesInCycle.empty()) {
          if (Node.IsChkS)
            continue;
          bool PackableWithAll = true;
          for (const DAGNode *PrevBr : BranchesInCycle) {
            if (!areBranchesPackableTogether(*PrevBr, Node, MPG, Checker)) {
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
        bool ReadyA = (NA.LatencyReadyCycle <= CurCycle);
        bool ReadyB = (NB.LatencyReadyCycle <= CurCycle);
        if (ReadyA != ReadyB)
          return ReadyA;
        // 3. Independent non-closing ops before chk.s, and chk.s before
        //    cycle-closing branches / PlaceLast ops. Placing ready independent
        //    ops before chk.s keeps them out of cold recovery stubs (shrinking
        //    `.text$zy`/`.text.cold` and steering chk.s into I-slots) while
        //    still releasing chk.s's 0-cycle consumers before branches.
        auto closingRank = [](const DAGNode &N) -> unsigned {
          if (N.IsRealBranch || N.MustCloseCycle)
            return 2;
          if (N.IsChkS)
            return 1;
          return 0;
        };
        unsigned RankA = closingRank(NA);
        unsigned RankB = closingRank(NB);
        if (RankA != RankB)
          return RankA < RankB;
        // 4. Critical-path Height (longest latency path to exit first).
        if (NA.Height != NB.Height)
          return NA.Height > NB.Height;
        // 5. Loads & multi-cycle ops early to maximize latency hiding.
        bool LoadA = NA.MI->mayLoad() && !NA.IsChkS;
        bool LoadB = NB.MI->mayLoad() && !NB.IsChkS;
        if (LoadA != LoadB)
          return LoadA;
        if (NA.SchedLatency != NB.SchedLatency)
          return NA.SchedLatency > NB.SchedLatency;
        // 6. Deterministic original program order tie-breaker.
        return NA.Index < NB.Index;
      });

      bool PickedAny = false;
      unsigned ScanLimit =
          std::min<unsigned>(static_cast<unsigned>(Cands.size()), MaxReadyScan);

      for (unsigned CI = 0; CI < ScanLimit; ++CI) {
        unsigned Idx = Cands[CI];
        const DAGNode &Node = DAG.Nodes[Idx];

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
        if (!CurOps.empty() && NodeStall > 0 &&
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
        std::array<uint8_t, MaxCycleOps> PredMask;
        computeIntraCyclePredMask(TrialOps, Checker, BatchAA,
                                  /*PreserveExactOrder=*/false, PredMask);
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
        if (Reorders && !verifyPlanInEmittedSlotOrder(
                            CycleStartChecker, TrialOps, TrialPlan, TII))
          continue;
        // When the cycle contains a chk.s, verify that all post-chk.s tail ops
        // are DV-free in exact emitted slot order WITHOUT relying on pre-cycle
        // predicate mutex relations (since they are replayed in .text$zy).
        if ((CycleHasChkS || Node.IsChkS) &&
            !verifyPostChkSTailInSlotOrder(TrialOps, TrialPlan))
          continue;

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
    if (CurPlanReordered)
      verifyPlanInEmittedSlotOrder(CycleStartChecker, CurOps, CurPlan, TII,
                                   &Checker);
    ++NumCyclesScheduled;
    if (CurOps.size() == 6)
      ++NumSixOpCycles;
    if (BranchesInCycle.size() >= 2)
      ++NumMultiWayBranchCycles;

    ScheduledCycle SC;
    SC.Plan = CurPlan;
    SC.Ops = CurOps;
    EmittedCycles.push_back(std::move(SC));

    Checker.resetGroup();
    if (CycleHasChkS)
      Checker.clearPredRelations();
    CurCycle += CycleStall + 1;
  }
}

void IA64VLIWBundlerScheduler::fuseMidBundleStops(
    SmallVectorImpl<ScheduledCycle> &Cycles, ArrayRef<PendingMeta> RegionMetas,
    bool PreserveOrder, const IA64MCChecker &RegionStartChecker,
    BatchAAResults *BatchAA) {
  const unsigned NumCycles = static_cast<unsigned>(Cycles.size());
  if (NumCycles < 2)
    return;

  // Helper: replay all emitted ops belonging to cycle C into Checker.
  auto replayCycleOps = [&](const ScheduledCycle &C,
                            IA64MCChecker &Chk) -> bool {
    SmallVector<std::string, 2> Diags;
    for (unsigned B = 0; B < C.Plan.NumBundles; ++B) {
      const IA64::TemplateInfo &TI = IA64::getTemplateInfo(C.Plan.Templates[B]);
      unsigned SlotBegin = 0;
      if (B == 0 && C.StartsWithFusedBundle && TI.MidStopSlot >= 0)
        SlotBegin = static_cast<unsigned>(TI.MidStopSlot + 1);
      for (unsigned S = SlotBegin; S < C.Plan.NumSlots[B]; ++S) {
        int8_t Idx = C.Plan.SlotOpIdx[B][S];
        if (Idx < 0)
          continue;
        const MCInst &MC = C.Ops[Idx]->TempMC;
        if (Chk.hasInstructionsInGroup()) {
          if (Chk.requiresStopAfterPrev())
            return false;
          Diags.clear();
          if (Chk.checkInstruction(MC, TII, Diags))
            return false;
        }
        Chk.recordInstruction(MC, TII);
      }
    }
    return true;
  };

  // Helper: check whether any IMPLICIT_DEF or CFI_INSTRUCTION meta sits
  // anywhere in the original index range spanning C0 and C1 (never fuse across
  // them, even if intra-region reordering inverted MaxPos0 vs MinPos1).
  auto hasMetaBarrierBetween = [&](const ScheduledCycle &C0,
                                   const ScheduledCycle &C1) -> bool {
    if (RegionMetas.empty())
      return false;
    unsigned MinPos0 = std::numeric_limits<unsigned>::max();
    unsigned MaxPos1 = 0;
    for (const DAGNode *N : C0.Ops)
      MinPos0 = std::min(MinPos0, N->Index);
    for (const DAGNode *N : C1.Ops)
      MaxPos1 = std::max(MaxPos1, N->Index);
    for (const PendingMeta &PM : RegionMetas) {
      if (!PM.MI->isImplicitDef() && !PM.MI->isCFIInstruction())
        continue;
      if (PM.OrigRegionPos > MinPos0 && PM.OrigRegionPos <= MaxPos1)
        return true;
    }
    return false;
  };

  // Helper: inspect the trailing bundle of C0 and extract 1 M/A op (.m;mi) or
  // 2 M/A + I/A ops (.mi;i, honoring Poulson AvoidEvenMII) eligible for fusion.
  auto extractFusableTail =
      [&](const ScheduledCycle &C0, uint8_t &OutBaseMidT,
          SmallVectorImpl<const DAGNode *> &OutPreOps) -> bool {
    OutPreOps.clear();
    if (C0.Plan.NumBundles == 0 || C0.IsCarryOverBody)
      return false;
    const unsigned TailB = C0.Plan.NumBundles - 1;
    // Never add a second mid-stop to a bundle that already starts with one.
    if (TailB == 0 && C0.StartsWithFusedBundle)
      return false;
    const uint8_t Tmpl = C0.Plan.Templates[TailB];
    if ((Tmpl & 1U) == 0)
      return false;
    const IA64::TemplateInfo &TI = IA64::getTemplateInfo(Tmpl);
    if (TI.SlotUnits[1] == IA64::UnitL || TI.MidStopSlot >= 0)
      return false;

    for (unsigned S = 0; S < C0.Plan.NumSlots[TailB]; ++S) {
      int8_t Idx = C0.Plan.SlotOpIdx[TailB][S];
      if (Idx < 0)
        continue;
      const DAGNode *N = C0.Ops[Idx];
      if (N->IsRealBranch || N->MustCloseCycle || N->MustBeSlot2 ||
          N->Unit == IA64::UnitX)
        return false;
      OutPreOps.push_back(N);
    }
    for (const DAGNode *N : C0.Ops) {
      if (N->IsChkS)
        return false;
    }

    if (OutPreOps.size() == 1 &&
        IA64::unitFitsSlot(OutPreOps[0]->Unit, IA64::UnitM)) {
      OutBaseMidT = 0x0A; // .m;mi
      return true;
    }
    if (OutPreOps.size() == 2 && !Limits.AvoidEvenMII) {
      if (IA64::unitFitsSlot(OutPreOps[0]->Unit, IA64::UnitM) &&
          IA64::unitFitsSlot(OutPreOps[1]->Unit, IA64::UnitI)) {
        OutBaseMidT = 0x02; // .mi;i
        return true;
      }
      // If tail is [UnitA, UnitM] (e.g. adds + ld/st in .mmi), swap to
      // [UnitM, UnitA] when independent so it fuses cleanly via .mi;i.
      if (!PreserveOrder && !OutPreOps[0]->MustBeFirst &&
          !OutPreOps[1]->MustBeLast &&
          IA64::unitFitsSlot(OutPreOps[1]->Unit, IA64::UnitM) &&
          IA64::unitFitsSlot(OutPreOps[0]->Unit, IA64::UnitI)) {
        std::array<uint8_t, MaxCycleOps> TailMask;
        IA64MCChecker EmptyChk;
        EmptyChk.setItanium1(STI.isItanium1());
        computeIntraCyclePredMask(OutPreOps, EmptyChk, BatchAA,
                                  /*PreserveExactOrder=*/false, TailMask);
        if ((TailMask[1] & 1U) == 0) {
          std::swap(OutPreOps[0], OutPreOps[1]);
          OutBaseMidT = 0x02; // .mi;i
          return true;
        }
      }
    }
    return false;
  };

  struct FusionCandidate {
    ScheduledCycle NewC1;
    bool SavesBundleImmediately = false;
    IA64MCChecker PostC1Checker;
  };

  // Try fusing C0's tail (PreOps) with C1 via BaseMidT (0x0A .m;mi or 0x02
  // .mi;i), verifying intra-cycle order, 2-bundle dispersal, and IA64MCChecker.
  auto tryBuildFusion = [&](const ScheduledCycle &C0, const ScheduledCycle &C1,
                            uint8_t BaseMidT,
                            ArrayRef<const DAGNode *> PreOps,
                            const IA64MCChecker &StartC0Checker,
                            FusionCandidate &Out) -> bool {
    if (C1.Plan.NumBundles == 0 || C1.Ops.empty() || C1.StartsWithFusedBundle)
      return false;
    for (const DAGNode *N : C1.Ops) {
      if (N->IsChkS)
        return false;
    }
    if (hasMetaBarrierBetween(C0, C1))
      return false;

    // Replay C0 (Bundle 0 if 2-bundle + PreOps in exact fused slot order) and
    // transition across the mid-bundle stop bit (`resetGroup`).
    IA64MCChecker AfterC0Checker = StartC0Checker;
    SmallVector<std::string, 2> Diags;
    if (C0.Plan.NumBundles == 2) {
      const IA64::TemplateInfo &TI0 =
          IA64::getTemplateInfo(C0.Plan.Templates[0]);
      unsigned SlotBegin0 =
          (C0.StartsWithFusedBundle && TI0.MidStopSlot >= 0)
              ? static_cast<unsigned>(TI0.MidStopSlot + 1)
              : 0U;
      for (unsigned S = SlotBegin0; S < C0.Plan.NumSlots[0]; ++S) {
        int8_t Idx = C0.Plan.SlotOpIdx[0][S];
        if (Idx < 0)
          continue;
        if (AfterC0Checker.hasInstructionsInGroup()) {
          if (AfterC0Checker.requiresStopAfterPrev())
            return false;
          Diags.clear();
          if (AfterC0Checker.checkInstruction(C0.Ops[Idx]->TempMC, TII, Diags))
            return false;
        }
        AfterC0Checker.recordInstruction(C0.Ops[Idx]->TempMC, TII);
      }
    }
    for (const DAGNode *PreN : PreOps) {
      if (AfterC0Checker.hasInstructionsInGroup()) {
        if (AfterC0Checker.requiresStopAfterPrev())
          return false;
        Diags.clear();
        if (AfterC0Checker.checkInstruction(PreN->TempMC, TII, Diags))
          return false;
      }
      AfterC0Checker.recordInstruction(PreN->TempMC, TII);
    }
    AfterC0Checker.resetGroup();

    const unsigned K1 = static_cast<unsigned>(C1.Ops.size());
    std::array<uint8_t, MaxCycleOps> PredMask1;
    computeIntraCyclePredMask(C1.Ops, AfterC0Checker, BatchAA, PreserveOrder,
                              PredMask1);

    auto isPeelableOp = [&](const DAGNode *N) -> bool {
      // STRICT SAFETY: Never fuse PlaceFirst (alloc/flushrs/loadrs),
      // PlaceLast/StopAfter/memfence, PlaceSlot2, branches, or X-unit into
      // post-stop slots 1..2 of a mid-stop bundle.
      return !N->MustBeFirst && !N->MustCloseCycle && !N->MustBeSlot2 &&
             !N->IsRealBranch && N->Unit != IA64::UnitX;
    };

    // Enumerate legal peeled op choices for the post-stop slot(s) of BaseMidT.
    struct PeelOption {
      int8_t Slot1Idx = -1; // For .m;mi (Slot 1 = M)
      int8_t Slot2Idx = -1; // For .m;mi (Slot 2 = I) or .mi;i (Slot 2 = I)
      uint8_t PeeledMask = 0;
    };
    SmallVector<PeelOption, 16> PeelOptions;

    if (BaseMidT == 0x0A) {
      // Prefer peeling 2 ops (Slot 1 = M/A, Slot 2 = I/A) before 1 op.
      for (unsigned I = 0; I < K1; ++I) {
        if (PredMask1[I] != 0 || !isPeelableOp(C1.Ops[I]) ||
            !IA64::unitFitsSlot(C1.Ops[I]->Unit, IA64::UnitM))
          continue;
        uint8_t MaskI = static_cast<uint8_t>(1U << I);
        for (unsigned J = 0; J < K1; ++J) {
          if (J == I)
            continue;
          if ((PredMask1[J] & ~MaskI) != 0 || !isPeelableOp(C1.Ops[J]) ||
              !IA64::unitFitsSlot(C1.Ops[J]->Unit, IA64::UnitI))
            continue;
          PeelOptions.push_back(
              {static_cast<int8_t>(I), static_cast<int8_t>(J),
               static_cast<uint8_t>(MaskI | (1U << J))});
        }
      }
      // Also try peeling 1 op into Slot 1 (M/A) or Slot 2 (I).
      for (unsigned I = 0; I < K1; ++I) {
        if (PredMask1[I] != 0 || !isPeelableOp(C1.Ops[I]))
          continue;
        uint8_t MaskI = static_cast<uint8_t>(1U << I);
        if (IA64::unitFitsSlot(C1.Ops[I]->Unit, IA64::UnitM))
          PeelOptions.push_back({static_cast<int8_t>(I), -1, MaskI});
        else if (IA64::unitFitsSlot(C1.Ops[I]->Unit, IA64::UnitI))
          PeelOptions.push_back({-1, static_cast<int8_t>(I), MaskI});
      }
    } else {
      // .mi;i (0x02): peel 1 op into Slot 2 (I/A).
      for (unsigned I = 0; I < K1; ++I) {
        if (PredMask1[I] != 0 || !isPeelableOp(C1.Ops[I]) ||
            !IA64::unitFitsSlot(C1.Ops[I]->Unit, IA64::UnitI))
          continue;
        PeelOptions.push_back(
            {-1, static_cast<int8_t>(I), static_cast<uint8_t>(1U << I)});
      }
    }

    for (const PeelOption &PO : PeelOptions) {
      SmallVector<const DAGNode *, MaxCycleOps> RemOps;
      SmallVector<unsigned, MaxCycleOps> RemOrigIdx;
      for (unsigned I = 0; I < K1; ++I) {
        if ((PO.PeeledMask & (1U << I)) == 0) {
          RemOps.push_back(C1.Ops[I]);
          RemOrigIdx.push_back(I);
        }
      }

      ScheduledCycle CandC1;
      CandC1.Ops = C1.Ops;
      CandC1.StartsWithFusedBundle = true;
      CandC1.FusedPreSlots[0] = PreOps[0];
      CandC1.FusedPreSlots[1] = (PreOps.size() > 1) ? PreOps[1] : nullptr;

      if (RemOps.empty()) {
        // Entire C1 fits into the fused mid-stop bundle!
        CandC1.Plan.NumBundles = 1;
        CandC1.Plan.Templates[0] = static_cast<uint8_t>(BaseMidT | 1U);
        CandC1.Plan.NumSlots[0] = 3;
        CandC1.Plan.SlotOpIdx[0][0] = -1;
        CandC1.Plan.SlotOpIdx[0][1] = PO.Slot1Idx;
        CandC1.Plan.SlotOpIdx[0][2] = PO.Slot2Idx;
        if (!fitsCycleDispersal(CandC1.Ops, CandC1.Plan, Limits,
                                /*Bundle0PostMidStop=*/true))
          continue;
      } else {
        // Remaining ops must fit cleanly into ONE single bundle!
        std::array<uint8_t, MaxCycleOps> RemPredMask;
        RemPredMask.fill(0);
        for (unsigned RI = 0; RI < RemOps.size(); ++RI) {
          for (unsigned RJ = 0; RJ < RI; ++RJ) {
            if (PredMask1[RemOrigIdx[RI]] & (1U << RemOrigIdx[RJ]))
              RemPredMask[RI] |= static_cast<uint8_t>(1U << RJ);
          }
        }
        CyclePlan RemPlan;
        if (!tryAssignTwoBundleTemplates(RemOps, RemPredMask, Limits, RemPlan,
                                         /*AllowTwoBundles=*/false,
                                         /*AllowMultiBranch=*/!PreserveOrder))
          continue;
        assert(RemPlan.NumBundles == 1);

        CandC1.Plan.NumBundles = 2;
        CandC1.Plan.Templates[0] = BaseMidT; // No EndStop; continues to B1.
        CandC1.Plan.Templates[1] = RemPlan.Templates[0];
        CandC1.Plan.NumSlots[0] = 3;
        CandC1.Plan.NumSlots[1] = RemPlan.NumSlots[0];
        CandC1.Plan.SlotOpIdx[0][0] = -1;
        CandC1.Plan.SlotOpIdx[0][1] = PO.Slot1Idx;
        CandC1.Plan.SlotOpIdx[0][2] = PO.Slot2Idx;
        for (unsigned S = 0; S < 3; ++S) {
          int8_t RIdx = RemPlan.SlotOpIdx[0][S];
          CandC1.Plan.SlotOpIdx[1][S] =
              (RIdx >= 0) ? static_cast<int8_t>(RemOrigIdx[RIdx]) : -1;
        }
        if (!fitsCycleDispersal(CandC1.Ops, CandC1.Plan, Limits,
                                /*Bundle0PostMidStop=*/true))
          continue;
      }

      // Authoritative IA64MCChecker verification of C1's exact emitted order!
      IA64MCChecker TrialChecker = AfterC0Checker;
      if (!replayCycleOps(CandC1, TrialChecker))
        continue;
      TrialChecker.resetGroup();

      // Did fusing C0 + C1 strictly reduce total bundle count?
      // Before: 1 (C0 tail) + C1.Plan.NumBundles. After: CandC1.Plan.NumBundles.
      bool SavesNow = (CandC1.Plan.NumBundles < 1 + C1.Plan.NumBundles);
      Out.NewC1 = std::move(CandC1);
      Out.SavesBundleImmediately = SavesNow;
      Out.PostC1Checker = std::move(TrialChecker);
      return true;
    }

    return false;
  };

  IA64MCChecker RunningChecker = RegionStartChecker;
  for (unsigned K = 0; K + 1 < NumCycles; ++K) {
    uint8_t BaseMidT = 0;
    SmallVector<const DAGNode *, 2> PreOps;
    if (extractFusableTail(Cycles[K], BaseMidT, PreOps)) {
      FusionCandidate Cand1;
      if (tryBuildFusion(Cycles[K], Cycles[K + 1], BaseMidT, PreOps,
                         RunningChecker, Cand1)) {
        if (Cand1.SavesBundleImmediately) {
          --Cycles[K].Plan.NumBundles;
          Cycles[K + 1] = std::move(Cand1.NewC1);
          if (BaseMidT == 0x0A)
            ++NumMidStopFusionsMMI;
          else
            ++NumMidStopFusionsMII;
          // Advance RunningChecker through C[K] (now including PreOps in C[K+1]).
          if (Cycles[K].Plan.NumBundles > 0)
            replayCycleOps(Cycles[K], RunningChecker);
          for (const DAGNode *PreN : PreOps)
            RunningChecker.recordInstruction(PreN->TempMC, TII);
          RunningChecker.resetGroup();
          continue;
        }

        // Chained 3-cycle lookahead: C[K] + C[K+1] stayed neutral in bundle
        // count (1+1 -> 2), so check if Cand1's new sparse tail fuses with
        // C[K+2] to eliminate a full 16B bundle across 3 cycles (3 -> 2)!
        if (K + 2 < NumCycles) {
          uint8_t BaseMidT2 = 0;
          SmallVector<const DAGNode *, 2> PreOps2;
          if (extractFusableTail(Cand1.NewC1, BaseMidT2, PreOps2)) {
            // Recompute StartC1Checker (= post-C0 checker before Cand1).
            IA64MCChecker StartC1Checker = RunningChecker;
            if (Cycles[K].Plan.NumBundles == 2) {
              ScheduledCycle C0Prefix = Cycles[K];
              C0Prefix.Plan.NumBundles = 1;
              replayCycleOps(C0Prefix, StartC1Checker);
            }
            for (const DAGNode *PreN : PreOps)
              StartC1Checker.recordInstruction(PreN->TempMC, TII);
            StartC1Checker.resetGroup();

            FusionCandidate Cand2;
            if (tryBuildFusion(Cand1.NewC1, Cycles[K + 2], BaseMidT2, PreOps2,
                               StartC1Checker, Cand2) &&
                Cand2.SavesBundleImmediately) {
              --Cycles[K].Plan.NumBundles;
              --Cand1.NewC1.Plan.NumBundles;
              Cycles[K + 1] = std::move(Cand1.NewC1);
              Cycles[K + 2] = std::move(Cand2.NewC1);
              if (BaseMidT == 0x0A)
                ++NumMidStopFusionsMMI;
              else
                ++NumMidStopFusionsMII;
              if (BaseMidT2 == 0x0A)
                ++NumMidStopFusionsMMI;
              else
                ++NumMidStopFusionsMII;

              // Advance RunningChecker past C[K] and C[K+1], and skip K+1.
              RunningChecker = std::move(StartC1Checker);
              replayCycleOps(Cycles[K + 1], RunningChecker);
              for (const DAGNode *PreN : PreOps2)
                RunningChecker.recordInstruction(PreN->TempMC, TII);
              RunningChecker.resetGroup();
              ++K;
              continue;
            }
          }
        }
      }
    }

    // No fusion at K: advance RunningChecker through C[K]'s current ops.
    replayCycleOps(Cycles[K], RunningChecker);
    RunningChecker.resetGroup();
    for (const DAGNode *N : Cycles[K].Ops) {
      if (N->IsChkS) {
        RunningChecker.clearPredRelations();
        break;
      }
    }
  }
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

  // Run post-scheduling mid-bundle stop fusion (.m;mi and .mi;i) within this
  // region (skipped at -O0; preserves strict order in FrameSetup prologues).
  if (!OptNone && Cycles.size() >= 2)
    fuseMidBundleStops(Cycles, RegionMetas, PreserveOrder, RegionStartChecker,
                       BatchAA);

  bool Reordered = false;
  unsigned PrevOrigIdx = 0;
  bool FirstReal = true;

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
          if (MI->getOpcode() == IA64::PSEUDO_CHK_S_GR) {
            IA64::UnitKind SlotUnit =
                (IsMLX && S == 1) ? IA64::UnitX : TI.SlotUnits[S];
            assert((SlotUnit == IA64::UnitM || SlotUnit == IA64::UnitI) &&
                   "PSEUDO_CHK_S_GR must land in an M or I slot");
            if (SlotUnit == IA64::UnitI) {
              MI->setDesc(TII.get(IA64::PSEUDO_CHK_S_I));
              ++NumChkSIEmitted;
            } else {
              MI->setDesc(TII.get(IA64::PSEUDO_CHK_S_M));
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

    // Never touch FrameSetup / FrameDestroy / MLX / mid-stop bundles on Pred.
    PlannedBundle &PredPB = PredState.Bundles.back();
    if (PredPB.IsFrameSetup || PredPB.IsFrameDestroy || PredPB.NumSlots != 3)
      continue;
    const IA64::TemplateInfo &PredTI = IA64::getTemplateInfo(PredPB.Template);
    if (PredTI.SlotUnits[1] == IA64::UnitL || PredTI.MidStopSlot >= 0)
      continue;

    // Require at least one open non-B NOP slot in PredPB.
    auto countOpenNonBNopSlots = [](const PlannedBundle &PB) -> unsigned {
      const IA64::TemplateInfo &TI = IA64::getTemplateInfo(PB.Template);
      unsigned Cnt = 0;
      for (unsigned S = 0; S < PB.NumSlots; ++S)
        if (PB.IsNopSlot[S] && TI.SlotUnits[S] != IA64::UnitB)
          ++Cnt;
      return Cnt;
    };
    if (countOpenNonBNopSlots(PredPB) == 0)
      continue;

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
          IA64::isCountedBranch(PTS)) {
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
        (Pred == &MF.front() || Pred->isEHPad() || Pred->hasAddressTaken() ||
         PredState.HasLeadingEHLabel);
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
        if (SinkOpSafe && !FirstPB.IsFrameSetup && !FirstPB.IsFrameDestroy &&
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
    }

    // Try hoisting up to 2 leading ops from B's first bundle into PredPB.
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
      bool FirstCycleHasChkS = false;
      for (unsigned S = 0; S < 3; ++S) {
        if (!FirstPB.IsNopSlot[S] &&
            isChkSPseudoOpc(FirstPB.Slots[S]->getOpcode())) {
          FirstCycleHasChkS = true;
          break;
        }
      }
      if (!FirstCycleHasChkS && BState.Bundles.size() >= 2 &&
          (FirstPB.Template & 1U) == 0) {
        const PlannedBundle &SecPB = BState.Bundles[1];
        for (unsigned S = 0; S < SecPB.NumSlots; ++S) {
          if (!SecPB.IsNopSlot[S] &&
              isChkSPseudoOpc(SecPB.Slots[S]->getOpcode())) {
            FirstCycleHasChkS = true;
            break;
          }
        }
      }
      if (FirstCycleHasChkS)
        break;
      unsigned FirstGroupEnd =
          (FirstTI.MidStopSlot >= 0)
              ? static_cast<unsigned>(FirstTI.MidStopSlot + 1)
              : 3U;

      SmallVector<MachineInstr *, 3> EarlierUnhoisted;
      bool HoistedOne = false;

      for (unsigned S = 0; S < FirstGroupEnd; ++S) {
        if (FirstPB.IsNopSlot[S])
          continue;
        MachineInstr *CandMI = FirstPB.Slots[S];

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
        HoistedOne = !EmptiedFirstPB;
        break;
      }

      if (!HoistedOne)
        break;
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

      if (MetaMI->isDebugInstr() || MetaMI->isTerminator()) {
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

  // Phase 1: Per-MBB cycle scheduling, multi-way branch packing, and
  // intra-region mid-bundle stop fusion (leaving bundles unfinalized so
  // cross-block predecessor NOP-slot filling can hoist cleanly).
  for (MachineBasicBlock &MBB : MF) {
    MachinePredicateGraph MPG;
    if (!OptNone)
      MPG.build(MBB, TII, TRI);

    IA64MCChecker Checker;
    Checker.setItanium1(STI.isItanium1());

    SmallVector<MachineInstr *, 32> RegionInsts;
    SmallVector<PendingMeta, 8> RegionMetas;
    MBBScheduleState &State = MBBStates[&MBB];

    bool PrevWasFrameSetup = false;
    PrologueCarryOver CarryOver;

    auto flushRegion = [&](MachineBasicBlock::instr_iterator RunEnd,
                           bool FollowedByBody = false) {
      if (RegionInsts.empty()) {
        RegionMetas.clear();
        if (!FollowedByBody && CarryOver.Active) {
          CarryOver.Active = false;
          Checker.resetGroup();
        }
        return;
      }
      // Keep FrameSetup prologue ops and -O0/optnone functions in strict
      // program order (still packed tightly into 2-bundle 6-wide cycles).
      bool PreserveOrder = OptNone || PrevWasFrameSetup;
      bool Reordered = scheduleRegion(
          MBB, RegionInsts, RegionMetas, RunEnd, PreserveOrder,
          PrevWasFrameSetup, FollowedByBody, CarryOver, MPG, Checker, BAAPtr,
          State);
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

      // Never mix SCRA prologue FrameSetup ops with body ops in the same
      // region or 128-bit bundle.
      const bool CurIsFrameSetup = MI.getFlag(MachineInstr::FrameSetup);
      if (!RegionInsts.empty() && PrevWasFrameSetup != CurIsFrameSetup)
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

      // Keep consecutive terminators in the same scheduling region so up to 3
      // branches pack into .mbb/.bbb! Flush after a non-terminator call unless
      // the next real instruction is a predicated call mutually exclusive with
      // EVERY prior non-terminator call in the trailing call run (up to MaxB).
      if (MI.isCall() && !MI.isTerminator()) {
        bool NextIsMutexCall = false;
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
                NextIsMutexCall = true;
            }
            break;
          }
        }
        if (!NextIsMutexCall)
          flushRegion(It.getInstrIterator());
      } else if (OptNone && isRegionTerminatingOp(MI)) {
        flushRegion(It.getInstrIterator());
      }
    }

    flushRegion(MBB.instr_end());
  }

  // Phase 2: Cross-block single-predecessor NOP-slot filling.
  if (fillPredecessorNopSlots(MBBStates, BAAPtr))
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
    AU.setPreservesCFG();
    MachineFunctionPass::getAnalysisUsage(AU);
  }

  bool runOnMachineFunction(MachineFunction &MF) override {
    AliasAnalysis *AA = &getAnalysis<AAResultsWrapperPass>().getAAResults();
    IA64VLIWBundlerScheduler Sched(MF, AA);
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

  IA64VLIWBundlerScheduler Sched(MF, AA);
  if (!Sched.run())
    return PreservedAnalyses::all();

  auto PA = getMachineFunctionPassPreservedAnalyses();
  PA.preserveSet<CFGAnalyses>();
  return PA;
}
