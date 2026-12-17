//===-- AlphaWinCOFFStreamer.cpp - Alpha64 WinCOFF Streamer ---------------===//
//
// Part of the LLVM Project, under the Apache License v2.0 with LLVM Exceptions.
// See https://llvm.org/LICENSE.txt for license information.
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
//
//===----------------------------------------------------------------------===//

#include "AlphaMCTargetDesc.h"
#include "llvm/MC/MCAsmBackend.h"
#include "llvm/MC/MCAsmInfo.h"
#include "llvm/MC/MCAssembler.h"
#include "llvm/MC/MCCodeEmitter.h"
#include "llvm/MC/MCContext.h"
#include "llvm/MC/MCExpr.h"
#include "llvm/MC/MCObjectWriter.h"
#include "llvm/MC/MCSection.h"
#include "llvm/MC/MCWinCOFFStreamer.h"
#include "llvm/MC/MCWinEH.h"

using namespace llvm;

namespace {

/// Emit Windows NT Alpha32 (20-byte IMAGE_ALPHA_RUNTIME_FUNCTION_ENTRY,
/// IMAGE_REL_ALPHA_REFLONG) or AXP64 (40-byte
/// IMAGE_ALPHA64_RUNTIME_FUNCTION_ENTRY, IMAGE_REL_ALPHA_REFQUAD) records in
/// .pdata: BeginAddress, EndAddress, ExceptionHandler, HandlerData,
/// PrologEndAddress.
class AlphaWinUnwindEmitter final : public WinEH::UnwindEmitter {
public:
  void Emit(MCStreamer &Streamer) const override {
    MCContext &Ctx = Streamer.getContext();
    unsigned PtrSize = Ctx.getTargetTriple().isArch32Bit() ? 4 : 8;
    for (const auto &CFI : Streamer.getWinFrameInfos()) {
      if (!CFI->Begin || !CFI->End)
        continue;
      MCSection *PData = Streamer.getAssociatedPDataSection(CFI->TextSection);
      Streamer.switchSection(PData);

      const MCSymbol *PrologEnd = CFI->PrologEnd ? CFI->PrologEnd : CFI->Begin;
      const MCSymbol *HandlerData =
          CFI->ExceptionHandler ? CFI->Symbol : nullptr;

      const MCExpr *Zero = MCConstantExpr::create(0, Ctx);
      const MCExpr *HandlerExpr =
          CFI->ExceptionHandler
              ? static_cast<const MCExpr *>(
                    MCSymbolRefExpr::create(CFI->ExceptionHandler, Ctx))
              : Zero;
      const MCExpr *HandlerDataExpr =
          HandlerData ? static_cast<const MCExpr *>(
                            MCSymbolRefExpr::create(HandlerData, Ctx))
                      : Zero;

      Streamer.emitValueToAlignment(Align(PtrSize));
      Streamer.emitValue(MCSymbolRefExpr::create(CFI->Begin, Ctx), PtrSize);
      Streamer.emitValue(MCSymbolRefExpr::create(CFI->End, Ctx), PtrSize);
      Streamer.emitValue(HandlerExpr, PtrSize);
      Streamer.emitValue(HandlerDataExpr, PtrSize);
      Streamer.emitValue(MCSymbolRefExpr::create(PrologEnd, Ctx), PtrSize);
    }
  }

  void EmitUnwindInfo(MCStreamer &Streamer, WinEH::FrameInfo *Info,
                      bool) const override {
    MCSection *XData = Streamer.getAssociatedXDataSection(Info->TextSection);
    Streamer.switchSection(XData);

    if (!Info->Symbol) {
      MCContext &Ctx = Streamer.getContext();
      unsigned PtrSize = Ctx.getTargetTriple().isArch32Bit() ? 4 : 8;
      MCSymbol *Label = Ctx.createTempSymbol();
      Info->Symbol = Label;
      Streamer.emitValueToAlignment(Align(PtrSize));
      Streamer.emitLabel(Label);
    }
  }
};

class AlphaWinCOFFStreamer : public MCWinCOFFStreamer {
  AlphaWinUnwindEmitter EHStreamer;

public:
  AlphaWinCOFFStreamer(MCContext &C, std::unique_ptr<MCAsmBackend> AB,
                       std::unique_ptr<MCCodeEmitter> CE,
                       std::unique_ptr<MCObjectWriter> OW)
      : MCWinCOFFStreamer(C, std::move(AB), std::move(CE), std::move(OW)) {}

  void emitWinEHHandlerData(SMLoc Loc) override {
    MCStreamer::emitWinEHHandlerData(Loc);
    if (WinEH::FrameInfo *Frame = getCurrentWinFrameInfo()) {
      Frame = Frame->ChainedParent ? Frame->ChainedParent : Frame;
      EHStreamer.EmitUnwindInfo(*this, Frame, /*HandlerData=*/true);
    }
  }

  void emitWindowsUnwindTables(WinEH::FrameInfo *) override {}

  void emitWindowsUnwindTables() override {
    if (!getNumWinFrameInfos())
      return;
    EHStreamer.Emit(*this);
  }

  void finishImpl() override {
    emitFrames();
    emitWindowsUnwindTables();
    MCWinCOFFStreamer::finishImpl();
  }
};

} // namespace

MCStreamer *llvm::createAlphaWinCOFFStreamer(
    MCContext &C, std::unique_ptr<MCAsmBackend> &&AB,
    std::unique_ptr<MCObjectWriter> &&OW,
    std::unique_ptr<MCCodeEmitter> &&CE) {
  return new AlphaWinCOFFStreamer(C, std::move(AB), std::move(CE),
                                  std::move(OW));
}
