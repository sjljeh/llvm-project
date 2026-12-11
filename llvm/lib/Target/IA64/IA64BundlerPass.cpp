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
#include "llvm/ADT/bit.h"
#include "llvm/CodeGen/LivePhysRegs.h"
#include "llvm/CodeGen/MFPropsModifier.h"
#include "llvm/CodeGen/MachineBasicBlock.h"
#include "llvm/CodeGen/MachineFunction.h"
#include "llvm/CodeGen/MachineFunctionPass.h"
#include "llvm/CodeGen/MachineInstrBuilder.h"
#include "llvm/CodeGen/MachineInstrBundle.h"
#include "llvm/CodeGen/MachineMemOperand.h"
#include "llvm/CodeGen/MachinePassManager.h"
#include "llvm/CodeGen/MachineRegisterInfo.h"
#include "llvm/IR/Function.h"
#include "llvm/IR/LLVMContext.h"
#include "llvm/MC/MCInst.h"
#include "llvm/PassRegistry.h"
#include "llvm/Support/BranchProbability.h"
#include "llvm/Support/CommandLine.h"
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
#include <vector>

#define DEBUG_TYPE "ia64-bundler"

using namespace llvm;

static cl::opt<bool> EnableCrossGroupDPBundler(
    "ia64-cross-group-dp-bundler", cl::init(true), cl::Hidden,
    cl::desc("Enable boundary-conditioned cross-stop-group shortest-path DP "
             "bundler on IA-64"));

static cl::opt<bool> EnableCrossGroupBalance(
    "ia64-cross-group-balance", cl::init(true), cl::Hidden,
    cl::desc("Enable pre-DP cross-stop-group 1-op deferral and pull-up "
             "balancing on IA-64"));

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
  bool IsEpilogueSpRestore = false;
  bool IsChkS = false;
  bool IsDualUnitChkS = false;
  bool IsFrameSetup = false;
  bool IsFrameDestroy = false;
  uint8_t QualPred = 0;
  uint64_t QualPredMutex = 0;
  unsigned OrigIdx = 0;
  uint16_t CFIRegion = 0;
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
  case IA64::CHK_S_I:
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
         Opc == IA64::CLRRRB || Opc == IA64::CLRRRB_PR || isBrpOpcode(Opc);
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

bool isDirectRetBranchOpcode(unsigned Opc) {
  switch (Opc) {
  case IA64::BR_RET_SPTK_FEW:
  case IA64::BR_RET_SPTK_FEW_CLR:
  case IA64::BR_RET_SPTK_MANY:
  case IA64::BR_RET_SPTK_MANY_CLR:
  case IA64::BR_RET_SPNT_FEW:
  case IA64::BR_RET_SPNT_FEW_CLR:
  case IA64::BR_RET_SPNT_MANY:
  case IA64::BR_RET_SPNT_MANY_CLR:
  case IA64::BR_RET_DPTK_FEW:
  case IA64::BR_RET_DPTK_FEW_CLR:
  case IA64::BR_RET_DPTK_MANY:
  case IA64::BR_RET_DPTK_MANY_CLR:
  case IA64::BR_RET_DPNT_FEW:
  case IA64::BR_RET_DPNT_FEW_CLR:
  case IA64::BR_RET_DPNT_MANY:
  case IA64::BR_RET_DPNT_MANY_CLR:
    return true;
  default:
    return false;
  }
}

