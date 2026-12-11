//===-- IA64WinCOFFStreamer.cpp - IA-64 WinCOFF Object & Target Streamers -===//
//
// Part of the LLVM Project, under the Apache License v2.0 with LLVM Exceptions.
// See https://llvm.org/LICENSE.txt for license information.
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
//
//===----------------------------------------------------------------------===//
//
// Implements IA64WinCOFFStreamer (recursing visitUsedExpr into IA64::BUNDLE
// sub-instructions) and IA64TargetWinCOFFStreamer (emitting Windows IA-64
// .pdata 12-byte DIR32NB triples, .xdata Version 3 headers + SCRA descriptors,
// and .rdata COMDAT 16-byte Plabels {DIR64 .foo, DIR64 _gp}).
//
//===----------------------------------------------------------------------===//

#include "IA64BaseInfo.h"
#include "IA64MCTargetDesc.h"
#include "IA64TargetStreamer.h"
#include "llvm/BinaryFormat/COFF.h"
#include "llvm/MC/MCAsmBackend.h"
#include "llvm/MC/MCCodeEmitter.h"
#include "llvm/MC/MCContext.h"
#include "llvm/MC/MCExpr.h"
#include "llvm/MC/MCInst.h"
#include "llvm/MC/MCObjectWriter.h"
#include "llvm/MC/MCSectionCOFF.h"
#include "llvm/MC/MCSymbolCOFF.h"
#include "llvm/MC/MCSubtargetInfo.h"
#include "llvm/MC/MCSymbol.h"
#include "llvm/MC/MCWinCOFFStreamer.h"
#include "llvm/Support/Casting.h"
#include "llvm/Support/IA64Unwind.h"

using namespace llvm;

namespace {

/// WinCOFF object streamer that visits expression operands inside nested
/// IA64::BUNDLE sub-instructions so every referenced symbol is registered in
/// the COFF symbol table before object emission.
class IA64WinCOFFStreamer final : public MCWinCOFFStreamer {
  void visitSubInstExprs(const MCInst &Inst) {
    for (const MCOperand &MO : Inst) {
      if (MO.isExpr())
        visitUsedExpr(*MO.getExpr());
      else if (MO.isInst())
        visitSubInstExprs(*MO.getInst());
    }
  }

public:
  IA64WinCOFFStreamer(MCContext &Context, std::unique_ptr<MCAsmBackend> MAB,
                      std::unique_ptr<MCObjectWriter> OW,
                      std::unique_ptr<MCCodeEmitter> CE)
      : MCWinCOFFStreamer(Context, std::move(MAB), std::move(CE),
                          std::move(OW)) {}

  void emitInstruction(const MCInst &Inst,
                       const MCSubtargetInfo &STI) override {
    if (Inst.getOpcode() == IA64::BUNDLE)
      visitSubInstExprs(Inst);
    MCWinCOFFStreamer::emitInstruction(Inst, STI);
    if (auto *TS = static_cast<IA64TargetStreamer *>(getTargetStreamer()))
      TS->noteBundleEmitted();
  }

  // Coordinate WinException's generic WinCFI hooks with IA64TargetWinCOFFStreamer
  // so Windows IA-64 emits SCRA Version 3 .xdata/.pdata instead of x64 .seh_*.
  void emitWinCFIStartProc(const MCSymbol *Symbol,
                           SMLoc Loc = SMLoc()) override {
    auto *TS = static_cast<IA64TargetStreamer *>(getTargetStreamer());
    if (!TS->isProcActive())
      TS->emitProc({const_cast<MCSymbol *>(Symbol)});
  }

  void emitWinEHHandler(const MCSymbol *Sym, bool Unwind, bool Except,
                        SMLoc Loc = SMLoc()) override {
    auto *TS = static_cast<IA64TargetStreamer *>(getTargetStreamer());
    uint16_t Flags = 0;
    if (Except)
      Flags |= IA64Unwind::UNW_FLAG_EHANDLER;
    if (Unwind)
      Flags |= IA64Unwind::UNW_FLAG_UHANDLER;
    TS->setUnwindFlags(Flags);
    TS->emitUnwindPersonality(const_cast<MCSymbol *>(Sym));
  }

  void emitWinEHHandlerData(SMLoc Loc = SMLoc()) override {
    auto *TS = static_cast<IA64TargetStreamer *>(getTargetStreamer());
    TS->emitUnwindHandlerData();
  }

  void emitWinCFIEndProc(SMLoc Loc = SMLoc()) override {
    auto *TS = static_cast<IA64TargetStreamer *>(getTargetStreamer());
    if (TS->isProcActive())
      TS->emitEndp({});
  }

