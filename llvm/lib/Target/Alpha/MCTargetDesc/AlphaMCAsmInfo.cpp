//===-- AlphaMCAsmInfo.cpp - Alpha asm properties ---------------*- C++ -*-===//
//
//                     The LLVM Compiler Infrastructure
//
// This file is distributed under the University of Illinois Open Source
// License. See LICENSE.TXT for details.
//
//===----------------------------------------------------------------------===//
//
// This file contains the declarations of the AlphaMCAsmInfo properties.
//
//===----------------------------------------------------------------------===//

#include "AlphaMCAsmInfo.h"
#include "AlphaMCTargetDesc.h"
#include "llvm/ADT/Enum.h"
#include "llvm/MC/MCAssembler.h"
#include "llvm/MC/MCExpr.h"
#include "llvm/MC/MCValue.h"
#include "llvm/Support/ErrorHandling.h"
using namespace llvm;

static StringRef getAlphaSpecifierName(uint16_t Specifier) {
  switch (static_cast<Alpha::Specifier>(Specifier)) {
  case Alpha::S_LITERAL:
    return "literal";
  case Alpha::S_LITUSE_ADDR:
    return "lituse_addr";
  case Alpha::S_LITUSE_BASE:
    return "lituse_base";
  case Alpha::S_LITUSE_BYTOFF:
    return "lituse_bytoff";
  case Alpha::S_LITUSE_JSR:
    return "lituse_jsr";
  case Alpha::S_LITUSE_TLSGD:
    return "lituse_tlsgd";
  case Alpha::S_LITUSE_TLSLDM:
    return "lituse_tlsldm";
  case Alpha::S_LITUSE_JSRDIRECT:
    return "lituse_jsrdirect";
  case Alpha::S_GPDISP:
    return "gpdisp";
  case Alpha::S_GPRELHIGH:
    return "gprelhigh";
  case Alpha::S_GPRELLOW:
    return "gprellow";
  case Alpha::S_GPREL16:
    return "gprel";
  case Alpha::S_GPREL32:
    return "gprel32";
  case Alpha::S_BRSGP:
    return "samegp";
  case Alpha::S_TLSGD:
    return "tlsgd";
  case Alpha::S_TLSLDM:
    return "tlsldm";
  case Alpha::S_GOTDTPREL:
    return "gotdtprel";
  case Alpha::S_DTPRELHI:
    return "dtprelhi";
  case Alpha::S_DTPRELLO:
    return "dtprello";
  case Alpha::S_DTPREL16:
    return "dtprel";
  case Alpha::S_GOTTPREL:
    return "gottprel";
  case Alpha::S_TPRELHI:
    return "tprelhi";
  case Alpha::S_TPRELLO:
    return "tprello";
  case Alpha::S_TPREL16:
    return "tprel";
  case Alpha::S_REFQ3:
    return "refq3";
  case Alpha::S_REFQ2:
    return "refq2";
  case Alpha::S_REFQ1:
    return "refq1";
  case Alpha::S_SECRELHI:
    return "secrelhi";
  case Alpha::S_SECRELLO:
    return "secrello";
  case Alpha::S_None:
    break;
  }
  llvm_unreachable("invalid Alpha relocation specifier");
}

AlphaMCAsmInfo::AlphaMCAsmInfo(const Triple &TT, const MCTargetOptions &Options)
    : MCAsmInfoELF(TT, Options) {
  AlignmentIsInBytes = false;
  WeakRefDirective = "\t.weak\t";
  if (TT.isOSBinFormatELF()) {
    CodePointerSize = 8;
    CalleeSaveStackSlotSize = 8;
    SupportsDebugInformation = true;
  }
  SpecifierExprPrintFn = [](const MCAsmInfo &MAI, raw_ostream &OS,
                            const MCSpecifierExpr &Expr) {
    MAI.printExpr(OS, *Expr.getSubExpr());
    OS << '!' << getAlphaSpecifierName(Expr.getSpecifier());
  };
}

// Image-relative references for COFF directives.
constexpr EnumStringDef<MCAsmInfo::AtSpecifierKind> COFFAtSpecifierDefs[] = {
    {{"IMGREL"}, MCSymbolRefExpr::VK_COFF_IMGREL32},
};
constexpr auto COFFAtSpecifiers = BUILD_ENUM_STRINGS(COFFAtSpecifierDefs);

AlphaMCAsmInfoMicrosoftCOFF::AlphaMCAsmInfoMicrosoftCOFF(
    const Triple &TT, const MCTargetOptions &Options)
    : MCAsmInfoMicrosoft(Options) {
  CodePointerSize = TT.isArch32Bit() ? 4 : 8;
  CalleeSaveStackSlotSize = 8;
  AlignmentIsInBytes = false;
  InternalSymbolPrefix = ".L";
  WeakRefDirective = "\t.weak\t";
  initializeAtSpecifiers(COFFAtSpecifiers);
  WinEHEncodingType = TT.isArch32Bit() ? WinEH::EncodingType::Alpha
                                       : WinEH::EncodingType::Alpha64;
  SpecifierExprPrintFn = [](const MCAsmInfo &MAI, raw_ostream &OS,
                            const MCSpecifierExpr &Expr) {
    MAI.printExpr(OS, *Expr.getSubExpr());
    OS << '!' << getAlphaSpecifierName(Expr.getSpecifier());
  };
}
