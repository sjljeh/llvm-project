//===-- IA64ELFStreamer.cpp - IA-64 ELF Object & Target Streamers ---------===//
//
// Part of the LLVM Project, under the Apache License v2.0 with LLVM Exceptions.
// See https://llvm.org/LICENSE.txt for license information.
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
//
//===----------------------------------------------------------------------===//
//
// Implements IA64ELFStreamer (recursing visitUsedExpr into IA64::BUNDLE
// sub-instructions) and IA64TargetELFStreamer (emitting EF_IA_64_ABI64,
// .IA_64.unwind SHT_IA_64_UNWIND 24-byte SEGREL64 tables, and
// .IA_64.unwind_info Version 1 headers + SCRA descriptors).
//
//===----------------------------------------------------------------------===//

#include "IA64BaseInfo.h"
#include "IA64MCTargetDesc.h"
#include "IA64TargetStreamer.h"
#include "llvm/BinaryFormat/ELF.h"
#include "llvm/MC/MCAsmBackend.h"
#include "llvm/MC/MCCodeEmitter.h"
#include "llvm/MC/MCContext.h"
#include "llvm/MC/MCELFObjectWriter.h"
#include "llvm/MC/MCELFStreamer.h"
#include "llvm/MC/MCExpr.h"
#include "llvm/MC/MCInst.h"
#include "llvm/MC/MCObjectWriter.h"
#include "llvm/MC/MCSectionELF.h"
#include "llvm/MC/MCSubtargetInfo.h"
#include "llvm/MC/MCSymbolELF.h"
#include "llvm/Support/Casting.h"
#include "llvm/Support/IA64Unwind.h"
#include "llvm/TargetParser/Triple.h"

using namespace llvm;

namespace {

/// ELF object streamer that visits expression operands inside nested
/// IA64::BUNDLE sub-instructions so all referenced symbols are registered
/// before object emission (Hexagon bundle streamer pattern).
class IA64ELFStreamer final : public MCELFStreamer {
  void visitSubInstExprs(const MCInst &Inst) {
    for (const MCOperand &MO : Inst) {
      if (MO.isExpr())
        visitUsedExpr(*MO.getExpr());
      else if (MO.isInst())
        visitSubInstExprs(*MO.getInst());
    }
  }

public:
  IA64ELFStreamer(MCContext &Context, std::unique_ptr<MCAsmBackend> TAB,
                  std::unique_ptr<MCObjectWriter> OW,
                  std::unique_ptr<MCCodeEmitter> Emitter)
      : MCELFStreamer(Context, std::move(TAB), std::move(OW),
                      std::move(Emitter)) {}

  void emitInstruction(const MCInst &Inst,
                       const MCSubtargetInfo &STI) override {
    if (Inst.getOpcode() == IA64::BUNDLE)
      visitSubInstExprs(Inst);
    MCELFStreamer::emitInstruction(Inst, STI);
    if (auto *TS = static_cast<IA64TargetStreamer *>(getTargetStreamer()))
      TS->noteBundleEmitted();
  }
};

/// ELF target streamer implementing IA-64 e_flags and .IA_64.unwind /
/// .IA_64.unwind_info emission.
class IA64TargetELFStreamer final : public IA64TargetObjectStreamer {
  MCELFStreamer &getELFStreamer() {
    return static_cast<MCELFStreamer &>(Streamer);
  }

protected:
  void onBeginProc(ArrayRef<MCSymbol *> Syms) override {
    for (MCSymbol *Sym : Syms)
      Streamer.emitSymbolAttribute(Sym, MCSA_ELF_TypeFunction);
  }

