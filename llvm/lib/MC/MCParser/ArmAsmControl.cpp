//===- ArmAsmControl.cpp - ARMASM Two-Pass Control & Macro Engine ---------===//
//
// Part of the LLVM Project, under the Apache License v2.0 with LLVM Exceptions.
// See https://llvm.org/LICENSE.txt for license information.
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
//
//===----------------------------------------------------------------------===//

#include "ArmAsmControl.h"
#include "ArmAsmExpr.h"
#include "ArmAsmParserImpl.h"
#include "llvm/ADT/StringExtras.h"
#include "llvm/Support/MemoryBuffer.h"
#include "llvm/Support/SourceMgr.h"

using namespace llvm;

namespace {

enum class BarQuoteStatus { Ok, Unterminated, Empty };

/// Split a comment-stripped ARMASM line into column-0 label, opcode, and args.
void splitLineFields(StringRef Code, StringRef &Label, StringRef &Op,
                     StringRef &Args, BarQuoteStatus &BarStatus) {
  Label = "";
  Op = "";
  Args = "";
  BarStatus = BarQuoteStatus::Ok;

  StringRef Rest = Code;
  if (!Code.empty() && Code[0] != ' ' && Code[0] != '\t') {
    if (Code[0] == '|') {
      size_t EndBar = Code.find('|', 1);
      if (EndBar == StringRef::npos) {
        BarStatus = BarQuoteStatus::Unterminated;
        return;
      }
      if (EndBar == 1) {
        BarStatus = BarQuoteStatus::Empty;
        return;
      }
      Label = Code.slice(0, EndBar + 1);
      Rest = Code.substr(EndBar + 1);
    } else {
      size_t Space = Code.find_first_of(" \t");
      if (Space == StringRef::npos) {
        Label = Code;
        Rest = "";
      } else {
        Label = Code.slice(0, Space);
        Rest = Code.substr(Space);
      }
    }
    if (Label.ends_with(':') && !Label.starts_with('|'))
      Label = Label.drop_back();
  }

  Rest = Rest.ltrim(" \t");
  if (Rest.empty())
    return;

  // Handle '[' shorthand even without trailing space (e.g. "[cond").
  if (Rest[0] == '[') {
    Op = "[";
    Args = Rest.drop_front().trim();
    return;
  }

  size_t OpEnd = Rest.find_first_of(" \t");
  if (OpEnd == StringRef::npos) {
    Op = Rest;
    Args = "";
  } else {
    Op = Rest.slice(0, OpEnd);
    Args = Rest.substr(OpEnd).trim();
  }
}

/// Parse `#line <num> ["filename"]` or `# <num> "filename"` (column 0 only,
/// so indented anonymous FIELD shorthand `    # 4` is never misparsed).
bool parseHashLineDirective(StringRef RawLine, unsigned &NewLineNo,
                            std::optional<std::string> &NewFilename) {
  if (!RawLine.starts_with('#'))
    return false;

  StringRef Rest = RawLine.drop_front().ltrim(" \t");
  bool HasLineKeyword = false;
  if (Rest.starts_with("line") &&
      (Rest.size() == 4 || Rest[4] == ' ' || Rest[4] == '\t')) {
    HasLineKeyword = true;
    Rest = Rest.drop_front(4).ltrim(" \t");
  }

  size_t NumEnd = 0;
  while (NumEnd < Rest.size() &&
         isDigit(static_cast<unsigned char>(Rest[NumEnd])))
    ++NumEnd;
  if (NumEnd == 0)
    return false;

  unsigned LineNum = 0;
  if (Rest.substr(0, NumEnd).getAsInteger(10, LineNum))
    return false;
  NewLineNo = LineNum;

  Rest = Rest.substr(NumEnd).ltrim(" \t");
  if (Rest.starts_with('"')) {
    std::string Unescaped;
    size_t I = 1;
    while (I < Rest.size() && Rest[I] != '"') {
      if (Rest[I] == '\\' && I + 1 < Rest.size()) {
        ++I;
        Unescaped.push_back(Rest[I++]);
      } else {
        Unescaped.push_back(Rest[I++]);
      }
    }
    NewFilename = std::move(Unescaped);
  }
  if (!HasLineKeyword && !NewFilename)
    return false;
  return true;
}

bool isIfOp(StringRef Op) { return Op.equals_insensitive("IF") || Op == "["; }
bool isElifOp(StringRef Op) { return Op.equals_insensitive("ELIF"); }
bool isElseOp(StringRef Op) {
  return Op.equals_insensitive("ELSE") || Op == "|";
}
bool isEndifOp(StringRef Op) {
  return Op.equals_insensitive("ENDIF") || Op == "]";
}

bool evalLogicalCond(ArmAsmParserImpl &P, StringRef CondStr, bool &ResOut) {
  ArmAsmValue Val;
  ArmAsmDiag Diag;
  ArmAsmExprContext EC = P.makeExprContext(/*AllowSymbolic=*/false);
  if (!evaluateArmAsmExpr(CondStr, EC, Val, Diag)) {
    P.emitArmError(Diag.Code ? Diag.Code : 2173, Diag.Message);
    return false;
  }
  if (!Val.isLogical()) {
    P.emitArmError(2007, "expected logical expression");
    return false;
  }
  ResOut = Val.getLogical();
  return true;
}

/// Find the index of the matching WEND for a WHILE starting at WhileIdx.
std::optional<size_t> findMatchingWend(ArrayRef<ArmAsmSourceLine> Lines,
                                       size_t WhileIdx) {
  unsigned Depth = 1;
  unsigned MacroDepth = 0;
  for (size_t I = WhileIdx + 1; I < Lines.size(); ++I) {
    StringRef Code = stripArmAsmComment(Lines[I].Text);
    StringRef Lbl, Op, Args;
    BarQuoteStatus BarStatus = BarQuoteStatus::Ok;
    splitLineFields(Code, Lbl, Op, Args, BarStatus);
    if (BarStatus != BarQuoteStatus::Ok || Op.empty())
      continue;
    if (Op.equals_insensitive("MACRO")) {
      ++MacroDepth;
    } else if (Op.equals_insensitive("MEND") && MacroDepth > 0) {
      --MacroDepth;
    } else if (MacroDepth == 0) {
      if (Op.equals_insensitive("WHILE")) {
        ++Depth;
      } else if (Op.equals_insensitive("WEND")) {
        --Depth;
        if (Depth == 0)
          return I;
      }
    }
  }
  return std::nullopt;
}

} // namespace

