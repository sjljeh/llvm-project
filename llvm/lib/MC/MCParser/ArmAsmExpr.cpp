//===- ArmAsmExpr.cpp - ARMASM Expression Evaluator -----------------------===//
//
// Part of the LLVM Project, under the Apache License v2.0 with LLVM Exceptions.
// See https://llvm.org/LICENSE.txt for license information.
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
//
//===----------------------------------------------------------------------===//

#include "ArmAsmExpr.h"
#include "llvm/ADT/APInt.h"
#include "llvm/ADT/StringExtras.h"
#include "llvm/ADT/StringSwitch.h"
#include "llvm/MC/MCContext.h"
#include "llvm/MC/MCExpr.h"
#include "llvm/Support/FormatVariadic.h"
#include <algorithm>
#include <cctype>
#include <limits>

using namespace llvm;

namespace {

ArmAsmValue makeDefaultValue(ArmAsmValue::Kind K) {
  switch (K) {
  case ArmAsmValue::Kind::Arithmetic:
    return ArmAsmValue::makeArithmetic(0);
  case ArmAsmValue::Kind::Logical:
    return ArmAsmValue::makeLogical(false);
  case ArmAsmValue::Kind::String:
    return ArmAsmValue::makeString("");
  default:
    return ArmAsmValue::makeArithmetic(0);
  }
}

bool isIdentStart(char C) {
  return isAlpha(static_cast<unsigned char>(C)) || C == '_';
}

bool isIdentContinue(char C) {
  return isAlnum(static_cast<unsigned char>(C)) || C == '_';
}

bool decodeCEscape(StringRef S, size_t &Pos, char &OutChar, ArmAsmDiag &Diag,
                   size_t EscPos) {
  if (Pos >= S.size()) {
    OutChar = '\\';
    return true;
  }
  char C = S[Pos++];
  switch (C) {
  case 'n':
    OutChar = '\n';
    return true;
  case 'r':
    OutChar = '\r';
    return true;
  case 't':
    OutChar = '\t';
    return true;
  case 'b':
    OutChar = '\b';
    return true;
  case 'f':
    OutChar = '\f';
    return true;
  case 'a':
    OutChar = '\a';
    return true;
  case 'v':
    OutChar = '\v';
    return true;
  case '\\':
    OutChar = '\\';
    return true;
  case '"':
    OutChar = '"';
    return true;
  case '\'':
    OutChar = '\'';
    return true;
  case '0':
  case '1':
  case '2':
  case '3':
  case '4':
  case '5':
  case '6':
  case '7': {
    unsigned Val = static_cast<unsigned>(C - '0');
    unsigned Digits = 1;
    while (Pos < S.size() && Digits < 3 && S[Pos] >= '0' && S[Pos] <= '7') {
      Val = (Val << 3) | static_cast<unsigned>(S[Pos++] - '0');
      ++Digits;
    }
    if (Val > 0xFF) {
      Diag = {2167, "malformed escape constant; value out of range", EscPos};
      return false;
    }
    OutChar = static_cast<char>(Val);
    return true;
  }
  case 'x':
  case 'X': {
    uint64_t Val = 0;
    unsigned Digits = 0;
    while (Pos < S.size() && isHexDigit(S[Pos])) {
      if (Val <= 0xFF)
        Val = (Val << 4) | hexDigitValue(S[Pos]);
      ++Pos;
      ++Digits;
    }
    if (Digits == 0) {
      OutChar = C;
      return true;
    }
    if (Digits > 2 || Val > 0xFF) {
      Diag = {2167, "malformed escape constant; too many characters", EscPos};
      return false;
    }
    OutChar = static_cast<char>(Val);
    return true;
  }
  default:
    OutChar = C;
    return true;
  }
}

} // namespace

//===----------------------------------------------------------------------===//
// ArmAsmVarTable
//===----------------------------------------------------------------------===//

bool ArmAsmVarTable::declareGlobal(StringRef Name, ArmAsmValue::Kind K) {
  Globals[Name] = makeDefaultValue(K);
  return true;
}

bool ArmAsmVarTable::declareLocal(StringRef Name, ArmAsmValue::Kind K) {
  if (LocalScopes.empty())
    return false;
  auto &Scope = LocalScopes.back();
  auto It = Scope.find(Name);
  if (It != Scope.end() && It->second.getKind() != K)
    return false;
  Scope[Name] = makeDefaultValue(K);
  return true;
}

bool ArmAsmVarTable::setVar(StringRef Name, ArmAsmValue Val,
                            std::string *ErrorOut) {
  if (!LocalScopes.empty()) {
    auto &Scope = LocalScopes.back();
    auto It = Scope.find(Name);
    if (It != Scope.end()) {
      if (It->second.getKind() != Val.getKind()) {
        if (ErrorOut)
          *ErrorOut = "incompatible variable type for '" + Name.str() + "'";
        return false;
      }
      It->second = std::move(Val);
      return true;
    }
  }
  auto It = Globals.find(Name);
  if (It == Globals.end()) {
    if (ErrorOut)
      *ErrorOut = "undefined variable '" + Name.str() + "'";
    return false;
  }
  if (It->second.getKind() != Val.getKind()) {
    if (ErrorOut)
      *ErrorOut = "incompatible variable type for '" + Name.str() + "'";
    return false;
  }
  It->second = std::move(Val);
  return true;
}

std::optional<ArmAsmValue> ArmAsmVarTable::lookupVar(StringRef Name) const {
  if (!LocalScopes.empty()) {
    auto It = LocalScopes.back().find(Name);
    if (It != LocalScopes.back().end())
      return It->second;
  }
  auto It = Globals.find(Name);
  if (It != Globals.end())
    return It->second;
  return std::nullopt;
}

//===----------------------------------------------------------------------===//
// String / Line Helpers
//===----------------------------------------------------------------------===//

StringRef llvm::unquoteArmAsmIdentifier(StringRef Name) {
  if (Name.size() >= 2 && Name.front() == '|' && Name.back() == '|')
    return Name.slice(1, Name.size() - 1);
  return Name;
}

StringRef llvm::stripArmAsmComment(StringRef Line) {
  bool InDouble = false;
  bool InSingle = false;
  bool InBars = false;
  for (size_t I = 0, E = Line.size(); I < E; ++I) {
    char C = Line[I];
    if (InDouble) {
      if (C == '\\' && I + 1 < E) {
        ++I;
      } else if (C == '"') {
        if (I + 1 < E && Line[I + 1] == '"')
          ++I;
        else
          InDouble = false;
      }
      continue;
    }
    if (InSingle) {
      if (C == '\\' && I + 1 < E)
        ++I;
      else if (C == '\'')
        InSingle = false;
      continue;
    }
    if (InBars) {
      if (C == '|')
        InBars = false;
      continue;
    }
    if (C == ';')
      return Line.substr(0, I);
    if (C == '"') {
      InDouble = true;
    } else if (C == '\'') {
      InSingle = true;
    } else if (C == '|') {
      if (I + 1 < E && Line[I + 1] == '|') {
        ++I; // Logical OR '||'
      } else if (Line.find('|', I + 1) != StringRef::npos) {
        InBars = true;
      }
    }
  }
  return Line;
}

