//===- WindowsMachineFlag.cpp ---------------------------------------------===//
//
// Part of the LLVM Project, under the Apache License v2.0 with LLVM Exceptions.
// See https://llvm.org/LICENSE.txt for license information.
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
//
//===----------------------------------------------------------------------===//
//
// Functions for implementing the /machine: flag.
//
//===----------------------------------------------------------------------===//

#include "llvm/Object/WindowsMachineFlag.h"

#include "llvm/ADT/StringRef.h"
#include "llvm/ADT/StringSwitch.h"
#include "llvm/BinaryFormat/COFF.h"

using namespace llvm;

// Returns /machine's value.
COFF::MachineTypes llvm::getMachineType(StringRef S) {
  // Flags must be a superset of Microsoft lib.exe /machine flags.
  return StringSwitch<COFF::MachineTypes>(S.lower())
      .Case("alpha", COFF::IMAGE_FILE_MACHINE_ALPHA)
      .Case("alpha64", COFF::IMAGE_FILE_MACHINE_ALPHA64)
      .Cases({"x64", "amd64"}, COFF::IMAGE_FILE_MACHINE_AMD64)
      .Cases({"x86", "i386"}, COFF::IMAGE_FILE_MACHINE_I386)
      .Case("ia64", COFF::IMAGE_FILE_MACHINE_IA64)
      .Case("arm", COFF::IMAGE_FILE_MACHINE_ARMNT)
      .Case("arm64", COFF::IMAGE_FILE_MACHINE_ARM64)
      .Case("arm64ec", COFF::IMAGE_FILE_MACHINE_ARM64EC)
      .Case("arm64x", COFF::IMAGE_FILE_MACHINE_ARM64X)
      .Case("mips", COFF::IMAGE_FILE_MACHINE_R4000)
      .Case("ppc", COFF::IMAGE_FILE_MACHINE_POWERPC)
      .Case("riscv32", COFF::IMAGE_FILE_MACHINE_RISCV32)
      .Case("riscv64", COFF::IMAGE_FILE_MACHINE_RISCV64)
      .Default(COFF::IMAGE_FILE_MACHINE_UNKNOWN);
}

StringRef llvm::machineToStr(COFF::MachineTypes MT) {
  switch (MT) {
  case COFF::IMAGE_FILE_MACHINE_ALPHA:
    return "alpha";
  case COFF::IMAGE_FILE_MACHINE_ALPHA64:
    return "alpha64";
  case COFF::IMAGE_FILE_MACHINE_ARMNT:
    return "arm";
  case COFF::IMAGE_FILE_MACHINE_ARM64:
    return "arm64";
  case COFF::IMAGE_FILE_MACHINE_ARM64EC:
    return "arm64ec";
  case COFF::IMAGE_FILE_MACHINE_ARM64X:
    return "arm64x";
  case COFF::IMAGE_FILE_MACHINE_AMD64:
    return "x64";
  case COFF::IMAGE_FILE_MACHINE_I386:
    return "x86";
  case COFF::IMAGE_FILE_MACHINE_IA64:
    return "ia64";
  case COFF::IMAGE_FILE_MACHINE_R4000:
    return "mips";
  case COFF::IMAGE_FILE_MACHINE_POWERPC:
    return "ppc";
  case COFF::IMAGE_FILE_MACHINE_RISCV32:
    return "riscv32";
  case COFF::IMAGE_FILE_MACHINE_RISCV64:
    return "riscv64";
  default:
    return "unknown";
  }
}
