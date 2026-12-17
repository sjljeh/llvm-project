//===-- IA64MCCodeEmitter.cpp - IA-64 128-Bit Bundle Code Emitter ---------===//
//
// Part of the LLVM Project, under the Apache License v2.0 with LLVM Exceptions.
// See https://llvm.org/LICENSE.txt for license information.
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
//
//===----------------------------------------------------------------------===//
//
// Encodes 128-bit Intel Itanium (IA-64) instruction bundles (and standalone
// instructions wrapped into canonical 1-instruction bundles) in little-endian
// format with slot-encoded MCFixup offsets (BundleOffset + SlotIndex).
//
//===----------------------------------------------------------------------===//

#include "IA64BaseInfo.h"
#include "IA64FixupKinds.h"
#include "IA64MCTargetDesc.h"
#include "llvm/ADT/Statistic.h"
#include "llvm/MC/MCCodeEmitter.h"
#include "llvm/MC/MCContext.h"
#include "llvm/MC/MCExpr.h"
#include "llvm/MC/MCFixup.h"
#include "llvm/MC/MCInst.h"
#include "llvm/MC/MCInstrDesc.h"
#include "llvm/MC/MCInstrInfo.h"
#include "llvm/MC/MCRegisterInfo.h"
#include "llvm/MC/MCSubtargetInfo.h"
#include "llvm/Support/Casting.h"
#include "llvm/Support/EndianStream.h"
#include "llvm/Support/ErrorHandling.h"
#include "llvm/Support/MathExtras.h"
#include <cassert>
#include <cstdint>

using namespace llvm;

#define DEBUG_TYPE "mccodeemitter"

STATISTIC(MCNumBundlesEmitted, "Number of IA-64 128-bit bundles emitted");

namespace {

class IA64MCCodeEmitter final : public MCCodeEmitter {
  const MCInstrInfo &MCII;
  MCContext &Ctx;
  const MCRegisterInfo &MRI;

  // Per-slot encoding state (valid during encodeSlot / getBinaryCodeForInstr).
  mutable uint32_t CurrentSlot = 0;
  mutable uint64_t CurrentLSlot = 0;

public:
  IA64MCCodeEmitter(const MCInstrInfo &MCII, MCContext &Ctx)
      : MCII(MCII), Ctx(Ctx), MRI(*Ctx.getRegisterInfo()) {}

  IA64MCCodeEmitter(const IA64MCCodeEmitter &) = delete;
  void operator=(const IA64MCCodeEmitter &) = delete;

  void encodeInstruction(const MCInst &MI, SmallVectorImpl<char> &CB,
                         SmallVectorImpl<MCFixup> &Fixups,
                         const MCSubtargetInfo &STI) const override;

  // TableGen-generated 41-bit slot encoder.
  uint64_t getBinaryCodeForInstr(const MCInst &MI,
                                 SmallVectorImpl<MCFixup> &Fixups,
                                 const MCSubtargetInfo &STI) const;

  uint64_t getMachineOpValue(const MCInst &MI, const MCOperand &MO,
                             SmallVectorImpl<MCFixup> &Fixups,
                             const MCSubtargetInfo &STI) const;

