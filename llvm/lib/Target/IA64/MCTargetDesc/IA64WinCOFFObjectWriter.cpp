//===-- IA64WinCOFFObjectWriter.cpp - IA-64 WinCOFF Object Writer ---------===//
//
// Part of the LLVM Project, under the Apache License v2.0 with LLVM Exceptions.
// See https://llvm.org/LICENSE.txt for license information.
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
//
//===----------------------------------------------------------------------===//
//
// Maps IA-64 MCFixup kinds and MCSpecifierExpr specifiers to Windows PE/COFF
// IMAGE_REL_IA64_* relocation types, and signals when a trailing
// IMAGE_REL_IA64_ADDEND relocation record is required for non-zero addends.
//
//===----------------------------------------------------------------------===//

#include "IA64BaseInfo.h"
#include "IA64FixupKinds.h"
#include "IA64MCTargetDesc.h"
#include "llvm/BinaryFormat/COFF.h"
#include "llvm/MC/MCAsmBackend.h"
#include "llvm/MC/MCContext.h"
#include "llvm/MC/MCExpr.h"
#include "llvm/MC/MCFixup.h"
#include "llvm/MC/MCValue.h"
#include "llvm/MC/MCWinCOFFObjectWriter.h"
#include "llvm/Support/MathExtras.h"

using namespace llvm;

namespace {

class IA64WinCOFFObjectWriter final : public MCWinCOFFObjectTargetWriter {
public:
  IA64WinCOFFObjectWriter()
      : MCWinCOFFObjectTargetWriter(COFF::IMAGE_FILE_MACHINE_IA64) {}

  bool isMetadataRelocation(unsigned Type) const override {
    return Type == COFF::IMAGE_REL_IA64_ADDEND;
  }

  std::optional<COFF::relocation>
  getTrailingRelocation(MCContext &Ctx, const MCAssembler &Asm,
                        const MCFragment &F, const MCFixup &Fixup,
                        const MCValue &Target, unsigned Type, uint32_t RelocVA,
                        uint64_t &FixedValue) const override {
    if (FixedValue == 0)
      return std::nullopt;

    // Per the Microsoft PE/COFF specification, IMAGE_REL_IA64_ADDEND is valid
    // only immediately following a non-branch instruction relocation
    // (VirtualAddress carries the 32-bit signed addend, SymbolTableIndex carries
    // its sign extension). Branch relocations (PCREL21*, PCREL60*),
    // span-dependent hints (SREL14, SREL22), and data relocations (DIR32,
    // DIR64, DIR32NB, SECREL32, GPREL32, SREL32) must not emit
    // IMAGE_REL_IA64_ADDEND.
    switch (Type) {
    case COFF::IMAGE_REL_IA64_IMM14:
    case COFF::IMAGE_REL_IA64_IMM22:
    case COFF::IMAGE_REL_IA64_IMM64:
    case COFF::IMAGE_REL_IA64_GPREL22:
    case COFF::IMAGE_REL_IA64_LTOFF22:
    case COFF::IMAGE_REL_IA64_SECREL22:
    case COFF::IMAGE_REL_IA64_SECREL64I:
    case COFF::IMAGE_REL_IA64_IMMGPREL64:
      break;
    default:
      return std::nullopt;
    }

    int64_t SignedAddend = static_cast<int64_t>(FixedValue);
    if (!isInt<32>(SignedAddend)) {
      Ctx.reportError(Fixup.getLoc(),
                      "IA-64 COFF relocation addend out of range");
      FixedValue = 0;
      return std::nullopt;
    }

    COFF::relocation AddendReloc;
    AddendReloc.Type = COFF::IMAGE_REL_IA64_ADDEND;
    AddendReloc.VirtualAddress = static_cast<uint32_t>(FixedValue);
    AddendReloc.SymbolTableIndex = SignedAddend < 0 ? 0xFFFFFFFFU : 0U;
    FixedValue = 0;
    return AddendReloc;
  }

