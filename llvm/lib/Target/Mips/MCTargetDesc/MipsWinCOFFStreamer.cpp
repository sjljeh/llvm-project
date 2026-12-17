//===-- MipsWinCOFFStreamer.cpp - MIPS Windows COFF Object Streamer -------===//
//
// Part of the LLVM Project, under the Apache License v2.0 with LLVM Exceptions.
// See https://llvm.org/LICENSE.txt for license information.
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
//
//===----------------------------------------------------------------------===//

#include "MipsFixupKinds.h"
#include "MipsMCTargetDesc.h"
#include "MipsTargetStreamer.h"
#include "llvm/BinaryFormat/COFF.h"
#include "llvm/MC/MCAsmBackend.h"
#include "llvm/MC/MCAsmInfo.h"
#include "llvm/MC/MCAssembler.h"
#include "llvm/MC/MCCodeEmitter.h"
#include "llvm/MC/MCContext.h"
#include "llvm/MC/MCExpr.h"
#include "llvm/MC/MCObjectWriter.h"
#include "llvm/MC/MCWinCOFFStreamer.h"
#include "llvm/MC/MCWinEH.h"

using namespace llvm;

namespace {
/// Emit 20-byte Windows NT MIPS IMAGE_RUNTIME_FUNCTION_ENTRY records in .pdata
/// (five 32-bit absolute virtual address fields: Begin, End, ExceptionHandler,
/// HandlerData, PrologEnd).
class MipsUnwindEmitter final : public WinEH::UnwindEmitter {
public:
  void Emit(MCStreamer &Streamer) const override {
    MCContext &Ctx = Streamer.getContext();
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

      Streamer.emitValueToAlignment(Align(4));
      Streamer.emitValue(MCSymbolRefExpr::create(CFI->Begin, Ctx), 4);
      Streamer.emitValue(MCSymbolRefExpr::create(CFI->End, Ctx), 4);
      Streamer.emitValue(HandlerExpr, 4);
      Streamer.emitValue(HandlerDataExpr, 4);
      Streamer.emitValue(MCSymbolRefExpr::create(PrologEnd, Ctx), 4);
    }
  }

  void EmitUnwindInfo(MCStreamer &Streamer, WinEH::FrameInfo *Info,
                      bool) const override {
    MCSection *XData = Streamer.getAssociatedXDataSection(Info->TextSection);
    Streamer.switchSection(XData);

    if (!Info->Symbol) {
      MCSymbol *Label = Streamer.getContext().createTempSymbol();
      Info->Symbol = Label;
      Streamer.emitValueToAlignment(Align(4));
      Streamer.emitLabel(Label);
    }
  }
};

class MipsWinCOFFStreamer : public MCWinCOFFStreamer {
  MipsUnwindEmitter EHStreamer;

public:
  MipsWinCOFFStreamer(MCContext &C, std::unique_ptr<MCAsmBackend> AB,
                      std::unique_ptr<MCCodeEmitter> CE,
                      std::unique_ptr<MCObjectWriter> OW)
      : MCWinCOFFStreamer(C, std::move(AB), std::move(CE), std::move(OW)) {}

  void emitWinEHHandlerData(SMLoc Loc) override;
  void emitWindowsUnwindTables(WinEH::FrameInfo *Frame) override;
  void emitWindowsUnwindTables() override;
  void finishImpl() override;
};

void MipsWinCOFFStreamer::emitWinEHHandlerData(SMLoc Loc) {
  MCStreamer::emitWinEHHandlerData(Loc);

  if (WinEH::FrameInfo *CurFrame = getCurrentWinFrameInfo()) {
    while (CurFrame->ChainedParent)
      CurFrame = CurFrame->ChainedParent;
    EHStreamer.EmitUnwindInfo(*this, CurFrame, /*HandlerData=*/true);
  }
}

void MipsWinCOFFStreamer::emitWindowsUnwindTables(WinEH::FrameInfo *) {
  // Emit all MIPS .pdata records at finish time, after handler data emission.
}

void MipsWinCOFFStreamer::emitWindowsUnwindTables() {
  if (!getNumWinFrameInfos())
    return;
  EHStreamer.Emit(*this);
}

void MipsWinCOFFStreamer::finishImpl() {
  emitFrames();
  emitWindowsUnwindTables();
  MCWinCOFFStreamer::finishImpl();
}
} // namespace

MCStreamer *llvm::createMipsWinCOFFStreamer(
    MCContext &C, std::unique_ptr<MCAsmBackend> &&AB,
    std::unique_ptr<MCObjectWriter> &&OW,
    std::unique_ptr<MCCodeEmitter> &&CE) {
  return new MipsWinCOFFStreamer(C, std::move(AB), std::move(CE),
                                 std::move(OW));
}

MipsWinCOFFTargetStreamer::MipsWinCOFFTargetStreamer(MCStreamer &S)
    : MipsTargetStreamer(S) {}