  uint64_t getSImm14OpValue(const MCInst &MI, unsigned OpNo,
                            SmallVectorImpl<MCFixup> &Fixups,
                            const MCSubtargetInfo &STI) const;
  uint64_t getSImm22OpValue(const MCInst &MI, unsigned OpNo,
                            SmallVectorImpl<MCFixup> &Fixups,
                            const MCSubtargetInfo &STI) const;
  uint64_t getImm64OpValue(const MCInst &MI, unsigned OpNo,
                           SmallVectorImpl<MCFixup> &Fixups,
                           const MCSubtargetInfo &STI) const;
  uint64_t getImm62OpValue(const MCInst &MI, unsigned OpNo,
                           SmallVectorImpl<MCFixup> &Fixups,
                           const MCSubtargetInfo &STI) const;
  uint64_t getCount2OpValue(const MCInst &MI, unsigned OpNo,
                            SmallVectorImpl<MCFixup> &Fixups,
                            const MCSubtargetInfo &STI) const;
  uint64_t getCount2_3OpValue(const MCInst &MI, unsigned OpNo,
                              SmallVectorImpl<MCFixup> &Fixups,
                              const MCSubtargetInfo &STI) const;
  uint64_t getCCount5OpValue(const MCInst &MI, unsigned OpNo,
                             SmallVectorImpl<MCFixup> &Fixups,
                             const MCSubtargetInfo &STI) const;
  uint64_t getPmpyShrCountOpValue(const MCInst &MI, unsigned OpNo,
                                  SmallVectorImpl<MCFixup> &Fixups,
                                  const MCSubtargetInfo &STI) const;
  uint64_t getTFImm5OpValue(const MCInst &MI, unsigned OpNo,
                            SmallVectorImpl<MCFixup> &Fixups,
                            const MCSubtargetInfo &STI) const;
  uint64_t getLfetchStrideOpValue(const MCInst &MI, unsigned OpNo,
                                  SmallVectorImpl<MCFixup> &Fixups,
                                  const MCSubtargetInfo &STI) const;
  uint64_t getLen4OpValue(const MCInst &MI, unsigned OpNo,
                          SmallVectorImpl<MCFixup> &Fixups,
                          const MCSubtargetInfo &STI) const;
  uint64_t getLen6OpValue(const MCInst &MI, unsigned OpNo,
                          SmallVectorImpl<MCFixup> &Fixups,
                          const MCSubtargetInfo &STI) const;
  uint64_t getCPos6OpValue(const MCInst &MI, unsigned OpNo,
                           SmallVectorImpl<MCFixup> &Fixups,
                           const MCSubtargetInfo &STI) const;
  uint64_t getInc3OpValue(const MCInst &MI, unsigned OpNo,
                          SmallVectorImpl<MCFixup> &Fixups,
                          const MCSubtargetInfo &STI) const;
  uint64_t getMask17OpValue(const MCInst &MI, unsigned OpNo,
                            SmallVectorImpl<MCFixup> &Fixups,
                            const MCSubtargetInfo &STI) const;
  uint64_t getImm44OpValue(const MCInst &MI, unsigned OpNo,
                           SmallVectorImpl<MCFixup> &Fixups,
                           const MCSubtargetInfo &STI) const;
  uint64_t getTag13OpValue(const MCInst &MI, unsigned OpNo,
                           SmallVectorImpl<MCFixup> &Fixups,
                           const MCSubtargetInfo &STI) const;
  uint64_t getBranchTarget25OpValue(const MCInst &MI, unsigned OpNo,
                                    SmallVectorImpl<MCFixup> &Fixups,
                                    const MCSubtargetInfo &STI) const;
  uint64_t getChkTarget25MOpValue(const MCInst &MI, unsigned OpNo,
                                  SmallVectorImpl<MCFixup> &Fixups,
                                  const MCSubtargetInfo &STI) const;
  uint64_t getChkTarget25FOpValue(const MCInst &MI, unsigned OpNo,
                                  SmallVectorImpl<MCFixup> &Fixups,
                                  const MCSubtargetInfo &STI) const;
  uint64_t getBranchTarget64OpValue(const MCInst &MI, unsigned OpNo,
                                    SmallVectorImpl<MCFixup> &Fixups,
                                    const MCSubtargetInfo &STI) const;

private:
  /// Extract the effective IA-64 specifier (folding nested @ltoff(@fptr(...))
  /// etc.) and return the unwrapped inner MCExpr.
  static std::pair<IA64::Specifier, const MCExpr *>
  decomposeSpecifierExpr(const MCExpr *Expr);

  uint64_t encodeSlot(const MCInst &Sub, uint32_t SlotIdx,
                      SmallVectorImpl<MCFixup> &Fixups,
                      const MCSubtargetInfo &STI) const;
};

} // end anonymous namespace

