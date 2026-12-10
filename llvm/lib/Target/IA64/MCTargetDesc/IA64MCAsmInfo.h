//===-- IA64MCAsmInfo.h - IA-64 Asm Properties ------------------*- C++ -*-===//
//
// Part of the LLVM Project, under the Apache License v2.0 with LLVM Exceptions.
// See https://llvm.org/LICENSE.txt for license information.
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
//
//===----------------------------------------------------------------------===//
//
// This file contains the declarations of the IA-64 MCAsmInfo classes.
//
//===----------------------------------------------------------------------===//

#ifndef LLVM_LIB_TARGET_IA64_MCTARGETDESC_IA64MCASMINFO_H
#define LLVM_LIB_TARGET_IA64_MCTARGETDESC_IA64MCASMINFO_H

#include "llvm/MC/MCAsmInfoCOFF.h"
#include "llvm/MC/MCAsmInfoELF.h"
#include "llvm/MC/MCTargetOptions.h"
#include "llvm/TargetParser/Triple.h"

namespace llvm {

class IA64ELFMCAsmInfo : public MCAsmInfoELF {
public:
  explicit IA64ELFMCAsmInfo(const Triple &TT, const MCTargetOptions &Options);
};

class IA64WinCOFFMCAsmInfo : public MCAsmInfoMicrosoft {
public:
  explicit IA64WinCOFFMCAsmInfo(const Triple &TT,
                                const MCTargetOptions &Options);
};

} // end namespace llvm

#endif // LLVM_LIB_TARGET_IA64_MCTARGETDESC_IA64MCASMINFO_H
