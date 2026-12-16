//===- ArmAsmParser.cpp - Microsoft ARMASM Parser -------------------------===//
//
// Part of the LLVM Project, under the Apache License v2.0 with LLVM Exceptions.
// See https://llvm.org/LICENSE.txt for license information.
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
//
//===----------------------------------------------------------------------===//

#include "ArmAsmParserImpl.h"
#include "llvm/ADT/SmallString.h"
#include "llvm/ADT/StringExtras.h"
#include "llvm/BinaryFormat/COFF.h"
#include "llvm/MC/MCAsmInfo.h"
#include "llvm/MC/MCContext.h"
#include "llvm/MC/MCExpr.h"
#include "llvm/MC/MCParser/AsmLexer.h"
#include "llvm/MC/MCParser/MCTargetAsmParser.h"
#include "llvm/MC/MCSectionCOFF.h"
#include "llvm/MC/MCStreamer.h"
#include "llvm/MC/MCSymbol.h"
#include "llvm/Support/FileSystem.h"
#include "llvm/Support/FormatVariadic.h"
#include "llvm/Support/MemoryBuffer.h"
#include "llvm/Support/SourceMgr.h"
#include "llvm/Support/raw_ostream.h"

using namespace llvm;

StringRef MCArmAsmParser::unquoteIdentifier(StringRef Name) {
  return unquoteArmAsmIdentifier(Name);
}

ArmAsmParserImpl::ArmAsmParserImpl(SourceMgr &SM, MCContext &Ctx,
                                   MCStreamer &Out, const MCAsmInfo &MAI,
                                   const ArmAsmParserOptions &Options)
    : MCArmAsmParser(Ctx, Out, SM, MAI), Opts(Options) {
  CurThumbMode = !Opts.Is64Bit && !Opts.UseArmMode;
  for (unsigned W : Opts.IgnoredWarnings)
    IgnoredWarningSet.insert(W);

  if (!Opts.ErrorFile.empty()) {
    std::error_code EC;
    ErrorFileOS =
        std::make_unique<raw_fd_ostream>(Opts.ErrorFile, EC, sys::fs::OF_Text);
    if (EC)
      ErrorFileOS.reset();
  }

  Lexer.setLexArmAsm(true);
}

ArmAsmParserImpl::~ArmAsmParserImpl() = default;

raw_ostream &ArmAsmParserImpl::diagStream() {
  return ErrorFileOS ? static_cast<raw_ostream &>(*ErrorFileOS) : errs();
}

void ArmAsmParserImpl::printCallStack(raw_ostream &OS) {
  for (auto It = MacroCallStack.rbegin(), E = MacroCallStack.rend(); It != E;
       ++It) {
    OS << "  at " << It->Filename << "(" << It->LineNo << ")\n";
    if (!It->InvocationText.empty())
      OS << "      " << It->InvocationText << "\n";
  }
}

bool ArmAsmParserImpl::emitArmError(unsigned Code, const Twine &Msg) {
  HadError = true;
  ++ErrorCount;
  raw_ostream &OS = diagStream();
  StringRef File = CurLoc.Filename.empty() ? StringRef(Opts.InputFilename)
                                           : StringRef(CurLoc.Filename);
  OS << File << "(" << CurLoc.LineNo << ") : error A"
     << formatv("{0:4}", Code) << ": " << Msg << "\n";
  if (!CurLoc.RawLine.empty())
    OS << "\n" << CurLoc.RawLine << "\n";
  printCallStack(OS);
  return true;
}

bool ArmAsmParserImpl::emitArmWarning(unsigned Code, const Twine &Msg) {
  if (Opts.NoWarn || IgnoredWarningSet.contains(Code))
    return false;
  if (Opts.WarningsAsErrors)
    return emitArmError(Code, Msg);
  ++WarningCount;
  raw_ostream &OS = diagStream();
  StringRef File = CurLoc.Filename.empty() ? StringRef(Opts.InputFilename)
                                           : StringRef(CurLoc.Filename);
  OS << File << "(" << CurLoc.LineNo << ") : warning A"
     << formatv("{0:4}", Code) << ": " << Msg << "\n";
  if (!CurLoc.RawLine.empty())
    OS << "\n" << CurLoc.RawLine << "\n";
  printCallStack(OS);
  return false;
}