std::pair<IA64::Specifier, const MCExpr *>
IA64MCCodeEmitter::decomposeSpecifierExpr(const MCExpr *Expr) {
  const auto *Outer = dyn_cast<MCSpecifierExpr>(Expr);
  if (!Outer)
    return {IA64::S_None, Expr};

  auto OuterSpec = static_cast<IA64::Specifier>(Outer->getSpecifier());
  const MCExpr *Sub = Outer->getSubExpr();

  if (OuterSpec == IA64::S_LTOFF) {
    if (const auto *Inner = dyn_cast<MCSpecifierExpr>(Sub)) {
      switch (static_cast<IA64::Specifier>(Inner->getSpecifier())) {
      case IA64::S_FPTR:
        return {IA64::S_LTOFF_FPTR, Inner->getSubExpr()};
      case IA64::S_TPREL:
        return {IA64::S_LTOFF_TPREL, Inner->getSubExpr()};
      case IA64::S_DTPMOD:
        return {IA64::S_LTOFF_DTPMOD, Inner->getSubExpr()};
      case IA64::S_DTPREL:
        return {IA64::S_LTOFF_DTPREL, Inner->getSubExpr()};
      default:
        break;
      }
    }
  }

  return {OuterSpec, Sub};
}

uint64_t IA64MCCodeEmitter::getMachineOpValue(
    const MCInst &MI, const MCOperand &MO, SmallVectorImpl<MCFixup> &Fixups,
    const MCSubtargetInfo &STI) const {
  if (MO.isReg())
    return MRI.getEncodingValue(MO.getReg());
  if (MO.isImm())
    return static_cast<uint64_t>(MO.getImm());
  if (MO.isExpr()) {
    int64_t Val = 0;
    if (MO.getExpr()->evaluateAsAbsolute(Val))
      return static_cast<uint64_t>(Val);
  }
  Ctx.reportError(MI.getLoc(), "unexpected IA-64 operand");
  return 0;
}

uint64_t IA64MCCodeEmitter::getSImm14OpValue(
    const MCInst &MI, unsigned OpNo, SmallVectorImpl<MCFixup> &Fixups,
    const MCSubtargetInfo &STI) const {
  const MCOperand &MO = MI.getOperand(OpNo);
  if (MO.isImm())
    return static_cast<uint64_t>(MO.getImm()) & 0x3FFFULL;
  if (MO.isExpr()) {
    auto [Spec, Inner] = decomposeSpecifierExpr(MO.getExpr());
    MCFixupKind Kind = IA64::fixup_ia64_imm14;
    switch (Spec) {
    case IA64::S_None:
      Kind = IA64::fixup_ia64_imm14;
      break;
    case IA64::S_TPREL:
      Kind = IA64::fixup_ia64_tprel14;
      break;
    case IA64::S_DTPREL:
      Kind = IA64::fixup_ia64_dtprel14;
      break;
    case IA64::S_SREL:
      Kind = IA64::fixup_ia64_srel14;
      break;
    default:
      Ctx.reportError(MI.getLoc(),
                      "unsupported relocation specifier for 14-bit immediate");
      return 0;
    }
    Fixups.push_back(MCFixup::create(CurrentSlot, Inner, Kind, false));
    return 0;
  }
  Ctx.reportError(MI.getLoc(), "expected 14-bit signed immediate operand");
  return 0;
}