SmallVector<StringRef, 4> llvm::splitArmAsmOperands(StringRef Text) {
  SmallVector<StringRef, 4> Result;
  StringRef Trimmed = Text.trim();
  if (Trimmed.empty())
    return Result;

  bool InDouble = false;
  bool InSingle = false;
  bool InBars = false;
  int ParenDepth = 0;
  int BrackDepth = 0;
  int BraceDepth = 0;
  size_t Start = 0;

  for (size_t I = 0, E = Trimmed.size(); I < E; ++I) {
    char C = Trimmed[I];
    if (InDouble) {
      if (C == '\\' && I + 1 < E)
        ++I;
      else if (C == '"') {
        if (I + 1 < E && Trimmed[I + 1] == '"')
          ++I;
        else
          InDouble = false;
      }
      continue;
    }
    if (InSingle) {
      if (C == '\\' && I + 1 < E)
        ++I;
      else if (C == '\'')
        InSingle = false;
      continue;
    }
    if (InBars) {
      if (C == '|')
        InBars = false;
      continue;
    }
    if (C == '"')
      InDouble = true;
    else if (C == '\'')
      InSingle = true;
    else if (C == '|') {
      if (I + 1 < E && Trimmed[I + 1] == '|')
        ++I;
      else if (Trimmed.find('|', I + 1) != StringRef::npos)
        InBars = true;
    } else if (C == '(')
      ++ParenDepth;
    else if (C == ')' && ParenDepth > 0)
      --ParenDepth;
    else if (C == '[')
      ++BrackDepth;
    else if (C == ']' && BrackDepth > 0)
      --BrackDepth;
    else if (C == '{')
      ++BraceDepth;
    else if (C == '}' && BraceDepth > 0)
      --BraceDepth;
    else if (C == ',' && ParenDepth == 0 && BrackDepth == 0 &&
             BraceDepth == 0) {
      Result.push_back(Trimmed.slice(Start, I).trim());
      Start = I + 1;
    }
  }
  Result.push_back(Trimmed.substr(Start).trim());
  return Result;
}

std::string llvm::formatArmAsmVarValue(const ArmAsmValue &Val) {
  switch (Val.getKind()) {
  case ArmAsmValue::Kind::Arithmetic: {
    uint64_t U = static_cast<uint64_t>(Val.getArithmetic());
    return formatv("{0:X-8}", static_cast<uint32_t>(U)).str();
  }
  case ArmAsmValue::Kind::Logical:
    return Val.getLogical() ? "T" : "F";
  case ArmAsmValue::Kind::String:
    return Val.getString().str();
  default:
    return "";
  }
}

static void substituteMacroParams(StringRef Line,
                                  const StringMap<std::string> &MacroParams,
                                  std::string &Out, bool NoEsc) {
  Out.clear();
  Out.reserve(Line.size());
  bool InDouble = false;
  bool InSingle = false;
  bool InBars = false;

  for (size_t I = 0, E = Line.size(); I < E;) {
    char C = Line[I];

    if (InSingle) {
      Out.push_back(C);
      ++I;
      if (!NoEsc && C == '\\' && I < E) {
        Out.push_back(Line[I++]);
      } else if (C == '\'') {
        InSingle = false;
      }
      continue;
    }

    if (InBars) {
      Out.push_back(C);
      ++I;
      if (C == '|')
        InBars = false;
      continue;
    }

    if (!InDouble) {
      if (C == ';') {
        Out.append(Line.data() + I, E - I);
        return;
      }
      if (C == '\'') {
        InSingle = true;
        Out.push_back(C);
        ++I;
        continue;
      }
      if (C == '|') {
        if (I + 1 < E && Line[I + 1] == '|') {
          Out.append("||");
          I += 2;
        } else if (Line.find('|', I + 1) != StringRef::npos) {
          InBars = true;
          Out.push_back(C);
          ++I;
        } else {
          Out.push_back(C);
          ++I;
        }
        continue;
      }
      if (C == '"') {
        InDouble = true;
        Out.push_back(C);
        ++I;
        continue;
      }
    } else {
      if (!NoEsc && C == '\\' && I + 1 < E) {
        Out.push_back(C);
        Out.push_back(Line[I + 1]);
        I += 2;
        continue;
      }
      if (C == '"') {
        if (I + 1 < E && Line[I + 1] == '"') {
          Out.append("\"\"");
          I += 2;
        } else {
          InDouble = false;
          Out.push_back(C);
          ++I;
        }
        continue;
      }
    }

    if (C == '$') {
      // Preserve literal `$$` intact so the second pass collapses `$$` -> `$`
      // without falsely matching `$Param`.
      if (I + 1 < E && Line[I + 1] == '$') {
        Out.append("$$");
        I += 2;
        continue;
      }
      if (I + 1 < E && isIdentStart(Line[I + 1])) {
        size_t NameStart = I + 1;
        size_t NameEnd = NameStart + 1;
        while (NameEnd < E && isIdentContinue(Line[NameEnd]))
          ++NameEnd;
        StringRef ParamName = Line.slice(NameStart, NameEnd);
        auto It = MacroParams.find(ParamName);
        if (It != MacroParams.end()) {
          I = NameEnd;
          if (I < E && Line[I] == '.')
            ++I;
          Out.append(It->second);
          continue;
        }
      }
    }

    Out.push_back(C);
    ++I;
  }
}

bool llvm::expandArmAsmVariables(StringRef Line, const ArmAsmVarTable &Vars,
                                 const StringMap<std::string> *MacroParams,
                                 std::string &Out, ArmAsmDiag &Diag,
                                 bool NoEsc) {
  // Substitute formal macro parameters in a dedicated first pass before
  // performing `$var` / `$$` expansion, matching Microsoft armasm/armasm64
  // (e.g. `"$AreaName"` where `$AreaName` is `|.text$$mn$$21|` expands to
  // `"|.text$mn$21|"`).
  std::string Substituted;
  if (MacroParams && !MacroParams->empty()) {
    substituteMacroParams(Line, *MacroParams, Substituted, NoEsc);
    Line = Substituted;
  }

  Out.clear();
  Out.reserve(Line.size());
  bool InDouble = false;
  bool InSingle = false;
  bool InBars = false;

  for (size_t I = 0, E = Line.size(); I < E;) {
    char C = Line[I];

    if (InSingle) {
      Out.push_back(C);
      ++I;
      if (!NoEsc && C == '\\' && I < E) {
        Out.push_back(Line[I++]);
      } else if (C == '\'') {
        InSingle = false;
      }
      continue;
    }

    if (InBars) {
      Out.push_back(C);
      ++I;
      if (C == '|')
        InBars = false;
      continue;
    }

    if (!InDouble) {
      if (C == ';') {
        Out.append(Line.data() + I, E - I);
        return true;
      }
      if (C == '\'') {
        InSingle = true;
        Out.push_back(C);
        ++I;
        continue;
      }
      if (C == '|') {
        if (I + 1 < E && Line[I + 1] == '|') {
          Out.append("||");
          I += 2;
        } else if (Line.find('|', I + 1) != StringRef::npos) {
          InBars = true;
          Out.push_back(C);
          ++I;
        } else {
          Out.push_back(C);
          ++I;
        }
        continue;
      }
      if (C == '"') {
        InDouble = true;
        Out.push_back(C);
        ++I;
        continue;
      }
    } else {
      // Inside double-quoted string: handle escapes and closing quote.
      if (!NoEsc && C == '\\' && I + 1 < E) {
        Out.push_back(C);
        Out.push_back(Line[I + 1]);
        I += 2;
        continue;
      }
      if (C == '"') {
        if (I + 1 < E && Line[I + 1] == '"') {
          Out.append("\"\"");
          I += 2;
        } else {
          InDouble = false;
          Out.push_back(C);
          ++I;
        }
        continue;
      }
    }

    if (C == '$') {
      size_t DollarPos = I;
      if (I + 1 < E && Line[I + 1] == '$') {
        Out.push_back('$');
        I += 2;
        continue;
      }
      if (I + 1 < E && isIdentStart(Line[I + 1])) {
        size_t NameStart = I + 1;
        size_t NameEnd = NameStart + 1;
        while (NameEnd < E && isIdentContinue(Line[NameEnd]))
          ++NameEnd;
        StringRef VarName = Line.slice(NameStart, NameEnd);
        I = NameEnd;
        if (I < E && Line[I] == '.')
          ++I; // Consume optional terminator dot.

        if (auto Val = Vars.lookupVar(VarName)) {
          Out.append(formatArmAsmVarValue(*Val));
          continue;
        }
        if (InDouble) {
          Diag = {2134,
                  "wrong string constant; $ character must be doubled",
                  DollarPos};
        } else {
          Diag = {2013,
                  "illegal $ substitution, non assembler variable",
                  DollarPos};
        }
        return false;
      }

      if (InDouble) {
        Diag = {2134,
                "wrong string constant; $ character must be doubled",
                DollarPos};
        return false;
      }
      Diag = {2003, "improper line syntax: $", DollarPos};
      return false;
    }

    Out.push_back(C);
    ++I;
  }

  return true;
}