std::vector<ArmAsmSourceLine>
ArmAsmControlEngine::splitBufferToLines(StringRef Buffer, StringRef Filename,
                                        bool OwnedBySrcMgr) {
  std::vector<ArmAsmSourceLine> Result;
  StringRef Cur = Buffer;
  std::string CurFile = Filename.str();
  unsigned CurLineNo = 0;

  while (!Cur.empty()) {
    ++CurLineNo;
    size_t NL = Cur.find('\n');
    StringRef Line = (NL == StringRef::npos) ? Cur : Cur.slice(0, NL);
    SMLoc LineLoc =
        OwnedBySrcMgr ? SMLoc::getFromPointer(Line.data()) : SMLoc();
    Cur = (NL == StringRef::npos) ? StringRef() : Cur.substr(NL + 1);
    if (Line.ends_with('\r'))
      Line = Line.drop_back();

    // Apply C-preprocessor `#line <n> ["file"]` (cl /EP output) directly to
    // logical line metadata so macros, WHILE blocks, and diagnostics all carry
    // exact virtual file/line locations.
    unsigned NewLineNo = 0;
    std::optional<std::string> NewFile;
    if (parseHashLineDirective(Line, NewLineNo, NewFile)) {
      CurLineNo = NewLineNo - 1;
      if (NewFile)
        CurFile = *NewFile;
      continue;
    }

    unsigned StartLineNo = CurLineNo;
    std::string Combined = Line.str();

    // Handle ARMASM line continuation: trailing '\' before comment/EOL.
    while (!Cur.empty()) {
      StringRef NoComment = stripArmAsmComment(Combined).rtrim(" \t");
      if (!NoComment.ends_with('\\'))
        break;
      Combined = NoComment.drop_back().str();
      ++CurLineNo;
      size_t NextNL = Cur.find('\n');
      StringRef NextLine =
          (NextNL == StringRef::npos) ? Cur : Cur.slice(0, NextNL);
      Cur = (NextNL == StringRef::npos) ? StringRef() : Cur.substr(NextNL + 1);
      if (NextLine.ends_with('\r'))
        NextLine = NextLine.drop_back();
      Combined.append(NextLine.data(), NextLine.size());
    }

    Result.push_back({std::move(Combined), CurFile, StartLineNo, LineLoc});
  }
  return Result;
}