uint64_t IA64MCCodeEmitter::getSImm22OpValue(
    const MCInst &MI, unsigned OpNo, SmallVectorImpl<MCFixup> &Fixups,
    const MCSubtargetInfo &STI) const {
  const MCOperand &MO = MI.getOperand(OpNo);
  if (MO.isImm())
    return static_cast<uint64_t>(MO.getImm()) & 0x3FFFFFULL;
  if (MO.isExpr()) {
    auto [Spec, Inner] = decomposeSpecifierExpr(MO.getExpr());
    MCFixupKind Kind = IA64::fixup_ia64_imm22;
    bool IsPCRel = false;
    switch (Spec) {
    case IA64::S_None:
      Kind = IA64::fixup_ia64_imm22;
      break;
    case IA64::S_GPREL:
      Kind = IA64::fixup_ia64_gprel22;
      break;
    case IA64::S_LTOFF:
      Kind = IA64::fixup_ia64_ltoff22;
      break;
    case IA64::S_LTOFFX:
      Kind = IA64::fixup_ia64_ltoff22x;
      break;
    case IA64::S_LTOFF_FPTR:
      Kind = IA64::fixup_ia64_ltoff_fptr22;
      break;
    case IA64::S_SECREL:
      Kind = IA64::fixup_ia64_secrel22;
      break;
    case IA64::S_PCREL:
      Kind = IA64::fixup_ia64_pcrel22;
      IsPCRel = true;
      break;
    case IA64::S_PLTOFF:
      Kind = IA64::fixup_ia64_pltoff22;
      break;
    case IA64::S_TPREL:
      Kind = IA64::fixup_ia64_tprel22;
      break;
    case IA64::S_LTOFF_TPREL:
      Kind = IA64::fixup_ia64_ltoff_tprel22;
      break;
    case IA64::S_DTPREL:
      Kind = IA64::fixup_ia64_dtprel22;
      break;
    case IA64::S_LTOFF_DTPMOD:
      Kind = IA64::fixup_ia64_ltoff_dtpmod22;
      break;
    case IA64::S_LTOFF_DTPREL:
      Kind = IA64::fixup_ia64_ltoff_dtprel22;
      break;
    case IA64::S_SREL:
      Kind = IA64::fixup_ia64_srel22;
      break;
    default:
      Ctx.reportError(MI.getLoc(),
                      "unsupported relocation specifier for 22-bit immediate");
      return 0;
    }
    Fixups.push_back(MCFixup::create(CurrentSlot, Inner, Kind, IsPCRel));
    return 0;
  }
  Ctx.reportError(MI.getLoc(), "expected 22-bit signed immediate operand");
  return 0;
}

uint64_t IA64MCCodeEmitter::getImm64OpValue(
    const MCInst &MI, unsigned OpNo, SmallVectorImpl<MCFixup> &Fixups,
    const MCSubtargetInfo &STI) const {
  const MCOperand &MO = MI.getOperand(OpNo);
  if (MO.isImm()) {
    uint64_t Val = static_cast<uint64_t>(MO.getImm());
    // L-slot (Slot 1) carries bits [62:22]; X-slot (Slot 2) carries bit [63]
    // and bits [21:0] (extracted by TableGen from the return value).
    CurrentLSlot = (Val >> 22) & IA64::SlotBitMask;
    return Val;
  }
  if (MO.isExpr()) {
    CurrentLSlot = 0;
    auto [Spec, Inner] = decomposeSpecifierExpr(MO.getExpr());
    bool IsCOFF = Ctx.getTargetTriple().isOSBinFormatCOFF();
    MCFixupKind Kind = IA64::fixup_ia64_imm64;
    bool IsPCRel = false;
    switch (Spec) {
    case IA64::S_None:
      Kind = IA64::fixup_ia64_imm64;
      break;
    case IA64::S_GPREL:
      Kind = IsCOFF ? IA64::fixup_ia64_immgprel64 : IA64::fixup_ia64_gprel64i;
      break;
    case IA64::S_LTOFF:
      Kind = IA64::fixup_ia64_ltoff64i;
      break;
    case IA64::S_LTOFF_FPTR:
      Kind = IA64::fixup_ia64_ltoff_fptr64i;
      break;
    case IA64::S_FPTR:
      Kind = IA64::fixup_ia64_fptr64i;
      break;
    case IA64::S_SECREL:
      Kind = IA64::fixup_ia64_secrel64i;
      break;
    case IA64::S_PCREL:
      Kind = IA64::fixup_ia64_pcrel64i;
      IsPCRel = true;
      break;
    case IA64::S_PLTOFF:
      Kind = IA64::fixup_ia64_pltoff64i;
      break;
    case IA64::S_TPREL:
      Kind = IA64::fixup_ia64_tprel64i;
      break;
    case IA64::S_DTPREL:
      Kind = IA64::fixup_ia64_dtprel64i;
      break;
    default:
      Ctx.reportError(MI.getLoc(),
                      "unsupported relocation specifier for 64-bit immediate");
      return 0;
    }
    // MLX movl relocations always reference Slot 1 in both COFF and ELF.
    Fixups.push_back(MCFixup::create(1, Inner, Kind, IsPCRel));
    return 0;
  }
  Ctx.reportError(MI.getLoc(), "expected 64-bit immediate operand");
  return 0;
}