void ArmAsmParserImpl::emitArmInfo(unsigned Level, const Twine &Msg) {
  if (Level == 0) {
    emitArmWarning(4058, Msg);
  } else {
    emitArmError(2073, Msg);
  }
}

void ArmAsmParserImpl::Note(SMLoc L, const Twine &Msg, SMRange Range) {
  raw_ostream &OS = diagStream();
  StringRef File = CurLoc.Filename.empty() ? StringRef(Opts.InputFilename)
                                           : StringRef(CurLoc.Filename);
  OS << File << "(" << CurLoc.LineNo << ") : note: " << Msg << "\n";
}

bool ArmAsmParserImpl::Warning(SMLoc L, const Twine &Msg, SMRange Range) {
  return emitArmWarning(4000, Msg);
}

bool ArmAsmParserImpl::printError(SMLoc L, const Twine &Msg, SMRange Range) {
  return emitArmError(2034, Msg);
}

std::optional<ArmAsmRegisterAlias>
ArmAsmParserImpl::lookUpRegisterAlias(StringRef Name) const {
  auto It = RegisterAliases.find(unquoteArmAsmIdentifier(Name));
  if (It != RegisterAliases.end())
    return It->second;
  return std::nullopt;
}

std::optional<ArmAsmBasedField>
ArmAsmParserImpl::lookUpBasedField(StringRef Name) const {
  auto It = BasedFields.find(unquoteArmAsmIdentifier(Name));
  if (It != BasedFields.end())
    return ArmAsmBasedField{It->second.BaseRegister, It->second.Offset};
  return std::nullopt;
}

const AsmToken &ArmAsmParserImpl::Lex() { return Lexer.Lex(); }

bool ArmAsmParserImpl::parseIdentifier(StringRef &Res) {
  const AsmToken &Tok = getTok();
  if (Tok.isNot(AsmToken::Identifier))
    return true;
  Res = unquoteArmAsmIdentifier(Tok.getString());
  Lex();
  return false;
}

StringRef ArmAsmParserImpl::parseStringToEndOfStatement() {
  if (getTok().is(AsmToken::EndOfStatement) || getTok().is(AsmToken::Eof))
    return "";
  const char *Start = getTok().getLoc().getPointer();
  StringRef Rest = Lexer.LexUntilEndOfStatement();
  const char *End = Rest.end();
  Lex();
  return StringRef(Start, End - Start);
}

bool ArmAsmParserImpl::parseEscapedString(std::string &Data) {
  if (getTok().isNot(AsmToken::String))
    return TokError("expected string");
  StringRef Raw = getTok().getStringContents();
  Data = Raw.str();
  Lex();
  return false;
}

bool ArmAsmParserImpl::parseAngleBracketString(std::string &Data) {
  return TokError("angle-bracket strings are not supported in ARMASM");
}

void ArmAsmParserImpl::eatToEndOfStatement() {
  while (getTok().isNot(AsmToken::EndOfStatement) &&
         getTok().isNot(AsmToken::Eof))
    Lex();
  if (getTok().is(AsmToken::EndOfStatement))
    Lex();
}