  unsigned getRelocType(MCContext &Ctx, const MCValue &Target,
                        const MCFixup &Fixup, bool IsCrossSection,
                        const MCAsmBackend &MAB) const override {
    if (mc::isRelocation(Fixup.getKind())) {
      Ctx.reportError(Fixup.getLoc(),
                      "ELF relocation specifier unsupported on COFF targets");
      return COFF::IMAGE_REL_IA64_ABSOLUTE;
    }

    uint32_t Spec = Target.getSpecifier();

    // Instruction fixups do not support cross-section symbol differences on
    // Windows IA-64 COFF.
    if (IsCrossSection && Fixup.getKind() >= FirstTargetFixupKind) {
      Ctx.reportError(
          Fixup.getLoc(),
          "cross-section symbol subtraction unsupported on IA-64 COFF "
          "instruction relocations");
      return COFF::IMAGE_REL_IA64_ABSOLUTE;
    }

    switch (Fixup.getKind()) {
    case FK_NONE:
      return COFF::IMAGE_REL_IA64_ABSOLUTE;
    case FK_Data_2:
      if (Spec == IA64::S_SECTION)
        return COFF::IMAGE_REL_IA64_SECTION;
      Ctx.reportError(Fixup.getLoc(),
                      "unsupported 16-bit relocation on IA-64 COFF");
      return COFF::IMAGE_REL_IA64_ABSOLUTE;
    case FK_Data_4:
      if (Fixup.isPCRel() || IsCrossSection) {
        Ctx.reportError(
            Fixup.getLoc(),
            "32-bit PC-relative or cross-section data relocations unsupported "
            "on IA-64 COFF");
        return COFF::IMAGE_REL_IA64_ABSOLUTE;
      }
      if (Spec == 0)
        return COFF::IMAGE_REL_IA64_DIR32;
      if (Spec == IA64::S_IMGREL || Spec == MCSymbolRefExpr::VK_COFF_IMGREL32)
        return COFF::IMAGE_REL_IA64_DIR32NB;
      if (Spec == IA64::S_SECREL)
        return COFF::IMAGE_REL_IA64_SECREL32;
      if (Spec == IA64::S_GPREL)
        return COFF::IMAGE_REL_IA64_GPREL32;
      if (Spec == IA64::S_SREL)
        return COFF::IMAGE_REL_IA64_SREL32;
      Ctx.reportError(Fixup.getLoc(),
                      "unsupported 32-bit relocation specifier on IA-64 COFF");
      return COFF::IMAGE_REL_IA64_ABSOLUTE;

    case FK_Data_8:
      if (Fixup.isPCRel() || IsCrossSection) {
        Ctx.reportError(
            Fixup.getLoc(),
            "64-bit PC-relative or cross-section data relocations unsupported "
            "on IA-64 COFF");
        return COFF::IMAGE_REL_IA64_ABSOLUTE;
      }
      if (Spec == 0 || Spec == IA64::S_FPTR)
        return COFF::IMAGE_REL_IA64_DIR64;
      Ctx.reportError(Fixup.getLoc(),
                      "unsupported 64-bit relocation specifier on IA-64 COFF");
      return COFF::IMAGE_REL_IA64_ABSOLUTE;

    case FK_SecRel_2:
      return COFF::IMAGE_REL_IA64_SECTION;
    case FK_SecRel_4:
      return COFF::IMAGE_REL_IA64_SECREL32;

    // Instruction fixups.
    case IA64::fixup_ia64_imm14:
      return COFF::IMAGE_REL_IA64_IMM14;
    case IA64::fixup_ia64_imm22:
      return COFF::IMAGE_REL_IA64_IMM22;
    case IA64::fixup_ia64_imm64:
      return COFF::IMAGE_REL_IA64_IMM64;
    case IA64::fixup_ia64_pcrel21b:
    case IA64::fixup_ia64_pcrel21bi:
      return COFF::IMAGE_REL_IA64_PCREL21B;
    case IA64::fixup_ia64_pcrel21m:
      return COFF::IMAGE_REL_IA64_PCREL21M;
    case IA64::fixup_ia64_pcrel21f:
      return COFF::IMAGE_REL_IA64_PCREL21F;
    case IA64::fixup_ia64_gprel22:
      return COFF::IMAGE_REL_IA64_GPREL22;
    case IA64::fixup_ia64_ltoff22:
    case IA64::fixup_ia64_ltoff_fptr22:
      // Windows IA-64 function symbols are Plabels, so @ltoff(@fptr(fn))
      // and @ltoff(fn) both lower to IMAGE_REL_IA64_LTOFF22.
      return COFF::IMAGE_REL_IA64_LTOFF22;
    case IA64::fixup_ia64_secrel22:
      return COFF::IMAGE_REL_IA64_SECREL22;
    case IA64::fixup_ia64_secrel64i:
      return COFF::IMAGE_REL_IA64_SECREL64I;
    case IA64::fixup_ia64_srel14:
      return COFF::IMAGE_REL_IA64_SREL14;
    case IA64::fixup_ia64_srel22:
      return COFF::IMAGE_REL_IA64_SREL22;
    case IA64::fixup_ia64_pcrel60b:
      return COFF::IMAGE_REL_IA64_PCREL60B;
    case IA64::fixup_ia64_pcrel60x:
      return COFF::IMAGE_REL_IA64_PCREL60X;
    case IA64::fixup_ia64_pcrel60f:
      return COFF::IMAGE_REL_IA64_PCREL60F;
    case IA64::fixup_ia64_pcrel60i:
      return COFF::IMAGE_REL_IA64_PCREL60I;
    case IA64::fixup_ia64_pcrel60m:
      return COFF::IMAGE_REL_IA64_PCREL60M;
    case IA64::fixup_ia64_immgprel64:
    case IA64::fixup_ia64_gprel64i:
      return COFF::IMAGE_REL_IA64_IMMGPREL64;

    default:
      Ctx.reportError(Fixup.getLoc(),
                      "unsupported IA-64 Windows COFF relocation");
      return COFF::IMAGE_REL_IA64_ABSOLUTE;
    }
  }
};

} // end anonymous namespace

std::unique_ptr<MCObjectTargetWriter> llvm::createIA64WinCOFFObjectWriter() {
  return std::make_unique<IA64WinCOFFObjectWriter>();
}
