//===-- IA64AsmBackend.cpp - IA-64 Assembler Backend ----------------------===//
//
// Part of the LLVM Project, under the Apache License v2.0 with LLVM Exceptions.
// See https://llvm.org/LICENSE.txt for license information.
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
//
//===----------------------------------------------------------------------===//
//
// Implements the slot-aware 128-bit bundle MCAsmBackend for Intel Itanium
// (IA-64), supporting both ELF (System V psABI) and Windows PE/COFF objects.
//
//===----------------------------------------------------------------------===//

#include "IA64BaseInfo.h"
#include "IA64FixupKinds.h"
#include "IA64MCTargetDesc.h"
#include "llvm/BinaryFormat/COFF.h"
#include "llvm/MC/MCAsmBackend.h"
#include "llvm/MC/MCAssembler.h"
#include "llvm/MC/MCContext.h"
#include "llvm/MC/MCFixup.h"
#include "llvm/MC/MCObjectWriter.h"
#include "llvm/MC/MCSubtargetInfo.h"
#include "llvm/MC/MCTargetOptions.h"
#include "llvm/MC/MCValue.h"
#include "llvm/Support/Endian.h"
#include "llvm/Support/EndianStream.h"
#include "llvm/Support/ErrorHandling.h"
#include "llvm/Support/MathExtras.h"
#include "llvm/TargetParser/Triple.h"
#include <cassert>
#include <cstdint>
#include <iterator>

using namespace llvm;

