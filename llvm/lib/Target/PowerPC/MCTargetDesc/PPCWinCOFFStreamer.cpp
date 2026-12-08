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
#include "llvm/MC/MCWin64EH.h"
#include "llvm/MC/MCWinCOFFStreamer.h"
#include <utility>

using namespace llvm;

namespace {
class PPCWinCOFFStreamer : public MCWinCOFFStreamer {
  Win64EH::RISCUnwindEmitter EHStreamer;
  Win64EH::NTUWUnwindEmitter NTUWStreamer;
  bool UsesNTUW;
  bool PASMIsBigEndian = false;
  std::optional<bool> PendingBranchHint;

public:
  PPCWinCOFFStreamer(MCContext &C, std::unique_ptr<MCAsmBackend> AB,
                     std::unique_ptr<MCCodeEmitter> CE,
                     std::unique_ptr<MCObjectWriter> OW)
      : MCWinCOFFStreamer(C, std::move(AB), std::move(CE), std::move(OW)),
        UsesNTUW(C.getAsmInfo().getWinEHEncodingType() ==
                 WinEH::EncodingType::NTUW) {}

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
    CurFrame = CurFrame->ChainedParent ? CurFrame->ChainedParent : CurFrame;
    if (UsesNTUW)
      return NTUWStreamer.EmitUnwindInfo(*this, CurFrame,
                                         /*HandlerData=*/true);
    EHStreamer.EmitUnwindInfo(*this, CurFrame, /*HandlerData=*/true);
  }
}

void PPCWinCOFFStreamer::emitWindowsUnwindTables(WinEH::FrameInfo *) {
  // Emit all legacy RISC pdata after any late handler data.
}

void PPCWinCOFFStreamer::emitWindowsUnwindTables() {
  if (!getNumWinFrameInfos())
    return;
  if (UsesNTUW)
    NTUWStreamer.Emit(*this);
  else
    EHStreamer.Emit(*this);
}

void PPCWinCOFFStreamer::finishImpl() {
  emitFrames();
  if (UsesNTUW)
    Win64EH::NTUWUnwindEmitter::emitObjectMarker(*this);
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