bool ArmAsmControlEngine::executePredefines() {
  for (StringRef Predef : Parser.Opts.Predefines) {
    Parser.CurLoc.Filename = "<command-line>";
    Parser.CurLoc.LineNo = 1;
    Parser.CurLoc.RawLine = Predef.str();

    StringRef Code = stripArmAsmComment(Predef).trim();
    if (Code.empty())
      continue;

    size_t Sp1 = Code.find_first_of(" \t");
    if (Sp1 == StringRef::npos)
      return Parser.emitArmError(2075, "invalid -predefine directive: " + Predef);
    StringRef VarName = Code.slice(0, Sp1);
    StringRef Rest = Code.substr(Sp1).ltrim(" \t");
    size_t Sp2 = Rest.find_first_of(" \t");
    if (Sp2 == StringRef::npos)
      return Parser.emitArmError(2075, "invalid -predefine directive: " + Predef);
    StringRef SetOp = Rest.slice(0, Sp2);
    StringRef ExprStr = Rest.substr(Sp2).trim();

    ArmAsmValue::Kind K;
    if (SetOp.equals_insensitive("SETA"))
      K = ArmAsmValue::Kind::Arithmetic;
    else if (SetOp.equals_insensitive("SETL"))
      K = ArmAsmValue::Kind::Logical;
    else if (SetOp.equals_insensitive("SETS"))
      K = ArmAsmValue::Kind::String;
    else
      return Parser.emitArmError(
          2075, "expected SETA, SETL, or SETS in -predefine: " + Predef);

    if (!Parser.Vars.declareGlobal(VarName, K))
      return Parser.emitArmError(2026,
                                 "redefinition of variable with different type: " +
                                     VarName);

    if (handleSetDirective(VarName, SetOp, ExprStr))
      return true;
  }
  return false;
}

bool ArmAsmControlEngine::executeMainBuffer(StringRef Buffer,
                                            StringRef Filename) {
  auto Lines =
      splitBufferToLines(Buffer, Filename, /*OwnedBySrcMgr=*/true);
  bool DummyExited = false;
  return executeBlock(Lines, /*MacroParams=*/nullptr, /*IsMacroBody=*/false,
                      /*IsInclude=*/false, DummyExited);
}

bool ArmAsmControlEngine::handleMacroDefinition(
    ArrayRef<ArmAsmSourceLine> Lines, size_t &Idx) {
  if (Idx + 1 >= Lines.size())
    return Parser.emitArmError(2075, "missing macro prototype after MACRO");

  // Parse prototype line: [$label] MacroName [$p1[=def1], $p2[=def2], ...]
  ++Idx;
  Parser.CurLoc.Filename = Lines[Idx].Filename;
  Parser.CurLoc.LineNo = Lines[Idx].LineNo;
  Parser.CurLoc.RawLine = Lines[Idx].Text;

  StringRef ProtoCode = stripArmAsmComment(Lines[Idx].Text);
  StringRef LabelTok, NameTok, ParamsStr;
  BarQuoteStatus BarStatus = BarQuoteStatus::Ok;
  splitLineFields(ProtoCode, LabelTok, NameTok, ParamsStr, BarStatus);
  if (BarStatus != BarQuoteStatus::Ok)
    return Parser.emitArmError(2075, "invalid macro prototype line");
  // A parameterless macro prototype without a label parameter may start in
  // column 0 (e.g. `MACRO_NAME`).
  if (NameTok.empty() && !LabelTok.empty() && !LabelTok.starts_with('$')) {
    NameTok = LabelTok;
    LabelTok = StringRef();
  }
  if (NameTok.empty())
    return Parser.emitArmError(2075, "invalid macro prototype line");

  ArmAsmMacroDef Def;
  Def.Name = NameTok.str();

  if (!LabelTok.empty()) {
    if (!LabelTok.starts_with('$') || LabelTok.size() < 2)
      return Parser.emitArmError(2075,
                                 "macro label parameter must start with '$'");
    Def.LabelParam = LabelTok.drop_front().str();
  }

  if (!ParamsStr.empty()) {
    auto RawParams = splitArmAsmOperands(ParamsStr);
    for (StringRef P : RawParams) {
      P = P.trim();
      if (P.empty())
        continue;
      if (!P.starts_with('$') || P.size() < 2)
        return Parser.emitArmError(2075,
                                   "macro parameter must start with '$': " + P);
      P = P.drop_front();
      size_t Eq = P.find('=');
      ArmAsmMacroParam Param;
      if (Eq == StringRef::npos) {
        Param.Name = P.trim().str();
      } else {
        Param.Name = P.slice(0, Eq).trim().str();
        StringRef DefVal = P.substr(Eq + 1).trim();
        if (DefVal.size() >= 2 && DefVal.front() == '"' && DefVal.back() == '"')
          DefVal = DefVal.slice(1, DefVal.size() - 1);
        Param.DefaultValue = DefVal.str();
      }
      Def.Params.push_back(std::move(Param));
    }
  }

  // Collect body lines until matching MEND.
  unsigned NestedMacros = 0;
  bool FoundMend = false;
  while (++Idx < Lines.size()) {
    StringRef Code = stripArmAsmComment(Lines[Idx].Text);
    StringRef Lbl, Op, Args;
    BarQuoteStatus B = BarQuoteStatus::Ok;
    splitLineFields(Code, Lbl, Op, Args, B);
    if (B == BarQuoteStatus::Ok && Op.equals_insensitive("MACRO")) {
      ++NestedMacros;
      Def.Body.push_back(Lines[Idx]);
    } else if (B == BarQuoteStatus::Ok && Op.equals_insensitive("MEND")) {
      if (NestedMacros == 0) {
        FoundMend = true;
        break;
      }
      --NestedMacros;
      Def.Body.push_back(Lines[Idx]);
    } else {
      Def.Body.push_back(Lines[Idx]);
    }
  }

  if (!FoundMend)
    return Parser.emitArmError(2075, "unterminated MACRO definition (missing MEND)");

  Macros[Def.Name] = std::move(Def);
  return false;
}