namespace {

// Patch Format A4 imm14 (bits [36], [32:27], [19:13]).
static uint64_t patchImm14(uint64_t Slot, uint64_t V) {
  constexpr uint64_t Mask =
      (1ULL << 36) | (0x3FULL << 27) | (0x7FULL << 13);
  Slot &= ~Mask;
  Slot |= ((V >> 13) & 0x1ULL) << 36;
  Slot |= ((V >> 7) & 0x3FULL) << 27;
  Slot |= (V & 0x7FULL) << 13;
  return Slot & IA64::SlotBitMask;
}

// Patch Format A5 imm22 (bits [36], [35:27], [26:22], [19:13]).
static uint64_t patchImm22(uint64_t Slot, uint64_t V) {
  constexpr uint64_t Mask =
      (1ULL << 36) | (0x1FFULL << 27) | (0x1FULL << 22) | (0x7FULL << 13);
  Slot &= ~Mask;
  Slot |= ((V >> 21) & 0x1ULL) << 36;
  Slot |= ((V >> 7) & 0x1FFULL) << 27;
  Slot |= ((V >> 16) & 0x1FULL) << 22;
  Slot |= (V & 0x7FULL) << 13;
  return Slot & IA64::SlotBitMask;
}

// Patch Format X2 movl imm64 across L-slot (S1) and X-slot (S2).
static void patchImm64(uint64_t &S1, uint64_t &S2, uint64_t V) {
  S1 = (V >> 22) & IA64::SlotBitMask;
  constexpr uint64_t Mask = (1ULL << 36) | (0x1FFULL << 27) |
                            (0x1FULL << 22) | (1ULL << 21) | (0x7FULL << 13);
  S2 &= ~Mask;
  S2 |= ((V >> 63) & 0x1ULL) << 36;
  S2 |= ((V >> 7) & 0x1FFULL) << 27;
  S2 |= ((V >> 16) & 0x1FULL) << 22;
  S2 |= ((V >> 21) & 0x1ULL) << 21;
  S2 |= (V & 0x7FULL) << 13;
  S2 &= IA64::SlotBitMask;
}

// Patch Format B1/B2/B3/B6/M22 21-bit bundle displacement (bits [36], [32:13]).
static uint64_t patchPCRel21B(uint64_t Slot, uint64_t D21) {
  constexpr uint64_t Mask = (1ULL << 36) | (0xFFFFFULL << 13);
  Slot &= ~Mask;
  Slot |= ((D21 >> 20) & 0x1ULL) << 36;
  Slot |= (D21 & 0xFFFFFULL) << 13;
  return Slot & IA64::SlotBitMask;
}

// Patch Format M20/M21/I20 21-bit bundle displacement (bits [36], [32:20], [12:6]).
static uint64_t patchPCRel21M(uint64_t Slot, uint64_t D21) {
  constexpr uint64_t Mask =
      (1ULL << 36) | (0x1FFFULL << 20) | (0x7FULL << 6);
  Slot &= ~Mask;
  Slot |= ((D21 >> 20) & 0x1ULL) << 36;
  Slot |= ((D21 >> 7) & 0x1FFFULL) << 20;
  Slot |= (D21 & 0x7FULL) << 6;
  return Slot & IA64::SlotBitMask;
}

// Patch Format F14 21-bit bundle displacement (bits [36], [25:6]).
static uint64_t patchPCRel21F(uint64_t Slot, uint64_t D21) {
  constexpr uint64_t Mask = (1ULL << 36) | (0xFFFFFULL << 6);
  Slot &= ~Mask;
  Slot |= ((D21 >> 20) & 0x1ULL) << 36;
  Slot |= (D21 & 0xFFFFFULL) << 6;
  return Slot & IA64::SlotBitMask;
}

// Patch Format X3/X4 brl 60-bit bundle displacement across L-slot (S1) & X-slot (S2).
static void patchPCRel60(uint64_t &S1, uint64_t &S2, uint64_t D60) {
  S1 = ((D60 >> 20) & 0x7FFFFFFFFFULL) << 2;
  constexpr uint64_t Mask = (1ULL << 36) | (0xFFFFFULL << 13);
  S2 &= ~Mask;
  S2 |= ((D60 >> 59) & 0x1ULL) << 36;
  S2 |= (D60 & 0xFFFFFULL) << 13;
  S2 &= IA64::SlotBitMask;
}

static bool isLinkerOnlyFixup(MCFixupKind Kind, const MCValue &Target) {
  if (Target.getSpecifier() != 0)
    return true;
  switch (Kind) {
  case IA64::fixup_ia64_gprel22:
  case IA64::fixup_ia64_gprel64i:
  case IA64::fixup_ia64_ltoff22:
  case IA64::fixup_ia64_ltoff22x:
  case IA64::fixup_ia64_ltoff64i:
  case IA64::fixup_ia64_ltoff_fptr22:
  case IA64::fixup_ia64_ltoff_fptr64i:
  case IA64::fixup_ia64_ldxmov:
  case IA64::fixup_ia64_secrel22:
  case IA64::fixup_ia64_secrel64i:
  case IA64::fixup_ia64_immgprel64:
  case IA64::fixup_ia64_tprel22:
  case IA64::fixup_ia64_ltoff_tprel22:
  case IA64::fixup_ia64_dtprel22:
  case IA64::fixup_ia64_ltoff_dtpmod22:
  case IA64::fixup_ia64_ltoff_dtprel22:
  case IA64::fixup_ia64_pltoff22:
  case IA64::fixup_ia64_pltoff64i:
  case IA64::fixup_ia64_srel14:
  case IA64::fixup_ia64_srel22:
  case IA64::fixup_ia64_fptr64i:
  case IA64::fixup_ia64_tprel14:
  case IA64::fixup_ia64_tprel64i:
  case IA64::fixup_ia64_dtprel14:
  case IA64::fixup_ia64_dtprel64i:
    return true;
  default:
    return false;
  }
}

class IA64AsmBackend final : public MCAsmBackend {
  Triple TT;

public:
  explicit IA64AsmBackend(const Triple &TT)
      : MCAsmBackend(TT.isLittleEndian() ? endianness::little
                                         : endianness::big),
        TT(TT) {}