ArmAsmExprContext ArmAsmParserImpl::makeExprContext(bool AllowSymbolic) {
  ArmAsmExprContext EC;
  EC.MCCtx = &Ctx;
  EC.Vars = &Vars;
  EC.Is64Bit = Opts.Is64Bit;
  EC.NoEsc = Opts.NoEsc;
  EC.AllowSymbolic = AllowSymbolic;
  EC.ArmAsmVersion = Opts.ArmAsmVersion;
  EC.CodeSize = Opts.Is64Bit ? 32 : (CurThumbMode ? 16 : 32);
  EC.Config = Opts.Is64Bit ? 32 : (CurThumbMode ? 16 : 32);
  EC.AreaName = CurAreaName;
  EC.CommandLine = Opts.CommandLine;
  EC.InputFile = Opts.InputFilename;
  EC.LineNum = CurLoc.LineNo;
  EC.LineNumUp =
      MacroCallStack.empty() ? CurLoc.LineNo : MacroCallStack.back().LineNo;
  EC.LineNumUpper =
      MacroCallStack.empty() ? CurLoc.LineNo : MacroCallStack.front().LineNo;
  EC.VarCounter = StorageMapCounter;

  EC.LookupSymbol = [this](StringRef Name) -> std::optional<ArmAsmValue> {
    auto It = Symbols.find(Name);
    if (It != Symbols.end())
      return It->second;
    return std::nullopt;
  };
  EC.IsDefined = [this](StringRef Name) -> bool {
    if (Symbols.contains(Name) || RegisterAliases.contains(Name) ||
        BasedFields.contains(Name) || ExportedSymbols.contains(Name) ||
        ImportedSymbols.contains(Name))
      return true;
    if (MCSymbol *Sym = Ctx.lookupSymbol(Name))
      return Sym->isDefined() || Sym->isRegistered();
    return false;
  };
  EC.LookupSymbolSize = [this](StringRef Name) -> std::optional<int64_t> {
    auto It = SymbolSizes.find(Name);
    if (It != SymbolSizes.end())
      return It->second;
    return std::nullopt;
  };
  EC.LookupLocalLabel = [this](StringRef Ref) -> std::optional<ArmAsmValue> {
    if (IsPass1)
      return ArmAsmValue::makeArithmetic(0);
    std::string Err;
    auto SymName = resolveNumericLocalLabel(Ref, &Err);
    if (!SymName)
      return std::nullopt;
    MCSymbol *Sym = Ctx.getOrCreateSymbol(*SymName);
    return ArmAsmValue::makeSymbolic(MCSymbolRefExpr::create(Sym, Ctx));
  };
  return EC;
}

bool ArmAsmParserImpl::parseNumericLocalLabelDef(StringRef Label,
                                                 unsigned &NumOut,
                                                 StringRef &RoutNameOut) {
  if (Label.empty() || !isDigit(static_cast<unsigned char>(Label[0])))
    return false;
  size_t Pos = 0;
  while (Pos < Label.size() && isDigit(static_cast<unsigned char>(Label[Pos])))
    ++Pos;
  unsigned Num = 0;
  if (Label.substr(0, Pos).getAsInteger(10, Num) || Num > 99)
    return false;
  NumOut = Num;
  RoutNameOut = Label.substr(Pos);
  return true;
}