//===----------------------------------------------------------------------===//
// Built-in :RCONST: lookup
//===----------------------------------------------------------------------===//

std::optional<int64_t> llvm::lookupArmAsmBuiltinRegConst(StringRef RegName,
                                                         bool Is64Bit) {
  std::string Lower = RegName.lower();
  StringRef R(Lower);

  if (Is64Bit) {
    if (R == "fp")
      return 29;
    if (R == "lr")
      return 30;
    if (R == "sp" || R == "wsp")
      return 31;
    if (R == "xzr" || R == "wzr")
      return 32;
    if (R == "x31" || R == "w31")
      return 33;
    if (R.size() >= 2 &&
        (R[0] == 'x' || R[0] == 'w' || R[0] == 's' || R[0] == 'd' ||
         R[0] == 'q')) {
      unsigned Num = 0;
      if (!R.drop_front().getAsInteger(10, Num)) {
        if ((R[0] == 'x' || R[0] == 'w') && Num <= 30)
          return static_cast<int64_t>(Num);
        if ((R[0] == 's' || R[0] == 'd' || R[0] == 'q') && Num <= 31)
          return static_cast<int64_t>(Num);
      }
    }
    return std::nullopt;
  }

  // ARM32 / Thumb-2 registers.
  if (R == "a1")
    return 0;
  if (R == "a2")
    return 1;
  if (R == "a3")
    return 2;
  if (R == "a4")
    return 3;
  if (R == "v1")
    return 4;
  if (R == "v2")
    return 5;
  if (R == "v3")
    return 6;
  if (R == "v4")
    return 7;
  if (R == "v5")
    return 8;
  if (R == "v6" || R == "sb")
    return 9;
  if (R == "v7" || R == "sl")
    return 10;
  if (R == "v8" || R == "fp")
    return 11;
  if (R == "ip")
    return 12;
  if (R == "sp")
    return 13;
  if (R == "lr")
    return 14;
  if (R == "pc")
    return 15;
  if (R.size() >= 2 &&
      (R[0] == 'r' || R[0] == 's' || R[0] == 'd' || R[0] == 'q' ||
       R[0] == 'c')) {
    unsigned Num = 0;
    if (!R.drop_front().getAsInteger(10, Num)) {
      if ((R[0] == 'r' || R[0] == 'c') && Num <= 15)
        return static_cast<int64_t>(Num);
      if ((R[0] == 's' || R[0] == 'd') && Num <= 31)
        return static_cast<int64_t>(Num);
      if (R[0] == 'q' && Num <= 15)
        return static_cast<int64_t>(Num);
    }
  }
  return std::nullopt;
}

//===----------------------------------------------------------------------===//
// Recursive-descent expression evaluator
//===----------------------------------------------------------------------===//

namespace {

class ArmAsmExprParser {
  static constexpr unsigned MaxExprDepth = 256;
  StringRef Input;
  size_t Pos = 0;
  unsigned Depth = 0;
  const ArmAsmExprContext &Ctx;
  ArmAsmDiag &Diag;

  struct DepthGuard {
    unsigned &D;
    explicit DepthGuard(unsigned &D) : D(D) { ++D; }
    ~DepthGuard() { --D; }
  };

  bool setError(unsigned Code, const std::string &Msg,
                std::optional<size_t> Offset = std::nullopt) {
    if (!Diag)
      Diag = {Code, Msg, Offset.value_or(Pos)};
    return false;
  }

  void skipSpaces() {
    while (Pos < Input.size() && (Input[Pos] == ' ' || Input[Pos] == '\t'))
      ++Pos;
  }

  bool atEnd() {
    skipSpaces();
    return Pos >= Input.size() || Input[Pos] == ';';
  }

  bool consumeKeywordOp(StringRef &OpOut, size_t &OpPos) {
    skipSpaces();
    if (Pos >= Input.size() || Input[Pos] != ':')
      return false;
    size_t Start = Pos;
    size_t P = Pos + 1;
    if (P >= Input.size() || !isAlpha(static_cast<unsigned char>(Input[P])))
      return false;
    while (P < Input.size() &&
           (isAlnum(static_cast<unsigned char>(Input[P])) || Input[P] == '_'))
      ++P;
    if (P >= Input.size() || Input[P] != ':')
      return false;
    ++P;
    OpPos = Start;
    OpOut = Input.slice(Start, P);
    Pos = P;
    return true;
  }

  bool peekKeywordOp(StringRef &OpOut) {
    size_t Saved = Pos;
    size_t DummyPos = 0;
    bool Ok = consumeKeywordOp(OpOut, DummyPos);
    Pos = Saved;
    return Ok;
  }

  bool parseIdentifierOrBar(StringRef &NameOut, bool &WasBarQuoted) {
    skipSpaces();
    WasBarQuoted = false;
    if (Pos >= Input.size())
      return false;
    if (Input[Pos] == '|') {
      if (Pos + 1 < Input.size() && Input[Pos + 1] == '|')
        return false;
      size_t End = Input.find('|', Pos + 1);
      if (End == StringRef::npos)
        return false;
      NameOut = Input.slice(Pos + 1, End);
      Pos = End + 1;
      WasBarQuoted = true;
      return true;
    }
    if (!isIdentStart(Input[Pos]) &&
        !(Input[Pos] == '.' && Pos + 1 < Input.size() &&
          isIdentContinue(Input[Pos + 1])))
      return false;
    size_t Start = Pos++;
    while (Pos < Input.size() &&
           (isIdentContinue(Input[Pos]) || Input[Pos] == '.'))
      ++Pos;
    NameOut = Input.slice(Start, Pos);
    return true;
  }

  bool parseBuiltin(ArmAsmValue &Out) {
    assert(Input[Pos] == '{');
    size_t Start = Pos++;
    size_t End = Input.find('}', Pos);
    if (End == StringRef::npos)
      return setError(2173, "unterminated built-in variable", Start);
    StringRef RawName = Input.slice(Pos, End).trim();
    Pos = End + 1;

    std::string Upper = RawName.upper();
    StringRef Name(Upper);
    if (Name == "TRUE") {
      Out = ArmAsmValue::makeLogical(true);
      return true;
    }
    if (Name == "FALSE") {
      Out = ArmAsmValue::makeLogical(false);
      return true;
    }
    if (Name == "PC") {
      if (Ctx.LookupPC) {
        if (auto V = Ctx.LookupPC()) {
          Out = *V;
          return true;
        }
      }
      return setError(2173, "cannot resolve {PC} in this context", Start);
    }
    if (Name == "ARMASM_VERSION") {
      Out = ArmAsmValue::makeArithmetic(
          static_cast<int64_t>(Ctx.ArmAsmVersion));
      return true;
    }
    if (Name == "CODESIZE") {
      Out = ArmAsmValue::makeArithmetic(static_cast<int64_t>(Ctx.CodeSize));
      return true;
    }
    if (Name == "CONFIG") {
      Out = ArmAsmValue::makeArithmetic(static_cast<int64_t>(Ctx.Config));
      return true;
    }
    if (Name == "AREANAME") {
      Out = ArmAsmValue::makeString(Ctx.AreaName);
      return true;
    }
    if (Name == "COMMANDLINE") {
      Out = ArmAsmValue::makeString(Ctx.CommandLine);
      return true;
    }
    if (Name == "INPUTFILE") {
      Out = ArmAsmValue::makeString(Ctx.InputFile);
      return true;
    }
    if (Name == "LINENUM") {
      Out = ArmAsmValue::makeArithmetic(static_cast<int64_t>(Ctx.LineNum));
      return true;
    }
    if (Name == "LINENUMUP") {
      Out = ArmAsmValue::makeArithmetic(static_cast<int64_t>(Ctx.LineNumUp));
      return true;
    }
    if (Name == "LINENUMUPPER") {
      Out = ArmAsmValue::makeArithmetic(static_cast<int64_t>(Ctx.LineNumUpper));
      return true;
    }
    if (Name == "VAR") {
      Out = ArmAsmValue::makeArithmetic(Ctx.VarCounter);
      return true;
    }
    if (Name == "ENDIAN") {
      Out = ArmAsmValue::makeString("little");
      return true;
    }
    if (Name == "OPT") {
      Out = ArmAsmValue::makeArithmetic(1);
      return true;
    }
    if (Name == "ARCHITECTURE") {
      Out = ArmAsmValue::makeString("not specified");
      return true;
    }
    if (Name == "CPU") {
      Out = ArmAsmValue::makeString("\"-arch 4t\"");
      return true;
    }
    if (Name == "FPU") {
      Out = ArmAsmValue::makeString("vfpv3");
      return true;
    }
    return setError(2173, "unknown built-in variable '{" + RawName.str() + "}'",
                    Start);
  }

