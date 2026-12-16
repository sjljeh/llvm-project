//===- ArmAsmExpr.h - ARMASM Expression Evaluator ---------------*- C++ -*-===//
//
// Part of the LLVM Project, under the Apache License v2.0 with LLVM Exceptions.
// See https://llvm.org/LICENSE.txt for license information.
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
//
//===----------------------------------------------------------------------===//
//
// Self-contained value representation, variable table, $var expander, and
// expression evaluator for Microsoft armasm/armasm64 assembly syntax.
//
//===----------------------------------------------------------------------===//

#ifndef LLVM_LIB_MC_MCPARSER_ARMASMEXPR_H
#define LLVM_LIB_MC_MCPARSER_ARMASMEXPR_H

#include "llvm/ADT/SmallVector.h"
#include "llvm/ADT/StringMap.h"
#include "llvm/ADT/StringRef.h"
#include <cstdint>
#include <functional>
#include <optional>
#include <string>

namespace llvm {

class MCContext;
class MCExpr;

/// Diagnostic produced by ARMASM expression evaluation or variable expansion.
struct ArmAsmDiag {
  unsigned Code = 0; // Microsoft ARMASM error/warning number (e.g. 2173).
  std::string Message;
  size_t Offset = 0;

  explicit operator bool() const { return Code != 0 || !Message.empty(); }
};

/// Typed assembly-time value used in ARMASM expressions and variables.
class ArmAsmValue {
public:
  enum class Kind {
    Arithmetic,
    Logical,
    String,
    RegisterRelative,
    Symbolic,
  };

private:
  Kind K = Kind::Arithmetic;
  int64_t IntVal = 0;
  int64_t RegNum = -1;
  bool BoolVal = false;
  std::string StrVal;
  const MCExpr *ExprVal = nullptr;

public:
  ArmAsmValue() = default;

  static ArmAsmValue makeArithmetic(int64_t V) {
    ArmAsmValue R;
    R.K = Kind::Arithmetic;
    R.IntVal = V;
    return R;
  }

  static ArmAsmValue makeLogical(bool V) {
    ArmAsmValue R;
    R.K = Kind::Logical;
    R.BoolVal = V;
    return R;
  }

  static ArmAsmValue makeString(StringRef S) {
    ArmAsmValue R;
    R.K = Kind::String;
    R.StrVal = S.str();
    return R;
  }

  static ArmAsmValue makeRegisterRelative(StringRef BaseReg, int64_t Offset,
                                          int64_t BaseRegNum = -1) {
    ArmAsmValue R;
    R.K = Kind::RegisterRelative;
    R.StrVal = BaseReg.str();
    R.IntVal = Offset;
    R.RegNum = BaseRegNum;
    return R;
  }

  static ArmAsmValue makeSymbolic(const MCExpr *E) {
    ArmAsmValue R;
    R.K = Kind::Symbolic;
    R.ExprVal = E;
    return R;
  }

  Kind getKind() const { return K; }
  bool isArithmetic() const { return K == Kind::Arithmetic; }
  bool isLogical() const { return K == Kind::Logical; }
  bool isString() const { return K == Kind::String; }
  bool isRegisterRelative() const { return K == Kind::RegisterRelative; }
  bool isSymbolic() const { return K == Kind::Symbolic; }

  int64_t getArithmetic() const { return IntVal; }
  bool getLogical() const { return BoolVal; }
  StringRef getString() const { return StrVal; }
  StringRef getBaseRegister() const { return StrVal; }
  int64_t getOffset() const { return IntVal; }
  int64_t getBaseRegNum() const { return RegNum; }
  const MCExpr *getExpr() const { return ExprVal; }
};

/// Scoped table of ARMASM assembly-time variables (GBL* and LCL*).
class ArmAsmVarTable {
  StringMap<ArmAsmValue> Globals;
  SmallVector<StringMap<ArmAsmValue>, 4> LocalScopes;

public:
  void clear() {
    Globals.clear();
    LocalScopes.clear();
  }

  void pushScope() { LocalScopes.emplace_back(); }
  void popScope() {
    if (!LocalScopes.empty())
      LocalScopes.pop_back();
  }

  bool hasLocalScope() const { return !LocalScopes.empty(); }

