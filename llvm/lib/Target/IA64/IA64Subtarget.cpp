//===-- IA64Subtarget.cpp - IA-64 Subtarget Information -------------------===//
//
// Part of the LLVM Project, under the Apache License v2.0 with LLVM Exceptions.
// See https://llvm.org/LICENSE.txt for license information.
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
//
//===----------------------------------------------------------------------===//
//
// Implements the IA-64 (Intel Itanium) specific subclass of
// TargetSubtargetInfo.
//
//===----------------------------------------------------------------------===//

#include "IA64Subtarget.h"
#include "IA64.h"
#include "IA64TargetMachine.h"
#include "MCTargetDesc/IA64BaseInfo.h"
#include "llvm/CodeGen/LibcallLoweringInfo.h"
#include "llvm/CodeGen/MachineFrameInfo.h"
#include "llvm/CodeGen/MachineMemOperand.h"
#include "llvm/CodeGen/MachinePipeliner.h"
#include "llvm/CodeGen/MachineScheduler.h"
#include "llvm/CodeGen/MacroFusion.h"
#include "llvm/CodeGen/PseudoSourceValue.h"
#include "llvm/CodeGen/ScheduleDAGMutation.h"
#include <algorithm>
#include <optional>

#define DEBUG_TYPE "ia64-subtarget"

#define GET_SUBTARGETINFO_TARGET_DESC
#define GET_SUBTARGETINFO_CTOR
#include "IA64GenSubtargetInfo.inc"

using namespace llvm;

IA64Subtarget::IA64Subtarget(const Triple &TT, StringRef CPU, StringRef TuneCPU,
                             StringRef FS, const IA64TargetMachine &TM)
    : IA64GenSubtargetInfo(TT, CPU.empty() ? "generic" : CPU,
                           TuneCPU.empty() ? (CPU.empty() ? "generic" : CPU)
                                           : TuneCPU,
                           FS),
      InstrInfo(initializeSubtargetDependencies(CPU, TuneCPU, FS)),
      FrameLowering(*this), TLInfo(TM, *this), TSInfo() {}

IA64Subtarget &
IA64Subtarget::initializeSubtargetDependencies(StringRef CPU, StringRef TuneCPU,
                                               StringRef FS) {
  std::string CPUName = CPU.empty() ? std::string("generic") : std::string(CPU);
  std::string TuneName = TuneCPU.empty() ? CPUName : std::string(TuneCPU);
  ParseSubtargetFeatures(CPUName, TuneName, FS);
  IsMontecitoOrTukwila =
      (TuneName == "montecito" || TuneName == "montvale" ||
       TuneName == "itanium2-p9000" || TuneName == "tukwila");
  return *this;
}

bool IA64Subtarget::enableMachinePipeliner() const {
  return isIA64PipelinerEnabled();
}

void IA64Subtarget::overridePipelinerPolicy(
    MachinePipelinerPolicy &Policy) const {
  // Limit pipelined kernel register pressure so SWP schedules do not spill
  // inside the kernel or inflate stacked RSE frame size.
  Policy.ShouldLimitRegPressure = true;
}

void IA64Subtarget::overrideSchedPolicy(MachineSchedPolicy &Policy,
                                        const SchedRegion & /*Region*/) const {
  // Bidirectional latency-driven scheduling maximizes 6-wide / 12-wide EPIC
  // instruction-group ILP across IA-64's large 128-GR / 128-FR register files.
  Policy.OnlyTopDown = false;
  Policy.OnlyBottomUp = false;
  Policy.DisableLatencyHeuristic = false;
}

void IA64Subtarget::overridePostRASchedPolicy(
    MachineSchedPolicy &Policy, const SchedRegion & /*Region*/) const {
  // Top-down post-RA scheduling aligns directly with IA-64's strictly in-order
  // front-end dispersal and downstream VLIW bundling pass.
  Policy.OnlyTopDown = true;
  Policy.OnlyBottomUp = false;
  Policy.DisableLatencyHeuristic = false;
}

void IA64Subtarget::getCriticalPathRCs(RegClassVector &CriticalPathRCs) const {
  CriticalPathRCs.clear();
  // Leave CriticalPathRCs empty: IA64TargetMachine binds post-RA ANTIDEP_ALL
  // strictly to a scratch-only RegisterClassInfo (GR_SCRATCH + PR_SCRATCH +
  // FR_SCRATCH), so aggressive anti-dep breaking can eliminate all GR/PR/FR
  // false WAW/WAR chains across volatile scratch registers without ever
  // allocating stacked locals (`sof`), callee-saved registers, or rotating FRs.
}

