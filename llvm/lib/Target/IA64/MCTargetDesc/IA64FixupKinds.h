//===-- IA64FixupKinds.h - IA-64 Specific Fixup Entries ---------*- C++ -*-===//
//
// Part of the LLVM Project, under the Apache License v2.0 with LLVM Exceptions.
// See https://llvm.org/LICENSE.txt for license information.
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
//
//===----------------------------------------------------------------------===//
//
// Target-specific MCFixup kinds for the Intel Itanium (IA-64) architecture,
// covering both ELF (System V psABI) and Windows PE/COFF relocations.
//
//===----------------------------------------------------------------------===//

#ifndef LLVM_LIB_TARGET_IA64_MCTARGETDESC_IA64FIXUPKINDS_H
#define LLVM_LIB_TARGET_IA64_MCTARGETDESC_IA64FIXUPKINDS_H

#include "llvm/MC/MCFixup.h"

namespace llvm::IA64 {

enum Fixups {
  // Immediate operand fixups (Format A4/A5/X2).
  fixup_ia64_imm14 = FirstTargetFixupKind,
  fixup_ia64_imm22,
  fixup_ia64_imm64,

  // PC-relative branch, check, and data-addressing fixups.
  fixup_ia64_pcrel21b,
  fixup_ia64_pcrel21m,
  fixup_ia64_pcrel21f,
  fixup_ia64_pcrel21bi,
  fixup_ia64_pcrel22,
  fixup_ia64_pcrel60b,
  fixup_ia64_pcrel60x,
  fixup_ia64_pcrel60f,
  fixup_ia64_pcrel60i,
  fixup_ia64_pcrel60m,
  fixup_ia64_pcrel64i,

  // Global-pointer (GP) relative fixups.
  fixup_ia64_gprel22,
  fixup_ia64_gprel64i,

  // Linkage-table (GOT) offset and relaxation fixups.
  fixup_ia64_ltoff22,
  fixup_ia64_ltoff22x,
  fixup_ia64_ltoff64i,
  fixup_ia64_ltoff_fptr22,
  fixup_ia64_ltoff_fptr64i,
  fixup_ia64_ldxmov,

  // Section-relative and Windows COFF GP-relative immediate fixups.
  fixup_ia64_secrel22,
  fixup_ia64_secrel64i,
  fixup_ia64_immgprel64,

  // Thread-local storage (ELF TLS) fixups.
  fixup_ia64_tprel22,
  fixup_ia64_ltoff_tprel22,
  fixup_ia64_dtprel22,
  fixup_ia64_ltoff_dtpmod22,
  fixup_ia64_ltoff_dtprel22,

  // PLT descriptor offset fixups.
  fixup_ia64_pltoff22,
  fixup_ia64_pltoff64i,

  // PE/COFF signed section-relative instruction fixups.
  fixup_ia64_srel14,
  fixup_ia64_srel22,

  // Additional ELF function-descriptor and 14/64-bit TLS immediate fixups.
  fixup_ia64_fptr64i,
  fixup_ia64_tprel14,
  fixup_ia64_tprel64i,
  fixup_ia64_dtprel14,
  fixup_ia64_dtprel64i,

  // Sentinel marker.
  LastTargetFixupKind,
  NumTargetFixupKinds = LastTargetFixupKind - FirstTargetFixupKind
};

} // end namespace llvm::IA64

#endif // LLVM_LIB_TARGET_IA64_MCTARGETDESC_IA64FIXUPKINDS_H
