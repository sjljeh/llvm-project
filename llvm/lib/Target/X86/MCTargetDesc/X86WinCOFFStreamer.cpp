//===-- X86WinCOFFStreamer.cpp - X86 Target WinCOFF Streamer ----*- C++ -*-===//
//
// Part of the LLVM Project, under the Apache License v2.0 with LLVM Exceptions.
// See https://llvm.org/LICENSE.txt for license information.
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
//
//===----------------------------------------------------------------------===//

#include "X86MCTargetDesc.h"
#include "X86TargetStreamer.h"
#include "llvm/MC/MCAsmBackend.h"
#include "llvm/MC/MCAssembler.h"
#include "llvm/MC/MCCodeEmitter.h"
#include "llvm/MC/MCObjectWriter.h"
#include "llvm/MC/MCWin64EH.h"
#include "llvm/MC/MCWinCOFFStreamer.h"

using namespace llvm;

namespace {
class X86WinCOFFStreamer : public MCWinCOFFStreamer {
  Win64EH::UnwindEmitter EHStreamer;
  /// When an Unwind V3 epilog closes via .seh_endepilogue, record the label
  /// immediately after its terminator instruction (e.g. multi-byte ret/jmp) so
  /// V3 fragment splitting keeps the full terminator inside the epilog fragment.
  WinEH::FrameInfo::Epilog *PendingV3EpilogAfterTerm = nullptr;
  MCSection *PendingV3EpilogSection = nullptr;

  void finishPendingV3EpilogAfterTerm() {
    if (PendingV3EpilogAfterTerm &&
        getCurrentSectionOnly() == PendingV3EpilogSection) {
      PendingV3EpilogAfterTerm->AfterTerminator = emitCFILabel();
      PendingV3EpilogAfterTerm = nullptr;
      PendingV3EpilogSection = nullptr;
    }
  }

public:
  X86WinCOFFStreamer(MCContext &C, std::unique_ptr<MCAsmBackend> AB,
                     std::unique_ptr<MCCodeEmitter> CE,
                     std::unique_ptr<MCObjectWriter> OW)
      : MCWinCOFFStreamer(C, std::move(AB), std::move(CE), std::move(OW)) {}