  void emitWindowsUnwindTables(WinEH::FrameInfo * /*Frame*/) override {}
  void emitWindowsUnwindTables() override {}

  void emitIdent(StringRef IdentString) override {
    MCContext &Ctx = getContext();
    MCSectionCOFF *CommentSec = Ctx.getCOFFSection(
        ".comment",
        COFF::IMAGE_SCN_LNK_INFO | COFF::IMAGE_SCN_LNK_REMOVE);
    bool HasSec = (getCurrentSectionOnly() != nullptr);
    if (HasSec)
      pushSection();
    switchSection(CommentSec);
    emitBytes(IdentString);
    emitInt8(0);
    if (HasSec)
      popSection();
  }
};

/// WinCOFF target streamer implementing Windows IA-64 .pdata, .xdata (Ver 3),
/// and .rdata COMDAT Plabel emission.
class IA64TargetWinCOFFStreamer final : public IA64TargetObjectStreamer {
protected:
  void onBeginProc(ArrayRef<MCSymbol *> Syms) override {
    for (MCSymbol *Sym : Syms) {
      Streamer.beginCOFFSymbolDef(Sym);
      Streamer.emitCOFFSymbolType(COFF::IMAGE_SYM_DTYPE_FUNCTION
                                  << COFF::SCT_COMPLEX_TYPE_SHIFT);
      Streamer.endCOFFSymbolDef();
    }
  }

  void emitUnwindInfoSection(ArrayRef<uint8_t> DescBytes, uint32_t LengthQwords,
                             uint16_t Flags, MCSymbol *Personality,
                             bool KeepInUnwindInfoSection) override {
    MCContext &Ctx = getContext();
    MCSectionCOFF *XDataSec = Ctx.getCOFFSection(
        ".xdata",
        COFF::IMAGE_SCN_CNT_INITIALIZED_DATA | COFF::IMAGE_SCN_MEM_READ);
    if (const auto *CodeCOFF =
            static_cast<const MCSectionCOFF *>(CurProc.CodeSection)) {
      if (const MCSymbol *KeySym = CodeCOFF->getCOMDATSymbol())
        XDataSec = Ctx.getAssociativeCOFFSection(XDataSec, KeySym);
    }
    XDataSec->ensureMinAlignment(Align(8));
    Streamer.switchSection(XDataSec);
    Streamer.emitValueToAlignment(Align(8));
    Streamer.emitLabel(CurProc.UnwindInfoSym);

    // Windows IA-64 .xdata Version 3 header: {u16 Version=3, u16 Flags,
    // u32 DataLengthQwords}.
    Streamer.emitInt16(IA64Unwind::VersionWin);
    Streamer.emitInt16(Flags);
    Streamer.emitInt32(LengthQwords);

    if (!DescBytes.empty())
      Streamer.emitBytes(StringRef(
          reinterpret_cast<const char *>(DescBytes.data()), DescBytes.size()));

    if (Personality)
      Streamer.emitCOFFImgRel32(Personality, 0);

    if (!KeepInUnwindInfoSection && CurProc.CodeSection)
      Streamer.switchSection(CurProc.CodeSection, CurProc.CodeSubSection);
  }

  void emitUnwindTableEntry() override {
    MCContext &Ctx = getContext();
    MCSectionCOFF *PDataSec = Ctx.getCOFFSection(
        ".pdata",
        COFF::IMAGE_SCN_CNT_INITIALIZED_DATA | COFF::IMAGE_SCN_MEM_READ);
    if (const auto *CodeCOFF =
            static_cast<const MCSectionCOFF *>(CurProc.CodeSection)) {
      if (const MCSymbol *KeySym = CodeCOFF->getCOMDATSymbol())
        PDataSec = Ctx.getAssociativeCOFFSection(PDataSec, KeySym);
    }
    PDataSec->ensureMinAlignment(Align(4));
    Streamer.switchSection(PDataSec);
    Streamer.emitValueToAlignment(Align(4));
    Streamer.emitCOFFImgRel32(CurProc.BeginSym, 0);
    Streamer.emitCOFFImgRel32(CurProc.EndSym, 0);
    Streamer.emitCOFFImgRel32(CurProc.UnwindInfoSym, 0);
  }