std::optional<std::string>
ArmAsmParserImpl::resolveNumericLocalLabel(StringRef Ref,
                                           std::string *ErrOut) const {
  if (!Ref.starts_with('%') || Ref.size() < 2)
    return std::nullopt;
  size_t Pos = 1;
  enum class Dir { Both, Forward, Backward };
  Dir SearchDir = Dir::Both;
  if (Ref[Pos] == 'F' || Ref[Pos] == 'f') {
    SearchDir = Dir::Forward;
    ++Pos;
  } else if (Ref[Pos] == 'B' || Ref[Pos] == 'b') {
    SearchDir = Dir::Backward;
    ++Pos;
  }

  enum class Level { Default, ThisOnly, AllOutward };
  Level SearchLevel = Level::Default;
  if (Pos < Ref.size() && (Ref[Pos] == 'T' || Ref[Pos] == 't')) {
    SearchLevel = Level::ThisOnly;
    ++Pos;
  } else if (Pos < Ref.size() && (Ref[Pos] == 'A' || Ref[Pos] == 'a')) {
    SearchLevel = Level::AllOutward;
    ++Pos;
  }

  size_t NumStart = Pos;
  while (Pos < Ref.size() && isDigit(static_cast<unsigned char>(Ref[Pos])))
    ++Pos;
  if (Pos == NumStart)
    return std::nullopt;

  unsigned Num = 0;
  if (Ref.slice(NumStart, Pos).getAsInteger(10, Num) || Num > 99) {
    if (ErrOut)
      *ErrOut = "numeric local label must be in range 0..99";
    return std::nullopt;
  }
  StringRef RoutName = Ref.substr(Pos);

  auto MatchesRout = [&](const LocalLabelDef &D) {
    if (RoutName.empty())
      return true;
    if (!D.RoutineName.empty())
      return D.RoutineName == RoutName;
    return CurRoutineName == RoutName;
  };

  auto SearchAtDepth = [&](unsigned Depth) -> std::optional<std::string> {
    if (SearchDir == Dir::Forward) {
      for (const auto &D : LocalLabelDefs) {
        if (D.ScopeID == CurLocalScopeID && D.MacroDepth == Depth &&
            D.Number == Num && D.EventSeq > CurEventSeq && MatchesRout(D))
          return D.InternalSymName;
      }
      return std::nullopt;
    }
    if (SearchDir == Dir::Backward) {
      for (auto It = LocalLabelDefs.rbegin(), E = LocalLabelDefs.rend();
           It != E; ++It) {
        if (It->ScopeID == CurLocalScopeID && It->MacroDepth == Depth &&
            It->Number == Num && It->EventSeq <= CurEventSeq &&
            MatchesRout(*It))
          return It->InternalSymName;
      }
      return std::nullopt;
    }
    // Dir::Both: backward first, then forward.
    for (auto It = LocalLabelDefs.rbegin(), E = LocalLabelDefs.rend(); It != E;
         ++It) {
      if (It->ScopeID == CurLocalScopeID && It->MacroDepth == Depth &&
          It->Number == Num && It->EventSeq <= CurEventSeq && MatchesRout(*It))
        return It->InternalSymName;
    }
    for (const auto &D : LocalLabelDefs) {
      if (D.ScopeID == CurLocalScopeID && D.MacroDepth == Depth &&
          D.Number == Num && D.EventSeq > CurEventSeq && MatchesRout(D))
        return D.InternalSymName;
    }
    return std::nullopt;
  };

  if (SearchLevel == Level::ThisOnly)
    return SearchAtDepth(CurMacroDepth);

  // Search current macro level first, then enclosing levels outward.
  for (int Depth = static_cast<int>(CurMacroDepth); Depth >= 0; --Depth) {
    if (auto Found = SearchAtDepth(static_cast<unsigned>(Depth)))
      return Found;
  }
  if (ErrOut)
    *ErrOut = "undefined local label '" + Ref.str() + "'";
  return std::nullopt;
}

std::string ArmAsmParserImpl::rewriteLocalLabelRefsInOperands(
    StringRef Operands, bool &HadErr) {
  HadErr = false;
  std::string Out;
  Out.reserve(Operands.size());
  bool InDouble = false;
  bool InSingle = false;
  bool InBars = false;

  for (size_t I = 0, E = Operands.size(); I < E;) {
    char C = Operands[I];
    if (InDouble) {
      Out.push_back(C);
      ++I;
      if (!Opts.NoEsc && C == '\\' && I < E)
        Out.push_back(Operands[I++]);
      else if (C == '"')
        InDouble = false;
      continue;
    }
    if (InSingle) {
      Out.push_back(C);
      ++I;
      if (!Opts.NoEsc && C == '\\' && I < E)
        Out.push_back(Operands[I++]);
      else if (C == '\'')
        InSingle = false;
      continue;
    }
    if (InBars) {
      Out.push_back(C);
      ++I;
      if (C == '|')
        InBars = false;
      continue;
    }
    if (C == '"') {
      InDouble = true;
      Out.push_back(C);
      ++I;
      continue;
    }
    if (C == '\'') {
      InSingle = true;
      Out.push_back(C);
      ++I;
      continue;
    }
    if (C == '|' && I + 1 < E && Operands[I + 1] != '|' &&
        Operands.find('|', I + 1) != StringRef::npos) {
      InBars = true;
      Out.push_back(C);
      ++I;
      continue;
    }

    if (C == '%' && I + 1 < E) {
      char Next = Operands[I + 1];
      if (Next == 'F' || Next == 'f' || Next == 'B' || Next == 'b' ||
          isDigit(static_cast<unsigned char>(Next))) {
        size_t Start = I++;
        while (I < E &&
               (isAlnum(static_cast<unsigned char>(Operands[I])) ||
                Operands[I] == '_'))
          ++I;
        StringRef Ref = Operands.slice(Start, I);
        std::string Err;
        if (auto Sym = resolveNumericLocalLabel(Ref, &Err)) {
          Out.append(*Sym);
          continue;
        }
        emitArmError(2023, Err.empty() ? ("undefined local label: " + Ref.str())
                                       : Err);
        HadErr = true;
        return Out;
      }
    }

    Out.push_back(C);
    ++I;
  }
  return Out;
}