static SmallVector<std::pair<std::string, bool>, 8>
splitMacroInvocationArgs(StringRef Text, bool NoEsc) {
  SmallVector<std::pair<std::string, bool>, 8> Args;
  if (Text.trim().empty())
    return Args;

  auto UnquoteArg = [](StringRef Raw) -> std::pair<std::string, bool> {
    Raw = Raw.trim();
    if (Raw.size() >= 2 && Raw.front() == '"' && Raw.back() == '"') {
      StringRef Inner = Raw.slice(1, Raw.size() - 1);
      std::string Out;
      Out.reserve(Inner.size());
      for (size_t I = 0; I < Inner.size(); ++I) {
        if (Inner[I] == '"' && I + 1 < Inner.size() && Inner[I + 1] == '"') {
          Out.push_back('"');
          ++I;
        } else {
          Out.push_back(Inner[I]);
        }
      }
      return {std::move(Out), true};
    }
    return {Raw.str(), false};
  };

  size_t Start = 0;
  int ParenDepth = 0;
  bool InDouble = false;
  bool InSingle = false;
  bool InBars = false;
  // Note: Do NOT treat `{...}` as grouping in macro invocations because
  // Windows SDK kxarm.h passes register lists like `PROLOG_PUSH {r4-r6, lr}`
  // expecting commas inside `{...}` to split into separate parameters.
  for (size_t I = 0, E = Text.size(); I < E; ++I) {
    char C = Text[I];
    if (InDouble) {
      if (!NoEsc && C == '\\' && I + 1 < E)
        ++I;
      else if (C == '"') {
        if (I + 1 < E && Text[I + 1] == '"')
          ++I;
        else
          InDouble = false;
      }
      continue;
    }
    if (InSingle) {
      if (!NoEsc && C == '\\' && I + 1 < E)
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
      if (I + 1 < E && Text[I + 1] == '|')
        ++I;
      else if (Text.find('|', I + 1) != StringRef::npos)
        InBars = true;
    } else if (C == '(')
      ++ParenDepth;
    else if (C == ')' && ParenDepth > 0)
      --ParenDepth;
    else if (C == ',' && ParenDepth == 0) {
      Args.push_back(UnquoteArg(Text.slice(Start, I)));
      Start = I + 1;
    }
  }
  Args.push_back(UnquoteArg(Text.substr(Start)));
  return Args;
}