  MCFixupKindInfo getFixupKindInfo(MCFixupKind Kind) const override {
    static const MCFixupKindInfo Infos[] = {
        {"fixup_ia64_imm14", 0, 14, 0},
        {"fixup_ia64_imm22", 0, 22, 0},
        {"fixup_ia64_imm64", 0, 64, 0},
        {"fixup_ia64_pcrel21b", 0, 21, 0},
        {"fixup_ia64_pcrel21m", 0, 21, 0},
        {"fixup_ia64_pcrel21f", 0, 21, 0},
        {"fixup_ia64_pcrel21bi", 0, 21, 0},
        {"fixup_ia64_pcrel22", 0, 22, 0},
        {"fixup_ia64_pcrel60b", 0, 60, 0},
        {"fixup_ia64_pcrel60x", 0, 60, 0},
        {"fixup_ia64_pcrel60f", 0, 60, 0},
        {"fixup_ia64_pcrel60i", 0, 60, 0},
        {"fixup_ia64_pcrel60m", 0, 60, 0},
        {"fixup_ia64_pcrel64i", 0, 64, 0},
        {"fixup_ia64_gprel22", 0, 22, 0},
        {"fixup_ia64_gprel64i", 0, 64, 0},
        {"fixup_ia64_ltoff22", 0, 22, 0},
        {"fixup_ia64_ltoff22x", 0, 22, 0},
        {"fixup_ia64_ltoff64i", 0, 64, 0},
        {"fixup_ia64_ltoff_fptr22", 0, 22, 0},
        {"fixup_ia64_ltoff_fptr64i", 0, 64, 0},
        {"fixup_ia64_ldxmov", 0, 0, 0},
        {"fixup_ia64_secrel22", 0, 22, 0},
        {"fixup_ia64_secrel64i", 0, 64, 0},
        {"fixup_ia64_immgprel64", 0, 64, 0},
        {"fixup_ia64_tprel22", 0, 22, 0},
        {"fixup_ia64_ltoff_tprel22", 0, 22, 0},
        {"fixup_ia64_dtprel22", 0, 22, 0},
        {"fixup_ia64_ltoff_dtpmod22", 0, 22, 0},
        {"fixup_ia64_ltoff_dtprel22", 0, 22, 0},
        {"fixup_ia64_pltoff22", 0, 22, 0},
        {"fixup_ia64_pltoff64i", 0, 64, 0},
        {"fixup_ia64_srel14", 0, 14, 0},
        {"fixup_ia64_srel22", 0, 22, 0},
        {"fixup_ia64_fptr64i", 0, 64, 0},
        {"fixup_ia64_tprel14", 0, 14, 0},
        {"fixup_ia64_tprel64i", 0, 64, 0},
        {"fixup_ia64_dtprel14", 0, 14, 0},
        {"fixup_ia64_dtprel64i", 0, 64, 0},
    };
    static_assert(std::size(Infos) == IA64::NumTargetFixupKinds,
                  "IA64 fixup info table out of sync with IA64FixupKinds.h");

    if (Kind >= FirstTargetFixupKind && Kind < IA64::LastTargetFixupKind)
      return Infos[Kind - FirstTargetFixupKind];
    return MCAsmBackend::getFixupKindInfo(Kind);
  }

