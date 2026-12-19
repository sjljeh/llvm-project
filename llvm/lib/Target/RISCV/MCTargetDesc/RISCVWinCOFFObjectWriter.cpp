//===-- RISCVWinCOFFObjectWriter.cpp - RISC-V WinCOFF Object Writer -------===//
//
// Part of the LLVM Project, under the Apache License v2.0 with LLVM Exceptions.
// See https://llvm.org/LICENSE.txt for license information.
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
//
//===----------------------------------------------------------------------===//

#include "MCTargetDesc/RISCVAsmBackend.h"
#include "MCTargetDesc/RISCVFixupKinds.h"
#include "MCTargetDesc/RISCVMCAsmInfo.h"
#include "MCTargetDesc/RISCVMCTargetDesc.h"
#include "llvm/ADT/Twine.h"
#include "llvm/BinaryFormat/COFF.h"
#include "llvm/MC/MCAsmBackend.h"
#include "llvm/MC/MCAssembler.h"
#include "llvm/MC/MCContext.h"
#include "llvm/MC/MCExpr.h"
#include "llvm/MC/MCFixup.h"
#include "llvm/MC/MCObjectWriter.h"
#include "llvm/MC/MCValue.h"
#include "llvm/MC/MCWinCOFFObjectWriter.h"
#include "llvm/Support/Casting.h"
#include "llvm/Support/MathExtras.h"
#include "llvm/TargetParser/Triple.h"

using namespace llvm;

namespace {

class RISCVWinCOFFObjectWriter : public MCWinCOFFObjectTargetWriter {
public:
  RISCVWinCOFFObjectWriter(const Triple &TT)
      : MCWinCOFFObjectTargetWriter(COFF::IMAGE_FILE_MACHINE_RISCV64) {
    assert(TT.isRISCV64() && "Only 64-bit RISC-V COFF is supported");
  }

  ~RISCVWinCOFFObjectWriter() override = default;

  unsigned getRelocType(MCContext &Ctx, const MCValue &Target,
                        const MCFixup &Fixup, bool IsCrossSection,
                        const MCAsmBackend &MAB) const override;

  bool isMetadataRelocation(unsigned Type) const override {
    return Type == COFF::IMAGE_REL_RISCV64_PAIR ||
           Type == COFF::IMAGE_REL_RISCV64_ADDEND;
  }

  std::optional<COFF::relocation>
  getTrailingRelocation(MCContext &Ctx, const MCAssembler &Asm,
                        const MCFragment &F, const MCFixup &Fixup,
                        const MCValue &Target, unsigned Type, uint32_t RelocVA,
                        uint64_t &FixedValue) const override;
};

} // end anonymous namespace

unsigned RISCVWinCOFFObjectWriter::getRelocType(MCContext &Ctx,
                                                const MCValue &Target,
                                                const MCFixup &Fixup,
                                                bool IsCrossSection,
                                                const MCAsmBackend &MAB) const {
  unsigned FixupKind = Fixup.getKind();
  if (mc::isRelocRelocation(FixupKind))
    return FixupKind - FirstLiteralRelocationKind;

  bool PCRel = Fixup.isPCRel();
  if (IsCrossSection) {
    // IMAGE_REL_RISCV64_REL64 does not exist; lower 4- or 8-byte cross-section
    // differences to IMAGE_REL_RISCV64_REL32 (matching AArch64 COFF).
    if (PCRel || (FixupKind != FK_Data_4 && FixupKind != FK_Data_8)) {
      Ctx.reportError(Fixup.getLoc(), "Cannot represent this expression");
      return COFF::IMAGE_REL_RISCV64_ABSOLUTE;
    }
    FixupKind = FK_Data_4;
    PCRel = true;
  }

  auto Spec = Target.getSpecifier();
  switch (FixupKind) {
  default: {
    MCFixupKindInfo Info = MAB.getFixupKindInfo(FixupKind);
    Ctx.reportError(Fixup.getLoc(), Twine("relocation type ") + Info.Name +
                                        " unsupported on COFF targets");
    return COFF::IMAGE_REL_RISCV64_ABSOLUTE;
  }
  case FK_Data_4:
    if (PCRel)
      return COFF::IMAGE_REL_RISCV64_REL32;
    if (Spec == MCSymbolRefExpr::VK_COFF_IMGREL32 || Spec == RISCV::S_IMGREL)
      return COFF::IMAGE_REL_RISCV64_ADDR32NB;
    return COFF::IMAGE_REL_RISCV64_ADDR32;
  case FK_Data_8:
    return COFF::IMAGE_REL_RISCV64_ADDR64;
  case FK_SecRel_2:
    return COFF::IMAGE_REL_RISCV64_SECTION;
  case FK_SecRel_4:
    return COFF::IMAGE_REL_RISCV64_SECREL;
  case RISCV::fixup_riscv_secrel_hi20:
    return COFF::IMAGE_REL_RISCV64_SECREL_HI20;
  case RISCV::fixup_riscv_secrel_lo12_i:
    return COFF::IMAGE_REL_RISCV64_SECREL_LO12I;
  case RISCV::fixup_riscv_secrel_lo12_s:
    return COFF::IMAGE_REL_RISCV64_SECREL_LO12S;
  case RISCV::fixup_riscv_branch:
    return COFF::IMAGE_REL_RISCV64_BRANCH12;
  case RISCV::fixup_riscv_jal:
    return COFF::IMAGE_REL_RISCV64_JAL20;
  case RISCV::fixup_riscv_call:
  case RISCV::fixup_riscv_call_plt:
    return COFF::IMAGE_REL_RISCV64_CALL;
  case RISCV::fixup_riscv_pcrel32_i:
    return COFF::IMAGE_REL_RISCV64_PCREL32_I;
  case RISCV::fixup_riscv_pcrel32_s:
    return COFF::IMAGE_REL_RISCV64_PCREL32_S;
  case RISCV::fixup_riscv_pcrel_hi20:
    return COFF::IMAGE_REL_RISCV64_PCREL_HI20;
  case RISCV::fixup_riscv_pcrel_lo12_i:
    return COFF::IMAGE_REL_RISCV64_PCREL_LO12I;
  case RISCV::fixup_riscv_pcrel_lo12_s:
    return COFF::IMAGE_REL_RISCV64_PCREL_LO12S;
  case RISCV::fixup_riscv_rvc_jump:
  case RISCV::fixup_riscv_rvc_branch:
    Ctx.reportError(Fixup.getLoc(),
                    "cross-section compressed branch/jump relocations are "
                    "unsupported on COFF targets");
    return COFF::IMAGE_REL_RISCV64_ABSOLUTE;
  }
}