uint64_t IA64MCCodeEmitter::getImm62OpValue(
    const MCInst &MI, unsigned OpNo, SmallVectorImpl<MCFixup> &Fixups,
    const MCSubtargetInfo &STI) const {
  const MCOperand &MO = MI.getOperand(OpNo);
  if (MO.isImm()) {
    uint64_t Val = static_cast<uint64_t>(MO.getImm());
    CurrentLSlot = (Val >> 21) & IA64::SlotBitMask;
    return Val & 0x1FFFFFULL;
  }
  CurrentLSlot = 0;
  Ctx.reportError(MI.getLoc(), "expected 62-bit immediate operand");
  return 0;
}

uint64_t IA64MCCodeEmitter::getCount2OpValue(
    const MCInst &MI, unsigned OpNo, SmallVectorImpl<MCFixup> &Fixups,
    const MCSubtargetInfo &STI) const {
  int64_t Val = MI.getOperand(OpNo).getImm();
  if (Val < 1 || Val > 4)
    Ctx.reportError(MI.getLoc(), "shladd shift count must be in range 1..4");
  return static_cast<uint64_t>(Val - 1) & 0x3ULL;
}

uint64_t IA64MCCodeEmitter::getCount2_3OpValue(
    const MCInst &MI, unsigned OpNo, SmallVectorImpl<MCFixup> &Fixups,
    const MCSubtargetInfo &STI) const {
  int64_t Val = MI.getOperand(OpNo).getImm();
  if (Val < 1 || Val > 3)
    Ctx.reportError(MI.getLoc(),
                    "parallel shift-add count must be in range 1..3");
  return static_cast<uint64_t>(Val - 1) & 0x3ULL;
}

uint64_t IA64MCCodeEmitter::getCCount5OpValue(
    const MCInst &MI, unsigned OpNo, SmallVectorImpl<MCFixup> &Fixups,
    const MCSubtargetInfo &STI) const {
  int64_t Val = MI.getOperand(OpNo).getImm();
  if (Val < 0 || Val > 31)
    Ctx.reportError(MI.getLoc(), "parallel shift count must be in range 0..31");
  return static_cast<uint64_t>(31 - Val) & 0x1FULL;
}

uint64_t IA64MCCodeEmitter::getPmpyShrCountOpValue(
    const MCInst &MI, unsigned OpNo, SmallVectorImpl<MCFixup> &Fixups,
    const MCSubtargetInfo &STI) const {
  switch (MI.getOperand(OpNo).getImm()) {
  case 0:
    return 0;
  case 7:
    return 1;
  case 15:
    return 2;
  case 16:
    return 3;
  default:
    Ctx.reportError(MI.getLoc(),
                    "pmpyshr2 shift count must be one of 0, 7, 15, or 16");
    return 0;
  }
}

uint64_t IA64MCCodeEmitter::getTFImm5OpValue(
    const MCInst &MI, unsigned OpNo, SmallVectorImpl<MCFixup> &Fixups,
    const MCSubtargetInfo &STI) const {
  int64_t Val = MI.getOperand(OpNo).getImm();
  if (Val < 32 || Val > 63)
    Ctx.reportError(MI.getLoc(), "tf immediate must be in range 32..63");
  return static_cast<uint64_t>(Val - 32) & 0x1FULL;
}

uint64_t IA64MCCodeEmitter::getLfetchStrideOpValue(
    const MCInst &MI, unsigned OpNo, SmallVectorImpl<MCFixup> &Fixups,
    const MCSubtargetInfo &STI) const {
  int64_t Val = MI.getOperand(OpNo).getImm();
  if (Val < -1024 || Val > 1023)
    Ctx.reportError(MI.getLoc(),
                    "lfetch.count stride must be in range -1024..1023");
  return static_cast<uint64_t>(Val >> 6) & 0x1FULL;
}

uint64_t IA64MCCodeEmitter::getLen4OpValue(
    const MCInst &MI, unsigned OpNo, SmallVectorImpl<MCFixup> &Fixups,
    const MCSubtargetInfo &STI) const {
  int64_t Val = MI.getOperand(OpNo).getImm();
  if (Val < 1 || Val > 16)
    Ctx.reportError(MI.getLoc(), "dep length must be in range 1..16");
  return static_cast<uint64_t>(Val - 1) & 0xFULL;
}