  static bool isKnownBuiltinName(StringRef UpperName) {
    return StringSwitch<bool>(UpperName)
        .Cases({"TRUE", "FALSE", "PC", "ARMASM_VERSION", "CODESIZE", "CONFIG",
                "AREANAME", "COMMANDLINE", "INPUTFILE", "LINENUM", "LINENUMUP",
                "LINENUMUPPER", "VAR", "ENDIAN", "OPT", "ARCHITECTURE", "CPU",
                "FPU"},
               true)
        .Default(false);
  }

  bool parseStringLiteral(ArmAsmValue &Out) {
    assert(Input[Pos] == '"');
    size_t Start = Pos++;
    std::string Val;
    while (Pos < Input.size()) {
      char C = Input[Pos++];
      if (C == '"') {
        if (Pos < Input.size() && Input[Pos] == '"') {
          Val.push_back('"');
          ++Pos;
          continue;
        }
        Out = ArmAsmValue::makeString(Val);
        return true;
      }
      if (!Ctx.NoEsc && C == '\\') {
        size_t EscPos = Pos - 1;
        char Decoded = 0;
        if (!decodeCEscape(Input, Pos, Decoded, Diag, EscPos))
          return false;
        Val.push_back(Decoded);
        continue;
      }
      Val.push_back(C);
    }
    return setError(2173, "unterminated string literal", Start);
  }

  bool parseCharLiteral(ArmAsmValue &Out) {
    assert(Input[Pos] == '\'');
    size_t Start = Pos++;
    if (Pos >= Input.size())
      return setError(2173, "unterminated character literal", Start);
    char Ch = 0;
    if (!Ctx.NoEsc && Input[Pos] == '\\') {
      size_t EscPos = Pos++;
      if (!decodeCEscape(Input, Pos, Ch, Diag, EscPos))
        return false;
    } else {
      Ch = Input[Pos++];
    }
    if (Pos >= Input.size() || Input[Pos] != '\'')
      return setError(2173, "invalid character literal", Start);
    ++Pos;
    Out = ArmAsmValue::makeArithmetic(static_cast<unsigned char>(Ch));
    return true;
  }

  bool parseNumericLiteral(ArmAsmValue &Out) {
    size_t Start = Pos;
    // &<hex>
    if (Input[Pos] == '&') {
      ++Pos;
      size_t NumStart = Pos;
      while (Pos < Input.size() && isHexDigit(Input[Pos]))
        ++Pos;
      if (Pos == NumStart)
        return setError(2173, "invalid hexadecimal literal", Start);
      uint64_t Val = 0;
      if (Input.slice(NumStart, Pos).getAsInteger(16, Val))
        return setError(2209, "integer literal out of range", Start);
      Out = ArmAsmValue::makeArithmetic(static_cast<int64_t>(Val));
      return true;
    }

    // 0x<hex> / 0X<hex>
    if (Input[Pos] == '0' && Pos + 1 < Input.size() &&
        (Input[Pos + 1] == 'x' || Input[Pos + 1] == 'X')) {
      Pos += 2;
      size_t NumStart = Pos;
      while (Pos < Input.size() && isHexDigit(Input[Pos]))
        ++Pos;
      if (Pos == NumStart)
        return setError(2173, "invalid hexadecimal literal", Start);
      uint64_t Val = 0;
      if (Input.slice(NumStart, Pos).getAsInteger(16, Val))
        return setError(2209, "integer literal out of range", Start);
      Out = ArmAsmValue::makeArithmetic(static_cast<int64_t>(Val));
      return true;
    }

    // Read leading decimal digits to check for <base>_<digits>.
    size_t DigitEnd = Pos;
    while (DigitEnd < Input.size() && isDigit(Input[DigitEnd]))
      ++DigitEnd;

    if (DigitEnd < Input.size() && Input[DigitEnd] == '_') {
      if (DigitEnd != Start + 1 || Input[Start] < '2' || Input[Start] > '9') {
        Pos = DigitEnd + 1;
        while (Pos < Input.size() &&
               isAlnum(static_cast<unsigned char>(Input[Pos])))
          ++Pos;
        return setError(2173, "syntax error in expression", Start);
      }
      unsigned Radix = Input[Start] - '0';
      Pos = DigitEnd + 1;
      size_t NumStart = Pos;
      while (Pos < Input.size() &&
             isAlnum(static_cast<unsigned char>(Input[Pos])))
        ++Pos;
      if (Pos == NumStart)
        return setError(2173, "syntax error in expression", Start);
      uint64_t Val = 0;
      if (Input.slice(NumStart, Pos).getAsInteger(Radix, Val))
        return setError(2173, "syntax error in expression", Start);
      Out = ArmAsmValue::makeArithmetic(static_cast<int64_t>(Val));
      return true;
    }

    // Reject 0b... binary prefix (matching MS armasm/armasm64).
    if (DigitEnd < Input.size() &&
        isAlpha(static_cast<unsigned char>(Input[DigitEnd]))) {
      return setError(2173, "syntax error in expression", Start);
    }

    // Decimal integer (leading zeros such as 010 are decimal 10!).
    Pos = DigitEnd;
    uint64_t Val = 0;
    if (Input.slice(Start, Pos).getAsInteger(10, Val))
      return setError(2209, "integer literal out of range", Start);
    Out = ArmAsmValue::makeArithmetic(static_cast<int64_t>(Val));
    return true;
  }

  bool parsePrimary(ArmAsmValue &Out) {
    DepthGuard DG(Depth);
    if (Depth > MaxExprDepth)
      return setError(2173, "expression nesting depth exceeded");
    skipSpaces();
    if (Pos >= Input.size() || Input[Pos] == ';')
      return setError(2173, "syntax error in expression");

    char C = Input[Pos];
    if (C == '(') {
      ++Pos;
      if (!parseLogical(Out))
        return false;
      skipSpaces();
      if (Pos >= Input.size() || Input[Pos] != ')')
        return setError(2173, "missing ')' in expression");
      ++Pos;
      return true;
    }

    if (C == '{')
      return parseBuiltin(Out);

    if (C == '"')
      return parseStringLiteral(Out);

    if (C == '\'')
      return parseCharLiteral(Out);

    if (C == '.' &&
        (Pos + 1 >= Input.size() || !isIdentContinue(Input[Pos + 1]))) {
      // '.' is a synonym for {PC}.
      size_t Start = Pos++;
      if (Ctx.LookupPC) {
        if (auto V = Ctx.LookupPC()) {
          Out = *V;
          return true;
        }
      }
      return setError(2173, "cannot resolve '.' in this context", Start);
    }

    // Numeric local label reference: %[F|B][T|A]<digits>[rout]
    if (C == '%' && Pos + 1 < Input.size()) {
      char Next = Input[Pos + 1];
      if (Next == 'F' || Next == 'f' || Next == 'B' || Next == 'b' ||
          isDigit(Next)) {
        size_t Start = Pos++;
        while (Pos < Input.size() &&
               (isAlnum(static_cast<unsigned char>(Input[Pos])) ||
                Input[Pos] == '_'))
          ++Pos;
        StringRef Ref = Input.slice(Start, Pos);
        if (Ctx.LookupLocalLabel) {
          if (auto V = Ctx.LookupLocalLabel(Ref)) {
            Out = *V;
            return true;
          }
        }
        return setError(2023, "undefined local label '" + Ref.str() + "'",
                        Start);
      }
    }

    if (isDigit(C) ||
        (C == '&' && Pos + 1 < Input.size() && isHexDigit(Input[Pos + 1])))
      return parseNumericLiteral(Out);

    // Identifier or |bar-quoted identifier|
    size_t IdentPos = Pos;
    StringRef Name;
    bool WasBarQuoted = false;
    if (parseIdentifierOrBar(Name, WasBarQuoted)) {
      if (!WasBarQuoted && Ctx.Vars) {
        if (auto V = Ctx.Vars->lookupVar(Name)) {
          Out = *V;
          return true;
        }
      }
      if (Ctx.LookupSymbol) {
        if (auto V = Ctx.LookupSymbol(Name)) {
          Out = *V;
          return true;
        }
      }
      if (Ctx.AllowSymbolic && Ctx.MCCtx) {
        MCSymbol *Sym = Ctx.MCCtx->getOrCreateSymbol(Name);
        Out = ArmAsmValue::makeSymbolic(
            MCSymbolRefExpr::create(Sym, *Ctx.MCCtx));
        return true;
      }
      return setError(2023, "undefined symbol: " + Name.str(), IdentPos);
    }

    return setError(2173, "syntax error in expression");
  }