void MipsWinCOFFTargetStreamer::resetFuncState() {
  CurFuncSym = nullptr;
  CurFuncBeginSym = nullptr;
  CurPrologEndSym = nullptr;
  CurTextSection = nullptr;
  CurHandler = nullptr;
  CurHandlerData = nullptr;
  HasPrologue = false;
  HasEdata = false;
  HasFrame = false;
}

void MipsWinCOFFTargetStreamer::emitGPRel32Value(const MCExpr *Value) {
  auto &S = static_cast<MCWinCOFFStreamer &>(getStreamer());
  S.visitUsedExpr(*Value);
  S.ensureHeadroom(4);
  S.addFixup(Value, Mips::fixup_Mips_GPREL32);
  S.appendContents(4, 0);
}

void MipsWinCOFFTargetStreamer::emitDirectiveEnt(const MCSymbol &Symbol) {
  MCStreamer &S = getStreamer();
  S.beginCOFFSymbolDef(&Symbol);
  S.emitCOFFSymbolType(COFF::IMAGE_SYM_DTYPE_FUNCTION
                       << COFF::SCT_COMPLEX_TYPE_SHIFT);
  S.endCOFFSymbolDef();

  resetFuncState();
  CurFuncSym = &Symbol;
  CurTextSection = S.getCurrentSectionOnly();
  CurFuncBeginSym = getContext().createTempSymbol();
  S.emitLabel(CurFuncBeginSym);
}

void MipsWinCOFFTargetStreamer::emitDirectiveAent(const MCSymbol &Symbol) {
  MCStreamer &S = getStreamer();
  S.beginCOFFSymbolDef(&Symbol);
  S.emitCOFFSymbolType(COFF::IMAGE_SYM_DTYPE_FUNCTION
                       << COFF::SCT_COMPLEX_TYPE_SHIFT);
  S.endCOFFSymbolDef();
}

void MipsWinCOFFTargetStreamer::emitFrame(MCRegister StackReg,
                                          unsigned StackSize,
                                          MCRegister ReturnReg) {
  if (CurFuncSym)
    HasFrame = true;
}

void MipsWinCOFFTargetStreamer::emitDirectivePrologue(unsigned Flag) {
  if (!CurFuncSym)
    return;
  HasPrologue = true;
  if (Flag == 0) {
    CurPrologEndSym = CurFuncBeginSym;
  } else {
    CurPrologEndSym = getContext().createTempSymbol();
    getStreamer().emitLabel(CurPrologEndSym);
  }
}

void MipsWinCOFFTargetStreamer::emitDirectiveEdata(
    unsigned Kind, const MCSymbol *Handler, const MCSymbol *HandlerData) {
  if (!CurFuncSym)
    return;
  HasEdata = true;
  if (Kind == 0) {
    CurHandler = nullptr;
    CurHandlerData = nullptr;
  } else {
    CurHandler = Handler;
    CurHandlerData = HandlerData;
  }
}

void MipsWinCOFFTargetStreamer::emitDirectiveEnd(StringRef Name) {
  if (!CurFuncSym || !CurFuncBeginSym || !CurTextSection) {
    resetFuncState();
    return;
  }

  MCStreamer &S = getStreamer();
  MCContext &Ctx = getContext();

  // Do not duplicate .pdata if explicit WinCFI (.seh_proc) covers this function.
  bool HasWinCFI = false;
  for (const auto &CFI : S.getWinFrameInfos()) {
    if (!CFI->End || CFI->Function == CurFuncSym) {
      HasWinCFI = true;
      break;
    }
  }

  if (!HasWinCFI && (HasPrologue || HasEdata || HasFrame)) {
    MCSymbol *EndSym = Ctx.createTempSymbol();
    S.emitLabel(EndSym);

    const MCSymbol *PrologEnd =
        CurPrologEndSym ? CurPrologEndSym : CurFuncBeginSym;
    MCSection *PData = S.getAssociatedPDataSection(CurTextSection);
    S.pushSection();
    S.switchSection(PData);
    S.emitValueToAlignment(Align(4));
    S.emitValue(MCSymbolRefExpr::create(CurFuncBeginSym, Ctx), 4);
    S.emitValue(MCSymbolRefExpr::create(EndSym, Ctx), 4);
    S.emitValue(
        CurHandler
            ? static_cast<const MCExpr *>(
                  MCSymbolRefExpr::create(CurHandler, Ctx))
            : static_cast<const MCExpr *>(MCConstantExpr::create(0, Ctx)),
        4);
    S.emitValue(
        CurHandlerData
            ? static_cast<const MCExpr *>(
                  MCSymbolRefExpr::create(CurHandlerData, Ctx))
            : static_cast<const MCExpr *>(MCConstantExpr::create(0, Ctx)),
        4);
    S.emitValue(MCSymbolRefExpr::create(PrologEnd, Ctx), 4);
    S.popSection();
  }

  resetFuncState();
}
