//===-- AlphaTargetStreamer.h - Alpha Target Streamer ----------*- C++ -*--===//
//
// Part of the LLVM Project, under the Apache License v2.0 with LLVM Exceptions.
// See https://llvm.org/LICENSE.txt for license information.
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
//
//===----------------------------------------------------------------------===//

#ifndef LLVM_LIB_TARGET_ALPHA_MCTARGETDESC_ALPHATARGETSTREAMER_H
#define LLVM_LIB_TARGET_ALPHA_MCTARGETDESC_ALPHATARGETSTREAMER_H

#include "llvm/MC/MCStreamer.h"

namespace llvm {

class formatted_raw_ostream;
class MCExpr;
class MCSymbol;

class AlphaTargetStreamer : public MCTargetStreamer {
public:
  explicit AlphaTargetStreamer(MCStreamer &S);

  virtual void emitDirectiveUsePV(MCSymbol *Sym, StringRef Kind);

  /// Emit a PE/COFF `.pdata` runtime function entry (20-byte Alpha32 or
  /// 40-byte Alpha64 `IMAGE_ALPHA[64]_RUNTIME_FUNCTION_ENTRY`).
  virtual void emitCOFFRuntimeFunction(const MCSymbol *BeginSym,
                                       const MCSymbol *EndSym,
                                       const MCExpr *ExceptionHandler,
                                       const MCExpr *HandlerData,
                                       const MCSymbol *PrologEndSym,
                                       bool IsAlpha32);
};

class AlphaTargetAsmStreamer : public AlphaTargetStreamer {
  formatted_raw_ostream &OS;

public:
  AlphaTargetAsmStreamer(MCStreamer &S, formatted_raw_ostream &OS);

  void emitDirectiveUsePV(MCSymbol *Sym, StringRef Kind) override;
};

class AlphaTargetELFStreamer : public AlphaTargetStreamer {
public:
  explicit AlphaTargetELFStreamer(MCStreamer &S);

  void emitDirectiveUsePV(MCSymbol *Sym, StringRef Kind) override;
};

class AlphaTargetCOFFStreamer : public AlphaTargetStreamer {
public:
  explicit AlphaTargetCOFFStreamer(MCStreamer &S);

  void emitCOFFRuntimeFunction(const MCSymbol *BeginSym,
                               const MCSymbol *EndSym,
                               const MCExpr *ExceptionHandler,
                               const MCExpr *HandlerData,
                               const MCSymbol *PrologEndSym,
                               bool IsAlpha32) override;
};

} // end namespace llvm

#endif
