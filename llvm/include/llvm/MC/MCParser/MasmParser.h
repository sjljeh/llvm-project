//===- llvm/MC/MCParser/MasmParser.h - MASM Parser Interface ----*- C++ -*-===//
//
// Part of the LLVM Project, under the Apache License v2.0 with LLVM Exceptions.
// See https://llvm.org/LICENSE.txt for license information.
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
//
//===----------------------------------------------------------------------===//

#ifndef LLVM_MC_MCPARSER_MASMPARSER_H
#define LLVM_MC_MCPARSER_MASMPARSER_H

#include "llvm/ADT/StringRef.h"
#include "llvm/MC/MCParser/MCAsmParser.h"
#include "llvm/Support/Casting.h"
#include "llvm/Support/Compiler.h"
#include "llvm/Support/SMLoc.h"
#include <ctime>

namespace llvm {

class MCSymbol;

/// CodeView debug information level emitted by the MASM parser.
enum class MasmDebugInfoKind { Disabled, None, LineTablesOnly, Full };

/// Options controlling MASM parser behavior.
struct MasmParserOptions {
  bool CaseSensitiveIdentifiers = false;
  MasmDebugInfoKind DebugInfo = MasmDebugInfoKind::Disabled;
  StringRef ObjectFilename;
  StringRef ToolName;
  bool UseMD5 = false;
};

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

  /// Return whether identifiers are case-sensitive (/Cp).
  virtual bool isCaseSensitiveIdentifiers() const = 0;

  /// Enter a MASM PROC scope.
  virtual void enterProcedure(MCSymbol *Symbol, StringRef DisplayName,
                              SMLoc Loc) = 0;

  /// Exit the current MASM PROC scope.
  virtual void exitProcedure() = 0;

  /// Record the active x86 processor feature bitmask for @Cpu.
  virtual void setCpuFlags(unsigned Flags) = 0;

  /// Record the active memory model (@Model) and language interface
  /// (@Interface) from .MODEL.
  virtual void setMemoryModel(unsigned Model, unsigned Interface) = 0;
};

/// Create an MCMasmParser instance for parsing Microsoft MASM-style assembly.
LLVM_ABI MCMasmParser *createMCMasmParser(SourceMgr &, MCContext &,
                                          MCStreamer &, const MCAsmInfo &,
                                          struct tm,
                                          const MasmParserOptions &Options,
                                          unsigned CB = 0);

} // end namespace llvm

#endif // LLVM_MC_MCPARSER_MASMPARSER_H