uint64_t IA64MCCodeEmitter::getLen6OpValue(
    const MCInst &MI, unsigned OpNo, SmallVectorImpl<MCFixup> &Fixups,
    const MCSubtargetInfo &STI) const {
  int64_t Val = MI.getOperand(OpNo).getImm();
  if (Val < 1 || Val > 64)
    Ctx.reportError(MI.getLoc(), "bitfield length must be in range 1..64");
  return static_cast<uint64_t>(Val - 1) & 0x3FULL;
}

uint64_t IA64MCCodeEmitter::getCPos6OpValue(
    const MCInst &MI, unsigned OpNo, SmallVectorImpl<MCFixup> &Fixups,
    const MCSubtargetInfo &STI) const {
  int64_t Val = MI.getOperand(OpNo).getImm();
  if (Val < 0 || Val > 63)
    Ctx.reportError(MI.getLoc(), "bit position must be in range 0..63");
  return static_cast<uint64_t>(63 - Val) & 0x3FULL;
}

uint64_t IA64MCCodeEmitter::getInc3OpValue(
    const MCInst &MI, unsigned OpNo, SmallVectorImpl<MCFixup> &Fixups,
    const MCSubtargetInfo &STI) const {
  switch (MI.getOperand(OpNo).getImm()) {
  case 16:
    return 0;
  case 8:
    return 1;
  case 4:
    return 2;
  case 1:
    return 3;
  case -1:
    return 4;
  case -4:
    return 5;
  case -8:
    return 6;
  case -16:
    return 7;
  default:
    Ctx.reportError(MI.getLoc(),
                    "fetchadd increment must be one of -16,-8,-4,-1,1,4,8,16");
    return 0;
  }
}

uint64_t IA64MCCodeEmitter::getMask17OpValue(
    const MCInst &MI, unsigned OpNo, SmallVectorImpl<MCFixup> &Fixups,
    const MCSubtargetInfo &STI) const {
  int64_t Val = MI.getOperand(OpNo).getImm();
  return (static_cast<uint64_t>(Val) >> 1) & 0xFFFFULL;
}

uint64_t IA64MCCodeEmitter::getImm44OpValue(
    const MCInst &MI, unsigned OpNo, SmallVectorImpl<MCFixup> &Fixups,
    const MCSubtargetInfo &STI) const {
  int64_t Val = MI.getOperand(OpNo).getImm();
  return (static_cast<uint64_t>(Val) >> 16) & 0xFFFFFFFULL;
}

uint64_t IA64MCCodeEmitter::getTag13OpValue(
    const MCInst &MI, unsigned OpNo, SmallVectorImpl<MCFixup> &Fixups,
    const MCSubtargetInfo &STI) const {
  const MCOperand &MO = MI.getOperand(OpNo);
  if (MO.isImm())
    return (static_cast<uint64_t>(MO.getImm()) >> 4) & 0x1FFULL;
  if (MO.isExpr()) {
    int64_t Val = 0;
    if (MO.getExpr()->evaluateAsAbsolute(Val))
      return (static_cast<uint64_t>(Val) >> 4) & 0x1FFULL;
  }
  return 0;
}

uint64_t IA64MCCodeEmitter::getBranchTarget25OpValue(
    const MCInst &MI, unsigned OpNo, SmallVectorImpl<MCFixup> &Fixups,
    const MCSubtargetInfo &STI) const {
  const MCOperand &MO = MI.getOperand(OpNo);
  if (MO.isImm())
    return (static_cast<uint64_t>(MO.getImm()) >> 4) & 0x1FFFFFULL;
  if (MO.isExpr()) {
    auto [Spec, Inner] = decomposeSpecifierExpr(MO.getExpr());
    (void)Spec;
    Fixups.push_back(MCFixup::create(CurrentSlot, Inner,
                                     IA64::fixup_ia64_pcrel21b, true));
    return 0;
  }
  Ctx.reportError(MI.getLoc(), "expected 25-bit PC-relative branch target");
  return 0;
}