bool ArmAsmParserImpl::parseExpression(const MCExpr *&Res, SMLoc &EndLoc) {
  const AsmToken &StartTok = getTok();
  if (StartTok.is(AsmToken::EndOfStatement) || StartTok.is(AsmToken::Eof))
    return TokError("expected expression");

  const char *StartPtr = StartTok.getLoc().getPointer();
  const char *BufEnd = ActiveLexerStorage.data() + ActiveLexerStorage.size();
  if (StartPtr < ActiveLexerStorage.data() || StartPtr > BufEnd)
    return parsePrimaryExpr(Res, EndLoc);

  StringRef Remaining(StartPtr, BufEnd - StartPtr);
  // Stop at top-level comma, closing bracket/paren/brace, or comment.
  size_t ExprEnd = 0;
  int ParenDepth = 0;
  bool InDouble = false;
  bool InSingle = false;
  bool InBars = false;
  for (; ExprEnd < Remaining.size(); ++ExprEnd) {
    char C = Remaining[ExprEnd];
    if (InDouble) {
      if (!Opts.NoEsc && C == '\\' && ExprEnd + 1 < Remaining.size())
        ++ExprEnd;
      else if (C == '"') {
        if (ExprEnd + 1 < Remaining.size() && Remaining[ExprEnd + 1] == '"')
          ++ExprEnd;
        else
          InDouble = false;
      }
      continue;
    }
    if (InSingle) {
      if (!Opts.NoEsc && C == '\\' && ExprEnd + 1 < Remaining.size())
        ++ExprEnd;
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
      if (ExprEnd + 1 < Remaining.size() && Remaining[ExprEnd + 1] == '|')
        ++ExprEnd;
      else if (Remaining.find('|', ExprEnd + 1) != StringRef::npos)
        InBars = true;
    } else if (C == '(') {
      ++ParenDepth;
    } else if (C == ')') {
      if (ParenDepth == 0)
        break;
      --ParenDepth;
    } else if (ParenDepth == 0 &&
               (C == ',' || C == ']' || C == '}' || C == ';' || C == '\n' ||
                C == '\r')) {
      break;
    }
  }

  StringRef Slice = Remaining.substr(0, ExprEnd).rtrim();
  ArmAsmValue Val;
  ArmAsmDiag Diag;
  size_t Consumed = 0;
  ArmAsmExprContext EC = makeExprContext(/*AllowSymbolic=*/true);
  if (!evaluateArmAsmExpr(Slice, EC, Val, Diag, &Consumed)) {
    emitArmError(Diag.Code ? Diag.Code : 2173, Diag.Message);
    return true;
  }

  if (Val.isArithmetic()) {
    Res = MCConstantExpr::create(Val.getArithmetic(), Ctx);
  } else if (Val.isSymbolic()) {
    Res = Val.getExpr();
  } else {
    emitArmError(2007, "expected arithmetic or symbolic expression");
    return true;
  }

  const char *AfterPtr = StartPtr + Consumed;
  EndLoc = SMLoc::getFromPointer(AfterPtr);
  Lexer.setBuffer(StringRef(ActiveLexerStorage), AfterPtr,
                  /*EndStatementAtEOF=*/true);
  Lexer.Lex();
  return false;
}

bool ArmAsmParserImpl::parsePrimaryExpr(const MCExpr *&Res, SMLoc &EndLoc,
                                        AsmTypeInfo *TypeInfo) {
  return parseExpression(Res, EndLoc);
}

bool ArmAsmParserImpl::parseParenExpression(const MCExpr *&Res, SMLoc &EndLoc) {
  if (parseExpression(Res, EndLoc))
    return true;
  if (getTok().isNot(AsmToken::RParen))
    return TokError("expected ')'");
  EndLoc = getTok().getEndLoc();
  Lex();
  return false;
}

