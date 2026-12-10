//===-- AlphaTargetStreamer.cpp - Alpha Target Streamer -------------------===//
//
// Part of the LLVM Project, under the Apache License v2.0 with LLVM Exceptions.
// See https://llvm.org/LICENSE.txt for license information.
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
//
//===----------------------------------------------------------------------===//

#include "AlphaTargetStreamer.h"
#include "llvm/BinaryFormat/ELF.h"
#include "llvm/MC/MCSymbolELF.h"
#include "llvm/Support/FormattedStream.h"

using namespace llvm;

AlphaTargetStreamer::AlphaTargetStreamer(MCStreamer &S) : MCTargetStreamer(S) {}

void AlphaTargetStreamer::emitDirectiveUsePV(MCSymbol *Sym, StringRef Kind) {}

AlphaTargetAsmStreamer::AlphaTargetAsmStreamer(MCStreamer &S,
                                               formatted_raw_ostream &OS)
    : AlphaTargetStreamer(S), OS(OS) {}

void AlphaTargetAsmStreamer::emitDirectiveUsePV(MCSymbol *Sym, StringRef Kind) {
  OS << "\t.usepv " << Sym->getName() << ',' << Kind << '\n';
}

AlphaTargetELFStreamer::AlphaTargetELFStreamer(MCStreamer &S)
    : AlphaTargetStreamer(S) {}

void AlphaTargetELFStreamer::emitDirectiveUsePV(MCSymbol *Sym, StringRef Kind) {
  auto *ESym = cast<MCSymbolELF>(Sym);
  if (Kind == "std")
    ESym->setOther(ELF::STO_ALPHA_STD_GPLOAD);
  else if (Kind == "no")
    ESym->setOther(ELF::STO_ALPHA_NOPV);
}