  bool parseUnary(ArmAsmValue &Out) {
    DepthGuard DG(Depth);
    if (Depth > MaxExprDepth)
      return setError(2173, "expression nesting depth exceeded");
    skipSpaces();
    if (Pos >= Input.size() || Input[Pos] == ';')
      return setError(2173, "syntax error in expression");

    size_t OpPos = Pos;
    char C = Input[Pos];

    if (C == '+') {
      ++Pos;
      if (!parseUnary(Out))
        return false;
      if (!Out.isArithmetic() && !Out.isSymbolic())
        return setError(2007, "wrong operand type for unary '+'", OpPos);
      return true;
    }

    if (C == '-') {
      ++Pos;
      if (!parseUnary(Out))
        return false;
      if (Out.isArithmetic()) {
        Out = ArmAsmValue::makeArithmetic(
            static_cast<int64_t>(-static_cast<uint64_t>(Out.getArithmetic())));
        return true;
      }
      if (Out.isSymbolic() && Ctx.MCCtx) {
        Out = ArmAsmValue::makeSymbolic(
            MCUnaryExpr::createMinus(Out.getExpr(), *Ctx.MCCtx));
        return true;
      }
      return setError(2007, "wrong operand type for unary '-'", OpPos);
    }

    if (C == '~') {
      ++Pos;
      if (!parseUnary(Out))
        return false;
      if (!Out.isArithmetic())
        return setError(2007, "wrong operand type for '~'", OpPos);
      Out = ArmAsmValue::makeArithmetic(~Out.getArithmetic());
      return true;
    }

    if (C == '!') {
      ++Pos;
      if (!parseUnary(Out))
        return false;
      if (!Out.isLogical())
        return setError(2007, "wrong operand type for '!'", OpPos);
      Out = ArmAsmValue::makeLogical(!Out.getLogical());
      return true;
    }

    if (C == '?') {
      ++Pos;
      skipSpaces();
      StringRef SymName;
      bool WasBar = false;
      if (!parseIdentifierOrBar(SymName, WasBar))
        return setError(2173, "symbol expected after '?'", OpPos);
      if (Ctx.LookupSymbolSize) {
        if (auto Sz = Ctx.LookupSymbolSize(SymName)) {
          Out = ArmAsmValue::makeArithmetic(*Sz);
          return true;
        }
      }
      return setError(2007, "wrong operand type for ?", OpPos);
    }

    if (C == ':') {
      StringRef RawOp;
      if (!consumeKeywordOp(RawOp, OpPos))
        return setError(2173, "syntax error in expression", OpPos);
      std::string OpUpper = RawOp.upper();
      StringRef Op(OpUpper);

      if (Op == ":NOT:") {
        if (!parseUnary(Out))
          return false;
        if (!Out.isArithmetic())
          return setError(2007, "wrong operand type for :NOT:", OpPos);
        Out = ArmAsmValue::makeArithmetic(~Out.getArithmetic());
        return true;
      }

      if (Op == ":LNOT:") {
        if (!parseUnary(Out))
          return false;
        if (!Out.isLogical())
          return setError(2007, "wrong operand type for :LNOT:", OpPos);
        Out = ArmAsmValue::makeLogical(!Out.getLogical());
        return true;
      }

      if (Op == ":DEF:") {
        skipSpaces();
        if (Pos < Input.size() && Input[Pos] == '{') {
          size_t End = Input.find('}', Pos + 1);
          if (End == StringRef::npos)
            return setError(2173, "unterminated built-in variable", Pos);
          StringRef RawName = Input.slice(Pos + 1, End).trim();
          Pos = End + 1;
          Out = ArmAsmValue::makeLogical(isKnownBuiltinName(RawName.upper()));
          return true;
        }
        StringRef SymName;
        bool WasBar = false;
        if (!parseIdentifierOrBar(SymName, WasBar))
          return setError(2173, "symbol expected after :DEF:", OpPos);
        bool Defined = (!WasBar && Ctx.Vars && Ctx.Vars->isDefined(SymName)) ||
                       (Ctx.IsDefined && Ctx.IsDefined(SymName));
        Out = ArmAsmValue::makeLogical(Defined);
        return true;
      }

      if (Op == ":LEN:") {
        if (!parseUnary(Out))
          return false;
        if (!Out.isString())
          return setError(2007, "wrong operand type for :LEN:", OpPos);
        Out = ArmAsmValue::makeArithmetic(
            static_cast<int64_t>(Out.getString().size()));
        return true;
      }

      if (Op == ":CHR:") {
        if (!parseUnary(Out))
          return false;
        if (!Out.isArithmetic())
          return setError(2007, "wrong operand type for :CHR:", OpPos);
        int64_t Code = Out.getArithmetic();
        if (Code < -128 || Code > 255) {
          if (Ctx.EmitWarning)
            Ctx.EmitWarning(4001,
                            ":CHR: operator: truncation applied to a char");
        }
        char Ch = static_cast<char>(static_cast<uint8_t>(Code & 0xFF));
        Out = ArmAsmValue::makeString(StringRef(&Ch, 1));
        return true;
      }

      if (Op == ":STR:") {
        if (!parseUnary(Out))
          return false;
        if (Out.isLogical()) {
          Out = ArmAsmValue::makeString(Out.getLogical() ? "T" : "F");
          return true;
        }
        if (Out.isArithmetic()) {
          int64_t V = Out.getArithmetic();
          // Real MS armasm64 rejects values outside 32-bit signed/unsigned
          // range in :STR: with A2209.
          if (V < std::numeric_limits<int32_t>::min() ||
              V > static_cast<int64_t>(std::numeric_limits<uint32_t>::max())) {
            return setError(2209,
                            "Immediate value " + std::to_string(V) +
                                " out of range",
                            OpPos);
          }
          Out = ArmAsmValue::makeString(
              formatv("{0:X-8}", static_cast<uint32_t>(V)).str());
          return true;
        }
        return setError(2007, "wrong operand type for :STR:", OpPos);
      }

      if (Op == ":BASE:") {
        if (!parseUnary(Out))
          return false;
        if (!Out.isRegisterRelative())
          return setError(2007, "wrong operand type for :BASE:", OpPos);
        if (Out.getBaseRegNum() >= 0) {
          Out = ArmAsmValue::makeArithmetic(Out.getBaseRegNum());
          return true;
        }
        if (auto RegNum =
                lookupArmAsmBuiltinRegConst(Out.getBaseRegister(), Ctx.Is64Bit)) {
          Out = ArmAsmValue::makeArithmetic(*RegNum);
          return true;
        }
        return setError(2007, "wrong operand type for :BASE:", OpPos);
      }

      if (Op == ":INDEX:") {
        if (!parseUnary(Out))
          return false;
        if (!Out.isRegisterRelative())
          return setError(2007, "wrong operand type for :INDEX:", OpPos);
        Out = ArmAsmValue::makeArithmetic(Out.getOffset());
        return true;
      }

      if (Op == ":RCONST:") {
        skipSpaces();
        StringRef RegName;
        bool WasBar = false;
        if (!parseIdentifierOrBar(RegName, WasBar))
          return setError(2005, "ARM register expected: :RCONST:", OpPos);
        if (Ctx.LookupRegConst) {
          if (auto Num = Ctx.LookupRegConst(RegName)) {
            Out = ArmAsmValue::makeArithmetic(*Num);
            return true;
          }
        }
        if (auto Num = lookupArmAsmBuiltinRegConst(RegName, Ctx.Is64Bit)) {
          Out = ArmAsmValue::makeArithmetic(*Num);
          return true;
        }
        return setError(2005, "ARM register expected: :RCONST:", OpPos);
      }

      // Explicitly reject RVCT-only operators (e.g. :LOWERCASE:, :UPPERCASE:,
      // :REVERSE_CC:, :CC_ENCODING:) matching real MS armasm/armasm64 A2173.
      return setError(2173, "syntax error in expression", OpPos);
    }

    return parsePrimary(Out);
  }