bool ArmAsmParserImpl::parseAbsoluteExpression(int64_t &Res) {
  const MCExpr *Expr = nullptr;
  SMLoc EndLoc;
  if (parseExpression(Expr, EndLoc))
    return true;
  if (!Expr->evaluateAsAbsolute(Res))
    return emitArmError(2173, "expected constant expression");
  return false;
}

bool ArmAsmParserImpl::checkForValidSection() {
  if (CurSection)
    return false;
  CurSection = Ctx.getCOFFSection(
      ".text",
      COFF::IMAGE_SCN_CNT_CODE | COFF::IMAGE_SCN_MEM_EXECUTE |
          COFF::IMAGE_SCN_MEM_READ);
  CurAreaName = ".text";
  CurAreaIsCode = true;
  if (!IsPass1)
    Out.switchSection(CurSection);
  return false;
}

void ArmAsmParserImpl::emitCommandLineMetadata() {
  if (!Ctx.getTargetTriple().isOSBinFormatCOFF())
    return;

  // Emit @feat.00 feature bitmask (base 0x10; 0x4000 added for -guard:ehcont).
  int64_t Feat00 = 0x10;
  if (Opts.GuardEHCont)
    Feat00 |= 0x4000;
  MCSymbol *FeatSym = Ctx.getOrCreateSymbol("@feat.00");
  FeatSym->setRedefinable(true);
  Out.emitAssignment(FeatSym, MCConstantExpr::create(Feat00, Ctx));

  // Emit -funcOverride:<fn> metadata via standard .drectve and symbol APIs.
  if (!Opts.FuncOverrides.empty()) {
    MCSection *DrectveSec = Ctx.getCOFFSection(
        ".drectve", COFF::IMAGE_SCN_LNK_INFO | COFF::IMAGE_SCN_LNK_REMOVE);
    Out.pushSection();
    Out.switchSection(DrectveSec);
    for (StringRef Fn : Opts.FuncOverrides) {
      std::string DefSymName = (Fn + "_$fo_default$").str();
      std::string OvSymName = (Fn + "_$fo$").str();
      std::string Directive =
          " /ALTERNATENAME:" + OvSymName + "=" + DefSymName + " ";
      Out.emitBytes(Directive);

      MCSymbol *DefSym = Ctx.getOrCreateSymbol(DefSymName);
      Out.emitSymbolAttribute(DefSym, MCSA_Global);
      Out.emitAssignment(DefSym, MCConstantExpr::create(0, Ctx));

      MCSymbol *OvSym = Ctx.getOrCreateSymbol(OvSymName);
      Out.emitSymbolAttribute(OvSym, MCSA_Global);
    }
    Out.popSection();
  }
}

bool ArmAsmParserImpl::parseTargetInstruction(StringRef Label,
                                              StringRef Mnemonic,
                                              StringRef Operands) {
  if (!Label.empty()) {
    checkForValidSection();
    emitLabelIfPresent(Label);
  }
  if (Mnemonic.empty() || IsPass1)
    return false;

  checkForValidSection();

  bool LocalErr = false;
  std::string RewrittenOps = rewriteLocalLabelRefsInOperands(Operands, LocalErr);
  if (LocalErr)
    return true;

  ActiveLexerStorage = Mnemonic.str();
  if (!RewrittenOps.empty()) {
    ActiveLexerStorage.push_back(' ');
    ActiveLexerStorage.append(RewrittenOps);
  }
  ActiveLexerStorage.push_back('\n');

  Lexer.setBuffer(StringRef(ActiveLexerStorage), nullptr,
                  /*EndStatementAtEOF=*/true);
  Lexer.Lex();

  SMLoc IDLoc = getTok().getLoc();
  ParseInstructionInfo Info;
  SmallVector<std::unique_ptr<MCParsedAsmOperand>, 8> ParsedOperands;

  StringRef Name;
  if (parseIdentifier(Name))
    return emitArmError(2034, "unknown opcode: " + Mnemonic);

  if (getTargetParser().parseInstruction(Info, Name, IDLoc, ParsedOperands))
    return true;

  unsigned Opcode = 0;
  uint64_t ErrorInfo = 0;
  if (getTargetParser().matchAndEmitInstruction(IDLoc, Opcode, ParsedOperands,
                                                Out, ErrorInfo,
                                                /*MatchingInlineAsm=*/false))
    return true;

  return false;
}

