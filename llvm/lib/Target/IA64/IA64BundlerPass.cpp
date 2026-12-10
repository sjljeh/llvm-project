//===-- IA64BundlerPass.cpp - IA-64 128-Bit Bundle Packetizer Pass --------===//
//
// Part of the LLVM Project, under the Apache License v2.0 with LLVM Exceptions.
// See https://llvm.org/LICENSE.txt for license information.
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
//
//===----------------------------------------------------------------------===//
//
// Post-stop-bit pre-emit EPIC VLIW packetizer pass that packs stop-delimited
// IA-64 instruction sequences into legal 128-bit TargetOpcode::BUNDLE packets
// using all 24 valid 5-bit bundle templates (including MLX 2-slot bundles and
// M;;MI / MI;;I intra-bundle stop templates):
//   - Template-aware intra-group packer (bounded beam search over exact
//     dependency DAGs for groups <= 12 ops, chunked for larger groups) that
//     packs instructions into minimal-cycle, minimal-bundle valid templates
//   - Transparent debug/meta-instruction handling (`DBG_VALUE*`, `KILL`,
//     `IMPLICIT_DEF`, `CFI_INSTRUCTION`) so `-g` produces identical bundles
//   - Unified K=3 vs K=2 vs K=1 scoring that avoids costly mid-bundle stops
//     in bundle 0 on Itanium 2/9100/9300 unless optimizing for size
//   - Microarchitecture-accurate asymmetric port dispersal tracking for
//     Itanium 1 (Merced), Itanium 2 (McKinley/Madison), Itanium 9100/9300
//     (Montecito/Tukwila), and Itanium 9500 (Poulson)
//   - DV-verified `.mbb` multi-way branch packing on Itanium 2+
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
#include "llvm/ADT/SmallVector.h"
#include "llvm/CodeGen/MFPropsModifier.h"
#include "llvm/CodeGen/MachineBasicBlock.h"
#include "llvm/CodeGen/MachineFunction.h"
#include "llvm/CodeGen/MachineFunctionPass.h"
#include "llvm/CodeGen/MachineInstrBuilder.h"
#include "llvm/CodeGen/MachineInstrBundle.h"
#include "llvm/CodeGen/MachineMemOperand.h"
#include "llvm/CodeGen/MachinePassManager.h"
#include "llvm/IR/Function.h"
#include "llvm/MC/MCInst.h"
#include "llvm/PassRegistry.h"
#include "llvm/Support/ErrorHandling.h"
#include "llvm/Support/MathExtras.h"
#include <algorithm>
#include <array>
#include <cassert>
#include <cstdint>
#include <iterator>
#include <limits>
#include <string>
#include <utility>

#define DEBUG_TYPE "ia64-bundler"

using namespace llvm;

namespace {

enum class MicroArch : uint8_t {
  Merced,
  Itanium2,
  MontecitoTukwila,
  Poulson,
};

struct DispersalLimits {
  MicroArch Arch = MicroArch::Itanium2;
  unsigned MaxBundlesPerCycle = 2;
  unsigned MaxM = 4;
  unsigned MaxTrueM = 4;
  unsigned MaxM0 = 1;
  unsigned MaxM2 = 1;
  unsigned MaxM01 = 2;
  unsigned MaxM23 = 2;
  unsigned MaxI = 2;
  unsigned MaxTrueI = 2;
  unsigned MaxI0 = 1;
  unsigned MaxALU = 6;
  unsigned MaxF = 2;
  unsigned MaxF0 = 2;
  unsigned MaxB = 3;
  unsigned MaxB2 = 3;
  bool DynamicAToM = true;
  bool PreferMMALUInI = false;
  bool FourthBundleBranchOnly = false;
  bool NopsConsumePorts = false;
  bool MMFAlwaysSplits = false;
  bool AvoidBBB = false;
  bool AvoidEvenMII = false;
  bool OptSize = false;
};

DispersalLimits getDispersalLimits(const IA64Subtarget &STI, bool OptSize) {
  DispersalLimits L;
  L.OptSize = OptSize;
  if (STI.isPoulson()) {
    // Itanium 9500 (Poulson): 12-wide (4 bundles/cycle, "9+3" rule),
    // 2M (M0/M1 unified) + 2I (I0/I1) + 2A (A0/A1) + 2F + 3B + 1N (squashed).
    L.Arch = MicroArch::Poulson;
    L.MaxBundlesPerCycle = 4;
    L.MaxM = 4;
    L.MaxTrueM = 2;
    L.MaxM0 = 1;
    L.MaxM2 = 2;
    L.MaxM01 = 2;
    L.MaxM23 = 2;
    L.MaxI = 4;
    L.MaxTrueI = 2;
    L.MaxI0 = 1;
    L.MaxALU = 6;
    L.MaxF = 2;
    L.MaxF0 = 2;
    L.MaxB = 3;
    L.MaxB2 = 1;
    L.DynamicAToM = true;
    L.PreferMMALUInI = true;
    L.FourthBundleBranchOnly = true;
    L.NopsConsumePorts = false;
    L.MMFAlwaysSplits = false;
    L.AvoidBBB = true;
    L.AvoidEvenMII = true;
  } else if (STI.isItanium1()) {
    // Itanium 1 (Merced): 6-wide (2 bundles/cycle), 2M + 2I + 2F + 3B;
    // NOPs consume execution ports; `.mmf` always splits.
    L.Arch = MicroArch::Merced;
    L.MaxBundlesPerCycle = 2;
    L.MaxM = 2;
    L.MaxTrueM = 2;
    L.MaxM0 = 1;
    L.MaxM2 = 2;
    L.MaxM01 = 2;
    L.MaxM23 = 2;
    L.MaxI = 2;
    L.MaxTrueI = 2;
    L.MaxI0 = 1;
    L.MaxALU = 4;
    L.MaxF = 2;
    L.MaxF0 = 1;
    L.MaxB = 3;
    L.MaxB2 = 3;
    L.DynamicAToM = false;
    L.PreferMMALUInI = false;
    L.FourthBundleBranchOnly = false;
    L.NopsConsumePorts = true;
    L.MMFAlwaysSplits = true;
    L.AvoidBBB = true;
    L.AvoidEvenMII = false;
  } else {
    // Itanium 2 (McKinley/Madison) / Montecito (9100) / Tukwila (9300):
    // 6-wide (2 bundles/cycle), 4M (M0/M1 + M2/M3) + 2I + 2F + 3B with
    // dynamic A->M steering.
    L.Arch = STI.isMontecitoOrTukwila() ? MicroArch::MontecitoTukwila
                                        : MicroArch::Itanium2;
    L.MaxBundlesPerCycle = 2;
    L.MaxM = 4;
    L.MaxTrueM = 4;
    L.MaxM0 = 1;
    L.MaxM2 = 1;
    L.MaxM01 = 2;
    L.MaxM23 = 2;
    L.MaxI = 2;
    L.MaxTrueI = 2;
    L.MaxI0 = 1;
    L.MaxALU = 6;
    L.MaxF = 2;
    L.MaxF0 = 2;
    L.MaxB = 3;
    L.MaxB2 = 3;
    L.DynamicAToM = true;
    L.PreferMMALUInI = false;
    L.FourthBundleBranchOnly = false;
    L.NopsConsumePorts = false;
    L.MMFAlwaysSplits = false;
    L.AvoidBBB = false;
    L.AvoidEvenMII = false;
  }
  return L;
}

struct DispersalState {
  unsigned BundlesInCycle = 0;
  unsigned TemplateM = 0;
  unsigned TemplateI = 0;
  unsigned TemplateF = 0;
  unsigned TemplateB = 0;
  unsigned TrueM = 0;
  unsigned M0Only = 0;
  unsigned M2Only = 0;
  unsigned M01Only = 0;
  unsigned M23Only = 0;
  unsigned TrueI = 0;
  unsigned I0Only = 0;
  unsigned UsedMMALU = 0;
  unsigned TotalALU = 0;
  unsigned SteerableAInI = 0;
  unsigned UsedF = 0;
  unsigned F0Only = 0;
  unsigned UsedB = 0;
  unsigned B2Only = 0;