  // Level 1: *, /, :MOD:, %
  bool parseMultiplicative(ArmAsmValue &Out) {
    if (!parseUnary(Out))
      return false;

    while (true) {
      skipSpaces();
      if (Pos >= Input.size() || Input[Pos] == ';')
        break;

      enum class MulOp { None, Mul, Div, Mod };
      MulOp Op = MulOp::None;
      size_t OpPos = Pos;

      if (Input[Pos] == '*') {
        Op = MulOp::Mul;
        ++Pos;
      } else if (Input[Pos] == '/' &&
                 (Pos + 1 >= Input.size() || Input[Pos + 1] != '=')) {
        Op = MulOp::Div;
        ++Pos;
      } else if (Input[Pos] == '%') {
        Op = MulOp::Mod;
        ++Pos;
      } else if (Input[Pos] == ':') {
        StringRef Kw;
        if (peekKeywordOp(Kw) && Kw.equals_insensitive(":MOD:")) {
          consumeKeywordOp(Kw, OpPos);
          Op = MulOp::Mod;
        }
      }

      if (Op == MulOp::None)
        break;

      ArmAsmValue RHS;
      if (!parseUnary(RHS))
        return false;

      if (!Out.isArithmetic() || !RHS.isArithmetic()) {
        if (Ctx.MCCtx &&
            (Out.isSymbolic() || Out.isArithmetic()) &&
            (RHS.isSymbolic() || RHS.isArithmetic())) {
          const MCExpr *LE =
              Out.isSymbolic()
                  ? Out.getExpr()
                  : MCConstantExpr::create(Out.getArithmetic(), *Ctx.MCCtx);
          const MCExpr *RE =
              RHS.isSymbolic()
                  ? RHS.getExpr()
                  : MCConstantExpr::create(RHS.getArithmetic(), *Ctx.MCCtx);
          MCBinaryExpr::Opcode BinOp =
              Op == MulOp::Mul
                  ? MCBinaryExpr::Mul
                  : (Op == MulOp::Div ? MCBinaryExpr::Div : MCBinaryExpr::Mod);
          Out = ArmAsmValue::makeSymbolic(
              MCBinaryExpr::create(BinOp, LE, RE, *Ctx.MCCtx));
          continue;
        }
        return setError(2007, "wrong operand type for multiplicative operator",
                        OpPos);
      }

      int64_t L = Out.getArithmetic();
      int64_t R = RHS.getArithmetic();
      if (Op == MulOp::Mul) {
        Out = ArmAsmValue::makeArithmetic(
            static_cast<int64_t>(static_cast<uint64_t>(L) *
                                 static_cast<uint64_t>(R)));
      } else if (Op == MulOp::Div) {
        if (R == 0)
          return setError(2107, "division by zero", OpPos);
        if (L == std::numeric_limits<int64_t>::min() && R == -1)
          return setError(2209, "arithmetic overflow in division", OpPos);
        Out = ArmAsmValue::makeArithmetic(L / R);
      } else {
        if (R == 0)
          return setError(2107, "division by zero", OpPos);
        if (L == std::numeric_limits<int64_t>::min() && R == -1)
          Out = ArmAsmValue::makeArithmetic(0);
        else
          Out = ArmAsmValue::makeArithmetic(L % R);
      }
    }
    return true;
  }

  // Level 2: :SHL:, <<, :SHR:, >>, :ROL:, :ROR:, :CC:, :LEFT:, :RIGHT:
  bool parseShiftAndString(ArmAsmValue &Out) {
    if (!parseMultiplicative(Out))
      return false;

    while (true) {
      skipSpaces();
      if (Pos >= Input.size() || Input[Pos] == ';')
        break;

      enum class OpKind { None, Shl, Shr, Rol, Ror, CC, Left, Right };
      OpKind Op = OpKind::None;
      size_t OpPos = Pos;

      if (Pos + 1 < Input.size() && Input[Pos] == '<' && Input[Pos + 1] == '<') {
        Op = OpKind::Shl;
        Pos += 2;
      } else if (Pos + 1 < Input.size() && Input[Pos] == '>' &&
                 Input[Pos + 1] == '>') {
        Op = OpKind::Shr;
        Pos += 2;
      } else if (Input[Pos] == ':') {
        StringRef Kw;
        if (peekKeywordOp(Kw)) {
          std::string U = Kw.upper();
          if (U == ":SHL:")
            Op = OpKind::Shl;
          else if (U == ":SHR:")
            Op = OpKind::Shr;
          else if (U == ":ROL:")
            Op = OpKind::Rol;
          else if (U == ":ROR:")
            Op = OpKind::Ror;
          else if (U == ":CC:")
            Op = OpKind::CC;
          else if (U == ":LEFT:")
            Op = OpKind::Left;
          else if (U == ":RIGHT:")
            Op = OpKind::Right;
          if (Op != OpKind::None)
            consumeKeywordOp(Kw, OpPos);
        }
      }

      if (Op == OpKind::None)
        break;

      ArmAsmValue RHS;
      if (!parseMultiplicative(RHS))
        return false;

      switch (Op) {
      case OpKind::Shl:
      case OpKind::Shr: {
        if (!Out.isArithmetic() || !RHS.isArithmetic()) {
          if (Ctx.MCCtx &&
              (Out.isSymbolic() || Out.isArithmetic()) &&
              (RHS.isSymbolic() || RHS.isArithmetic())) {
            const MCExpr *LE =
                Out.isSymbolic()
                    ? Out.getExpr()
                    : MCConstantExpr::create(Out.getArithmetic(), *Ctx.MCCtx);
            const MCExpr *RE =
                RHS.isSymbolic()
                    ? RHS.getExpr()
                    : MCConstantExpr::create(RHS.getArithmetic(), *Ctx.MCCtx);
            MCBinaryExpr::Opcode BinOp =
                Op == OpKind::Shl ? MCBinaryExpr::Shl : MCBinaryExpr::LShr;
            Out = ArmAsmValue::makeSymbolic(
                MCBinaryExpr::create(BinOp, LE, RE, *Ctx.MCCtx));
            break;
          }
          return setError(2007, "wrong operand type for shift operator", OpPos);
        }
        uint64_t L = static_cast<uint64_t>(Out.getArithmetic());
        int64_t Shift = RHS.getArithmetic();
        uint64_t Res = 0;
        if (Shift < 0 || Shift >= 64)
          Res = 0;
        else if (Op == OpKind::Shl)
          Res = L << static_cast<unsigned>(Shift);
        else
          Res = L >> static_cast<unsigned>(Shift);
        Out = ArmAsmValue::makeArithmetic(static_cast<int64_t>(Res));
        break;
      }
      case OpKind::Rol:
      case OpKind::Ror: {
        if (!Out.isArithmetic() || !RHS.isArithmetic())
          return setError(2007, "wrong operand type for rotate operator",
                          OpPos);
        // Verified against real MS armasm64: :ROL: and :ROR: are 32-bit.
        uint32_t L = static_cast<uint32_t>(Out.getArithmetic());
        unsigned Shift = static_cast<unsigned>(RHS.getArithmetic()) & 31u;
        uint32_t Res = L;
        if (Shift != 0) {
          if (Op == OpKind::Rol)
            Res = (L << Shift) | (L >> (32u - Shift));
          else
            Res = (L >> Shift) | (L << (32u - Shift));
        }
        Out = ArmAsmValue::makeArithmetic(static_cast<int64_t>(Res));
        break;
      }
      case OpKind::CC: {
        if (!Out.isString() || !RHS.isString())
          return setError(2007, "wrong operand type for :CC:", OpPos);
        std::string Combined = Out.getString().str();
        Combined.append(RHS.getString().data(), RHS.getString().size());
        Out = ArmAsmValue::makeString(Combined);
        break;
      }
      case OpKind::Left: {
        if (!Out.isString() || !RHS.isArithmetic())
          return setError(2007, "wrong operand type for :LEFT:", OpPos);
        int64_t Count = RHS.getArithmetic();
        if (Count < 0)
          return setError(2209, "negative length for :LEFT:", OpPos);
        size_t N = std::min<size_t>(static_cast<size_t>(Count),
                                    Out.getString().size());
        Out = ArmAsmValue::makeString(Out.getString().take_front(N));
        break;
      }
      case OpKind::Right: {
        if (!Out.isString() || !RHS.isArithmetic())
          return setError(2007, "wrong operand type for :RIGHT:", OpPos);
        int64_t Count = RHS.getArithmetic();
        if (Count < 0)
          return setError(2209, "negative length for :RIGHT:", OpPos);
        size_t N = std::min<size_t>(static_cast<size_t>(Count),
                                    Out.getString().size());
        Out = ArmAsmValue::makeString(Out.getString().take_back(N));
        break;
      }
      case OpKind::None:
        break;
      }
    }
    return true;
  }

