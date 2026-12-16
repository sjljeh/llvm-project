//===- ArmAsmControl.h - ARMASM Two-Pass Control & Macro Engine -*- C++ -*-===//
//
// Part of the LLVM Project, under the Apache License v2.0 with LLVM Exceptions.
// See https://llvm.org/LICENSE.txt for license information.
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
//
//===----------------------------------------------------------------------===//
//
// Implements the ARMASM assembly control engine: GBL*/LCL*/SET* variables,
// IF/ELIF/ELSE/ENDIF ([/|/]), WHILE/WEND, MACRO/MEND/MEXIT, GET/INCLUDE,
// #line directives, ASSERT, INFO, and -predefine CLI directives.
//
//===----------------------------------------------------------------------===//

#ifndef LLVM_LIB_MC_MCPARSER_ARMASMCONTROL_H
#define LLVM_LIB_MC_MCPARSER_ARMASMCONTROL_H

#include "llvm/ADT/ArrayRef.h"
#include "llvm/ADT/SmallVector.h"
#include "llvm/ADT/StringMap.h"
#include "llvm/ADT/StringRef.h"
#include "llvm/Support/SMLoc.h"
#include <string>
#include <vector>

namespace llvm {

class ArmAsmParserImpl;

/// A single logical source line with its originating file and line number.
struct ArmAsmSourceLine {
  std::string Text;
  std::string Filename;
  unsigned LineNo = 1;
  SMLoc Loc;
};

/// Formal parameter of an ARMASM MACRO definition.
struct ArmAsmMacroParam {
  std::string Name;
  std::string DefaultValue;
};

/// Parsed ARMASM MACRO definition.
struct ArmAsmMacroDef {
  std::string Name;
  std::string LabelParam;
  SmallVector<ArmAsmMacroParam, 6> Params;
  std::vector<ArmAsmSourceLine> Body;
};

/// Two-pass control-flow, macro, variable, and include driver.
class ArmAsmControlEngine {
  ArmAsmParserImpl &Parser;
  StringMap<ArmAsmMacroDef> Macros;
  unsigned IncludeDepth = 0;

  static constexpr unsigned MaxIncludeDepth = 64;
  static constexpr unsigned MaxMacroDepth = 256;
  static constexpr unsigned MaxWhileIterations = 100000;

public:
  explicit ArmAsmControlEngine(ArmAsmParserImpl &P) : Parser(P) {}

  void clearMacros() { Macros.clear(); }

  /// Split a raw text buffer into logical lines (honoring '\' continuations).
  static std::vector<ArmAsmSourceLine>
  splitBufferToLines(StringRef Buffer, StringRef Filename,
                     bool OwnedBySrcMgr = false);

  /// Execute CLI `-predefine` statements (e.g. `FOO SETA 1`).
  bool executePredefines();

  /// Execute a top-level source buffer for the current pass.
  bool executeMainBuffer(StringRef Buffer, StringRef Filename);

  /// Execute a block of source lines (main file, GET/INCLUDE, WHILE, or MACRO).
  bool executeBlock(ArrayRef<ArmAsmSourceLine> Lines,
                    const StringMap<std::string> *MacroParams,
                    bool IsMacroBody, bool IsInclude, bool &ExitedMacro);

private:
  bool handleMacroDefinition(ArrayRef<ArmAsmSourceLine> Lines, size_t &Idx);
  bool invokeMacro(const ArmAsmMacroDef &Def, StringRef Label, StringRef Args);
  bool handleIncludeFile(StringRef Args);
  bool handleGlobalOrLocalDecl(StringRef Op, StringRef Args);
  bool handleSetDirective(StringRef Label, StringRef Op, StringRef Args);
  bool handleAssert(StringRef Args);
  bool handleInfo(StringRef Args);
};

} // end namespace llvm

#endif // LLVM_LIB_MC_MCPARSER_ARMASMCONTROL_H