  void reset() { *this = DispersalState{}; }
};

struct PendingInst {
  MachineInstr *MI = nullptr;
  IA64::UnitKind Unit = IA64::UnitNone;
  uint64_t TSFlags = 0;
  bool StopAfter = false;
  bool MustBeFirst = false;
  bool MustBeLast = false;
  bool MustBeSlot2 = false;
  bool IsM0Only = false;
  bool IsM2Only = false;
  bool IsM01Only = false;
  bool IsM23Only = false;
  bool IsI0Only = false;
  bool IsF0Only = false;
  bool IsB2Only = false;
  bool IsA9A10MMALU = false;
  bool IsRealBranch = false;
  bool IsNopX = false;
  uint8_t QualPred = 0;
  uint64_t QualPredMutex = 0;
};

struct BundleMatch {
  uint8_t Template = 0x09;
  unsigned Count = 0;
  unsigned Slots[3] = {0, 0, 0};
  bool EndsGroup = true;
};

// All 12 valid even base templates (bit 0 = EndStop).
constexpr uint8_t AllBaseTemplates[] = {
    0x08, // .mmi
    0x00, // .mii
    0x0C, // .mfi
    0x0E, // .mmf
    0x10, // .mib
    0x18, // .mmb
    0x1C, // .mfb
    0x12, // .mbb
    0x16, // .bbb
    0x04, // .mlx
    0x0A, // .m;mi (mid-stop after slot 0)
    0x02, // .mi;i (mid-stop after slot 1)
};

// Non-mid-stop base templates considered by the intra-group packer.
constexpr uint8_t GroupPackTemplates[] = {
    0x08, // .mmi
    0x00, // .mii
    0x0C, // .mfi
    0x0E, // .mmf
    0x04, // .mlx
    0x18, // .mmb
    0x10, // .mib
    0x1C, // .mfb
    0x12, // .mbb
    0x16, // .bbb
};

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

/// Hard bundle barriers that must flush pending bundles and remain outside
/// 128-bit packets (`INLINEASM`, `INLINEASM_BR`, `EH_LABEL`, `GC_LABEL`,
/// `ANNOTATION_LABEL`, pre-bundled instructions).
bool isHardBundleBarrier(const MachineInstr &MI) {
  return MI.isInlineAsm() || MI.isPosition() || MI.isBundle();
}

/// Debug and meta instructions (`DBG_VALUE*`, `DBG_LABEL`, `KILL`,
/// `IMPLICIT_DEF`, `CFI_INSTRUCTION`, etc.) that must NOT flush `Pending` or
/// alter bundle packing so `-g` produces identical bundles to non-`-g`.
bool isTransparentMeta(const MachineInstr &MI) {
  return MI.isDebugInstr() || MI.isImplicitDef() || MI.isKill() ||
         MI.isCFIInstruction() || MI.isMetaInstruction() || MI.isTransient();
}

bool isConstantHardwiredReg(MCRegister Reg) {
  return Reg == IA64::R0 || Reg == IA64::F0 || Reg == IA64::F1 ||
         Reg == IA64::P0;
}

bool isA9A10MMALUOpcode(unsigned Opc) {
  switch (Opc) {
  case IA64::PADD1:
  case IA64::PADD1_SSS:
  case IA64::PADD1_UUU:
  case IA64::PADD1_UUS:
  case IA64::PSUB1:
  case IA64::PSUB1_SSS:
  case IA64::PSUB1_UUU:
  case IA64::PSUB1_UUS:
  case IA64::PAVG1:
  case IA64::PAVG1_RAZ:
  case IA64::PAVGSUB1:
  case IA64::PCMP1_EQ:
  case IA64::PCMP1_GT:
  case IA64::PADD2:
  case IA64::PADD2_SSS:
  case IA64::PADD2_UUU:
  case IA64::PADD2_UUS:
  case IA64::PSUB2:
  case IA64::PSUB2_SSS:
  case IA64::PSUB2_UUU:
  case IA64::PSUB2_UUS:
  case IA64::PAVG2:
  case IA64::PAVG2_RAZ:
  case IA64::PAVGSUB2:
  case IA64::PCMP2_EQ:
  case IA64::PCMP2_GT:
  case IA64::PADD4:
  case IA64::PSUB4:
  case IA64::PCMP4_EQ:
  case IA64::PCMP4_GT:
  case IA64::PSHLADD2:
  case IA64::PSHRADD2:
    return true;
  default:
    return false;
  }
}

bool isFPLoadInstr(const MachineInstr &MI) {
  if (!MI.mayLoad() || MI.getNumOperands() == 0)
    return false;
  const MachineOperand &Op0 = MI.getOperand(0);
  return Op0.isReg() && Op0.isDef() && IA64::FRRegClass.contains(Op0.getReg());
}

bool isFPLoadPairOrAdvOrChk(const MachineInstr &MI) {
  if (!isFPLoadInstr(MI))
    return false;
  // Format M11/M12 FP load pairs have two FR defs.
  if (MI.getNumOperands() >= 2 && MI.getOperand(1).isReg() &&
      MI.getOperand(1).isDef() &&
      IA64::FRRegClass.contains(MI.getOperand(1).getReg()))
    return true;
  if (IA64::isCheckLoad(MI.getDesc().TSFlags))
    return true;
  switch (MI.getOpcode()) {
  case IA64::LDFE_A:
  case IA64::LDFE_A_NT1:
  case IA64::LDFE_A_NTA:
  case IA64::LDFE_A_REG:
  case IA64::LDFE_A_NT1_REG:
  case IA64::LDFE_A_NTA_REG:
  case IA64::LDFE_A_IMM:
  case IA64::LDFE_A_NT1_IMM:
  case IA64::LDFE_A_NTA_IMM:
  case IA64::LDF8_A:
  case IA64::LDF8_A_NT1:
  case IA64::LDF8_A_NTA:
  case IA64::LDF8_A_REG:
  case IA64::LDF8_A_NT1_REG:
  case IA64::LDF8_A_NTA_REG:
  case IA64::LDF8_A_IMM:
  case IA64::LDF8_A_NT1_IMM:
  case IA64::LDF8_A_NTA_IMM:
  case IA64::LDFS_A:
  case IA64::LDFS_A_NT1:
  case IA64::LDFS_A_NTA:
  case IA64::LDFS_A_REG:
  case IA64::LDFS_A_NT1_REG:
  case IA64::LDFS_A_NTA_REG:
  case IA64::LDFS_A_IMM:
  case IA64::LDFS_A_NT1_IMM:
  case IA64::LDFS_A_NTA_IMM:
  case IA64::LDFD_A:
  case IA64::LDFD_A_NT1:
  case IA64::LDFD_A_NTA:
  case IA64::LDFD_A_REG:
  case IA64::LDFD_A_NT1_REG:
  case IA64::LDFD_A_NTA_REG:
  case IA64::LDFD_A_IMM:
  case IA64::LDFD_A_NT1_IMM:
  case IA64::LDFD_A_NTA_IMM:
  case IA64::LDFE_SA:
  case IA64::LDFE_SA_NT1:
  case IA64::LDFE_SA_NTA:
  case IA64::LDFE_SA_REG:
  case IA64::LDFE_SA_NT1_REG:
  case IA64::LDFE_SA_NTA_REG:
  case IA64::LDFE_SA_IMM:
  case IA64::LDFE_SA_NT1_IMM:
  case IA64::LDFE_SA_NTA_IMM:
  case IA64::LDF8_SA:
  case IA64::LDF8_SA_NT1:
  case IA64::LDF8_SA_NTA:
  case IA64::LDF8_SA_REG:
  case IA64::LDF8_SA_NT1_REG:
  case IA64::LDF8_SA_NTA_REG:
  case IA64::LDF8_SA_IMM:
  case IA64::LDF8_SA_NT1_IMM:
  case IA64::LDF8_SA_NTA_IMM:
  case IA64::LDFS_SA:
  case IA64::LDFS_SA_NT1:
  case IA64::LDFS_SA_NTA:
  case IA64::LDFS_SA_REG:
  case IA64::LDFS_SA_NT1_REG:
  case IA64::LDFS_SA_NTA_REG:
  case IA64::LDFS_SA_IMM:
  case IA64::LDFS_SA_NT1_IMM:
  case IA64::LDFS_SA_NTA_IMM:
  case IA64::LDFD_SA:
  case IA64::LDFD_SA_NT1:
  case IA64::LDFD_SA_NTA:
  case IA64::LDFD_SA_REG:
  case IA64::LDFD_SA_NT1_REG:
  case IA64::LDFD_SA_NTA_REG:
  case IA64::LDFD_SA_IMM:
  case IA64::LDFD_SA_NT1_IMM:
  case IA64::LDFD_SA_NTA_IMM:
    return true;
  default:
    return false;
  }
}

bool isGetfOpcode(unsigned Opc) {
  return Opc == IA64::GETF_SIG || Opc == IA64::GETF_EXP ||
         Opc == IA64::GETF_S || Opc == IA64::GETF_D;
}

bool isSetfOpcode(unsigned Opc) {
  return Opc == IA64::SETF_SIG || Opc == IA64::SETF_EXP ||
         Opc == IA64::SETF_S || Opc == IA64::SETF_D;
}

bool isChkAOpcode(unsigned Opc) {
  return Opc == IA64::CHK_A_NC_R || Opc == IA64::CHK_A_CLR_R ||
         Opc == IA64::CHK_A_NC_F || Opc == IA64::CHK_A_CLR_F;
}

bool isInvalaOpcode(unsigned Opc) {
  return Opc == IA64::INVALA || Opc == IA64::INVALA_E_R ||
         Opc == IA64::INVALA_E_F;
}

bool isM0SystemOpcode(unsigned Opc) {
  switch (Opc) {
  case IA64::MF:
  case IA64::MF_A:
  case IA64::SRLZ_D:
  case IA64::SRLZ_I:
  case IA64::SYNC_I:
  case IA64::FWB:
  case IA64::FLUSHRS:
  case IA64::LOADRS:
  case IA64::SUM:
  case IA64::RUM:
  case IA64::SSM:
  case IA64::RSM:
  case IA64::ITC_D:
  case IA64::ITC_I:
  case IA64::ITR_D:
  case IA64::ITR_I:
  case IA64::MOV_TO_RR:
  case IA64::MOV_TO_DBR:
  case IA64::MOV_TO_IBR:
  case IA64::MOV_TO_PKR:
  case IA64::MOV_TO_PMC:
  case IA64::MOV_TO_PMD:
  case IA64::MOV_TO_MSR:
  case IA64::MOV_FROM_RR:
  case IA64::MOV_FROM_DBR:
  case IA64::MOV_FROM_IBR:
  case IA64::MOV_FROM_PKR:
  case IA64::MOV_FROM_PMC:
  case IA64::MOV_FROM_PMD:
  case IA64::MOV_FROM_MSR:
  case IA64::MOV_FROM_CPUID:
  case IA64::THASH:
  case IA64::TTAG:
  case IA64::TPA:
  case IA64::TAK:
  case IA64::BREAK_M:
    return true;
  default:
    return false;
  }
}

bool isM2SystemOpcode(unsigned Opc) {
  switch (Opc) {
  case IA64::ALLOC:
  case IA64::MOV_TO_AR_M:
  case IA64::MOV_IMM_TO_AR_M:
  case IA64::MOV_FROM_AR_M:
  case IA64::MOV_TO_CR:
  case IA64::MOV_FROM_CR:
  case IA64::MOV_TO_PSR_L:
  case IA64::MOV_TO_PSR_UM:
  case IA64::MOV_FROM_PSR:
  case IA64::MOV_FROM_PSR_UM:
  case IA64::PROBE_R:
  case IA64::PROBE_W:
  case IA64::PROBE_R_IMM:
  case IA64::PROBE_W_IMM:
  case IA64::PROBE_RW_FAULT:
  case IA64::PROBE_R_FAULT:
  case IA64::PROBE_W_FAULT:
  case IA64::FC:
  case IA64::FC_I:
  case IA64::PTC_E:
  case IA64::PTC_L:
  case IA64::PTC_G:
  case IA64::PTC_GA:
  case IA64::PTR_D:
  case IA64::PTR_I:
    return true;
  default:
    return false;
  }
}

bool isI0OnlyOpcode(unsigned Opc, MicroArch Arch) {
  // Always I0-only across all 5 Itanium generations.
  switch (Opc) {
  case IA64::PMPY2_R:
  case IA64::PMPY2_L:
  case IA64::PMPYSHR2:
  case IA64::PMPYSHR2_U:
  case IA64::MPY4:
  case IA64::MPYSHL4:
  case IA64::MOV_FROM_BR:
  case IA64::MOV_FROM_PR:
  case IA64::MOV_FROM_IP:
  case IA64::MOV_FROM_AR_I:
    return true;
  default:
    break;
  }

  // `mov to BR/PR/AR_I` is I0-only on Merced, Itanium 2, Montecito, Tukwila
  // (Poulson allows I0/I1 with same-resource exclusion).
  if (Arch != MicroArch::Poulson) {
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
    case IA64::MOV_TO_PR:
    case IA64::MOV_TO_PR_ROT:
    case IA64::MOV_TO_AR_I:
    case IA64::MOV_IMM_TO_AR_I:
      return true;
    default:
      break;
    }
  }

  // Merced & Itanium 2 (McKinley/Madison) ONLY: popcnt/shrp/extr/dep/tbit/tnat
  // are I0-only (unlocked to symmetric I0/I1 on Montecito/Tukwila/Poulson).
  if (Arch == MicroArch::Merced || Arch == MicroArch::Itanium2) {
    switch (Opc) {
    case IA64::POPCNT:
    case IA64::SHRP:
    case IA64::EXTR:
    case IA64::EXTR_U:
    case IA64::DEP:
    case IA64::DEP_Z:
    case IA64::DEP_Z_IMM:
    case IA64::DEP_IMM1:
    case IA64::TBIT_Z:
    case IA64::TBIT_Z_UNC:
    case IA64::TBIT_Z_AND:
    case IA64::TBIT_NZ_AND:
    case IA64::TBIT_Z_OR:
    case IA64::TBIT_NZ_OR:
    case IA64::TBIT_Z_OR_ANDCM:
    case IA64::TBIT_NZ_OR_ANDCM:
    case IA64::TNAT_Z:
    case IA64::TNAT_Z_UNC:
    case IA64::TNAT_Z_AND:
    case IA64::TNAT_NZ_AND:
    case IA64::TNAT_Z_OR:
    case IA64::TNAT_NZ_OR:
    case IA64::TNAT_Z_OR_ANDCM:
    case IA64::TNAT_NZ_OR_ANDCM:
      return true;
    default:
      break;
    }
  }

  return false;
}

bool isF0OnlyMerced(const MachineInstr &MI, uint64_t TS) {
  if (!IA64::isFP(TS))
    return false;
  if (MI.isCompare())
    return true;
  switch (MI.getOpcode()) {
  case IA64::FSELECT:
  case IA64::FMERGE_S:
  case IA64::FMERGE_NS:
  case IA64::FMERGE_SE:
  case IA64::FPMERGE_S:
  case IA64::FPMERGE_NS:
  case IA64::FPMERGE_SE:
  case IA64::FPACK:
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
  case IA64::FMIN_S0:
  case IA64::FMIN_S1:
  case IA64::FMIN_S2:
  case IA64::FMIN_S3:
  case IA64::FMAX_S0:
  case IA64::FMAX_S1:
  case IA64::FMAX_S2:
  case IA64::FMAX_S3:
  case IA64::FAMIN_S0:
  case IA64::FAMIN_S1:
  case IA64::FAMIN_S2:
  case IA64::FAMIN_S3:
  case IA64::FAMAX_S0:
  case IA64::FAMAX_S1:
  case IA64::FAMAX_S2:
  case IA64::FAMAX_S3:
    return true;
  default:
    return false;
  }
}

bool isBrpOpcode(unsigned Opc) {
  switch (Opc) {
  case IA64::BRP_SPTK:
  case IA64::BRP_LOOP:
  case IA64::BRP_DPTK:
  case IA64::BRP_EXIT:
  case IA64::BRP_SPTK_IMP:
  case IA64::BRP_LOOP_IMP:
  case IA64::BRP_DPTK_IMP:
  case IA64::BRP_EXIT_IMP:
  case IA64::BRP_IND_SPTK:
  case IA64::BRP_IND_DPTK:
  case IA64::BRP_IND_SPTK_IMP:
  case IA64::BRP_IND_DPTK_IMP:
  case IA64::BRP_RET_SPTK:
  case IA64::BRP_RET_DPTK:
  case IA64::BRP_RET_SPTK_IMP:
  case IA64::BRP_RET_DPTK_IMP:
    return true;
  default:
    return false;
  }
}

bool isB2OnlyPoulson(unsigned Opc, uint64_t TS) {
  return IA64::isPlaceSlot2(TS) || Opc == IA64::COVER || Opc == IA64::RFI ||
         isBrpOpcode(Opc);
}