  // Level 3: +, -, :AND:, &, :OR:, |, :EOR:, ^
  // Verified live on MS armasm64: all share the same precedence level,
  // evaluated strictly left-to-right.
  bool parseAdditiveAndBitwise(ArmAsmValue &Out) {
    if (!parseShiftAndString(Out))
      return false;

    while (true) {
      skipSpaces();
      if (Pos >= Input.size() || Input[Pos] == ';')
        break;

      enum class OpKind { None, Add, Sub, And, Or, Eor };
      OpKind Op = OpKind::None;
      size_t OpPos = Pos;

      if (Input[Pos] == '+') {
        Op = OpKind::Add;
        ++Pos;
      } else if (Input[Pos] == '-') {
        Op = OpKind::Sub;
        ++Pos;
      } else if (Input[Pos] == '&' &&
                 (Pos + 1 >= Input.size() ||
                  (Input[Pos + 1] != '&' && !isHexDigit(Input[Pos + 1])))) {
        Op = OpKind::And;
        ++Pos;
      } else if (Input[Pos] == '|' &&
                 (Pos + 1 >= Input.size() || Input[Pos + 1] != '|')) {
        // Only treat '|' as bitwise OR if there is no closing '|' on the line
        // (matching real MS armasm64 bar-quoting behavior).
        if (Input.find('|', Pos + 1) == StringRef::npos) {
          Op = OpKind::Or;
          ++Pos;
        }
      } else if (Input[Pos] == '^') {
        Op = OpKind::Eor;
        ++Pos;
      } else if (Input[Pos] == ':') {
        StringRef Kw;
        if (peekKeywordOp(Kw)) {
          std::string U = Kw.upper();
          if (U == ":AND:")
            Op = OpKind::And;
          else if (U == ":OR:")
            Op = OpKind::Or;
          else if (U == ":EOR:")
            Op = OpKind::Eor;
          if (Op != OpKind::None)
            consumeKeywordOp(Kw, OpPos);
        }
      }

      if (Op == OpKind::None)
        break;

      ArmAsmValue RHS;
      if (!parseShiftAndString(RHS))
        return false;

      if (Op == OpKind::Add) {
        if (Out.isArithmetic() && RHS.isArithmetic()) {
          Out = ArmAsmValue::makeArithmetic(
              static_cast<int64_t>(static_cast<uint64_t>(Out.getArithmetic()) +
                                   static_cast<uint64_t>(RHS.getArithmetic())));
        } else if (Out.isRegisterRelative() && RHS.isArithmetic()) {
          Out = ArmAsmValue::makeRegisterRelative(
              Out.getBaseRegister(), Out.getOffset() + RHS.getArithmetic(),
              Out.getBaseRegNum());
        } else if (Out.isArithmetic() && RHS.isRegisterRelative()) {
          Out = ArmAsmValue::makeRegisterRelative(
              RHS.getBaseRegister(), Out.getArithmetic() + RHS.getOffset(),
              RHS.getBaseRegNum());
        } else if (Ctx.MCCtx &&
                   ((Out.isSymbolic() && RHS.isArithmetic()) ||
                    (Out.isArithmetic() && RHS.isSymbolic()) ||
                    (Out.isSymbolic() && RHS.isSymbolic()))) {
          const MCExpr *LE =
              Out.isSymbolic()
                  ? Out.getExpr()
                  : MCConstantExpr::create(Out.getArithmetic(), *Ctx.MCCtx);
          const MCExpr *RE =
              RHS.isSymbolic()
                  ? RHS.getExpr()
                  : MCConstantExpr::create(RHS.getArithmetic(), *Ctx.MCCtx);
          Out = ArmAsmValue::makeSymbolic(
              MCBinaryExpr::createAdd(LE, RE, *Ctx.MCCtx));
        } else {
          return setError(2007, "wrong operand type for '+'", OpPos);
        }
      } else if (Op == OpKind::Sub) {
        if (Out.isArithmetic() && RHS.isArithmetic()) {
          Out = ArmAsmValue::makeArithmetic(
              static_cast<int64_t>(static_cast<uint64_t>(Out.getArithmetic()) -
                                   static_cast<uint64_t>(RHS.getArithmetic())));
        } else if (Out.isRegisterRelative() && RHS.isArithmetic()) {
          Out = ArmAsmValue::makeRegisterRelative(
              Out.getBaseRegister(), Out.getOffset() - RHS.getArithmetic(),
              Out.getBaseRegNum());
        } else if (Out.isRegisterRelative() && RHS.isRegisterRelative() &&
                   Out.getBaseRegister().equals_insensitive(
                       RHS.getBaseRegister())) {
          Out = ArmAsmValue::makeArithmetic(Out.getOffset() - RHS.getOffset());
        } else if (Ctx.MCCtx &&
                   ((Out.isSymbolic() && RHS.isArithmetic()) ||
                    (Out.isArithmetic() && RHS.isSymbolic()) ||
                    (Out.isSymbolic() && RHS.isSymbolic()))) {
          const MCExpr *LE =
              Out.isSymbolic()
                  ? Out.getExpr()
                  : MCConstantExpr::create(Out.getArithmetic(), *Ctx.MCCtx);
          const MCExpr *RE =
              RHS.isSymbolic()
                  ? RHS.getExpr()
                  : MCConstantExpr::create(RHS.getArithmetic(), *Ctx.MCCtx);
          Out = ArmAsmValue::makeSymbolic(
              MCBinaryExpr::createSub(LE, RE, *Ctx.MCCtx));
        } else {
          return setError(2007, "wrong operand type for '-'", OpPos);
        }
      } else {
        if (!Out.isArithmetic() || !RHS.isArithmetic()) {
          if (Ctx.MCCtx &&
              (Out.isSymbolic() || Out.isArithmetic()) &&
              (RHS.isSymbolic() || RHS.isArithmetic())) {
            const MCExpr *LE =
                Out.isSymbolic()
                    ? Out.getExpr()
                    : MCConstantExpr::create(Out.getArithmetic(), *Ctx.MCCtx);
            const MCExpr *RE =
                RHS.isSymbolic()
                    ? RHS.getExpr()
                    : MCConstantExpr::create(RHS.getArithmetic(), *Ctx.MCCtx);
            MCBinaryExpr::Opcode BinOp =
                Op == OpKind::And
                    ? MCBinaryExpr::And
                    : (Op == OpKind::Or ? MCBinaryExpr::Or : MCBinaryExpr::Xor);
            Out = ArmAsmValue::makeSymbolic(
                MCBinaryExpr::create(BinOp, LE, RE, *Ctx.MCCtx));
            continue;
          }
          return setError(2007, "wrong operand type for bitwise operator",
                          OpPos);
        }
        uint64_t L = static_cast<uint64_t>(Out.getArithmetic());
        uint64_t R = static_cast<uint64_t>(RHS.getArithmetic());
        if (Op == OpKind::And)
          Out = ArmAsmValue::makeArithmetic(static_cast<int64_t>(L & R));
        else if (Op == OpKind::Or)
          Out = ArmAsmValue::makeArithmetic(static_cast<int64_t>(L | R));
        else
          Out = ArmAsmValue::makeArithmetic(static_cast<int64_t>(L ^ R));
      }
    }
    return true;
  }