bool ArmAsmParserImpl::processLine(StringRef RawLine) {
  StringRef Code = stripArmAsmComment(RawLine);
  StringRef Trimmed = Code.trim();
  if (Trimmed.empty())
    return false;

  // Column-0 sensitivity: no leading whitespace -> label in column 0.
  StringRef Label;
  StringRef Rest = Code;
  if (!Code.empty() && Code[0] != ' ' && Code[0] != '\t') {
    if (Code[0] == '|') {
      size_t EndBar = Code.find('|', 1);
      if (EndBar == StringRef::npos)
        return emitArmError(2003, "unterminated bar-quoted identifier");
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
  ++CurEventSeq;
  if (Rest.empty()) {
    if (!Label.empty()) {
      checkForValidSection();
      emitLabelIfPresent(Label);
    }
    return false;
  }

  size_t OpEnd = Rest.find_first_of(" \t");
  StringRef Op = (OpEnd == StringRef::npos) ? Rest : Rest.slice(0, OpEnd);
  StringRef Args = (OpEnd == StringRef::npos) ? StringRef()
                                              : Rest.substr(OpEnd).trim();

  if (auto DirRes = tryParseDirective(Label, Op, Args))
    return *DirRes;

  return parseTargetInstruction(Label, Op, Args);
}

bool ArmAsmParserImpl::Run(bool NoInitialTextSection, bool NoFinalize) {
  const MemoryBuffer *MainBuf = SrcMgr.getMemoryBuffer(SrcMgr.getMainFileID());
  if (!MainBuf)
    return emitArmError(2001, "missing main input buffer");

  CurLoc.Filename = Opts.InputFilename.empty()
                        ? MainBuf->getBufferIdentifier().str()
                        : Opts.InputFilename;

  auto RunSinglePass = [&](bool Pass1) {
    IsPass1 = Pass1;
    ReachedEnd = false;
    CurSection = nullptr;
    CurAreaName.clear();
    CurAreaIsCode = true;
    CurAreaNoInit = false;
    CurAreaAlignLog2 = Opts.Is64Bit ? 3 : 2;
    CurLocalScopeID = 1;
    CurRoutineName.clear();
    CurMacroDepth = 0;
    CurEventSeq = 0;
    StorageMapCounter = 0;
    StorageMapBaseReg.clear();
    StorageMapBaseRegNum = -1;
    InProc = false;
    CurProcName.clear();

    if (!Pass1)
      emitCommandLineMetadata();

    StringRef Content = MainBuf->getBuffer();
    unsigned LineNo = 0;
    while (!Content.empty() && !ReachedEnd) {
      ++LineNo;
      size_t NL = Content.find('\n');
      StringRef Line =
          (NL == StringRef::npos) ? Content : Content.slice(0, NL);
      Content = (NL == StringRef::npos) ? StringRef() : Content.substr(NL + 1);
      if (Line.ends_with('\r'))
        Line = Line.drop_back();

      CurLoc.LineNo = LineNo;
      CurLoc.RawLine = Line.str();
      processLine(Line);
    }
  };

  // Pass 1: collect forward definitions (EQU, MAP/FIELD, EXPORT, local labels).
  RunSinglePass(/*Pass1=*/true);
  if (HadError)
    return true;

  // Pass 2: emit sections, symbols, data, and instructions to MCStreamer.
  RunSinglePass(/*Pass1=*/false);

  if (!ReachedEnd && !HadError)
    emitArmWarning(4002, "missing END directive at end of file");

  if (!NoFinalize && !HadError)
    Out.finish();

  return HadError;
}

MCArmAsmParser *llvm::createMCArmAsmParser(SourceMgr &SM, MCContext &Ctx,
                                           MCStreamer &Out,
                                           const MCAsmInfo &MAI,
                                           const ArmAsmParserOptions &Opts,
                                           unsigned CB) {
  return new ArmAsmParserImpl(SM, Ctx, Out, MAI, Opts);
}