bool isDirectB1BranchOpcode(unsigned Opc) {
  switch (Opc) {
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

bool isPredicatedDirectCondB1Branch(const MachineInstr &MI) {
  unsigned Opc = MI.getOpcode();
  if (Opc == IA64::BR_UNCOND_SPTK_FEW || Opc == IA64::BR_UNCOND_SPTK_MANY)
    return false;
  return isDirectB1BranchOpcode(Opc) && MI.getNumOperands() >= 2 &&
         MI.getOperand(1).isReg() && MI.getOperand(1).getReg() != IA64::P0;
}

bool isEpilogueSpRestore(const MachineInstr &MI) {
  if (!MI.getFlag(MachineInstr::FrameDestroy))
    return false;
  unsigned Opc = MI.getOpcode();
  if (Opc != IA64::ADDS && Opc != IA64::ADD)
    return false;
  return MI.getNumOperands() >= 1 && MI.getOperand(0).isReg() &&
         MI.getOperand(0).isDef() && MI.getOperand(0).getReg() == IA64::R12;
}

/// Extract the physical qualifying predicate register of \p MI (returns 0 for
/// unpredicated / p0).
unsigned getQualPredIndex(const MachineInstr &MI) {
  if (!IA64::isPredicated(MI.getDesc().TSFlags))
    return 0;
  int PIdx = MI.findFirstPredOperandIdx();
  if (PIdx == -1 || !MI.getOperand(PIdx).isReg() ||
      !MI.getOperand(PIdx).getReg().isPhysical())
    return 0;
  MCRegister Reg = MI.getOperand(PIdx).getReg().asMCReg();
  if (Reg >= IA64::P1 && Reg <= IA64::P63)
    return static_cast<unsigned>(Reg - IA64::P0);
  return 0;
}

bool isPureNonOrderedLoad(const MachineInstr &MI, uint64_t TS) {
  if (!MI.mayLoad() || MI.mayStore())
    return false;
  if (MI.hasOrderedMemoryRef() || MI.hasUnmodeledSideEffects() ||
      IA64::isCheckLoad(TS))
    return false;
  for (const MachineMemOperand *MMO : MI.memoperands()) {
    if (MMO->isVolatile() || MMO->isAtomic())
      return false;
  }
  return true;
}

bool isNonOrderedMemOp(const MachineInstr &MI, uint64_t TS) {
  if (!MI.mayLoadOrStore())
    return false;
  if (MI.hasOrderedMemoryRef() || MI.hasUnmodeledSideEffects() ||
      IA64::isCheckLoad(TS))
    return false;
  for (const MachineMemOperand *MMO : MI.memoperands()) {
    if (MMO->isVolatile() || MMO->isAtomic())
      return false;
  }
  return true;
}

/// Return true if \p X (currently earlier) and \p Y (currently later) within
/// the same stop group can legally swap without violating architectural DVs,
/// memory ordering, unwind boundaries, or MachineVerifier invariants.
bool canSwapInGroup(const PendingInst &X, const PendingInst &Y,
                    const IA64InstrInfo *TII, const TargetRegisterInfo *TRI) {
  const MachineInstr &MX = *X.MI;
  const MachineInstr &MY = *Y.MI;

  // Never reorder instructions with group/slot placement constraints, epilogue
  // SP restore (`.restore sp` anchor), control flow, traps, or unmodeled side
  // effects. Independent FrameSetup / FrameDestroy instructions with no
  // register/memory dependency may reorder safely because IA64AsmPrinter
  // records exact sub-instruction slot timestamps.
  auto isPinned = [](const PendingInst &P, const MachineInstr &MI) {
    return P.MustBeFirst || P.MustBeLast || P.MustBeSlot2 ||
           isEpilogueSpRestore(MI) || MI.isCall() || MI.isBranch() ||
           MI.isReturn() || MI.isTerminator() || MI.getDesc().isTrap() ||
           MI.hasUnmodeledSideEffects();
  };
  if (isPinned(X, MX) || isPinned(Y, MY))
    return false;

  // Independent pure non-volatile, non-atomic, non-check loads may freely swap
  // within an instruction group; stores/loads proven trivially disjoint may
  // also swap so consecutive independent stores pack cleanly into `.mmi`.
  if (MX.mayLoadOrStore() && MY.mayLoadOrStore()) {
    bool BothPureLoads =
        isPureNonOrderedLoad(MX, X.TSFlags) &&
        isPureNonOrderedLoad(MY, Y.TSFlags);
    bool DisjointMem =
        !BothPureLoads && isNonOrderedMemOp(MX, X.TSFlags) &&
        isNonOrderedMemOp(MY, Y.TSFlags) &&
        TII->areMemAccessesTriviallyDisjoint(MX, MY);
    if (!BothPureLoads && !DisjointMem)
      return false;
  }

  // Reject any RegMask operand on either instruction before pairwise checks.
  for (const MachineOperand &MOX : MX.operands())
    if (MOX.isRegMask())
      return false;
  for (const MachineOperand &MOY : MY.operands())
    if (MOY.isRegMask())
      return false;

  // Check whether MX and MY are guarded by provably mutually exclusive
  // qualifying predicates (captured at group entry, allowing mutex WAW and
  // safe non-kill WAR swaps).
  const unsigned QPX = X.QualPred;
  const unsigned QPY = Y.QualPred;
  const bool PredsMutex =
      QPX != 0 && QPY != 0 && ((X.QualPredMutex & (1ULL << QPY)) != 0) &&
      ((Y.QualPredMutex & (1ULL << QPX)) != 0) &&
      !IA64::isUncondPredWriter(X.TSFlags) &&
      !IA64::isUncondPredWriter(Y.TSFlags);

  // Check pairwise physical register overlaps (skipping hardwired constant
  // registers r0, f0, f1, p0).
  for (const MachineOperand &MOX : MX.operands()) {
    if (!MOX.isReg() || !MOX.getReg().isPhysical())
      continue;
    MCRegister RX = MOX.getReg().asMCReg();
    if (isConstantHardwiredReg(RX))
      continue;

    for (const MachineOperand &MOY : MY.operands()) {
      if (!MOY.isReg() || !MOY.getReg().isPhysical())
        continue;
      MCRegister RY = MOY.getReg().asMCReg();
      if (isConstantHardwiredReg(RY))
        continue;

      if (!(MOX.isDef() || MOY.isDef()) || !TRI->regsOverlap(RX, RY))
        continue;

      if (!PredsMutex)
        return false;

      // Never swap if either instruction writes the other's qualifying
      // predicate, or if an implicit use ties MachineVerifier liveness (e.g.,
      // mutex select's implicit tie), or on RAW (X defs, Y reads).
      if ((MOX.isDef() && RX == IA64::P0 + QPY) ||
          (MOY.isDef() && RY == IA64::P0 + QPX))
        return false;
      if (MOX.isDef() && !MOY.isDef())
        return false; // RAW (including implicit use): preserve order.
      if (!MOX.isDef() && MOY.isDef()) {
        // WAR (X reads, Y defs): safe only if X does not kill/undef the reg,
        // Y's def is not dead, and neither operand is an implicit liveness tie.
        if (MOX.isKill() || MOX.isUndef() || MOY.isDead() ||
            MOX.isImplicit() || MOY.isImplicit())
          return false;
      }
      // WAW (both def): safe under mutex predicates unless implicit/dead flags
      // differ unsafely.
      if (MOX.isDef() && MOY.isDef() && (MOX.isDead() || MOY.isDead()))
        return false;
    }
  }

  return true;
}

void fixKillFlagsAfterSwap(MachineInstr &EarlierNew, MachineInstr &LaterNew,
                           const TargetRegisterInfo *TRI) {
  // EarlierNew was formerly after LaterNew; if EarlierNew killed a register
  // that LaterNew also reads, transfer/clear the kill flag so MachineVerifier
  // stays consistent. Skip <undef> operands so we never attach kill to undef.
  for (MachineOperand &MOE : EarlierNew.operands()) {
    if (!MOE.isReg() || !MOE.isUse() || MOE.isUndef() || !MOE.isKill() ||
        !MOE.getReg().isPhysical())
      continue;
    MCRegister RE = MOE.getReg().asMCReg();
    for (MachineOperand &MOL : LaterNew.operands()) {
      if (!MOL.isReg() || !MOL.isUse() || MOL.isUndef() ||
          !MOL.getReg().isPhysical())
        continue;
      MCRegister RL = MOL.getReg().asMCReg();
      if (TRI->regsOverlap(RE, RL)) {
        MOE.setIsKill(false);
        if (RE == RL)
          MOL.setIsKill(true);
        break;
      }
    }
  }
}

// Compute resource usage of a range of slots [SlotBegin, SlotEnd) in a bundle.
void addSlotsToDispersal(DispersalState &S, uint8_t Template,
                         ArrayRef<PendingInst> Slice, const BundleMatch &M,
                         unsigned SlotBegin, unsigned SlotEnd,
                         const DispersalLimits &Limits) {
  const IA64::TemplateInfo &TI = IA64::getTemplateInfo(Template);
  const bool IsMLX = (TI.SlotUnits[1] == IA64::UnitL);

  auto recordMInst = [&](const PendingInst &P) {
    if (P.Unit == IA64::UnitM) {
      ++S.TrueM;
      if (P.IsM0Only)
        ++S.M0Only;
      if (P.IsM2Only)
        ++S.M2Only;
      if (P.IsM01Only)
        ++S.M01Only;
      if (P.IsM23Only)
        ++S.M23Only;
    }
    if (P.IsA9A10MMALU)
      ++S.UsedMMALU;
    ++S.TotalALU;
  };

  auto recordIInst = [&](const PendingInst &P) {
    if (P.Unit == IA64::UnitI) {
      ++S.TrueI;
      if (P.IsI0Only)
        ++S.I0Only;
    } else if (P.Unit == IA64::UnitA) {
      ++S.SteerableAInI;
    }
    if (P.IsA9A10MMALU)
      ++S.UsedMMALU;
    ++S.TotalALU;
  };

  if (IsMLX) {
    // MLX: Slot 0 = M-unit (or NOP), Slot 1+2 = X-unit (movl on I-port, brl on B).
    if (SlotBegin == 0) {
      ++S.TemplateM;
      bool HasSlot0 = false;
      for (unsigned I = 0; I < M.Count; ++I) {
        if (M.Slots[I] == 0) {
          HasSlot0 = true;
          recordMInst(Slice[I]);
        } else if (M.Slots[I] == 1) {
          const PendingInst &P = Slice[I];
          if (P.IsRealBranch) {
            ++S.TemplateB;
            ++S.UsedB;
          } else {
            ++S.TemplateI;
            ++S.TrueI;
            if (!P.IsNopX)
              ++S.TotalALU;
          }
        }
      }
      if (!HasSlot0 && Limits.NopsConsumePorts)
        ++S.TotalALU;
    }
    return;
  }

  for (unsigned Slot = SlotBegin; Slot < SlotEnd; ++Slot) {
    IA64::UnitKind SU = TI.SlotUnits[Slot];
    const PendingInst *Assigned = nullptr;
    for (unsigned I = 0; I < M.Count; ++I) {
      if (M.Slots[I] == Slot) {
        Assigned = &Slice[I];
        break;
      }
    }

    switch (SU) {
    case IA64::UnitM:
      ++S.TemplateM;
      if (Assigned)
        recordMInst(*Assigned);
      else if (Limits.NopsConsumePorts)
        ++S.TotalALU;
      break;
    case IA64::UnitI:
      ++S.TemplateI;
      if (Assigned)
        recordIInst(*Assigned);
      else if (Limits.NopsConsumePorts)
        ++S.TotalALU;
      break;
    case IA64::UnitF:
      ++S.TemplateF;
      if (Assigned) {
        ++S.UsedF;
        if (Assigned->IsF0Only)
          ++S.F0Only;
      } else if (Limits.NopsConsumePorts) {
        ++S.UsedF;
      }
      break;
    case IA64::UnitB:
      ++S.TemplateB;
      if (Assigned) {
        ++S.UsedB;
        if (Assigned->IsB2Only)
          ++S.B2Only;
      } else if (Limits.NopsConsumePorts) {
        ++S.UsedB;
      }
      break;
    default:
      break;
    }
  }
}

bool fitsInCycle(const DispersalState &S, const DispersalLimits &Limits,
                 bool IsFourthBundle, bool HasNonBranchInBundle) {
  if (S.BundlesInCycle > Limits.MaxBundlesPerCycle)
    return false;
  if (Limits.FourthBundleBranchOnly && IsFourthBundle && HasNonBranchInBundle)
    return false;
  if (S.TrueM > Limits.MaxTrueM || S.M0Only > Limits.MaxM0 ||
      S.M2Only > Limits.MaxM2 || S.M01Only > Limits.MaxM01 ||
      S.M23Only > Limits.MaxM23)
    return false;
  if (S.TrueI > Limits.MaxTrueI || S.I0Only > Limits.MaxI0)
    return false;
  if (S.TotalALU > Limits.MaxALU)
    return false;
  if (S.UsedF > Limits.MaxF || S.F0Only > Limits.MaxF0 ||
      S.UsedB > Limits.MaxB || S.B2Only > Limits.MaxB2)
    return false;

  if (!Limits.DynamicAToM) {
    // Itanium 1 (Merced): static slot->port mapping; NOPs consume ports.
    if (S.TemplateM > Limits.MaxM || S.TemplateI > Limits.MaxI ||
        S.TemplateF > Limits.MaxF || S.TemplateB > Limits.MaxB)
      return false;
  } else if (Limits.Arch == MicroArch::Poulson) {
    // Poulson (9500 SDM Table 2-3): 2M (M0/M1 unified) + 2I + 2A (6 ALU),
    // A9/A10 MM-ALU ops share the 4 I+A ports (I0, I1, A0, A1) with TrueI.
    // 3rd bundle 9-wide awareness: TrueM <= 2 enforces 2M Prev -> AQ overflow.
    if (S.TrueI + S.UsedMMALU > 4)
      return false;
  } else {
    // Itanium 2 / Montecito / Tukwila: A-unit ops in I-slots dynamically steer
    // to free M-ports, so TemplateI may exceed MaxI up to min(SteerableAInI, FreeM).
    if (S.TemplateM > Limits.MaxM)
      return false;
    if (S.TemplateI > Limits.MaxI) {
      unsigned ExcessI = S.TemplateI - Limits.MaxI;
      unsigned FreeM =
          (Limits.MaxM > S.TemplateM) ? (Limits.MaxM - S.TemplateM) : 0;
      if (ExcessI > S.SteerableAInI || ExcessI > FreeM)
        return false;
    }
  }

  return true;
}

/// Template-aware intra-group packer replacing the monotonic unit sort.
/// For windows of K <= 12 instructions, builds the exact dependency DAG from
/// canSwapInGroup() and runs a bounded beam search over non-mid-stop IA-64
/// bundle templates to minimize (Cycles, Bundles, NOPs, MicroArchPenalty).
void packStopGroupWindow(MachineBasicBlock &MBB,
                         SmallVectorImpl<PendingInst> &Pending,
                         unsigned WStart, unsigned K, bool WindowStartsGroup,
                         const IA64InstrInfo *TII,
                         const TargetRegisterInfo *TRI,
                         const DispersalLimits &Limits) {
  assert(K >= 2 && K <= 12);

  // 1. Build exact intra-group dependency bitmasks: bit i in DepMask[j] means
  // instruction i must precede instruction j.
  uint16_t DepMask[12] = {};
  for (unsigned I = 0; I < K; ++I) {
    for (unsigned J = I + 1; J < K; ++J) {
      if (!canSwapInGroup(Pending[WStart + I], Pending[WStart + J], TII, TRI)) {
        DepMask[J] |= static_cast<uint16_t>(1U << I);
      }
    }
  }

  struct PackState {
    uint16_t Placed = 0;
    uint8_t OrderLen = 0;
    uint8_t Order[12] = {};
    DispersalState Cycle;
    unsigned NumCycles = 0;
    unsigned NumBundles = 0;
    unsigned TotalNops = 0;
    int MicroPenalty = 0;

    bool betterThan(const PackState &Other) const {
      if (NumCycles != Other.NumCycles)
        return NumCycles < Other.NumCycles;
      if (NumBundles != Other.NumBundles)
        return NumBundles < Other.NumBundles;
      if (TotalNops != Other.TotalNops)
        return TotalNops < Other.TotalNops;
      return MicroPenalty < Other.MicroPenalty;
    }
  };

  // Pick the best ready instruction in W for a given template slot.
  auto pickBestForSlot = [&](uint16_t CurPlaced, IA64::UnitKind SlotU,
                             unsigned SlotIdx, bool IsGroupStart,
                             const DispersalState &CurCycle) -> int {
    int BestIdx = -1;
    int BestPri = std::numeric_limits<int>::min();

    for (unsigned I = 0; I < K; ++I) {
      uint16_t Bit = static_cast<uint16_t>(1U << I);
      if (CurPlaced & Bit)
        continue;
      if ((DepMask[I] & ~CurPlaced) != 0)
        continue;

      const PendingInst &P = Pending[WStart + I];
      if (!IA64::unitFitsSlot(P.Unit, SlotU))
        continue;
      if (P.MustBeFirst && !(IsGroupStart && SlotIdx == 0))
        continue;
      if (P.MustBeSlot2 && SlotIdx != 2)
        continue;
      const bool IsLastSlot =
          (SlotU == IA64::UnitX) ? (SlotIdx == 1) : (SlotIdx == 2);
      if (P.MustBeLast && !IsLastSlot)
        continue;

      // Score slot affinity: prefer strict unit match (M in M, I in I, F in F,
      // B in B, X in X), Poulson A9/A10 in I-slot, and port-uncongested ops.
      int Pri = 0;
      if (P.Unit == SlotU)
        Pri += 100;
      else if (P.Unit == IA64::UnitA)
        Pri += 40;

      if (Limits.PreferMMALUInI && P.IsA9A10MMALU) {
        if (SlotU == IA64::UnitI)
          Pri += 80;
        else if (SlotU == IA64::UnitM)
          Pri -= 120;
      }

      // On Itanium 2/9100/9300, avoid congesting M01/M23/I0 within the cycle.
      if (SlotU == IA64::UnitM && P.Unit == IA64::UnitM) {
        if (P.IsM0Only && CurCycle.M0Only >= Limits.MaxM0)
          Pri -= 60;
        if (P.IsM2Only && CurCycle.M2Only >= Limits.MaxM2)
          Pri -= 60;
        if (P.IsM01Only && CurCycle.M01Only >= Limits.MaxM01)
          Pri -= 40;
        if (P.IsM23Only && CurCycle.M23Only >= Limits.MaxM23)
          Pri -= 40;
      } else if (SlotU == IA64::UnitI && P.Unit == IA64::UnitI) {
        if (P.IsI0Only && CurCycle.I0Only >= Limits.MaxI0)
          Pri -= 60;
      }

      // Tie-break strictly toward earlier original program order.
      Pri -= static_cast<int>(I);

      if (BestIdx == -1 || Pri > BestPri) {
        BestIdx = static_cast<int>(I);
        BestPri = Pri;
      }
    }
    return BestIdx;
  };

  const uint16_t FullMask = static_cast<uint16_t>((1U << K) - 1U);
  constexpr unsigned BeamWidth = 24;

  SmallVector<PackState, 32> Beam;
  Beam.push_back(PackState{});

  bool HaveBestComplete = false;
  PackState BestComplete;

  for (unsigned Depth = 0; Depth < K && !Beam.empty(); ++Depth) {
    SmallVector<PackState, 128> NextBeam;

    for (const PackState &St : Beam) {
      if (St.Placed == FullMask) {
        if (!HaveBestComplete || St.betterThan(BestComplete)) {
          HaveBestComplete = true;
          BestComplete = St;
        }
        continue;
      }

      // Prune states already strictly worse than the best complete solution.
      if (HaveBestComplete && St.NumCycles > BestComplete.NumCycles)
        continue;

      const bool AtWindowStart = (St.Placed == 0) && WindowStartsGroup;

      for (uint8_t BaseT : GroupPackTemplates) {
        if (Limits.AvoidBBB && BaseT == 0x16)
          continue;

        const IA64::TemplateInfo &TI = IA64::getTemplateInfo(BaseT);
        const bool IsMLX = (TI.SlotUnits[1] == IA64::UnitL);

        uint16_t CurPlaced = St.Placed;
        PendingInst ChosenInsts[3];
        uint8_t ChosenIndices[3] = {0, 0, 0};
        BundleMatch Match;
        Match.Template = BaseT;
        Match.Count = 0;
        Match.EndsGroup = false;

        int BundlePenalty = 0;
        unsigned NopsInBundle = 0;

        if (IsMLX) {
          // MLX requires an X-unit instruction in Slot 1+2; Slot 0 is optional M/A.
          int Idx0 = pickBestForSlot(CurPlaced, IA64::UnitM, 0, AtWindowStart,
                                     St.Cycle);
          uint16_t After0 = CurPlaced;
          if (Idx0 >= 0)
            After0 |= static_cast<uint16_t>(1U << Idx0);
          int IdxX = pickBestForSlot(After0, IA64::UnitX, 1,
                                     AtWindowStart && Idx0 < 0, St.Cycle);
          if (IdxX < 0)
            continue; // Never pick MLX without a real X-unit instruction.

          if (Idx0 >= 0) {
            ChosenInsts[Match.Count] = Pending[WStart + Idx0];
            ChosenIndices[Match.Count] = static_cast<uint8_t>(Idx0);
            Match.Slots[Match.Count] = 0;
            ++Match.Count;
            CurPlaced |= static_cast<uint16_t>(1U << Idx0);
          } else {
            ++NopsInBundle;
          }
          ChosenInsts[Match.Count] = Pending[WStart + IdxX];
          ChosenIndices[Match.Count] = static_cast<uint8_t>(IdxX);
          Match.Slots[Match.Count] = 1;
          ++Match.Count;
          CurPlaced |= static_cast<uint16_t>(1U << IdxX);
        } else {
          unsigned RealF = 0;
          unsigned RealB = 0;
          unsigned TemplateF = 0;
          unsigned TemplateB = 0;
          for (unsigned S = 0; S < 3; ++S) {
            if (TI.SlotUnits[S] == IA64::UnitF)
              ++TemplateF;
            else if (TI.SlotUnits[S] == IA64::UnitB)
              ++TemplateB;

            int Idx = pickBestForSlot(CurPlaced, TI.SlotUnits[S], S,
                                      AtWindowStart && Match.Count == 0,
                                      St.Cycle);
            if (Idx >= 0) {
              const PendingInst &P = Pending[WStart + Idx];
              ChosenInsts[Match.Count] = P;
              ChosenIndices[Match.Count] = static_cast<uint8_t>(Idx);
              Match.Slots[Match.Count] = S;
              ++Match.Count;
              CurPlaced |= static_cast<uint16_t>(1U << Idx);
              if (P.Unit == IA64::UnitF)
                ++RealF;
              if (P.IsRealBranch)
                ++RealB;
              if (Limits.PreferMMALUInI && P.IsA9A10MMALU &&
                  TI.SlotUnits[S] == IA64::UnitM)
                BundlePenalty += 300;
            } else {
              ++NopsInBundle;
            }
          }
          if (Match.Count == 0)
            continue;
          // Never synthesize empty F-unit or B-unit templates when no real
          // F/B instruction occupies them.
          if (TemplateF > 0 && RealF == 0)
            continue;
          if (TemplateB > 0 && RealB == 0)
            continue;
          if (TemplateB >= 2 && RealB < 2)
            continue;
          // Penalize branch templates before the final bundle of the group.
          if (TemplateB > 0 && CurPlaced != FullMask)
            BundlePenalty += 500;
          // Break equal-cost ties against stranded 1-instruction non-stop
          // bundles in favor of balanced or front-loaded packing.
          if (Match.Count == 1 && CurPlaced != FullMask)
            BundlePenalty += 40;
        }

        // Advance cycle dispersal state accurately.
        PackState Next = St;
        Next.Placed = CurPlaced;
        for (unsigned I = 0; I < Match.Count; ++I)
          Next.Order[Next.OrderLen++] = ChosenIndices[I];
        Next.NumBundles += 1;
        Next.TotalNops += NopsInBundle;
        Next.MicroPenalty += BundlePenalty;

        bool HasRealBranch = false;
        bool HasNonBranch = false;
        for (unsigned I = 0; I < Match.Count; ++I) {
          if (ChosenInsts[I].IsRealBranch)
            HasRealBranch = true;
          else
            HasNonBranch = true;
        }

        DispersalState Trial = Next.Cycle;
        ++Trial.BundlesInCycle;
        addSlotsToDispersal(Trial, BaseT, ArrayRef(ChosenInsts, Match.Count),
                            Match, 0, IsMLX ? 2U : 3U, Limits);
        bool IsFourth = (Next.Cycle.BundlesInCycle == 3);
        bool Fits = fitsInCycle(Trial, Limits, IsFourth, HasNonBranch);

        if (Next.Cycle.BundlesInCycle == 0) {
          Next.NumCycles += 1;
          Next.Cycle = Trial;
        } else if (Fits) {
          Next.Cycle = Trial;
        } else {
          Next.NumCycles += 1;
          Next.Cycle.reset();
          Next.Cycle.BundlesInCycle = 1;
          addSlotsToDispersal(Next.Cycle, BaseT,
                              ArrayRef(ChosenInsts, Match.Count), Match, 0,
                              IsMLX ? 2U : 3U, Limits);
        }

        // Handle cycle-terminating bundles: real branch, max bundles/cycle, or
        // Merced forced split on `.mmf`.
        if (HasRealBranch ||
            Next.Cycle.BundlesInCycle >= Limits.MaxBundlesPerCycle ||
            (Limits.MMFAlwaysSplits && BaseT == 0x0E)) {
          Next.Cycle.reset();
        }

        if (Next.Placed == FullMask) {
          if (!HaveBestComplete || Next.betterThan(BestComplete)) {
            HaveBestComplete = true;
            BestComplete = Next;
          }
        } else {
          NextBeam.push_back(Next);
        }
      }
    }

    // Deduplicate NextBeam by (Placed, Cycle.BundlesInCycle) and keep top BeamWidth.
    std::sort(NextBeam.begin(), NextBeam.end(),
              [](const PackState &A, const PackState &B) {
                if (A.Placed != B.Placed)
                  return A.Placed < B.Placed;
                if (A.Cycle.BundlesInCycle != B.Cycle.BundlesInCycle)
                  return A.Cycle.BundlesInCycle < B.Cycle.BundlesInCycle;
                return A.betterThan(B);
              });
    NextBeam.erase(
        std::unique(NextBeam.begin(), NextBeam.end(),
                    [](const PackState &A, const PackState &B) {
                      return A.Placed == B.Placed &&
                             A.Cycle.BundlesInCycle == B.Cycle.BundlesInCycle;
                    }),
        NextBeam.end());

    std::sort(NextBeam.begin(), NextBeam.end(),
              [](const PackState &A, const PackState &B) {
                return A.betterThan(B);
              });
    if (NextBeam.size() > BeamWidth)
      NextBeam.resize(BeamWidth);

    Beam = std::move(NextBeam);
  }

  if (!HaveBestComplete || BestComplete.OrderLen != K)
    return;

  // Apply the winning topological permutation via adjacent swaps so every swap
  // is guaranteed independent and maintains exact MBB order + kill flags.
  uint8_t CurPos[12];
  for (unsigned I = 0; I < K; ++I)
    CurPos[I] = static_cast<uint8_t>(I);

  for (unsigned TargetSlot = 0; TargetSlot < K; ++TargetSlot) {
    uint8_t DesiredOrig = BestComplete.Order[TargetSlot];
    unsigned Pos = TargetSlot;
    while (Pos < K && CurPos[Pos] != DesiredOrig)
      ++Pos;
    assert(Pos < K && "Invalid permutation in packStopGroupWindow");

    while (Pos > TargetSlot) {
      MachineInstr *PrevMI = Pending[WStart + Pos - 1].MI;
      MachineInstr *CurMI = Pending[WStart + Pos].MI;
      MBB.splice(PrevMI->getIterator(), &MBB, CurMI->getIterator());
      fixKillFlagsAfterSwap(*CurMI, *PrevMI, TRI);
      std::swap(Pending[WStart + Pos - 1], Pending[WStart + Pos]);
      std::swap(CurPos[Pos - 1], CurPos[Pos]);
      --Pos;
    }
  }
}

void optimizeStopGroups(MachineBasicBlock &MBB,
                        SmallVectorImpl<PendingInst> &Pending,
                        const IA64InstrInfo *TII,
                        const TargetRegisterInfo *TRI,
                        const DispersalLimits &Limits) {
  const unsigned N = static_cast<unsigned>(Pending.size());
  unsigned GStart = 0;

  while (GStart < N) {
    unsigned GEnd = GStart + 1;
    while (GEnd < N && !Pending[GEnd - 1].StopAfter &&
           !Pending[GEnd - 1].MustBeLast && !Pending[GEnd].MustBeFirst) {
      ++GEnd;
    }

    if (GEnd - GStart >= 2) {
      const bool GroupHadStop = Pending[GEnd - 1].StopAfter;
      Pending[GEnd - 1].StopAfter = false;

      // Exact/bounded beam search over windows of up to 12 instructions.
      for (unsigned WStart = GStart; WStart < GEnd; WStart += 12) {
        unsigned K = std::min<unsigned>(12U, GEnd - WStart);
        if (K >= 2)
          packStopGroupWindow(MBB, Pending, WStart, K, WStart == GStart, TII,
                              TRI, Limits);
      }

      Pending[GEnd - 1].StopAfter = GroupHadStop;
    }

    GStart = GEnd;
  }
}

bool tryMatchMLX(ArrayRef<PendingInst> Slice, unsigned K, bool AtGroupStart,
                 bool ForceEndStopOnLast, BundleMatch &Out) {
  if (K == 2) {
    const PendingInst &P0 = Slice[0];
    const PendingInst &P1 = Slice[1];
    if (!IA64::unitFitsSlot(P0.Unit, IA64::UnitM) || P1.Unit != IA64::UnitX)
      return false;
    if (P0.StopAfter || P0.MustBeLast || P0.MustBeSlot2)
      return false;
    if (P0.MustBeFirst && !AtGroupStart)
      return false;
    if (P1.MustBeFirst)
      return false;

    bool EndStop = P1.StopAfter || P1.MustBeLast ||
                   (Slice.size() > 2 && Slice[2].MustBeFirst) ||
                   (ForceEndStopOnLast && Slice.size() == 2);
    Out.Template = static_cast<uint8_t>(0x04 | (EndStop ? 1U : 0U));
    Out.Count = 2;
    Out.Slots[0] = 0;
    Out.Slots[1] = 1;
    Out.EndsGroup = EndStop;
    return true;
  }

  if (K == 1) {
    const PendingInst &P0 = Slice[0];
    if (P0.Unit != IA64::UnitX)
      return false;
    if (P0.MustBeFirst && !AtGroupStart)
      return false;
    bool EndStop = P0.StopAfter || P0.MustBeLast ||
                   (Slice.size() > 1 && Slice[1].MustBeFirst) ||
                   (ForceEndStopOnLast && Slice.size() == 1);
    Out.Template = static_cast<uint8_t>(0x04 | (EndStop ? 1U : 0U));
    Out.Count = 1;
    Out.Slots[0] = 1; // Slot 0 receives NOP_M, Op2 receives the X-unit MI.
    Out.EndsGroup = EndStop;
    return true;
  }

  return false;
}

bool tryMatch3SlotAssignment(uint8_t BaseT, ArrayRef<PendingInst> Slice,
                             unsigned K, const unsigned (&Assign)[3],
                             bool AtGroupStart, bool ForceEndStopOnLast,
                             BundleMatch &Out) {
  const IA64::TemplateInfo &TI = IA64::getTemplateInfo(BaseT);
  assert(TI.Valid && TI.SlotUnits[1] != IA64::UnitL);

  // 1. Validate unit compatibility and slot-2 placement for every instruction.
  for (unsigned I = 0; I < K; ++I) {
    unsigned S = Assign[I];
    if (!IA64::unitFitsSlot(Slice[I].Unit, TI.SlotUnits[S]))
      return false;
    if (Slice[I].MustBeSlot2 && S != 2)
      return false;
  }

  // 2. Validate PlaceFirst constraints: must be at the very start of its
  // instruction group (Slot 0 when AtGroupStart, or immediately after a
  // mid-bundle stop with no intervening NOP).
  for (unsigned I = 0; I < K; ++I) {
    if (!Slice[I].MustBeFirst)
      continue;
    unsigned S = Assign[I];
    if (I == 0) {
      bool AtMidStart = (TI.MidStopSlot >= 0 &&
                         static_cast<int>(S) == TI.MidStopSlot + 1);
      if (!((S == 0 && AtGroupStart) || AtMidStart))
        return false;
    } else {
      if (TI.MidStopSlot < 0 || static_cast<int>(S) != TI.MidStopSlot + 1)
        return false;
    }
  }

  // 3. Validate stops between consecutive instructions inside the bundle.
  for (unsigned I = 0; I + 1 < K; ++I) {
    bool HasMidStopBetween =
        (TI.MidStopSlot >= static_cast<int>(Assign[I]) &&
         TI.MidStopSlot < static_cast<int>(Assign[I + 1]));
    bool NeedStopBetween =
        Slice[I].StopAfter || Slice[I].MustBeLast || Slice[I + 1].MustBeFirst;
    if (NeedStopBetween) {
      if (!HasMidStopBetween)
        return false;
      // For PlaceLast (e.g., ptc.g), require the stop immediately after its
      // slot so no NOP sits between the PlaceLast instruction and `;;`.
      if (Slice[I].MustBeLast &&
          TI.MidStopSlot != static_cast<int>(Assign[I]))
        return false;
    } else if (HasMidStopBetween) {
      // Never insert gratuitous mid-bundle stops when no stop is requested.
      return false;
    }
  }

  // 4. Validate mid-stop before P[0] (only allowed when P[0] is MustBeFirst
  // and !AtGroupStart, which step 2 already validated).
  if (TI.MidStopSlot >= 0 && static_cast<int>(Assign[0]) > TI.MidStopSlot) {
    if (!Slice[0].MustBeFirst || AtGroupStart)
      return false;
  }

  // 5. Validate trailing stop behavior for P[K-1].
  const PendingInst &Last = Slice[K - 1];
  unsigned LastSlot = Assign[K - 1];
  bool HasMidStopAfterLast = (TI.MidStopSlot >= static_cast<int>(LastSlot));
  bool NeedStopAfterLast = Last.StopAfter || Last.MustBeLast ||
                           (Slice.size() > K && Slice[K].MustBeFirst) ||
                           (ForceEndStopOnLast && Slice.size() == K);

  if (HasMidStopAfterLast && !NeedStopAfterLast)
    return false;

  if (Last.MustBeLast) {
    bool ImmediateMid = (TI.MidStopSlot == static_cast<int>(LastSlot));
    if (LastSlot != 2 && !ImmediateMid)
      return false;
  }

  bool EndStop = false;
  if (NeedStopAfterLast) {
    bool NextNeedsGroupStart = (Slice.size() > K && Slice[K].MustBeFirst);
    if (!HasMidStopAfterLast || NextNeedsGroupStart ||
        (ForceEndStopOnLast && Slice.size() == K) ||
        (LastSlot < 2 && Last.MustBeLast))
      EndStop = true;
  }

  Out.Template = static_cast<uint8_t>(BaseT | (EndStop ? 1U : 0U));
  Out.Count = K;
  for (unsigned I = 0; I < K; ++I)
    Out.Slots[I] = Assign[I];
  Out.EndsGroup = EndStop;
  return true;
}

int scoreCandidate(const BundleMatch &M, ArrayRef<PendingInst> Slice,
                   const DispersalState &CurCycle,
                   const DispersalLimits &Limits,
                   unsigned BundleAddrParity) {
  const IA64::TemplateInfo &TI = IA64::getTemplateInfo(M.Template);
  const uint8_t BaseT = M.Template & 0xFE;
  const bool IsMLX = (TI.SlotUnits[1] == IA64::UnitL);

  int Score = 0;

  // 0. Uniform packing density reward across K=3 vs K=2 vs K=1.
  // An MLX bundle with 2 instructions fills all 3 syllables cleanly.
  if (IsMLX)
    Score += (M.Count == 2) ? 1350 : 900;
  else
    Score += static_cast<int>(M.Count) * 450;

  // 1. Mid-bundle stop dispersal penalties (0x0A `.m;mi`, 0x02 `.mi;i`).
  if (!IsMLX && TI.MidStopSlot >= 0) {
    if (Limits.Arch == MicroArch::Poulson) {
      // Poulson even-address MI;;I erratum avoidance (IP[4] == 0).
      if (Limits.AvoidEvenMII && BaseT == 0x02 && (BundleAddrParity & 1U) == 0)
        Score -= 1500;
      else if (!Limits.OptSize)
        Score -= 40;
      else
        Score += 20;
    } else if (Limits.Arch == MicroArch::Merced) {
      if (!Limits.OptSize)
        Score -= 600;
      else
        Score += 20;
    } else {
      // Itanium 2 / Montecito / Tukwila (Doc 323602-001 Table 4-119):
      // A mid-bundle stop only harms dispersal when the post-stop group
      // continues past this bundle (!M.EndsGroup) and needs a full 6-wide
      // window. When the post-stop group finishes inside this bundle
      // (M.EndsGroup), `.m;mi`/`.mi;i` costs zero extra cycles while saving
      // an entire 16-byte 2-NOP bundle.
      if (!Limits.OptSize) {
        if (M.EndsGroup)
          Score -= (CurCycle.BundlesInCycle == 0) ? 120 : 50;
        else
          Score -= (CurCycle.BundlesInCycle == 0) ? 650 : 200;
      } else {
        Score += 20;
      }
    }
  }

  // 2. Evaluate multi-bundle dispersal fit in the current issue cycle.
  DispersalState NextCycle = CurCycle;
  ++NextCycle.BundlesInCycle;
  unsigned PreStopEnd =
      (TI.MidStopSlot >= 0) ? static_cast<unsigned>(TI.MidStopSlot + 1) : 3U;
  if (IsMLX)
    PreStopEnd = 2U;

  bool HasNonBranchInPreStop = false;
  unsigned RealBCount = 0;
  unsigned RealFCount = 0;
  for (unsigned I = 0; I < M.Count; ++I) {
    if (Slice[I].IsRealBranch)
      ++RealBCount;
    else if (M.Slots[I] < PreStopEnd)
      HasNonBranchInPreStop = true;
    if (Slice[I].Unit == IA64::UnitF)
      ++RealFCount;
  }

  addSlotsToDispersal(NextCycle, M.Template, Slice, M, 0, PreStopEnd, Limits);
  bool IsFourth = (CurCycle.BundlesInCycle == 3);
  bool FitsInCurCycle =
      fitsInCycle(NextCycle, Limits, IsFourth, HasNonBranchInPreStop);
  if (M.EndsGroup) {
    // Finishing the stop group inside the current cycle saves a full cycle.
    if (FitsInCurCycle)
      Score += 600;
    else if (CurCycle.BundlesInCycle > 0)
      Score -= 300;
  } else {
    // When the instruction group continues into another bundle anyway, never
    // drop real instructions from a non-stop bundle (creating a 1-instruction
    // 2-NOP bundle) just to avoid hardware split-issue before a full bundle.
    if (FitsInCurCycle)
      Score += 250;
    else if (CurCycle.BundlesInCycle > 0)
      Score -= 100;
    if (!IsMLX && M.Count == 1 && Slice.size() > 1)
      Score -= 300;
  }

  // On Merced, `.mmf` always forces split-issue after itself; penalize mid-group.
  if (Limits.MMFAlwaysSplits && BaseT == 0x0E && !M.EndsGroup)
    Score -= 600;

  // 3. Avoid MBB / BBB templates unless multiple B-unit instructions need them,
  // and strongly penalize branch templates mid-group (hardware split-issue).
  unsigned TemplateBSlots = 0;
  unsigned TemplateFSlots = 0;
  if (!IsMLX) {
    for (unsigned S = 0; S < 3; ++S) {
      if (TI.SlotUnits[S] == IA64::UnitB)
        ++TemplateBSlots;
      else if (TI.SlotUnits[S] == IA64::UnitF)
        ++TemplateFSlots;
    }
  }

  if (TemplateBSlots > 0 && RealBCount == 0)
    Score -= 400;
  if (TemplateBSlots >= 2 && RealBCount < 2)
    Score -= 600;
  if (TemplateBSlots > 0 && !M.EndsGroup)
    Score -= 500;
  if (TemplateFSlots > 0 && RealFCount == 0)
    Score -= 2100;

  // 4. One-bundle lookahead within the same instruction group: preserve scarce
  // I-ports (on Itanium 2) or M-ports (on Itanium 1 / Poulson) for upcoming ops.
  if (!M.EndsGroup && M.Count < Slice.size()) {
    unsigned UpcomingTrueI = 0;
    unsigned UpcomingTrueM = 0;
    unsigned LookaheadEnd =
        std::min<unsigned>(static_cast<unsigned>(Slice.size()), M.Count + 3);
    for (unsigned J = M.Count; J < LookaheadEnd; ++J) {
      if (Slice[J].MustBeFirst)
        break;
      if (Slice[J].Unit == IA64::UnitI)
        ++UpcomingTrueI;
      else if (Slice[J].Unit == IA64::UnitM)
        ++UpcomingTrueM;
      if (Slice[J].StopAfter || Slice[J].MustBeLast)
        break;
    }

    unsigned LookaheadStartSlot =
        (!IsMLX && TI.MidStopSlot >= 0)
            ? static_cast<unsigned>(TI.MidStopSlot + 1)
            : 0U;
    unsigned GroupMSlots = 0;
    unsigned GroupISlots = 0;
    if (IsMLX) {
      GroupMSlots = 1;
    } else {
      for (unsigned S = LookaheadStartSlot; S < 3; ++S) {
        if (TI.SlotUnits[S] == IA64::UnitM)
          ++GroupMSlots;
        else if (TI.SlotUnits[S] == IA64::UnitI)
          ++GroupISlots;
      }
    }

    if (UpcomingTrueI > 0 && Limits.MaxM > Limits.MaxI) {
      Score -= static_cast<int>(GroupISlots) * 60;
      Score += static_cast<int>(GroupMSlots) * 40;
    }
    if (UpcomingTrueM > 0 && !Limits.DynamicAToM) {
      Score -= static_cast<int>(GroupMSlots) * 60;
      Score += static_cast<int>(GroupISlots) * 40;
    }
  }

  // 5. Poulson (Itanium 9500 SDM Table 2-33): A9/A10 MM-ALU ops prefer I-slots
  // and hit a suboptimal TQA steering table in M-slots.
  if (Limits.PreferMMALUInI && !IsMLX) {
    for (unsigned I = 0; I < M.Count; ++I) {
      if (Slice[I].IsA9A10MMALU) {
        if (TI.SlotUnits[M.Slots[I]] == IA64::UnitI)
          Score += 80;
        else if (TI.SlotUnits[M.Slots[I]] == IA64::UnitM)
          Score -= 300;
      }
    }
  }

  // 6. Prefer clean group-ending stop when already stopping after Last.
  if (M.EndsGroup)
    Score += 40;

  // 7. Canonical template preference tie-breakers.
  switch (BaseT) {
  case 0x08: // .mmi
    Score += Limits.DynamicAToM ? 60 : 45;
    break;
  case 0x00: // .mii
    Score += Limits.DynamicAToM ? 50 : 60;
    break;
  case 0x0C: // .mfi
    Score += 55;
    break;
  case 0x0E: // .mmf
    Score += Limits.MMFAlwaysSplits ? 30 : 54;
    break;
  case 0x18: // .mmb
    // On Itanium 2/9100/9300/Poulson (4M/2I or dynamic A->M), prefer `.mmb`
    // over `.mib` whenever slot 1 holds an A-unit op or NOP, preserving scarce
    // I-ports (Poulson A9/A10 MM-ALU ops still prefer `.mib` via section 5).
    Score += Limits.DynamicAToM ? 58 : 48;
    break;
  case 0x10: // .mib
    Score += 52;
    break;
  case 0x1C: // .mfb
    Score += 50;
    break;
  case 0x04: // .mlx
    Score += 45;
    break;
  case 0x0A: // .m;mi
    Score += 42;
    break;
  case 0x02: // .mi;i
    Score += 40;
    break;
  case 0x12: // .mbb
    Score += (RealBCount >= 2) ? 55 : 20;
    break;
  case 0x16: // .bbb
    Score += 10;
    break;
  default:
    break;
  }

  // 8. For K < 3, prefer placing real instructions in lower slots (except B
  // instructions which naturally prefer Slot 2).
  if (!IsMLX) {
    for (unsigned I = 0; I < M.Count; ++I) {
      if (Slice[I].Unit == IA64::UnitB)
        Score += static_cast<int>(M.Slots[I]) * 4;
      else
        Score -= static_cast<int>(M.Slots[I]) * 2;
    }
  }

  return Score;
}

/// Evaluate K=3, K=2, and K=1 uniformly through scoreCandidate() instead of
/// greedily committing to K=3 mid-bundle stop templates.
BundleMatch selectBundleTemplate(ArrayRef<PendingInst> Slice, bool AtGroupStart,
                                 bool ForceEndStopOnLast,
                                 const DispersalState &CurCycle,
                                 const DispersalLimits &Limits,
                                 unsigned BundleAddrParity) {
  assert(!Slice.empty() && "Cannot bundle empty slice");

  unsigned MaxK = std::min<unsigned>(3U, static_cast<unsigned>(Slice.size()));
  bool FoundAny = false;
  int BestScore = std::numeric_limits<int>::min();
  BundleMatch BestMatch;

  auto consider = [&](const BundleMatch &Cand) {
    int S = scoreCandidate(Cand, Slice, CurCycle, Limits, BundleAddrParity);
    if (!FoundAny || S > BestScore) {
      FoundAny = true;
      BestScore = S;
      BestMatch = Cand;
    }
  };

  for (unsigned K = MaxK; K >= 1; --K) {
    for (uint8_t BaseT : AllBaseTemplates) {
      if (Limits.AvoidBBB && BaseT == 0x16)
        continue;

      BundleMatch Cand;
      if (BaseT == 0x04) {
        if (K <= 2 &&
            tryMatchMLX(Slice, K, AtGroupStart, ForceEndStopOnLast, Cand))
          consider(Cand);
        continue;
      }

      if (K == 3) {
        unsigned Assign[3] = {0, 1, 2};
        if (tryMatch3SlotAssignment(BaseT, Slice, 3, Assign, AtGroupStart,
                                    ForceEndStopOnLast, Cand))
          consider(Cand);
      } else if (K == 2) {
        static constexpr unsigned Pairs[3][3] = {
            {0, 1, 0},
            {0, 2, 0},
            {1, 2, 0},
        };
        for (const auto &P : Pairs) {
          if (tryMatch3SlotAssignment(BaseT, Slice, 2, P, AtGroupStart,
                                      ForceEndStopOnLast, Cand))
            consider(Cand);
        }
      } else {
        static constexpr unsigned Slots[3][3] = {
            {0, 0, 0}, {1, 0, 0}, {2, 0, 0}};
        for (const auto &S : Slots) {
          if (tryMatch3SlotAssignment(BaseT, Slice, 1, S, AtGroupStart,
                                      ForceEndStopOnLast, Cand))
            consider(Cand);
        }
      }
    }
  }

  if (FoundAny)
    return BestMatch;

  llvm_unreachable("Every valid IA-64 instruction must match a bundle template");
}

void updateDispersalAfterBundle(DispersalState &Cycle, const BundleMatch &M,
                                ArrayRef<PendingInst> Slice,
                                const DispersalLimits &Limits) {
  const IA64::TemplateInfo &TI = IA64::getTemplateInfo(M.Template);
  const uint8_t BaseT = M.Template & 0xFE;
  const bool IsMLX = (TI.SlotUnits[1] == IA64::UnitL);

  bool HasRealBranch = false;
  bool HasNonBranch = false;
  for (unsigned I = 0; I < M.Count; ++I) {
    if (Slice[I].IsRealBranch)
      HasRealBranch = true;
    else
      HasNonBranch = true;
  }

  // End-of-bundle stop, real branch, or Merced forced `.mmf` split terminates
  // the current issue cycle.
  if (M.EndsGroup || HasRealBranch ||
      (Limits.MMFAlwaysSplits && BaseT == 0x0E)) {
    Cycle.reset();
    return;
  }

  // Mid-bundle stop without end-stop: Group G ended at MidStopSlot, and Group
  // G+1 begins at MidStopSlot + 1 inside this bundle.
  if (TI.MidStopSlot >= 0) {
    Cycle.reset();
    Cycle.BundlesInCycle = 1;
    addSlotsToDispersal(Cycle, M.Template, Slice, M,
                        static_cast<unsigned>(TI.MidStopSlot + 1), 3U, Limits);
    return;
  }

  // Continuation bundle within the same stop group: check whether it merged
  // into the current issue cycle or triggered hardware split-issue.
  DispersalState Trial = Cycle;
  ++Trial.BundlesInCycle;
  addSlotsToDispersal(Trial, M.Template, Slice, M, 0, IsMLX ? 2U : 3U, Limits);
  if (fitsInCycle(Trial, Limits, Cycle.BundlesInCycle == 3, HasNonBranch)) {
    Cycle = Trial;
    if (Cycle.BundlesInCycle >= Limits.MaxBundlesPerCycle)
      Cycle.reset();
  } else {
    // Hardware split-issued before this bundle, so this bundle starts a new cycle.
    Cycle.reset();
    Cycle.BundlesInCycle = 1;
    addSlotsToDispersal(Cycle, M.Template, Slice, M, 0, IsMLX ? 2U : 3U, Limits);
  }
}

void forceStopOnLastBundle(MachineInstr *LastBundleHeader, bool &AtGroupStart,
                           DispersalState &Cycle, bool &Changed) {
  if (LastBundleHeader && !AtGroupStart) {
    int64_t T = LastBundleHeader->getOperand(0).getImm();
    if ((T & 1) == 0) {
      LastBundleHeader->getOperand(0).setImm(T | 1);
      Changed = true;
    }
  }
  AtGroupStart = true;
  Cycle.reset();
}

struct PendingMeta {
  MachineInstr *MI = nullptr;
  unsigned AnchorIdx = 0; // Number of real Pending insts preceding MI.
};

struct EmittedBundleInfo {
  MachineBasicBlock::instr_iterator HeaderIt;
  unsigned StartPos = 0;
  unsigned EndPos = 0;
};

void emitPackedRun(MachineFunction &MF, MachineBasicBlock &MBB,
                   const IA64InstrInfo *TII, const TargetRegisterInfo *TRI,
                   const DispersalLimits &Limits,
                   SmallVectorImpl<PendingInst> &Pending,
                   SmallVectorImpl<PendingMeta> &PendingMetas,
                   bool &AtGroupStart, DispersalState &Cycle,
                   unsigned &BundleAddrParity, MachineInstr *&LastBundleHeader,
                   bool ForceEndStop) {
  if (Pending.empty())
    return;

  if (ForceEndStop)
    Pending.back().StopAfter = true;

  const unsigned N = static_cast<unsigned>(Pending.size());

  // Temporarily splice any interior transparent debug/meta instructions right
  // after Pending.back() so Pending[0..N-1] form a strictly contiguous range
  // in MBB during intra-group packing and bundle finalization. This guarantees
  // `-g` produces bit-for-bit identical bundles to non-`-g`.
  MachineBasicBlock::instr_iterator RunEnd =
      std::next(Pending.back().MI->getIterator());
  for (const PendingMeta &PM : PendingMetas) {
    if (PM.AnchorIdx < N) {
      auto MetaIt = PM.MI->getIterator();
      if (MetaIt != RunEnd && std::next(MetaIt) != RunEnd)
        MBB.splice(RunEnd, &MBB, MetaIt);
    }
  }

  // Template-aware intra-group packing before bundle template selection.
  optimizeStopGroups(MBB, Pending, TII, TRI, Limits);

  SmallVector<EmittedBundleInfo, 8> EmittedBundles;
  unsigned Pos = 0;

  while (Pos < N) {
    ArrayRef<PendingInst> Slice(Pending.data() + Pos, N - Pos);
    BundleMatch M = selectBundleTemplate(Slice, AtGroupStart, ForceEndStop,
                                         Cycle, Limits, BundleAddrParity);
    const IA64::TemplateInfo &TI = IA64::getTemplateInfo(M.Template);
    const bool IsMLX = (TI.SlotUnits[1] == IA64::UnitL);
    const unsigned NumSlots = IsMLX ? 2U : 3U;

    MachineInstr *SlotMIs[3] = {nullptr, nullptr, nullptr};
    for (unsigned I = 0; I < M.Count; ++I)
      SlotMIs[M.Slots[I]] = Slice[I].MI;

    MachineBasicBlock::instr_iterator AfterLast =
        std::next(Slice[M.Count - 1].MI->getIterator());

    MachineInstr *FinalSlots[3] = {nullptr, nullptr, nullptr};
    for (unsigned S = 0; S < NumSlots; ++S) {
      if (SlotMIs[S]) {
        FinalSlots[S] = SlotMIs[S];
        continue;
      }

      MachineBasicBlock::instr_iterator InsertPt = AfterLast;
      for (unsigned NextS = S + 1; NextS < NumSlots; ++NextS) {
        if (SlotMIs[NextS]) {
          InsertPt = SlotMIs[NextS]->getIterator();
          break;
        }
      }

      IA64::UnitKind SlotUnit =
          (IsMLX && S == 1) ? IA64::UnitX : TI.SlotUnits[S];
      unsigned NopOpc = getNopOpcodeForUnit(SlotUnit);
      MachineInstr *NopMI =
          BuildMI(MBB, InsertPt, DebugLoc(), TII->get(NopOpc))
              .addImm(0)
              .addReg(IA64::P0);
      FinalSlots[S] = NopMI;
    }

    MachineBasicBlock::instr_iterator BundleFirst =
        FinalSlots[0]->getIterator();
    MachineBasicBlock::instr_iterator BundleLast =
        std::next(FinalSlots[NumSlots - 1]->getIterator());

    finalizeBundle(MBB, BundleFirst, BundleLast);

    MachineBasicBlock::instr_iterator HeaderIt = std::prev(BundleFirst);
    assert(HeaderIt->isBundle() && "Expected TargetOpcode::BUNDLE header");
    HeaderIt->addOperand(MF, MachineOperand::CreateImm(M.Template));
    assert(HeaderIt->getOperand(0).isImm() &&
           HeaderIt->getOperand(0).getImm() == M.Template &&
           "5-bit template must reside at Operand 0 of TargetOpcode::BUNDLE");

    EmittedBundles.push_back({HeaderIt, Pos, Pos + M.Count});

    LastBundleHeader = &*HeaderIt;
    AtGroupStart = M.EndsGroup;
    BundleAddrParity ^= 1U;
    updateDispersalAfterBundle(Cycle, M, Slice, Limits);
    Pos += M.Count;
  }

  // Re-place interior transparent meta/debug instructions cleanly OUTSIDE the
  // finalized bundles in exact program order:
  //   - IMPLICIT_DEF before the earliest bundle reading its def (or its anchor
  //     bundle), never crossing an earlier def of the same register.
  //   - DBG_VALUE* / DBG_LABEL / KILL / CFI_INSTRUCTION immediately after the
  //     bundle covering AnchorIdx (preserving relative order).
  for (const PendingMeta &PM : PendingMetas) {
    if (PM.AnchorIdx >= N)
      continue;

    MachineBasicBlock::instr_iterator InsertPt = RunEnd;
    if (PM.MI->isImplicitDef()) {
      // IMPLICIT_DEF precedes Pending[AnchorIdx]: find the bundle containing
      // AnchorIdx (`StartPos <= AnchorIdx < EndPos`).
      unsigned BIdx = 0;
      while (BIdx + 1 < EmittedBundles.size() &&
             PM.AnchorIdx >= EmittedBundles[BIdx].EndPos)
        ++BIdx;
      unsigned TargetB = BIdx;
      Register DefReg;
      if (PM.MI->getNumOperands() >= 1 && PM.MI->getOperand(0).isReg() &&
          PM.MI->getOperand(0).getReg().isPhysical())
        DefReg = PM.MI->getOperand(0).getReg();
      if (DefReg) {
        // Walk back to the earliest bundle in this run reading DefReg without
        // passing any earlier bundle that defines DefReg.
        for (unsigned K = BIdx; K > 0; --K) {
          const MachineInstr &PrevHdr = *EmittedBundles[K - 1].HeaderIt;
          if (PrevHdr.modifiesRegister(DefReg, TRI))
            break;
          if (PrevHdr.readsRegister(DefReg, TRI))
            TargetB = K - 1;
        }
      }
      InsertPt = EmittedBundles[TargetB].HeaderIt;
    } else {
      // DBG_VALUE* / DBG_LABEL / KILL / CFI_INSTRUCTION follow Pending[AnchorIdx - 1]:
      // find the bundle containing AnchorIdx - 1 (`AnchorIdx <= EndPos`).
      unsigned BIdx = 0;
      while (BIdx + 1 < EmittedBundles.size() &&
             PM.AnchorIdx > EmittedBundles[BIdx].EndPos)
        ++BIdx;
      if (BIdx + 1 < EmittedBundles.size()) {
        InsertPt = EmittedBundles[BIdx + 1].HeaderIt;
      } else {
        // Last bundle in the run: PM.MI is already sitting right before RunEnd.
        continue;
      }
    }

    auto MetaIt = PM.MI->getIterator();
    if (MetaIt != InsertPt && std::next(MetaIt) != InsertPt)
      MBB.splice(InsertPt, &MBB, MetaIt);
  }

  Pending.clear();
  PendingMetas.clear();
}

PendingInst classifyPendingInst(MachineInstr &MI, IA64::UnitKind Unit,
                                uint64_t TS, const DispersalLimits &Limits) {
  PendingInst PI;
  PI.MI = &MI;
  PI.Unit = Unit;
  PI.TSFlags = TS;
  const unsigned Opc = MI.getOpcode();

  PI.MustBeFirst = IA64::isPlaceFirst(TS);
  PI.MustBeLast =
      IA64::isPlaceLast(TS) || (TS & IA64::TSFlagsPlaceStopAfter) != 0;
  PI.MustBeSlot2 =
      IA64::isPlaceSlot2(TS) ||
      ((Limits.Arch == MicroArch::Merced || Limits.Arch == MicroArch::Poulson) &&
       isBrpOpcode(Opc));
  PI.IsRealBranch = (MI.isBranch() || MI.isCall() || MI.isReturn());
  PI.IsNopX = (Opc == IA64::NOP_X);
  PI.IsA9A10MMALU = (Unit == IA64::UnitA && isA9A10MMALUOpcode(Opc));

  // Microarchitecture-specific asymmetric port classification.
  if (Unit == IA64::UnitM) {
    const bool IsFPLd = isFPLoadInstr(MI);
    const bool IsIntLd = MI.mayLoad() && !MI.mayStore() && !IA64::isFP(TS) &&
                         !IsFPLd && Opc != IA64::LD16 &&
                         Opc != IA64::LD16_NT1 && Opc != IA64::LD16_NTA &&
                         Opc != IA64::LD16_ACQ && Opc != IA64::LD16_ACQ_NT1 &&
                         Opc != IA64::LD16_ACQ_NTA;
    const bool IsStOrSem = MI.mayStore() || Opc == IA64::LD16 ||
                           Opc == IA64::LD16_NT1 || Opc == IA64::LD16_NTA ||
                           Opc == IA64::LD16_ACQ || Opc == IA64::LD16_ACQ_NT1 ||
                           Opc == IA64::LD16_ACQ_NTA;
    const bool IsM0Sys = isM0SystemOpcode(Opc);
    const bool IsM2Sys = isM2SystemOpcode(Opc);

    if (Limits.Arch == MicroArch::Poulson) {
      PI.IsM0Only = IsM0Sys || IsM2Sys;
    } else if (Limits.Arch == MicroArch::Merced) {
      PI.IsM0Only = IsM0Sys || IsM2Sys || isGetfOpcode(Opc) ||
                    isInvalaOpcode(Opc) || (MI.mayLoad() && MI.mayStore());
    } else {
      // Itanium 2 / Montecito / Tukwila:
      //   M0-only: mf/srlz/flushrs/loadrs/itc/itr/indirect mov/break.m
      //   M2-only: getf/alloc/mov.m ar,cr,psr/probe/fc/ptc
      //   M0/M1:   int ld, ldfp*, ldf*.a/.sa/.c.*, chk.a, invala* (+ M0-only)
      //   M2/M3:   st, cmpxchg/xchg/fetchadd/ld16, setf, chk.s.m (+ M2-only)
      PI.IsM0Only = IsM0Sys;
      PI.IsM2Only = IsM2Sys || isGetfOpcode(Opc);
      PI.IsM01Only = PI.IsM0Only || IsIntLd || isFPLoadPairOrAdvOrChk(MI) ||
                     isChkAOpcode(Opc) || isInvalaOpcode(Opc);
      PI.IsM23Only = PI.IsM2Only || IsStOrSem || isSetfOpcode(Opc) ||
                     Opc == IA64::CHK_S_M || Opc == IA64::CHK_S_FP;
    }
  } else if (Unit == IA64::UnitI) {
    PI.IsI0Only = isI0OnlyOpcode(Opc, Limits.Arch);
  } else if (Unit == IA64::UnitF) {
    if (Limits.Arch == MicroArch::Merced)
      PI.IsF0Only = isF0OnlyMerced(MI, TS);
  } else if (Unit == IA64::UnitB) {
    if (Limits.Arch == MicroArch::Poulson)
      PI.IsB2Only = isB2OnlyPoulson(Opc, TS);
  }

  return PI;
}

/// Peek ahead past transparent debug/meta instructions for the next real MI.
MachineInstr *peekNextRealInstr(MachineBasicBlock::iterator It,
                                MachineBasicBlock::iterator End) {
  while (It != End) {
    if (It->getOpcode() == IA64::STOP || isHardBundleBarrier(*It))
      return nullptr;
    if (!isTransparentMeta(*It))
      return &*It;
    ++It;
  }
  return nullptr;
}

} // end anonymous namespace

static bool runIA64BundlerPass(MachineFunction &MF) {
  const IA64Subtarget &STI = MF.getSubtarget<IA64Subtarget>();
  const IA64InstrInfo *TII = STI.getInstrInfo();
  const TargetRegisterInfo *TRI = STI.getRegisterInfo();
  const bool OptSize = MF.getFunction().hasOptSize();
  const DispersalLimits Limits = getDispersalLimits(STI, OptSize);
  bool Changed = false;

  for (MachineBasicBlock &MBB : MF) {
    SmallVector<PendingInst, 16> Pending;
    SmallVector<PendingMeta, 8> PendingMetas;
    IA64MCChecker GroupChecker;
    bool AtGroupStart = true;
    bool SeenFrameSetupInMBB = false;
    bool PendingHasFrameSetup = false;
    unsigned StopsSinceLastFrameSetup = 0;
    DispersalState Cycle;
    unsigned BundleAddrParity = 0;
    MachineInstr *LastBundleHeader = nullptr;

    for (auto It = MBB.begin(), End = MBB.end(); It != End;) {
      MachineInstr &MI = *It++;

      if (MI.getOpcode() == IA64::STOP) {
        if (!Pending.empty()) {
          if (!Pending.back().StopAfter && PendingHasFrameSetup)
            ++StopsSinceLastFrameSetup;
          Pending.back().StopAfter = true;
        } else {
          forceStopOnLastBundle(LastBundleHeader, AtGroupStart, Cycle, Changed);
        }
        GroupChecker.resetGroup();
        MI.eraseFromParent();
        Changed = true;
        continue;
      }

      if (isHardBundleBarrier(MI)) {
        bool NeedStopBeforeBarrier =
            MI.isInlineAsm() || MI.isEHLabel() || MI.isBundle();
        if (!Pending.empty()) {
          emitPackedRun(MF, MBB, TII, TRI, Limits, Pending, PendingMetas,
                        AtGroupStart, Cycle, BundleAddrParity, LastBundleHeader,
                        NeedStopBeforeBarrier);
          PendingHasFrameSetup = false;
          StopsSinceLastFrameSetup = 0;
          Changed = true;
        } else if (NeedStopBeforeBarrier) {
          forceStopOnLastBundle(LastBundleHeader, AtGroupStart, Cycle, Changed);
        }
        if (MI.isInlineAsm() || MI.isBundle()) {
          LastBundleHeader = nullptr;
          AtGroupStart = true;
          Cycle.reset();
          GroupChecker.resetAll();
        } else if (NeedStopBeforeBarrier) {
          GroupChecker.resetGroup();
        }
        continue;
      }

      // Debug and meta instructions are transparent to bundle packing!
      if (isTransparentMeta(MI)) {
        if (!Pending.empty())
          PendingMetas.push_back({&MI, static_cast<unsigned>(Pending.size())});
        continue;
      }

      const uint64_t TS = MI.getDesc().TSFlags;
      IA64::UnitKind Unit = IA64::getUnitKind(TS);
      if (Unit == IA64::UnitNone || Unit == IA64::UnitL) {
        // Unexpected pseudo/non-slot instruction: flush before it and leave it
        // untouched so downstream verification reports it clearly.
        if (!Pending.empty()) {
          emitPackedRun(MF, MBB, TII, TRI, Limits, Pending, PendingMetas,
                        AtGroupStart, Cycle, BundleAddrParity, LastBundleHeader,
                        /*ForceEndStop=*/true);
          PendingHasFrameSetup = false;
          StopsSinceLastFrameSetup = 0;
          Changed = true;
        } else {
          forceStopOnLastBundle(LastBundleHeader, AtGroupStart, Cycle, Changed);
        }
        LastBundleHeader = nullptr;
        AtGroupStart = true;
        Cycle.reset();
        GroupChecker.resetAll();
        continue;
      }

      // Keep the first FrameSetup instruction of a block on a clean bundle
      // boundary (preserving shrink-wrapped `.prologue` entry) and never mix
      // prologue FrameSetup with control flow or FrameDestroy in one bundle.
      // Trailing or interleaved non-control-flow body instructions may pack
      // into free slots of FrameSetup bundles because IA64AsmPrinter records
      // exact sub-instruction slot timestamps. Once a stop separates FrameSetup
      // from a branch/call (no branch template has a mid-bundle stop) or >= 2
      // stops separate FrameSetup from FrameDestroy, they can never land in the
      // same bundle, so avoid splitting the later instruction group.
      const bool CurIsFrameSetup = MI.getFlag(MachineInstr::FrameSetup);
      const bool CurIsFrameDestroy = MI.getFlag(MachineInstr::FrameDestroy);
      const bool CurIsCtrl =
          MI.isCall() || MI.isBranch() || MI.isReturn() || MI.isTerminator();
      const bool FlushForFrameSetup =
          PendingHasFrameSetup &&
          ((CurIsCtrl && StopsSinceLastFrameSetup == 0) ||
           (CurIsFrameDestroy && StopsSinceLastFrameSetup < 2));
      if (!Pending.empty() &&
          ((CurIsFrameSetup && !SeenFrameSetupInMBB) || FlushForFrameSetup)) {
        emitPackedRun(MF, MBB, TII, TRI, Limits, Pending, PendingMetas,
                      AtGroupStart, Cycle, BundleAddrParity, LastBundleHeader,
                      /*ForceEndStop=*/false);
        PendingHasFrameSetup = false;
        StopsSinceLastFrameSetup = 0;
        Changed = true;
      }

      // Verify architectural DV legality via IA64MCChecker (critical for
      // consecutive terminators where IA64StopBitPass cannot insert a
      // non-terminator IA64::STOP between two terminators).
      MCInst TmpMC;
      IA64MCInstLower::lowerToTempMCInst(MI, TmpMC);
      SmallVector<std::string, 2> Diags;
      bool NeedsDVStopBefore =
          GroupChecker.hasInstructionsInGroup() &&
          (GroupChecker.checkInstruction(TmpMC, *TII, Diags) ||
           GroupChecker.requiresStopAfterPrev());

      PendingInst PI = classifyPendingInst(MI, Unit, TS, Limits);

      if (PI.MustBeFirst || (TS & IA64::TSFlagsPlaceStopBefore) != 0 ||
          NeedsDVStopBefore) {
        if (!Pending.empty()) {
          if (!Pending.back().StopAfter && PendingHasFrameSetup)
            ++StopsSinceLastFrameSetup;
          Pending.back().StopAfter = true;
        } else {
          forceStopOnLastBundle(LastBundleHeader, AtGroupStart, Cycle, Changed);
        }
        GroupChecker.resetGroup();
      }

      // Snapshot qualifying predicate mutex relations at this exact group
      // before recording MI (immune to later compares or calls in the run).
      PI.QualPred = static_cast<uint8_t>(getQualPredIndex(MI));
      if (PI.QualPred != 0) {
        uint64_t Mask = 0;
        for (unsigned P = 1; P < 64; ++P) {
          if (GroupChecker.arePredsMutex(PI.QualPred, P))
            Mask |= (1ULL << P);
        }
        PI.QualPredMutex = Mask;
      }

      GroupChecker.recordInstruction(TmpMC, *TII);

      // Determine whether this instruction ends its instruction group.
      // On Itanium 2/9100/9300/Poulson, allow a predicated direct B1
      // conditional branch to co-issue with an immediately following direct B1
      // branch in `.mbb` ONLY when IA64MCChecker confirms zero DVs.
      bool StopAfterCur = PI.MustBeLast || PI.MustBeSlot2 || MI.isCall() ||
                          MI.isReturn() || MI.isIndirectBranch();
      if (!StopAfterCur && MI.isBranch()) {
        bool CanPairMultiWay = false;
        if (Limits.Arch != MicroArch::Merced &&
            isPredicatedDirectCondB1Branch(MI)) {
          if (MachineInstr *NextMI = peekNextRealInstr(It, End)) {
            if (isDirectB1BranchOpcode(NextMI->getOpcode()) &&
                !NextMI->isCall() && !NextMI->isReturn() &&
                !NextMI->isIndirectBranch() &&
                !IA64::isPlaceLast(NextMI->getDesc().TSFlags) &&
                !IA64::isPlaceSlot2(NextMI->getDesc().TSFlags)) {
              MCInst NextMC;
              IA64MCInstLower::lowerToTempMCInst(*NextMI, NextMC);
              SmallVector<std::string, 2> NextDiags;
              CanPairMultiWay =
                  !GroupChecker.checkInstruction(NextMC, *TII, NextDiags);
            }
          }
        }
        StopAfterCur = !CanPairMultiWay;
      }

      PI.StopAfter = StopAfterCur;
      if (StopAfterCur) {
        GroupChecker.resetGroup();
        if (MI.isCall())
          GroupChecker.clearPredRelations();
      }

      if (CurIsFrameSetup) {
        PendingHasFrameSetup = true;
        SeenFrameSetupInMBB = true;
        StopsSinceLastFrameSetup = 0;
      } else if (PendingHasFrameSetup && StopAfterCur) {
        ++StopsSinceLastFrameSetup;
      }
      Pending.push_back(PI);
    }

    if (!Pending.empty()) {
      // Always close the final bundle of every MBB with a stop bit.
      emitPackedRun(MF, MBB, TII, TRI, Limits, Pending, PendingMetas,
                    AtGroupStart, Cycle, BundleAddrParity, LastBundleHeader,
                    /*ForceEndStop=*/true);
      Changed = true;
    } else {
      forceStopOnLastBundle(LastBundleHeader, AtGroupStart, Cycle, Changed);
    }
  }

  // Per Intel SDM Vol. 3 (`br.call`/`brl.call` sets b0 = bundle_ip + 16) and
  // SCRA §11.4 (unwind lookup requires Begin <= b0 < End), emit a trailing
  // 16-byte sentinel bundle whenever a procedure or WinEH funclet's final
  // emitted bundle contains a call instruction.
  auto bundleContainsCall = [](const MachineBasicBlock &MBB,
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
    while (RegionEnd != MFEnd && !RegionEnd->isEHFuncletEntry())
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
        LastIsCall = bundleContainsCall(*MBBI, MI);
        break;
      }
    }

    if (LastIsCall) {
      MachineBasicBlock &TailMBB = *std::prev(RegionEnd);
      auto B0 = BuildMI(TailMBB, TailMBB.end(), DebugLoc(),
                        TII->get(IA64::BREAK_M))
                    .addImm(0)
                    .addReg(IA64::P0);
      BuildMI(TailMBB, TailMBB.end(), DebugLoc(),
              TII->get(IA64::NOP_M))
          .addImm(0)
          .addReg(IA64::P0);
      auto B2 = BuildMI(TailMBB, TailMBB.end(), DebugLoc(),
                        TII->get(IA64::NOP_I))
                    .addImm(0)
                    .addReg(IA64::P0);
      finalizeBundle(TailMBB, B0->getIterator(), std::next(B2->getIterator()));
      MachineBasicBlock::instr_iterator HeaderIt = std::prev(B0->getIterator());
      assert(HeaderIt->isBundle() && "Expected TargetOpcode::BUNDLE header");
      HeaderIt->addOperand(MF, MachineOperand::CreateImm(0x09));
      Changed = true;
    }

    RegionBegin = RegionEnd;
  }

  // Populate exact bundle-relative `tag13` hints on `mov.ret* b0 = rN, tag13`
  // instructions whose matching `br.ret b0` lies within the same MBB and
  // signed 13-bit byte displacement range (`timm9c << 4`, 16-byte aligned).
  auto isMovRetToB0 = [](const MachineInstr &MI) -> bool {
    switch (MI.getOpcode()) {
    case IA64::MOV_RET_TO_BR:
    case IA64::MOV_RET_TO_BR_SPTK:
    case IA64::MOV_RET_TO_BR_DPTK:
    case IA64::MOV_RET_TO_BR_IMP:
    case IA64::MOV_RET_TO_BR_SPTK_IMP:
    case IA64::MOV_RET_TO_BR_DPTK_IMP:
      return MI.getNumOperands() >= 3 && MI.getOperand(0).isReg() &&
             MI.getOperand(0).getReg() == IA64::B0 &&
             MI.getOperand(2).isImm() && MI.getOperand(2).getImm() == 0;
    default:
      return false;
    }
  };
  auto isBrRetB0 = [](const MachineInstr &MI) -> bool {
    if (!MI.isReturn() || MI.getNumOperands() < 1 || !MI.getOperand(0).isReg())
      return false;
    return MI.getOperand(0).getReg() == IA64::B0;
  };

  for (MachineBasicBlock &MBB : MF) {
    int64_t CurBundleIdx = 0;
    MachineInstr *PendingMovRet = nullptr;
    int64_t MovRetBundleIdx = 0;

    for (MachineInstr &MI : MBB) {
      if (isTransparentMeta(MI) || MI.isPosition())
        continue;
      if (MI.isInlineAsm()) {
        PendingMovRet = nullptr;
        continue;
      }
      if (MI.getOpcode() == IA64::CLEANUPRET) {
        if (PendingMovRet) {
          int64_t ByteDist = (CurBundleIdx - MovRetBundleIdx) * 16;
          if (ByteDist > 0 && isInt<13>(ByteDist)) {
            PendingMovRet->getOperand(2).setImm(ByteDist);
            Changed = true;
          }
          PendingMovRet = nullptr;
        }
        CurBundleIdx += 1;
        continue;
      }
      if (MI.getOpcode() == IA64::CATCHRET) {
        if (PendingMovRet) {
          int64_t ByteDist = (CurBundleIdx + 1 - MovRetBundleIdx) * 16;
          if (ByteDist > 0 && isInt<13>(ByteDist)) {
            PendingMovRet->getOperand(2).setImm(ByteDist);
            Changed = true;
          }
          PendingMovRet = nullptr;
        }
        CurBundleIdx += 2;
        continue;
      }
      if (MI.isBundle()) {
        for (auto S = std::next(MI.getIterator()), E = MBB.instr_end();
             S != E && S->isInsideBundle(); ++S) {
          if (isTransparentMeta(*S) || S->isPosition())
            continue;
          if (isMovRetToB0(*S)) {
            PendingMovRet = &*S;
            MovRetBundleIdx = CurBundleIdx;
          } else if (isBrRetB0(*S)) {
            if (PendingMovRet) {
              int64_t ByteDist = (CurBundleIdx - MovRetBundleIdx) * 16;
              if (ByteDist > 0 && isInt<13>(ByteDist)) {
                PendingMovRet->getOperand(2).setImm(ByteDist);
                Changed = true;
              }
              PendingMovRet = nullptr;
            }
          } else if (S->modifiesRegister(IA64::B0, TRI)) {
            PendingMovRet = nullptr;
          }
        }
        CurBundleIdx += 1;
      } else {
        PendingMovRet = nullptr;
      }
    }
  }

  return Changed;
}