  /// Declare (or re-initialize) a global variable (GBLA/GBLL/GBLS).
  /// Returns false if a global with a different kind already exists.
  bool declareGlobal(StringRef Name, ArmAsmValue::Kind K);

  /// Declare (or re-initialize) a local variable (LCLA/LCLL/LCLS) in the
  /// innermost macro scope. Returns false if no local scope is active or if
  /// a local with a different kind already exists in the current scope.
  bool declareLocal(StringRef Name, ArmAsmValue::Kind K);

  /// Assign a value to an existing local (in innermost scope) or global var.
  /// Returns false if not declared or kind mismatches.
  bool setVar(StringRef Name, ArmAsmValue Val, std::string *ErrorOut = nullptr);

  /// Look up a variable in the innermost local scope, then globals.
  std::optional<ArmAsmValue> lookupVar(StringRef Name) const;

  bool isDefined(StringRef Name) const { return lookupVar(Name).has_value(); }
};

/// Evaluation context for ARMASM expressions, decoupled from MCAsmParser.
struct ArmAsmExprContext {
  MCContext *MCCtx = nullptr;
  const ArmAsmVarTable *Vars = nullptr;
  bool Is64Bit = true;
  bool NoEsc = false;
  bool AllowSymbolic = false;

  uint64_t ArmAsmVersion = 144000000;
  unsigned CodeSize = 32;
  unsigned Config = 32;
  StringRef AreaName;
  StringRef CommandLine;
  StringRef InputFile;
  unsigned LineNum = 1;
  unsigned LineNumUp = 1;
  unsigned LineNumUpper = 1;
  int64_t VarCounter = 0;

  std::function<std::optional<ArmAsmValue>(StringRef Name)> LookupSymbol;
  std::function<bool(StringRef Name)> IsDefined;
  std::function<std::optional<int64_t>(StringRef Name)> LookupSymbolSize;
  std::function<std::optional<int64_t>(StringRef RegName)> LookupRegConst;
  std::function<std::optional<ArmAsmValue>()> LookupPC;
  std::function<std::optional<ArmAsmValue>(StringRef Ref)> LookupLocalLabel;
  std::function<void(unsigned Code, StringRef Msg)> EmitWarning;
};

/// Strip outer vertical-bar quoting (`|foo|` -> `foo`) if present.
StringRef unquoteArmAsmIdentifier(StringRef Name);

/// Strip a trailing `;` comment from an ARMASM line, respecting `"..."`,
/// `'...'`, and `|...|`.
StringRef stripArmAsmComment(StringRef Line);

/// Split comma-separated ARMASM operands, respecting quotes, bars, and
/// nested parentheses/brackets/braces.
SmallVector<StringRef, 4> splitArmAsmOperands(StringRef Text);

/// Format an assembly-time variable value for `$var` / `:STR:` substitution.
std::string formatArmAsmVarValue(const ArmAsmValue &Val);

/// Expand `$var`, `$var.`, and `$$` substitutions in an ARMASM line.
/// Respects `;` comments, `|...|` bar-quoted identifiers, and `'...'` literals
/// (none of which undergo `$` substitution), while expanding inside `"..."`
/// and bare code tokens.
bool expandArmAsmVariables(StringRef Line, const ArmAsmVarTable &Vars,
                           const StringMap<std::string> *MacroParams,
                           std::string &Out, ArmAsmDiag &Diag,
                           bool NoEsc = false);

/// Built-in register constant number lookup for `:RCONST:`.
/// Returns std::nullopt if \p RegName is not a recognized register for the
/// selected architecture (\p Is64Bit).
std::optional<int64_t> lookupArmAsmBuiltinRegConst(StringRef RegName,
                                                   bool Is64Bit);

/// Evaluate an ARMASM expression string.
/// If \p ConsumedLen is non-null, stops at the end of a valid expression and
/// stores the number of bytes consumed; otherwise requires the entire input
/// (modulo trailing whitespace) to be consumed.
bool evaluateArmAsmExpr(StringRef Input, const ArmAsmExprContext &Ctx,
                        ArmAsmValue &Result, ArmAsmDiag &Diag,
                        size_t *ConsumedLen = nullptr);

} // end namespace llvm

#endif // LLVM_LIB_MC_MCPARSER_ARMASMEXPR_H