bool ArmAsmControlEngine::invokeMacro(const ArmAsmMacroDef &Def,
                                      StringRef Label, StringRef Args) {
  if (Parser.CurMacroDepth >= MaxMacroDepth)
    return Parser.emitArmError(2194, "macro recursion depth limit exceeded");

  if (Def.LabelParam.empty() && !Label.empty()) {
    Parser.ensureSectionEmitted();
    Parser.emitLabelIfPresent(Label);
  }

  StringMap<std::string> BoundParams;
  if (!Def.LabelParam.empty())
    BoundParams[Def.LabelParam] = Label.str();

  auto Actuals = splitMacroInvocationArgs(Args, Parser.Opts.NoEsc);
  for (size_t I = 0; I < Def.Params.size(); ++I) {
    bool UseDefault = I >= Actuals.size() ||
                      (!Actuals[I].second &&
                       (Actuals[I].first.empty() || Actuals[I].first == "|"));
    if (!UseDefault)
      BoundParams[Def.Params[I].Name] = Actuals[I].first;
    else
      BoundParams[Def.Params[I].Name] = Def.Params[I].DefaultValue;
  }

  ArmAsmMacroFrame Frame;
  Frame.Filename = Parser.CurLoc.Filename;
  Frame.LineNo = Parser.CurLoc.LineNo;
  Frame.InvocationText = Parser.CurLoc.RawLine;

  Parser.MacroCallStack.push_back(std::move(Frame));
  Parser.Vars.pushScope();
  ++Parser.CurMacroDepth;

  bool ChildExited = false;
  bool Err = executeBlock(Def.Body, &BoundParams, /*IsMacroBody=*/true,
                          /*IsInclude=*/false, ChildExited);

  --Parser.CurMacroDepth;
  Parser.Vars.popScope();
  Parser.MacroCallStack.pop_back();
  return Err;
}

bool ArmAsmControlEngine::handleIncludeFile(StringRef Args) {
  if (IncludeDepth >= MaxIncludeDepth)
    return Parser.emitArmError(2029, "GET/INCLUDE nesting depth limit exceeded");

  StringRef Raw = Args.trim();
  if (Raw.empty())
    return Parser.emitArmError(2075, "GET/INCLUDE requires a filename");
  if (Raw.size() >= 2 && Raw.front() == '"' && Raw.back() == '"')
    Raw = Raw.slice(1, Raw.size() - 1);

  auto Resolved = Parser.resolveIncludePath(Raw);
  if (!Resolved)
    return Parser.emitArmError(2029, "cannot open included file: " + Raw);

  ErrorOr<std::unique_ptr<MemoryBuffer>> Buf = MemoryBuffer::getFile(*Resolved);
  if (!Buf)
    return Parser.emitArmError(2029, "cannot read included file: " + *Resolved);

  unsigned IncBufID = Parser.getSourceManager().AddNewSourceBuffer(
      std::move(*Buf), Parser.CurLoc.Loc);
  StringRef IncBuf =
      Parser.getSourceManager().getMemoryBuffer(IncBufID)->getBuffer();
  auto Lines = splitBufferToLines(IncBuf, *Resolved, /*OwnedBySrcMgr=*/true);

  bool SavedReachedEnd = Parser.ReachedEnd;
  ArmAsmSourceLoc SavedLoc = Parser.CurLoc;
  ++IncludeDepth;

  bool DummyExited = false;
  bool Err = executeBlock(Lines, /*MacroParams=*/nullptr, /*IsMacroBody=*/false,
                          /*IsInclude=*/true, DummyExited);

  --IncludeDepth;
  // END inside an included file stops only the included file, not the caller.
  Parser.ReachedEnd = SavedReachedEnd;
  Parser.CurLoc = std::move(SavedLoc);
  return Err;
}

bool ArmAsmControlEngine::handleGlobalOrLocalDecl(StringRef Op,
                                                  StringRef Args) {
  StringRef VarName = Args.trim();
  if (VarName.empty())
    return Parser.emitArmError(2075, "expected variable name after " + Op);

  std::string U = Op.upper();
  bool IsLocal = StringRef(U).starts_with("LCL");
  ArmAsmValue::Kind K = ArmAsmValue::Kind::Arithmetic;
  char Suffix = U.back();
  if (Suffix == 'L')
    K = ArmAsmValue::Kind::Logical;
  else if (Suffix == 'S')
    K = ArmAsmValue::Kind::String;

  if (IsLocal) {
    if (!Parser.Vars.hasLocalScope())
      return Parser.emitArmError(2075, Op + " is only valid inside a MACRO");
    if (!Parser.Vars.declareLocal(VarName, K))
      return Parser.emitArmError(2026,
                                 "incompatible redeclaration of local variable: " +
                                     VarName);
  } else {
    if (!Parser.Vars.declareGlobal(VarName, K))
      return Parser.emitArmError(2026,
                                 "incompatible redeclaration of global variable: " +
                                     VarName);
  }
  return false;
}