  void emitUnwindInfoSection(ArrayRef<uint8_t> DescBytes, uint32_t LengthQwords,
                             uint16_t Flags, MCSymbol *Personality,
                             bool KeepInUnwindInfoSection) override {
    MCContext &Ctx = getContext();
    const auto *CodeELFSec =
        static_cast<const MCSectionELF *>(CurProc.CodeSection);
    const MCSymbolELF *Group = CodeELFSec ? CodeELFSec->getGroup() : nullptr;
    bool IsComdat = CodeELFSec && CodeELFSec->isComdat();
    unsigned SecFlags = ELF::SHF_ALLOC | (Group ? ELF::SHF_GROUP : 0U);
    MCSectionELF *InfoSec = Ctx.getELFSection(
        ".IA_64.unwind_info", ELF::SHT_PROGBITS, SecFlags, 0, Group, IsComdat,
        MCSection::NonUniqueID, nullptr);
    Streamer.switchSection(InfoSec);
    Streamer.emitValueToAlignment(Align(8));
    Streamer.emitLabel(CurProc.UnwindInfoSym);

    // Version 1 ELF 64-bit header word: [63:48]=1, [47:32]=flags, [31:0]=len.
    uint64_t HeaderWord = IA64Unwind::encodeELFUnwindHeader(
        IA64Unwind::VersionELF, Flags, LengthQwords);
    Streamer.emitInt64(HeaderWord);

    if (!DescBytes.empty())
      Streamer.emitBytes(StringRef(
          reinterpret_cast<const char *>(DescBytes.data()), DescBytes.size()));

    if (Personality) {
      // Per SCRA §11.4.1 / ELF64 psABI, the .IA_64.unwind_info personality
      // word holds a GP-relative offset to the linkage-table entry containing
      // the official function descriptor (R_IA_64_LTOFF_FPTR64LSB/MSB).
      const MCExpr *PersRef = MCSymbolRefExpr::create(Personality, Ctx);
      const MCExpr *PersLtoffFptr =
          MCSpecifierExpr::create(PersRef, IA64::S_LTOFF_FPTR, Ctx);
      Streamer.emitValue(PersLtoffFptr, 8);
    }

    if (!KeepInUnwindInfoSection && CurProc.CodeSection)
      Streamer.switchSection(CurProc.CodeSection, CurProc.CodeSubSection);
  }

  void emitUnwindTableEntry() override {
    MCContext &Ctx = getContext();
    const auto *CodeELFSec =
        static_cast<const MCSectionELF *>(CurProc.CodeSection);
    const MCSymbolELF *Group = CodeELFSec ? CodeELFSec->getGroup() : nullptr;
    bool IsComdat = CodeELFSec && CodeELFSec->isComdat();
    const MCSymbolELF *LinkedToSym = nullptr;
    if (CurProc.CodeSection)
      LinkedToSym =
          static_cast<const MCSymbolELF *>(CurProc.CodeSection->getBeginSymbol());

    unsigned Flags = ELF::SHF_ALLOC | (Group ? ELF::SHF_GROUP : 0U);
    if (LinkedToSym)
      Flags |= ELF::SHF_LINK_ORDER;

    MCSectionELF *UnwSec = Ctx.getELFSection(
        ".IA_64.unwind", ELF::SHT_IA_64_UNWIND, Flags, 0, Group, IsComdat,
        MCSection::NonUniqueID, LinkedToSym);
    Streamer.switchSection(UnwSec);
    Streamer.emitValueToAlignment(Align(8));

    auto emitSegRel64 = [&](const MCSymbol *Sym) {
      const MCExpr *Ref = MCSymbolRefExpr::create(Sym, Ctx);
      const MCExpr *SegRel = MCSpecifierExpr::create(Ref, IA64::S_SEGREL, Ctx);
      Streamer.emitValue(SegRel, 8);
    };

    emitSegRel64(CurProc.BeginSym);
    emitSegRel64(CurProc.EndSym);
    emitSegRel64(CurProc.UnwindInfoSym);
  }

  void onEndProc(ArrayRef<MCSymbol *> Syms) override {
    if (CurProc.SuppressELFSize)
      return;
    MCContext &Ctx = getContext();
    const MCExpr *SizeExpr = MCBinaryExpr::createSub(
        MCSymbolRefExpr::create(CurProc.EndSym, Ctx),
        MCSymbolRefExpr::create(CurProc.BeginSym, Ctx), Ctx);
    for (MCSymbol *Sym : Syms) {
      if (Sym->isDefined() && !Sym->isTemporary())
        Streamer.emitELFSize(Sym, SizeExpr);
    }
  }

public:
  IA64TargetELFStreamer(MCStreamer &S, const MCSubtargetInfo &STI)
      : IA64TargetObjectStreamer(S) {
    ELFObjectWriter &W = getELFStreamer().getWriter();
    unsigned EFlags = W.getELFHeaderEFlags();
    EFlags |= ELF::EF_IA_64_ABI64;
    if (!STI.getTargetTriple().isLittleEndian())
      EFlags |= ELF::EF_IA_64_BE;
    W.setELFHeaderEFlags(EFlags);
  }
};

} // end anonymous namespace

MCStreamer *llvm::createIA64ELFStreamer(const Triple &T, MCContext &Context,
                                        std::unique_ptr<MCAsmBackend> &&MAB,
                                        std::unique_ptr<MCObjectWriter> &&OW,
                                        std::unique_ptr<MCCodeEmitter> &&CE) {
  return new IA64ELFStreamer(Context, std::move(MAB), std::move(OW),
                             std::move(CE));
}

MCTargetStreamer *
llvm::createIA64ELFTargetStreamer(MCStreamer &S, const MCSubtargetInfo &STI) {
  return new IA64TargetELFStreamer(S, STI);
}
