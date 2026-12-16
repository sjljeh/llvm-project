//===- llvm/MC/MCParser/MasmParser.h - MASM Parser Interface ----*- C++ -*-===//
//
// Part of the LLVM Project, under the Apache License v2.0 with LLVM Exceptions.
// See https://llvm.org/LICENSE.txt for license information.
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
//
//===----------------------------------------------------------------------===//

#ifndef LLVM_MC_MCPARSER_MASMPARSER_H
#define LLVM_MC_MCPARSER_MASMPARSER_H

#include "llvm/MC/MCParser/MCAsmParser.h"
#include "llvm/Support/Casting.h"

namespace llvm {

/// MASM-specific assembly parser interface extending MCAsmParser.
class MCMasmParser : public MCAsmParser {
protected:
  using MCAsmParser::MCAsmParser;

public:
  bool isParsingMasm() const override { return true; }

  static bool classof(const MCAsmParser *P) { return P->isParsingMasm(); }

  /// Enable or disable leading '.' in MASM identifiers (OPTION DOTNAME).
  virtual void setDotName(bool Enable) = 0;

  /// Return whether OPTION DOTNAME is enabled.
  virtual bool isDotName() const = 0;
};

} // end namespace llvm

#endif // LLVM_MC_MCPARSER_MASMPARSER_H