namespace {

bool isIA64IntCmpForFusion(unsigned Opc) {
  switch (Opc) {
  case IA64::CMP_EQ:
  case IA64::CMP_EQ_UNC:
  case IA64::CMP_EQ_AND:
  case IA64::CMP_NE_AND:
  case IA64::CMP_EQ_OR:
  case IA64::CMP_NE_OR:
  case IA64::CMP_EQ_OR_ANDCM:
  case IA64::CMP_NE_OR_ANDCM:
  case IA64::CMP_LT:
  case IA64::CMP_LT_UNC:
  case IA64::CMP_LTU:
  case IA64::CMP_LTU_UNC:
  case IA64::CMP_EQ_IMM:
  case IA64::CMP_EQ_UNC_IMM:
  case IA64::CMP_EQ_AND_IMM:
  case IA64::CMP_NE_AND_IMM:
  case IA64::CMP_EQ_OR_IMM:
  case IA64::CMP_NE_OR_IMM:
  case IA64::CMP_LT_IMM:
  case IA64::CMP_LT_UNC_IMM:
  case IA64::CMP_LTU_IMM:
  case IA64::CMP_LTU_UNC_IMM:
  case IA64::CMP_GT_AND_Z:
  case IA64::CMP_LE_AND_Z:
  case IA64::CMP_GE_AND_Z:
  case IA64::CMP_LT_AND_Z:
  case IA64::CMP_GT_OR_Z:
  case IA64::CMP_LE_OR_Z:
  case IA64::CMP_GE_OR_Z:
  case IA64::CMP_LT_OR_Z:
  case IA64::CMP4_EQ:
  case IA64::CMP4_EQ_UNC:
  case IA64::CMP4_EQ_AND:
  case IA64::CMP4_NE_AND:
  case IA64::CMP4_EQ_OR:
  case IA64::CMP4_NE_OR:
  case IA64::CMP4_LT:
  case IA64::CMP4_LT_UNC:
  case IA64::CMP4_LTU:
  case IA64::CMP4_LTU_UNC:
  case IA64::CMP4_EQ_IMM:
  case IA64::CMP4_EQ_UNC_IMM:
  case IA64::CMP4_EQ_AND_IMM:
  case IA64::CMP4_NE_AND_IMM:
  case IA64::CMP4_EQ_OR_IMM:
  case IA64::CMP4_NE_OR_IMM:
  case IA64::CMP4_LT_IMM:
  case IA64::CMP4_LT_UNC_IMM:
  case IA64::CMP4_LTU_IMM:
  case IA64::CMP4_LTU_UNC_IMM:
  case IA64::CMP4_GT_AND_Z:
  case IA64::CMP4_LE_AND_Z:
  case IA64::CMP4_GE_AND_Z:
  case IA64::CMP4_LT_AND_Z:
  case IA64::CMP4_GT_OR_Z:
  case IA64::CMP4_LE_OR_Z:
  case IA64::CMP4_GE_OR_Z:
  case IA64::CMP4_LT_OR_Z:
  case IA64::TBIT_Z:
  case IA64::TBIT_Z_UNC:
  case IA64::TBIT_Z_AND:
  case IA64::TBIT_NZ_AND:
  case IA64::TBIT_Z_OR:
  case IA64::TBIT_NZ_OR:
  case IA64::TNAT_Z:
  case IA64::TNAT_Z_UNC:
  case IA64::TF_Z:
  case IA64::TF_Z_UNC:
  case IA64::PSEUDO_CMP_PAR_RR:
  case IA64::PSEUDO_CMP_PAR_IMM:
  case IA64::PSEUDO_CMP_PAR_Z:
  case IA64::PSEUDO_TBIT_PAR:
  case IA64::PSEUDO_CMP_PAR_OR_ANDCM_RR:
  case IA64::PSEUDO_CMP_PAR_OR_ANDCM_IMM:
  case IA64::PSEUDO_CMP_PAR_OR_ANDCM_Z:
  case IA64::PSEUDO_TBIT_PAR_OR_ANDCM:
    return true;
  default:
    return false;
  }
}

bool isIA64MovToBrForFusion(unsigned Opc) {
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

bool isIA64CondBrForFusion(const MachineInstr &MI) {
  unsigned Opc = MI.getOpcode();
  if (Opc == IA64::PSEUDO_BR_COND || Opc == IA64::PSEUDO_RET_COND)
    return true;
  if (!MI.isBranch() || MI.isIndirectBranch() || MI.isBarrier())
    return false;
  int PIdx = MI.findFirstPredOperandIdx();
  return PIdx != -1 && MI.getOperand(PIdx).isReg() &&
         MI.getOperand(PIdx).getReg() != IA64::P0;
}

bool isIA64BrRegConsumerForFusion(const MachineInstr &MI) {
  if (MI.isIndirectBranch() || MI.isReturn())
    return true;
  if (MI.isCall() && !MI.isPseudo()) {
    for (const MachineOperand &MO : MI.uses())
      if (MO.isReg() && IA64::BRRegClass.contains(MO.getReg()))
        return true;
  }
  return false;
}

/// Macro-fusion predicate pairing IA-64 zero-cycle bypasses (`cmp -> br`,
/// `mov b -> br`) and ELF linker-relaxable `addl @ltoffx + ld8.mov`.
bool shouldScheduleIA64Adjacent(const TargetInstrInfo & /*TII*/,
                                       const TargetSubtargetInfo & /*STI*/,
                                       const MachineInstr *FirstMI,
                                       const MachineInstr &SecondMI,
                                       const SDep *Dep) {
  if (FirstMI && isNonDataDep(Dep))
    return false;

  // 1. 0-cycle integer compare -> conditional branch bypass.
  if (isIA64CondBrForFusion(SecondMI))
    return !FirstMI || isIA64IntCmpForFusion(FirstMI->getOpcode());

  // 2. 0-cycle `mov bN = rM` -> indirect branch / call / return bypass.
  if (isIA64BrRegConsumerForFusion(SecondMI))
    return !FirstMI || isIA64MovToBrForFusion(FirstMI->getOpcode());

  // 3. ELF linker-relaxable GOT pair: `addl r = @ltoffx(sym), gp` + `ld8.mov`.
  if (SecondMI.getOpcode() == IA64::LD8_MOV)
    return !FirstMI || FirstMI->getOpcode() == IA64::ADDL;

  return false;
}

bool isIA64IntLoadOpc(unsigned Opc) {
  switch (Opc) {
#define IA64_INT_LD_CASES(BASE)                                                \
  case IA64::BASE:                                                             \
  case IA64::BASE##_NT1:                                                       \
  case IA64::BASE##_NTA:                                                       \
  case IA64::BASE##_REG:                                                       \
  case IA64::BASE##_NT1_REG:                                                   \
  case IA64::BASE##_NTA_REG:                                                   \
  case IA64::BASE##_IMM:                                                       \
  case IA64::BASE##_NT1_IMM:                                                   \
  case IA64::BASE##_NTA_IMM:

  IA64_INT_LD_CASES(LD1)
  IA64_INT_LD_CASES(LD2)
  IA64_INT_LD_CASES(LD4)
  IA64_INT_LD_CASES(LD8)
  IA64_INT_LD_CASES(LD1_S)
  IA64_INT_LD_CASES(LD2_S)
  IA64_INT_LD_CASES(LD4_S)
  IA64_INT_LD_CASES(LD8_S)
  IA64_INT_LD_CASES(LD1_A)
  IA64_INT_LD_CASES(LD2_A)
  IA64_INT_LD_CASES(LD4_A)
  IA64_INT_LD_CASES(LD8_A)
  IA64_INT_LD_CASES(LD1_SA)
  IA64_INT_LD_CASES(LD2_SA)
  IA64_INT_LD_CASES(LD4_SA)
  IA64_INT_LD_CASES(LD8_SA)
  IA64_INT_LD_CASES(LD1_BIAS)
  IA64_INT_LD_CASES(LD2_BIAS)
  IA64_INT_LD_CASES(LD4_BIAS)
  IA64_INT_LD_CASES(LD8_BIAS)
  IA64_INT_LD_CASES(LD1_ACQ)
  IA64_INT_LD_CASES(LD2_ACQ)
  IA64_INT_LD_CASES(LD4_ACQ)
  IA64_INT_LD_CASES(LD8_ACQ)
  IA64_INT_LD_CASES(LD8_FILL)
  IA64_INT_LD_CASES(LD1_C_CLR)
  IA64_INT_LD_CASES(LD2_C_CLR)
  IA64_INT_LD_CASES(LD4_C_CLR)
  IA64_INT_LD_CASES(LD8_C_CLR)
  IA64_INT_LD_CASES(LD1_C_NC)
  IA64_INT_LD_CASES(LD2_C_NC)
  IA64_INT_LD_CASES(LD4_C_NC)
  IA64_INT_LD_CASES(LD8_C_NC)
  IA64_INT_LD_CASES(LD1_C_CLR_ACQ)
  IA64_INT_LD_CASES(LD2_C_CLR_ACQ)
  IA64_INT_LD_CASES(LD4_C_CLR_ACQ)
  IA64_INT_LD_CASES(LD8_C_CLR_ACQ)
#undef IA64_INT_LD_CASES
  case IA64::LD8_MOV:
    return true;
  default:
    return false;
  }
}

bool isIA64AdvLoadOpc(unsigned Opc) {
  switch (Opc) {
#define IA64_ADV_LD_CASES(BASE)                                                \
  case IA64::BASE:                                                             \
  case IA64::BASE##_NT1:                                                       \
  case IA64::BASE##_NTA:                                                       \
  case IA64::BASE##_REG:                                                       \
  case IA64::BASE##_NT1_REG:                                                   \
  case IA64::BASE##_NTA_REG:                                                   \
  case IA64::BASE##_IMM:                                                       \
  case IA64::BASE##_NT1_IMM:                                                   \
  case IA64::BASE##_NTA_IMM:

  IA64_ADV_LD_CASES(LD1_A)
  IA64_ADV_LD_CASES(LD2_A)
  IA64_ADV_LD_CASES(LD4_A)
  IA64_ADV_LD_CASES(LD8_A)
  IA64_ADV_LD_CASES(LD1_SA)
  IA64_ADV_LD_CASES(LD2_SA)
  IA64_ADV_LD_CASES(LD4_SA)
  IA64_ADV_LD_CASES(LD8_SA)
  IA64_ADV_LD_CASES(LDFS_A)
  IA64_ADV_LD_CASES(LDFD_A)
  IA64_ADV_LD_CASES(LDFE_A)
  IA64_ADV_LD_CASES(LDF8_A)
  IA64_ADV_LD_CASES(LDFS_SA)
  IA64_ADV_LD_CASES(LDFD_SA)
  IA64_ADV_LD_CASES(LDFE_SA)
  IA64_ADV_LD_CASES(LDF8_SA)
#undef IA64_ADV_LD_CASES
  default:
    return false;
  }
}

/// Extract a comparable (BaseKind/ID, ByteOffset) pair for detecting Poulson
/// FLD same-set store-vs-store replay hazards (`VA[7:5]` equal, `VA[11:8]`
/// different).
std::optional<std::pair<int64_t, int64_t>>
getStoreBaseAndOffset(const MachineInstr &MI, const IA64InstrInfo &TII,
                      const MachineFrameInfo &MFI) {
  if (MI.hasOneMemOperand()) {
    const MachineMemOperand *MMO = *MI.memoperands_begin();
    if (const auto *PSV =
            dyn_cast_or_null<FixedStackPseudoSourceValue>(
                MMO->getPseudoValue())) {
      int FI = PSV->getFrameIndex();
      return std::make_pair(int64_t(-1),
                            MFI.getObjectOffset(FI) + MMO->getOffset());
    }
  }
  SmallVector<const MachineOperand *, 2> BaseOps;
  int64_t Off = 0;
  bool IsScal = false;
  LocationSize Width = LocationSize::beforeOrAfterPointer();
  if (TII.getMemOperandsWithOffsetWidth(MI, BaseOps, Off, IsScal, Width) &&
      !IsScal && BaseOps.size() == 1 && BaseOps[0]->isReg() &&
      BaseOps[0]->getReg().isPhysical()) {
    return std::make_pair(static_cast<int64_t>(BaseOps[0]->getReg().id()), Off);
  }
  return std::nullopt;
}

/// Post-RA scheduling DAG mutation enforcing IA-64 memory microarchitectural
/// spacing:
///  1. Separate `ld -> MADDR` address-use dependencies by >= 2 cycles (3 on
///     Itanium 1) to avoid Poulson 1-cycle MTOM stalls and Itanium 2+ address
///     bypass penalties.
///  2. Separate `st -> potentially-aliasing ld` ordering dependencies by >= 2
///     cycles on Poulson (>= 4 on Itanium 2-9300, >= 3 on Itanium 1) to avoid
///     store-buffer forwarding replays.
///  3. On Poulson, separate two FLD stores whose known offsets share `VA[7:5]`
///     with distinct `VA[11:8]` to avoid 5-cycle DET store-vs-store replays.
class IA64MemoryHazardMutation : public ScheduleDAGMutation {
public:
  void apply(ScheduleDAGInstrs *DAG) override {
    const auto &STI = DAG->MF.getSubtarget<IA64Subtarget>();
    const auto &TII = *STI.getInstrInfo();
    const MachineFrameInfo &MFI = DAG->MF.getFrameInfo();

    const unsigned MinLdAddrLat = STI.isItanium1() ? 3U : 2U;
    const unsigned MinStLdLat =
        STI.isPoulson() ? 2U : (STI.isItanium1() ? 3U : 4U);
    const bool IsPoulson = STI.isPoulson();

    const unsigned NumSUs = DAG->SUnits.size();
    for (unsigned I = 0; I < NumSUs; ++I) {
      SUnit &S0 = DAG->SUnits[I];
      const MachineInstr *MI0 = S0.getInstr();
      if (!MI0 || MI0->isDebugInstr() || MI0->isMetaInstruction())
        continue;

      // 0. Restore true `ld*.a / ldf*.a -> ld*.c.* / ldf*.c.*` load latency on
      // ALAT check pairs. ScheduleDAGInstrs assigns Latency=0 to extra implicit
      // uses (`ImplicitPseudoUse`) and Latency=1 to in-order Output edges,
      // which would otherwise under-report FP load latency (6/9 cyc -> 1 cyc)
      // and Merced int load latency (2 cyc -> 1 cyc).
      if (isIA64AdvLoadOpc(MI0->getOpcode())) {
        const TargetSchedModel *SM = DAG->getSchedModel();
        unsigned AdvLat = SM ? SM->computeInstrLatency(MI0) : 1U;
        if (AdvLat > 1U) {
          for (SDep &SuccDep : S0.Succs) {
            if (SuccDep.getKind() != SDep::Data &&
                SuccDep.getKind() != SDep::Output)
              continue;
            SUnit *SuccSU = SuccDep.getSUnit();
            const MachineInstr *SuccMI = SuccSU ? SuccSU->getInstr() : nullptr;
            if (!SuccMI || !IA64::isCheckLoad(SuccMI->getDesc().TSFlags))
              continue;
            if (SuccDep.getLatency() < AdvLat) {
              SuccDep.setLatency(AdvLat);
              for (SDep &PredDep : SuccSU->Preds) {
                if (PredDep.getSUnit() == &S0 &&
                    PredDep.getKind() == SuccDep.getKind() &&
                    PredDep.getReg() == SuccDep.getReg() &&
                    PredDep.getLatency() < AdvLat)
                  PredDep.setLatency(AdvLat);
              }
            }
          }
        }
      }

      // 1. Enforce `ld -> MADDR` latency on Data dependencies into memory ops.
      // For ALAT check loads (`ld*.c.*`), the preceding `ld*.a -> ld*.c.*` edge
      // already enforces `ld*.a` latency (1 cyc It2/Poulson, 2 cyc It1), so 1
      // additional cycle suffices to guarantee full `ld*.a -> MADDR` spacing.
      if (isIA64IntLoadOpc(MI0->getOpcode())) {
        const unsigned NeedAddrLat =
            IA64::isCheckLoad(MI0->getDesc().TSFlags) ? 1U : MinLdAddrLat;
        for (SDep &SuccDep : S0.Succs) {
          if (SuccDep.getKind() != SDep::Data)
            continue;
          SUnit *SuccSU = SuccDep.getSUnit();
          const MachineInstr *SuccMI = SuccSU ? SuccSU->getInstr() : nullptr;
          if (!SuccMI || !SuccMI->mayLoadOrStore())
            continue;
          SmallVector<const MachineOperand *, 2> BaseOps;
          int64_t Off = 0;
          bool IsScal = false;
          LocationSize Width = LocationSize::beforeOrAfterPointer();
          if (!TII.getMemOperandsWithOffsetWidth(*SuccMI, BaseOps, Off, IsScal,
                                                 Width) ||
              BaseOps.size() != 1 || !BaseOps[0]->isReg() ||
              BaseOps[0]->getReg() != SuccDep.getReg())
            continue;
          if (SuccDep.getLatency() < NeedAddrLat) {
            SuccDep.setLatency(NeedAddrLat);
            for (SDep &PredDep : SuccSU->Preds) {
              if (PredDep.getSUnit() == &S0 &&
                  PredDep.getKind() == SDep::Data &&
                  PredDep.getReg() == SuccDep.getReg() &&
                  PredDep.getLatency() < NeedAddrLat)
                PredDep.setLatency(NeedAddrLat);
            }
          }
        }
      }

      if (!MI0->mayStore())
        continue;

      // 2. Raise latency on existing `st -> potentially-aliasing ld` ordering
      // edges. Skip ALAT check loads (`ld*.c.*`), which check the ALAT on hit
      // without incurring a store-buffer forwarding stall.
      for (SDep &SuccDep : S0.Succs) {
        if (SuccDep.getKind() != SDep::Order)
          continue;
        SUnit *SuccSU = SuccDep.getSUnit();
        const MachineInstr *SuccMI = SuccSU ? SuccSU->getInstr() : nullptr;
        if (!SuccMI || !SuccMI->mayLoad() ||
            IA64::isCheckLoad(SuccMI->getDesc().TSFlags) ||
            TII.areMemAccessesTriviallyDisjoint(*MI0, *SuccMI))
          continue;
        if (SuccDep.getLatency() < MinStLdLat) {
          SuccDep.setLatency(MinStLdLat);
          for (SDep &PredDep : SuccSU->Preds) {
            if (PredDep.getSUnit() == &S0 &&
                PredDep.getKind() == SDep::Order &&
                PredDep.getLatency() < MinStLdLat)
              PredDep.setLatency(MinStLdLat);
          }
        }
      }

      // 3. On Poulson, avoid co-issuing two FLD stores with identical VA[7:5]
      // and differing VA[11:8] (5-cycle DET STORE_VS_STORE replay).
      if (IsPoulson) {
        auto BaseOff0 = getStoreBaseAndOffset(*MI0, TII, MFI);
        if (!BaseOff0)
          continue;
        unsigned WindowEnd = std::min(I + 16U, NumSUs);
        for (unsigned J = I + 1; J < WindowEnd; ++J) {
          SUnit &S1 = DAG->SUnits[J];
          const MachineInstr *MI1 = S1.getInstr();
          if (!MI1 || !MI1->mayStore())
            continue;
          auto BaseOff1 = getStoreBaseAndOffset(*MI1, TII, MFI);
          if (!BaseOff1 || BaseOff0->first != BaseOff1->first)
            continue;
          uint64_t Off0 = static_cast<uint64_t>(BaseOff0->second);
          uint64_t Off1 = static_cast<uint64_t>(BaseOff1->second);
          if (((Off0 >> 5) & 0x7ULL) == ((Off1 >> 5) & 0x7ULL) &&
              ((Off0 >> 8) & 0xFULL) != ((Off1 >> 8) & 0xFULL)) {
            if (!DAG->IsReachable(&S0, &S1) && !DAG->IsReachable(&S1, &S0)) {
              SDep Dep(&S0, SDep::Artificial);
              Dep.setLatency(1);
              DAG->addEdge(&S1, Dep);
            }
          }
        }
      }
    }
  }
};

} // end anonymous namespace

std::unique_ptr<ScheduleDAGMutation>
IA64Subtarget::createMacroFusionDAGMutation() {
  return llvm::createMacroFusionDAGMutation(shouldScheduleIA64Adjacent);
}

std::unique_ptr<ScheduleDAGMutation>
IA64Subtarget::createMemoryHazardDAGMutation() {
  return std::make_unique<IA64MemoryHazardMutation>();
}

void IA64Subtarget::initLibcallLoweringInfo(LibcallLoweringInfo &Info) const {
  Info.setLibcallImpl(RTLIB::MEMCPY, RTLIB::impl_memcpy);
  Info.setLibcallImpl(RTLIB::MEMMOVE, RTLIB::impl_memmove);
  Info.setLibcallImpl(RTLIB::MEMSET, RTLIB::impl_memset);

  if (getTargetTriple().isWindowsMSVCEnvironment()) {
    Info.setLibcallImpl(RTLIB::STACK_CHECK_GUARD,
                        RTLIB::impl___security_cookie);
    Info.setLibcallImpl(RTLIB::SECURITY_CHECK_COOKIE,
                        RTLIB::impl___security_check_cookie);
  } else {
    Info.setLibcallImpl(RTLIB::STACK_CHECK_GUARD,
                        RTLIB::impl___stack_chk_guard);
    Info.setLibcallImpl(RTLIB::STACKPROTECTOR_CHECK_FAIL,
                        RTLIB::impl___stack_chk_fail);
  }
}
