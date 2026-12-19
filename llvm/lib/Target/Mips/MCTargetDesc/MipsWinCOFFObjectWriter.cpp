//===- MipsWinCOFFObjectWriter.cpp------------------------------*- C++ -*-===//
//
// Part of the LLVM Project, under the Apache License v2.0 with LLVM Exceptions.
// See https://llvm.org/LICENSE.txt for license information.
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
//
//===---------------------------------------------------------------------===//

#include "MCTargetDesc/MipsFixupKinds.h"
#include "MCTargetDesc/MipsMCAsmInfo.h"
#include "MCTargetDesc/MipsMCTargetDesc.h"
#include "llvm/BinaryFormat/COFF.h"
#include "llvm/MC/MCContext.h"
#include "llvm/MC/MCExpr.h"
#include "llvm/MC/MCValue.h"
#include "llvm/MC/MCWinCOFFObjectWriter.h"

using namespace llvm;

namespace {

class MipsWinCOFFObjectWriter : public MCWinCOFFObjectTargetWriter {
public:
  MipsWinCOFFObjectWriter();

  unsigned getRelocType(MCContext &Ctx, const MCValue &Target,
                        const MCFixup &Fixup, bool IsCrossSection,
                        const MCAsmBackend &MAB) const override;

  bool isMetadataRelocation(unsigned Type) const override {
    return Type == COFF::IMAGE_REL_MIPS_PAIR;
  }

  std::optional<COFF::relocation>
  getTrailingRelocation(MCContext &Ctx, const MCAssembler &Asm,
                        const MCFragment &F, const MCFixup &Fixup,
                        const MCValue &Target, unsigned Type, uint32_t RelocVA,
                        uint64_t &FixedValue) const override {
    if (Type != COFF::IMAGE_REL_MIPS_REFHI &&
        Type != COFF::IMAGE_REL_MIPS_SECRELHI)
      return std::nullopt;
    COFF::relocation PairReloc;
    PairReloc.VirtualAddress = RelocVA;
    PairReloc.SymbolTableIndex = FixedValue & 0xffff;
    PairReloc.Type = COFF::IMAGE_REL_MIPS_PAIR;
    return PairReloc;
  }
};

} // end anonymous namespace

MipsWinCOFFObjectWriter::MipsWinCOFFObjectWriter()
    : MCWinCOFFObjectTargetWriter(COFF::IMAGE_FILE_MACHINE_R4000) {}

unsigned MipsWinCOFFObjectWriter::getRelocType(MCContext &Ctx,
                                               const MCValue &Target,
                                               const MCFixup &Fixup,
                                               bool IsCrossSection,
                                               const MCAsmBackend &MAB) const {
  unsigned FixupKind = Fixup.getKind();

  switch (FixupKind) {
  case FK_Data_4:
    switch (Target.getSpecifier()) {
    default:
      Ctx.reportError(Fixup.getLoc(),
                      "relocation specifier unsupported on COFF targets");
      return COFF::IMAGE_REL_MIPS_ABSOLUTE;
    case Mips::S_None:
      return COFF::IMAGE_REL_MIPS_REFWORD;
    case MCSymbolRefExpr::VK_COFF_IMGREL32:
      return COFF::IMAGE_REL_MIPS_REFWORDNB;
    }
  case FK_SecRel_2:
    return COFF::IMAGE_REL_MIPS_SECTION;
  case FK_SecRel_4:
    return COFF::IMAGE_REL_MIPS_SECREL;
  case Mips::fixup_Mips_26:
    return COFF::IMAGE_REL_MIPS_JMPADDR;
  case Mips::fixup_Mips_HI16:
    if (Target.getSpecifier() == Mips::S_SECREL_HI)
      return COFF::IMAGE_REL_MIPS_SECRELHI;
    return COFF::IMAGE_REL_MIPS_REFHI;
  case Mips::fixup_Mips_LO16:
    if (Target.getSpecifier() == Mips::S_SECREL_LO)
      return COFF::IMAGE_REL_MIPS_SECRELLO;
    return COFF::IMAGE_REL_MIPS_REFLO;
  case Mips::fixup_Mips_GPREL16:
    return COFF::IMAGE_REL_MIPS_GPREL;
  case Mips::fixup_Mips_LITERAL:
    return COFF::IMAGE_REL_MIPS_LITERAL;
  default:
    Ctx.reportError(Fixup.getLoc(), "unsupported relocation type");
    return COFF::IMAGE_REL_MIPS_REFWORD;
  }
}

std::unique_ptr<MCObjectTargetWriter> llvm::createMipsWinCOFFObjectWriter() {
  return std::make_unique<MipsWinCOFFObjectWriter>();
}