  // Level 4: =, ==, !=, /=, <>, <, <=, >, >=
  bool parseRelational(ArmAsmValue &Out) {
    if (!parseAdditiveAndBitwise(Out))
      return false;

    while (true) {
      skipSpaces();
      if (Pos >= Input.size() || Input[Pos] == ';')
        break;

      enum class RelOp { None, Eq, Ne, Lt, Le, Gt, Ge };
      RelOp Op = RelOp::None;
      size_t OpPos = Pos;

      if (Pos + 1 < Input.size() && Input[Pos] == '=' && Input[Pos + 1] == '=') {
        Op = RelOp::Eq;
        Pos += 2;
      } else if (Input[Pos] == '=') {
        Op = RelOp::Eq;
        ++Pos;
      } else if (Pos + 1 < Input.size() &&
                 ((Input[Pos] == '!' && Input[Pos + 1] == '=') ||
                  (Input[Pos] == '/' && Input[Pos + 1] == '=') ||
                  (Input[Pos] == '<' && Input[Pos + 1] == '>'))) {
        Op = RelOp::Ne;
        Pos += 2;
      } else if (Pos + 1 < Input.size() && Input[Pos] == '<' &&
                 Input[Pos + 1] == '=') {
        Op = RelOp::Le;
        Pos += 2;
      } else if (Pos + 1 < Input.size() && Input[Pos] == '>' &&
                 Input[Pos + 1] == '=') {
        Op = RelOp::Ge;
        Pos += 2;
      } else if (Input[Pos] == '<' &&
                 (Pos + 1 >= Input.size() || Input[Pos + 1] != '<')) {
        Op = RelOp::Lt;
        ++Pos;
      } else if (Input[Pos] == '>' &&
                 (Pos + 1 >= Input.size() || Input[Pos + 1] != '>')) {
        Op = RelOp::Gt;
        ++Pos;
      }

      if (Op == RelOp::None)
        break;

      ArmAsmValue RHS;
      if (!parseAdditiveAndBitwise(RHS))
        return false;

      bool Res = false;
      if (Out.isArithmetic() && RHS.isArithmetic()) {
        uint64_t L = static_cast<uint64_t>(Out.getArithmetic());
        uint64_t R = static_cast<uint64_t>(RHS.getArithmetic());
        switch (Op) {
        case RelOp::Eq: Res = (L == R); break;
        case RelOp::Ne: Res = (L != R); break;
        case RelOp::Lt: Res = (L < R); break;
        case RelOp::Le: Res = (L <= R); break;
        case RelOp::Gt: Res = (L > R); break;
        case RelOp::Ge: Res = (L >= R); break;
        case RelOp::None: break;
        }
      } else if (Out.isString() && RHS.isString()) {
        int Cmp = Out.getString().compare(RHS.getString());
        switch (Op) {
        case RelOp::Eq: Res = (Cmp == 0); break;
        case RelOp::Ne: Res = (Cmp != 0); break;
        case RelOp::Lt: Res = (Cmp < 0); break;
        case RelOp::Le: Res = (Cmp <= 0); break;
        case RelOp::Gt: Res = (Cmp > 0); break;
        case RelOp::Ge: Res = (Cmp >= 0); break;
        case RelOp::None: break;
        }
      } else if (Out.isLogical() && RHS.isLogical() && Op == RelOp::Eq) {
        Res = (Out.getLogical() == RHS.getLogical());
      } else {
        return setError(2007, "wrong operand type for relational operator",
                        OpPos);
      }
      Out = ArmAsmValue::makeLogical(Res);
    }
    return true;
  }

  // Level 5: :LAND:, &&, :LOR:, ||, :LEOR:
  // Verified live on MS armasm64: all share the same precedence level,
  // evaluated left-to-right, and strictly require Logical operands.
  bool parseLogical(ArmAsmValue &Out) {
    if (!parseRelational(Out))
      return false;

    while (true) {
      skipSpaces();
      if (Pos >= Input.size() || Input[Pos] == ';')
        break;

      enum class LogOp { None, And, Or, Eor };
      LogOp Op = LogOp::None;
      size_t OpPos = Pos;
      std::string OpName;

      if (Pos + 1 < Input.size() && Input[Pos] == '&' && Input[Pos + 1] == '&') {
        Op = LogOp::And;
        OpName = "&&";
        Pos += 2;
      } else if (Pos + 1 < Input.size() && Input[Pos] == '|' &&
                 Input[Pos + 1] == '|') {
        Op = LogOp::Or;
        OpName = "||";
        Pos += 2;
      } else if (Input[Pos] == ':') {
        StringRef Kw;
        if (peekKeywordOp(Kw)) {
          std::string U = Kw.upper();
          if (U == ":LAND:") {
            Op = LogOp::And;
            OpName = ":LAND:";
          } else if (U == ":LOR:") {
            Op = LogOp::Or;
            OpName = ":LOR:";
          } else if (U == ":LEOR:") {
            Op = LogOp::Eor;
            OpName = ":LEOR:";
          }
          if (Op != LogOp::None)
            consumeKeywordOp(Kw, OpPos);
        }
      }

      if (Op == LogOp::None)
        break;

      ArmAsmValue RHS;
      if (!parseRelational(RHS))
        return false;

      if (!Out.isLogical() || !RHS.isLogical())
        return setError(2007, "wrong operand type for " + OpName, OpPos);

      bool L = Out.getLogical();
      bool R = RHS.getLogical();
      bool Res = false;
      if (Op == LogOp::And)
        Res = L && R;
      else if (Op == LogOp::Or)
        Res = L || R;
      else
        Res = (L != R);
      Out = ArmAsmValue::makeLogical(Res);
    }
    return true;
  }

public:
  ArmAsmExprParser(StringRef Input, const ArmAsmExprContext &Ctx,
                   ArmAsmDiag &Diag)
      : Input(Input), Ctx(Ctx), Diag(Diag) {}

  bool parse(ArmAsmValue &Out, size_t *ConsumedLen) {
    if (!parseLogical(Out))
      return false;
    if (ConsumedLen) {
      *ConsumedLen = Pos;
      return true;
    }
    if (!atEnd())
      return setError(2173, "syntax error in expression");
    return true;
  }
};

} // namespace

bool llvm::evaluateArmAsmExpr(StringRef Input, const ArmAsmExprContext &Ctx,
                              ArmAsmValue &Result, ArmAsmDiag &Diag,
                              size_t *ConsumedLen) {
  Diag = {};
  ArmAsmExprParser Parser(Input, Ctx, Diag);
  return Parser.parse(Result, ConsumedLen);
}