  void reset() override;
  void emitInstruction(const MCInst &Inst, const MCSubtargetInfo &STI) override;
  void emitBytes(StringRef Data) override;
  void emitValueImpl(const MCExpr *Value, unsigned Size, SMLoc Loc) override;
  using MCWinCOFFStreamer::emitFill;
  void emitFill(const MCExpr &NumBytes, uint64_t FillValue, SMLoc Loc) override;
  void emitFill(const MCExpr &NumValues, int64_t Size, int64_t Expr,
                SMLoc Loc) override;
  void emitWinCFIStartProc(const MCSymbol *Symbol, SMLoc Loc) override;
  void emitWinCFIEndProc(SMLoc Loc) override;
  void emitWinCFIFuncletOrFuncEnd(SMLoc Loc) override;
  void emitWinCFISplitChained(SMLoc Loc) override;
  void emitWinCFIBeginEpilogue(SMLoc Loc) override;
  void emitWinCFIEndEpilogue(SMLoc Loc) override;
  void emitWinEHHandlerData(SMLoc Loc) override;
  void emitWindowsUnwindTables(WinEH::FrameInfo *Frame) override;
  void emitWindowsUnwindTables() override;
  void emitCVFPOData(const MCSymbol *ProcSym, SMLoc Loc) override;
  void finishImpl() override;
};

void X86WinCOFFStreamer::reset() {
  PendingV3EpilogAfterTerm = nullptr;
  PendingV3EpilogSection = nullptr;
  MCWinCOFFStreamer::reset();
}

void X86WinCOFFStreamer::emitInstruction(const MCInst &Inst,
                                         const MCSubtargetInfo &STI) {
  X86_MC::emitInstruction(*this, Inst, STI);
  finishPendingV3EpilogAfterTerm();
}

void X86WinCOFFStreamer::emitBytes(StringRef Data) {
  MCWinCOFFStreamer::emitBytes(Data);
  if (!Data.empty())
    finishPendingV3EpilogAfterTerm();
}

void X86WinCOFFStreamer::emitValueImpl(const MCExpr *Value, unsigned Size,
                                       SMLoc Loc) {
  MCWinCOFFStreamer::emitValueImpl(Value, Size, Loc);
  if (Size > 0)
    finishPendingV3EpilogAfterTerm();
}

void X86WinCOFFStreamer::emitFill(const MCExpr &NumBytes, uint64_t FillValue,
                                  SMLoc Loc) {
  if (PendingV3EpilogAfterTerm &&
      getCurrentSectionOnly() == PendingV3EpilogSection) {
    PendingV3EpilogAfterTerm = nullptr;
    PendingV3EpilogSection = nullptr;
  }
  MCWinCOFFStreamer::emitFill(NumBytes, FillValue, Loc);
}

void X86WinCOFFStreamer::emitFill(const MCExpr &NumValues, int64_t Size,
                                  int64_t Expr, SMLoc Loc) {
  if (PendingV3EpilogAfterTerm &&
      getCurrentSectionOnly() == PendingV3EpilogSection) {
    PendingV3EpilogAfterTerm = nullptr;
    PendingV3EpilogSection = nullptr;
  }
  MCWinCOFFStreamer::emitFill(NumValues, Size, Expr, Loc);
}

void X86WinCOFFStreamer::emitWinCFIStartProc(const MCSymbol *Symbol,
                                             SMLoc Loc) {
  PendingV3EpilogAfterTerm = nullptr;
  PendingV3EpilogSection = nullptr;
  MCWinCOFFStreamer::emitWinCFIStartProc(Symbol, Loc);
}

void X86WinCOFFStreamer::emitWinCFIEndProc(SMLoc Loc) {
  PendingV3EpilogAfterTerm = nullptr;
  PendingV3EpilogSection = nullptr;
  MCWinCOFFStreamer::emitWinCFIEndProc(Loc);
}

void X86WinCOFFStreamer::emitWinCFIFuncletOrFuncEnd(SMLoc Loc) {
  PendingV3EpilogAfterTerm = nullptr;
  PendingV3EpilogSection = nullptr;
  MCWinCOFFStreamer::emitWinCFIFuncletOrFuncEnd(Loc);
}

void X86WinCOFFStreamer::emitWinCFISplitChained(SMLoc Loc) {
  PendingV3EpilogAfterTerm = nullptr;
  PendingV3EpilogSection = nullptr;
  MCWinCOFFStreamer::emitWinCFISplitChained(Loc);
}

void X86WinCOFFStreamer::emitWinCFIBeginEpilogue(SMLoc Loc) {
  PendingV3EpilogAfterTerm = nullptr;
  PendingV3EpilogSection = nullptr;
  MCWinCOFFStreamer::emitWinCFIBeginEpilogue(Loc);
}

void X86WinCOFFStreamer::emitWinCFIEndEpilogue(SMLoc Loc) {
  WinEH::FrameInfo *CurFrame = getCurrentWinFrameInfo();
  WinEH::FrameInfo::Epilog *ClosingEpilog = getCurrentWinEpilog();
  MCWinCOFFStreamer::emitWinCFIEndEpilogue(Loc);
  if (CurFrame && CurFrame->Version == 3 && ClosingEpilog) {
    PendingV3EpilogAfterTerm = ClosingEpilog;
    PendingV3EpilogSection = CurFrame->TextSection;
  }
}

void X86WinCOFFStreamer::emitWinEHHandlerData(SMLoc Loc) {
  PendingV3EpilogAfterTerm = nullptr;
  PendingV3EpilogSection = nullptr;
  MCStreamer::emitWinEHHandlerData(Loc);

  // We have to emit the unwind info now, because this directive
  // actually switches to the .xdata section.
  if (WinEH::FrameInfo *CurFrame = getCurrentWinFrameInfo()) {
    // Handlers are always associated with the parent frame.
    CurFrame = CurFrame->ChainedParent ? CurFrame->ChainedParent : CurFrame;
    // Capture the current code position before switching to .xdata so early
    // .seh_handlerdata on V3 knows where Fragment 0 ends in TextSection.
    if (CurFrame->Version == 3 && !CurFrame->End && !CurFrame->FuncletOrFuncEnd &&
        getCurrentSectionOnly() == CurFrame->TextSection)
      CurFrame->FuncletOrFuncEnd = emitCFILabel();
    EHStreamer.EmitUnwindInfo(*this, CurFrame, /* HandlerData = */ true);
  }
}

void X86WinCOFFStreamer::emitWindowsUnwindTables(WinEH::FrameInfo *Frame) {
  EHStreamer.EmitUnwindInfo(*this, Frame, /* HandlerData = */ false);
}

void X86WinCOFFStreamer::emitWindowsUnwindTables() {
  if (!getNumWinFrameInfos())
    return;
  EHStreamer.Emit(*this);
}

void X86WinCOFFStreamer::emitCVFPOData(const MCSymbol *ProcSym, SMLoc Loc) {
  X86TargetStreamer *XTS =
      static_cast<X86TargetStreamer *>(getTargetStreamer());
  XTS->emitFPOData(ProcSym, Loc);
}

void X86WinCOFFStreamer::finishImpl() {
  emitFrames();
  emitWindowsUnwindTables();

  MCWinCOFFStreamer::finishImpl();
}
} // namespace

MCStreamer *
llvm::createX86WinCOFFStreamer(MCContext &C, std::unique_ptr<MCAsmBackend> &&AB,
                               std::unique_ptr<MCObjectWriter> &&OW,
                               std::unique_ptr<MCCodeEmitter> &&CE) {
  return new X86WinCOFFStreamer(C, std::move(AB), std::move(CE), std::move(OW));
}
