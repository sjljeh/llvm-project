//===-- IA64MCChecker.cpp - IA-64 Dependency Violation Checker ------------===//
//
// Part of the LLVM Project, under the Apache License v2.0 with LLVM Exceptions.
// See https://llvm.org/LICENSE.txt for license information.
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
//
//===----------------------------------------------------------------------===//
//
// Clean-room architectural Dependency Violation (DV) checker for the Intel
// Itanium (IA-64) architecture (Intel Itanium Architecture SDM, Vol. 3, Ch. 5).
//
//===----------------------------------------------------------------------===//

#include "IA64MCChecker.h"
#include "IA64BaseInfo.h"
#include "IA64MCTargetDesc.h"
#include "llvm/ADT/STLExtras.h"
#include "llvm/MC/MCInst.h"
#include "llvm/MC/MCInstrDesc.h"
#include "llvm/MC/MCInstrInfo.h"
#include "llvm/MC/MCRegister.h"
#include "llvm/Support/raw_ostream.h"

using namespace llvm;

namespace {

// Register bank index extraction helpers (returns -1 if not in bank).
int getGRIndex(MCRegister Reg) {
  if (Reg >= IA64::R0 && Reg <= IA64::R127)
    return static_cast<int>(Reg - IA64::R0);
  return -1;
}

int getFRIndex(MCRegister Reg) {
  if (Reg >= IA64::F0 && Reg <= IA64::F127)
    return static_cast<int>(Reg - IA64::F0);
  return -1;
}

int getPRIndex(MCRegister Reg) {
  if (Reg >= IA64::P0 && Reg <= IA64::P63)
    return static_cast<int>(Reg - IA64::P0);
  return -1;
}

int getBRIndex(MCRegister Reg) {
  if (Reg >= IA64::B0 && Reg <= IA64::B7)
    return static_cast<int>(Reg - IA64::B0);
  return -1;
}

int getARIndex(MCRegister Reg) {
  if (Reg >= IA64::AR0 && Reg <= IA64::AR127)
    return static_cast<int>(Reg - IA64::AR0);
  return -1;
}

int getCRIndex(MCRegister Reg) {
  if (Reg >= IA64::CR0 && Reg <= IA64::CR127)
    return static_cast<int>(Reg - IA64::CR0);
  return -1;
}

bool isModSchedBranchOpc(unsigned Opc) {
  switch (Opc) {
  case IA64::BR_CTOP_SPTK_FEW:
  case IA64::BR_CTOP_SPTK_FEW_CLR:
  case IA64::BR_CTOP_SPTK_MANY:
  case IA64::BR_CTOP_SPTK_MANY_CLR:
  case IA64::BR_CTOP_SPNT_FEW:
  case IA64::BR_CTOP_SPNT_FEW_CLR:
  case IA64::BR_CTOP_SPNT_MANY:
  case IA64::BR_CTOP_SPNT_MANY_CLR:
  case IA64::BR_CTOP_DPTK_FEW:
  case IA64::BR_CTOP_DPTK_FEW_CLR:
  case IA64::BR_CTOP_DPTK_MANY:
  case IA64::BR_CTOP_DPTK_MANY_CLR:
  case IA64::BR_CTOP_DPNT_FEW:
  case IA64::BR_CTOP_DPNT_FEW_CLR:
  case IA64::BR_CTOP_DPNT_MANY:
  case IA64::BR_CTOP_DPNT_MANY_CLR:
  case IA64::BR_CEXIT_SPTK_FEW:
  case IA64::BR_CEXIT_SPTK_FEW_CLR:
  case IA64::BR_CEXIT_SPTK_MANY:
  case IA64::BR_CEXIT_SPTK_MANY_CLR:
  case IA64::BR_CEXIT_SPNT_FEW:
  case IA64::BR_CEXIT_SPNT_FEW_CLR:
  case IA64::BR_CEXIT_SPNT_MANY:
  case IA64::BR_CEXIT_SPNT_MANY_CLR:
  case IA64::BR_CEXIT_DPTK_FEW:
  case IA64::BR_CEXIT_DPTK_FEW_CLR:
  case IA64::BR_CEXIT_DPTK_MANY:
  case IA64::BR_CEXIT_DPTK_MANY_CLR:
  case IA64::BR_CEXIT_DPNT_FEW:
  case IA64::BR_CEXIT_DPNT_FEW_CLR:
  case IA64::BR_CEXIT_DPNT_MANY:
  case IA64::BR_CEXIT_DPNT_MANY_CLR:
  case IA64::BR_WTOP_SPTK_FEW:
  case IA64::BR_WTOP_SPTK_FEW_CLR:
  case IA64::BR_WTOP_SPTK_MANY:
  case IA64::BR_WTOP_SPTK_MANY_CLR:
  case IA64::BR_WTOP_SPNT_FEW:
  case IA64::BR_WTOP_SPNT_FEW_CLR:
  case IA64::BR_WTOP_SPNT_MANY:
  case IA64::BR_WTOP_SPNT_MANY_CLR:
  case IA64::BR_WTOP_DPTK_FEW:
  case IA64::BR_WTOP_DPTK_FEW_CLR:
  case IA64::BR_WTOP_DPTK_MANY:
  case IA64::BR_WTOP_DPTK_MANY_CLR:
  case IA64::BR_WTOP_DPNT_FEW:
  case IA64::BR_WTOP_DPNT_FEW_CLR:
  case IA64::BR_WTOP_DPNT_MANY:
  case IA64::BR_WTOP_DPNT_MANY_CLR:
  case IA64::BR_WEXIT_SPTK_FEW:
  case IA64::BR_WEXIT_SPTK_FEW_CLR:
  case IA64::BR_WEXIT_SPTK_MANY:
  case IA64::BR_WEXIT_SPTK_MANY_CLR:
  case IA64::BR_WEXIT_SPNT_FEW:
  case IA64::BR_WEXIT_SPNT_FEW_CLR:
  case IA64::BR_WEXIT_SPNT_MANY:
  case IA64::BR_WEXIT_SPNT_MANY_CLR:
  case IA64::BR_WEXIT_DPTK_FEW:
  case IA64::BR_WEXIT_DPTK_FEW_CLR:
  case IA64::BR_WEXIT_DPTK_MANY:
  case IA64::BR_WEXIT_DPTK_MANY_CLR:
  case IA64::BR_WEXIT_DPNT_FEW:
  case IA64::BR_WEXIT_DPNT_FEW_CLR:
  case IA64::BR_WEXIT_DPNT_MANY:
  case IA64::BR_WEXIT_DPNT_MANY_CLR:
    return true;
  default:
    return false;
  }
}

bool isCountedBranchOpc(unsigned Opc) {
  switch (Opc) {
  case IA64::BR_CLOOP_SPTK_FEW:
  case IA64::BR_CLOOP_SPTK_FEW_CLR:
  case IA64::BR_CLOOP_SPTK_MANY:
  case IA64::BR_CLOOP_SPTK_MANY_CLR:
  case IA64::BR_CLOOP_SPNT_FEW:
  case IA64::BR_CLOOP_SPNT_FEW_CLR:
  case IA64::BR_CLOOP_SPNT_MANY:
  case IA64::BR_CLOOP_SPNT_MANY_CLR:
  case IA64::BR_CLOOP_DPTK_FEW:
  case IA64::BR_CLOOP_DPTK_FEW_CLR:
  case IA64::BR_CLOOP_DPTK_MANY:
  case IA64::BR_CLOOP_DPTK_MANY_CLR:
  case IA64::BR_CLOOP_DPNT_FEW:
  case IA64::BR_CLOOP_DPNT_FEW_CLR:
  case IA64::BR_CLOOP_DPNT_MANY:
  case IA64::BR_CLOOP_DPNT_MANY_CLR:
    return true;
  default:
    return false;
  }
}

bool isCTopOrCExitOpc(unsigned Opc) {
  switch (Opc) {
  case IA64::BR_CTOP_SPTK_FEW:
  case IA64::BR_CTOP_SPTK_FEW_CLR:
  case IA64::BR_CTOP_SPTK_MANY:
  case IA64::BR_CTOP_SPTK_MANY_CLR:
  case IA64::BR_CTOP_SPNT_FEW:
  case IA64::BR_CTOP_SPNT_FEW_CLR:
  case IA64::BR_CTOP_SPNT_MANY:
  case IA64::BR_CTOP_SPNT_MANY_CLR:
  case IA64::BR_CTOP_DPTK_FEW:
  case IA64::BR_CTOP_DPTK_FEW_CLR:
  case IA64::BR_CTOP_DPTK_MANY:
  case IA64::BR_CTOP_DPTK_MANY_CLR:
  case IA64::BR_CTOP_DPNT_FEW:
  case IA64::BR_CTOP_DPNT_FEW_CLR:
  case IA64::BR_CTOP_DPNT_MANY:
  case IA64::BR_CTOP_DPNT_MANY_CLR:
  case IA64::BR_CEXIT_SPTK_FEW:
  case IA64::BR_CEXIT_SPTK_FEW_CLR:
  case IA64::BR_CEXIT_SPTK_MANY:
  case IA64::BR_CEXIT_SPTK_MANY_CLR:
  case IA64::BR_CEXIT_SPNT_FEW:
  case IA64::BR_CEXIT_SPNT_FEW_CLR:
  case IA64::BR_CEXIT_SPNT_MANY:
  case IA64::BR_CEXIT_SPNT_MANY_CLR:
  case IA64::BR_CEXIT_DPTK_FEW:
  case IA64::BR_CEXIT_DPTK_FEW_CLR:
  case IA64::BR_CEXIT_DPTK_MANY:
  case IA64::BR_CEXIT_DPTK_MANY_CLR:
  case IA64::BR_CEXIT_DPNT_FEW:
  case IA64::BR_CEXIT_DPNT_FEW_CLR:
  case IA64::BR_CEXIT_DPNT_MANY:
  case IA64::BR_CEXIT_DPNT_MANY_CLR:
    return true;
  default:
    return false;
  }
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

bool isFrcpaOrFrsqrtaOpc(unsigned Opc) {
  switch (Opc) {
  case IA64::FRCPA_S0:
  case IA64::FRCPA_S1:
  case IA64::FRCPA_S2:
  case IA64::FRCPA_S3:
  case IA64::FRSQRTA_S0:
  case IA64::FRSQRTA_S1:
  case IA64::FRSQRTA_S2:
  case IA64::FRSQRTA_S3:
  case IA64::FPRCPA_S0:
  case IA64::FPRCPA_S1:
  case IA64::FPRCPA_S2:
  case IA64::FPRCPA_S3:
  case IA64::FPRSQRTA_S0:
  case IA64::FPRSQRTA_S1:
  case IA64::FPRSQRTA_S2:
  case IA64::FPRSQRTA_S3:
    return true;
  default:
    return false;
  }
}

bool isFPPredWriterOpc(unsigned Opc, const MCInstrDesc &Desc) {
  if (isFrcpaOrFrsqrtaOpc(Opc))
    return true;
  return IA64::isFP(Desc.TSFlags) && Desc.isCompare();
}

bool isUncondPredWriterOpc(unsigned Opc, const MCInstrDesc &Desc) {
  if (IA64::isUncondPredWriter(Desc.TSFlags))
    return true;
  if (isFrcpaOrFrsqrtaOpc(Opc))
    return true;
  switch (Opc) {
  case IA64::FCMP_EQ_UNC_S0:
  case IA64::FCMP_EQ_UNC_S1:
  case IA64::FCMP_EQ_UNC_S2:
  case IA64::FCMP_EQ_UNC_S3:
  case IA64::FCMP_LT_UNC_S0:
  case IA64::FCMP_LT_UNC_S1:
  case IA64::FCMP_LT_UNC_S2:
  case IA64::FCMP_LT_UNC_S3:
  case IA64::FCMP_LE_UNC_S0:
  case IA64::FCMP_LE_UNC_S1:
  case IA64::FCMP_LE_UNC_S2:
  case IA64::FCMP_LE_UNC_S3:
  case IA64::FCMP_UNORD_UNC_S0:
  case IA64::FCMP_UNORD_UNC_S1:
  case IA64::FCMP_UNORD_UNC_S2:
  case IA64::FCMP_UNORD_UNC_S3:
  case IA64::FCLASS_M_UNC:
    return true;
  default:
    return false;
  }
}

/// Return the parallel combiner polarity for predicate output operands (p1, p2)
/// of an integer compare / test instruction.
std::pair<IA64MCChecker::PredWriteKind, IA64MCChecker::PredWriteKind>
getParallelPredKinds(unsigned Opc) {
  using PWK = IA64MCChecker::PredWriteKind;
  switch (Opc) {
  // Parallel AND writers: both p1 and p2 are AND combiners.
  case IA64::CMP_EQ_AND:
  case IA64::CMP_NE_AND:
  case IA64::CMP_GT_AND_Z:
  case IA64::CMP_LE_AND_Z:
  case IA64::CMP_GE_AND_Z:
  case IA64::CMP_LT_AND_Z:
  case IA64::CMP_EQ_AND_IMM:
  case IA64::CMP_NE_AND_IMM:
  case IA64::CMP4_EQ_AND:
  case IA64::CMP4_NE_AND:
  case IA64::CMP4_GT_AND_Z:
  case IA64::CMP4_LE_AND_Z:
  case IA64::CMP4_GE_AND_Z:
  case IA64::CMP4_LT_AND_Z:
  case IA64::CMP4_EQ_AND_IMM:
  case IA64::CMP4_NE_AND_IMM:
  case IA64::TBIT_Z_AND:
  case IA64::TBIT_NZ_AND:
  case IA64::TNAT_Z_AND:
  case IA64::TNAT_NZ_AND:
  case IA64::TF_Z_AND:
  case IA64::TF_NZ_AND:
    return {PWK::And, PWK::And};

  // Parallel OR writers: both p1 and p2 are OR combiners.
  case IA64::CMP_EQ_OR:
  case IA64::CMP_NE_OR:
  case IA64::CMP_GT_OR_Z:
  case IA64::CMP_LE_OR_Z:
  case IA64::CMP_GE_OR_Z:
  case IA64::CMP_LT_OR_Z:
  case IA64::CMP_EQ_OR_IMM:
  case IA64::CMP_NE_OR_IMM:
  case IA64::CMP4_EQ_OR:
  case IA64::CMP4_NE_OR:
  case IA64::CMP4_GT_OR_Z:
  case IA64::CMP4_LE_OR_Z:
  case IA64::CMP4_GE_OR_Z:
  case IA64::CMP4_LT_OR_Z:
  case IA64::CMP4_EQ_OR_IMM:
  case IA64::CMP4_NE_OR_IMM:
  case IA64::TBIT_Z_OR:
  case IA64::TBIT_NZ_OR:
  case IA64::TNAT_Z_OR:
  case IA64::TNAT_NZ_OR:
  case IA64::TF_Z_OR:
  case IA64::TF_NZ_OR:
    return {PWK::Or, PWK::Or};

  // Mixed .or.andcm writers: p1 is OR combiner, p2 is AND combiner!
  case IA64::CMP_EQ_OR_ANDCM:
  case IA64::CMP_NE_OR_ANDCM:
  case IA64::CMP_GT_OR_ANDCM_Z:
  case IA64::CMP_LE_OR_ANDCM_Z:
  case IA64::CMP_GE_OR_ANDCM_Z:
  case IA64::CMP_LT_OR_ANDCM_Z:
  case IA64::CMP_EQ_OR_ANDCM_IMM:
  case IA64::CMP_NE_OR_ANDCM_IMM:
  case IA64::CMP4_EQ_OR_ANDCM:
  case IA64::CMP4_NE_OR_ANDCM:
  case IA64::CMP4_GT_OR_ANDCM_Z:
  case IA64::CMP4_LE_OR_ANDCM_Z:
  case IA64::CMP4_GE_OR_ANDCM_Z:
  case IA64::CMP4_LT_OR_ANDCM_Z:
  case IA64::CMP4_EQ_OR_ANDCM_IMM:
  case IA64::CMP4_NE_OR_ANDCM_IMM:
  case IA64::TBIT_Z_OR_ANDCM:
  case IA64::TBIT_NZ_OR_ANDCM:
  case IA64::TNAT_Z_OR_ANDCM:
  case IA64::TNAT_NZ_OR_ANDCM:
  case IA64::TF_Z_OR_ANDCM:
  case IA64::TF_NZ_OR_ANDCM:
    return {PWK::Or, PWK::And};

  default:
    return {PWK::Normal, PWK::Normal};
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

bool isLdfpOpc(unsigned Opc) {
  switch (Opc) {
  case IA64::LDFP8:
  case IA64::LDFP8_NT1:
  case IA64::LDFP8_NTA:
  case IA64::LDFP8_INC:
  case IA64::LDFP8_NT1_INC:
  case IA64::LDFP8_NTA_INC:
  case IA64::LDFPS:
  case IA64::LDFPS_NT1:
  case IA64::LDFPS_NTA:
  case IA64::LDFPS_INC:
  case IA64::LDFPS_NT1_INC:
  case IA64::LDFPS_NTA_INC:
  case IA64::LDFPD:
  case IA64::LDFPD_NT1:
  case IA64::LDFPD_NTA:
  case IA64::LDFPD_INC:
  case IA64::LDFPD_NT1_INC:
  case IA64::LDFPD_NTA_INC:
  case IA64::LDFP8_S:
  case IA64::LDFP8_S_NT1:
  case IA64::LDFP8_S_NTA:
  case IA64::LDFP8_S_INC:
  case IA64::LDFP8_S_NT1_INC:
  case IA64::LDFP8_S_NTA_INC:
  case IA64::LDFPS_S:
  case IA64::LDFPS_S_NT1:
  case IA64::LDFPS_S_NTA:
  case IA64::LDFPS_S_INC:
  case IA64::LDFPS_S_NT1_INC:
  case IA64::LDFPS_S_NTA_INC:
  case IA64::LDFPD_S:
  case IA64::LDFPD_S_NT1:
  case IA64::LDFPD_S_NTA:
  case IA64::LDFPD_S_INC:
  case IA64::LDFPD_S_NT1_INC:
  case IA64::LDFPD_S_NTA_INC:
  case IA64::LDFP8_A:
  case IA64::LDFP8_A_NT1:
  case IA64::LDFP8_A_NTA:
  case IA64::LDFP8_A_INC:
  case IA64::LDFP8_A_NT1_INC:
  case IA64::LDFP8_A_NTA_INC:
  case IA64::LDFPS_A:
  case IA64::LDFPS_A_NT1:
  case IA64::LDFPS_A_NTA:
  case IA64::LDFPS_A_INC:
  case IA64::LDFPS_A_NT1_INC:
  case IA64::LDFPS_A_NTA_INC:
  case IA64::LDFPD_A:
  case IA64::LDFPD_A_NT1:
  case IA64::LDFPD_A_NTA:
  case IA64::LDFPD_A_INC:
  case IA64::LDFPD_A_NT1_INC:
  case IA64::LDFPD_A_NTA_INC:
  case IA64::LDFP8_SA:
  case IA64::LDFP8_SA_NT1:
  case IA64::LDFP8_SA_NTA:
  case IA64::LDFP8_SA_INC:
  case IA64::LDFP8_SA_NT1_INC:
  case IA64::LDFP8_SA_NTA_INC:
  case IA64::LDFPS_SA:
  case IA64::LDFPS_SA_NT1:
  case IA64::LDFPS_SA_NTA:
  case IA64::LDFPS_SA_INC:
  case IA64::LDFPS_SA_NT1_INC:
  case IA64::LDFPS_SA_NTA_INC:
  case IA64::LDFPD_SA:
  case IA64::LDFPD_SA_NT1:
  case IA64::LDFPD_SA_NTA:
  case IA64::LDFPD_SA_INC:
  case IA64::LDFPD_SA_NT1_INC:
  case IA64::LDFPD_SA_NTA_INC:
  case IA64::LDFP8_C_CLR:
  case IA64::LDFP8_C_CLR_NT1:
  case IA64::LDFP8_C_CLR_NTA:
  case IA64::LDFP8_C_CLR_INC:
  case IA64::LDFP8_C_CLR_NT1_INC:
  case IA64::LDFP8_C_CLR_NTA_INC:
  case IA64::LDFPS_C_CLR:
  case IA64::LDFPS_C_CLR_NT1:
  case IA64::LDFPS_C_CLR_NTA:
  case IA64::LDFPS_C_CLR_INC:
  case IA64::LDFPS_C_CLR_NT1_INC:
  case IA64::LDFPS_C_CLR_NTA_INC:
  case IA64::LDFPD_C_CLR:
  case IA64::LDFPD_C_CLR_NT1:
  case IA64::LDFPD_C_CLR_NTA:
  case IA64::LDFPD_C_CLR_INC:
  case IA64::LDFPD_C_CLR_NT1_INC:
  case IA64::LDFPD_C_CLR_NTA_INC:
  case IA64::LDFP8_C_NC:
  case IA64::LDFP8_C_NC_NT1:
  case IA64::LDFP8_C_NC_NTA:
  case IA64::LDFP8_C_NC_INC:
  case IA64::LDFP8_C_NC_NT1_INC:
  case IA64::LDFP8_C_NC_NTA_INC:
  case IA64::LDFPS_C_NC:
  case IA64::LDFPS_C_NC_NT1:
  case IA64::LDFPS_C_NC_NTA:
  case IA64::LDFPS_C_NC_INC:
  case IA64::LDFPS_C_NC_NT1_INC:
  case IA64::LDFPS_C_NC_NTA_INC:
  case IA64::LDFPD_C_NC:
  case IA64::LDFPD_C_NC_NT1:
  case IA64::LDFPD_C_NC_NTA:
  case IA64::LDFPD_C_NC_INC:
  case IA64::LDFPD_C_NC_NT1_INC:
  case IA64::LDFPD_C_NC_NTA_INC:
    return true;
  default:
    return false;
  }
}

bool isFSetcOpc(unsigned Opc) {
  return Opc == IA64::FSETC_S0 || Opc == IA64::FSETC_S1 ||
         Opc == IA64::FSETC_S2 || Opc == IA64::FSETC_S3;
}

bool isFClrfOpc(unsigned Opc) {
  return Opc == IA64::FCLRF_S0 || Opc == IA64::FCLRF_S1 ||
         Opc == IA64::FCLRF_S2 || Opc == IA64::FCLRF_S3;
}

bool isFChkfOpc(unsigned Opc) {
  return Opc == IA64::FCHKF_S0 || Opc == IA64::FCHKF_S1 ||
         Opc == IA64::FCHKF_S2 || Opc == IA64::FCHKF_S3;
}

bool isFPArithFlagWriterOpc(unsigned Opc, const MCInstrDesc &Desc) {
  if (!IA64::isFP(Desc.TSFlags))
    return false;
  if (isFSetcOpc(Opc) || isFClrfOpc(Opc) || isFChkfOpc(Opc))
    return false;
  switch (Opc) {
  case IA64::NOP_F:
  case IA64::HINT_F:
  case IA64::BREAK_F:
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
  case IA64::FSELECT:
  case IA64::FSWAP:
  case IA64::FSWAP_NL:
  case IA64::FSWAP_NR:
  case IA64::FMIX_L:
  case IA64::FMIX_R:
  case IA64::FMIX_LR:
  case IA64::FSXT_L:
  case IA64::FSXT_R:
  case IA64::FPACK:
  case IA64::XMA_L:
  case IA64::XMA_H:
  case IA64::XMA_HU:
  case IA64::FCVT_XF:
  case IA64::FCLASS_M:
  case IA64::FCLASS_M_UNC:
    return false;
  default:
    return true;
  }
}

uint8_t getFPSRFieldMask(unsigned Opc, const MCInstrInfo &MCII) {
  StringRef Name = MCII.getName(Opc);
  if (Name.ends_with("_S0"))
    return 1U << 0;
  if (Name.ends_with("_S1"))
    return 1U << 1;
  if (Name.ends_with("_S2"))
    return 1U << 2;
  if (Name.ends_with("_S3"))
    return 1U << 3;
  return 0xFU;
}

bool isBranchPredReaderOpc(const MCInstrDesc &Desc) {
  uint64_t TS = Desc.TSFlags;
  if (!IA64::isPredicated(TS))
    return false;
  IA64::UnitKind U = IA64::getUnitKind(TS);
  if (U != IA64::UnitB && U != IA64::UnitX)
    return false;
  // Only actual branch/call/return instructions (pr-readers-br), excluding
  // nop.b, hint.b, break.b, etc.
  return Desc.isBranch() || Desc.isCall() || Desc.isReturn();
}

bool isNopOrHintOpc(unsigned Opc) {
  switch (Opc) {
  case IA64::NOP_M:
  case IA64::NOP_I:
  case IA64::NOP_F:
  case IA64::NOP_B:
  case IA64::NOP_X:
  case IA64::HINT_M:
  case IA64::HINT_I:
  case IA64::HINT_F:
  case IA64::HINT_B:
  case IA64::HINT_X:
    return true;
  default:
    return false;
  }
}

uint8_t extractQP(const MCInst &MI, const MCInstrDesc &Desc) {
  if (!IA64::isPredicated(Desc.TSFlags))
    return 0;
  unsigned NumOps = MI.getNumOperands();
  if (NumOps == 0)
    return 0;
  const MCOperand &LastOp = MI.getOperand(NumOps - 1);
  if (!LastOp.isReg())
    return 0;
  int Idx = getPRIndex(LastOp.getReg());
  return (Idx >= 0 && Idx < 64) ? static_cast<uint8_t>(Idx) : 0;
}

/// Summary of all architectural resources read and written by one MCInst.
struct InstAccesses {
  uint8_t QP = 0;
  bool IsUncond = false;
  bool IsBranchPredReader = false;
  bool IsIndirectBranch = false;
  bool IsCall = false;
  bool IsRet = false;
  bool IsModSchedBr = false;
  bool IsAlloc = false;
  bool IsCheckLoad = false;
  bool IsIntPredWriter = false;
  bool IsFPPredWriter = false;
  bool IsMovToBR = false;
  bool IsSrlzD = false;
  bool IsSrlzI = false;
  bool PlaceFirst = false;
  bool PlaceLast = false;

  SmallVector<unsigned, 4> GRReads;
  SmallVector<std::pair<unsigned, bool>, 2> GRWrites; // (reg, isCheckLoadData)
  SmallVector<unsigned, 4> FRReads;
  SmallVector<std::pair<unsigned, bool>, 2> FRWrites; // (reg, isCheckLoadData)
  SmallVector<unsigned, 4> PRReads;
  SmallVector<std::pair<unsigned, IA64MCChecker::PredWriteKind>, 4> PRWrites;
  SmallVector<unsigned, 2> BRReads;
  SmallVector<unsigned, 2> BRWrites;
  SmallVector<unsigned, 2> ARReads;
  SmallVector<unsigned, 2> ARWrites;
  SmallVector<unsigned, 2> CRReads;
  SmallVector<unsigned, 2> CRWrites;

  bool ReadsPSR = false;
  bool WritesPSR = false;
  bool ReadsPSRUM = false;
  bool WritesPSRUM = false;
  bool ReadsCFM = false;
  bool WritesCFM = false;
  bool ReadsRSE = false;
  bool WritesRSE = false;
  bool ReadsUNAT = false;
  bool WritesUNAT = false;
  bool IsSt8Spill = false;
  uint8_t ReadsFPSRCtrlMask = 0;  // 4-bit mask for sf0..sf3
  uint8_t WritesFPSRCtrlMask = 0; // 4-bit mask for sf0..sf3
  uint8_t ReadsFPSRFlagsMask = 0; // 4-bit mask for sf0..sf3
  uint8_t WritesFPSRFlagsMask = 0; // 4-bit mask for sf0..sf3
  bool IsFPArithFlags = false;
  bool IsGlobalPTC = false;

  // Serialization triggers and consumers.
  bool TriggersDataSrlz = false;
  bool TriggersInstrSrlz = false;
  bool ConsumesDataSrlz = false;
  bool ConsumesInstrSrlz = false;

  // Normal/.unc dual-predicate compare outputs for automatic mutex inference
  // and predicated .unc implication propagation (P == 1 => QP == 1).
  unsigned AutoMutexP1 = 0;
  unsigned AutoMutexP2 = 0;
  unsigned AutoImplyP1 = 0;
  unsigned AutoImplyP2 = 0;
};

void collectInstAccesses(const MCInst &MI, const MCInstrInfo &MCII,
                         InstAccesses &A) {
  unsigned Opc = MI.getOpcode();
  const MCInstrDesc &Desc = MCII.get(Opc);
  uint64_t TS = Desc.TSFlags;

  A.QP = extractQP(MI, Desc);
  A.IsUncond = isUncondPredWriterOpc(Opc, Desc);
  A.IsBranchPredReader = isBranchPredReaderOpc(Desc);
  A.IsIndirectBranch = Desc.isIndirectBranch() ||
                       (Desc.isReturn() && Opc != IA64::RFI);
  // Indirect call (BR_CALL_IND_*) also reads B2 indirectly.
  if (Desc.isCall() && IA64::getUnitKind(TS) == IA64::UnitB) {
    if (MI.getNumOperands() >= 2 && MI.getOperand(1).isReg() &&
        getBRIndex(MI.getOperand(1).getReg()) >= 0)
      A.IsIndirectBranch = true;
  }
  A.IsCall = Desc.isCall();
  A.IsRet = Desc.isReturn() && Opc != IA64::RFI;
  A.IsModSchedBr = isModSchedBranchOpc(Opc);
  A.IsAlloc = (Opc == IA64::ALLOC);
  A.IsCheckLoad = IA64::isCheckLoad(TS);
  A.IsFPPredWriter = isFPPredWriterOpc(Opc, Desc);
  // Only integer cmp/tbit/tnat/tf (pr-writers-int) bypass to branches
  // (RAW: NONE). mov pr / mov pr.rot -> branch requires ';;' (IMPLIEDF).
  A.IsIntPredWriter = (!A.IsFPPredWriter && Desc.isCompare());
  A.IsMovToBR = isMovToBROpc(Opc);
  A.IsSrlzD = (Opc == IA64::SRLZ_D);
  A.IsSrlzI = (Opc == IA64::SRLZ_I);
  A.PlaceFirst = IA64::isPlaceFirst(TS);
  A.PlaceLast = IA64::isPlaceLast(TS);

  // Pure NOPs and hints do not architecturally read their qualifying predicate
  // or any other registers.
  if (isNopOrHintOpc(Opc))
    return;

  // Qualifying predicate read (if non-zero); rotating PRs (p16..p63) read CFM.
  if (A.QP != 0) {
    A.PRReads.push_back(A.QP);
    if (A.QP >= 16)
      A.ReadsCFM = true;
  }

  unsigned NumDefs = Desc.getNumDefs();
  unsigned NumOps = MI.getNumOperands();
  unsigned EndUseOp =
      (IA64::isPredicated(TS) && NumOps > 0) ? (NumOps - 1) : NumOps;

  auto [P1Kind, P2Kind] = getParallelPredKinds(Opc);
  unsigned PRDefOrdinal = 0;

  // Explicit defs (operands 0 .. NumDefs - 1).
  for (unsigned i = 0; i < NumDefs && i < NumOps; ++i) {
    if (!MI.getOperand(i).isReg())
      continue;
    MCRegister Reg = MI.getOperand(i).getReg();
    if (int Idx = getGRIndex(Reg); Idx > 0) {
      // Check-load forwarding applies ONLY to loaded data dest (operand 0),
      // NOT to post-increment base register writeback ($r3_wb)!
      bool IsChkData = A.IsCheckLoad && (i == 0);
      A.GRWrites.emplace_back(static_cast<unsigned>(Idx), IsChkData);
      if (Idx >= 32)
        A.ReadsCFM = true;
    } else if (int Idx = getFRIndex(Reg); Idx >= 2) {
      bool IsChkData = A.IsCheckLoad && (i == 0 || (isLdfpOpc(Opc) && i == 1));
      A.FRWrites.emplace_back(static_cast<unsigned>(Idx), IsChkData);
      if (Idx >= 32)
        A.ReadsCFM = true;
    } else if (int Idx = getPRIndex(Reg); Idx >= 0) {
      auto Kind = (PRDefOrdinal == 0) ? P1Kind : P2Kind;
      ++PRDefOrdinal;
      if (Idx > 0) {
        A.PRWrites.emplace_back(static_cast<unsigned>(Idx), Kind);
        if (Idx >= 16)
          A.ReadsCFM = true;
      }
    } else if (int Idx = getBRIndex(Reg); Idx >= 0) {
      A.BRWrites.push_back(static_cast<unsigned>(Idx));
    } else if (int Idx = getARIndex(Reg); Idx >= 0) {
      A.ARWrites.push_back(static_cast<unsigned>(Idx));
    } else if (int Idx = getCRIndex(Reg); Idx >= 0) {
      A.CRWrites.push_back(static_cast<unsigned>(Idx));
    }
  }

  // Record automatic mutex relationship for dual-predicate compares ONLY when
  // unconditionally executed (qp == p0 or .unc); predicated non-.unc compares
  // preserve prior values when qp == 0 and do not guarantee mutual exclusion.
  if ((A.QP == 0 || A.IsUncond) && Desc.isCompare() &&
      P1Kind == IA64MCChecker::PredWriteKind::Normal && NumDefs >= 2 &&
      MI.getOperand(0).isReg() && MI.getOperand(1).isReg()) {
    int P1 = getPRIndex(MI.getOperand(0).getReg());
    int P2 = getPRIndex(MI.getOperand(1).getReg());
    if (P1 > 0 && P2 > 0 && P1 != P2) {
      A.AutoMutexP1 = static_cast<unsigned>(P1);
      A.AutoMutexP2 = static_cast<unsigned>(P2);
    }
    // For predicated .unc compares (qp != p0), either target can become 1 ONLY
    // when qp == 1, so p1 => qp and p2 => qp (provided qp itself is not
    // overwritten by this compare).
    if (A.IsUncond && A.QP != 0 &&
        static_cast<unsigned>(P1 > 0 ? P1 : 0) != A.QP &&
        static_cast<unsigned>(P2 > 0 ? P2 : 0) != A.QP) {
      if (P1 > 0)
        A.AutoImplyP1 = static_cast<unsigned>(P1);
      if (P2 > 0)
        A.AutoImplyP2 = static_cast<unsigned>(P2);
    }
  }

  // Explicit uses (operands NumDefs .. EndUseOp - 1).
  for (unsigned i = NumDefs; i < EndUseOp; ++i) {
    if (!MI.getOperand(i).isReg())
      continue;
    MCRegister Reg = MI.getOperand(i).getReg();
    if (int Idx = getGRIndex(Reg); Idx > 0) {
      A.GRReads.push_back(static_cast<unsigned>(Idx));
      if (Idx >= 32)
        A.ReadsCFM = true;
    } else if (int Idx = getFRIndex(Reg); Idx >= 2) {
      A.FRReads.push_back(static_cast<unsigned>(Idx));
      if (Idx >= 32)
        A.ReadsCFM = true;
    } else if (int Idx = getPRIndex(Reg); Idx > 0) {
      A.PRReads.push_back(static_cast<unsigned>(Idx));
      if (Idx >= 16)
        A.ReadsCFM = true;
    } else if (int Idx = getBRIndex(Reg); Idx >= 0) {
      A.BRReads.push_back(static_cast<unsigned>(Idx));
    } else if (int Idx = getARIndex(Reg); Idx >= 0) {
      A.ARReads.push_back(static_cast<unsigned>(Idx));
    } else if (int Idx = getCRIndex(Reg); Idx >= 0) {
      A.CRReads.push_back(static_cast<unsigned>(Idx));
    }
  }

  // Implicit TableGen defs/uses (e.g., AR32 for cmpxchg, AR25 for ld16/st16,
  // AR64 for alloc).
  for (MCPhysReg Reg : Desc.implicit_defs()) {
    if (int Idx = getARIndex(Reg); Idx >= 0)
      A.ARWrites.push_back(static_cast<unsigned>(Idx));
  }
  for (MCPhysReg Reg : Desc.implicit_uses()) {
    if (int Idx = getARIndex(Reg); Idx >= 0)
      A.ARReads.push_back(static_cast<unsigned>(Idx));
  }

  // Whole-PR moves.
  if (Opc == IA64::MOV_TO_PR) {
    uint64_t Mask = 0x1FFFFULL;
    if (MI.getNumOperands() >= 2 && MI.getOperand(1).isImm())
      Mask = static_cast<uint64_t>(MI.getOperand(1).getImm()) & 0x1FFFFULL;
    for (unsigned p = 1; p <= 15; ++p)
      if (Mask & (1ULL << p))
        A.PRWrites.emplace_back(p, IA64MCChecker::PredWriteKind::Normal);
    if (Mask & (1ULL << 16)) {
      A.ReadsCFM = true;
      for (unsigned p = 16; p <= 63; ++p)
        A.PRWrites.emplace_back(p, IA64MCChecker::PredWriteKind::Normal);
    }
  } else if (Opc == IA64::MOV_TO_PR_ROT) {
    A.ReadsCFM = true;
    for (unsigned p = 16; p <= 63; ++p)
      A.PRWrites.emplace_back(p, IA64MCChecker::PredWriteKind::Normal);
  } else if (Opc == IA64::MOV_FROM_PR) {
    A.ReadsCFM = true;
    for (unsigned p = 1; p <= 63; ++p)
      A.PRReads.push_back(p);
  }

  // AR.UNAT (st8.spill / ld8.fill / mov ar.unat).
  if (isSt8SpillOpc(Opc)) {
    A.WritesUNAT = true;
    A.IsSt8Spill = true;
  }
  if (isLd8FillOpc(Opc))
    A.ReadsUNAT = true;
  for (unsigned AR : A.ARWrites) {
    if (AR == 36)
      A.WritesUNAT = true;
    else if (AR == 40) {
      A.WritesFPSRCtrlMask = 0xFU;
      A.WritesFPSRFlagsMask = 0xFU;
    } else if (AR == 16 || AR == 17 || AR == 18 || AR == 19)
      A.WritesRSE = true;
  }
  for (unsigned AR : A.ARReads) {
    if (AR == 36)
      A.ReadsUNAT = true;
    else if (AR == 40) {
      A.ReadsFPSRCtrlMask = 0xFU;
      A.ReadsFPSRFlagsMask = 0xFU;
    } else if (AR == 16 || AR == 17 || AR == 18 || AR == 19)
      A.ReadsRSE = true;
  }

  // FPSR sub-fields per status field sf0..sf3 (controls vs sticky flags).
  if (isFSetcOpc(Opc))
    A.WritesFPSRCtrlMask |= getFPSRFieldMask(Opc, MCII);
  else if (isFClrfOpc(Opc))
    A.WritesFPSRFlagsMask |= getFPSRFieldMask(Opc, MCII);
  else if (isFChkfOpc(Opc))
    A.ReadsFPSRFlagsMask |= getFPSRFieldMask(Opc, MCII);
  else if (isFPArithFlagWriterOpc(Opc, Desc)) {
    uint8_t SFMask = getFPSRFieldMask(Opc, MCII);
    A.ReadsFPSRCtrlMask |= SFMask;
    A.WritesFPSRFlagsMask |= SFMask;
    A.IsFPArithFlags = true;
  }

  // Branch/call/return/loop AR & CFM & RSE interactions.
  if (A.IsCall) {
    A.ARWrites.push_back(64); // ar.pfs
    A.ARReads.push_back(66);  // ar.ec
    A.WritesCFM = true;
    A.WritesRSE = true;
  }
  if (A.IsRet) {
    A.ARReads.push_back(64);  // ar.pfs
    A.ARWrites.push_back(66); // ar.ec
    A.WritesCFM = true;
    A.WritesRSE = true;
  }
  if (isCountedBranchOpc(Opc)) {
    A.ARReads.push_back(65);  // ar.lc
    A.ARWrites.push_back(65); // ar.lc
  }
  if (A.IsModSchedBr) {
    if (isCTopOrCExitOpc(Opc)) {
      A.ARReads.push_back(65);
      A.ARWrites.push_back(65);
    }
    A.ARReads.push_back(66);  // ar.ec
    A.ARWrites.push_back(66); // ar.ec
    A.WritesCFM = true;
    // Modulo-scheduled branch overwrites PR63 during predicate rotation.
    A.PRWrites.emplace_back(63, IA64MCChecker::PredWriteKind::Normal);
  }
  if (A.IsAlloc) {
    A.WritesCFM = true;
    A.WritesRSE = true;
  }
  if (Opc == IA64::FLUSHRS || Opc == IA64::LOADRS || Opc == IA64::COVER) {
    A.WritesRSE = true;
    if (Opc == IA64::COVER)
      A.WritesCFM = true;
  }
  if (Opc == IA64::CLRRRB || Opc == IA64::CLRRRB_PR || Opc == IA64::RFI)
    A.WritesCFM = true;

  // PSR, CR, TLB & serialization tracking.
  if (Opc == IA64::MOV_TO_PSR_L || Opc == IA64::SSM || Opc == IA64::RSM) {
    A.WritesPSR = true;
    A.TriggersDataSrlz = true;
  } else if (Opc == IA64::MOV_TO_PSR_UM || Opc == IA64::SUM ||
             Opc == IA64::RUM) {
    A.WritesPSRUM = true;
  } else if (Opc == IA64::MOV_FROM_PSR) {
    A.ReadsPSR = true;
  } else if (Opc == IA64::MOV_FROM_PSR_UM) {
    A.ReadsPSRUM = true;
  }

  if (Opc == IA64::MOV_TO_CR && !A.CRWrites.empty()) {
    unsigned CR = A.CRWrites[0];
    if (CR == 2) // cr.iva requires instruction serialization
      A.TriggersInstrSrlz = true;
    else if (CR != 16 && CR != 19 && CR != 20 && CR != 21 && CR != 23 &&
             CR != 66) // ipsr/iip/ifa/itir/ifs/tpr only need implied stop
      A.TriggersDataSrlz = true;
  }
  if (Opc == IA64::MOV_FROM_CR)
    A.ConsumesDataSrlz = true;

  if (Opc == IA64::ITC_D || Opc == IA64::ITC_I || Opc == IA64::ITR_D ||
      Opc == IA64::ITR_I || Opc == IA64::PTC_E || Opc == IA64::PTC_L ||
      Opc == IA64::PTC_G || Opc == IA64::PTC_GA || Opc == IA64::PTR_D ||
      Opc == IA64::PTR_I) {
    A.TriggersDataSrlz = true;
    if (Opc == IA64::ITC_I || Opc == IA64::ITR_I || Opc == IA64::PTC_E ||
        Opc == IA64::PTC_L || Opc == IA64::PTC_G || Opc == IA64::PTC_GA ||
        Opc == IA64::PTR_I)
      A.TriggersInstrSrlz = true;
  }
  if (Opc == IA64::MOV_TO_RR || Opc == IA64::MOV_TO_PKR ||
      Opc == IA64::MOV_TO_DBR)
    A.TriggersDataSrlz = true;
  if (Opc == IA64::MOV_TO_RR || Opc == IA64::MOV_TO_PKR ||
      Opc == IA64::MOV_TO_IBR)
    A.TriggersInstrSrlz = true;
  if (Opc == IA64::PTC_G || Opc == IA64::PTC_GA)
    A.IsGlobalPTC = true;
  if (Opc == IA64::EPC)
    A.ConsumesInstrSrlz = true;
  if (Desc.mayLoad() || Desc.mayStore())
    A.ConsumesDataSrlz = true;
}

} // end anonymous namespace

//===----------------------------------------------------------------------===//
// IA64MCChecker State Management
//===----------------------------------------------------------------------===//

void IA64MCChecker::resetGroup() {
  for (auto &L : GRWrites)
    L.clear();
  for (auto &L : FRWrites)
    L.clear();
  for (auto &L : PRWrites)
    L.clear();
  for (auto &L : BRWrites)
    L.clear();
  for (auto &L : ARWrites)
    L.clear();
  for (auto &L : CRWrites)
    L.clear();

  PSRWrites.clear();
  PSRUMWrites.clear();
  CFMWrites.clear();
  RSEWrites.clear();
  UNATWrites.clear();
  for (auto &L : FPSRControlWrites)
    L.clear();
  for (auto &L : FPSRFlagWrites)
    L.clear();
  GlobalPTCWrites.clear();

  PR63BranchReaderQPMask = 0;
  GroupInstCount = 0;
  PrevMustBeLast = false;

  // Transition serialization state across instruction-group boundary (`;;`).
  if (SrlzISeenInCurGroup) {
    // writer -> ;; -> srlz.i -> ;; -> now instruction-serialized!
    InstrSrlzPending = false;
    DataSrlzPending = false;
    SrlzISeenInCurGroup = false;
  }
  if (DataSrlzWrittenInCurGroup) {
    DataSrlzPending = true;
    DataSrlzWrittenInCurGroup = false;
  }
  if (InstrSrlzWrittenInCurGroup) {
    InstrSrlzPending = true;
    InstrSrlzWrittenInCurGroup = false;
  }

  // Commit predicate relations produced by compares in the completed group now
  // that their outputs are architecturally visible in the next group.
  for (auto [P1, P2] : PendingPredMutex)
    addPredMutex(P1, P2);
  PendingPredMutex.clear();
  for (auto [P1, P2] : PendingPredImply)
    addPredImply(P1, P2);
  PendingPredImply.clear();
}

void IA64MCChecker::resetAll() {
  resetGroup();
  DataSrlzPending = false;
  DataSrlzWrittenInCurGroup = false;
  InstrSrlzPending = false;
  InstrSrlzWrittenInCurGroup = false;
  SrlzISeenInCurGroup = false;
  clearPredRelations();
}

void IA64MCChecker::addPredMutex(unsigned P1, unsigned P2) {
  if (P1 == 0 || P2 == 0 || P1 >= 64 || P2 >= 64 || P1 == P2)
    return;
  PredMutexMask[P1] |= (1ULL << P2);
  PredMutexMask[P2] |= (1ULL << P1);
}

void IA64MCChecker::addPredImply(unsigned P1, unsigned P2) {
  if (P1 == 0 || P2 == 0 || P1 >= 64 || P2 >= 64 || P1 == P2)
    return;
  PredImplyMask[P1] |= (1ULL << P2);
  // Propagate mutex: if P1 => P2 and P2 mutex Q, then P1 mutex Q.
  uint64_t ImpliedMutex = PredMutexMask[P2] & ~(1ULL << P1);
  if (ImpliedMutex) {
    PredMutexMask[P1] |= ImpliedMutex;
    for (unsigned Q = 1; Q < 64; ++Q)
      if (ImpliedMutex & (1ULL << Q))
        PredMutexMask[Q] |= (1ULL << P1);
  }
}

void IA64MCChecker::clearPredRelations() {
  PredMutexMask.fill(0);
  PredImplyMask.fill(0);
  PendingPredMutex.clear();
  PendingPredImply.clear();
}

void IA64MCChecker::clearPredRelationsFor(unsigned P) {
  if (P == 0 || P >= 64)
    return;
  uint64_t ClearBit = ~(1ULL << P);
  PredMutexMask[P] = 0;
  PredImplyMask[P] = 0;
  for (unsigned I = 1; I < 64; ++I) {
    PredMutexMask[I] &= ClearBit;
    PredImplyMask[I] &= ClearBit;
  }
  auto MentionsP = [P](const std::pair<uint8_t, uint8_t> &Entry) {
    return Entry.first == P || Entry.second == P;
  };
  llvm::erase_if(PendingPredMutex, MentionsP);
  llvm::erase_if(PendingPredImply, MentionsP);
}

void IA64MCChecker::invalidateGroupWriteQPs(uint64_t PredMask) {
  if (PredMask == 0)
    return;
  auto InvalidateList = [PredMask](WriteList &L) {
    for (WriteRecord &W : L) {
      if (W.QP != 0 && (PredMask & (1ULL << W.QP)) != 0)
        W.QP = 0;
    }
  };
  for (auto &L : GRWrites)
    InvalidateList(L);
  for (auto &L : FRWrites)
    InvalidateList(L);
  for (auto &L : PRWrites)
    InvalidateList(L);
  for (auto &L : BRWrites)
    InvalidateList(L);
  for (auto &L : ARWrites)
    InvalidateList(L);
  for (auto &L : CRWrites)
    InvalidateList(L);
  InvalidateList(PSRWrites);
  InvalidateList(PSRUMWrites);
  InvalidateList(CFMWrites);
  InvalidateList(RSEWrites);
  InvalidateList(UNATWrites);
  for (auto &L : FPSRControlWrites)
    InvalidateList(L);
  for (auto &L : FPSRFlagWrites)
    InvalidateList(L);
  InvalidateList(GlobalPTCWrites);
  if ((PR63BranchReaderQPMask & PredMask) != 0) {
    PR63BranchReaderQPMask &= ~PredMask;
    PR63BranchReaderQPMask |= 1ULL;
  }
}

bool IA64MCChecker::arePredsMutex(unsigned P1, unsigned P2) const {
  if (P1 == 0 || P2 == 0 || P1 >= 64 || P2 >= 64)
    return false;
  return (PredMutexMask[P1] & (1ULL << P2)) != 0;
}

bool IA64MCChecker::doesPredImply(unsigned P1, unsigned P2) const {
  if (P1 == 0 || P2 == 0 || P1 >= 64 || P2 >= 64)
    return false;
  return (PredImplyMask[P1] & (1ULL << P2)) != 0;
}

void IA64MCChecker::noteDataSerialized() {
  DataSrlzPending = false;
  DataSrlzWrittenInCurGroup = false;
}

void IA64MCChecker::noteInstrSerialized() {
  DataSrlzPending = false;
  DataSrlzWrittenInCurGroup = false;
  InstrSrlzPending = false;
  InstrSrlzWrittenInCurGroup = false;
  SrlzISeenInCurGroup = false;
}

bool IA64MCChecker::isWriteMutexWith(const WriteRecord &W, uint8_t CurQP,
                                     bool CurIsUncond,
                                     bool *UsedMutex) const {
  // Unconditional predicate writers (.unc, frcpa, frsqrta) write even when
  // their qualifying predicate is 0, so mutex QPs NEVER suppress conflicts!
  if (W.IsUncond || CurIsUncond)
    return false;
  if (arePredsMutex(W.QP, CurQP)) {
    if (UsedMutex)
      *UsedMutex = true;
    return true;
  }
  return false;
}

//===----------------------------------------------------------------------===//
// Single-Instruction & Slot Placement Checks
//===----------------------------------------------------------------------===//

bool IA64MCChecker::checkSingleInstruction(
    const MCInst &MI, const MCInstrInfo &MCII,
    SmallVectorImpl<std::string> &Diags) {
  unsigned Opc = MI.getOpcode();
  const MCInstrDesc &Desc = MCII.get(Opc);
  bool HasFault = false;

  // 1. Compare / test p1 == p2 fault (SDM Vol. 3, p. 3:39):
  // Even p0, p0 is an architectural Illegal Operation fault.
  if (Desc.isCompare() && Desc.getNumDefs() >= 2 && MI.getNumOperands() >= 2 &&
      MI.getOperand(0).isReg() && MI.getOperand(1).isReg()) {
    int P1 = getPRIndex(MI.getOperand(0).getReg());
    int P2 = getPRIndex(MI.getOperand(1).getReg());
    if (P1 >= 0 && P2 >= 0 && P1 == P2) {
      Diags.push_back("compare target predicates p" + std::to_string(P1) +
                      " and p" + std::to_string(P2) +
                      " must be distinct (architectural illegal operation)");
      HasFault = true;
    }
  }

  // 2. Writing hardwired constant registers r0, f0, f1 is an architectural
  // Illegal Operation fault.
  unsigned NumDefs = Desc.getNumDefs();
  for (unsigned i = 0; i < NumDefs && i < MI.getNumOperands(); ++i) {
    if (!MI.getOperand(i).isReg())
      continue;
    MCRegister Reg = MI.getOperand(i).getReg();
    if (Reg == IA64::R0) {
      Diags.push_back("cannot write to hardwired zero register r0");
      HasFault = true;
    } else if (Reg == IA64::F0 || Reg == IA64::F1) {
      Diags.push_back(Reg == IA64::F0
                          ? "cannot write to hardwired constant register f0"
                          : "cannot write to hardwired constant register f1");
      HasFault = true;
    }
  }

  // 3. Floating-point load pair (ldfp*) parity constraint: f1 and f2 must have
  // opposite parity (one even, one odd).
  if (isLdfpOpc(Opc) && MI.getNumOperands() >= 2 && MI.getOperand(0).isReg() &&
      MI.getOperand(1).isReg()) {
    int F1 = getFRIndex(MI.getOperand(0).getReg());
    int F2 = getFRIndex(MI.getOperand(1).getReg());
    if (F1 >= 0 && F2 >= 0 && ((F1 ^ F2) & 1) == 0) {
      Diags.push_back("floating-point load pair targets f" +
                      std::to_string(F1) + " and f" + std::to_string(F2) +
                      " must have opposite parity");
      HasFault = true;
    }
  }

  return HasFault;
}

bool IA64MCChecker::checkSlotPlacement(const MCInst &MI,
                                       const MCInstrInfo &MCII,
                                       unsigned SlotIdx,
                                       SmallVectorImpl<std::string> &Diags) {
  const MCInstrDesc &Desc = MCII.get(MI.getOpcode());
  if (IA64::isPlaceSlot2(Desc.TSFlags) && SlotIdx != 2) {
    Diags.push_back("counted/modulo-scheduled branch must occupy bundle slot 2");
    return true;
  }
  return false;
}

bool IA64MCChecker::isPrivilegedInstruction(const MCInst &MI,
                                            const MCInstrInfo & /*MCII*/) {
  unsigned Opc = MI.getOpcode();
  switch (Opc) {
  case IA64::COVER:
  case IA64::RFI:
  case IA64::BSW_0:
  case IA64::BSW_1:
  case IA64::VMSW_0:
  case IA64::VMSW_1:
  case IA64::SSM:
  case IA64::RSM:
  case IA64::MOV_TO_CR:
  case IA64::MOV_FROM_CR:
  case IA64::MOV_TO_PSR_L:
  case IA64::MOV_FROM_PSR:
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
  case IA64::MOV_FROM_MSR:
  case IA64::ITR_D:
  case IA64::ITR_I:
  case IA64::ITC_D:
  case IA64::ITC_I:
  case IA64::PTC_E:
  case IA64::PTC_L:
  case IA64::PTC_G:
  case IA64::PTC_GA:
  case IA64::PTR_D:
  case IA64::PTR_I:
  case IA64::TPA:
  case IA64::TAK:
    return true;
  case IA64::MOV_TO_AR_M:
  case IA64::MOV_IMM_TO_AR_M:
    if (MI.getNumOperands() >= 1 && MI.getOperand(0).isReg()) {
      int ARIdx = getARIndex(MI.getOperand(0).getReg());
      // Writing kernel registers (ar.k0..ar.k7), interval time counter
      // (ar.itc = ar44), or IA-32 privileged ARs (ar21/24/27/28/29/30) is
      // privileged per Intel Itanium SDM Vol. 2, Table 3-1.
      if ((ARIdx >= 0 && ARIdx <= 7) || ARIdx == 44 || ARIdx == 21 ||
          ARIdx == 24 || (ARIdx >= 27 && ARIdx <= 30))
        return true;
    }
    return false;
  default:
    return false;
  }
}

bool IA64MCChecker::isReservedControlRegister(unsigned CRIdx) {
  switch (CRIdx) {
  case 0:  // cr.dcr
  case 1:  // cr.itm
  case 2:  // cr.iva
  case 8:  // cr.pta
  case 16: // cr.ipsr
  case 17: // cr.isr
  case 19: // cr.iip
  case 20: // cr.ifa
  case 21: // cr.itir
  case 22: // cr.iipa
  case 23: // cr.ifs
  case 24: // cr.iim
  case 25: // cr.iha
  case 64: // cr.lid
  case 65: // cr.ivr
  case 66: // cr.tpr
  case 67: // cr.eoi
  case 68: // cr.irr0
  case 69: // cr.irr1
  case 70: // cr.irr2
  case 71: // cr.irr3
  case 72: // cr.itv
  case 73: // cr.pmv
  case 74: // cr.cmcv
  case 80: // cr.lrr0
  case 81: // cr.lrr1
    return false;
  default:
    return true;
  }
}

bool IA64MCChecker::isFPLoadInstruction(const MCInst &MI,
                                        const MCInstrInfo &MCII) {
  const MCInstrDesc &Desc = MCII.get(MI.getOpcode());
  if (!Desc.mayLoad() || Desc.getNumDefs() == 0 || MI.getNumOperands() == 0)
    return false;
  if (!MI.getOperand(0).isReg())
    return false;
  return getFRIndex(MI.getOperand(0).getReg()) >= 0;
}

//===----------------------------------------------------------------------===//
// Per-Group Dependency Violation Checking
//===----------------------------------------------------------------------===//

bool IA64MCChecker::checkInstruction(const MCInst &MI, const MCInstrInfo &MCII,
                                     SmallVectorImpl<std::string> &Diags,
                                     bool *UsedMutex) const {
  bool NeedsStop = false;
  auto isMutex = [&](const WriteRecord &W, uint8_t CurQP,
                     bool CurIsUncond) -> bool {
    return isWriteMutexWith(W, CurQP, CurIsUncond, UsedMutex);
  };

  InstAccesses A;
  collectInstAccesses(MI, MCII, A);

  // Placement Rule 1: FIRST-in-group (alloc, flushrs, loadrs).
  if (A.PlaceFirst && GroupInstCount > 0) {
    Diags.push_back("instruction must be first in an instruction group");
    NeedsStop = true;
  }

  // Placement Rule 2: Previous instruction had LAST-in-group.
  if (PrevMustBeLast) {
    Diags.push_back("previous instruction must be last in its instruction "
                    "group (missing ';;')");
    NeedsStop = true;
  }

  // Serialization checks across instruction groups.
  if (A.ConsumesInstrSrlz && (InstrSrlzPending || InstrSrlzWrittenInCurGroup)) {
    Diags.push_back("missing instruction serialization ('srlz.i ;;') before "
                    "dependent instruction");
    if (InstrSrlzWrittenInCurGroup)
      NeedsStop = true;
  }
  if (A.ConsumesDataSrlz && !A.IsSrlzD && !A.IsSrlzI &&
      (DataSrlzPending || DataSrlzWrittenInCurGroup)) {
    Diags.push_back("data serialization ('srlz.d') required after system "
                    "register update");
    if (DataSrlzWrittenInCurGroup)
      NeedsStop = true;
  }
  // srlz.d / srlz.i must follow the serializing write in a LATER group.
  if ((A.IsSrlzD || A.IsSrlzI) &&
      (DataSrlzWrittenInCurGroup || InstrSrlzWrittenInCurGroup)) {
    Diags.push_back("serialization instruction must be separated from "
                    "preceding system write by ';;'");
    NeedsStop = true;
  }

  // GR RAW & WAW (r1..r127; r0 is constant).
  for (unsigned R : A.GRReads) {
    for (const WriteRecord &W : GRWrites[R]) {
      if (W.IsCheckLoadData)
        continue; // Check-load data forwarding (RAW: NONE)
      if (isMutex(W, A.QP, /*CurIsUncond=*/false))
        continue;
      Diags.push_back("RAW dependency violation on r" + std::to_string(R));
      NeedsStop = true;
      break;
    }
  }
  for (auto [R, IsChkData] : A.GRWrites) {
    (void)IsChkData;
    for (const WriteRecord &W : GRWrites[R]) {
      if (isMutex(W, A.QP, /*CurIsUncond=*/false))
        continue;
      Diags.push_back("WAW dependency violation on r" + std::to_string(R));
      NeedsStop = true;
      break;
    }
  }

  // FR RAW & WAW (f2..f127; f0/f1 are constants).
  for (unsigned F : A.FRReads) {
    for (const WriteRecord &W : FRWrites[F]) {
      if (W.IsCheckLoadData)
        continue; // Check-load FP data forwarding (RAW: NONE)
      if (isMutex(W, A.QP, /*CurIsUncond=*/false))
        continue;
      Diags.push_back("RAW dependency violation on f" + std::to_string(F));
      NeedsStop = true;
      break;
    }
  }
  for (auto [F, IsChkData] : A.FRWrites) {
    (void)IsChkData;
    for (const WriteRecord &W : FRWrites[F]) {
      if (isMutex(W, A.QP, /*CurIsUncond=*/false))
        continue;
      Diags.push_back("WAW dependency violation on f" + std::to_string(F));
      NeedsStop = true;
      break;
    }
  }

  // PR RAW, WAW & Sole Architectural WAR (p1..p63; p0 is constant).
  for (unsigned P : A.PRReads) {
    for (const WriteRecord &W : PRWrites[P]) {
      // Integer cmp/tbit/tnat/tf/mov pr -> branch QP is RAW: NONE!
      // FP fcmp/fclass/frcpa/frsqrta -> branch QP is IMPLIEDF (requires ;;)!
      if (A.IsBranchPredReader && P == A.QP && W.IsIntPredWriter &&
          !W.IsFPPredWriter)
        continue;
      if (isMutex(W, A.QP, /*CurIsUncond=*/false))
        continue;
      if (W.IsFPPredWriter && A.IsBranchPredReader && P == A.QP)
        Diags.push_back("RAW dependency violation on p" + std::to_string(P) +
                        " (FP compare/class/frcpa to branch requires ';;')");
      else
        Diags.push_back("RAW dependency violation on p" + std::to_string(P));
      NeedsStop = true;
      break;
    }
  }
  for (auto [P, Kind] : A.PRWrites) {
    for (const WriteRecord &W : PRWrites[P]) {
      // Parallel compare WAW exception: same combiner (.and/.and or .or/.or).
      if ((Kind == PredWriteKind::And && W.PredKind == PredWriteKind::And) ||
          (Kind == PredWriteKind::Or && W.PredKind == PredWriteKind::Or))
        continue;
      // Mutex QP suppresses WAW ONLY when neither writer is unconditional!
      if (isMutex(W, A.QP, A.IsUncond))
        continue;
      Diags.push_back("WAW dependency violation on p" + std::to_string(P));
      NeedsStop = true;
      break;
    }
  }

  // Sole architectural WAR in IA-64 (SDM Vol. 3, Table 5-4):
  // Reading PR63 in a branch (pr-readers-br) before a modulo-scheduled branch
  // in the same group requires a stop bit (`;;`). Non-branch `(p63)` ops are
  // WAR: NONE and are standard in software-pipelined loops.
  if (A.IsModSchedBr && PR63BranchReaderQPMask != 0) {
    bool Conflict = (PR63BranchReaderQPMask & 1ULL) != 0 || A.QP == 0;
    if (!Conflict) {
      for (unsigned Q = 1; Q < 64; ++Q) {
        if ((PR63BranchReaderQPMask & (1ULL << Q)) && !arePredsMutex(Q, A.QP)) {
          Conflict = true;
          break;
        }
      }
      if (!Conflict && UsedMutex)
        *UsedMutex = true;
    }
    if (Conflict) {
      Diags.push_back("WAR dependency violation on p63 before modulo-scheduled "
                      "branch (requires ';;')");
      NeedsStop = true;
    }
  }

  // BR RAW & WAW (b0..b7).
  for (unsigned B : A.BRReads) {
    for (const WriteRecord &W : BRWrites[B]) {
      // mov bX = rY -> indirect branch is RAW: NONE!
      if (W.IsMovToBR && A.IsIndirectBranch)
        continue;
      if (isMutex(W, A.QP, /*CurIsUncond=*/false))
        continue;
      Diags.push_back("RAW dependency violation on b" + std::to_string(B));
      NeedsStop = true;
      break;
    }
  }
  for (unsigned B : A.BRWrites) {
    for (const WriteRecord &W : BRWrites[B]) {
      // Multiple br.call/brl.call targeting same BR is WAW: NONE.
      if (W.IsCall && A.IsCall)
        continue;
      if (isMutex(W, A.QP, /*CurIsUncond=*/false))
        continue;
      Diags.push_back("WAW dependency violation on b" + std::to_string(B));
      NeedsStop = true;
      break;
    }
  }

  // AR RAW & WAW (ar0..ar127, with ar.pfs/ar.unat/ar.fpsr refinements).
  for (unsigned AR : A.ARReads) {
    // ar.unat (36) and ar.fpsr (40) are checked via fine-grained trackers below.
    if (AR == 36 || AR == 40)
      continue;
    for (const WriteRecord &W : ARWrites[AR]) {
      // mov ar.pfs = rX -> br.ret is RAW: NONE!
      if (AR == 64 && W.IsMovToPFS && A.IsRet)
        continue;
      if (isMutex(W, A.QP, /*CurIsUncond=*/false))
        continue;
      Diags.push_back("RAW dependency violation on ar" + std::to_string(AR));
      NeedsStop = true;
      break;
    }
  }
  for (unsigned AR : A.ARWrites) {
    if (AR == 36 || AR == 40)
      continue;
    for (const WriteRecord &W : ARWrites[AR]) {
      // Multiple br.call writing ar.pfs is WAW: NONE.
      if (AR == 64 && W.IsCall && A.IsCall)
        continue;
      if (isMutex(W, A.QP, /*CurIsUncond=*/false))
        continue;
      Diags.push_back("WAW dependency violation on ar" + std::to_string(AR));
      NeedsStop = true;
      break;
    }
  }

  // AR.UNAT RAW & WAW.
  if (A.ReadsUNAT) {
    for (const WriteRecord &W : UNATWrites) {
      if (isMutex(W, A.QP, false))
        continue;
      Diags.push_back("RAW dependency violation on ar.unat");
      NeedsStop = true;
      break;
    }
  }
  if (A.WritesUNAT) {
    for (const WriteRecord &W : UNATWrites) {
      // Multiple st8.spill instructions in the same group targeting distinct
      // UNAT bits are WAW: NONE (SDM Vol. 3, Table 5-1).
      if (W.IsSt8Spill && A.IsSt8Spill)
        continue;
      if (isMutex(W, A.QP, false))
        continue;
      Diags.push_back("WAW dependency violation on ar.unat");
      NeedsStop = true;
      break;
    }
  }

  // AR.FPSR per-status-field (sf0..sf3) controls & sticky flags RAW/WAW.
  for (unsigned SF = 0; SF < 4; ++SF) {
    uint8_t Bit = static_cast<uint8_t>(1U << SF);
    if (A.ReadsFPSRCtrlMask & Bit) {
      for (const WriteRecord &W : FPSRControlWrites[SF]) {
        if (isMutex(W, A.QP, false))
          continue;
        Diags.push_back("RAW dependency violation on ar.fpsr.sf" +
                        std::to_string(SF) + " controls");
        NeedsStop = true;
        break;
      }
    }
    if (A.WritesFPSRCtrlMask & Bit) {
      for (const WriteRecord &W : FPSRControlWrites[SF]) {
        if (isMutex(W, A.QP, false))
          continue;
        Diags.push_back("WAW dependency violation on ar.fpsr.sf" +
                        std::to_string(SF) + " controls");
        NeedsStop = true;
        break;
      }
    }
    if (A.ReadsFPSRFlagsMask & Bit) {
      for (const WriteRecord &W : FPSRFlagWrites[SF]) {
        if (isMutex(W, A.QP, false))
          continue;
        Diags.push_back("RAW dependency violation on ar.fpsr.sf" +
                        std::to_string(SF) + " flags");
        NeedsStop = true;
        break;
      }
    }
    if (A.WritesFPSRFlagsMask & Bit) {
      for (const WriteRecord &W : FPSRFlagWrites[SF]) {
        // Multiple FP arithmetic/fcmp instructions updating sticky flags is
        // WAW: NONE!
        if (W.IsFPArithFlags && A.IsFPArithFlags)
          continue;
        if (isMutex(W, A.QP, false))
          continue;
        Diags.push_back("WAW dependency violation on ar.fpsr.sf" +
                        std::to_string(SF) + " flags");
        NeedsStop = true;
        break;
      }
    }
  }

  // CFM RAW & WAW (alloc -> CFM readers is RAW: NONE; call/ret WAW: NONE).
  if (A.ReadsCFM) {
    for (const WriteRecord &W : CFMWrites) {
      if (W.IsAlloc)
        continue;
      if (isMutex(W, A.QP, false))
        continue;
      Diags.push_back("RAW dependency violation on CFM");
      NeedsStop = true;
      break;
    }
  }
  if (A.WritesCFM) {
    for (const WriteRecord &W : CFMWrites) {
      if ((W.IsCall || W.IsRet) && (A.IsCall || A.IsRet))
        continue;
      if (isMutex(W, A.QP, false))
        continue;
      Diags.push_back("WAW dependency violation on CFM");
      NeedsStop = true;
      break;
    }
  }

  // RSE RAW & WAW (call/ret WAW: NONE since first taken branch ends group).
  if (A.ReadsRSE) {
    for (const WriteRecord &W : RSEWrites) {
      if (W.IsAlloc)
        continue;
      if (isMutex(W, A.QP, false))
        continue;
      Diags.push_back("RAW dependency violation on RSE state");
      NeedsStop = true;
      break;
    }
  }
  if (A.WritesRSE) {
    for (const WriteRecord &W : RSEWrites) {
      if ((W.IsCall || W.IsRet) && (A.IsCall || A.IsRet))
        continue;
      if (isMutex(W, A.QP, false))
        continue;
      Diags.push_back("WAW dependency violation on RSE state");
      NeedsStop = true;
      break;
    }
  }

  // CR RAW & WAW.
  for (unsigned CR : A.CRReads) {
    for (const WriteRecord &W : CRWrites[CR]) {
      if (isMutex(W, A.QP, false))
        continue;
      Diags.push_back("RAW dependency violation on cr" + std::to_string(CR));
      NeedsStop = true;
      break;
    }
  }
  for (unsigned CR : A.CRWrites) {
    for (const WriteRecord &W : CRWrites[CR]) {
      if (isMutex(W, A.QP, false))
        continue;
      Diags.push_back("WAW dependency violation on cr" + std::to_string(CR));
      NeedsStop = true;
      break;
    }
  }

  // PSR / PSR.um RAW & WAW.
  if (A.ReadsPSR) {
    for (const WriteRecord &W : PSRWrites) {
      if (isMutex(W, A.QP, false))
        continue;
      Diags.push_back("RAW dependency violation on psr");
      NeedsStop = true;
      break;
    }
  }
  if (A.WritesPSR) {
    for (const WriteRecord &W : PSRWrites) {
      if (isMutex(W, A.QP, false))
        continue;
      Diags.push_back("WAW dependency violation on psr");
      NeedsStop = true;
      break;
    }
  }
  if (A.ReadsPSRUM) {
    for (const WriteRecord &W : PSRUMWrites) {
      if (isMutex(W, A.QP, false))
        continue;
      Diags.push_back("RAW dependency violation on psr.um");
      NeedsStop = true;
      break;
    }
  }
  if (A.WritesPSRUM) {
    for (const WriteRecord &W : PSRUMWrites) {
      if (isMutex(W, A.QP, false))
        continue;
      Diags.push_back("WAW dependency violation on psr.um");
      NeedsStop = true;
      break;
    }
  }

  // Global TLB purge limit: at most one ptc.g / ptc.ga per group.
  if (A.IsGlobalPTC) {
    for (const WriteRecord &W : GlobalPTCWrites) {
      if (isMutex(W, A.QP, false))
        continue;
      Diags.push_back("multiple ptc.g/ptc.ga instructions in the same "
                      "instruction group");
      NeedsStop = true;
      break;
    }
  }

  return NeedsStop;
}

//===----------------------------------------------------------------------===//
// Recording Instruction Effects
//===----------------------------------------------------------------------===//

void IA64MCChecker::recordInstruction(const MCInst &MI,
                                      const MCInstrInfo &MCII) {
  InstAccesses A;
  collectInstAccesses(MI, MCII, A);

  ++GroupInstCount;
  if (A.PlaceLast)
    PrevMustBeLast = true;

  // Record PR63 branch-predicate reads (pr-readers-br) for the sole
  // architectural WAR check before modulo-scheduled branches.
  if (A.IsBranchPredReader && A.QP == 63)
    PR63BranchReaderQPMask |= (1ULL << A.QP);

  // Base WriteRecord template for this instruction.
  // Note: IsUncond applies ONLY to predicate target writes (.unc / frcpa /
  // frsqrta); FR outputs of frcpa/frsqrta are written conditionally on QP.
  WriteRecord BaseW;
  BaseW.QP = A.QP;
  BaseW.IsUncond = false;
  BaseW.IsIntPredWriter = A.IsIntPredWriter;
  BaseW.IsFPPredWriter = A.IsFPPredWriter;
  BaseW.IsMovToBR = A.IsMovToBR;
  BaseW.IsCall = A.IsCall;
  BaseW.IsRet = A.IsRet;
  BaseW.IsAlloc = A.IsAlloc;
  BaseW.IsSt8Spill = A.IsSt8Spill;
  BaseW.IsFPArithFlags = A.IsFPArithFlags;

  for (auto [R, IsChkData] : A.GRWrites) {
    WriteRecord W = BaseW;
    W.IsCheckLoadData = IsChkData;
    GRWrites[R].push_back(W);
  }
  for (auto [F, IsChkData] : A.FRWrites) {
    WriteRecord W = BaseW;
    W.IsCheckLoadData = IsChkData;
    FRWrites[F].push_back(W);
  }
  unsigned Opc = MI.getOpcode();
  uint64_t OverwrittenPredMask = 0;
  for (auto [P, Kind] : A.PRWrites) {
    if (P > 0 && P < 64)
      OverwrittenPredMask |= (1ULL << P);
  }
  // Modulo-scheduled branches and clrrrb/clrrrb.pr rotate or reset p16..p63;
  // rfi restores CFM/PR state across all predicates.
  if (A.IsModSchedBr || Opc == IA64::CLRRRB || Opc == IA64::CLRRRB_PR)
    OverwrittenPredMask |= 0xFFFFFFFFFFFF0000ULL;
  else if (Opc == IA64::RFI)
    OverwrittenPredMask |= 0xFFFFFFFFFFFFFFFEULL;

  if (OverwrittenPredMask != 0) {
    if (OverwrittenPredMask == 0xFFFFFFFFFFFFFFFEULL) {
      clearPredRelations();
    } else {
      for (unsigned P = 1; P < 64; ++P) {
        if (OverwrittenPredMask & (1ULL << P))
          clearPredRelationsFor(P);
      }
    }
    // Invalidate QPs on already-recorded writes in this group so prior
    // old-value predicated writes can never match post-write predicate values.
    if (GroupInstCount > 1)
      invalidateGroupWriteQPs(OverwrittenPredMask);
  }

  for (auto [P, Kind] : A.PRWrites) {
    WriteRecord W = BaseW;
    W.IsUncond = A.IsUncond;
    W.PredKind = Kind;
    PRWrites[P].push_back(W);
  }
  // Defer new mutex/imply relations until resetGroup() (`;;`) so an in-group
  // compare cannot establish mutex between prior old-value writers and a later
  // branch reading the new predicate in the same group.
  if (A.AutoMutexP1 != 0 && A.AutoMutexP2 != 0)
    PendingPredMutex.emplace_back(static_cast<uint8_t>(A.AutoMutexP1),
                                  static_cast<uint8_t>(A.AutoMutexP2));
  if (A.AutoImplyP1 != 0)
    PendingPredImply.emplace_back(static_cast<uint8_t>(A.AutoImplyP1), A.QP);
  if (A.AutoImplyP2 != 0)
    PendingPredImply.emplace_back(static_cast<uint8_t>(A.AutoImplyP2), A.QP);

  for (unsigned B : A.BRWrites)
    BRWrites[B].push_back(BaseW);

  bool IsMovToARI = (Opc == IA64::MOV_TO_AR_I || Opc == IA64::MOV_IMM_TO_AR_I);
  for (unsigned AR : A.ARWrites) {
    if (AR == 36 || AR == 40)
      continue;
    WriteRecord W = BaseW;
    if (AR == 64 && IsMovToARI)
      W.IsMovToPFS = true;
    ARWrites[AR].push_back(W);
  }
  for (unsigned CR : A.CRWrites)
    CRWrites[CR].push_back(BaseW);

  if (A.WritesUNAT)
    UNATWrites.push_back(BaseW);
  for (unsigned SF = 0; SF < 4; ++SF) {
    uint8_t Bit = static_cast<uint8_t>(1U << SF);
    if (A.WritesFPSRCtrlMask & Bit)
      FPSRControlWrites[SF].push_back(BaseW);
    if (A.WritesFPSRFlagsMask & Bit)
      FPSRFlagWrites[SF].push_back(BaseW);
  }
  if (A.WritesCFM)
    CFMWrites.push_back(BaseW);
  if (A.WritesRSE)
    RSEWrites.push_back(BaseW);
  if (A.WritesPSR)
    PSRWrites.push_back(BaseW);
  if (A.WritesPSRUM)
    PSRUMWrites.push_back(BaseW);
  if (A.IsGlobalPTC)
    GlobalPTCWrites.push_back(BaseW);

  // Serialization state updates.
  if (A.TriggersDataSrlz)
    DataSrlzWrittenInCurGroup = true;
  if (A.TriggersInstrSrlz)
    InstrSrlzWrittenInCurGroup = true;
  if (A.IsSrlzD && !DataSrlzWrittenInCurGroup)
    DataSrlzPending = false;
  if (A.IsSrlzI) {
    if (!DataSrlzWrittenInCurGroup)
      DataSrlzPending = false;
    if (!InstrSrlzWrittenInCurGroup)
      SrlzISeenInCurGroup = true;
  }
}