bool ArmAsmControlEngine::handleSetDirective(StringRef Label, StringRef Op,
                                             StringRef Args) {
  if (Label.empty())
    return Parser.emitArmError(2075, Op + " requires a variable name in column 0");

  StringRef VarName = unquoteArmAsmIdentifier(Label);
  ArmAsmValue Val;
  ArmAsmDiag Diag;
  ArmAsmExprContext EC = Parser.makeExprContext(/*AllowSymbolic=*/false);
  if (!evaluateArmAsmExpr(Args, EC, Val, Diag)) {
    Parser.emitArmError(Diag.Code ? Diag.Code : 2173, Diag.Message);
    return true;
  }

  std::string U = Op.upper();
  char Suffix = U.back();
  if ((Suffix == 'A' && !Val.isArithmetic()) ||
      (Suffix == 'L' && !Val.isLogical()) ||
      (Suffix == 'S' && !Val.isString())) {
    return Parser.emitArmError(2007, "wrong operand type for " + Op);
  }

  std::string Err;
  if (!Parser.Vars.setVar(VarName, std::move(Val), &Err))
    return Parser.emitArmError(2023, Err);
  return false;
}

bool ArmAsmControlEngine::handleAssert(StringRef Args) {
  if (Parser.IsPass1)
    return false;
  auto Parts = splitArmAsmOperands(Args);
  if (Parts.empty() || Parts.size() > 2)
    return Parser.emitArmError(2075, "usage: ASSERT logical-expr [, message]");
  bool Cond = false;
  if (!evalLogicalCond(Parser, Parts[0], Cond))
    return true;
  if (!Cond)
    return Parser.emitArmError(2170, "assertion failed");
  return false;
}

bool ArmAsmControlEngine::handleInfo(StringRef Args) {
  if (Parser.IsPass1)
    return false;
  auto Parts = splitArmAsmOperands(Args);
  if (Parts.size() != 2)
    return Parser.emitArmError(2075, "usage: INFO expr, string");

  ArmAsmValue LevelVal, MsgVal;
  ArmAsmDiag Diag;
  ArmAsmExprContext EC = Parser.makeExprContext(/*AllowSymbolic=*/false);
  if (!evaluateArmAsmExpr(Parts[0], EC, LevelVal, Diag))
    return Parser.emitArmError(Diag.Code ? Diag.Code : 2173, Diag.Message);
  if (!LevelVal.isArithmetic())
    return Parser.emitArmError(2007, "INFO level must be arithmetic");

  if (!evaluateArmAsmExpr(Parts[1], EC, MsgVal, Diag))
    return Parser.emitArmError(Diag.Code ? Diag.Code : 2173, Diag.Message);
  if (!MsgVal.isString())
    return Parser.emitArmError(2007, "INFO message must be a string");

  Parser.emitArmInfo(static_cast<unsigned>(LevelVal.getArithmetic()),
                     MsgVal.getString());
  return false;
}