std::optional<COFF::relocation> RISCVWinCOFFObjectWriter::getTrailingRelocation(
    MCContext &Ctx, const MCAssembler &Asm, const MCFragment &F,
    const MCFixup &Fixup, const MCValue &Target, unsigned Type,
    uint32_t RelocVA, uint64_t &FixedValue) const {
  if (mc::isRelocRelocation(Fixup.getKind()))
    return std::nullopt;

  switch (Type) {
  default:
    return std::nullopt;
  case COFF::IMAGE_REL_RISCV64_PCREL_HI20:
  case COFF::IMAGE_REL_RISCV64_SECREL_HI20: {
    if (FixedValue == 0)
      return std::nullopt;
    int64_t SignedAddend = static_cast<int64_t>(FixedValue);
    if (!isInt<32>(SignedAddend)) {
      Ctx.reportError(Fixup.getLoc(),
                      "RISC-V COFF relocation addend out of range");
      FixedValue = 0;
      return std::nullopt;
    }
    COFF::relocation AddendReloc;
    AddendReloc.VirtualAddress = RelocVA;
    AddendReloc.SymbolTableIndex =
        static_cast<uint32_t>(static_cast<int32_t>(SignedAddend));
    AddendReloc.Type = COFF::IMAGE_REL_RISCV64_ADDEND;
    // The full 32-bit addend is carried in IMAGE_REL_RISCV64_ADDEND; keep the
    // U-type instruction's in-place immediate zeroed.
    FixedValue = 0;
    return AddendReloc;
  }
  case COFF::IMAGE_REL_RISCV64_PCREL_LO12I:
  case COFF::IMAGE_REL_RISCV64_PCREL_LO12S: {
    const auto *SpecExpr = dyn_cast_or_null<MCSpecifierExpr>(Fixup.getValue());
    if (!SpecExpr)
      return std::nullopt;
    const MCFragment *AUIPCDF = nullptr;
    const MCFixup *AUIPCFixup = getPCRelHiFixup(*SpecExpr, &AUIPCDF);
    if (!AUIPCFixup || !AUIPCDF)
      return std::nullopt;
    if (AUIPCDF->getParent() != F.getParent()) {
      Ctx.reportError(
          Fixup.getLoc(),
          "%pcrel_lo must be in the same section as its paired %pcrel_hi");
      return std::nullopt;
    }
    uint64_t HiVA = Asm.getFragmentOffset(*AUIPCDF) + AUIPCFixup->getOffset();
    int64_t Delta = static_cast<int64_t>(HiVA) - static_cast<int64_t>(RelocVA);
    if (!isInt<32>(Delta)) {
      Ctx.reportError(Fixup.getLoc(), "RISC-V COFF PAIR offset out of range");
      return std::nullopt;
    }
    COFF::relocation PairReloc;
    PairReloc.VirtualAddress = RelocVA;
    PairReloc.SymbolTableIndex =
        static_cast<uint32_t>(static_cast<int32_t>(Delta));
    PairReloc.Type = COFF::IMAGE_REL_RISCV64_PAIR;
    return PairReloc;
  }
  }
}

std::unique_ptr<MCObjectTargetWriter>
llvm::createRISCVWinCOFFObjectWriter(const Triple &TT) {
  return std::make_unique<RISCVWinCOFFObjectWriter>(TT);
}
