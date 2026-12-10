//===- MipsWinCOFFStreamer.cpp-----------------------------------*- C++ -*-===//
//
// Part of the LLVM Project, under the Apache License v2.0 with LLVM Exceptions.
// See https://llvm.org/LICENSE.txt for license information.
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
//
//===---------------------------------------------------------------------===//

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
#include "llvm/MC/MCWin64EH.h"
#include "llvm/MC/MCWinCOFFStreamer.h"

using namespace llvm;

namespace {
class MipsWinCOFFStreamer : public MCWinCOFFStreamer {
  Win64EH::RISCUnwindEmitter EHStreamer;
  Win64EH::NTUWUnwindEmitter NTUWStreamer;
  bool UsesNTUW;

public:
  MipsWinCOFFStreamer(MCContext &C, std::unique_ptr<MCAsmBackend> AB,
                      std::unique_ptr<MCCodeEmitter> CE,
                      std::unique_ptr<MCObjectWriter> OW)
      : MCWinCOFFStreamer(C, std::move(AB), std::move(CE), std::move(OW)),
        UsesNTUW(C.getAsmInfo().getWinEHEncodingType() ==
                 WinEH::EncodingType::NTUW) {}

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
    if (UsesNTUW)
      return NTUWStreamer.EmitUnwindInfo(*this, CurFrame,
                                         /*HandlerData=*/true);
    EHStreamer.EmitUnwindInfo(*this, CurFrame, /*HandlerData=*/true);
  }
}

void MipsWinCOFFStreamer::emitWindowsUnwindTables(WinEH::FrameInfo *) {
  // Emit all RISC pdata at finish time, after any late handler data.
}

void MipsWinCOFFStreamer::emitWindowsUnwindTables() {
  if (!getNumWinFrameInfos())
    return;
  if (UsesNTUW)
    NTUWStreamer.Emit(*this);
  else
    EHStreamer.Emit(*this);
}

void MipsWinCOFFStreamer::finishImpl() {
  emitFrames();
  if (UsesNTUW)
    Win64EH::NTUWUnwindEmitter::emitObjectMarker(*this);
  emitWindowsUnwindTables();
  MCWinCOFFStreamer::finishImpl();
}
} // namespace

MCStreamer *llvm::createMipsWinCOFFStreamer(
    MCContext &C, std::unique_ptr<MCAsmBackend> &&AB,
    std::unique_ptr<MCObjectWriter> &&OW, std::unique_ptr<MCCodeEmitter> &&CE) {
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

  bool UsesNTUW =
      Ctx.getAsmInfo().getWinEHEncodingType() == WinEH::EncodingType::NTUW;
  if (!HasWinCFI && (HasPrologue || HasEdata || (HasFrame && !UsesNTUW))) {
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
