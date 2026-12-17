//===-- AlphaTargetStreamer.cpp - Alpha Target Streamer -------------------===//
//
// Part of the LLVM Project, under the Apache License v2.0 with LLVM Exceptions.
// See https://llvm.org/LICENSE.txt for license information.
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
//
//===----------------------------------------------------------------------===//

#include "AlphaTargetStreamer.h"
#include "llvm/BinaryFormat/ELF.h"
#include "llvm/MC/MCAsmInfo.h"
#include "llvm/MC/MCContext.h"
#include "llvm/MC/MCExpr.h"
#include "llvm/MC/MCObjectFileInfo.h"
#include "llvm/MC/MCSymbolELF.h"
#include "llvm/Support/Alignment.h"
#include "llvm/Support/FormattedStream.h"

using namespace llvm;

AlphaTargetStreamer::AlphaTargetStreamer(MCStreamer &S) : MCTargetStreamer(S) {}

void AlphaTargetStreamer::emitDirectiveUsePV(MCSymbol *Sym, StringRef Kind) {}

void AlphaTargetStreamer::emitCOFFRuntimeFunction(
    const MCSymbol *BeginSym, const MCSymbol *EndSym,
    const MCExpr *ExceptionHandler, const MCExpr *HandlerData,
    const MCSymbol *PrologEndSym) {}

AlphaTargetAsmStreamer::AlphaTargetAsmStreamer(MCStreamer &S,
                                               formatted_raw_ostream &OS)
    : AlphaTargetStreamer(S), OS(OS) {}

void AlphaTargetAsmStreamer::emitDirectiveUsePV(MCSymbol *Sym, StringRef Kind) {
  OS << "\t.usepv " << Sym->getName() << ',' << Kind << '\n';
}

AlphaTargetELFStreamer::AlphaTargetELFStreamer(MCStreamer &S)
    : AlphaTargetStreamer(S) {}

void AlphaTargetELFStreamer::emitDirectiveUsePV(MCSymbol *Sym, StringRef Kind) {
  auto *ESym = static_cast<MCSymbolELF *>(Sym);
  unsigned Other = 0;
  if (Kind.equals_insensitive("std"))
    Other = ELF::STO_ALPHA_STD_GPLOAD;
  else if (Kind.equals_insensitive("no"))
    Other = ELF::STO_ALPHA_NOPV;
  else
    return;
  // Preserve lower 2 visibility bits (STV_*) while setting STO_ALPHA_*.
  ESym->setOther((ESym->getOther() & 0x3) | Other);
}

AlphaTargetCOFFStreamer::AlphaTargetCOFFStreamer(MCStreamer &S)
    : AlphaTargetStreamer(S) {}

void AlphaTargetCOFFStreamer::emitCOFFRuntimeFunction(
    const MCSymbol *BeginSym, const MCSymbol *EndSym,
    const MCExpr *ExceptionHandler, const MCExpr *HandlerData,
    const MCSymbol *PrologEndSym) {
  if (!BeginSym || !EndSym)
    return;
  MCStreamer &S = getStreamer();
  MCContext &Ctx = S.getContext();
  const MCSymbol *PrologEnd = PrologEndSym ? PrologEndSym : BeginSym;
  MCSection *TextSec = S.getCurrentSectionOnly();
  if (!TextSec)
    TextSec = Ctx.getObjectFileInfo()->getTextSection();
  MCSection *PDataSec = S.getAssociatedPDataSection(TextSec);
  if (!PDataSec)
    return;

  const MCExpr *Zero = MCConstantExpr::create(0, Ctx);
  const MCExpr *BeginExpr = MCSymbolRefExpr::create(BeginSym, Ctx);
  const MCExpr *EndExpr = MCSymbolRefExpr::create(EndSym, Ctx);
  const MCExpr *HandlerExpr = ExceptionHandler ? ExceptionHandler : Zero;
  const MCExpr *HandlerDataExpr = HandlerData ? HandlerData : Zero;
  const MCExpr *PrologEndExpr = MCSymbolRefExpr::create(PrologEnd, Ctx);

  unsigned PtrSize = Ctx.getAsmInfo().getCodePointerSize();

  S.pushSection();
  S.switchSection(PDataSec);
  S.emitValueToAlignment(Align(PtrSize));
  S.emitValue(BeginExpr, PtrSize);
  S.emitValue(EndExpr, PtrSize);
  S.emitValue(HandlerExpr, PtrSize);
  S.emitValue(HandlerDataExpr, PtrSize);
  S.emitValue(PrologEndExpr, PtrSize);
  S.popSection();
}
