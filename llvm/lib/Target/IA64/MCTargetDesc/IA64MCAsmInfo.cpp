//===-- IA64MCAsmInfo.cpp - IA-64 Asm Properties --------------------------===//
//
// Part of the LLVM Project, under the Apache License v2.0 with LLVM Exceptions.
// See https://llvm.org/LICENSE.txt for license information.
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
//
//===----------------------------------------------------------------------===//
//
// This file contains the definitions of the IA-64 MCAsmInfo classes.
//
//===----------------------------------------------------------------------===//

#include "IA64MCAsmInfo.h"
#include "llvm/ADT/Enum.h"
#include "llvm/MC/MCExpr.h"

using namespace llvm;

// Image-relative symbol references used by Windows IA-64 .pdata/.xdata tables.
constexpr EnumStringDef<MCAsmInfo::AtSpecifierKind> COFFAtSpecifierDefs[] = {
    {{"IMGREL"}, MCSymbolRefExpr::VK_COFF_IMGREL32},
};
constexpr auto COFFAtSpecifiers = BUILD_ENUM_STRINGS(COFFAtSpecifierDefs);

IA64ELFMCAsmInfo::IA64ELFMCAsmInfo(const Triple &TT,
                                   const MCTargetOptions &Options)
    : MCAsmInfoELF(TT, Options) {
  CodePointerSize = 8;
  CalleeSaveStackSlotSize = 8;
  IsLittleEndian = true;
  MaxInstLength = 16;
  MinInstAlignment = 16;
  CommentString = "//";
  SupportsDebugInformation = true;
}

IA64WinCOFFMCAsmInfo::IA64WinCOFFMCAsmInfo(const Triple & /*TT*/,
                                           const MCTargetOptions &Options)
    : MCAsmInfoMicrosoft(Options) {
  CodePointerSize = 8;
  CalleeSaveStackSlotSize = 8;
  IsLittleEndian = true;
  MaxInstLength = 16;
  MinInstAlignment = 16;
  CommentString = "//";
  InternalSymbolPrefix = ".L";
  WinEHEncodingType = WinEH::EncodingType::IA64;
  initializeAtSpecifiers(COFFAtSpecifiers);
}