bool isPredicatedRetBranch(const MachineInstr &MI) {
  return !MI.isPseudo() && !MI.getFlag(MachineInstr::FrameDestroy) &&
         isDirectRetBranchOpcode(MI.getOpcode()) && MI.getNumOperands() >= 2 &&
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
    return P.MustBeFirst || P.MustBeLast || P.MustBeSlot2 || P.IsChkS ||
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

  // Never move a predicate writer Y ahead of a predicated instruction X when Y
  // overwrites a predicate P that is mutually exclusive with X.QualPred; doing
  // so places Y between an earlier (P)-guarded instruction and X, invalidating
  // the (P, X.QualPred) mutex relation in IA64MCChecker / assembler DV checks.
  if (X.QualPred != 0 && X.QualPredMutex != 0) {
    unsigned YOpc = MY.getOpcode();
    if (YOpc == IA64::MOV_TO_PR || YOpc == IA64::MOV_TO_PR_ROT ||
        YOpc == IA64::CLRRRB || YOpc == IA64::CLRRRB_PR)
      return false;
    for (const MachineOperand &MOY : MY.operands()) {
      if (!MOY.isReg() || !MOY.isDef() || !MOY.getReg().isPhysical())
        continue;
      MCRegister RY = MOY.getReg().asMCReg();
      if (RY >= IA64::P1 && RY <= IA64::P63) {
        unsigned PNum = RY - IA64::P0;
        if ((X.QualPredMutex & (1ULL << PNum)) != 0)
          return false;
      }
    }
  }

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
  auto definesOverlappingReg = [&](const MachineInstr &MI, MCRegister Reg) {
    for (const MachineOperand &MO : MI.operands()) {
      if (MO.isReg() && MO.isDef() && MO.getReg().isPhysical() &&
          !isConstantHardwiredReg(MO.getReg().asMCReg()) &&
          TRI->regsOverlap(MO.getReg().asMCReg(), Reg))
        return true;
    }
    return false;
  };

  // EarlierNew was formerly after LaterNew; if EarlierNew killed a register
  // that LaterNew also reads, transfer/clear the kill flag so MachineVerifier
  // stays consistent. Never transfer kill onto LaterNew if EarlierNew also
  // defines an overlapping register.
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
        if (RE == RL && !definesOverlappingReg(EarlierNew, RL))
          MOL.setIsKill(true);
        break;
      }
    }
  }

  // If EarlierNew defines a physical register that LaterNew kills (e.g. after a
  // multi-step swap involving mutually exclusive predicates), clear LaterNew's
  // kill flag so it never kills EarlierNew's newly preceding definition.
  for (MachineOperand &MOL : LaterNew.operands()) {
    if (!MOL.isReg() || !MOL.isUse() || MOL.isUndef() || !MOL.isKill() ||
        !MOL.getReg().isPhysical())
      continue;
    MCRegister RL = MOL.getReg().asMCReg();
    if (!isConstantHardwiredReg(RL) && definesOverlappingReg(EarlierNew, RL))
      MOL.setIsKill(false);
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
    if (P.Unit == IA64::UnitM || P.IsDualUnitChkS) {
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
    if (P.Unit == IA64::UnitI || P.IsDualUnitChkS) {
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
      if (Assigned) {
        ++S.TemplateI;
        recordIInst(*Assigned);
      } else if (Limits.NopsConsumePorts) {
        ++S.TemplateI;
        ++S.TotalALU;
      } else if (Limits.Arch == MicroArch::Itanium2 ||
                 Limits.Arch == MicroArch::MontecitoTukwila) {
        // On Itanium 2/9100/9300, a 3rd I-slot (`nop.i`) still triggers a
        // template-level dispersal split unless preceded by a steerable A-op;
        // tracking TemplateI lets solveGroupWithBoundary select `.mmb` + `nop.b`
        // to avoid the split. On Poulson, squashed `nop.i` consumes no I-port.
        ++S.TemplateI;
      }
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

      // Epilogue stack-pointer restore (`adds r12 = +FrameSize, r12`) prefers
      // M-slots so it never steals scarce I-slots from `mov.ret b0` /
      // `mov.i ar.pfs` / `mov pr`.
      if (P.IsEpilogueSpRestore) {
        if (SlotU == IA64::UnitM)
          Pri += 90;
        else if (SlotU == IA64::UnitI)
          Pri -= 90;
      }

      // On Itanium 2/9100/9300, avoid congesting M01/M23/I0 within the cycle.
      if (SlotU == IA64::UnitM && (P.Unit == IA64::UnitM || P.IsDualUnitChkS)) {
        if (P.IsM0Only && CurCycle.M0Only >= Limits.MaxM0)
          Pri -= 60;
        if (P.IsM2Only && CurCycle.M2Only >= Limits.MaxM2)
          Pri -= 60;
        if (P.IsM01Only && CurCycle.M01Only >= Limits.MaxM01)
          Pri -= 40;
        if (P.IsM23Only && CurCycle.M23Only >= Limits.MaxM23)
          Pri -= 40;
      } else if (SlotU == IA64::UnitI &&
                 (P.Unit == IA64::UnitI || P.IsDualUnitChkS)) {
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
          unsigned UnitBCount = 0;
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
              if (P.Unit == IA64::UnitB)
                ++UnitBCount;
              if (Limits.PreferMMALUInI && P.IsA9A10MMALU &&
                  TI.SlotUnits[S] == IA64::UnitM)
                BundlePenalty += 300;
              if (P.IsEpilogueSpRestore) {
                if (TI.SlotUnits[S] == IA64::UnitM)
                  BundlePenalty -= 90;
                else if (TI.SlotUnits[S] == IA64::UnitI)
                  BundlePenalty += 90;
              }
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
          if (TemplateB > 0 && UnitBCount == 0)
            continue;
          if (TemplateB >= 2 && UnitBCount < 2)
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
                   const DispersalLimits &Limits, unsigned BundleAddrParity,
                   bool ParityKnown) {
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
      if (Limits.AvoidEvenMII && BaseT == 0x02 &&
          (!ParityKnown || (BundleAddrParity & 1U) == 0))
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
    if (Slice[I].Unit == IA64::UnitB)
      ++RealBCount;
    if (!Slice[I].IsRealBranch && M.Slots[I] < PreStopEnd)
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

  // 5b. Epilogue stack-pointer restore (`adds r12 = +FrameSize, r12`) strongly
  // prefers M-slots so it never steals I-slots from `mov.ret b0` / `mov.i
  // ar.pfs` / `mov pr`.
  if (!IsMLX) {
    for (unsigned I = 0; I < M.Count; ++I) {
      if (Slice[I].IsEpilogueSpRestore) {
        if (TI.SlotUnits[M.Slots[I]] == IA64::UnitM)
          Score += 90;
        else if (TI.SlotUnits[M.Slots[I]] == IA64::UnitI)
          Score -= 90;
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
                                 unsigned BundleAddrParity, bool ParityKnown) {
  assert(!Slice.empty() && "Cannot bundle empty slice");

  unsigned MaxK = std::min<unsigned>(3U, static_cast<unsigned>(Slice.size()));
  bool FoundAny = false;
  int BestScore = std::numeric_limits<int>::min();
  BundleMatch BestMatch;

  auto consider = [&](const BundleMatch &Cand) {
    int S = scoreCandidate(Cand, Slice, CurCycle, Limits, BundleAddrParity,
                           ParityKnown);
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
      if (Limits.AvoidEvenMII && BaseT == 0x02 &&
          (!ParityKnown || (BundleAddrParity & 1U) == 0))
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

//===----------------------------------------------------------------------===//
// Boundary-Conditioned Cross-Stop-Group Shortest-Path DP Bundler
//===----------------------------------------------------------------------===//

enum class BridgeKind : uint8_t {
  Clean = 0,  // Group boundary lies cleanly on a 16-byte bundle boundary
  TailM = 1,  // 1 M/A op carried over to Slot 0 of `.m;mi` (0x0A/0x0B)
  TailMI = 2, // 1 (Slot 1) or 2 (Slots 0,1) ops carried over to `.mi;i` (0x02/0x03)
  NumKinds = 3,
};

struct DPCost {
  unsigned Cycles = 0;
  unsigned Bundles = 0;
  unsigned Nops = 0;
  unsigned PartialBundles = 0;
  int MicroPen = 0;

  bool betterThan(const DPCost &Other, bool OptSize) const {
    if (OptSize) {
      if (Bundles != Other.Bundles)
        return Bundles < Other.Bundles;
      if (Nops != Other.Nops)
        return Nops < Other.Nops;
      if (PartialBundles != Other.PartialBundles)
        return PartialBundles < Other.PartialBundles;
      if (Cycles != Other.Cycles)
        return Cycles < Other.Cycles;
      return MicroPen < Other.MicroPen;
    }
    if (Cycles != Other.Cycles)
      return Cycles < Other.Cycles;
    if (Bundles != Other.Bundles)
      return Bundles < Other.Bundles;
    if (Nops != Other.Nops)
      return Nops < Other.Nops;
    if (PartialBundles != Other.PartialBundles)
      return PartialBundles < Other.PartialBundles;
    return MicroPen < Other.MicroPen;
  }

  DPCost operator+(const DPCost &RHS) const {
    return {Cycles + RHS.Cycles, Bundles + RHS.Bundles, Nops + RHS.Nops,
            PartialBundles + RHS.PartialBundles, MicroPen + RHS.MicroPen};
  }
};

struct GroupPlan {
  bool Valid = false;
  DPCost Cost;
  uint8_t OrderLen = 0;
  uint8_t Order[12] = {};

  bool HasInBridge = false;
  uint8_t InBridgeTemplate = 0;
  uint8_t InPostCount = 0;
  uint8_t InPostSlots[2] = {0, 0};

  SmallVector<BundleMatch, 6> InteriorBundles;

  uint8_t OutTailCount = 0;
  uint8_t OutTailSlots[2] = {0, 0};

  DispersalState EndCycle;
  uint8_t EndParity = 0;
};

int getDPTemplateBasePenalty(uint8_t BaseT, const DispersalLimits &Limits,
                             unsigned RealBCount) {
  switch (BaseT) {
  case 0x08: // .mmi
    return Limits.DynamicAToM ? 0 : 15;
  case 0x00: // .mii
    return Limits.DynamicAToM ? 10 : 0;
  case 0x0C: // .mfi
    return 5;
  case 0x0E: // .mmf
    return Limits.MMFAlwaysSplits ? 30 : 6;
  case 0x18: // .mmb
    return Limits.DynamicAToM ? 2 : 12;
  case 0x10: // .mib
    return 8;
  case 0x1C: // .mfb
    return 10;
  case 0x04: // .mlx
    return 15;
  case 0x0A: // .m;mi
    return 18;
  case 0x02: // .mi;i
    return 20;
  case 0x12: // .mbb
    return (RealBCount >= 2) ? 5 : 40;
  case 0x16: // .bbb
    return 50;
  default:
    return 60;
  }
}

int getDPSlotAffinityPenalty(const PendingInst &P, IA64::UnitKind SlotU,
                             unsigned SlotIdx, const DispersalLimits &Limits) {
  int Pen = 0;
  if (Limits.PreferMMALUInI && P.IsA9A10MMALU) {
    if (SlotU == IA64::UnitI)
      Pen -= 80;
    else if (SlotU == IA64::UnitM)
      Pen += 300;
  }
  if (P.IsEpilogueSpRestore) {
    if (SlotU == IA64::UnitM)
      Pen -= 90;
    else if (SlotU == IA64::UnitI)
      Pen += 90;
  }
  if (P.Unit == IA64::UnitB)
    Pen -= static_cast<int>(SlotIdx) * 4;
  else
    Pen += static_cast<int>(SlotIdx) * 2;
  return Pen;
}

unsigned computePreStopExtraCycles(const DispersalState &CurCycle,
                                   uint8_t BaseT,
                                   ArrayRef<PendingInst> TailInsts,
                                   const unsigned (&TailSlots)[3],
                                   unsigned PreStopEnd,
                                   const DispersalLimits &Limits) {
  if (CurCycle.BundlesInCycle == 0)
    return 1U;
  BundleMatch PreM;
  PreM.Template = BaseT;
  PreM.Count = static_cast<unsigned>(TailInsts.size());
  for (unsigned I = 0; I < PreM.Count; ++I)
    PreM.Slots[I] = TailSlots[I];
  PreM.EndsGroup = true;

  DispersalState Trial = CurCycle;
  ++Trial.BundlesInCycle;
  addSlotsToDispersal(Trial, BaseT, TailInsts, PreM, 0, PreStopEnd, Limits);
  bool IsFourth = (CurCycle.BundlesInCycle == 3);
  return fitsInCycle(Trial, Limits, IsFourth, /*HasNonBranchInBundle=*/true)
             ? 0U
             : 1U;
}

unsigned advanceCycleForNormalBundle(const DispersalState &CurCycle,
                                     uint8_t BaseT,
                                     ArrayRef<PendingInst> ChosenInsts,
                                     const BundleMatch &Match, bool IsMLX,
                                     const DispersalLimits &Limits,
                                     DispersalState &OutCycle) {
  bool HasRealBranch = false;
  bool HasNonBranch = false;
  for (const PendingInst &P : ChosenInsts) {
    if (P.IsRealBranch)
      HasRealBranch = true;
    else
      HasNonBranch = true;
  }

  unsigned SlotEnd = IsMLX ? 2U : 3U;
  DispersalState Single;
  Single.BundlesInCycle = 1;
  addSlotsToDispersal(Single, BaseT, ChosenInsts, Match, 0, SlotEnd, Limits);
  bool SingleFits = fitsInCycle(Single, Limits, /*IsFourth=*/false, HasNonBranch);

  unsigned ExtraCycles = 0;
  if (!SingleFits) {
    // Asymmetric single-bundle port overflow (e.g. 2 I0-only ops in `.mii` or
    // 2 M0-only ops in `.mmi`) triggers an intra-bundle hardware split (+1
    // extra cycle beyond the bundle's base cycle).
    ExtraCycles = 2U;
    OutCycle.reset();
    if (!Match.EndsGroup && !HasRealBranch && !IsMLX &&
        !(Limits.MMFAlwaysSplits && BaseT == 0x0E)) {
      OutCycle.BundlesInCycle = 1;
      addSlotsToDispersal(OutCycle, BaseT, ChosenInsts, Match, 2U, 3U, Limits);
    }
    return ExtraCycles;
  }

  if (CurCycle.BundlesInCycle == 0) {
    ExtraCycles = 1U;
    OutCycle = Single;
  } else {
    DispersalState Trial = CurCycle;
    ++Trial.BundlesInCycle;
    addSlotsToDispersal(Trial, BaseT, ChosenInsts, Match, 0, SlotEnd, Limits);
    bool IsFourth = (CurCycle.BundlesInCycle == 3);
    if (fitsInCycle(Trial, Limits, IsFourth, HasNonBranch)) {
      ExtraCycles = 0U;
      OutCycle = Trial;
    } else {
      ExtraCycles = 1U;
      OutCycle = Single;
    }
  }

  if (Match.EndsGroup || HasRealBranch ||
      OutCycle.BundlesInCycle >= Limits.MaxBundlesPerCycle ||
      (Limits.MMFAlwaysSplits && BaseT == 0x0E)) {
    OutCycle.reset();
  }
  return ExtraCycles;
}

/// Solve a single stop group G (1 <= K <= 12) for a fixed incoming bridge mode
/// and parity, simultaneously populating optimal plans for all reachable
/// outgoing bridge modes (Clean, TailM, TailMI) and parities.
void solveGroupWithBoundary(
    ArrayRef<PendingInst> Group, const uint16_t DepMask[12], BridgeKind InMode,
    uint8_t InParity, bool ParityKnown, bool InAtGroupStart,
    const DispersalState &InCycle, bool StopAfterGroup, bool CanExportM,
    bool CanExportMI, const DispersalLimits &Limits,
    GroupPlan (&BestOut)[static_cast<unsigned>(BridgeKind::NumKinds)][2]) {
  const unsigned K = static_cast<unsigned>(Group.size());
  assert(K >= 1 && K <= 12);
  const uint16_t FullMask = static_cast<uint16_t>((1U << K) - 1U);

  auto PoulsonForbidsMIIAt = [&](uint8_t P) -> bool {
    return Limits.AvoidEvenMII && (!ParityKnown || (P & 1U) == 0);
  };

  if (InMode == BridgeKind::TailMI && PoulsonForbidsMIIAt(InParity))
    return;

  struct InnerState {
    uint16_t Placed = 0;
    uint8_t OrderLen = 0;
    uint8_t Order[12] = {};
    DispersalState Cycle;
    uint8_t Parity = 0;
    DPCost Cost;
    bool HasInBridge = false;
    uint8_t InBridgeTemplate = 0;
    uint8_t InPostCount = 0;
    uint8_t InPostSlots[2] = {0, 0};
    SmallVector<BundleMatch, 6> Bundles;
  };

  auto relaxOut = [&](BridgeKind OutMode, uint8_t OutParity,
                      const InnerState &St, const DPCost &FinalCost,
                      const DispersalState &FinalCycle,
                      unsigned TailCount = 0, uint8_t TailSlot0 = 0,
                      uint8_t TailSlot1 = 0,
                      const uint8_t *TailIndices = nullptr) {
    GroupPlan &Dst = BestOut[static_cast<unsigned>(OutMode)][OutParity & 1U];
    if (Dst.Valid && !FinalCost.betterThan(Dst.Cost, Limits.OptSize))
      return;
    Dst.Valid = true;
    Dst.Cost = FinalCost;
    Dst.OrderLen = static_cast<uint8_t>(St.OrderLen + TailCount);
    for (unsigned I = 0; I < St.OrderLen; ++I)
      Dst.Order[I] = St.Order[I];
    for (unsigned I = 0; I < TailCount; ++I)
      Dst.Order[St.OrderLen + I] = TailIndices[I];
    Dst.HasInBridge = St.HasInBridge;
    Dst.InBridgeTemplate = St.InBridgeTemplate;
    Dst.InPostCount = St.InPostCount;
    Dst.InPostSlots[0] = St.InPostSlots[0];
    Dst.InPostSlots[1] = St.InPostSlots[1];
    Dst.InteriorBundles = St.Bundles;
    Dst.OutTailCount = static_cast<uint8_t>(TailCount);
    Dst.OutTailSlots[0] = TailSlot0;
    Dst.OutTailSlots[1] = TailSlot1;
    Dst.EndCycle = FinalCycle;
    Dst.EndParity = OutParity & 1U;
  };

  // Pick best ready instruction for a slot (matching packStopGroupWindow
  // affinity rules plus epilogue SP-restore M-slot affinity).
  auto pickBestForSlot = [&](uint16_t CurPlaced, IA64::UnitKind SlotU,
                             unsigned SlotIdx, bool IsGroupStart,
                             const DispersalState &CurCycle,
                             bool RequireI0Only = false,
                             bool AllowMustBeLast = true) -> int {
    int BestIdx = -1;
    int BestPri = std::numeric_limits<int>::min();

    for (unsigned I = 0; I < K; ++I) {
      uint16_t Bit = static_cast<uint16_t>(1U << I);
      if (CurPlaced & Bit)
        continue;
      if ((DepMask[I] & ~CurPlaced) != 0)
        continue;

      const PendingInst &P = Group[I];
      if (!IA64::unitFitsSlot(P.Unit, SlotU))
        continue;
      if (RequireI0Only && (P.Unit != IA64::UnitI || !P.IsI0Only))
        continue;
      if (P.MustBeFirst && !(IsGroupStart && SlotIdx == 0))
        continue;
      if (P.MustBeSlot2 && SlotIdx != 2)
        continue;
      const bool IsLastSlot =
          (SlotU == IA64::UnitX) ? (SlotIdx == 1) : (SlotIdx == 2);
      if (P.MustBeLast && (!AllowMustBeLast || !IsLastSlot))
        continue;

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

      if (P.IsEpilogueSpRestore) {
        if (SlotU == IA64::UnitM)
          Pri += 90;
        else if (SlotU == IA64::UnitI)
          Pri -= 90;
      }

      if (SlotU == IA64::UnitM && (P.Unit == IA64::UnitM || P.IsDualUnitChkS)) {
        if (P.IsM0Only && CurCycle.M0Only >= Limits.MaxM0)
          Pri -= 60;
        if (P.IsM2Only && CurCycle.M2Only >= Limits.MaxM2)
          Pri -= 60;
        if (P.IsM01Only && CurCycle.M01Only >= Limits.MaxM01)
          Pri -= 40;
        if (P.IsM23Only && CurCycle.M23Only >= Limits.MaxM23)
          Pri -= 40;
      } else if (SlotU == IA64::UnitI &&
                 (P.Unit == IA64::UnitI || P.IsDualUnitChkS)) {
        if (P.IsI0Only && CurCycle.I0Only >= Limits.MaxI0)
          Pri -= 60;
      }

      Pri -= static_cast<int>(I);
      if (BestIdx == -1 || Pri > BestPri) {
        BestIdx = static_cast<int>(I);
        BestPri = Pri;
      }
    }
    return BestIdx;
  };

  // Pick distinct representative ready indices for bridge post-stop slots
  // (up to 1 strict-unit + 1 A-unit candidate) so seeding stays O(K).
  auto pickBridgeRoots = [&](uint16_t CurPlaced, IA64::UnitKind SlotU,
                             unsigned SlotIdx, bool AllowMustBeFirst,
                             bool AllowMustBeLastIfFinal,
                             SmallVectorImpl<uint8_t> &OutCands) {
    int BestStrict = -1, BestStrictPri = std::numeric_limits<int>::min();
    int BestA = -1, BestAPri = std::numeric_limits<int>::min();
    for (unsigned I = 0; I < K; ++I) {
      uint16_t Bit = static_cast<uint16_t>(1U << I);
      if (CurPlaced & Bit)
        continue;
      if ((DepMask[I] & ~CurPlaced) != 0)
        continue;
      const PendingInst &P = Group[I];
      if (!IA64::unitFitsSlot(P.Unit, SlotU))
        continue;
      if (P.IsEpilogueSpRestore && SlotU == IA64::UnitI)
        continue;
      if (P.MustBeFirst && !AllowMustBeFirst)
        continue;
      if (P.MustBeSlot2)
        continue;
      uint16_t NextPlaced = static_cast<uint16_t>(CurPlaced | Bit);
      if (P.MustBeLast && !(AllowMustBeLastIfFinal && NextPlaced == FullMask))
        continue;

      int Pri = -getDPSlotAffinityPenalty(P, SlotU, SlotIdx, Limits) -
                static_cast<int>(I);
      if (P.Unit == SlotU) {
        if (BestStrict == -1 || Pri > BestStrictPri) {
          BestStrict = static_cast<int>(I);
          BestStrictPri = Pri;
        }
      } else {
        if (BestA == -1 || Pri > BestAPri) {
          BestA = static_cast<int>(I);
          BestAPri = Pri;
        }
      }
    }
    if (BestStrict >= 0)
      OutCands.push_back(static_cast<uint8_t>(BestStrict));
    if (BestA >= 0)
      OutCands.push_back(static_cast<uint8_t>(BestA));
  };

  SmallVector<InnerState, 24> Beam;
  const unsigned MercedMidStopExtra =
      (Limits.Arch == MicroArch::Merced) ? 1U : 0U;

  if (InMode == BridgeKind::Clean) {
    InnerState Init;
    Init.Cycle = InCycle;
    Init.Parity = InParity & 1U;
    Beam.push_back(std::move(Init));
  } else if (InMode == BridgeKind::TailM) {
    // Post-stop half of `.m;mi` (0x0A/0x0B): Slot 1 (M/A) and/or Slot 2 (I/A).
    auto addMBridgeSeed = [&](const uint8_t *Idxs, const uint8_t *Slots,
                              unsigned Cnt, unsigned PostNops) {
      uint16_t Placed = 0;
      PendingInst PostInsts[2];
      BundleMatch PostM;
      PostM.Count = Cnt;
      int SlotPen = 0;
      bool HasMustBeLast = false;
      for (unsigned J = 0; J < Cnt; ++J) {
        Placed |= static_cast<uint16_t>(1U << Idxs[J]);
        PostInsts[J] = Group[Idxs[J]];
        PostM.Slots[J] = Slots[J];
        IA64::UnitKind SU = (Slots[J] == 1) ? IA64::UnitM : IA64::UnitI;
        SlotPen += getDPSlotAffinityPenalty(PostInsts[J], SU, Slots[J], Limits);
        if (PostInsts[J].MustBeLast)
          HasMustBeLast = true;
      }
      bool EndStop = (Placed == FullMask) && (StopAfterGroup || HasMustBeLast);
      uint8_t Tpl = static_cast<uint8_t>(0x0A | (EndStop ? 1U : 0U));
      PostM.Template = Tpl;
      PostM.EndsGroup = EndStop;

      InnerState Seed;
      Seed.Placed = Placed;
      Seed.OrderLen = static_cast<uint8_t>(Cnt);
      for (unsigned J = 0; J < Cnt; ++J) {
        Seed.Order[J] = Idxs[J];
        Seed.InPostSlots[J] = Slots[J];
      }
      Seed.HasInBridge = true;
      Seed.InBridgeTemplate = Tpl;
      Seed.InPostCount = static_cast<uint8_t>(Cnt);
      Seed.Parity = (InParity ^ 1U) & 1U;
      Seed.Cost.Cycles = 1U + MercedMidStopExtra;
      Seed.Cost.Bundles = 1U;
      Seed.Cost.Nops = PostNops;
      Seed.Cost.PartialBundles = (PostNops > 0) ? 1U : 0U;
      Seed.Cost.MicroPen = getDPTemplateBasePenalty(0x0A, Limits, 0) +
                           (EndStop ? 0 : 12) + SlotPen;
      if (!EndStop) {
        Seed.Cycle.BundlesInCycle = 1;
        addSlotsToDispersal(Seed.Cycle, Tpl, ArrayRef(PostInsts, Cnt), PostM,
                            1U, 3U, Limits);
      }

      if (Seed.Placed == FullMask)
        relaxOut(BridgeKind::Clean, Seed.Parity, Seed, Seed.Cost, Seed.Cycle);
      else
        Beam.push_back(std::move(Seed));
    };

    SmallVector<uint8_t, 2> Slot1Cands;
    pickBridgeRoots(0, IA64::UnitM, 1, /*AllowMustBeFirst=*/true,
                    /*AllowMustBeLastIfFinal=*/false, Slot1Cands);
    for (uint8_t I1 : Slot1Cands) {
      // 1-op post-stop in Slot 1 + NOP_I in Slot 2.
      uint8_t Idxs1[1] = {I1};
      uint8_t Slots1[1] = {1};
      addMBridgeSeed(Idxs1, Slots1, 1, /*PostNops=*/1);

      // 2-op post-stop in Slots 1 + 2 (0 post-stop NOPs).
      SmallVector<uint8_t, 2> Slot2Cands;
      pickBridgeRoots(static_cast<uint16_t>(1U << I1), IA64::UnitI, 2,
                      /*AllowMustBeFirst=*/false,
                      /*AllowMustBeLastIfFinal=*/true, Slot2Cands);
      for (uint8_t I2 : Slot2Cands) {
        uint8_t Idxs2[2] = {I1, I2};
        uint8_t Slots2[2] = {1, 2};
        addMBridgeSeed(Idxs2, Slots2, 2, /*PostNops=*/0);
      }
    }

    // 1-op post-stop in Slot 2 + NOP_M in Slot 1.
    SmallVector<uint8_t, 2> Slot2OnlyCands;
    pickBridgeRoots(0, IA64::UnitI, 2, /*AllowMustBeFirst=*/false,
                    /*AllowMustBeLastIfFinal=*/true, Slot2OnlyCands);
    for (uint8_t I2 : Slot2OnlyCands) {
      uint8_t Idxs[1] = {I2};
      uint8_t Slots[1] = {2};
      addMBridgeSeed(Idxs, Slots, 1, /*PostNops=*/1);
    }
  } else {
    // InMode == BridgeKind::TailMI: post-stop half of `.mi;i` (0x02/0x03),
    // Slot 2 (I/A).
    SmallVector<uint8_t, 2> Slot2Cands;
    pickBridgeRoots(0, IA64::UnitI, 2, /*AllowMustBeFirst=*/true,
                    /*AllowMustBeLastIfFinal=*/true, Slot2Cands);
    for (uint8_t I2 : Slot2Cands) {
      uint16_t Placed = static_cast<uint16_t>(1U << I2);
      const PendingInst &P = Group[I2];
      bool EndStop = (Placed == FullMask) && (StopAfterGroup || P.MustBeLast);
      uint8_t Tpl = static_cast<uint8_t>(0x02 | (EndStop ? 1U : 0U));

      BundleMatch PostM;
      PostM.Template = Tpl;
      PostM.Count = 1;
      PostM.Slots[0] = 2;
      PostM.EndsGroup = EndStop;

      InnerState Seed;
      Seed.Placed = Placed;
      Seed.OrderLen = 1;
      Seed.Order[0] = I2;
      Seed.HasInBridge = true;
      Seed.InBridgeTemplate = Tpl;
      Seed.InPostCount = 1;
      Seed.InPostSlots[0] = 2;
      Seed.Parity = (InParity ^ 1U) & 1U;
      Seed.Cost.Cycles = 1U + MercedMidStopExtra;
      Seed.Cost.Bundles = 1U;
      Seed.Cost.Nops = 0U;
      Seed.Cost.MicroPen = getDPTemplateBasePenalty(0x02, Limits, 0) +
                           (EndStop ? 0 : 12) +
                           getDPSlotAffinityPenalty(P, IA64::UnitI, 2, Limits);
      if (!EndStop) {
        Seed.Cycle.BundlesInCycle = 1;
        addSlotsToDispersal(Seed.Cycle, Tpl, ArrayRef(&P, 1), PostM, 2U, 3U,
                            Limits);
      }

      if (Seed.Placed == FullMask)
        relaxOut(BridgeKind::Clean, Seed.Parity, Seed, Seed.Cost, Seed.Cycle);
      else
        Beam.push_back(std::move(Seed));
    }
  }

  constexpr unsigned BeamWidth = 20;

  for (unsigned Depth = 0; Depth < K && !Beam.empty(); ++Depth) {
    SmallVector<InnerState, 128> NextBeam;

    for (const InnerState &St : Beam) {
      assert(St.Placed != FullMask);
      const uint16_t Rem = static_cast<uint16_t>(FullMask & ~St.Placed);
      const unsigned RemCount = llvm::popcount(static_cast<unsigned>(Rem));
      const bool AtGroupStartNow = (St.Placed == 0) && InAtGroupStart;
      unsigned Voluntary2OpEmitted = 0;

      // A. Check tail export transitions to Group g+1.
      if (CanExportM && RemCount == 1) {
        unsigned R = llvm::countr_zero(static_cast<unsigned>(Rem));
        const PendingInst &P = Group[R];
        if ((DepMask[R] & ~St.Placed) == 0 &&
            IA64::unitFitsSlot(P.Unit, IA64::UnitM) && !P.MustBeSlot2 &&
            !P.MustBeLast && !P.IsEpilogueSpRestore && !P.IsRealBranch &&
            (!P.MustBeFirst || AtGroupStartNow)) {
          unsigned TSlots[3] = {0, 0, 0};
          unsigned ExtraCyc = computePreStopExtraCycles(
              St.Cycle, 0x0A, ArrayRef(&P, 1), TSlots, 1U, Limits);
          DPCost FinalCost =
              St.Cost +
              DPCost{ExtraCyc, 0U, 0U, 0U,
                     getDPSlotAffinityPenalty(P, IA64::UnitM, 0, Limits)};
          uint8_t TIdx[1] = {static_cast<uint8_t>(R)};
          relaxOut(BridgeKind::TailM, St.Parity, St, FinalCost,
                   DispersalState{}, /*TailCount=*/1, /*TailSlot0=*/0, 0, TIdx);
        }
      }

      if (CanExportMI && !PoulsonForbidsMIIAt(St.Parity)) {
        if (RemCount == 2) {
          unsigned A = llvm::countr_zero(static_cast<unsigned>(Rem));
          unsigned B =
              llvm::countr_zero(static_cast<unsigned>(Rem ^ (1U << A)));
          const unsigned PairOrders[2][2] = {{A, B}, {B, A}};
          for (const auto &Ord : PairOrders) {
            unsigned F = Ord[0], S = Ord[1];
            if ((DepMask[F] & ~St.Placed) != 0)
              continue;
            uint16_t AfterF = static_cast<uint16_t>(St.Placed | (1U << F));
            if ((DepMask[S] & ~AfterF) != 0)
              continue;
            const PendingInst &PF = Group[F];
            const PendingInst &PS = Group[S];
            if (!IA64::unitFitsSlot(PF.Unit, IA64::UnitM) || PF.MustBeSlot2 ||
                PF.MustBeLast || PF.IsEpilogueSpRestore || PF.IsRealBranch ||
                (PF.MustBeFirst && !AtGroupStartNow))
              continue;
            if (!IA64::unitFitsSlot(PS.Unit, IA64::UnitI) || PS.MustBeFirst ||
                PS.MustBeSlot2 || PS.MustBeLast || PS.IsEpilogueSpRestore ||
                PS.IsRealBranch)
              continue;

            PendingInst TInsts[2] = {PF, PS};
            unsigned TSlots[3] = {0, 1, 0};
            unsigned ExtraCyc = computePreStopExtraCycles(
                St.Cycle, 0x02, ArrayRef(TInsts, 2), TSlots, 2U, Limits);
            int TailPen =
                getDPSlotAffinityPenalty(PF, IA64::UnitM, 0, Limits) +
                getDPSlotAffinityPenalty(PS, IA64::UnitI, 1, Limits);
            DPCost FinalCost = St.Cost + DPCost{ExtraCyc, 0U, 0U, 0U, TailPen};
            uint8_t TIdx[2] = {static_cast<uint8_t>(F),
                               static_cast<uint8_t>(S)};
            relaxOut(BridgeKind::TailMI, St.Parity, St, FinalCost,
                     DispersalState{}, /*TailCount=*/2, /*TailSlot0=*/0,
                     /*TailSlot1=*/1, TIdx);
          }
        } else if (RemCount == 1) {
          unsigned R = llvm::countr_zero(static_cast<unsigned>(Rem));
          const PendingInst &P = Group[R];
          if ((DepMask[R] & ~St.Placed) == 0 &&
              IA64::unitFitsSlot(P.Unit, IA64::UnitI) && !P.MustBeFirst &&
              !P.MustBeSlot2 && !P.MustBeLast && !P.IsEpilogueSpRestore &&
              !P.IsRealBranch) {
            unsigned TSlots[3] = {1, 0, 0};
            unsigned ExtraCyc = computePreStopExtraCycles(
                St.Cycle, 0x02, ArrayRef(&P, 1), TSlots, 2U, Limits);
            int TailPen = getDPSlotAffinityPenalty(P, IA64::UnitI, 1, Limits);
            DPCost FinalCost =
                St.Cost +
                DPCost{ExtraCyc, 0U, 1U /*NOP_M in Slot 0*/, 1U, TailPen};
            uint8_t TIdx[1] = {static_cast<uint8_t>(R)};
            relaxOut(BridgeKind::TailMI, St.Parity, St, FinalCost,
                     DispersalState{}, /*TailCount=*/1, /*TailSlot0=*/1, 0,
                     TIdx);
          }
        }
      }

      // B. PlaceLast M-unit instruction (e.g. ptc.g, itc.d) MUST emit `.m;mi;;`
      // (0x0B) with the instruction in Slot 0 so `;;` immediately follows it.
      if (RemCount == 1) {
        unsigned R = llvm::countr_zero(static_cast<unsigned>(Rem));
        const PendingInst &P = Group[R];
        if ((DepMask[R] & ~St.Placed) == 0 && P.MustBeLast &&
            P.Unit == IA64::UnitM && (!P.MustBeFirst || AtGroupStartNow)) {
          unsigned TSlots[3] = {0, 0, 0};
          unsigned ExtraCyc = computePreStopExtraCycles(
              St.Cycle, 0x0A, ArrayRef(&P, 1), TSlots, 1U, Limits);
          InnerState Next = St;
          Next.Placed = FullMask;
          Next.Order[Next.OrderLen++] = static_cast<uint8_t>(R);
          BundleMatch BM;
          BM.Template = 0x0B;
          BM.Count = 1;
          BM.Slots[0] = 0;
          BM.EndsGroup = true;
          Next.Bundles.push_back(BM);
          Next.Parity = (St.Parity ^ 1U) & 1U;
          Next.Cycle.reset();
          Next.Cost =
              St.Cost +
              DPCost{ExtraCyc, 1U, 2U, 1U,
                     getDPTemplateBasePenalty(0x0A, Limits, 0)};
          relaxOut(BridgeKind::Clean, Next.Parity, Next, Next.Cost, Next.Cycle);
        }
      }

      // C. Standard non-mid-stop IA-64 templates within Group g.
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

        int BundlePen = 0;
        unsigned NopsInBundle = 0;
        unsigned UnitBCount = 0;
        bool HasMustBeLast = false;

        if (IsMLX) {
          int Idx0 = pickBestForSlot(CurPlaced, IA64::UnitM, 0, AtGroupStartNow,
                                     St.Cycle, /*RequireI0Only=*/false,
                                     /*AllowMustBeLast=*/false);
          uint16_t After0 = CurPlaced;
          if (Idx0 >= 0)
            After0 |= static_cast<uint16_t>(1U << Idx0);
          int IdxX = pickBestForSlot(After0, IA64::UnitX, 1,
                                     AtGroupStartNow && Idx0 < 0, St.Cycle);
          if (IdxX < 0)
            continue;

          if (Idx0 >= 0) {
            ChosenInsts[Match.Count] = Group[Idx0];
            ChosenIndices[Match.Count] = static_cast<uint8_t>(Idx0);
            Match.Slots[Match.Count] = 0;
            BundlePen +=
                getDPSlotAffinityPenalty(Group[Idx0], IA64::UnitM, 0, Limits);
            ++Match.Count;
            CurPlaced |= static_cast<uint16_t>(1U << Idx0);
          } else {
            ++NopsInBundle;
          }
          ChosenInsts[Match.Count] = Group[IdxX];
          ChosenIndices[Match.Count] = static_cast<uint8_t>(IdxX);
          Match.Slots[Match.Count] = 1;
          if (Group[IdxX].MustBeLast)
            HasMustBeLast = true;
          ++Match.Count;
          CurPlaced |= static_cast<uint16_t>(1U << IdxX);
          if (HasMustBeLast && CurPlaced != FullMask)
            continue;
          BundlePen += getDPTemplateBasePenalty(BaseT, Limits, 0);
        } else {
          unsigned RealF = 0;
          unsigned TemplateF = 0;
          unsigned TemplateB = 0;
          for (unsigned S = 0; S < 3; ++S) {
            if (TI.SlotUnits[S] == IA64::UnitF)
              ++TemplateF;
            else if (TI.SlotUnits[S] == IA64::UnitB)
              ++TemplateB;

            int Idx = pickBestForSlot(CurPlaced, TI.SlotUnits[S], S,
                                      AtGroupStartNow && Match.Count == 0,
                                      St.Cycle);
            if (Idx >= 0) {
              const PendingInst &P = Group[Idx];
              // A MustBeLast op can only be placed if this bundle finishes the
              // entire stop group.
              if (P.MustBeLast &&
                  static_cast<uint16_t>(CurPlaced | (1U << Idx)) != FullMask) {
                ++NopsInBundle;
                continue;
              }
              ChosenInsts[Match.Count] = P;
              ChosenIndices[Match.Count] = static_cast<uint8_t>(Idx);
              Match.Slots[Match.Count] = S;
              ++Match.Count;
              CurPlaced |= static_cast<uint16_t>(1U << Idx);
              if (P.Unit == IA64::UnitF)
                ++RealF;
              if (P.Unit == IA64::UnitB)
                ++UnitBCount;
              if (P.MustBeLast)
                HasMustBeLast = true;
              BundlePen +=
                  getDPSlotAffinityPenalty(P, TI.SlotUnits[S], S, Limits);
            } else {
              ++NopsInBundle;
            }
          }
          if (Match.Count == 0)
            continue;
          if (TemplateF > 0 && RealF == 0)
            continue;
          // Allow `.mmb` with a squashed `nop.b` (`UnitBCount == 0`) on
          // Itanium 2+ when pairing 2 M-ops after a `.mii` bundle whose I-ports
          // are already saturated with non-steerable I-ops (`MaxI` reached).
          const bool AllowNopBForIPort =
              (BaseT == 0x18 && UnitBCount == 0 && !Limits.NopsConsumePorts &&
               Match.Count == 2 && St.Cycle.BundlesInCycle > 0 &&
               St.Cycle.TemplateI >= Limits.MaxI && St.Cycle.SteerableAInI == 0);
          if (TemplateB > 0 && UnitBCount == 0 && !AllowNopBForIPort)
            continue;
          if (TemplateB >= 2 && UnitBCount < 2)
            continue;

          BundlePen += getDPTemplateBasePenalty(BaseT, Limits, UnitBCount);
          if (AllowNopBForIPort)
            BundlePen += 4;
          if (TemplateB > 0 && !AllowNopBForIPort && CurPlaced != FullMask)
            BundlePen += 500;
          if (Limits.MMFAlwaysSplits && BaseT == 0x0E && CurPlaced != FullMask)
            BundlePen += 600;
          if (Match.Count == 1 && CurPlaced != FullMask)
            BundlePen += 40;

          // Voluntary 2-op bridging: when a 3-op non-branch bundle would
          // consume all 3 or 3-of-4 remaining ops in a bridge-exporting group,
          // also explore dropping Slot 2 (at most 2 candidates per state) when
          // the remaining 1..2 ops can legally export a `TailM` / `TailMI`
          // bridge into Group g+1 (raising `.mi;i` / `.m;mi` density while
          // respecting Poulson's even-address `.mi;i` rule).
          if (TemplateB == 0 && Match.Count == 3 && Voluntary2OpEmitted < 2 &&
              (CanExportM || CanExportMI) &&
              (RemCount == 3 || RemCount == 4)) {
            uint8_t NextParity = (St.Parity ^ 1U) & 1U;
            uint16_t Placed2 = static_cast<uint16_t>(
                CurPlaced & ~static_cast<uint16_t>(1U << ChosenIndices[2]));
            uint16_t Rem2 = static_cast<uint16_t>(FullMask & ~Placed2);
            unsigned RealF2 =
                RealF - (ChosenInsts[2].Unit == IA64::UnitF ? 1U : 0U);
            bool ValidVol2 = (TemplateF == 0 || RealF2 > 0);
            bool CanExportRem2 = false;
            if (ValidVol2 && RemCount == 3) {
              unsigned R = llvm::countr_zero(static_cast<unsigned>(Rem2));
              const PendingInst &PR = Group[R];
              bool OkM = CanExportM &&
                         IA64::unitFitsSlot(PR.Unit, IA64::UnitM) &&
                         !PR.MustBeSlot2 && !PR.MustBeLast &&
                         !PR.IsEpilogueSpRestore && !PR.IsRealBranch &&
                         !PR.MustBeFirst;
              bool OkI = CanExportMI && !PoulsonForbidsMIIAt(NextParity) &&
                         IA64::unitFitsSlot(PR.Unit, IA64::UnitI) &&
                         !PR.MustBeSlot2 && !PR.MustBeLast &&
                         !PR.IsEpilogueSpRestore && !PR.IsRealBranch &&
                         !PR.MustBeFirst;
              CanExportRem2 = OkM || OkI;
            } else if (ValidVol2 && RemCount == 4 && CanExportMI &&
                       !PoulsonForbidsMIIAt(NextParity)) {
              unsigned A = llvm::countr_zero(static_cast<unsigned>(Rem2));
              unsigned B =
                  llvm::countr_zero(static_cast<unsigned>(Rem2 ^ (1U << A)));
              const unsigned PairOrd[2][2] = {{A, B}, {B, A}};
              for (const auto &Ord : PairOrd) {
                unsigned F = Ord[0], S = Ord[1];
                if ((DepMask[F] & ~Placed2) != 0)
                  continue;
                uint16_t AfterF = static_cast<uint16_t>(Placed2 | (1U << F));
                if ((DepMask[S] & ~AfterF) != 0)
                  continue;
                const PendingInst &PF = Group[F];
                const PendingInst &PS = Group[S];
                if (IA64::unitFitsSlot(PF.Unit, IA64::UnitM) &&
                    !PF.MustBeFirst && !PF.MustBeSlot2 && !PF.MustBeLast &&
                    !PF.IsEpilogueSpRestore && !PF.IsRealBranch &&
                    IA64::unitFitsSlot(PS.Unit, IA64::UnitI) &&
                    !PS.MustBeFirst && !PS.MustBeSlot2 && !PS.MustBeLast &&
                    !PS.IsEpilogueSpRestore && !PS.IsRealBranch) {
                  CanExportRem2 = true;
                  break;
                }
              }
            }
            if (CanExportRem2) {
              BundleMatch Match2;
              Match2.Template = BaseT;
              Match2.Count = 2;
              Match2.Slots[0] = Match.Slots[0];
              Match2.Slots[1] = Match.Slots[1];
              Match2.EndsGroup = false;

              int Pen2 = getDPTemplateBasePenalty(BaseT, Limits, 0) +
                         getDPSlotAffinityPenalty(ChosenInsts[0],
                                                  TI.SlotUnits[Match.Slots[0]],
                                                  Match.Slots[0], Limits) +
                         getDPSlotAffinityPenalty(ChosenInsts[1],
                                                  TI.SlotUnits[Match.Slots[1]],
                                                  Match.Slots[1], Limits);
              if (Limits.MMFAlwaysSplits && BaseT == 0x0E)
                Pen2 += 600;

              InnerState Next2 = St;
              Next2.Placed = Placed2;
              Next2.Order[Next2.OrderLen++] = ChosenIndices[0];
              Next2.Order[Next2.OrderLen++] = ChosenIndices[1];
              Next2.Bundles.push_back(Match2);
              Next2.Parity = NextParity;

              unsigned ExtraCyc2 = advanceCycleForNormalBundle(
                  St.Cycle, BaseT, ArrayRef(ChosenInsts, 2), Match2,
                  /*IsMLX=*/false, Limits, Next2.Cycle);
              Next2.Cost =
                  St.Cost + DPCost{ExtraCyc2, 1U, 1U, 1U, Pen2 + 20};
              NextBeam.push_back(std::move(Next2));
              ++Voluntary2OpEmitted;
            }
          }
        }

        const bool EndsGroup =
            (CurPlaced == FullMask) && (StopAfterGroup || HasMustBeLast);
        Match.Template = static_cast<uint8_t>(BaseT | (EndsGroup ? 1U : 0U));
        Match.EndsGroup = EndsGroup;

        InnerState Next = St;
        Next.Placed = CurPlaced;
        for (unsigned I = 0; I < Match.Count; ++I)
          Next.Order[Next.OrderLen++] = ChosenIndices[I];
        Next.Bundles.push_back(Match);
        Next.Parity = (St.Parity ^ 1U) & 1U;

        unsigned ExtraCyc = advanceCycleForNormalBundle(
            St.Cycle, BaseT, ArrayRef(ChosenInsts, Match.Count), Match, IsMLX,
            Limits, Next.Cycle);
        Next.Cost =
            St.Cost + DPCost{ExtraCyc, 1U, NopsInBundle,
                             (NopsInBundle > 0) ? 1U : 0U, BundlePen};

        if (CurPlaced == FullMask)
          relaxOut(BridgeKind::Clean, Next.Parity, Next, Next.Cost, Next.Cycle);
        else
          NextBeam.push_back(std::move(Next));
      }

      // D. Optional intra-group `.mi;i` (0x02/0x03) split for two I0-only ops
      // (e.g. `mov.ret b0 ;; mov.i ar.pfs`, `pmpyshr2.u ;; pmpyshr2.u`) when
      // MaxI0 == 1 would force a 2-cycle split anyway.
      if (Limits.MaxI0 == 1 && RemCount >= 2 &&
          !PoulsonForbidsMIIAt(St.Parity)) {
        uint16_t CurPlaced = St.Placed;
        int Idx0 = pickBestForSlot(CurPlaced, IA64::UnitM, 0, AtGroupStartNow,
                                   St.Cycle, /*RequireI0Only=*/false,
                                   /*AllowMustBeLast=*/false);
        uint16_t After0 = CurPlaced;
        if (Idx0 >= 0)
          After0 |= static_cast<uint16_t>(1U << Idx0);
        int Idx1 = pickBestForSlot(After0, IA64::UnitI, 1,
                                   /*IsGroupStart=*/false, St.Cycle,
                                   /*RequireI0Only=*/true,
                                   /*AllowMustBeLast=*/false);
        if (Idx1 >= 0) {
          uint16_t After1 = static_cast<uint16_t>(After0 | (1U << Idx1));
          DispersalState FreshPost;
          int Idx2 = pickBestForSlot(After1, IA64::UnitI, 2,
                                     /*IsGroupStart=*/true, FreshPost,
                                     /*RequireI0Only=*/true,
                                     /*AllowMustBeLast=*/true);
          if (Idx2 >= 0) {
            uint16_t After2 = static_cast<uint16_t>(After1 | (1U << Idx2));
            if (!Group[Idx2].MustBeLast || After2 == FullMask) {
              PendingInst PreInsts[2];
              unsigned PreSlots[3] = {0, 0, 0};
              unsigned PreCnt = 0;
              BundleMatch Match;
              Match.Count = 0;
              int BundlePen = getDPTemplateBasePenalty(0x02, Limits, 0);
              uint8_t ChosenIndices[3] = {0, 0, 0};

              if (Idx0 >= 0) {
                PreInsts[PreCnt] = Group[Idx0];
                PreSlots[PreCnt] = 0;
                ++PreCnt;
                ChosenIndices[Match.Count] = static_cast<uint8_t>(Idx0);
                Match.Slots[Match.Count++] = 0;
                BundlePen += getDPSlotAffinityPenalty(Group[Idx0], IA64::UnitM,
                                                      0, Limits);
              }
              PreInsts[PreCnt] = Group[Idx1];
              PreSlots[PreCnt] = 1;
              ++PreCnt;
              ChosenIndices[Match.Count] = static_cast<uint8_t>(Idx1);
              Match.Slots[Match.Count++] = 1;
              BundlePen += getDPSlotAffinityPenalty(Group[Idx1], IA64::UnitI, 1,
                                                    Limits);

              ChosenIndices[Match.Count] = static_cast<uint8_t>(Idx2);
              Match.Slots[Match.Count++] = 2;
              BundlePen += getDPSlotAffinityPenalty(Group[Idx2], IA64::UnitI, 2,
                                                    Limits);

              bool EndStop = (After2 == FullMask) &&
                             (StopAfterGroup || Group[Idx2].MustBeLast);
              uint8_t Tpl = static_cast<uint8_t>(0x02 | (EndStop ? 1U : 0U));
              Match.Template = Tpl;
              Match.EndsGroup = EndStop;
              if (!EndStop)
                BundlePen += 12;

              unsigned PreCyc = computePreStopExtraCycles(
                  St.Cycle, 0x02, ArrayRef(PreInsts, PreCnt), PreSlots, 2U,
                  Limits);
              unsigned PostCyc = 1U + MercedMidStopExtra;
              unsigned Nops = (Idx0 >= 0) ? 0U : 1U;

              InnerState Next = St;
              Next.Placed = After2;
              for (unsigned I = 0; I < Match.Count; ++I)
                Next.Order[Next.OrderLen++] = ChosenIndices[I];
              Next.Bundles.push_back(Match);
              Next.Parity = (St.Parity ^ 1U) & 1U;
              Next.Cycle.reset();
              if (!EndStop) {
                BundleMatch PostM;
                PostM.Template = Tpl;
                PostM.Count = 1;
                PostM.Slots[0] = 2;
                PostM.EndsGroup = false;
                Next.Cycle.BundlesInCycle = 1;
                addSlotsToDispersal(Next.Cycle, Tpl, ArrayRef(&Group[Idx2], 1),
                                    PostM, 2U, 3U, Limits);
              }
              Next.Cost =
                  St.Cost + DPCost{PreCyc + PostCyc, 1U, Nops,
                                   (Nops > 0) ? 1U : 0U, BundlePen};

              if (After2 == FullMask)
                relaxOut(BridgeKind::Clean, Next.Parity, Next, Next.Cost,
                         Next.Cycle);
              else
                NextBeam.push_back(std::move(Next));
            }
          }
        }
      }
    }

    // Deduplicate NextBeam by (Placed, Parity, Cycle.BundlesInCycle) and keep
    // top BeamWidth states.
    std::sort(NextBeam.begin(), NextBeam.end(),
              [&](const InnerState &A, const InnerState &B) {
                if (A.Placed != B.Placed)
                  return A.Placed < B.Placed;
                if (A.Parity != B.Parity)
                  return A.Parity < B.Parity;
                if (A.Cycle.BundlesInCycle != B.Cycle.BundlesInCycle)
                  return A.Cycle.BundlesInCycle < B.Cycle.BundlesInCycle;
                return A.Cost.betterThan(B.Cost, Limits.OptSize);
              });
    NextBeam.erase(
        std::unique(NextBeam.begin(), NextBeam.end(),
                    [](const InnerState &A, const InnerState &B) {
                      return A.Placed == B.Placed && A.Parity == B.Parity &&
                             A.Cycle.BundlesInCycle == B.Cycle.BundlesInCycle;
                    }),
        NextBeam.end());

    std::sort(NextBeam.begin(), NextBeam.end(),
              [&](const InnerState &A, const InnerState &B) {
                return A.Cost.betterThan(B.Cost, Limits.OptSize);
              });
    if (NextBeam.size() > BeamWidth)
      NextBeam.resize(BeamWidth);

    Beam = std::move(NextBeam);
  }
}

/// Pure read-only fallback planner for unusually large stop groups (K > 12)
/// whose instructions have already been pre-packed by chunked
/// packStopGroupWindow().
GroupPlan solveLargeGroupClean(ArrayRef<PendingInst> Group, uint8_t InParity,
                               bool ParityKnown, bool InAtGroupStart,
                               const DispersalState &InCycle,
                               bool StopAfterGroup,
                               const DispersalLimits &Limits) {
  GroupPlan Plan;
  Plan.Valid = true;
  DispersalState CurCycle = InCycle;
  bool CurAtGroupStart = InAtGroupStart;
  unsigned CurParity = InParity & 1U;
  unsigned Pos = 0;
  const unsigned K = static_cast<unsigned>(Group.size());

  while (Pos < K) {
    ArrayRef<PendingInst> Slice(Group.data() + Pos, K - Pos);
    BundleMatch M =
        selectBundleTemplate(Slice, CurAtGroupStart, StopAfterGroup, CurCycle,
                             Limits, CurParity, ParityKnown);
    const IA64::TemplateInfo &TI = IA64::getTemplateInfo(M.Template);
    const bool IsMLX = (TI.SlotUnits[1] == IA64::UnitL);
    const unsigned NumSlots = IsMLX ? 2U : 3U;
    unsigned Nops = NumSlots > M.Count ? (NumSlots - M.Count) : 0U;

    DispersalState NextCycle;
    unsigned ExtraCyc = 1U;
    if (!IsMLX && TI.MidStopSlot >= 0) {
      unsigned PreStopEnd = static_cast<unsigned>(TI.MidStopSlot + 1);
      PendingInst PreInsts[2];
      unsigned PreSlots[3] = {0, 0, 0};
      unsigned PreCnt = 0;
      bool HasPostInst = false;
      for (unsigned I = 0; I < M.Count; ++I) {
        if (M.Slots[I] < PreStopEnd) {
          PreInsts[PreCnt] = Slice[I];
          PreSlots[PreCnt] = M.Slots[I];
          ++PreCnt;
        } else {
          HasPostInst = true;
        }
      }
      unsigned PreCyc = computePreStopExtraCycles(
          CurCycle, M.Template & 0xFE, ArrayRef(PreInsts, PreCnt), PreSlots,
          PreStopEnd, Limits);
      unsigned PostCyc =
          HasPostInst ? (1U + (Limits.Arch == MicroArch::Merced ? 1U : 0U))
                      : 0U;
      ExtraCyc = PreCyc + PostCyc;
      NextCycle = CurCycle;
      updateDispersalAfterBundle(NextCycle, M, Slice, Limits);
    } else {
      ExtraCyc = advanceCycleForNormalBundle(
          CurCycle, M.Template & 0xFE, Slice.take_front(M.Count), M, IsMLX,
          Limits, NextCycle);
    }

    Plan.InteriorBundles.push_back(M);
    Plan.Cost.Cycles += ExtraCyc;
    Plan.Cost.Bundles += 1U;
    Plan.Cost.Nops += Nops;
    CurCycle = NextCycle;
    CurAtGroupStart = M.EndsGroup;
    CurParity ^= 1U;
    Pos += M.Count;
  }

  Plan.EndCycle = CurCycle;
  Plan.EndParity = static_cast<uint8_t>(CurParity & 1U);
  return Plan;
}

struct StopGroupInfo {
  unsigned Start = 0;
  unsigned End = 0;
  bool StopAfterGroup = false;
  bool HasMustBeFirst = false;
  bool HasMustBeLast = false;
  bool HasFrameSetup = false;
  bool HasFrameDestroy = false;
  bool HasSpRestore = false;
  bool HasChkS = false;
  bool HasRealBranch = false;
};

bool isOneCyclePureIntIOp(unsigned Opc) {
  switch (Opc) {
  case IA64::ZXT1:
  case IA64::ZXT2:
  case IA64::ZXT4:
  case IA64::SXT1:
  case IA64::SXT2:
  case IA64::SXT4:
  case IA64::EXTR:
  case IA64::EXTR_U:
  case IA64::DEP_Z:
  case IA64::DEP_Z_IMM:
  case IA64::DEP_IMM1:
  case IA64::DEP:
  case IA64::SHRP:
  case IA64::SHL:
  case IA64::SHR:
  case IA64::SHR_U:
    return true;
  default:
    return false;
  }
}

bool isGPRestoreADDS(const MachineInstr &MI) {
  return MI.getOpcode() == IA64::ADDS && MI.getNumOperands() >= 4 &&
         MI.getOperand(0).isReg() && MI.getOperand(0).isDef() &&
         MI.getOperand(0).getReg() == IA64::R1 && MI.getOperand(1).isImm() &&
         MI.getOperand(1).getImm() == 0 && MI.getOperand(3).isReg() &&
         MI.getOperand(3).getReg() == IA64::P0;
}

bool hasNoRegOverlap(const MachineInstr &A, const MachineInstr &B,
                     const TargetRegisterInfo *TRI) {
  for (const MachineOperand &MOA : A.operands()) {
    if (MOA.isRegMask())
      return false;
  }
  for (const MachineOperand &MOB : B.operands()) {
    if (MOB.isRegMask())
      return false;
  }
  for (const MachineOperand &MOA : A.operands()) {
    if (!MOA.isReg() || !MOA.getReg().isPhysical())
      continue;
    MCRegister RA = MOA.getReg().asMCReg();
    if (isConstantHardwiredReg(RA))
      continue;
    for (const MachineOperand &MOB : B.operands()) {
      if (!MOB.isReg() || !MOB.getReg().isPhysical())
        continue;
      MCRegister RB = MOB.getReg().asMCReg();
      if (isConstantHardwiredReg(RB))
        continue;
      if ((MOA.isDef() || MOB.isDef()) && TRI->regsOverlap(RA, RB))
        return false;
    }
  }
  return true;
}

bool checkStopGroupNoDVs(ArrayRef<const MachineInstr *> Ops,
                         const IA64InstrInfo *TII) {
  IA64MCChecker Chk;
  SmallVector<std::string, 2> Diags;
  for (const MachineInstr *MI : Ops) {
    MCInst TmpMC;
    IA64MCInstLower::lowerToTempMCInst(*MI, TmpMC);
    if (Chk.hasInstructionsInGroup() &&
        (Chk.checkInstruction(TmpMC, *TII, Diags) ||
         Chk.requiresStopAfterPrev()))
      return false;
    Chk.recordInstruction(TmpMC, *TII);
  }
  return true;
}

/// Return true if \p Ops (1 <= size <= 3) can pack into a single non-mid-stop
/// bundle with zero intra-bundle dispersal split, preserving branch ordering.
bool groupFitsSingleBundle(ArrayRef<PendingInst> Ops,
                           const DispersalLimits &Limits) {
  const unsigned K = static_cast<unsigned>(Ops.size());
  if (K == 0 || K > 3)
    return false;

  std::array<unsigned, 3> Perm = {0, 1, 2};
  do {
    // Never reorder real branches relative to each other or before non-branches
    // when checking single-bundle feasibility.
    bool OrderOK = true;
    int LastBrOrig = -1;
    bool SeenBr = false;
    for (unsigned I = 0; I < K; ++I) {
      unsigned Idx = Perm[I];
      if (Ops[Idx].IsRealBranch) {
        if (static_cast<int>(Idx) < LastBrOrig) {
          OrderOK = false;
          break;
        }
        LastBrOrig = static_cast<int>(Idx);
        SeenBr = true;
      } else if (SeenBr) {
        OrderOK = false;
        break;
      }
    }
    if (!OrderOK)
      continue;

    PendingInst Ordered[3];
    for (unsigned I = 0; I < K; ++I)
      Ordered[I] = Ops[Perm[I]];

    for (uint8_t BaseT : GroupPackTemplates) {
      if (Limits.AvoidBBB && BaseT == 0x16)
        continue;
      const IA64::TemplateInfo &TI = IA64::getTemplateInfo(BaseT);
      const bool IsMLX = (TI.SlotUnits[1] == IA64::UnitL);
      const unsigned NumSlots = IsMLX ? 2U : 3U;
      if (K > NumSlots)
        continue;

      // Enumerate strictly increasing slot assignments for K ops in NumSlots.
      auto trySlots = [&](const unsigned (&Slots)[3]) -> bool {
        bool HasNonBr = false;
        for (unsigned I = 0; I < K; ++I) {
          const PendingInst &P = Ordered[I];
          unsigned S = Slots[I];
          IA64::UnitKind SU = (IsMLX && S == 1) ? IA64::UnitX : TI.SlotUnits[S];
          if (!IA64::unitFitsSlot(P.Unit, SU))
            return false;
          if (P.MustBeSlot2 && S != NumSlots - 1)
            return false;
          if (!P.IsRealBranch)
            HasNonBr = true;
        }
        BundleMatch M;
        M.Template = BaseT;
        M.Count = K;
        for (unsigned I = 0; I < K; ++I)
          M.Slots[I] = Slots[I];
        M.EndsGroup = true;
        DispersalState S;
        S.BundlesInCycle = 1;
        addSlotsToDispersal(S, BaseT, ArrayRef(Ordered, K), M, 0, NumSlots,
                            Limits);
        return fitsInCycle(S, Limits, /*IsFourth=*/false, HasNonBr);
      };

      if (K == 1) {
        for (unsigned S0 = 0; S0 < NumSlots; ++S0) {
          unsigned Slots[3] = {S0, 0, 0};
          if (trySlots(Slots))
            return true;
        }
      } else if (K == 2) {
        for (unsigned S0 = 0; S0 < NumSlots; ++S0) {
          for (unsigned S1 = S0 + 1; S1 < NumSlots; ++S1) {
            unsigned Slots[3] = {S0, S1, 0};
            if (trySlots(Slots))
              return true;
          }
        }
      } else {
        unsigned Slots[3] = {0, 1, 2};
        if (trySlots(Slots))
          return true;
      }
    }
  } while (std::next_permutation(Perm.begin(), Perm.begin() + K));

  return false;
}

bool canDeferOpToNextGroup(const SmallVectorImpl<PendingInst> &Pending,
                           const SmallVectorImpl<StopGroupInfo> &Groups,
                           unsigned GIdx, unsigned YIdx,
                           const IA64InstrInfo *TII,
                           const TargetRegisterInfo *TRI,
                           const DispersalLimits &Limits) {
  const StopGroupInfo &G = Groups[GIdx];
  const StopGroupInfo &NextG = Groups[GIdx + 1];
  const unsigned K = G.End - G.Start;
  const unsigned NextK = NextG.End - NextG.Start;
  if (K < 1 || K > 12 || NextK == 0 || NextK >= 12)
    return false;

  const PendingInst &Y = Pending[YIdx];
  const MachineInstr &MY = *Y.MI;

  // Never move an instruction across a CFI_INSTRUCTION boundary.
  if (Y.CFIRegion != Pending[NextG.Start].CFIRegion)
    return false;
  for (unsigned I = YIdx + 1; I < G.End; ++I) {
    if (Pending[I].CFIRegion != Y.CFIRegion)
      return false;
  }

  // Special-case clean epilogue `adds r12 = FrameSize, r12` deferral into a
  // final unpredicated return group (`[mov.i ar.pfs | br.ret]` -> 0-NOP `.mib`).
  bool NextHasSingleUnpredRet =
      GIdx + 1 == Groups.size() - 1 && NextG.HasRealBranch &&
      Pending[NextG.End - 1].QualPred == 0 &&
      isDirectRetBranchOpcode(Pending[NextG.End - 1].MI->getOpcode());
  if (NextHasSingleUnpredRet) {
    for (unsigned I = NextG.Start; I + 1 < NextG.End; ++I) {
      if (Pending[I].IsRealBranch) {
        NextHasSingleUnpredRet = false;
        break;
      }
    }
  }
  const bool IsEpilogueSpDefer =
      Y.IsEpilogueSpRestore && MY.getOpcode() == IA64::ADDS &&
      MY.getNumOperands() >= 3 && MY.getOperand(2).isReg() &&
      MY.getOperand(2).getReg() == IA64::R12 && NextHasSingleUnpredRet &&
      !G.HasChkS && !NextG.HasChkS && !G.HasFrameSetup &&
      !NextG.HasFrameSetup && !NextG.HasSpRestore && !G.HasMustBeLast &&
      !G.HasRealBranch && !NextG.HasMustBeFirst;

  if (!IsEpilogueSpDefer) {
    if (G.HasChkS || NextG.HasChkS || G.HasFrameSetup || G.HasFrameDestroy ||
        G.HasSpRestore || NextG.HasFrameSetup || NextG.HasFrameDestroy ||
        NextG.HasSpRestore || G.HasMustBeLast || G.HasRealBranch ||
        NextG.HasMustBeFirst)
      return false;
    if (Y.MustBeFirst || Y.MustBeLast || Y.MustBeSlot2 || Y.IsRealBranch ||
        Y.IsChkS || Y.IsFrameSetup || Y.IsFrameDestroy ||
        Y.IsEpilogueSpRestore || Y.IsNopX)
      return false;
  } else {
    if (Y.MustBeFirst || Y.MustBeLast || Y.MustBeSlot2 || Y.IsRealBranch ||
        Y.IsChkS || Y.IsFrameSetup || Y.IsNopX)
      return false;
    for (unsigned I = YIdx + 1; I < G.End; ++I) {
      if (Pending[I].MI->mayLoadOrStore())
        return false;
    }
    for (unsigned I = NextG.Start; I < NextG.End; ++I) {
      const MachineInstr &W = *Pending[I].MI;
      if (W.mayLoadOrStore() || W.isCall() || W.isInlineAsm() ||
          W.readsRegister(IA64::R12, TRI) ||
          W.modifiesRegister(IA64::R12, TRI))
        return false;
    }
  }
  if (MY.isCall() || MY.isBranch() || MY.isReturn() || MY.isTerminator() ||
      MY.isInlineAsm() || MY.getDesc().isTrap() ||
      MY.hasUnmodeledSideEffects() || MY.mayLoadOrStore() || MY.isCompare())
    return false;

  // Restrict deferral to strictly 1-cycle pure GR ALU/mov/ext/shift ops so
  // deferring across one stop boundary adds 0 stall cycles on G+2.
  const bool IsOneCycle =
      (Y.Unit == IA64::UnitA) ||
      (Y.Unit == IA64::UnitI && isOneCyclePureIntIOp(MY.getOpcode()));
  if (!IsOneCycle)
    return false;

  SmallVector<MCRegister, 2> YDefs;
  for (const MachineOperand &MO : MY.operands()) {
    if (MO.isRegMask())
      return false;
    if (!MO.isReg() || !MO.isDef() || !MO.getReg().isPhysical())
      continue;
    MCRegister R = MO.getReg().asMCReg();
    if (isConstantHardwiredReg(R))
      continue;
    if (!IA64::GRRegClass.contains(R) || R == IA64::R13 ||
        (R == IA64::R12 && !IsEpilogueSpDefer))
      return false;
    YDefs.push_back(R);
  }
  if (YDefs.empty())
    return false;

  // Must have zero register overlap with all remaining ops in G (prevents WAR,
  // RAW, and WAW inversions across the stop boundary) and legally swap past
  // all later ops in G.
  for (unsigned I = G.Start; I < G.End; ++I) {
    if (I == YIdx)
      continue;
    if (!hasNoRegOverlap(*Pending[I].MI, MY, TRI))
      return false;
    if (I > YIdx && !canSwapInGroup(Pending[YIdx], Pending[I], TII, TRI))
      return false;
  }

  // Must not introduce RAW, WAW, or predicate hazards when placed at the start
  // of NextG (before all existing ops in NextG).
  SmallVector<const MachineInstr *, 12> TrialNextOps;
  TrialNextOps.push_back(&MY);
  for (unsigned I = NextG.Start; I < NextG.End; ++I) {
    const MachineInstr &W = *Pending[I].MI;
    if (Y.QualPred != 0 && W.modifiesRegister(IA64::P0 + Y.QualPred, TRI))
      return false;
    for (MCRegister D : YDefs) {
      for (unsigned OpI = 0, OpE = W.getNumOperands(); OpI < OpE; ++OpI) {
        const MachineOperand &MO = W.getOperand(OpI);
        if (MO.isRegMask()) {
          if (D != IA64::R1 && MO.clobbersPhysReg(D) &&
              !W.readsRegister(D, TRI))
            return false;
          continue;
        }
        if (!MO.isReg() || !MO.getReg().isPhysical())
          continue;
        if (!TRI->regsOverlap(MO.getReg(), D))
          continue;
        if (MO.isDef())
          return false;
        if (MO.isUse() && (!MO.isImplicit() || !W.isCall()))
          return false;
      }
    }
    TrialNextOps.push_back(&W);
  }

  if (!checkStopGroupNoDVs(TrialNextOps, TII))
    return false;

  // On Itanium 1 (Merced), ALU -> MADDR has 2-cycle latency; avoid deferring
  // into a branch group or right before a G+2 memory op reading YDefs.
  if (Limits.Arch == MicroArch::Merced) {
    if (NextG.HasRealBranch)
      return false;
    if (GIdx + 2 < Groups.size()) {
      const StopGroupInfo &G2 = Groups[GIdx + 2];
      for (unsigned I = G2.Start; I < G2.End; ++I) {
        const MachineInstr &M2 = *Pending[I].MI;
        if (!M2.mayLoadOrStore())
          continue;
        for (MCRegister D : YDefs) {
          if (M2.readsRegister(D, TRI))
            return false;
        }
      }
    }
  }

  return true;
}

bool canPullUpOpToPrevGroup(const SmallVectorImpl<PendingInst> &Pending,
                            const SmallVectorImpl<StopGroupInfo> &Groups,
                            unsigned GIdx, unsigned YIdx,
                            const IA64InstrInfo *TII,
                            const TargetRegisterInfo *TRI,
                            const DispersalLimits &Limits) {
  const StopGroupInfo &G = Groups[GIdx];
  const StopGroupInfo &NextG = Groups[GIdx + 1];
  const unsigned K = G.End - G.Start;
  const unsigned NextK = NextG.End - NextG.Start;
  if (K == 0 || K >= 12 || NextK == 0 || NextK > 12)
    return false;
  if (G.HasChkS || NextG.HasChkS || G.HasFrameSetup || G.HasFrameDestroy ||
      G.HasSpRestore || NextG.HasFrameSetup || NextG.HasFrameDestroy ||
      NextG.HasSpRestore || G.HasMustBeLast || G.HasRealBranch ||
      NextG.HasMustBeFirst)
    return false;

  const PendingInst &Y = Pending[YIdx];
  const MachineInstr &MY = *Y.MI;
  // Never pull an instruction across a CFI_INSTRUCTION boundary.
  if (Y.CFIRegion != Pending[G.Start].CFIRegion)
    return false;
  for (unsigned I = NextG.Start; I < YIdx; ++I) {
    if (Pending[I].CFIRegion != Y.CFIRegion)
      return false;
  }
  if (Y.MustBeFirst || Y.MustBeLast || Y.MustBeSlot2 || Y.IsRealBranch ||
      Y.IsChkS || Y.IsFrameSetup || Y.IsFrameDestroy || Y.IsEpilogueSpRestore ||
      Y.IsNopX)
    return false;
  if (MY.isCall() || MY.isBranch() || MY.isReturn() || MY.isTerminator() ||
      MY.isInlineAsm() || MY.getDesc().isTrap() ||
      MY.hasUnmodeledSideEffects() || MY.mayStore() ||
      isChkAOpcode(MY.getOpcode()) || IA64::isCheckLoad(Y.TSFlags))
    return false;
  for (const MachineOperand &MO : MY.operands()) {
    if (MO.isRegMask())
      return false;
  }

  const bool YIsLoad = MY.mayLoad();
  if (YIsLoad && !isPureNonOrderedLoad(MY, Y.TSFlags))
    return false;

  auto hasVolatileOrAtomicMMO = [](const MachineInstr &MI) -> bool {
    for (const MachineMemOperand *MMO : MI.memoperands()) {
      if (MMO->isVolatile() || MMO->isAtomic())
        return true;
    }
    return false;
  };

  // Must legally bubble backward past [NextG.Start, YIdx).
  for (unsigned I = NextG.Start; I < YIdx; ++I) {
    const MachineInstr &P = *Pending[I].MI;
    if (!canSwapInGroup(Pending[I], Y, TII, TRI))
      return false;
    if (YIsLoad) {
      if (P.hasOrderedMemoryRef() || P.hasUnmodeledSideEffects() ||
          hasVolatileOrAtomicMMO(P))
        return false;
      if (P.mayStore() &&
          (!isNonOrderedMemOp(P, Pending[I].TSFlags) ||
           !TII->areMemAccessesTriviallyDisjoint(P, MY)))
        return false;
    }
  }

  // Must have zero register/memory/ordering/ALAT hazard and zero DVs with G.
  SmallVector<const MachineInstr *, 12> TrialGOps;
  for (unsigned I = G.Start; I < G.End; ++I) {
    const MachineInstr &W = *Pending[I].MI;
    if (W.hasUnmodeledSideEffects() || W.isInlineAsm() || W.getDesc().isTrap())
      return false;
    if (!hasNoRegOverlap(W, MY, TRI))
      return false;
    if (YIsLoad) {
      if (W.hasOrderedMemoryRef() || hasVolatileOrAtomicMMO(W))
        return false;
      if (W.mayStore() &&
          (!isNonOrderedMemOp(W, Pending[I].TSFlags) ||
           !TII->areMemAccessesTriviallyDisjoint(W, MY)))
        return false;
      // Itanium 1 (Merced) ALAT restriction: never co-issue an advanced load
      // with `ld.c` or `chk.a` in the same instruction group.
      if (Limits.Arch == MicroArch::Merced &&
          (IA64::isCheckLoad(Pending[I].TSFlags) ||
           isChkAOpcode(W.getOpcode())))
        return false;
    }
    TrialGOps.push_back(&W);
  }
  TrialGOps.push_back(&MY);

  return checkStopGroupNoDVs(TrialGOps, TII);
}

struct EstGroupPack {
  unsigned Cycles = 0;
  unsigned Bundles = 0;
  unsigned Nops = 0;
  unsigned PartialBundles = 0;
};

EstGroupPack estimateStopGroupPack(ArrayRef<PendingInst> Ops,
                                   const DispersalLimits &Limits) {
  const unsigned K = static_cast<unsigned>(Ops.size());
  if (K == 0)
    return {0, 0, 0, 0};
  if (K <= 3) {
    unsigned SlotUse = 0;
    for (const PendingInst &P : Ops)
      SlotUse += (P.Unit == IA64::UnitX) ? 2U : 1U;
    if (groupFitsSingleBundle(Ops, Limits)) {
      unsigned Nops = SlotUse < 3U ? (3U - SlotUse) : 0U;
      return {1U, 1U, Nops, Nops > 0 ? 1U : 0U};
    }
    unsigned Nops = SlotUse < 6U ? (6U - SlotUse) : 0U;
    unsigned Partial = (Nops == 0) ? 0U : (Nops >= 3U ? 2U : 1U);
    return {2U, 2U, Nops, Partial};
  }

  unsigned SlotUse = 0;
  unsigned TrueM = 0, TrueI = 0, UsedF = 0, UsedB = 0;
  unsigned I0Only = 0, M0Only = 0, M2Only = 0;
  for (const PendingInst &P : Ops) {
    SlotUse += (P.Unit == IA64::UnitX) ? 2U : 1U;
    if (P.Unit == IA64::UnitM || P.IsDualUnitChkS) {
      ++TrueM;
      if (P.IsM0Only)
        ++M0Only;
      if (P.IsM2Only)
        ++M2Only;
    } else if (P.Unit == IA64::UnitI) {
      ++TrueI;
      if (P.IsI0Only)
        ++I0Only;
    } else if (P.Unit == IA64::UnitF) {
      ++UsedF;
    } else if (P.Unit == IA64::UnitB) {
      ++UsedB;
    } else if (P.Unit == IA64::UnitX) {
      if (P.IsRealBranch)
        ++UsedB;
      else
        ++TrueI;
    }
  }
  unsigned Bundles = (SlotUse + 2U) / 3U;
  Bundles = std::max(Bundles, (TrueM + 1U) / 2U);
  Bundles = std::max(Bundles, (TrueI + 1U) / 2U);
  Bundles = std::max(Bundles, UsedF);
  unsigned Cycles =
      (Bundles + Limits.MaxBundlesPerCycle - 1U) / Limits.MaxBundlesPerCycle;
  if (Limits.MaxTrueM > 0)
    Cycles = std::max(Cycles, (TrueM + Limits.MaxTrueM - 1U) / Limits.MaxTrueM);
  if (Limits.MaxTrueI > 0)
    Cycles = std::max(Cycles, (TrueI + Limits.MaxTrueI - 1U) / Limits.MaxTrueI);
  if (Limits.MaxI0 > 0)
    Cycles = std::max(Cycles, (I0Only + Limits.MaxI0 - 1U) / Limits.MaxI0);
  if (Limits.MaxM0 > 0)
    Cycles = std::max(Cycles, (M0Only + Limits.MaxM0 - 1U) / Limits.MaxM0);
  if (Limits.MaxM2 > 0)
    Cycles = std::max(Cycles, (M2Only + Limits.MaxM2 - 1U) / Limits.MaxM2);
  if (Limits.MaxF > 0)
    Cycles = std::max(Cycles, (UsedF + Limits.MaxF - 1U) / Limits.MaxF);
  if (Limits.MaxB > 0)
    Cycles = std::max(Cycles, (UsedB + Limits.MaxB - 1U) / Limits.MaxB);
  if (Limits.MaxALU > 0)
    Cycles = std::max(Cycles, (SlotUse + Limits.MaxALU - 1U) / Limits.MaxALU);
  unsigned Nops = (Bundles * 3U > SlotUse) ? (Bundles * 3U - SlotUse) : 0U;
  unsigned Partial = (Nops == 0) ? 0U : std::min(Bundles, (Nops + 1U) / 2U);
  return {Cycles, Bundles, Nops, Partial};
}

/// Pre-DP cross-stop-group 1-op balancing: unified cost-driven deferral and
/// pull-up across adjacent stop groups to eliminate 1-op stop groups,
/// 4th/7th-op spillover bundles, port-conflict splits, epilogue `adds r12`
/// separation, and unbridgeable standalone loads while preserving exact MBB
/// order, CFI regions, kill flags, `chk.s` ordering, and zero architectural
/// DVs.
void optimizeStopGroupBalance(MachineBasicBlock &MBB,
                              SmallVectorImpl<PendingInst> &Pending,
                              SmallVectorImpl<StopGroupInfo> &Groups,
                              const IA64InstrInfo *TII,
                              const TargetRegisterInfo *TRI,
                              const DispersalLimits &Limits) {
  if (!EnableCrossGroupBalance || Groups.size() < 2)
    return;

  auto refreshGroupFlags = [&](StopGroupInfo &GI) {
    GI.HasMustBeFirst = Pending[GI.Start].MustBeFirst;
    GI.HasMustBeLast = Pending[GI.End - 1].MustBeLast;
    GI.HasFrameSetup = false;
    GI.HasFrameDestroy = false;
    GI.HasSpRestore = false;
    GI.HasChkS = false;
    GI.HasRealBranch = false;
    for (unsigned I = GI.Start; I < GI.End; ++I) {
      GI.HasFrameSetup |= Pending[I].IsFrameSetup;
      GI.HasFrameDestroy |= Pending[I].IsFrameDestroy;
      GI.HasSpRestore |= Pending[I].IsEpilogueSpRestore;
      GI.HasChkS |= Pending[I].IsChkS;
      GI.HasRealBranch |= Pending[I].IsRealBranch;
    }
  };

  auto applyDefer = [&](unsigned GIdx, unsigned YIdx) {
    StopGroupInfo &G = Groups[GIdx];
    StopGroupInfo &NextG = Groups[GIdx + 1];
    if (G.End - G.Start == 1) {
      // Eliminated a 1-op stop group completely by merging into NextG.
      Pending[YIdx].StopAfter = false;
      Pending[YIdx].QualPredMutex = 0;
      NextG.Start = G.Start;
      refreshGroupFlags(NextG);
      Groups.erase(Groups.begin() + GIdx);
      return;
    }
    bool SavedStop = Pending[G.End - 1].StopAfter;
    Pending[G.End - 1].StopAfter = false;
    for (unsigned Pos = YIdx; Pos + 1 < G.End; ++Pos) {
      MachineInstr *CurMI = Pending[Pos].MI;
      MachineInstr *NextMI = Pending[Pos + 1].MI;
      MBB.splice(CurMI->getIterator(), &MBB, NextMI->getIterator());
      fixKillFlagsAfterSwap(*NextMI, *CurMI, TRI);
      std::swap(Pending[Pos], Pending[Pos + 1]);
    }
    Pending[G.End - 2].StopAfter = SavedStop;
    Pending[G.End - 1].StopAfter = false;
    Pending[G.End - 1].QualPredMutex = 0;
    G.End -= 1;
    NextG.Start -= 1;
    refreshGroupFlags(G);
    refreshGroupFlags(NextG);
  };

  auto applyPullUp = [&](unsigned GIdx, unsigned YIdx) {
    StopGroupInfo &G = Groups[GIdx];
    StopGroupInfo &NextG = Groups[GIdx + 1];
    bool SavedNextStop = Pending[NextG.End - 1].StopAfter;
    Pending[NextG.End - 1].StopAfter = false;
    for (unsigned Pos = YIdx; Pos > NextG.Start; --Pos) {
      MachineInstr *PrevMI = Pending[Pos - 1].MI;
      MachineInstr *CurMI = Pending[Pos].MI;
      MBB.splice(PrevMI->getIterator(), &MBB, CurMI->getIterator());
      fixKillFlagsAfterSwap(*CurMI, *PrevMI, TRI);
      std::swap(Pending[Pos - 1], Pending[Pos]);
    }
    Pending[NextG.End - 1].StopAfter = SavedNextStop;
    Pending[G.End - 1].StopAfter = false;
    Pending[NextG.Start].QualPredMutex = 0;
    if (NextG.End - NextG.Start == 1) {
      // Eliminated a 1-op stop group completely.
      G.End = NextG.End;
      G.StopAfterGroup = NextG.StopAfterGroup;
      Pending[G.End - 1].StopAfter = SavedNextStop;
      refreshGroupFlags(G);
      Groups.erase(Groups.begin() + GIdx + 1);
    } else {
      Pending[NextG.Start].StopAfter = true;
      G.End += 1;
      NextG.Start += 1;
      refreshGroupFlags(G);
      refreshGroupFlags(NextG);
    }
  };

  // Run up to 2 sweeps so cascading 1-op eliminations (e.g. `2;2;2 -> 3;1;2
  // -> 3;3` and `3;1;2 -> 4;2 -> 3;3`) converge in O(M) time.
  for (unsigned Pass = 0; Pass < 2; ++Pass) {
    bool PassChanged = false;
    for (unsigned GIdx = 0; GIdx + 1 < Groups.size();) {
      const unsigned K = Groups[GIdx].End - Groups[GIdx].Start;
      const unsigned NextK = Groups[GIdx + 1].End - Groups[GIdx + 1].Start;
      if (K > 12 || NextK > 12) {
        ++GIdx;
        continue;
      }

      ArrayRef<PendingInst> CurGSlice(Pending.data() + Groups[GIdx].Start, K);
      ArrayRef<PendingInst> CurNextSlice(
          Pending.data() + Groups[GIdx + 1].Start, NextK);
      EstGroupPack BaseG = estimateStopGroupPack(CurGSlice, Limits);
      EstGroupPack BaseNext = estimateStopGroupPack(CurNextSlice, Limits);
      const unsigned BaseBundles = BaseG.Bundles + BaseNext.Bundles;
      const unsigned BaseCycles = BaseG.Cycles + BaseNext.Cycles;
      const unsigned BasePartial =
          BaseG.PartialBundles + BaseNext.PartialBundles;

      // 1. Highest priority: eliminate a 1-op stop group completely (either
      //    pulling NextK==1 into G or deferring K==1 into NextG), saving a full
      //    cycle / stop bit with <= BaseBundles (e.g. `1;2->0;3`, `2;1->3;0`,
      //    `3;1->4;0`, `1;3->0;4`, `4;1->5;0`, `5;1->6;0`).
      if (NextK == 1 && K < 6) {
        unsigned YIdx = Groups[GIdx + 1].Start;
        if (canPullUpOpToPrevGroup(Pending, Groups, GIdx, YIdx, TII, TRI,
                                   Limits)) {
          SmallVector<PendingInst, 6> TrialG(CurGSlice.begin(),
                                             CurGSlice.end());
          TrialG.push_back(Pending[YIdx]);
          EstGroupPack NewG = estimateStopGroupPack(TrialG, Limits);
          if (NewG.Bundles <= BaseBundles && NewG.Cycles < BaseCycles) {
            applyPullUp(GIdx, YIdx);
            PassChanged = true;
            continue;
          }
        }
      }
      if (K == 1 && NextK < 6) {
        unsigned YIdx = Groups[GIdx].Start;
        if (canDeferOpToNextGroup(Pending, Groups, GIdx, YIdx, TII, TRI,
                                  Limits)) {
          SmallVector<PendingInst, 6> TrialNext;
          TrialNext.push_back(Pending[YIdx]);
          TrialNext.append(CurNextSlice.begin(), CurNextSlice.end());
          EstGroupPack NewNext = estimateStopGroupPack(TrialNext, Limits);
          if (NewNext.Bundles <= BaseBundles && NewNext.Cycles < BaseCycles) {
            applyDefer(GIdx, YIdx);
            PassChanged = true;
            continue;
          }
        }
      }

      // 2. Unified cost-reducing pull-up (NextG -> G): covers `(1/2/4/5, 4/7)`
      //    spillover elimination (`2;4 -> 3;3`), port-split elimination
      //    (`2;3 -> 3;2`), and full-bundle formation (`2;2 -> 3;1`,
      //    `5;2 -> 6;1`, `2;5 -> 3;4`).
      if (NextK >= 2) {
        int BestPullY = -1;
        unsigned BestPullBundles = BaseBundles;
        unsigned BestPullCycles = BaseCycles;
        unsigned BestPullPartial = BasePartial;
        unsigned BestPullNops = BaseG.Nops + BaseNext.Nops;
        for (unsigned YIdx = Groups[GIdx + 1].Start;
             YIdx < Groups[GIdx + 1].End; ++YIdx) {
          if (!canPullUpOpToPrevGroup(Pending, Groups, GIdx, YIdx, TII, TRI,
                                      Limits))
            continue;
          SmallVector<PendingInst, 12> TrialG(CurGSlice.begin(),
                                              CurGSlice.end());
          TrialG.push_back(Pending[YIdx]);
          SmallVector<PendingInst, 12> TrialNext;
          for (unsigned I = Groups[GIdx + 1].Start; I < Groups[GIdx + 1].End;
               ++I)
            if (I != YIdx)
              TrialNext.push_back(Pending[I]);
          EstGroupPack NewG = estimateStopGroupPack(TrialG, Limits);
          EstGroupPack NewNext = estimateStopGroupPack(TrialNext, Limits);
          unsigned NB = NewG.Bundles + NewNext.Bundles;
          unsigned NC = NewG.Cycles + NewNext.Cycles;
          unsigned NP = NewG.PartialBundles + NewNext.PartialBundles;
          unsigned NN = NewG.Nops + NewNext.Nops;
          bool StrictlyBetter =
              (NB < BaseBundles && NC <= BaseCycles) ||
              (NB == BaseBundles && NC < BaseCycles) ||
              (NB == BaseBundles && NC == BaseCycles && NP < BasePartial);
          if (!StrictlyBetter)
            continue;
          if (BestPullY == -1 || NB < BestPullBundles ||
              (NB == BestPullBundles && NC < BestPullCycles) ||
              (NB == BestPullBundles && NC == BestPullCycles &&
               NP < BestPullPartial) ||
              (NB == BestPullBundles && NC == BestPullCycles &&
               NP == BestPullPartial && NN < BestPullNops)) {
            BestPullBundles = NB;
            BestPullCycles = NC;
            BestPullPartial = NP;
            BestPullNops = NN;
            BestPullY = static_cast<int>(YIdx);
          }
        }
        if (BestPullY != -1) {
          applyPullUp(GIdx, static_cast<unsigned>(BestPullY));
          PassChanged = true;
          ++GIdx;
          continue;
        }
      }

      // 3. Unified cost-reducing defer (G -> NextG): covers `4;1->3;2`,
      //    `4;2->3;3`, `4;4->3;5`, `4;5->3;6`, `7;1->6;2`, `7;2->6;3`,
      //    port-conflict `3;1(br)->2;2(br)`, full-bundle formation
      //    (`2;2->1;3`, `2;5->1;6`, `5;2->4;3`), and clean epilogue `adds r12`
      //    deferral into `[mov.i ar.pfs | br.ret]` (0-NOP `.mib`).
      if (K >= 2) {
        int BestDefY = -1;
        int BestDefPrio = -1;
        unsigned BestDefBundles = BaseBundles;
        unsigned BestDefCycles = BaseCycles;
        unsigned BestDefPartial = BasePartial;
        for (unsigned YIdx = Groups[GIdx].Start; YIdx < Groups[GIdx].End;
             ++YIdx) {
          if (!canDeferOpToNextGroup(Pending, Groups, GIdx, YIdx, TII, TRI,
                                     Limits))
            continue;
          SmallVector<PendingInst, 12> TrialG;
          for (unsigned I = Groups[GIdx].Start; I < Groups[GIdx].End; ++I)
            if (I != YIdx)
              TrialG.push_back(Pending[I]);
          SmallVector<PendingInst, 12> TrialNext;
          TrialNext.push_back(Pending[YIdx]);
          TrialNext.append(CurNextSlice.begin(), CurNextSlice.end());
          EstGroupPack NewG = estimateStopGroupPack(TrialG, Limits);
          EstGroupPack NewNext = estimateStopGroupPack(TrialNext, Limits);
          unsigned NB = NewG.Bundles + NewNext.Bundles;
          unsigned NC = NewG.Cycles + NewNext.Cycles;
          unsigned NP = NewG.PartialBundles + NewNext.PartialBundles;

          bool EpiloguePackWin =
              Pending[YIdx].IsEpilogueSpRestore && NextK == 2 && K != 3 &&
              NewNext.Bundles == 1 && NB <= BaseBundles && NC <= BaseCycles;
          bool StrictlyBetter =
              (NB < BaseBundles && NC <= BaseCycles) ||
              (NB == BaseBundles && NC < BaseCycles) ||
              (NB == BaseBundles && NC == BaseCycles && NP < BasePartial &&
               !Groups[GIdx + 1].HasRealBranch);
          if (!(StrictlyBetter || EpiloguePackWin))
            continue;

          int Prio = 1;
          if (Pending[YIdx].IsEpilogueSpRestore)
            Prio = 5;
          else if (isGPRestoreADDS(*Pending[YIdx].MI))
            Prio = 4;
          else if (Pending[YIdx].Unit == IA64::UnitA)
            Prio = 3;
          else
            Prio = 2;
          if (BestDefY == -1 || NB < BestDefBundles ||
              (NB == BestDefBundles && NC < BestDefCycles) ||
              (NB == BestDefBundles && NC == BestDefCycles &&
               NP < BestDefPartial) ||
              (NB == BestDefBundles && NC == BestDefCycles &&
               NP == BestDefPartial && Prio > BestDefPrio)) {
            BestDefBundles = NB;
            BestDefCycles = NC;
            BestDefPartial = NP;
            BestDefPrio = Prio;
            BestDefY = static_cast<int>(YIdx);
          }
        }
        if (BestDefY != -1) {
          applyDefer(GIdx, static_cast<unsigned>(BestDefY));
          PassChanged = true;
          ++GIdx;
          continue;
        }
      }

      // 4. Bridge-enabling defer (`2;1 -> 1;2` for `.m;mi` and `5;1 -> 4;2` for
      //    `[3] + [M;MI]`, converting 2->1 or 3->2 bundles across the stop).
      if (K == 2 && NextK == 1) {
        const PendingInst &NextOp = Pending[Groups[GIdx + 1].Start];
        if (NextOp.Unit == IA64::UnitM ||
            (Limits.AvoidEvenMII &&
             IA64::unitFitsSlot(NextOp.Unit, IA64::UnitM))) {
          bool Deferred = false;
          for (unsigned YIdx = Groups[GIdx].Start; YIdx < Groups[GIdx].End;
               ++YIdx) {
            unsigned OtherIdx = (YIdx == Groups[GIdx].Start)
                                    ? (Groups[GIdx].Start + 1)
                                    : Groups[GIdx].Start;
            const PendingInst &RemOp = Pending[OtherIdx];
            const PendingInst &DefOp = Pending[YIdx];
            if (!IA64::unitFitsSlot(RemOp.Unit, IA64::UnitM))
              continue;
            bool FitsM1I0 = (IA64::unitFitsSlot(DefOp.Unit, IA64::UnitM) &&
                             IA64::unitFitsSlot(NextOp.Unit, IA64::UnitI)) ||
                            (IA64::unitFitsSlot(NextOp.Unit, IA64::UnitM) &&
                             IA64::unitFitsSlot(DefOp.Unit, IA64::UnitI));
            if (!FitsM1I0)
              continue;
            if (!canDeferOpToNextGroup(Pending, Groups, GIdx, YIdx, TII, TRI,
                                       Limits))
              continue;
            applyDefer(GIdx, YIdx);
            Deferred = true;
            PassChanged = true;
            break;
          }
          if (Deferred) {
            ++GIdx;
            continue;
          }
        }
      }

      if (K == 5 && NextK == 1 &&
          Pending[Groups[GIdx + 1].Start].Unit == IA64::UnitM) {
        const PendingInst &NextOp = Pending[Groups[GIdx + 1].Start];
        for (unsigned YIdx = Groups[GIdx].Start; YIdx < Groups[GIdx].End;
             ++YIdx) {
          if (!IA64::unitFitsSlot(Pending[YIdx].Unit, IA64::UnitI))
            continue;
          if (!canDeferOpToNextGroup(Pending, Groups, GIdx, YIdx, TII, TRI,
                                     Limits))
            continue;
          bool HasMRem = false;
          for (unsigned I = Groups[GIdx].Start; I < Groups[GIdx].End; ++I) {
            if (I != YIdx && IA64::unitFitsSlot(Pending[I].Unit, IA64::UnitM)) {
              HasMRem = true;
              break;
            }
          }
          if (!HasMRem || !IA64::unitFitsSlot(NextOp.Unit, IA64::UnitM))
            continue;
          applyDefer(GIdx, YIdx);
          PassChanged = true;
          break;
        }
      }
      ++GIdx;
    }
    if (!PassChanged)
      break;
  }
}

/// 2-level shortest-path DP bundler across all stop groups in a contiguous
/// run `Pending[0..N-1]`. Reorders each stop group in-place via adjacent swaps
/// (preserving MBB order & kill flags) and returns the globally optimal flat
/// sequence of `BundleMatch` packets covering `Pending[0..N-1]`.
bool packRunCrossGroupDP(MachineBasicBlock &MBB,
                         SmallVectorImpl<PendingInst> &Pending,
                         const IA64InstrInfo *TII,
                         const TargetRegisterInfo *TRI,
                         const DispersalLimits &Limits, bool InAtGroupStart,
                         const DispersalState &InCycle,
                         unsigned InBundleAddrParity, bool ParityKnown,
                         bool ForceEndStop, bool AllowCrossGroupBalance,
                         SmallVectorImpl<BundleMatch> &OutBundles) {
  const unsigned N = static_cast<unsigned>(Pending.size());
  assert(N > 0);

  SmallVector<StopGroupInfo, 16> Groups;
  for (unsigned GStart = 0; GStart < N;) {
    unsigned GEnd = GStart + 1;
    while (GEnd < N && !Pending[GEnd - 1].StopAfter &&
           !Pending[GEnd - 1].MustBeLast && !Pending[GEnd].MustBeFirst) {
      ++GEnd;
    }
    StopGroupInfo Info;
    Info.Start = GStart;
    Info.End = GEnd;
    Info.StopAfterGroup =
        Pending[GEnd - 1].StopAfter || Pending[GEnd - 1].MustBeLast ||
        (GEnd < N && Pending[GEnd].MustBeFirst) ||
        (GEnd == N && ForceEndStop);
    Info.HasMustBeFirst = Pending[GStart].MustBeFirst;
    Info.HasMustBeLast = Pending[GEnd - 1].MustBeLast;
    for (unsigned I = GStart; I < GEnd; ++I) {
      Info.HasFrameSetup |= Pending[I].IsFrameSetup;
      Info.HasFrameDestroy |= Pending[I].IsFrameDestroy;
      Info.HasSpRestore |= Pending[I].IsEpilogueSpRestore;
      Info.HasChkS |= Pending[I].IsChkS;
      Info.HasRealBranch |= Pending[I].IsRealBranch;
    }
    Groups.push_back(Info);
    GStart = GEnd;
  }

  if (AllowCrossGroupBalance && Groups.size() >= 2)
    optimizeStopGroupBalance(MBB, Pending, Groups, TII, TRI, Limits);

  const unsigned M = static_cast<unsigned>(Groups.size());

  // Pre-pack any unusually large stop group (K > 12) once via chunked
  // packStopGroupWindow so the DP loop stays strictly read-only on Pending.
  for (const StopGroupInfo &GI : Groups) {
    unsigned K = GI.End - GI.Start;
    if (K > 12) {
      bool SavedStop = Pending[GI.End - 1].StopAfter;
      Pending[GI.End - 1].StopAfter = false;
      for (unsigned WStart = GI.Start; WStart < GI.End; WStart += 12) {
        unsigned WK = std::min<unsigned>(12U, GI.End - WStart);
        if (WK >= 2)
          packStopGroupWindow(MBB, Pending, WStart, WK, WStart == GI.Start, TII,
                              TRI, Limits);
      }
      Pending[GI.End - 1].StopAfter = SavedStop;
    }
  }

  constexpr unsigned NumModes = static_cast<unsigned>(BridgeKind::NumKinds);
  struct DPNode {
    bool Reachable = false;
    DPCost Cost;
    uint8_t PrevMode = 0;
    uint8_t PrevParity = 0;
    GroupPlan Plan;
  };

  std::vector<std::array<std::array<DPNode, 2>, NumModes>> DP(M + 1);
  uint8_t StartParity = static_cast<uint8_t>(InBundleAddrParity & 1U);
  DP[0][static_cast<unsigned>(BridgeKind::Clean)][StartParity].Reachable = true;

  for (unsigned G = 0; G < M; ++G) {
    const StopGroupInfo &GI = Groups[G];
    const unsigned K = GI.End - GI.Start;
    ArrayRef<PendingInst> GroupSlice(Pending.data() + GI.Start, K);

    // Check whether bridging from Group G to Group G+1 is legally permitted
    // (respecting SCRA unwind FrameSetup/FrameDestroy separation, MustBeFirst /
    // MustBeLast / epilogue SP-restore anchors, and keeping `chk.s` stop groups
    // ending on a bundle boundary while still allowing incoming bridges into
    // `NextGI` when `NextGI.HasChkS` is true).
    bool CanBridgeOut = false;
    if (G + 1 < M && K <= 12) {
      const StopGroupInfo &NextGI = Groups[G + 1];
      unsigned NextK = NextGI.End - NextGI.Start;
      if (NextK <= 12 && !GI.HasMustBeLast && !GI.HasSpRestore &&
          !GI.HasChkS && !NextGI.HasMustBeFirst && !NextGI.HasSpRestore &&
          !(GI.HasFrameSetup && NextGI.HasFrameDestroy) &&
          !(GI.HasFrameDestroy && NextGI.HasFrameSetup) &&
          !(GI.HasFrameDestroy && NextGI.HasChkS)) {
        CanBridgeOut = true;
      }
    }

    uint16_t DepMask[12] = {};
    if (K <= 12) {
      for (unsigned I = 0; I < K; ++I) {
        for (unsigned J = I + 1; J < K; ++J) {
          if (!canSwapInGroup(GroupSlice[I], GroupSlice[J], TII, TRI))
            DepMask[J] |= static_cast<uint16_t>(1U << I);
        }
      }
    }

    for (unsigned InM = 0; InM < NumModes; ++InM) {
      for (unsigned InP = 0; InP < 2; ++InP) {
        const DPNode &Src = DP[G][InM][InP];
        if (!Src.Reachable)
          continue;

        GroupPlan LocalBest[NumModes][2];
        const bool IsFirstGroup = (G == 0);
        const bool CurAtGroupStart = IsFirstGroup ? InAtGroupStart : true;
        const DispersalState &CurCycle =
            IsFirstGroup ? InCycle : DispersalState{};

        if (K > 12) {
          if (InM != static_cast<unsigned>(BridgeKind::Clean))
            continue;
          GroupPlan P = solveLargeGroupClean(
              GroupSlice, static_cast<uint8_t>(InP), ParityKnown,
              CurAtGroupStart, CurCycle, GI.StopAfterGroup, Limits);
          LocalBest[static_cast<unsigned>(BridgeKind::Clean)][P.EndParity] =
              std::move(P);
        } else {
          solveGroupWithBoundary(
              GroupSlice, DepMask, static_cast<BridgeKind>(InM),
              static_cast<uint8_t>(InP), ParityKnown, CurAtGroupStart, CurCycle,
              GI.StopAfterGroup, CanBridgeOut, CanBridgeOut, Limits, LocalBest);
        }

        for (unsigned OutM = 0; OutM < NumModes; ++OutM) {
          for (unsigned OutP = 0; OutP < 2; ++OutP) {
            const GroupPlan &LP = LocalBest[OutM][OutP];
            if (!LP.Valid)
              continue;
            DPCost CandCost = Src.Cost + LP.Cost;
            DPNode &Dst = DP[G + 1][OutM][OutP];
            if (!Dst.Reachable ||
                CandCost.betterThan(Dst.Cost, Limits.OptSize)) {
              Dst.Reachable = true;
              Dst.Cost = CandCost;
              Dst.PrevMode = static_cast<uint8_t>(InM);
              Dst.PrevParity = static_cast<uint8_t>(InP);
              Dst.Plan = LP;
            }
          }
        }
      }
    }
  }

  // Pick optimal Clean ending at boundary M across parities 0 and 1.
  const unsigned CleanIdx = static_cast<unsigned>(BridgeKind::Clean);
  int BestEndParity = -1;
  for (unsigned P = 0; P < 2; ++P) {
    if (!DP[M][CleanIdx][P].Reachable)
      continue;
    if (BestEndParity == -1 ||
        DP[M][CleanIdx][P].Cost.betterThan(
            DP[M][CleanIdx][BestEndParity].Cost, Limits.OptSize)) {
      BestEndParity = static_cast<int>(P);
    }
  }
  if (BestEndParity == -1)
    return false;

  // Backtrack winning per-group plans.
  SmallVector<const GroupPlan *, 16> WinningPlans(M, nullptr);
  unsigned CurM = CleanIdx;
  unsigned CurP = static_cast<unsigned>(BestEndParity);
  for (unsigned G = M; G > 0; --G) {
    const DPNode &Node = DP[G][CurM][CurP];
    WinningPlans[G - 1] = &Node.Plan;
    CurM = Node.PrevMode;
    CurP = Node.PrevParity;
  }

  // 1. Apply each stop group's winning topological permutation in-place via
  // adjacent swaps (preserving MBB order & kill flags).
  for (unsigned G = 0; G < M; ++G) {
    const StopGroupInfo &GI = Groups[G];
    const GroupPlan &Plan = *WinningPlans[G];
    unsigned K = GI.End - GI.Start;
    if (K < 2 || K > 12 || Plan.OrderLen != K)
      continue;

    bool GroupHadStop = Pending[GI.End - 1].StopAfter;
    Pending[GI.End - 1].StopAfter = false;

    uint8_t CurPos[12];
    for (unsigned I = 0; I < K; ++I)
      CurPos[I] = static_cast<uint8_t>(I);

    for (unsigned TargetSlot = 0; TargetSlot < K; ++TargetSlot) {
      uint8_t DesiredOrig = Plan.Order[TargetSlot];
      unsigned Pos = TargetSlot;
      while (Pos < K && CurPos[Pos] != DesiredOrig)
        ++Pos;
      assert(Pos < K && "Invalid permutation in packRunCrossGroupDP");

      while (Pos > TargetSlot) {
        MachineInstr *PrevMI = Pending[GI.Start + Pos - 1].MI;
        MachineInstr *CurMI = Pending[GI.Start + Pos].MI;
        MBB.splice(PrevMI->getIterator(), &MBB, CurMI->getIterator());
        fixKillFlagsAfterSwap(*CurMI, *PrevMI, TRI);
        std::swap(Pending[GI.Start + Pos - 1], Pending[GI.Start + Pos]);
        std::swap(CurPos[Pos - 1], CurPos[Pos]);
        --Pos;
      }
    }

    Pending[GI.End - 1].StopAfter = GroupHadStop;
  }

  // 2. Stitch shared bridge bundles and interior bundles into a flat sequence
  // consuming strictly contiguous slices of Pending[0..N-1].
  OutBundles.clear();
  unsigned PendingTailCount = 0;
  uint8_t PendingTailSlots[2] = {0, 0};

  for (unsigned G = 0; G < M; ++G) {
    const GroupPlan &Plan = *WinningPlans[G];
    if (Plan.HasInBridge) {
      assert(PendingTailCount > 0 && Plan.InPostCount > 0 &&
             PendingTailCount + Plan.InPostCount <= 3 &&
             "Malformed cross-group bridge bundle");
      BundleMatch Bridge;
      Bridge.Template = Plan.InBridgeTemplate;
      Bridge.Count = PendingTailCount + Plan.InPostCount;
      for (unsigned I = 0; I < PendingTailCount; ++I)
        Bridge.Slots[I] = PendingTailSlots[I];
      for (unsigned J = 0; J < Plan.InPostCount; ++J)
        Bridge.Slots[PendingTailCount + J] = Plan.InPostSlots[J];
      Bridge.EndsGroup = (Bridge.Template & 1U) != 0;
      OutBundles.push_back(Bridge);
      PendingTailCount = 0;
    } else {
      assert(PendingTailCount == 0 && "Dangling exported bridge tail");
    }

    OutBundles.append(Plan.InteriorBundles.begin(), Plan.InteriorBundles.end());

    PendingTailCount = Plan.OutTailCount;
    PendingTailSlots[0] = Plan.OutTailSlots[0];
    PendingTailSlots[1] = Plan.OutTailSlots[1];
  }

  assert(PendingTailCount == 0 && "Unconsumed exported bridge tail at run end");
#ifndef NDEBUG
  unsigned TotalConsumed = 0;
  for (const BundleMatch &BM : OutBundles)
    TotalConsumed += BM.Count;
  assert(TotalConsumed == N &&
         "Cross-group DP bundle plan must cover all pending instructions");
#endif
  return true;
}

/// Finalize an IA-64 128-bit bundle and attach its 5-bit template operand.
///
/// LLVM's generic `finalizeBundle()` is not predicate-aware: when a bundle
/// contains a predicated def of `$rX` alongside a mutually-exclusive predicated
/// `killed $rX` use (or a mid-bundle stop), `finalizeBundle()` marks `$rX` as
/// an internal read and attaches `implicit-def dead $rX` to the `BUNDLE`
/// header, breaking downstream `MachineVerifier` liveness if `$rX` is used
/// later. Strip `isKill()` on any register use overlapping another instruction's
/// def in the same bundle before calling `finalizeBundle()`, and ensure the
/// `BUNDLE` header never marks an overlapping live def as `dead`.
MachineBasicBlock::instr_iterator
finalizeIA64Bundle(MachineFunction &MF, MachineBasicBlock &MBB,
                   MachineBasicBlock::instr_iterator BundleFirst,
                   MachineBasicBlock::instr_iterator BundleLast,
                   uint8_t Template, const TargetRegisterInfo *TRI) {
  for (auto UseIt = BundleFirst; UseIt != BundleLast; ++UseIt) {
    if (UseIt->isDebugInstr())
      continue;
    for (MachineOperand &UseMO : UseIt->all_uses()) {
      if (!UseMO.isKill() || !UseMO.getReg().isPhysical())
        continue;
      MCRegister UseReg = UseMO.getReg().asMCReg();
      if (isConstantHardwiredReg(UseReg))
        continue;
      bool DefinedBySibling = false;
      for (auto DefIt = BundleFirst; DefIt != BundleLast; ++DefIt) {
        if (DefIt == UseIt || DefIt->isDebugInstr())
          continue;
        for (const MachineOperand &DefMO : DefIt->all_defs()) {
          if (DefMO.getReg().isPhysical() &&
              TRI->regsOverlap(DefMO.getReg().asMCReg(), UseReg)) {
            DefinedBySibling = true;
            break;
          }
        }
        if (DefinedBySibling)
          break;
      }
      if (DefinedBySibling)
        UseMO.setIsKill(false);
    }
  }

  finalizeBundle(MBB, BundleFirst, BundleLast);

  MachineBasicBlock::instr_iterator HeaderIt = std::prev(BundleFirst);
  assert(HeaderIt->isBundle() && "Expected TargetOpcode::BUNDLE header");
  for (MachineOperand &HdrMO : HeaderIt->all_defs()) {
    if (!HdrMO.isDead() || !HdrMO.getReg().isPhysical())
      continue;
    MCRegister HdrReg = HdrMO.getReg().asMCReg();
    if (isConstantHardwiredReg(HdrReg))
      continue;
    for (auto InnerIt = BundleFirst; InnerIt != BundleLast; ++InnerIt) {
      if (InnerIt->isDebugInstr())
        continue;
      bool HasLiveInnerDef = false;
      for (const MachineOperand &InnerMO : InnerIt->all_defs()) {
        if (!InnerMO.isDead() && InnerMO.getReg().isPhysical() &&
            TRI->regsOverlap(InnerMO.getReg().asMCReg(), HdrReg)) {
          HasLiveInnerDef = true;
          break;
        }
      }
      if (HasLiveInnerDef) {
        HdrMO.setIsDead(false);
        break;
      }
    }
  }

  HeaderIt->addOperand(MF, MachineOperand::CreateImm(Template));
  assert(HeaderIt->getOperand(0).isImm() &&
         HeaderIt->getOperand(0).getImm() == Template &&
         "5-bit template must reside at Operand 0 of TargetOpcode::BUNDLE");
  return HeaderIt;
}

void emitPackedRun(MachineFunction &MF, MachineBasicBlock &MBB,
                   const IA64InstrInfo *TII, const TargetRegisterInfo *TRI,
                   const DispersalLimits &Limits,
                   SmallVectorImpl<PendingInst> &Pending,
                   SmallVectorImpl<PendingMeta> &PendingMetas,
                   bool &AtGroupStart, DispersalState &Cycle,
                   unsigned &BundleAddrParity, bool ParityKnown,
                   MachineInstr *&LastBundleHeader, bool ForceEndStop) {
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

  SmallVector<BundleMatch, 16> PlannedBundles;
  bool UseDPPlan = false;
  if (EnableCrossGroupDPBundler) {
    // Partition Pending[0..N-1] into CFI-bounded regions so cross-group
    // balancing stays active throughout blocks containing CFI_INSTRUCTION
    // directives while strictly preventing any instruction from crossing a CFI
    // boundary.
    SmallVector<unsigned, 4> CFIAnchors;
    for (const PendingMeta &PM : PendingMetas) {
      if (PM.MI->isCFIInstruction() && PM.AnchorIdx > 0 && PM.AnchorIdx < N)
        CFIAnchors.push_back(PM.AnchorIdx);
    }
    if (!CFIAnchors.empty()) {
      llvm::sort(CFIAnchors);
      CFIAnchors.erase(std::unique(CFIAnchors.begin(), CFIAnchors.end()),
                       CFIAnchors.end());
      unsigned AnchorPos = 0;
      uint16_t Region = 0;
      for (unsigned I = 0; I < N; ++I) {
        while (AnchorPos < CFIAnchors.size() && I >= CFIAnchors[AnchorPos]) {
          ++Region;
          ++AnchorPos;
        }
        Pending[I].CFIRegion = Region;
      }
    }
    UseDPPlan = packRunCrossGroupDP(MBB, Pending, TII, TRI, Limits,
                                    AtGroupStart, Cycle, BundleAddrParity,
                                    ParityKnown, ForceEndStop,
                                    /*AllowCrossGroupBalance=*/true,
                                    PlannedBundles);
  }
  if (!UseDPPlan) {
    // Legacy single-group template-aware packing before greedy bundle
    // template selection.
    optimizeStopGroups(MBB, Pending, TII, TRI, Limits);
  }

  SmallVector<EmittedBundleInfo, 8> EmittedBundles;
  unsigned Pos = 0;
  unsigned PlanIdx = 0;

  while (Pos < N) {
    ArrayRef<PendingInst> Slice(Pending.data() + Pos, N - Pos);
    BundleMatch M = UseDPPlan ? PlannedBundles[PlanIdx++]
                              : selectBundleTemplate(Slice, AtGroupStart,
                                                     ForceEndStop, Cycle,
                                                     Limits, BundleAddrParity,
                                                     ParityKnown);
    const IA64::TemplateInfo &TI = IA64::getTemplateInfo(M.Template);
    const bool IsMLX = (TI.SlotUnits[1] == IA64::UnitL);
    const unsigned NumSlots = IsMLX ? 2U : 3U;

    assert(TI.Valid && "Invalid IA-64 bundle template selected");
    assert(M.Count >= 1 && M.Count <= NumSlots && "Invalid bundle inst count");
    for (unsigned I = 0; I < M.Count; ++I) {
      assert(M.Slots[I] < NumSlots && "Bundle slot index out of range");
      if (I > 0)
        assert(M.Slots[I] > M.Slots[I - 1] &&
               "Bundle slot indices must be strictly increasing");
      IA64::UnitKind SU =
          (IsMLX && M.Slots[I] == 1) ? IA64::UnitX : TI.SlotUnits[M.Slots[I]];
      (void)SU;
      assert(IA64::unitFitsSlot(Slice[I].Unit, SU) &&
             "Instruction unit does not match assigned bundle slot");
    }

    MachineInstr *SlotMIs[3] = {nullptr, nullptr, nullptr};
    for (unsigned I = 0; I < M.Count; ++I) {
      MachineInstr *SMI = Slice[I].MI;
      if (Slice[I].IsDualUnitChkS) {
        IA64::UnitKind SU =
            (IsMLX && M.Slots[I] == 1) ? IA64::UnitX : TI.SlotUnits[M.Slots[I]];
        unsigned WantOpc = (SU == IA64::UnitI) ? IA64::CHK_S_I : IA64::CHK_S_M;
        if (SMI->getOpcode() != WantOpc)
          SMI->setDesc(TII->get(WantOpc));
      }
      SlotMIs[M.Slots[I]] = SMI;
    }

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

    MachineBasicBlock::instr_iterator HeaderIt = finalizeIA64Bundle(
        MF, MBB, BundleFirst, BundleLast, M.Template, TRI);

    EmittedBundles.push_back({HeaderIt, Pos, Pos + M.Count});

    LastBundleHeader = &*HeaderIt;
    AtGroupStart = M.EndsGroup;
    BundleAddrParity ^= 1U;
    updateDispersalAfterBundle(Cycle, M, Slice, Limits);
    Pos += M.Count;
  }

  // Re-place interior transparent meta/debug instructions cleanly OUTSIDE the
  // finalized bundles while preserving exact liveness invariants:
  //   - Dead `IMPLICIT_DEF` has no live definition and must never sink past a
  //     reordered bundle defining its register; drop it cleanly.
  //   - Live `IMPLICIT_DEF` goes before the earliest bundle containing a
  //     post-AnchorIdx instruction reading or modifying its register (or stays
  //     at RunEnd if its consumer lies after this run), clearing any kill/dead
  //     marker in that bundle if it does not live-define the register.
  //   - Pure-use `KILL` never sinks past a post-AnchorIdx def or jumps ahead
  //     of a pre-AnchorIdx def/read of any of its registers.
  //   - `DBG_VALUE*` / `DBG_LABEL` / `CFI_INSTRUCTION` follow the latest bundle
  //     containing a pre-AnchorIdx instruction (`OrigIdx < AnchorIdx`).
  const unsigned NumBundles = static_cast<unsigned>(EmittedBundles.size());
  unsigned FirstTermB = NumBundles;
  for (unsigned B = 0; B < NumBundles; ++B) {
    if (EmittedBundles[B].HeaderIt->isTerminator()) {
      FirstTermB = B;
      break;
    }
  }
  auto findLastBundleBeforeAnchor = [&](unsigned AnchorIdx) -> int {
    int LastB = -1;
    for (unsigned B = 0; B < NumBundles; ++B) {
      for (unsigned P = EmittedBundles[B].StartPos;
           P < EmittedBundles[B].EndPos; ++P) {
        if (Pending[P].OrigIdx < AnchorIdx)
          LastB = std::max(LastB, static_cast<int>(B));
      }
    }
    return LastB;
  };

  for (const PendingMeta &PM : PendingMetas) {
    if (PM.AnchorIdx >= N &&
        (FirstTermB >= NumBundles || PM.MI->isDebugInstr() ||
         PM.MI->isCFIInstruction()))
      continue;

    MachineBasicBlock::instr_iterator InsertPt = RunEnd;
    if (PM.MI->isImplicitDef()) {
      bool AllDefsDead = true;
      for (const MachineOperand &MO : PM.MI->operands()) {
        if (MO.isReg() && MO.isDef() && !MO.isDead()) {
          AllDefsDead = false;
          break;
        }
      }
      if (AllDefsDead) {
        PM.MI->eraseFromParent();
        continue;
      }

      Register DefReg;
      if (PM.MI->getNumOperands() >= 1 && PM.MI->getOperand(0).isReg() &&
          PM.MI->getOperand(0).getReg().isPhysical())
        DefReg = PM.MI->getOperand(0).getReg();

      // Locate the earliest bundle containing a post-AnchorIdx instruction
      // that reads or modifies DefReg (falling back to the earliest
      // post-AnchorIdx bundle only when DefReg is not a physical register).
      // If no post-AnchorIdx instruction in this run touches DefReg, keep the
      // IMPLICIT_DEF at RunEnd so earlier bundles cannot kill or clobber it.
      unsigned TargetB = NumBundles;
      for (unsigned B = 0; B < NumBundles && TargetB == NumBundles; ++B) {
        for (unsigned P = EmittedBundles[B].StartPos;
             P < EmittedBundles[B].EndPos; ++P) {
          if (Pending[P].OrigIdx < PM.AnchorIdx)
            continue;
          if (!DefReg || Pending[P].MI->readsRegister(DefReg, TRI) ||
              Pending[P].MI->modifiesRegister(DefReg, TRI)) {
            TargetB = B;
            break;
          }
        }
      }
      if (TargetB >= NumBundles) {
        if (FirstTermB < NumBundles)
          TargetB = FirstTermB;
        else
          continue;
      } else if (TargetB > FirstTermB) {
        TargetB = FirstTermB;
      }

      if (DefReg) {
        // If TargetB kills or dead-defs DefReg from a pre-AnchorIdx slot
        // packed into the same bundle without live-defining DefReg, clear
        // those kill/dead flags so the IMPLICIT_DEF value remains live.
        MachineBasicBlock::instr_iterator HdrIt =
            EmittedBundles[TargetB].HeaderIt;
        bool TargetBHasLiveDef = false;
        for (const MachineOperand &MO : HdrIt->all_defs()) {
          if (!MO.isDead() && MO.getReg().isPhysical() &&
              TRI->regsOverlap(MO.getReg().asMCReg(), DefReg.asMCReg())) {
            TargetBHasLiveDef = true;
            break;
          }
        }
        if (!TargetBHasLiveDef) {
          for (auto SIt = HdrIt, SEnd = MBB.instr_end();
               SIt != SEnd && (SIt == HdrIt || SIt->isInsideBundle()); ++SIt) {
            for (MachineOperand &MO : SIt->all_uses()) {
              if (MO.isKill() && MO.getReg().isPhysical() &&
                  TRI->regsOverlap(MO.getReg().asMCReg(), DefReg.asMCReg()))
                MO.setIsKill(false);
            }
            for (MachineOperand &MO : SIt->all_defs()) {
              if (MO.isDead() && MO.getReg().isPhysical() &&
                  TRI->regsOverlap(MO.getReg().asMCReg(), DefReg.asMCReg()))
                MO.setIsDead(false);
            }
          }
        }
      }
      InsertPt = EmittedBundles[TargetB].HeaderIt;
    } else if (PM.MI->isKill()) {
      SmallVector<Register, 4> DefRegs;
      SmallVector<Register, 4> KilledRegs;
      for (const MachineOperand &MO : PM.MI->operands()) {
        if (!MO.isReg() || !MO.getReg().isPhysical())
          continue;
        if (MO.isDef())
          DefRegs.push_back(MO.getReg());
        else
          KilledRegs.push_back(MO.getReg());
      }

      if (DefRegs.empty() && !KilledRegs.empty()) {
        unsigned FirstDefAfterB = NumBundles;
        int LastTouchBeforeB = -1;
        for (unsigned B = 0; B < NumBundles; ++B) {
          for (unsigned P = EmittedBundles[B].StartPos;
               P < EmittedBundles[B].EndPos; ++P) {
            const MachineInstr &SlotMI = *Pending[P].MI;
            for (Register KReg : KilledRegs) {
              if (Pending[P].OrigIdx >= PM.AnchorIdx) {
                if (FirstDefAfterB == NumBundles &&
                    SlotMI.modifiesRegister(KReg, TRI))
                  FirstDefAfterB = B;
              } else {
                if (SlotMI.readsRegister(KReg, TRI) ||
                    SlotMI.modifiesRegister(KReg, TRI))
                  LastTouchBeforeB =
                      std::max(LastTouchBeforeB, static_cast<int>(B));
              }
            }
          }
        }
        if (FirstDefAfterB < NumBundles) {
          if (LastTouchBeforeB < static_cast<int>(FirstDefAfterB)) {
            InsertPt = EmittedBundles[FirstDefAfterB].HeaderIt;
          } else {
            // Pre-AnchorIdx def/read and post-AnchorIdx def landed in the same
            // bundle or crossed; drop the pure physical-register kill hint so
            // it cannot kill the new definition or precede the old def.
            PM.MI->eraseFromParent();
            continue;
          }
        } else {
          int BaseB = LastTouchBeforeB;
          if (BaseB < 0)
            BaseB = findLastBundleBeforeAnchor(PM.AnchorIdx);
          unsigned TargetB =
              (BaseB >= 0) ? static_cast<unsigned>(BaseB) : 0U;
          for (Register KReg : KilledRegs) {
            for (unsigned K = TargetB + 1; K < NumBundles; ++K) {
              const MachineInstr &NextHdr = *EmittedBundles[K].HeaderIt;
              if (NextHdr.readsRegister(KReg, TRI))
                TargetB = std::max(TargetB, K);
              if (NextHdr.modifiesRegister(KReg, TRI))
                break;
            }
          }
          if (TargetB + 1 < FirstTermB) {
            InsertPt = EmittedBundles[TargetB + 1].HeaderIt;
          } else if (FirstTermB < NumBundles) {
            PM.MI->eraseFromParent();
            continue;
          } else {
            continue;
          }
        }
      } else {
        int LastDefBeforeB = -1;
        unsigned FirstUseAfterB = NumBundles;
        for (unsigned B = 0; B < NumBundles; ++B) {
          for (unsigned P = EmittedBundles[B].StartPos;
               P < EmittedBundles[B].EndPos; ++P) {
            const MachineInstr &SlotMI = *Pending[P].MI;
            if (Pending[P].OrigIdx < PM.AnchorIdx) {
              for (Register UReg : KilledRegs) {
                if (SlotMI.modifiesRegister(UReg, TRI))
                  LastDefBeforeB =
                      std::max(LastDefBeforeB, static_cast<int>(B));
              }
            } else {
              for (Register DReg : DefRegs) {
                if (FirstUseAfterB == NumBundles &&
                    SlotMI.readsRegister(DReg, TRI))
                  FirstUseAfterB = B;
              }
            }
          }
        }
        unsigned KillTargetB = NumBundles;
        if (FirstUseAfterB < NumBundles &&
            LastDefBeforeB < static_cast<int>(FirstUseAfterB)) {
          KillTargetB = FirstUseAfterB;
        } else {
          int LastBeforeB = (LastDefBeforeB >= 0)
                                ? LastDefBeforeB
                                : findLastBundleBeforeAnchor(PM.AnchorIdx);
          if (LastBeforeB < 0)
            KillTargetB = 0;
          else if (static_cast<unsigned>(LastBeforeB) + 1 < NumBundles)
            KillTargetB = static_cast<unsigned>(LastBeforeB) + 1;
        }
        if (FirstTermB < NumBundles && KillTargetB > FirstTermB)
          KillTargetB = FirstTermB;
        if (KillTargetB < NumBundles)
          InsertPt = EmittedBundles[KillTargetB].HeaderIt;
        else
          continue;
      }
    } else {
      // DBG_VALUE* / DBG_LABEL / CFI_INSTRUCTION follow the latest bundle
      // containing a pre-AnchorIdx instruction; non-debug/non-CFI meta ops
      // (e.g. JUMP_TABLE_DEBUG_INFO) must not follow the first terminator.
      int LastBeforeB = findLastBundleBeforeAnchor(PM.AnchorIdx);
      unsigned MetaTargetB =
          (LastBeforeB < 0) ? 0U : static_cast<unsigned>(LastBeforeB) + 1U;
      if (!PM.MI->isDebugInstr() && !PM.MI->isCFIInstruction() &&
          FirstTermB < NumBundles && MetaTargetB > FirstTermB)
        MetaTargetB = FirstTermB;
      if (MetaTargetB < NumBundles)
        InsertPt = EmittedBundles[MetaTargetB].HeaderIt;
      else
        continue;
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
  PI.IsEpilogueSpRestore = isEpilogueSpRestore(MI);
  PI.IsChkS =
      (Opc == IA64::CHK_S_M || Opc == IA64::CHK_S_I || Opc == IA64::CHK_S_FP);
  PI.IsDualUnitChkS = (Opc == IA64::CHK_S_M || Opc == IA64::CHK_S_I);
  PI.IsFrameSetup = MI.getFlag(MachineInstr::FrameSetup);
  PI.IsFrameDestroy = MI.getFlag(MachineInstr::FrameDestroy);

  // Microarchitecture-specific asymmetric port classification.
  // Integer GR `chk.s` executes on either M2/M3 (Format M20 `chk.s.m`) or I0
  // (Format I20 `chk.s.i`); classify it as dual-unit `UnitA` so M-slot-heavy
  // groups automatically materialize `chk.s.i` in an I-slot (`CHK_S_FP` stays
  // strictly M-unit only).
  if (PI.IsDualUnitChkS) {
    PI.Unit = IA64::UnitA;
    PI.IsI0Only = true;
    if (Limits.Arch == MicroArch::Itanium2 ||
        Limits.Arch == MicroArch::MontecitoTukwila)
      PI.IsM23Only = true;
  } else if (Unit == IA64::UnitM) {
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

bool isNopSlotInstr(const MachineInstr &MI) {
  switch (MI.getOpcode()) {
  case IA64::NOP_M:
  case IA64::NOP_I:
  case IA64::NOP_F:
  case IA64::NOP_B:
  case IA64::NOP_X:
    return true;
  default:
    return false;
  }
}

bool isSafeMBBSlot2Branch(const MachineInstr &MI) {
  if (MI.isPseudo() || MI.isInlineAsm() ||
      MI.getFlag(MachineInstr::FrameSetup) ||
      MI.getFlag(MachineInstr::FrameDestroy))
    return false;
  unsigned Opc = MI.getOpcode();
  if (isDirectB1BranchOpcode(Opc))
    return true;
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
  case IA64::BR_CALL_IND_SPTK_FEW:
  case IA64::BR_CALL_IND_SPTK_FEW_CLR:
  case IA64::BR_CALL_IND_SPTK_MANY:
  case IA64::BR_CALL_IND_SPTK_MANY_CLR:
  case IA64::BR_CALL_IND_SPNT_FEW:
  case IA64::BR_CALL_IND_SPNT_FEW_CLR:
  case IA64::BR_CALL_IND_SPNT_MANY:
  case IA64::BR_CALL_IND_SPNT_MANY_CLR:
  case IA64::BR_CALL_IND_DPTK_FEW:
  case IA64::BR_CALL_IND_DPTK_FEW_CLR:
  case IA64::BR_CALL_IND_DPTK_MANY:
  case IA64::BR_CALL_IND_DPTK_MANY_CLR:
  case IA64::BR_CALL_IND_DPNT_FEW:
  case IA64::BR_CALL_IND_DPNT_FEW_CLR:
  case IA64::BR_CALL_IND_DPNT_MANY:
  case IA64::BR_CALL_IND_DPNT_MANY_CLR:
  case IA64::BR_RET_SPTK_FEW:
  case IA64::BR_RET_SPTK_FEW_CLR:
  case IA64::BR_RET_SPTK_MANY:
  case IA64::BR_RET_SPTK_MANY_CLR:
  case IA64::BR_RET_SPNT_FEW:
  case IA64::BR_RET_SPNT_FEW_CLR:
  case IA64::BR_RET_SPNT_MANY:
  case IA64::BR_RET_SPNT_MANY_CLR:
  case IA64::BR_RET_DPTK_FEW:
  case IA64::BR_RET_DPTK_FEW_CLR:
  case IA64::BR_RET_DPTK_MANY:
  case IA64::BR_RET_DPTK_MANY_CLR:
  case IA64::BR_RET_DPNT_FEW:
  case IA64::BR_RET_DPNT_FEW_CLR:
  case IA64::BR_RET_DPNT_MANY:
  case IA64::BR_RET_DPNT_MANY_CLR:
  case IA64::BR_TAIL_SPTK_MANY:
    return true;
  default:
    return false;
  }
}

/// Safe `.mbb` fallthrough branch fusion: when `MBB_A` ends with
/// `{ .mib/.mmb/.mfb/.mbb; <=1 M/A op; nop; (p) br.cond TgtA ;; }` and falls
/// through directly to a single-predecessor, non-address-taken, same-section
/// `MBB_B` starting with `{ .*; nop; nop; br.{cond,uncond,call,ret,tail} ;; }`,
/// fuse both bundles into a single `.mbb` multi-way bundle (saving 16 bytes,
/// 1 stop group, and 2–3 NOPs) after verifying zero DVs via IA64MCChecker and
/// exact MachineVerifier liveness preservation.
bool fuseFallthroughBranchesToMBB(MachineFunction &MF, const IA64InstrInfo *TII,
                                  const TargetRegisterInfo *TRI,
                                  const DispersalLimits &Limits,
                                  bool &CFGChanged) {
  if (Limits.Arch == MicroArch::Merced || MF.size() < 2 || MF.hasEHFunclets() ||
      !MF.getRegInfo().tracksLiveness())
    return false;

  const MachineRegisterInfo &MRI = MF.getRegInfo();
  bool Changed = false;

  auto extractThreeSlots = [](MachineBasicBlock &MBB, MachineInstr &BundleHdr,
                              MachineInstr *Slots[3]) -> bool {
    unsigned Idx = 0;
    for (auto It = std::next(BundleHdr.getIterator()), End = MBB.instr_end();
         It != End && It->isInsideBundle(); ++It) {
      if (It->isDebugInstr() || It->isImplicitDef() || It->isKill() ||
          It->isTransient())
        continue;
      if (It->isCFIInstruction() || It->isPosition() ||
          It->getFlag(MachineInstr::FrameSetup) ||
          It->getFlag(MachineInstr::FrameDestroy))
        return false;
      if (Idx >= 3)
        return false;
      Slots[Idx++] = &*It;
    }
    return Idx == 3;
  };

  for (auto ItA = MF.begin(); ItA != MF.end();) {
    MachineBasicBlock &MBB_A = *ItA;
    auto ItB = std::next(ItA);
    if (ItB == MF.end())
      break;
    MachineBasicBlock &MBB_B = *ItB;

    if (!MBB_A.isSuccessor(&MBB_B) || MBB_B.pred_size() != 1 ||
        *MBB_B.pred_begin() != &MBB_A || MBB_B.hasAddressTaken() ||
        MBB_B.isEHPad() || MBB_B.isEHFuncletEntry() ||
        MBB_B.isBeginSection() || MBB_B.isEndSection() ||
        MBB_A.isEndSection() || MBB_B.getSectionID() != MBB_A.getSectionID() ||
        MBB_B.hasLabelMustBeEmitted() || MBB_B.getAlignment() > Align(16)) {
      ++ItA;
      continue;
    }

    // Locate the final bundle of MBB_A with no trailing real/CFI/position ops.
    MachineInstr *BundleA = nullptr;
    bool ValidA = true;
    for (auto RI = MBB_A.rbegin(), RE = MBB_A.rend(); RI != RE; ++RI) {
      if (RI->isDebugInstr() || RI->isImplicitDef() || RI->isKill() ||
          RI->isTransient())
        continue;
      if (RI->isBundle()) {
        BundleA = &*RI;
      } else {
        ValidA = false;
      }
      break;
    }

    // Locate the first bundle of MBB_B with no leading real/CFI/position ops.
    MachineInstr *BundleB = nullptr;
    bool ValidB = true;
    bool HasMoreInB = false;
    for (MachineInstr &MI : MBB_B) {
      if (MI.isDebugInstr() || MI.isImplicitDef() || MI.isKill() ||
          MI.isTransient())
        continue;
      if (!BundleB) {
        if (MI.isBundle())
          BundleB = &MI;
        else {
          ValidB = false;
          break;
        }
      } else {
        HasMoreInB = true;
        break;
      }
    }

    if (!ValidA || !ValidB || !BundleA || !BundleB ||
        BundleA->getNumOperands() < 1 || !BundleA->getOperand(0).isImm() ||
        BundleB->getNumOperands() < 1 || !BundleB->getOperand(0).isImm()) {
      ++ItA;
      continue;
    }

    uint8_t TA = static_cast<uint8_t>(BundleA->getOperand(0).getImm());
    uint8_t TB = static_cast<uint8_t>(BundleB->getOperand(0).getImm());
    if ((TA & 1U) == 0 || (TB & 1U) == 0) {
      ++ItA;
      continue;
    }
    uint8_t BaseTA = TA & ~1U;
    if (BaseTA != 0x10 && BaseTA != 0x18 && BaseTA != 0x1C && BaseTA != 0x12 &&
        BaseTA != 0x16) {
      ++ItA;
      continue;
    }

    MachineInstr *SlotsA[3] = {nullptr, nullptr, nullptr};
    MachineInstr *SlotsB[3] = {nullptr, nullptr, nullptr};
    if (!extractThreeSlots(MBB_A, *BundleA, SlotsA) ||
        !extractThreeSlots(MBB_B, *BundleB, SlotsB)) {
      ++ItA;
      continue;
    }

    // Allow BundleA to hold <= 1 non-NOP op in either Slot 0 or Slot 1 (for
    // `.bbb`, both Slots 0 and 1 must be NOPs).
    const bool A0Nop = isNopSlotInstr(*SlotsA[0]);
    const bool A1Nop = isNopSlotInstr(*SlotsA[1]);
    if (!A0Nop && !A1Nop) {
      ++ItA;
      continue;
    }
    if (BaseTA == 0x16 && (!A0Nop || !A1Nop)) {
      ++ItA;
      continue;
    }

    MachineInstr *Slot0MI = A0Nop ? SlotsA[1] : SlotsA[0];
    MachineInstr *DropSlotA = A0Nop ? SlotsA[0] : SlotsA[1];
    MachineInstr *Slot1MI = SlotsA[2];
    MachineInstr *Slot2MI = SlotsB[2];

    const bool Slot1IsCondOrRet = isPredicatedDirectCondB1Branch(*Slot1MI) ||
                                  isPredicatedRetBranch(*Slot1MI);
    if (!Slot1IsCondOrRet || !isSafeMBBSlot2Branch(*Slot2MI)) {
      ++ItA;
      continue;
    }

    // Allow BundleB to hold <= 1 non-NOP pure UnitA op in Slot 0 or Slot 1
    // when BundleA has NOPs in both Slots 0 and 1, hoisting it into Slot 0 of
    // `.mbb` once side-exit deadness and DV legality are proven.
    const bool B0Nop = isNopSlotInstr(*SlotsB[0]);
    const bool B1Nop = isNopSlotInstr(*SlotsB[1]);
    if (!B0Nop && !B1Nop) {
      ++ItA;
      continue;
    }

    bool Slot0IsNop = A0Nop && A1Nop;
    bool HoistedFromB = false;
    MachineInstr *DropSlotB0 = SlotsB[0];
    MachineInstr *DropSlotB1 = SlotsB[1];

    if (!B0Nop || !B1Nop) {
      if (!Slot0IsNop) {
        ++ItA;
        continue;
      }
      MachineInstr *CandB = B0Nop ? SlotsB[1] : SlotsB[0];
      uint64_t TSB = CandB->getDesc().TSFlags;
      IA64::UnitKind UB = IA64::getUnitKind(TSB);
      unsigned OpcB = CandB->getOpcode();
      if (UB != IA64::UnitA || CandB->mayLoadOrStore() ||
          CandB->hasUnmodeledSideEffects() || CandB->getDesc().isTrap() ||
          CandB->isBranch() || CandB->isCall() || CandB->isReturn() ||
          CandB->isTerminator() || CandB->isInlineAsm() ||
          IA64::isPlaceFirst(TSB) || IA64::isPlaceLast(TSB) ||
          IA64::isPlaceSlot2(TSB) || OpcB == IA64::CHK_S_M ||
          OpcB == IA64::CHK_S_I || OpcB == IA64::CHK_S_FP) {
        ++ItA;
        continue;
      }

      // Every register defined by CandB must be non-reserved, untouched by
      // Slot1MI, and dead along every taken branch edge of Slot1MI.
      bool SafeToHoistB = true;
      bool HasAnyDef = false;
      for (const MachineOperand &MO : CandB->operands()) {
        if (MO.isRegMask()) {
          SafeToHoistB = false;
          break;
        }
        if (!MO.isReg() || !MO.isDef() || !MO.getReg().isPhysical())
          continue;
        MCRegister DefReg = MO.getReg().asMCReg();
        if (isConstantHardwiredReg(DefReg))
          continue;
        HasAnyDef = true;
        if (MRI.isReserved(DefReg) || Slot1MI->readsRegister(DefReg, TRI)) {
          SafeToHoistB = false;
          break;
        }
        if (Slot1MI->isReturn()) {
          // On a taken predicated br.ret, only non-callee-saved volatile GRs
          // (r14..r31) and stacked locals/outs (r32..r111) are dead on return.
          bool IsCalleeSaved = false;
          if (const MCPhysReg *CSRegs = TRI->getCalleeSavedRegs(&MF)) {
            for (const MCPhysReg *P = CSRegs; *P; ++P) {
              if (TRI->regsOverlap(*P, DefReg)) {
                IsCalleeSaved = true;
                break;
              }
            }
          }
          bool DeadOnRet =
              !IsCalleeSaved &&
              ((DefReg >= IA64::R14 && DefReg <= IA64::R31) ||
               (DefReg >= IA64::R32 && DefReg <= IA64::R111));
          if (!DeadOnRet) {
            SafeToHoistB = false;
            break;
          }
        }
        for (const MachineBasicBlock *SuccA : MBB_A.successors()) {
          if (SuccA == &MBB_B)
            continue;
          for (const auto &LI : SuccA->liveins()) {
            if (TRI->regsOverlap(LI.PhysReg, DefReg)) {
              SafeToHoistB = false;
              break;
            }
          }
          if (!SafeToHoistB)
            break;
        }
        if (!SafeToHoistB)
          break;
      }
      if (!SafeToHoistB || !HasAnyDef) {
        ++ItA;
        continue;
      }

      Slot0MI = CandB;
      Slot0IsNop = false;
      HoistedFromB = true;
      if (B0Nop)
        DropSlotB1 = SlotsA[1];
      else
        DropSlotB0 = SlotsA[1];
    }

    // Slot0MI must be either NOP_M or a single legal M/A slot-0 op.
    if (!Slot0IsNop && !HoistedFromB) {
      uint64_t TS0 = Slot0MI->getDesc().TSFlags;
      IA64::UnitKind U0 = IA64::getUnitKind(TS0);
      unsigned Opc0 = Slot0MI->getOpcode();
      if ((U0 != IA64::UnitM && U0 != IA64::UnitA) || IA64::isPlaceLast(TS0) ||
          IA64::isPlaceSlot2(TS0) || Slot0MI->isBranch() || Slot0MI->isCall() ||
          Slot0MI->isReturn() || Slot0MI->isTerminator() ||
          Opc0 == IA64::CHK_S_M || Opc0 == IA64::CHK_S_I ||
          Opc0 == IA64::CHK_S_FP) {
        ++ItA;
        continue;
      }
      // Conservatively ensure Slot0MI does not modify any register explicitly
      // read by Slot2MI (allow Slot0 to write call output/GP registers or
      // predicates from a compare since IA64MCChecker below verifies exact
      // architectural DV / 0-cycle bypass legality).
      bool ClobbersSlot2Use = false;
      for (const MachineOperand &MO : Slot2MI->operands()) {
        if (MO.isReg() && MO.readsReg() && MO.getReg().isPhysical() &&
            !TRI->isConstantPhysReg(MO.getReg()) &&
            !(MO.isImplicit() && Slot2MI->isCall()) &&
            !(Slot0MI->isCompare() &&
              IA64::PRRegClass.contains(MO.getReg())) &&
            Slot0MI->modifiesRegister(MO.getReg(), TRI)) {
          ClobbersSlot2Use = true;
          break;
        }
      }
      if (ClobbersSlot2Use) {
        ++ItA;
        continue;
      }
    }

    // On Poulson, fusing BundleA + BundleB removes 1 bundle (16 bytes), which
    // flips IP[4] parity for every subsequent bundle up to the next section
    // boundary or hard 32-byte alignment. Skip fusion if any affected bundle
    // uses `.mi;i` (0x02/0x03) to preserve the even-address `.mi;i` erratum.
    if (Limits.AvoidEvenMII) {
      bool WouldFlipMIIParity = false;
      for (auto MIIt = std::next(BundleB->getIterator()),
                MIEnd = MBB_B.instr_end();
           MIIt != MIEnd; ++MIIt) {
        if (MIIt->isBundle() && MIIt->getNumOperands() >= 1 &&
            MIIt->getOperand(0).isImm() &&
            (static_cast<uint8_t>(MIIt->getOperand(0).getImm()) & ~1U) ==
                0x02) {
          WouldFlipMIIParity = true;
          break;
        }
      }
      for (auto ScanIt = std::next(ItB); !WouldFlipMIIParity && ScanIt != MF.end();
           ++ScanIt) {
        if (ScanIt->isBeginSection() || ScanIt->isEHFuncletEntry() ||
            ScanIt->getSectionID() != MBB_B.getSectionID())
          break;
        if (ScanIt->getAlignment() >= Align(32) &&
            ScanIt->getMaxBytesForAlignment() == 0)
          break;
        for (const MachineInstr &ScanMI : *ScanIt) {
          if (ScanMI.isBundle() && ScanMI.getNumOperands() >= 1 &&
              ScanMI.getOperand(0).isImm() &&
              (static_cast<uint8_t>(ScanMI.getOperand(0).getImm()) & ~1U) ==
                  0x02) {
            WouldFlipMIIParity = true;
            break;
          }
        }
      }
      if (WouldFlipMIIParity) {
        ++ItA;
        continue;
      }
    }

    bool Slot2IsCall = Slot2MI->isCall() && !Slot2MI->isReturn();
    bool EraseEmptyB = !HasMoreInB;
    bool CallHasSuccARegMaskConflict = false;
    SmallVector<MCRegister, 8> SuccALiveInRegs;
    if (Slot2IsCall) {
      // Either keep non-empty MBB_B as the post-call return target, or erase a
      // noreturn empty MBB_B (the section-tail sentinel/relocator runs right
      // after fusion). In IA-64 hardware, Slot 2 `br.call` does NOT execute
      // when Slot 1 `(p) br.cond` / `(p) br.ret` is taken, so caller-saved
      // registers live-in to MBB_A's taken successor(s) are preserved along
      // the taken edge. Record any taken-successor live-in conflicting with
      // Slot2MI's path-insensitive RegMask/dead-defs so we can strip stale
      // post-bundler RegMask metadata cleanly for MachineVerifier.
      if (!HasMoreInB && !MBB_B.succ_empty()) {
        ++ItA;
        continue;
      }
      for (const MachineBasicBlock *SuccA : MBB_A.successors()) {
        if (SuccA == &MBB_B)
          continue;
        for (const auto &LI : SuccA->liveins()) {
          SuccALiveInRegs.push_back(LI.PhysReg);
          for (const MachineOperand &MO : Slot2MI->operands()) {
            if (MO.isRegMask() && MO.clobbersPhysReg(LI.PhysReg)) {
              CallHasSuccARegMaskConflict = true;
              break;
            }
          }
        }
      }
    } else if (HasMoreInB) {
      ++ItA;
      continue;
    }

    // Verify exact architectural DV legality of the entire open instruction
    // group ending at BundleA plus Slot2MI via IA64MCChecker.
    IA64MCChecker Checker;
    SmallVector<std::string, 2> Diags;
    SmallVector<const MachineInstr *, 12> OpenGroupOps;
    bool OpenGroupSafe = true;
    for (auto PrevIt = BundleA->getIterator(); PrevIt != MBB_A.instr_begin();) {
      --PrevIt;
      if (!PrevIt->isBundle())
        continue;
      if (PrevIt->getNumOperands() < 1 || !PrevIt->getOperand(0).isImm()) {
        OpenGroupSafe = false;
        break;
      }
      uint8_t PrevT = static_cast<uint8_t>(PrevIt->getOperand(0).getImm());
      if ((PrevT & 1U) != 0)
        break;
      SmallVector<const MachineInstr *, 3> PrevSlots;
      for (auto SIt = std::next(PrevIt), SEnd = MBB_A.instr_end();
           SIt != SEnd && SIt->isInsideBundle(); ++SIt) {
        if (SIt->isDebugInstr() || SIt->isMetaInstruction() ||
            SIt->isPosition() || SIt->isCFIInstruction() ||
            SIt->isTransient())
          continue;
        if (SIt->isInlineAsm()) {
          OpenGroupSafe = false;
          break;
        }
        PrevSlots.push_back(&*SIt);
      }
      if (!OpenGroupSafe || PrevSlots.size() != 3) {
        OpenGroupSafe = false;
        break;
      }
      int MidStop = IA64::getTemplateInfo(PrevT).MidStopSlot;
      int StartSlot = (MidStop >= 0) ? (MidStop + 1) : 0;
      for (int S = 2; S >= StartSlot; --S) {
        if (!isNopSlotInstr(*PrevSlots[S]))
          OpenGroupOps.push_back(PrevSlots[S]);
      }
      if (MidStop >= 0)
        break;
    }
    if (!OpenGroupSafe) {
      ++ItA;
      continue;
    }
    for (const MachineInstr *PrevMI : llvm::reverse(OpenGroupOps)) {
      MCInst PrevMC;
      IA64MCInstLower::lowerToTempMCInst(*PrevMI, PrevMC);
      Checker.recordInstruction(PrevMC, *TII);
    }
    if (!Slot0IsNop) {
      MCInst MC0;
      IA64MCInstLower::lowerToTempMCInst(*Slot0MI, MC0);
      if (HoistedFromB && Checker.hasInstructionsInGroup() &&
          (Checker.checkInstruction(MC0, *TII, Diags) ||
           Checker.requiresStopAfterPrev())) {
        ++ItA;
        continue;
      }
      Checker.recordInstruction(MC0, *TII);
    }
    MCInst MC1;
    IA64MCInstLower::lowerToTempMCInst(*Slot1MI, MC1);
    if (Checker.checkInstruction(MC1, *TII, Diags)) {
      ++ItA;
      continue;
    }
    Checker.recordInstruction(MC1, *TII);

    MCInst MC2;
    IA64MCInstLower::lowerToTempMCInst(*Slot2MI, MC2);
    if (Checker.checkInstruction(MC2, *TII, Diags)) {
      ++ItA;
      continue;
    }

    // Unbundle BundleA and BundleB without losing any inner transparent meta.
    auto unbundleHdr = [](MachineBasicBlock &MBB, MachineInstr *Hdr) {
      SmallVector<MachineInstr *, 8> Members;
      for (auto It = std::next(Hdr->getIterator()), End = MBB.instr_end();
           It != End && It->isInsideBundle(); ++It)
        Members.push_back(&*It);
      for (MachineInstr *M : Members) {
        if (M->isBundledWithPred())
          M->unbundleFromPred();
        if (M->isBundledWithSucc())
          M->unbundleFromSucc();
      }
      Hdr->eraseFromParent();
    };

    unbundleHdr(MBB_A, BundleA);
    unbundleHdr(MBB_B, BundleB);

    // Clear kill flags on hoisted Slot0MI and both branches since Slot0MI
    // executes before Slot1MI and Slot2MI executes conditionally on !Slot1MI.
    if (HoistedFromB) {
      for (MachineOperand &MO : Slot0MI->operands()) {
        if (MO.isReg() && MO.isUse())
          MO.setIsKill(false);
      }
    }
    for (MachineOperand &MO : Slot1MI->operands()) {
      if (MO.isReg() && MO.isUse())
        MO.setIsKill(false);
    }
    for (MachineOperand &MO : Slot2MI->operands()) {
      if (MO.isReg() && MO.isUse())
        MO.setIsKill(false);
    }
    if (Slot2IsCall && !SuccALiveInRegs.empty()) {
      // Clear `dead` on any def of Slot2MI overlapping a taken-successor
      // live-in, and remove path-insensitive RegMask operands if they clobber
      // a register that remains live on Slot 1's taken branch edge (where
      // Slot 2 `br.call` never executes). IA64BundlerPass is the final pass
      // before AsmPrinter, which ignores RegMask metadata.
      for (MachineOperand &MO : Slot2MI->operands()) {
        if (MO.isReg() && MO.isDef() && MO.isDead() &&
            MO.getReg().isPhysical()) {
          for (MCRegister LiveR : SuccALiveInRegs) {
            if (TRI->regsOverlap(MO.getReg().asMCReg(), LiveR)) {
              MO.setIsDead(false);
              break;
            }
          }
        }
      }
      if (CallHasSuccARegMaskConflict) {
        for (int OpIdx = static_cast<int>(Slot2MI->getNumOperands()) - 1;
             OpIdx >= 0; --OpIdx) {
          if (Slot2MI->getOperand(OpIdx).isRegMask())
            Slot2MI->removeOperand(static_cast<unsigned>(OpIdx));
        }
      }
    }

    DropSlotA->eraseFromParent();
    DropSlotB0->eraseFromParent();
    DropSlotB1->eraseFromParent();

    // Place Slot0MI immediately before Slot1MI (splicing from MBB_B if hoisted,
    // or materializing NOP_M if Slot0 was a non-M NOP).
    if (HoistedFromB) {
      MBB_A.splice(Slot1MI->getIterator(), &MBB_B, Slot0MI->getIterator());
    } else if (Slot0IsNop && Slot0MI->getOpcode() != IA64::NOP_M) {
      MachineInstr *NewNop =
          BuildMI(MBB_A, Slot1MI->getIterator(), Slot0MI->getDebugLoc(),
                  TII->get(IA64::NOP_M))
              .addImm(0)
              .addReg(IA64::P0);
      Slot0MI->eraseFromParent();
      Slot0MI = NewNop;
    }

    MBB_A.splice(std::next(Slot1MI->getIterator()), &MBB_B,
                 Slot2MI->getIterator());

    finalizeIA64Bundle(MF, MBB_A, Slot0MI->getIterator(),
                       std::next(Slot2MI->getIterator()), 0x13,
                       TRI); // .mbb + EndStop

    if (!EraseEmptyB) {
      SmallVector<MachineBasicBlock::RegisterMaskPair, 4> ReservedLiveIns;
      for (const auto &LI : MBB_B.liveins()) {
        if (MRI.isReserved(LI.PhysReg))
          ReservedLiveIns.push_back(LI);
      }
      recomputeLiveIns(MBB_B);
      for (const auto &LI : ReservedLiveIns) {
        if (!MBB_B.isLiveIn(LI.PhysReg))
          MBB_B.addLiveIn(LI);
      }
    } else {
      // MBB_B has no remaining real bundles; merge its successors into MBB_A
      // and remove MBB_B cleanly.
      BranchProbability ProbAB = BranchProbability::getUnknown();
      if (MBB_A.hasSuccessorProbabilities()) {
        auto SIt = llvm::find(MBB_A.successors(), &MBB_B);
        if (SIt != MBB_A.succ_end())
          ProbAB = MBB_A.getSuccProbability(SIt);
      }
      MBB_A.removeSuccessor(&MBB_B);

      SmallVector<std::pair<MachineBasicBlock *, BranchProbability>, 4> BSuccs;
      for (auto SIt = MBB_B.succ_begin(), SEnd = MBB_B.succ_end(); SIt != SEnd;
           ++SIt) {
        BranchProbability PB = MBB_B.hasSuccessorProbabilities()
                                   ? MBB_B.getSuccProbability(SIt)
                                   : BranchProbability::getUnknown();
        BSuccs.emplace_back(*SIt, PB);
      }
      for (auto &[SuccB, PB] : BSuccs) {
        MBB_B.removeSuccessor(SuccB);
        if (!MBB_A.isSuccessor(SuccB)) {
          if (!ProbAB.isUnknown() && !PB.isUnknown())
            MBB_A.addSuccessor(SuccB, ProbAB * PB);
          else
            MBB_A.addSuccessorWithoutProb(SuccB);
        }
      }
      if (MBB_A.hasSuccessorProbabilities())
        MBB_A.normalizeSuccProbs();

      MBB_A.splice(MBB_A.end(), &MBB_B, MBB_B.begin(), MBB_B.end());
      MBB_B.eraseFromParent();
      CFGChanged = true;
    }

    Changed = true;
    ++ItA;
  }

  return Changed;
}

bool isUnconditionalBarrierSubInst(const MachineInstr &MI) {
  unsigned Opc = MI.getOpcode();
  if (Opc == IA64::CLEANUPRET || Opc == IA64::CATCHRET)
    return true;
  if (getQualPredIndex(MI) != 0)
    return false;
  return MI.isReturn() || isDirectB1BranchOpcode(Opc) ||
         (MI.isBarrier() && MI.isBranch());
}

bool isReturnSubInst(const MachineInstr &MI) {
  unsigned Opc = MI.getOpcode();
  if (Opc == IA64::CLEANUPRET || Opc == IA64::CATCHRET)
    return true;
  return MI.isReturn() && getQualPredIndex(MI) == 0;
}

bool bundleContainsCallMI(const MachineBasicBlock &MBB,
                          const MachineInstr &MI) {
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
}

const MachineInstr *findLastRealInstrInMBB(const MachineBasicBlock &MBB) {
  for (auto MII = MBB.rbegin(), MIE = MBB.rend(); MII != MIE; ++MII) {
    const MachineInstr &MI = *MII;
    if (MI.isMetaInstruction() || MI.isDebugInstr() || MI.isCFIInstruction() ||
        MI.isPosition() || MI.isImplicitDef() || MI.isKill() ||
        MI.isTransient())
      continue;
    return &MI;
  }
  return nullptr;
}

bool mbbEndsWithUnconditionalBarrier(const MachineBasicBlock &MBB) {
  const MachineInstr *Last = findLastRealInstrInMBB(MBB);
  if (!Last)
    return false;
  if (!Last->isBundle())
    return isUnconditionalBarrierSubInst(*Last);
  for (auto MII = std::next(Last->getIterator()), MIE = MBB.instr_end();
       MII != MIE && MII->isInsideBundle(); ++MII) {
    if (isUnconditionalBarrierSubInst(*MII))
      return true;
  }
  return false;
}

bool mbbEndsWithReturn(const MachineBasicBlock &MBB) {
  const MachineInstr *Last = findLastRealInstrInMBB(MBB);
  if (!Last)
    return false;
  if (!Last->isBundle())
    return isReturnSubInst(*Last);
  for (auto MII = std::next(Last->getIterator()), MIE = MBB.instr_end();
       MII != MIE && MII->isInsideBundle(); ++MII) {
    if (isReturnSubInst(*MII))
      return true;
  }
  return false;
}

bool mbbHasFlag(const MachineBasicBlock &MBB, MachineInstr::MIFlag Flag) {
  for (const MachineInstr &MI : MBB.instrs()) {
    if (MI.getFlag(Flag))
      return true;
  }
  return false;
}

/// Relocate a trailing non-fallthrough call block (such as a cold stack-check
/// failure block) before an earlier non-fallthrough block within the same hot
/// procedure region so `b0 = call_ip + 16` falls strictly inside `[Begin, End)`
/// per SCRA §11.4 without emitting a trailing `break.m 0` sentinel bundle.
bool relocateSectionTailCallMBB(MachineFunction &MF,
                                const DispersalLimits &Limits,
                                MachineFunction::iterator RegionBegin,
                                MachineFunction::iterator RegionEnd,
                                bool &CFGChanged) {
  if (!MF.getLandingPads().empty() || MF.hasEHFunclets() ||
      MF.getFunction().hasPersonalityFn())
    return false;
  if (RegionBegin->isEHFuncletEntry() ||
      (RegionBegin->isBeginSection() && !RegionBegin->isEntryBlock()))
    return false;
  if (std::distance(RegionBegin, RegionEnd) < 2)
    return false;

  auto TailIt = std::prev(RegionEnd);
  MachineBasicBlock &TailMBB = *TailIt;
  if (TailMBB.isEntryBlock() || TailMBB.isBeginSection() ||
      TailMBB.isEHFuncletEntry() || TailMBB.isEHPad() ||
      TailMBB.hasAddressTaken() || !TailMBB.succ_empty())
    return false;

  const MachineInstr *TailLast = findLastRealInstrInMBB(TailMBB);
  if (!TailLast || !bundleContainsCallMI(TailMBB, *TailLast))
    return false;

  // Reject TailMBB if it participates in prologue/epilogue unwind setup or
  // contains inline asm / EH labels, and count emitted bundles for Poulson
  // parity verification.
  unsigned TailBundles = 0;
  for (const MachineInstr &MI : TailMBB.instrs()) {
    if (MI.getFlag(MachineInstr::FrameSetup) ||
        MI.getFlag(MachineInstr::FrameDestroy) || MI.isInlineAsm() ||
        MI.isEHLabel())
      return false;
    if (MI.isBundle())
      ++TailBundles;
    else if (!MI.isInsideBundle() && !MI.isMetaInstruction() &&
             !MI.isDebugInstr() && !MI.isCFIInstruction() && !MI.isPosition() &&
             !MI.isImplicitDef() && !MI.isKill() && !MI.isTransient())
      ++TailBundles;
  }
  if (TailBundles == 0)
    return false;

  // Verify the layout predecessor of TailMBB cannot fall through into TailMBB.
  const MachineBasicBlock &PrevOfTail = *std::prev(TailIt);
  bool PrevOfTailCanFT = PrevOfTail.isSuccessor(&TailMBB) &&
                         !mbbEndsWithUnconditionalBarrier(PrevOfTail);
  if (PrevOfTailCanFT)
    return false;

  // Ensure the new final real bundle of [RegionBegin, TailIt) is not a call.
  bool FoundNewLast = false;
  for (auto MBBI = TailIt; MBBI != RegionBegin;) {
    --MBBI;
    if (const MachineInstr *Last = findLastRealInstrInMBB(*MBBI)) {
      if (bundleContainsCallMI(*MBBI, *Last))
        return false;
      FoundNewLast = true;
      break;
    }
  }
  if (!FoundNewLast)
    return false;

  // Never move TailMBB before or into the entry block or any FrameSetup block
  // so .prologue/.body and shrink-wrapped unwind region ordering stay intact.
  auto LastFrameSetupIt = RegionBegin;
  for (auto It = RegionBegin; It != TailIt; ++It) {
    if (mbbHasFlag(*It, MachineInstr::FrameSetup))
      LastFrameSetupIt = It;
  }

  // Search backward for a safe insertion anchor strictly after LastFrameSetupIt
  // whose layout predecessor cannot fall through into it.
  for (auto CandIt = std::prev(TailIt);
       CandIt != LastFrameSetupIt && CandIt != RegionBegin; --CandIt) {
    MachineBasicBlock &InsertMBB = *CandIt;
    const MachineBasicBlock &PrevMBB = *std::prev(CandIt);

    if (!TailMBB.sameSection(&InsertMBB) || InsertMBB.isBeginSection() ||
        InsertMBB.isEHFuncletEntry() || InsertMBB.isEHPad())
      continue;
    if (!findLastRealInstrInMBB(InsertMBB))
      continue;

    bool PrevNoFallThrough =
        mbbEndsWithUnconditionalBarrier(PrevMBB) ||
        (!PrevMBB.isSuccessor(&InsertMBB) && PrevMBB.succ_empty() &&
         findLastRealInstrInMBB(PrevMBB) != nullptr);
    if (!PrevNoFallThrough)
      continue;

    // If PrevMBB performed an epilogue FrameDestroy restore, it must close the
    // epilogue with a return so IA64AsmPrinter emits `.body ; .copy_state 1`.
    if (mbbHasFlag(PrevMBB, MachineInstr::FrameDestroy) &&
        !mbbEndsWithReturn(PrevMBB))
      continue;

    // On Poulson (`AvoidEvenMII`), shifting subsequent blocks by an odd number
    // of bundles (or inserting a 32-byte-aligned block) must not move any
    // `.mi;i` (0x02/0x03) bundle onto an even 16-byte address.
    if (Limits.AvoidEvenMII &&
        ((TailBundles & 1U) != 0 || TailMBB.getAlignment() >= Align(32))) {
      bool ParityHazard = false;
      for (auto PIt = CandIt; PIt != TailIt; ++PIt) {
        if (PIt->getAlignment() >= Align(32) &&
            PIt->getMaxBytesForAlignment() == 0)
          break;
        for (const MachineInstr &MI : *PIt) {
          if (MI.isBundle() && MI.getNumOperands() >= 1 &&
              MI.getOperand(0).isImm() &&
              ((static_cast<uint8_t>(MI.getOperand(0).getImm()) & ~1U) ==
               0x02)) {
            ParityHazard = true;
            break;
          }
        }
        if (ParityHazard)
          break;
      }
      if (ParityHazard)
        continue;
    }

    bool WasEndSection = TailMBB.isEndSection();
    TailMBB.moveBefore(&InsertMBB);
    if (WasEndSection) {
      TailMBB.setIsEndSection(false);
      std::prev(RegionEnd)->setIsEndSection(true);
    }
    CFGChanged = true;
    return true;
  }

  return false;
}

} // end anonymous namespace

static bool runIA64BundlerPass(MachineFunction &MF, bool *OutCFGChanged = nullptr) {
  const IA64Subtarget &STI = MF.getSubtarget<IA64Subtarget>();
  const IA64InstrInfo *TII = STI.getInstrInfo();
  const TargetRegisterInfo *TRI = STI.getRegisterInfo();
  const bool OptSize = MF.getFunction().hasOptSize();
  const DispersalLimits Limits = getDispersalLimits(STI, OptSize);
  bool Changed = false;
  bool CFGChanged = false;

  // Track exact IP[4] bundle address parity across MBBs so Poulson's
  // even-address 0x02/0x03 (`.mi;i`) erratum guard stays exact even across
  // unaligned basic blocks, aligned loops, prefix data, and inline assembly.
  const Function &F = MF.getFunction();
  const Align FuncAlign =
      std::max(MF.getAlignment(), MF.getPreferredAlignment());
  const bool HasEntryPrefix =
      F.hasPrefixData() || F.getMetadata(LLVMContext::MD_kcfi_type) ||
      F.getMetadata(LLVMContext::MD_func_sanitize) ||
      F.getFnAttributeAsParsedInteger("patchable-function-prefix") != 0;
  bool ParityKnown = (FuncAlign >= Align(32)) && !HasEntryPrefix;
  unsigned BundleAddrParity = 0;

  for (MachineBasicBlock &MBB : MF) {
    const bool PreAlignParityKnown = ParityKnown;
    const unsigned PreAlignParity = BundleAddrParity;
    bool Applied32BAlign = false;
    if (&MBB != &MF.front()) {
      const Align MBBAlign = MBB.getAlignment();
      if (MBB.isBeginSection() || MBB.isEHFuncletEntry()) {
        ParityKnown =
            (MBBAlign >= Align(32) && MBB.getMaxBytesForAlignment() == 0);
        BundleAddrParity = 0;
      } else if (MBBAlign >= Align(32)) {
        if (MBB.getMaxBytesForAlignment() == 0) {
          BundleAddrParity = 0;
          ParityKnown = true;
          Applied32BAlign = true;
        } else {
          ParityKnown = false;
        }
      }
    }

    SmallVector<PendingInst, 16> Pending;
    SmallVector<PendingMeta, 8> PendingMetas;
    IA64MCChecker GroupChecker;
    bool AtGroupStart = true;
    bool SeenFrameSetupInMBB = false;
    bool PendingHasFrameSetup = false;
    unsigned StopsSinceLastFrameSetup = 0;
    DispersalState Cycle;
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
                        AtGroupStart, Cycle, BundleAddrParity, ParityKnown,
                        LastBundleHeader, NeedStopBeforeBarrier);
          PendingHasFrameSetup = false;
          StopsSinceLastFrameSetup = 0;
          Changed = true;
        } else if (NeedStopBeforeBarrier) {
          forceStopOnLastBundle(LastBundleHeader, AtGroupStart, Cycle, Changed);
        }
        if (MI.isInlineAsm()) {
          ParityKnown = false;
          LastBundleHeader = nullptr;
          AtGroupStart = true;
          Cycle.reset();
          GroupChecker.resetAll();
        } else if (MI.isBundle()) {
          BundleAddrParity ^= 1U;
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
                        AtGroupStart, Cycle, BundleAddrParity, ParityKnown,
                        LastBundleHeader, /*ForceEndStop=*/true);
          PendingHasFrameSetup = false;
          StopsSinceLastFrameSetup = 0;
          Changed = true;
        } else {
          forceStopOnLastBundle(LastBundleHeader, AtGroupStart, Cycle, Changed);
        }
        if (MI.getOpcode() == IA64::CLEANUPRET) {
          BundleAddrParity ^= 1U;
        } else if (MI.getOpcode() != IA64::CATCHRET) {
          ParityKnown = false;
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
                      AtGroupStart, Cycle, BundleAddrParity, ParityKnown,
                      LastBundleHeader, /*ForceEndStop=*/false);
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
      // conditional branch to co-issue with an immediately following B-unit
      // branch (`br.cond`, `br.uncond`, `br.ret`, `br.call`, `br.tail`) in
      // `.mbb` ONLY when IA64MCChecker confirms zero DVs and no unwind/frame
      // hazard exists.
      bool StopAfterCur = PI.MustBeLast || PI.MustBeSlot2 || MI.isCall() ||
                          (MI.isReturn() && !isPredicatedRetBranch(MI)) ||
                          MI.isIndirectBranch();
      if (!StopAfterCur && (MI.isBranch() || isPredicatedRetBranch(MI))) {
        bool CanPairMultiWay = false;
        if (Limits.Arch != MicroArch::Merced &&
            (isPredicatedDirectCondB1Branch(MI) || isPredicatedRetBranch(MI))) {
          if (MachineInstr *NextMI = peekNextRealInstr(It, End)) {
            bool OpenGroupHasSpRestore = false;
            for (auto RI = Pending.rbegin(), RE = Pending.rend(); RI != RE;
                 ++RI) {
              if (RI->StopAfter)
                break;
              if (RI->IsEpilogueSpRestore) {
                OpenGroupHasSpRestore = true;
                break;
              }
            }
            if (isSafeMBBSlot2Branch(*NextMI) &&
                !IA64::isPlaceLast(NextMI->getDesc().TSFlags) &&
                !IA64::isPlaceSlot2(NextMI->getDesc().TSFlags) &&
                !(OpenGroupHasSpRestore &&
                  (MI.isReturn() || NextMI->isReturn() || NextMI->isCall()))) {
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
      PI.OrigIdx = static_cast<unsigned>(Pending.size());
      Pending.push_back(PI);
    }

    if (!Pending.empty()) {
      // Always close the final bundle of every MBB with a stop bit.
      emitPackedRun(MF, MBB, TII, TRI, Limits, Pending, PendingMetas,
                    AtGroupStart, Cycle, BundleAddrParity, ParityKnown,
                    LastBundleHeader, /*ForceEndStop=*/true);
      Changed = true;
    } else {
      forceStopOnLastBundle(LastBundleHeader, AtGroupStart, Cycle, Changed);
    }

    // Downgrade 32-byte loop alignment to 16-byte bundle alignment when Bundle
    // 0 already ends Cycle 0 (either via an end-of-bundle stop or a mid-bundle
    // stop): a 32-byte fetch line yields zero extra Cycle 0 issue width, so a
    // 3-NOP alignment padding bundle is pure waste. On Poulson, keep 32-byte
    // alignment if any bundle in MBB relied on assumed even parity for `.mi;i`.
    if (MBB.getAlignment() >= Align(32) && !MBB.isEntryBlock() &&
        !MBB.isBeginSection() && !MBB.isEHFuncletEntry() &&
        !MBB.hasAddressTaken()) {
      bool Cycle0EndsInBundle0 = false;
      bool HasMidStopMII = false;
      bool SawFirstBundle = false;
      for (const MachineInstr &MI : MBB) {
        if (isTransparentMeta(MI) || MI.isPosition())
          continue;
        if (!MI.isBundle() || MI.getNumOperands() < 1 ||
            !MI.getOperand(0).isImm()) {
          if (!SawFirstBundle)
            break;
          continue;
        }
        uint8_t T = static_cast<uint8_t>(MI.getOperand(0).getImm());
        if (!SawFirstBundle) {
          SawFirstBundle = true;
          Cycle0EndsInBundle0 =
              ((T & 1U) != 0) || (IA64::getTemplateInfo(T).MidStopSlot >= 0);
          if (!Cycle0EndsInBundle0)
            break;
        }
        if ((T & ~1U) == 0x02)
          HasMidStopMII = true;
      }
      bool ParityChangeSafe =
          !Limits.AvoidEvenMII || !Applied32BAlign ||
          (PreAlignParityKnown && PreAlignParity == 0) || !HasMidStopMII;
      if (Cycle0EndsInBundle0 && ParityChangeSafe) {
        MBB.setAlignment(Align(16));
        if (Applied32BAlign && ParityKnown) {
          ParityKnown = PreAlignParityKnown;
          BundleAddrParity = (PreAlignParity ^ BundleAddrParity) & 1U;
        } else if (Applied32BAlign) {
          ParityKnown = false;
        }
        Changed = true;
      }
    }
  }

  // Fuse safe fallthrough `(p) br.cond` + bare `br.{cond,uncond,call,ret,tail}`
  // pairs across adjacent single-predecessor MBBs into a single `.mbb` bundle.
  Changed |=
      fuseFallthroughBranchesToMBB(MF, TII, TRI, Limits, CFGChanged);

  // Per Intel SDM Vol. 3 (`br.call`/`brl.call` sets b0 = bundle_ip + 16) and
  // SCRA §11.4 (unwind lookup requires Begin <= b0 < End), first attempt to
  // relocate a trailing non-fallthrough call block before an earlier barrier
  // block in the same hot region; otherwise emit a trailing 16-byte sentinel
  // bundle whenever a procedure or WinEH funclet's final emitted bundle
  // contains a call instruction.
  for (auto RegionBegin = MF.begin(), MFEnd = MF.end(); RegionBegin != MFEnd;) {
    auto RegionEnd = std::next(RegionBegin);
    while (RegionEnd != MFEnd && !RegionEnd->isEHFuncletEntry() &&
           !RegionEnd->isBeginSection())
      ++RegionEnd;

    bool LastIsCall = false;
    bool FoundAny = false;
    for (auto MBBI = RegionEnd; MBBI != RegionBegin && !FoundAny;) {
      --MBBI;
      if (const MachineInstr *Last = findLastRealInstrInMBB(*MBBI)) {
        FoundAny = true;
        LastIsCall = bundleContainsCallMI(*MBBI, *Last);
      }
    }

    if (LastIsCall && relocateSectionTailCallMBB(MF, Limits, RegionBegin,
                                                 RegionEnd, CFGChanged)) {
      LastIsCall = false;
      Changed = true;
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
      finalizeIA64Bundle(MF, TailMBB, B0->getIterator(),
                         std::next(B2->getIterator()), 0x09, TRI);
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

  if (OutCFGChanged)
    *OutCFGChanged = CFGChanged;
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
  bool CFGChanged = false;
  if (!runIA64BundlerPass(MF, &CFGChanged))
    return PreservedAnalyses::all();
  if (CFGChanged)
    return PreservedAnalyses::none();
  auto PA = getMachineFunctionPassPreservedAnalyses();
  PA.preserveSet<CFGAnalyses>();
  return PA;
}