  void applyFixup(const MCFragment &F, const MCFixup &Fixup,
                  const MCValue &Target, uint8_t *Data, uint64_t Value,
                  bool IsResolved) override {
    MCFixupKind Kind = Fixup.getKind();
    if (isLinkerOnlyFixup(Kind, Target))
      IsResolved = false;

    maybeAddReloc(F, Fixup, Target, Value, IsResolved);

    // Unresolved instruction fixups carry their addends out-of-band (ELF RELA
    // r_addend or COFF trailing IMAGE_REL_IA64_ADDEND); keep instruction bits 0.
    if (!IsResolved && Kind >= FirstTargetFixupKind)
      return;

    // Generic data and section-relative data fixups.
    switch (Kind) {
    case FK_NONE:
      return;
    case FK_Data_1:
      *Data = static_cast<uint8_t>(Value);
      return;
    case FK_Data_2:
    case FK_SecRel_2:
      support::endian::write<uint16_t>(Data, static_cast<uint16_t>(Value),
                                       Endian);
      return;
    case FK_Data_4:
    case FK_SecRel_4:
      support::endian::write<uint32_t>(Data, static_cast<uint32_t>(Value),
                                       Endian);
      return;
    case FK_Data_8:
    case FK_SecRel_8:
      support::endian::write<uint64_t>(Data, Value, Endian);
      return;
    default:
      break;
    }

    if (Kind == IA64::fixup_ia64_ldxmov)
      return;

    // Instruction fixups encode SlotIndex in the low 2 bits of the fixup offset.
    // MCAssembler passes Data = Contents.data() + Fixup.getOffset(), so the
    // 16-byte bundle starts at Data - Slot.
    uint32_t Slot = Fixup.getOffset() & 3U;
    if (Slot > 2U) {
      getContext().reportError(Fixup.getLoc(),
                               "invalid IA-64 instruction slot index 3");
      return;
    }
    uint8_t *BundlePtr = Data - Slot;

    // IA-64 instruction bundles are always encoded little-endian in memory.
    uint64_t Lo64 = support::endian::read64le(BundlePtr);
    uint64_t Hi64 = support::endian::read64le(BundlePtr + 8);
    uint8_t Template = 0;
    uint64_t Slots[3] = {0, 0, 0};
    IA64::unpackBundle(Lo64, Hi64, Template, Slots[0], Slots[1], Slots[2]);

    switch (Kind) {
    case IA64::fixup_ia64_imm14:
    case IA64::fixup_ia64_tprel14:
    case IA64::fixup_ia64_dtprel14:
    case IA64::fixup_ia64_srel14: {
      int64_t SVal = static_cast<int64_t>(Value);
      if (!isInt<14>(SVal)) {
        getContext().reportError(Fixup.getLoc(),
                                 "14-bit signed immediate out of range");
        return;
      }
      Slots[Slot] = patchImm14(Slots[Slot], Value);
      break;
    }
    case IA64::fixup_ia64_imm22:
    case IA64::fixup_ia64_gprel22:
    case IA64::fixup_ia64_ltoff22:
    case IA64::fixup_ia64_ltoff22x:
    case IA64::fixup_ia64_ltoff_fptr22:
    case IA64::fixup_ia64_secrel22:
    case IA64::fixup_ia64_tprel22:
    case IA64::fixup_ia64_ltoff_tprel22:
    case IA64::fixup_ia64_dtprel22:
    case IA64::fixup_ia64_ltoff_dtpmod22:
    case IA64::fixup_ia64_ltoff_dtprel22:
    case IA64::fixup_ia64_pltoff22:
    case IA64::fixup_ia64_srel22: {
      int64_t SVal = static_cast<int64_t>(Value);
      if (!isInt<22>(SVal)) {
        getContext().reportError(Fixup.getLoc(),
                                 "22-bit signed immediate out of range");
        return;
      }
      Slots[Slot] = patchImm22(Slots[Slot], Value);
      break;
    }
    case IA64::fixup_ia64_pcrel22: {
      // Recover bundle-relative displacement (MCAssembler subtracted Slot).
      int64_t Disp = static_cast<int64_t>(Value) + static_cast<int64_t>(Slot);
      if (!isInt<22>(Disp)) {
        getContext().reportError(Fixup.getLoc(),
                                 "22-bit PC-relative offset out of range");
        return;
      }
      Slots[Slot] = patchImm22(Slots[Slot], static_cast<uint64_t>(Disp));
      break;
    }
    case IA64::fixup_ia64_imm64:
    case IA64::fixup_ia64_gprel64i:
    case IA64::fixup_ia64_ltoff64i:
    case IA64::fixup_ia64_ltoff_fptr64i:
    case IA64::fixup_ia64_secrel64i:
    case IA64::fixup_ia64_immgprel64:
    case IA64::fixup_ia64_pltoff64i:
    case IA64::fixup_ia64_fptr64i:
    case IA64::fixup_ia64_tprel64i:
    case IA64::fixup_ia64_dtprel64i:
      patchImm64(Slots[1], Slots[2], Value);
      break;
    case IA64::fixup_ia64_pcrel64i: {
      int64_t Disp = static_cast<int64_t>(Value) + static_cast<int64_t>(Slot);
      patchImm64(Slots[1], Slots[2], static_cast<uint64_t>(Disp));
      break;
    }
    case IA64::fixup_ia64_pcrel21b:
    case IA64::fixup_ia64_pcrel21bi:
    case IA64::fixup_ia64_pcrel21m:
    case IA64::fixup_ia64_pcrel21f: {
      // Recover true bundle-relative target offset: Target - BundlePC.
      int64_t Disp = static_cast<int64_t>(Value) + static_cast<int64_t>(Slot);
      if (Disp & 0xF) {
        getContext().reportError(
            Fixup.getLoc(), "IA-64 branch target must be 16-byte aligned");
        return;
      }
      int64_t BundleDisp = Disp >> 4;
      if (!isInt<21>(BundleDisp)) {
        getContext().reportError(Fixup.getLoc(),
                                 "IA-64 25-bit branch target out of range");
        return;
      }
      uint64_t D21 = static_cast<uint64_t>(BundleDisp) & 0x1FFFFFULL;
      if (Kind == IA64::fixup_ia64_pcrel21m)
        Slots[Slot] = patchPCRel21M(Slots[Slot], D21);
      else if (Kind == IA64::fixup_ia64_pcrel21f)
        Slots[Slot] = patchPCRel21F(Slots[Slot], D21);
      else
        Slots[Slot] = patchPCRel21B(Slots[Slot], D21);
      break;
    }
    case IA64::fixup_ia64_pcrel60b:
    case IA64::fixup_ia64_pcrel60x:
    case IA64::fixup_ia64_pcrel60f:
    case IA64::fixup_ia64_pcrel60i:
    case IA64::fixup_ia64_pcrel60m: {
      int64_t Disp = static_cast<int64_t>(Value) + static_cast<int64_t>(Slot);
      if (Disp & 0xF) {
        getContext().reportError(
            Fixup.getLoc(), "IA-64 long branch target must be 16-byte aligned");
        return;
      }
      uint64_t D60 = static_cast<uint64_t>(Disp >> 4) & ((1ULL << 60) - 1);
      patchPCRel60(Slots[1], Slots[2], D60);
      break;
    }
    default:
      return;
    }

    IA64::packBundle(Template, Slots[0], Slots[1], Slots[2], Lo64, Hi64);
    support::endian::write64le(BundlePtr, Lo64);
    support::endian::write64le(BundlePtr + 8, Hi64);
  }

