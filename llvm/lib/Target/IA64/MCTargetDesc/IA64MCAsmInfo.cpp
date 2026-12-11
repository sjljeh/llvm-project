//===-- IA64MCAsmInfo.cpp - IA-64 Asm Properties --------------------------===//
//
// Part of the LLVM Project, under the Apache License v2.0 with LLVM Exceptions.
// See https://llvm.org/LICENSE.txt for license information.
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
//
//===----------------------------------------------------------------------===//
//
// This file contains the definitions of the IA-64 MCAsmInfo classes, including
// relocation specifier printing and evaluation for ELF and Windows PE/COFF.
//
//===----------------------------------------------------------------------===//

#include "IA64MCAsmInfo.h"
#include "IA64BaseInfo.h"
#include "llvm/ADT/Enum.h"
#include "llvm/MC/MCExpr.h"
#include "llvm/MC/MCValue.h"
#include "llvm/Support/ErrorHandling.h"
#include "llvm/Support/raw_ostream.h"

using namespace llvm;

static void printIA64SpecifierExpr(const MCAsmInfo &MAI, raw_ostream &OS,
                                   const MCSpecifierExpr &Expr) {
  auto S = static_cast<IA64::Specifier>(Expr.getSpecifier());
  switch (S) {
  case IA64::S_None:
    MAI.printExpr(OS, *Expr.getSubExpr());
    return;
  case IA64::S_GPREL:
    OS << "@gprel(";
    MAI.printExpr(OS, *Expr.getSubExpr());
    OS << ')';
    return;
  case IA64::S_LTOFF:
    OS << "@ltoff(";
    MAI.printExpr(OS, *Expr.getSubExpr());
    OS << ')';
    return;
  case IA64::S_LTOFFX:
    OS << "@ltoffx(";
    MAI.printExpr(OS, *Expr.getSubExpr());
    OS << ')';
    return;
  case IA64::S_FPTR:
    OS << "@fptr(";
    MAI.printExpr(OS, *Expr.getSubExpr());
    OS << ')';
    return;
  case IA64::S_LTOFF_FPTR:
    OS << "@ltoff(@fptr(";
    MAI.printExpr(OS, *Expr.getSubExpr());
    OS << "))";
    return;
  case IA64::S_IMGREL:
    OS << "@imagerel(";
    MAI.printExpr(OS, *Expr.getSubExpr());
    OS << ')';
    return;
  case IA64::S_SECREL:
    OS << "@secrel(";
    MAI.printExpr(OS, *Expr.getSubExpr());
    OS << ')';
    return;
  case IA64::S_SEGREL:
    OS << "@segrel(";
    MAI.printExpr(OS, *Expr.getSubExpr());
    OS << ')';
    return;
  case IA64::S_TPREL:
    OS << "@tprel(";
    MAI.printExpr(OS, *Expr.getSubExpr());
    OS << ')';
    return;
  case IA64::S_LTOFF_TPREL:
    OS << "@ltoff(@tprel(";
    MAI.printExpr(OS, *Expr.getSubExpr());
    OS << "))";
    return;
  case IA64::S_DTPMOD:
    OS << "@dtpmod(";
    MAI.printExpr(OS, *Expr.getSubExpr());
    OS << ')';
    return;
  case IA64::S_DTPREL:
    OS << "@dtprel(";
    MAI.printExpr(OS, *Expr.getSubExpr());
    OS << ')';
    return;
  case IA64::S_LTOFF_DTPMOD:
    OS << "@ltoff(@dtpmod(";
    MAI.printExpr(OS, *Expr.getSubExpr());
    OS << "))";
    return;
  case IA64::S_LTOFF_DTPREL:
    OS << "@ltoff(@dtprel(";
    MAI.printExpr(OS, *Expr.getSubExpr());
    OS << "))";
    return;
  case IA64::S_PLTOFF:
    OS << "@pltoff(";
    MAI.printExpr(OS, *Expr.getSubExpr());
    OS << ')';
    return;
  case IA64::S_IPLT:
    OS << "@iplt(";
    MAI.printExpr(OS, *Expr.getSubExpr());
    OS << ')';
    return;
  case IA64::S_PCREL:
    OS << "@pcrel(";
    MAI.printExpr(OS, *Expr.getSubExpr());
    OS << ')';
    return;
  case IA64::S_SECTION:
    OS << "@section(";
    MAI.printExpr(OS, *Expr.getSubExpr());
    OS << ')';
    return;
  case IA64::S_SREL:
    OS << "@srel(";
    MAI.printExpr(OS, *Expr.getSubExpr());
    OS << ')';
    return;
  case IA64::S_LTV:
    OS << "@ltv(";
    MAI.printExpr(OS, *Expr.getSubExpr());
    OS << ')';
    return;
  }
  llvm_unreachable("invalid IA-64 relocation specifier");
}

static bool evaluateIA64SpecifierExpr(const MCSpecifierExpr &E, MCValue &Res,
                                      const MCAssembler *Asm) {
  if (!E.getSubExpr()->evaluateAsRelocatable(Res, Asm))
    return false;

  uint32_t Outer = E.getSpecifier();
  uint32_t Inner = Res.getSpecifier();
  if (Outer == IA64::S_LTOFF && Inner != IA64::S_None) {
    switch (static_cast<IA64::Specifier>(Inner)) {
    case IA64::S_FPTR:
      Res.setSpecifier(IA64::S_LTOFF_FPTR);
      return !Res.getSubSym();
    case IA64::S_TPREL:
      Res.setSpecifier(IA64::S_LTOFF_TPREL);
      return !Res.getSubSym();
    case IA64::S_DTPMOD:
      Res.setSpecifier(IA64::S_LTOFF_DTPMOD);
      return !Res.getSubSym();
    case IA64::S_DTPREL:
      Res.setSpecifier(IA64::S_LTOFF_DTPREL);
      return !Res.getSubSym();
    default:
      break;
    }
  }

  Res.setSpecifier(Outer);
  return !Res.getSubSym();
}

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
  IsLittleEndian = TT.isLittleEndian();
  MaxInstLength = 16;
  MinInstAlignment = 16;
  CommentString = "//";
  SupportsDebugInformation = true;
  SpecifierExprPrintFn = printIA64SpecifierExpr;
  SpecifierExprEvaluateFn = evaluateIA64SpecifierExpr;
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
  // Windows IA-64 prefixes function code-entry symbols with `.` (e.g., `.LoadLibraryA`),
  // so `.L` would collide with any function starting with `L`. Use `$L` instead.
  InternalSymbolPrefix = "$L";
  SupportsDebugInformation = true;
  AllowQuestionAtStartOfIdentifier = true;
  WinEHEncodingType = WinEH::EncodingType::IA64;
  initializeAtSpecifiers(COFFAtSpecifiers);
  SpecifierExprPrintFn = printIA64SpecifierExpr;
  SpecifierExprEvaluateFn = evaluateIA64SpecifierExpr;
}
