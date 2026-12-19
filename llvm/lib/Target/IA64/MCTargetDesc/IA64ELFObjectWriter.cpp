//===-- IA64ELFObjectWriter.cpp - IA-64 ELF Object Writer -----------------===//
//
// Part of the LLVM Project, under the Apache License v2.0 with LLVM Exceptions.
// See https://llvm.org/LICENSE.txt for license information.
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
//
//===----------------------------------------------------------------------===//
//
// Maps IA-64 MCFixup kinds and MCSpecifierExpr specifiers to Intel Itanium
// System V ELF psABI relocation types (R_IA_64_*).
//
//===----------------------------------------------------------------------===//

#include "IA64BaseInfo.h"
#include "IA64FixupKinds.h"
#include "IA64MCTargetDesc.h"
#include "llvm/ADT/Twine.h"
#include "llvm/BinaryFormat/ELF.h"
#include "llvm/MC/MCELFObjectWriter.h"
#include "llvm/MC/MCFixup.h"
#include "llvm/MC/MCSymbolELF.h"
#include "llvm/MC/MCValue.h"
#include "llvm/TargetParser/Triple.h"

using namespace llvm;

namespace {

class IA64ELFObjectWriter final : public MCELFObjectTargetWriter {
  bool IsLittleEndian;

  unsigned selectEndianReloc(unsigned LSBReloc, unsigned MSBReloc) const {
    return IsLittleEndian ? LSBReloc : MSBReloc;
  }

public:
  IA64ELFObjectWriter(uint8_t OSABI, bool IsLittleEndian)
      : MCELFObjectTargetWriter(/*Is64Bit=*/true, OSABI, ELF::EM_IA_64,
                                /*HasRelocationAddend=*/true),
        IsLittleEndian(IsLittleEndian) {}

  bool needsRelocateWithSymbol(const MCValue &, unsigned Type) const override {
    switch (Type) {
    case ELF::R_IA_64_LTOFF22:
    case ELF::R_IA_64_LTOFF22X:
    case ELF::R_IA_64_LTOFF64I:
    case ELF::R_IA_64_LDXMOV:
    case ELF::R_IA_64_FPTR64I:
    case ELF::R_IA_64_FPTR32LSB:
    case ELF::R_IA_64_FPTR32MSB:
    case ELF::R_IA_64_FPTR64LSB:
    case ELF::R_IA_64_FPTR64MSB:
    case ELF::R_IA_64_LTOFF_FPTR22:
    case ELF::R_IA_64_LTOFF_FPTR64I:
    case ELF::R_IA_64_LTOFF_FPTR32LSB:
    case ELF::R_IA_64_LTOFF_FPTR32MSB:
    case ELF::R_IA_64_LTOFF_FPTR64LSB:
    case ELF::R_IA_64_LTOFF_FPTR64MSB:
    case ELF::R_IA_64_PLTOFF22:
    case ELF::R_IA_64_PLTOFF64I:
    case ELF::R_IA_64_PLTOFF64LSB:
    case ELF::R_IA_64_PLTOFF64MSB:
    case ELF::R_IA_64_IPLTLSB:
    case ELF::R_IA_64_IPLTMSB:
    case ELF::R_IA_64_PCREL21B:
    case ELF::R_IA_64_PCREL60B:
    case ELF::R_IA_64_TPREL14:
    case ELF::R_IA_64_TPREL22:
    case ELF::R_IA_64_TPREL64I:
    case ELF::R_IA_64_TPREL64LSB:
    case ELF::R_IA_64_TPREL64MSB:
    case ELF::R_IA_64_LTOFF_TPREL22:
    case ELF::R_IA_64_DTPMOD64LSB:
    case ELF::R_IA_64_DTPMOD64MSB:
    case ELF::R_IA_64_LTOFF_DTPMOD22:
    case ELF::R_IA_64_DTPREL14:
    case ELF::R_IA_64_DTPREL22:
    case ELF::R_IA_64_DTPREL64I:
    case ELF::R_IA_64_DTPREL32LSB:
    case ELF::R_IA_64_DTPREL32MSB:
    case ELF::R_IA_64_DTPREL64LSB:
    case ELF::R_IA_64_DTPREL64MSB:
    case ELF::R_IA_64_LTOFF_DTPREL22:
      return true;
    default:
      return false;
    }
  }

