//===-- AlphaWinCOFFObjectWriter.cpp - Alpha WinCOFF Writer ---------------===//
//
// Part of the LLVM Project, under the Apache License v2.0 with LLVM Exceptions.
// See https://llvm.org/LICENSE.txt for license information.
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
//
//===----------------------------------------------------------------------===//

#include "AlphaMCTargetDesc.h"
#include "llvm/BinaryFormat/COFF.h"
#include "llvm/MC/MCAsmBackend.h"
#include "llvm/MC/MCContext.h"
#include "llvm/MC/MCExpr.h"
#include "llvm/MC/MCFixup.h"
#include "llvm/MC/MCValue.h"
#include "llvm/MC/MCWinCOFFObjectWriter.h"

using namespace llvm;

namespace {

class AlphaWinCOFFObjectWriter : public MCWinCOFFObjectTargetWriter {
public:
  AlphaWinCOFFObjectWriter(unsigned Machine)
      : MCWinCOFFObjectTargetWriter(Machine) {}

  bool isMetadataRelocation(unsigned Type) const override {
    return Type == COFF::IMAGE_REL_ALPHA_PAIR ||
           Type == COFF::IMAGE_REL_ALPHA_MATCH;
  }

  std::optional<COFF::relocation>
  getTrailingRelocation(MCContext &Ctx, const MCAssembler &Asm,
                        const MCFragment &F, const MCFixup &Fixup,
                        const MCValue &Target, unsigned Type, uint32_t RelocVA,
                        uint64_t &FixedValue) const override {
    switch (Type) {
    case COFF::IMAGE_REL_ALPHA_REFHI:
    case COFF::IMAGE_REL_ALPHA_SECRELHI:
    case COFF::IMAGE_REL_ALPHA_GPRELHI:
    case COFF::IMAGE_REL_ALPHA_REFQ3:
    case COFF::IMAGE_REL_ALPHA_REFQ2:
      break;
    default:
      return std::nullopt;
    }
    COFF::relocation PairReloc;
    PairReloc.VirtualAddress = RelocVA;
    bool IsFull32Addend =
        getMachine() == COFF::IMAGE_FILE_MACHINE_ALPHA64 &&
        Type == COFF::IMAGE_REL_ALPHA_REFQ3;
    PairReloc.SymbolTableIndex =
        IsFull32Addend ? static_cast<uint32_t>(FixedValue)
                       : (FixedValue & 0xffff);
    PairReloc.Type = COFF::IMAGE_REL_ALPHA_PAIR;
    return PairReloc;
  }

  unsigned getRelocType(MCContext &Ctx, const MCValue &Target,
                        const MCFixup &Fixup, bool IsCrossSection,
                        const MCAsmBackend &MAB) const override {
    if (mc::isRelocation(Fixup.getKind())) {
      Ctx.reportError(Fixup.getLoc(),
                      "ELF relocation specifier unsupported on COFF targets");
      return COFF::IMAGE_REL_ALPHA_ABSOLUTE;
    }

    switch (Fixup.getKind()) {
    default:
      Ctx.reportError(Fixup.getLoc(), "unsupported relocation type");
      return COFF::IMAGE_REL_ALPHA_ABSOLUTE;
    case FK_Data_4:
      if (Fixup.isPCRel()) {
        Ctx.reportError(Fixup.getLoc(),
                        "32-bit PC-relative data relocations unsupported on "
                        "Alpha COFF targets");
        return COFF::IMAGE_REL_ALPHA_ABSOLUTE;
      }
      switch (Target.getSpecifier()) {
      default:
        Ctx.reportError(Fixup.getLoc(),
                        "relocation specifier unsupported on COFF targets");
        return COFF::IMAGE_REL_ALPHA_ABSOLUTE;
      case 0:
        return COFF::IMAGE_REL_ALPHA_REFLONG;
      case MCSymbolRefExpr::VK_COFF_IMGREL32:
        return COFF::IMAGE_REL_ALPHA_REFLONGNB;
      }
    case Alpha::fixup_Alpha_Branch:
      return COFF::IMAGE_REL_ALPHA_BRADDR;
    case Alpha::fixup_Alpha_HINT:
      return COFF::IMAGE_REL_ALPHA_HINT;
    case Alpha::fixup_Alpha_REFHI:
      return COFF::IMAGE_REL_ALPHA_REFHI;
    case Alpha::fixup_Alpha_REFLO:
      return COFF::IMAGE_REL_ALPHA_REFLO;
    case Alpha::fixup_Alpha_REFQ3:
      return COFF::IMAGE_REL_ALPHA_REFQ3;
    case Alpha::fixup_Alpha_REFQ2:
      return COFF::IMAGE_REL_ALPHA_REFQ2;
    case Alpha::fixup_Alpha_REFQ1:
      return COFF::IMAGE_REL_ALPHA_REFQ1;
    case Alpha::fixup_Alpha_SECRELHI:
      return COFF::IMAGE_REL_ALPHA_SECRELHI;
    case Alpha::fixup_Alpha_SECRELLO:
      return COFF::IMAGE_REL_ALPHA_SECRELLO;
    case FK_Data_8:
      if (Fixup.isPCRel()) {
        Ctx.reportError(Fixup.getLoc(),
                        "64-bit PC-relative data relocations unsupported on "
                        "Alpha COFF targets");
        return COFF::IMAGE_REL_ALPHA_ABSOLUTE;
      }
      if (Target.getSpecifier() != 0) {
        Ctx.reportError(Fixup.getLoc(),
                        "relocation specifier unsupported on COFF targets");
        return COFF::IMAGE_REL_ALPHA_ABSOLUTE;
      }
      return COFF::IMAGE_REL_ALPHA_REFQUAD;
    case FK_SecRel_2:
      return COFF::IMAGE_REL_ALPHA_SECTION;
    case FK_SecRel_4:
      return COFF::IMAGE_REL_ALPHA_SECREL;
    }
  }
};

} // end anonymous namespace

std::unique_ptr<MCObjectTargetWriter>
llvm::createAlphaWinCOFFObjectWriter(unsigned Machine) {
  return std::make_unique<AlphaWinCOFFObjectWriter>(Machine);
}