namespace {

class IA64BundlerLegacy : public MachineFunctionPass {
public:
  static char ID;

  IA64BundlerLegacy() : MachineFunctionPass(ID) {
    initializeIA64BundlerLegacyPass(*PassRegistry::getPassRegistry());
  }

  StringRef getPassName() const override {
    return "IA-64 128-bit bundle packetizer pass";
  }

  MachineFunctionProperties getRequiredProperties() const override {
    return MachineFunctionProperties().setNoVRegs();
  }

  bool runOnMachineFunction(MachineFunction &MF) override {
    return runIA64BundlerPass(MF);
  }
};

} // end anonymous namespace

char IA64BundlerLegacy::ID = 0;

INITIALIZE_PASS(IA64BundlerLegacy, "ia64-bundler",
                "IA-64 128-bit bundle packetizer pass", false, false)

FunctionPass *llvm::createIA64BundlerPass() {
  return new IA64BundlerLegacy();
}

PreservedAnalyses
IA64BundlerPass::run(MachineFunction &MF,
                     MachineFunctionAnalysisManager &MFAM) {
  MFPropsModifier _(*this, MF);
  if (!runIA64BundlerPass(MF))
    return PreservedAnalyses::all();
  auto PA = getMachineFunctionPassPreservedAnalyses();
  PA.preserveSet<CFGAnalyses>();
  return PA;
}