uint64_t IA64MCCodeEmitter::getChkTarget25MOpValue(
    const MCInst &MI, unsigned OpNo, SmallVectorImpl<MCFixup> &Fixups,
    const MCSubtargetInfo &STI) const {
  const MCOperand &MO = MI.getOperand(OpNo);
  if (MO.isImm())
    return (static_cast<uint64_t>(MO.getImm()) >> 4) & 0x1FFFFFULL;
  if (MO.isExpr()) {
    auto [Spec, Inner] = decomposeSpecifierExpr(MO.getExpr());
    (void)Spec;
    Fixups.push_back(MCFixup::create(CurrentSlot, Inner,
                                     IA64::fixup_ia64_pcrel21m, true));
    return 0;
  }
  Ctx.reportError(MI.getLoc(), "expected 25-bit M/I check target");
  return 0;
}

uint64_t IA64MCCodeEmitter::getChkTarget25FOpValue(
    const MCInst &MI, unsigned OpNo, SmallVectorImpl<MCFixup> &Fixups,
    const MCSubtargetInfo &STI) const {
  const MCOperand &MO = MI.getOperand(OpNo);
  if (MO.isImm())
    return (static_cast<uint64_t>(MO.getImm()) >> 4) & 0x1FFFFFULL;
  if (MO.isExpr()) {
    auto [Spec, Inner] = decomposeSpecifierExpr(MO.getExpr());
    (void)Spec;
    Fixups.push_back(MCFixup::create(CurrentSlot, Inner,
                                     IA64::fixup_ia64_pcrel21f, true));
    return 0;
  }
  Ctx.reportError(MI.getLoc(), "expected 25-bit F check target");
  return 0;
}

uint64_t IA64MCCodeEmitter::getBranchTarget64OpValue(
    const MCInst &MI, unsigned OpNo, SmallVectorImpl<MCFixup> &Fixups,
    const MCSubtargetInfo &STI) const {
  const MCOperand &MO = MI.getOperand(OpNo);
  if (MO.isImm()) {
    uint64_t D60 = (static_cast<uint64_t>(MO.getImm() >> 4)) &
                   ((1ULL << 60) - 1);
    // L-slot bits [40:2] carry disp60[58:20]; L[1:0] are zero.
    CurrentLSlot = ((D60 >> 20) & 0x7FFFFFFFFFULL) << 2;
    return D60;
  }
  if (MO.isExpr()) {
    CurrentLSlot = 0;
    auto [Spec, Inner] = decomposeSpecifierExpr(MO.getExpr());
    (void)Spec;
    // MLX brl relocations use Slot 1 in both COFF (PCREL60B) and ELF.
    Fixups.push_back(
        MCFixup::create(1, Inner, IA64::fixup_ia64_pcrel60b, true));
    return 0;
  }
  Ctx.reportError(MI.getLoc(), "expected 64-bit PC-relative branch target");
  return 0;
}

uint64_t IA64MCCodeEmitter::encodeSlot(const MCInst &Sub, uint32_t SlotIdx,
                                       SmallVectorImpl<MCFixup> &Fixups,
                                       const MCSubtargetInfo &STI) const {
  CurrentSlot = SlotIdx;
  CurrentLSlot = 0;
  uint64_t Bits = getBinaryCodeForInstr(Sub, Fixups, STI);

  // ld8.mov encodes identically to ld8 M1 plus an R_IA_64_LDXMOV marker
  // relocation referencing operand 2 ($sym).
  if (Sub.getOpcode() == IA64::LD8_MOV && Sub.getNumOperands() > 2 &&
      Sub.getOperand(2).isExpr()) {
    auto [Spec, Inner] = decomposeSpecifierExpr(Sub.getOperand(2).getExpr());
    (void)Spec;
    Fixups.push_back(
        MCFixup::create(SlotIdx, Inner, IA64::fixup_ia64_ldxmov, false));
  }

  return Bits & IA64::SlotBitMask;
}