  void onEndProc(ArrayRef<MCSymbol *> Syms) override {
    // Windows IA-64 COFF dual-symbol convention: if `.proc .foo` is used,
    // automatically synthesize the 16-byte .rdata COMDAT Plabel `foo` pointing
    // to `{ DIR64 .foo, DIR64 _gp }` unless already explicitly emitted or
    // suppressed for a split cold `.text$zy` sub-procedure.
    if (!CurProc.PlabelEmitted && !CurProc.SuppressPlabel) {
      for (MCSymbol *CodeSym : Syms) {
        StringRef Name = CodeSym->getName();
        if (Name.size() > 1 && Name.starts_with(".") &&
            !Name.starts_with(".LBB")) {
          MCSymbol *FuncSym =
              getContext().getOrCreateSymbol(Name.drop_front(1));
          if (!FuncSym->isDefined())
            emitPlabel(FuncSym, CodeSym);
        }
      }
    }
  }

public:
  explicit IA64TargetWinCOFFStreamer(MCStreamer &S)
      : IA64TargetObjectStreamer(S) {}

  void emitPlabel(MCSymbol *FuncSym, MCSymbol *CodeSym) override {
    MCContext &Ctx = getContext();
    auto SavedSec = Streamer.getCurrentSection();

    bool IsExternal = static_cast<const MCSymbolCOFF *>(CodeSym)->isExternal() ||
                      static_cast<const MCSymbolCOFF *>(FuncSym)->isExternal();
    MCSectionCOFF *PlabelSec = nullptr;
    if (IsExternal) {
      int Selection = COFF::IMAGE_COMDAT_SELECT_NODUPLICATES;
      if (const auto *CodeCOFF =
              static_cast<const MCSectionCOFF *>(CurProc.CodeSection)) {
        if (CodeCOFF->getCOMDATSymbol()) {
          int CodeSel = CodeCOFF->getSelection();
          if (CodeSel == COFF::IMAGE_COMDAT_SELECT_ANY ||
              CodeSel == COFF::IMAGE_COMDAT_SELECT_SAME_SIZE ||
              CodeSel == COFF::IMAGE_COMDAT_SELECT_EXACT_MATCH ||
              CodeSel == COFF::IMAGE_COMDAT_SELECT_LARGEST)
            Selection = COFF::IMAGE_COMDAT_SELECT_ANY;
        }
      }
      PlabelSec = Ctx.getCOFFSection(
          ".rdata",
          COFF::IMAGE_SCN_CNT_INITIALIZED_DATA | COFF::IMAGE_SCN_MEM_READ |
              COFF::IMAGE_SCN_LNK_COMDAT,
          FuncSym->getName(), Selection);
    } else {
      PlabelSec = Ctx.getCOFFSection(
          ".rdata",
          COFF::IMAGE_SCN_CNT_INITIALIZED_DATA | COFF::IMAGE_SCN_MEM_READ);
      if (const auto *CodeCOFF =
              static_cast<const MCSectionCOFF *>(CurProc.CodeSection)) {
        if (const MCSymbol *KeySym = CodeCOFF->getCOMDATSymbol())
          PlabelSec = Ctx.getAssociativeCOFFSection(PlabelSec, KeySym);
      }
    }
    PlabelSec->ensureMinAlignment(Align(16));
    Streamer.switchSection(PlabelSec);
    Streamer.emitValueToAlignment(Align(16));
    if (IsExternal)
      Streamer.emitSymbolAttribute(FuncSym, MCSA_Global);
    // Ensure the Plabel data symbol has COFF data type (not DT_FCN), even if
    // it was temporarily registered as a proc symbol before `.global` promotion.
    Streamer.beginCOFFSymbolDef(FuncSym);
    Streamer.emitCOFFSymbolType(COFF::IMAGE_SYM_DTYPE_NULL);
    Streamer.endCOFFSymbolDef();
    Streamer.emitLabel(FuncSym);

    // 16-byte Plabel descriptor: { uint64 EntryVA; uint64 GP_VA; }.
    Streamer.emitValue(MCSymbolRefExpr::create(CodeSym, Ctx), 8);
    MCSymbol *GPSym = Ctx.getOrCreateSymbol("_gp");
    Streamer.emitValue(MCSymbolRefExpr::create(GPSym, Ctx), 8);

    CurProc.PlabelEmitted = true;

    if (SavedSec.first)
      Streamer.switchSection(SavedSec.first, SavedSec.second);
  }
};

} // end anonymous namespace

MCStreamer *llvm::createIA64WinCOFFStreamer(
    MCContext &Context, std::unique_ptr<MCAsmBackend> &&MAB,
    std::unique_ptr<MCObjectWriter> &&OW, std::unique_ptr<MCCodeEmitter> &&CE) {
  return new IA64WinCOFFStreamer(Context, std::move(MAB), std::move(OW),
                                 std::move(CE));
}

MCTargetStreamer *llvm::createIA64WinCOFFTargetStreamer(MCStreamer &S) {
  return new IA64TargetWinCOFFStreamer(S);
}