bool ArmAsmControlEngine::executeBlock(
    ArrayRef<ArmAsmSourceLine> Lines,
    const StringMap<std::string> *MacroParams, bool IsMacroBody, bool IsInclude,
    bool &ExitedMacro) {
  struct CondFrame {
    bool ParentActive = true;
    bool BranchTaken = false;
    bool CurActive = false;
    bool SeenElse = false;
  };
  SmallVector<CondFrame, 8> CondStack;
  auto IsActive = [&]() -> bool {
    return CondStack.empty() || CondStack.back().CurActive;
  };

  unsigned SkippedMacroDepth = 0;

  for (size_t Idx = 0; Idx < Lines.size(); ++Idx) {
    if (Parser.ReachedEnd || ExitedMacro)
      break;

    const ArmAsmSourceLine &Src = Lines[Idx];
    const std::string &EffFile = Src.Filename;
    unsigned EffLine = Src.LineNo;

    Parser.CurLoc.Filename = EffFile;
    Parser.CurLoc.LineNo = EffLine;
    Parser.CurLoc.Loc = Src.Loc;
    Parser.CurLoc.RawLine = Src.Text;

    StringRef RawCode = stripArmAsmComment(Src.Text);
    StringRef RawLbl, RawOp, RawArgs;
    BarQuoteStatus RawBarStatus = BarQuoteStatus::Ok;
    splitLineFields(RawCode, RawLbl, RawOp, RawArgs, RawBarStatus);

    // Step B: Handle skipped conditional branches without evaluating/expanding.
    if (!IsActive()) {
      if (RawBarStatus != BarQuoteStatus::Ok || RawOp.empty())
        continue;
      if (RawOp.equals_insensitive("MACRO")) {
        ++SkippedMacroDepth;
        continue;
      }
      if (RawOp.equals_insensitive("MEND")) {
        if (SkippedMacroDepth > 0)
          --SkippedMacroDepth;
        continue;
      }
      if (SkippedMacroDepth > 0)
        continue;

      if (isIfOp(RawOp)) {
        CondStack.push_back({false, false, false, false});
      } else if (isElifOp(RawOp)) {
        if (CondStack.empty() || CondStack.back().SeenElse)
          return Parser.emitArmError(2075, "unexpected ELIF");
        CondFrame &Top = CondStack.back();
        if (Top.ParentActive && !Top.BranchTaken) {
          std::string ExpArgs;
          ArmAsmDiag Diag;
          if (!expandArmAsmVariables(RawArgs, Parser.Vars, MacroParams, ExpArgs,
                                     Diag, Parser.Opts.NoEsc))
            return Parser.emitArmError(Diag.Code ? Diag.Code : 2013,
                                       Diag.Message);
          bool Cond = false;
          if (!evalLogicalCond(Parser, ExpArgs, Cond))
            return true;
          if (Cond) {
            Top.CurActive = true;
            Top.BranchTaken = true;
          }
        }
      } else if (isElseOp(RawOp)) {
        if (CondStack.empty() || CondStack.back().SeenElse)
          return Parser.emitArmError(2075, "unexpected ELSE");
        CondFrame &Top = CondStack.back();
        Top.SeenElse = true;
        if (Top.ParentActive && !Top.BranchTaken) {
          Top.CurActive = true;
          Top.BranchTaken = true;
        }
      } else if (isEndifOp(RawOp)) {
        if (CondStack.empty())
          return Parser.emitArmError(2075, "unexpected ENDIF");
        CondStack.pop_back();
      }
      continue;
    }

    // Step C: Active MACRO definition (do NOT expand $var in prototype/body).
    if (RawBarStatus == BarQuoteStatus::Ok &&
        RawOp.equals_insensitive("MACRO")) {
      if (handleMacroDefinition(Lines, Idx))
        return true;
      continue;
    }

    // Active WHILE loop: find matching WEND and loop cleanly.
    if (RawBarStatus == BarQuoteStatus::Ok &&
        RawOp.equals_insensitive("WHILE")) {
      auto WendIdx = findMatchingWend(Lines, Idx);
      if (!WendIdx)
        return Parser.emitArmError(2075, "unterminated WHILE (missing WEND)");

      unsigned Iter = 0;
      while (!Parser.hadError() && !Parser.ReachedEnd && !ExitedMacro) {
        if (++Iter > MaxWhileIterations)
          return Parser.emitArmError(2194,
                                     "WHILE loop iteration limit exceeded");

        Parser.CurLoc.Filename = EffFile;
        Parser.CurLoc.LineNo = EffLine;
        Parser.CurLoc.RawLine = Src.Text;

        std::string ExpCond;
        ArmAsmDiag Diag;
        if (!expandArmAsmVariables(RawArgs, Parser.Vars, MacroParams, ExpCond,
                                   Diag, Parser.Opts.NoEsc))
          return Parser.emitArmError(Diag.Code ? Diag.Code : 2013,
                                     Diag.Message);
        bool Cond = false;
        if (!evalLogicalCond(Parser, ExpCond, Cond))
          return true;
        if (!Cond)
          break;

        if (executeBlock(Lines.slice(Idx + 1, *WendIdx - Idx - 1), MacroParams,
                         IsMacroBody, IsInclude, ExitedMacro))
          return true;
      }
      Idx = *WendIdx;
      continue;
    }

    // Step D: Expand $var / $var. / $$ on active lines.
    std::string ExpandedLine;
    ArmAsmDiag ExpDiag;
    if (!expandArmAsmVariables(Src.Text, Parser.Vars, MacroParams, ExpandedLine,
                               ExpDiag, Parser.Opts.NoEsc)) {
      Parser.emitArmError(ExpDiag.Code ? ExpDiag.Code : 2013, ExpDiag.Message);
      continue;
    }
    Parser.CurLoc.RawLine = ExpandedLine;

    StringRef Code = stripArmAsmComment(ExpandedLine);
    if (Code.trim().empty())
      continue;

    StringRef Label, Op, Args;
    BarQuoteStatus BarStatus = BarQuoteStatus::Ok;
    splitLineFields(Code, Label, Op, Args, BarStatus);
    if (BarStatus == BarQuoteStatus::Unterminated) {
      Parser.emitArmError(2003, "unterminated bar-quoted identifier");
      continue;
    }
    if (BarStatus == BarQuoteStatus::Empty) {
      Parser.emitArmError(2075, "empty bar-quoted identifier");
      continue;
    }

    // Control-flow directives.
    if (isIfOp(Op)) {
      bool Cond = false;
      if (!evalLogicalCond(Parser, Args, Cond)) {
        CondStack.push_back({true, true, false, false});
        continue;
      }
      CondStack.push_back({true, Cond, Cond, false});
      continue;
    }
    if (isElifOp(Op)) {
      if (CondStack.empty() || CondStack.back().SeenElse) {
        Parser.emitArmError(2075, "unexpected ELIF");
        continue;
      }
      CondStack.back().CurActive = false;
      continue;
    }
    if (isElseOp(Op)) {
      if (CondStack.empty() || CondStack.back().SeenElse) {
        Parser.emitArmError(2075, "unexpected ELSE");
        continue;
      }
      CondStack.back().SeenElse = true;
      CondStack.back().CurActive = false;
      continue;
    }
    if (isEndifOp(Op)) {
      if (CondStack.empty()) {
        Parser.emitArmError(2075, "unexpected ENDIF");
        continue;
      }
      CondStack.pop_back();
      continue;
    }
    if (Op.equals_insensitive("WEND")) {
      Parser.emitArmError(2075, "unexpected WEND without matching WHILE");
      continue;
    }
    if (Op.equals_insensitive("MEND")) {
      Parser.emitArmError(2075, "unexpected MEND without matching MACRO");
      continue;
    }
    if (Op.equals_insensitive("MEXIT")) {
      if (!IsMacroBody) {
        Parser.emitArmError(2075, "MEXIT is only valid inside a MACRO");
        continue;
      }
      ExitedMacro = true;
      break;
    }

    // Variable declarations and assignments.
    if (Op.equals_insensitive("GBLA") || Op.equals_insensitive("GBLL") ||
        Op.equals_insensitive("GBLS") || Op.equals_insensitive("LCLA") ||
        Op.equals_insensitive("LCLL") || Op.equals_insensitive("LCLS")) {
      handleGlobalOrLocalDecl(Op, Args);
      continue;
    }
    if (Op.equals_insensitive("SETA") || Op.equals_insensitive("SETL") ||
        Op.equals_insensitive("SETS")) {
      handleSetDirective(Label, Op, Args);
      continue;
    }

    // File inclusion and diagnostic directives.
    if (Op.equals_insensitive("GET") || Op.equals_insensitive("INCLUDE")) {
      handleIncludeFile(Args);
      continue;
    }
    if (Op.equals_insensitive("ASSERT")) {
      handleAssert(Args);
      continue;
    }
    if (Op.equals_insensitive("INFO") || Op == "!") {
      handleInfo(Args);
      continue;
    }

    // Macro invocation.
    if (!Op.empty()) {
      auto MacIt = Macros.find(Op);
      if (MacIt != Macros.end()) {
        invokeMacro(MacIt->second, Label, Args);
        continue;
      }
    }

    // Regular directive or target machine instruction.
    Parser.processExpandedLine(Label, Op, Args);
  }

  if (!CondStack.empty() && !Parser.ReachedEnd && !ExitedMacro)
    return Parser.emitArmError(2075, "unterminated IF block (missing ENDIF)");

  return Parser.hadError();
}