void IA64MCCodeEmitter::encodeInstruction(const MCInst &MI,
                                          SmallVectorImpl<char> &CB,
                                          SmallVectorImpl<MCFixup> &Fixups,
                                          const MCSubtargetInfo &STI) const {
  uint8_t Template = 0x09;
  uint64_t Slots[3] = {IA64::NOP_ENC_M, IA64::NOP_ENC_M, IA64::NOP_ENC_I};

  if (MI.getOpcode() == IA64::BUNDLE) {
    assert(MI.getNumOperands() >= 1 && MI.getOperand(0).isImm() &&
           "IA64::BUNDLE operand 0 must be 5-bit template");
    Template = static_cast<uint8_t>(MI.getOperand(0).getImm() & 0x1F);
    const IA64::TemplateInfo &TI = IA64::getTemplateInfo(Template);
    if (!TI.Valid) {
      Ctx.reportError(MI.getLoc(), "invalid reserved IA-64 bundle template");
      return;
    }

    if (TI.SlotUnits[1] == IA64::UnitL) {
      // MLX bundle: Op1 = Slot 0 (M-slot), Op2 = X-slot instruction (sets L+X).
      Slots[0] = (MI.getNumOperands() > 1 && MI.getOperand(1).isInst())
                     ? encodeSlot(*MI.getOperand(1).getInst(), 0, Fixups, STI)
                     : IA64::NOP_ENC_M;
      if (MI.getNumOperands() > 2 && MI.getOperand(2).isInst()) {
        Slots[2] = encodeSlot(*MI.getOperand(2).getInst(), 1, Fixups, STI);
        Slots[1] = CurrentLSlot;
      } else {
        Slots[1] = 0;
        Slots[2] = IA64::NOP_ENC_X;
      }
    } else {
      for (uint32_t S = 0; S < 3; ++S) {
        if (1 + S < MI.getNumOperands() && MI.getOperand(1 + S).isInst())
          Slots[S] = encodeSlot(*MI.getOperand(1 + S).getInst(), S, Fixups, STI);
        else
          Slots[S] = IA64::getCanonicalNopForUnit(TI.SlotUnits[S]);
      }
    }
  } else {
    // Gracefully wrap a standalone instruction in a legal 1-instruction bundle
    // with an end stop bit.
    if (MI.getOpcode() == IA64::STOP)
      return;

    const MCInstrDesc &Desc = MCII.get(MI.getOpcode());
    IA64::UnitKind Unit = IA64::getUnitKind(Desc.TSFlags);
    switch (Unit) {
    case IA64::UnitM:
    case IA64::UnitA:
      Template = 0x09; // .mmi + ;;
      Slots[0] = encodeSlot(MI, 0, Fixups, STI);
      Slots[1] = IA64::NOP_ENC_M;
      Slots[2] = IA64::NOP_ENC_I;
      break;
    case IA64::UnitI:
      Template = 0x09; // .mmi + ;;
      Slots[0] = IA64::NOP_ENC_M;
      Slots[1] = IA64::NOP_ENC_M;
      Slots[2] = encodeSlot(MI, 2, Fixups, STI);
      break;
    case IA64::UnitF:
      Template = 0x0D; // .mfi + ;;
      Slots[0] = IA64::NOP_ENC_M;
      Slots[1] = encodeSlot(MI, 1, Fixups, STI);
      Slots[2] = IA64::NOP_ENC_I;
      break;
    case IA64::UnitB:
      Template = 0x11; // .mib + ;;
      Slots[0] = IA64::NOP_ENC_M;
      Slots[1] = IA64::NOP_ENC_I;
      Slots[2] = encodeSlot(MI, 2, Fixups, STI);
      break;
    case IA64::UnitX:
      Template = 0x05; // .mlx + ;;
      Slots[0] = IA64::NOP_ENC_M;
      Slots[2] = encodeSlot(MI, 1, Fixups, STI);
      Slots[1] = CurrentLSlot;
      break;
    case IA64::UnitL:
    case IA64::UnitNone:
      Ctx.reportError(MI.getLoc(),
                      "cannot directly emit pseudo/non-slot IA-64 instruction");
      return;
    }
  }

  uint64_t Lo64 = 0, Hi64 = 0;
  IA64::packBundle(Template, Slots[0], Slots[1], Slots[2], Lo64, Hi64);
  support::endian::write(CB, Lo64, endianness::little);
  support::endian::write(CB, Hi64, endianness::little);
  ++MCNumBundlesEmitted;
}

MCCodeEmitter *llvm::createIA64MCCodeEmitter(const MCInstrInfo &MCII,
                                             MCContext &Ctx) {
  return new IA64MCCodeEmitter(MCII, Ctx);
}

#include "IA64GenMCCodeEmitter.inc"