  unsigned getMinimumNopSize() const override { return 16; }

  bool writeNopData(raw_ostream &OS, uint64_t Count,
                    const MCSubtargetInfo *STI) const override {
    if (Count % 16 != 0)
      return false;

    uint64_t Lo64 = 0, Hi64 = 0;
    // Canonical 16-byte NOP bundle: { .mmi nop.m 0; nop.m 0; nop.i 0 ;; }
    IA64::packBundle(0x09, IA64::NOP_ENC_M, IA64::NOP_ENC_M, IA64::NOP_ENC_I,
                     Lo64, Hi64);
    char Buf[16];
    support::endian::write64le(Buf, Lo64);
    support::endian::write64le(Buf + 8, Hi64);
    for (uint64_t I = 0, E = Count / 16; I != E; ++I)
      OS.write(Buf, sizeof(Buf));
    return true;
  }

  std::unique_ptr<MCObjectTargetWriter>
  createObjectTargetWriter() const override {
    if (TT.isOSBinFormatCOFF())
      return createIA64WinCOFFObjectWriter();
    if (TT.isOSBinFormatELF())
      return createIA64ELFObjectWriter(TT);
    llvm_unreachable("IA-64 MC object format is not supported");
  }
};

} // end anonymous namespace

MCAsmBackend *llvm::createIA64AsmBackend(const Target &T,
                                         const MCSubtargetInfo &STI,
                                         const MCRegisterInfo &MRI,
                                         const MCTargetOptions &Options) {
  return new IA64AsmBackend(STI.getTargetTriple());
}
