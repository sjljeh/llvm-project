//===- PPCWinCOFFStreamer.cpp ----------------------------------*- C++ -*-===//
//
// Part of the LLVM Project, under the Apache License v2.0 with LLVM Exceptions.
// See https://llvm.org/LICENSE.txt for license information.
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
//
//===----------------------------------------------------------------------===//

#include "MCTargetDesc/PPCFixupKinds.h"
#include "PPCMCTargetDesc.h"
#include "llvm/ADT/SmallString.h"
#include "llvm/MC/MCAsmBackend.h"
#include "llvm/MC/MCAsmInfo.h"
#include "llvm/MC/MCAssembler.h"
#include "llvm/MC/MCCodeEmitter.h"
#include "llvm/MC/MCContext.h"
#include "llvm/MC/MCExpr.h"
#include "llvm/MC/MCFixup.h"
#include "llvm/MC/MCObjectWriter.h"
#include "llvm/MC/MCSection.h"
#include "llvm/MC/MCWinCOFFStreamer.h"
#include "llvm/MC/MCWinEH.h"
#include <utility>

using namespace llvm;

namespace {
/// Emit 20-byte Windows NT PowerPC IMAGE_RUNTIME_FUNCTION_ENTRY records in
/// .pdata (five 32-bit absolute IMAGE_REL_PPC_ADDR32 virtual addresses:
/// Begin, End, ExceptionHandler descriptor, HandlerData, PrologEnd).
class PPCUnwindEmitter final : public WinEH::UnwindEmitter {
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

class PPCWinCOFFStreamer : public MCWinCOFFStreamer {
  PPCUnwindEmitter EHStreamer;
  bool PASMIsBigEndian = false;
  std::optional<bool> PendingBranchHint;

public:
  PPCWinCOFFStreamer(MCContext &C, std::unique_ptr<MCAsmBackend> AB,
                     std::unique_ptr<MCCodeEmitter> CE,
                     std::unique_ptr<MCObjectWriter> OW)
      : MCWinCOFFStreamer(C, std::move(AB), std::move(CE), std::move(OW)) {}

  void setPASMBigEndian(bool IsBigEndian) { PASMIsBigEndian = IsBigEndian; }
  void setPendingBranchHint(std::optional<bool> IsTaken) {
    PendingBranchHint = IsTaken;
  }

  void emitValueImpl(const MCExpr *Value, unsigned Size,
                     SMLoc Loc = SMLoc()) override;
  void emitInstruction(const MCInst &Inst,
                       const MCSubtargetInfo &STI) override;
  void emitWinEHHandlerData(SMLoc Loc) override;
  void emitWindowsUnwindTables(WinEH::FrameInfo *Frame) override;
  void emitWindowsUnwindTables() override;
  void finishImpl() override;
};

void PPCWinCOFFStreamer::emitValueImpl(const MCExpr *Value, unsigned Size,
                                       SMLoc Loc) {
  if (!PASMIsBigEndian) {
    MCWinCOFFStreamer::emitValueImpl(Value, Size, Loc);
    return;
  }
  if (Size > 1) {
    int64_t AbsValue;
    if (Value->evaluateAsAbsolute(AbsValue)) {
      SmallString<8> Bytes;
      for (unsigned I = Size; I != 0; --I)
        Bytes.push_back(static_cast<char>(AbsValue >> (8 * (I - 1))));
      emitBytes(Bytes);
      return;
    }
  }
  MCFragment *PrevFrag = getCurrentFragment();
  size_t PrevFixupCount = PrevFrag ? PrevFrag->getFixups().size() : 0;
  MCWinCOFFStreamer::emitValueImpl(Value, Size, Loc);
  if (MCFragment *CurFrag = getCurrentFragment()) {
    size_t Start = (CurFrag == PrevFrag) ? PrevFixupCount : 0;
    MCAsmBackend &MAB = getAssembler().getBackend();
    for (const MCFixup &Fixup : CurFrag->getFixups().slice(Start))
      PPC::markBigEndianFixup(MAB, CurFrag, Fixup.getOffset());
  }
}

void PPCWinCOFFStreamer::emitInstruction(const MCInst &Inst,
                                         const MCSubtargetInfo &STI) {
  std::optional<bool> BranchHint =
      std::exchange(PendingBranchHint, std::nullopt);
  if (!PASMIsBigEndian && !BranchHint) {
    MCWinCOFFStreamer::emitInstruction(Inst, STI);
    return;
  }
  MCFragment *PrevFrag = getCurrentFragment();
  size_t PrevFixupCount = PrevFrag ? PrevFrag->getFixups().size() : 0;
  MCWinCOFFStreamer::emitInstruction(Inst, STI);
  if (MCFragment *CurFrag = getCurrentFragment()) {
    size_t Start = (CurFrag == PrevFrag) ? PrevFixupCount : 0;
    MCAsmBackend &MAB = getAssembler().getBackend();
    for (const MCFixup &Fixup : CurFrag->getFixups().slice(Start)) {
      if (PASMIsBigEndian)
        PPC::markBigEndianFixup(MAB, CurFrag, Fixup.getOffset());
      if (BranchHint && (Fixup.getKind() == PPC::fixup_ppc_brcond14 ||
                         Fixup.getKind() == PPC::fixup_ppc_brcond14abs))
        PPC::markPASMBranchHint(MAB, CurFrag, Fixup.getOffset(), *BranchHint);
    }
  }
}

void PPCWinCOFFStreamer::emitWinEHHandlerData(SMLoc Loc) {
  MCStreamer::emitWinEHHandlerData(Loc);

  if (WinEH::FrameInfo *CurFrame = getCurrentWinFrameInfo()) {
    while (CurFrame->ChainedParent)
      CurFrame = CurFrame->ChainedParent;
    EHStreamer.EmitUnwindInfo(*this, CurFrame, /*HandlerData=*/true);
  }
}

void PPCWinCOFFStreamer::emitWindowsUnwindTables(WinEH::FrameInfo *) {
  // Emit all PowerPC .pdata entries at finish time, after handler data.
}

void PPCWinCOFFStreamer::emitWindowsUnwindTables() {
  if (!getNumWinFrameInfos())
    return;
  EHStreamer.Emit(*this);
}

void PPCWinCOFFStreamer::finishImpl() {
  emitFrames();
  emitWindowsUnwindTables();
  MCWinCOFFStreamer::finishImpl();
}
} // namespace

void PPC::setPPCWinCOFFBigEndian(MCStreamer &S, bool IsBigEndian) {
  static_cast<PPCWinCOFFStreamer &>(S).setPASMBigEndian(IsBigEndian);
}

void PPC::setPPCWinCOFFPendingBranchHint(MCStreamer &S,
                                         std::optional<bool> IsTaken) {
  static_cast<PPCWinCOFFStreamer &>(S).setPendingBranchHint(IsTaken);
}

MCStreamer *llvm::createPPCWinCOFFStreamer(
    MCContext &C, std::unique_ptr<MCAsmBackend> &&AB,
    std::unique_ptr<MCObjectWriter> &&OW, std::unique_ptr<MCCodeEmitter> &&CE) {
  return new PPCWinCOFFStreamer(C, std::move(AB), std::move(CE),
                                std::move(OW));
}