  unsigned getRelocType(const MCFixup &Fixup, const MCValue &Target,
                        bool IsPCRel) const override {
    auto Spec = static_cast<IA64::Specifier>(Target.getSpecifier());
    switch (Fixup.getKind()) {
    case FK_NONE:
      return ELF::R_IA_64_NONE;
    case FK_SecRel_4:
      return selectEndianReloc(ELF::R_IA_64_SECREL32LSB,
                               ELF::R_IA_64_SECREL32MSB);
    case FK_SecRel_8:
      return selectEndianReloc(ELF::R_IA_64_SECREL64LSB,
                               ELF::R_IA_64_SECREL64MSB);
    case FK_Data_4:
      switch (Spec) {
      case IA64::S_None:
        return IsPCRel
                   ? selectEndianReloc(ELF::R_IA_64_PCREL32LSB,
                                       ELF::R_IA_64_PCREL32MSB)
                   : selectEndianReloc(ELF::R_IA_64_DIR32LSB,
                                       ELF::R_IA_64_DIR32MSB);
      case IA64::S_GPREL:
        return selectEndianReloc(ELF::R_IA_64_GPREL32LSB,
                                 ELF::R_IA_64_GPREL32MSB);
      case IA64::S_FPTR:
        return selectEndianReloc(ELF::R_IA_64_FPTR32LSB,
                                 ELF::R_IA_64_FPTR32MSB);
      case IA64::S_LTOFF_FPTR:
        return selectEndianReloc(ELF::R_IA_64_LTOFF_FPTR32LSB,
                                 ELF::R_IA_64_LTOFF_FPTR32MSB);
      case IA64::S_SEGREL:
        return selectEndianReloc(ELF::R_IA_64_SEGREL32LSB,
                                 ELF::R_IA_64_SEGREL32MSB);
      case IA64::S_SECREL:
        return selectEndianReloc(ELF::R_IA_64_SECREL32LSB,
                                 ELF::R_IA_64_SECREL32MSB);
      case IA64::S_PCREL:
        return selectEndianReloc(ELF::R_IA_64_PCREL32LSB,
                                 ELF::R_IA_64_PCREL32MSB);
      case IA64::S_DTPREL:
        return selectEndianReloc(ELF::R_IA_64_DTPREL32LSB,
                                 ELF::R_IA_64_DTPREL32MSB);
      case IA64::S_LTV:
        return selectEndianReloc(ELF::R_IA_64_LTV32LSB, ELF::R_IA_64_LTV32MSB);
      default:
        reportError(Fixup.getLoc(),
                    "unsupported 32-bit IA-64 ELF relocation specifier");
        return ELF::R_IA_64_NONE;
      }
    case FK_Data_8:
      switch (Spec) {
      case IA64::S_None:
        return IsPCRel
                   ? selectEndianReloc(ELF::R_IA_64_PCREL64LSB,
                                       ELF::R_IA_64_PCREL64MSB)
                   : selectEndianReloc(ELF::R_IA_64_DIR64LSB,
                                       ELF::R_IA_64_DIR64MSB);
      case IA64::S_GPREL:
        return selectEndianReloc(ELF::R_IA_64_GPREL64LSB,
                                 ELF::R_IA_64_GPREL64MSB);
      case IA64::S_FPTR:
        return selectEndianReloc(ELF::R_IA_64_FPTR64LSB,
                                 ELF::R_IA_64_FPTR64MSB);
      case IA64::S_LTOFF_FPTR:
        return selectEndianReloc(ELF::R_IA_64_LTOFF_FPTR64LSB,
                                 ELF::R_IA_64_LTOFF_FPTR64MSB);
      case IA64::S_SEGREL:
        return selectEndianReloc(ELF::R_IA_64_SEGREL64LSB,
                                 ELF::R_IA_64_SEGREL64MSB);
      case IA64::S_SECREL:
        return selectEndianReloc(ELF::R_IA_64_SECREL64LSB,
                                 ELF::R_IA_64_SECREL64MSB);
      case IA64::S_PCREL:
        return selectEndianReloc(ELF::R_IA_64_PCREL64LSB,
                                 ELF::R_IA_64_PCREL64MSB);
      case IA64::S_PLTOFF:
        return selectEndianReloc(ELF::R_IA_64_PLTOFF64LSB,
                                 ELF::R_IA_64_PLTOFF64MSB);
      case IA64::S_IPLT:
        return selectEndianReloc(ELF::R_IA_64_IPLTLSB, ELF::R_IA_64_IPLTMSB);
      case IA64::S_TPREL:
        return selectEndianReloc(ELF::R_IA_64_TPREL64LSB,
                                 ELF::R_IA_64_TPREL64MSB);
      case IA64::S_DTPMOD:
        return selectEndianReloc(ELF::R_IA_64_DTPMOD64LSB,
                                 ELF::R_IA_64_DTPMOD64MSB);
      case IA64::S_DTPREL:
        return selectEndianReloc(ELF::R_IA_64_DTPREL64LSB,
                                 ELF::R_IA_64_DTPREL64MSB);
      case IA64::S_LTV:
        return selectEndianReloc(ELF::R_IA_64_LTV64LSB, ELF::R_IA_64_LTV64MSB);
      default:
        reportError(Fixup.getLoc(),
                    "unsupported 64-bit IA-64 ELF relocation specifier");
        return ELF::R_IA_64_NONE;
      }

    // Instruction fixups.
    case IA64::fixup_ia64_imm14:
      return ELF::R_IA_64_IMM14;
    case IA64::fixup_ia64_imm22:
      return ELF::R_IA_64_IMM22;
    case IA64::fixup_ia64_imm64:
      return ELF::R_IA_64_IMM64;
    case IA64::fixup_ia64_pcrel21b:
      return ELF::R_IA_64_PCREL21B;
    case IA64::fixup_ia64_pcrel21m:
      return ELF::R_IA_64_PCREL21M;
    case IA64::fixup_ia64_pcrel21f:
      return ELF::R_IA_64_PCREL21F;
    case IA64::fixup_ia64_pcrel21bi:
      return ELF::R_IA_64_PCREL21BI;
    case IA64::fixup_ia64_pcrel22:
      return ELF::R_IA_64_PCREL22;
    case IA64::fixup_ia64_pcrel60b:
    case IA64::fixup_ia64_pcrel60x:
    case IA64::fixup_ia64_pcrel60f:
    case IA64::fixup_ia64_pcrel60i:
    case IA64::fixup_ia64_pcrel60m:
      return ELF::R_IA_64_PCREL60B;
    case IA64::fixup_ia64_pcrel64i:
      return ELF::R_IA_64_PCREL64I;
    case IA64::fixup_ia64_gprel22:
      return ELF::R_IA_64_GPREL22;
    case IA64::fixup_ia64_gprel64i:
    case IA64::fixup_ia64_immgprel64:
      return ELF::R_IA_64_GPREL64I;
    case IA64::fixup_ia64_ltoff22:
      return ELF::R_IA_64_LTOFF22;
    case IA64::fixup_ia64_ltoff22x:
      return ELF::R_IA_64_LTOFF22X;
    case IA64::fixup_ia64_ltoff64i:
      return ELF::R_IA_64_LTOFF64I;
    case IA64::fixup_ia64_ltoff_fptr22:
      return ELF::R_IA_64_LTOFF_FPTR22;
    case IA64::fixup_ia64_ltoff_fptr64i:
      return ELF::R_IA_64_LTOFF_FPTR64I;
    case IA64::fixup_ia64_ldxmov:
      return ELF::R_IA_64_LDXMOV;
    case IA64::fixup_ia64_tprel14:
      return ELF::R_IA_64_TPREL14;
    case IA64::fixup_ia64_tprel22:
      return ELF::R_IA_64_TPREL22;
    case IA64::fixup_ia64_tprel64i:
      return ELF::R_IA_64_TPREL64I;
    case IA64::fixup_ia64_ltoff_tprel22:
      return ELF::R_IA_64_LTOFF_TPREL22;
    case IA64::fixup_ia64_dtprel14:
      return ELF::R_IA_64_DTPREL14;
    case IA64::fixup_ia64_dtprel22:
      return ELF::R_IA_64_DTPREL22;
    case IA64::fixup_ia64_dtprel64i:
      return ELF::R_IA_64_DTPREL64I;
    case IA64::fixup_ia64_ltoff_dtpmod22:
      return ELF::R_IA_64_LTOFF_DTPMOD22;
    case IA64::fixup_ia64_ltoff_dtprel22:
      return ELF::R_IA_64_LTOFF_DTPREL22;
    case IA64::fixup_ia64_pltoff22:
      return ELF::R_IA_64_PLTOFF22;
    case IA64::fixup_ia64_pltoff64i:
      return ELF::R_IA_64_PLTOFF64I;
    case IA64::fixup_ia64_fptr64i:
      return ELF::R_IA_64_FPTR64I;
    default:
      reportError(Fixup.getLoc(), "unsupported IA-64 ELF relocation");
      return ELF::R_IA_64_NONE;
    }
  }
};

} // end anonymous namespace

std::unique_ptr<MCObjectTargetWriter>
llvm::createIA64ELFObjectWriter(const Triple &TT) {
  return std::make_unique<IA64ELFObjectWriter>(
      MCELFObjectTargetWriter::getOSABI(TT.getOS()), TT.isLittleEndian());
}
