//===- ArmAsmDebugInfo.h - ARMASM CodeView Debug Info Emitter ---*- C++ -*-===//
//
// Part of the LLVM Project, under the Apache License v2.0 with LLVM Exceptions.
// See https://llvm.org/LICENSE.txt for license information.
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
//
//===----------------------------------------------------------------------===//

#ifndef LLVM_LIB_MC_MCPARSER_ARMASMDEBUGINFO_H
#define LLVM_LIB_MC_MCPARSER_ARMASMDEBUGINFO_H

#include "llvm/ADT/SmallVector.h"
#include "llvm/ADT/StringMap.h"
#include "llvm/ADT/StringRef.h"
#include "llvm/MC/MCParser/ArmAsmParser.h"
#include <functional>
#include <string>

namespace llvm {

class MCContext;
class MCSection;
class MCStreamer;
class MCSymbol;
class SourceMgr;
class Twine;

/// Isolated CodeView (.debug$S / .debug$T) debug info emitter for Microsoft
/// ARMASM (-g, -gh:, -sourcelink:), built strictly over public MCStreamer APIs.
class ArmAsmDebugInfo {
  struct CodeSectionInfo {
    MCSection *Section = nullptr;
    MCSymbol *Begin = nullptr;
    MCSymbol *End = nullptr;
    unsigned FunctionId = 0;
  };

  struct ProcInfo {
    std::string DisplayName;
    MCSymbol *Begin = nullptr;
    MCSymbol *End = nullptr;
    bool IsGlobal = false;
  };

  MCContext &Ctx;
  MCStreamer &OS;
  SourceMgr &SrcMgr;
  const ArmAsmParserOptions &Opts;

  StringMap<unsigned> FileNumbers;
  unsigned NextFileNumber = 1;
  SmallVector<CodeSectionInfo, 4> CodeSections;
  SmallVector<ProcInfo, 8> Procs;
  int ActiveProcIdx = -1;

  unsigned getOrCreateFileNumber(StringRef Filename);

public:
  ArmAsmDebugInfo(MCContext &Ctx, MCStreamer &OS, SourceMgr &SrcMgr,
                  const ArmAsmParserOptions &Opts)
      : Ctx(Ctx), OS(OS), SrcMgr(SrcMgr), Opts(Opts) {}

  /// Record a source line entry for the next instruction emitted into Section.
  void recordLine(MCSection *Section, StringRef Filename, unsigned LineNo);

  /// Record the start of a PROC/FUNCTION definition.
  void onProcBegin(MCSymbol *ProcSym, StringRef Name, bool IsGlobal);

  /// Record the end of the active PROC/FUNCTION definition.
  void onProcEnd();

  /// Emit CodeView .debug$S and .debug$T sections at the end of Pass 2.
  void emit(std::function<void(unsigned, const Twine &)> EmitWarning);
};

} // end namespace llvm

#endif // LLVM_LIB_MC_MCPARSER_ARMASMDEBUGINFO_H
