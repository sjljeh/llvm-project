//===- ArmAsmParser.cpp - Microsoft ARMASM Parser -------------------------===//
//
// Part of the LLVM Project, under the Apache License v2.0 with LLVM Exceptions.
// See https://llvm.org/LICENSE.txt for license information.
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
//
//===----------------------------------------------------------------------===//

#include "ArmAsmParserImpl.h"
#include "ArmAsmControl.h"
#include "ArmAsmDebugInfo.h"
#include "llvm/ADT/SmallString.h"
#include "llvm/ADT/StringExtras.h"
#include "llvm/BinaryFormat/COFF.h"
#include "llvm/MC/MCAsmInfo.h"
#include "llvm/MC/MCContext.h"
#include "llvm/MC/MCExpr.h"
#include "llvm/MC/MCInst.h"
#include "llvm/MC/MCInstrDesc.h"
#include "llvm/MC/MCInstrInfo.h"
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

MCArmAsmParser::~MCArmAsmParser() = default;

StringRef MCArmAsmParser::unquoteIdentifier(StringRef Name) {
  return unquoteArmAsmIdentifier(Name);
}

ArmAsmParserImpl::ArmAsmParserImpl(SourceMgr &SM, MCContext &Ctx,
                                   MCStreamer &Out, const MCAsmInfo &MAI,
                                   const ArmAsmParserOptions &Options,
                                   const MCInstrInfo *MCII)
    : MCArmAsmParser(Ctx, Out, SM, MAI), Opts(Options), MCII(MCII) {
  CurThumbMode = !Opts.Is64Bit && !Opts.UseArmMode;
  for (unsigned W : Opts.IgnoredWarnings)
    IgnoredWarningSet.insert(W);

  if (!Opts.ErrorFile.empty()) {
    std::error_code EC;
    ErrorFileOS =
        std::make_unique<raw_fd_ostream>(Opts.ErrorFile, EC, sys::fs::OF_Text);
    if (EC) {
      ErrorFileOS.reset();
      emitArmError(2027, "cannot open error output file: " + Opts.ErrorFile);
    }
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
  if (SuppressDiagnostics)
    return true;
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
  if (SuppressDiagnostics)
    return false;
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
  if (SuppressDiagnostics)
    return;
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
  StringRef Key = unquoteArmAsmIdentifier(Name);
  auto It = RegisterAliases.find(Key);
  if (It != RegisterAliases.end())
    return It->second;
  if (!IsPass1) {
    auto P1It = Pass1RegisterAliases.find(Key);
    if (P1It != Pass1RegisterAliases.end())
      return P1It->second;
  }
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
    if (!IsPass1) {
      auto P1It = Pass1Symbols.find(Name);
      if (P1It != Pass1Symbols.end())
        return P1It->second;
    }
    return std::nullopt;
  };
  EC.IsDefined = [this](StringRef Name) -> bool {
    return Symbols.contains(Name) || RegisterAliases.contains(Name) ||
           BasedFields.contains(Name) || ExportedSymbols.contains(Name) ||
           ImportedSymbols.contains(Name) || DefinedLabels.contains(Name);
  };
  EC.LookupSymbolSize = [this](StringRef Name) -> std::optional<int64_t> {
    auto It = SymbolSizes.find(Name);
    if (It != SymbolSizes.end())
      return It->second;
    if (IsPass1)
      return 0;
    return std::nullopt;
  };
  EC.LookupRegConst = [this](StringRef Name) -> std::optional<int64_t> {
    auto It = RegisterAliases.find(unquoteArmAsmIdentifier(Name));
    if (It != RegisterAliases.end() && It->second.Class != 'v' &&
        It->second.Class != 'p')
      return static_cast<int64_t>(It->second.Number);
    return std::nullopt;
  };
  EC.LookupPC = [this]() -> std::optional<ArmAsmValue> {
    if (IsPass1)
      return ArmAsmValue::makeArithmetic(0);
    if (!CurLinePCSym) {
      ensureSectionEmitted();
      CurLinePCSym = Ctx.createTempSymbol();
      Out.emitLabel(CurLinePCSym);
    }
    return ArmAsmValue::makeSymbolic(
        MCSymbolRefExpr::create(CurLinePCSym, Ctx));
  };
  EC.EmitWarning = [this](unsigned Code, StringRef Msg) {
    if (!IsPass1)
      emitArmWarning(Code, Msg);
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
  const char *BufBegin = ActiveLexerBuf.data();
  const char *BufEnd = ActiveLexerBuf.data() + ActiveLexerBuf.size();
  if (!BufBegin || StartPtr < BufBegin || StartPtr > BufEnd)
    return TokError("expected expression");

  StringRef Remaining(StartPtr, BufEnd - StartPtr);
  // Stop at top-level comma, closing bracket/paren/brace, or comment.
  size_t ExprEnd = 0;
  int ParenDepth = 0;
  int BraceDepth = 0;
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
    } else if (C == '{') {
      ++BraceDepth;
    } else if (C == '}') {
      if (BraceDepth == 0)
        break;
      --BraceDepth;
    } else if (ParenDepth == 0 && BraceDepth == 0 &&
               (C == ',' || C == ']' || C == ';' || C == '\n' || C == '\r')) {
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
  Lexer.setBuffer(ActiveLexerBuf, AfterPtr, /*EndStatementAtEOF=*/true);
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
  if (CurSection || !CurAreaCanonicalKey.empty())
    return false;
  CurAreaName = ".text";
  CurAreaCanonicalKey = ".text";
  CurAreaIsCode = true;
  CurAreaNoInit = false;
  CurAreaAlignLog2 = Opts.Is64Bit ? 3 : 2;
  CurSectionSwitched = false;
  if (!IsPass1) {
    MCSectionCOFF *Sec = Ctx.getCOFFSection(
        ".text", COFF::IMAGE_SCN_CNT_CODE | COFF::IMAGE_SCN_MEM_EXECUTE |
                     COFF::IMAGE_SCN_MEM_READ);
    Sec->setAlignment(Align(1ULL << CurAreaAlignLog2));
    CurSection = Sec;
    AreaRecord Rec;
    Rec.Section = Sec;
    Rec.AlignLog2 = CurAreaAlignLog2;
    Rec.IsCode = true;
    Rec.NoInit = false;
    Areas[CurAreaCanonicalKey] = Rec;
  }
  return false;
}

void ArmAsmParserImpl::ensureSectionEmitted() {
  checkForValidSection();
  if (IsPass1 || !CurSection || CurSectionSwitched)
    return;
  Out.switchSection(CurSection);
  CurSectionSwitched = true;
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

void ArmAsmParserImpl::flushPendingData() {
  if (!PendingData)
    return;
  PendingSymbolicData PD = *PendingData;
  PendingData.reset();
  if (!IsPass1)
    Out.emitValue(PD.Expr, PD.Width, PD.Loc);
}

namespace {
/// Lightweight MCStreamer used solely to sum encoded Thumb-2 instruction byte
/// widths during Pass 1 `?label` evaluation without emitting into the real
/// output streamer.
class InstSizeProbeStreamer final : public MCStreamer {
  const MCInstrInfo &MCII;

public:
  int64_t TotalBytes = 0;
  unsigned EmittedCount = 0;
  unsigned SingleOpcode = 0;
  std::string BranchTargetSym;

  InstSizeProbeStreamer(MCContext &Ctx, const MCInstrInfo &MCII)
      : MCStreamer(Ctx), MCII(MCII) {}

  bool emitSymbolAttribute(MCSymbol *, MCSymbolAttr) override { return true; }
  void emitCommonSymbol(MCSymbol *, uint64_t, Align) override {}
  void emitZerofill(MCSection *, MCSymbol *, uint64_t, Align, SMLoc) override {}
  void emitInstruction(const MCInst &Inst, const MCSubtargetInfo &) override {
    const MCInstrDesc &Desc = MCII.get(Inst.getOpcode());
    TotalBytes += Desc.getSize();
    ++EmittedCount;
    if (EmittedCount == 1) {
      SingleOpcode = Inst.getOpcode();
      for (const MCOperand &MO : Inst) {
        if (MO.isExpr()) {
          if (const auto *SRE = dyn_cast<MCSymbolRefExpr>(MO.getExpr())) {
            BranchTargetSym = SRE->getSymbol().getName().str();
            break;
          }
        }
      }
    }
  }
};
} // namespace

static std::optional<std::pair<unsigned, int>>
lookupWinArm32TrapPseudo(StringRef Mnemonic) {
  // Returns {ThumbUDFImm, ArmUDFImm} (-1 if Thumb-only), matching armasm.exe.
  if (Mnemonic.equals_insensitive("__debugbreak"))
    return std::make_pair(0xfeu, 1);
  if (Mnemonic.equals_insensitive("__debugservice"))
    return std::make_pair(0xfdu, 2);
  if (Mnemonic.equals_insensitive("__assertfail"))
    return std::make_pair(0xfcu, 3);
  if (Mnemonic.equals_insensitive("__fastfail"))
    return std::make_pair(0xfbu, -1);
  if (Mnemonic.equals_insensitive("__rdpmccntr64"))
    return std::make_pair(0xfau, -1);
  if (Mnemonic.equals_insensitive("__brkdiv0"))
    return std::make_pair(0xf9u, -1);
  return std::nullopt;
}

int64_t ArmAsmParserImpl::measureInstructionSize(StringRef Mnemonic,
                                                 StringRef Operands,
                                                 StringRef LabelForPass1) {
  if (!Opts.Is64Bit && lookupWinArm32TrapPseudo(Mnemonic))
    return CurThumbMode ? 2 : 4;
  if (Mnemonic.equals_insensitive("ADRL") ||
      (!Opts.Is64Bit && Mnemonic.equals_insensitive("MOV32")))
    return 8;
  if (Opts.Is64Bit || !CurThumbMode)
    return 4;

  // Thumb-2 mode: measure using MCInstrDesc::getSize() via a lightweight probe
  // streamer so `?label` matches exact 16-bit vs 32-bit instruction widths
  // (e.g. kxarmunw.h PROLOG_NOP checks `IF ?$__RunningLabel == 2`).
  if (MCII && !Operands.contains('=')) {
    std::string SavedBuf = ActiveLexerStorage;
    StringRef SavedActiveBuf = ActiveLexerBuf;
    bool SavedSuppress = SuppressDiagnostics;
    bool SavedHadError = HadError;
    unsigned SavedErrors = ErrorCount;
    unsigned SavedWarnings = WarningCount;
    SuppressDiagnostics = true;

    ActiveLexerStorage = Mnemonic.lower();
    if (!Operands.empty()) {
      ActiveLexerStorage.push_back(' ');
      ActiveLexerStorage.append(Operands.data(), Operands.size());
    }
    ActiveLexerStorage.push_back('\n');
    ActiveLexerBuf = StringRef(ActiveLexerStorage);

    Lexer.setBuffer(ActiveLexerBuf, nullptr,
                    /*EndStatementAtEOF=*/true);
    Lexer.Lex();

    SMLoc IDLoc = getTok().getLoc();
    ParseInstructionInfo Info;
    SmallVector<std::unique_ptr<MCParsedAsmOperand>, 8> ParsedOperands;
    StringRef Name;
    int64_t Measured = 0;
    unsigned SingleOpcode = 0;
    unsigned EmittedCount = 0;
    std::string BranchTarget;
    if (!parseIdentifier(Name) &&
        !getTargetParser().parseInstruction(Info, Name, IDLoc,
                                            ParsedOperands)) {
      InstSizeProbeStreamer Probe(Ctx, *MCII);
      unsigned Opcode = 0;
      uint64_t ErrorInfo = 0;
      if (!getTargetParser().matchAndEmitInstruction(
              IDLoc, Opcode, ParsedOperands, Probe, ErrorInfo,
              /*MatchingInlineAsm=*/false)) {
        getTargetParser().flushPendingInstructions(Probe);
        Measured = Probe.TotalBytes;
        SingleOpcode = Probe.SingleOpcode;
        EmittedCount = Probe.EmittedCount;
        BranchTarget = std::move(Probe.BranchTargetSym);
      }
    }

    SuppressDiagnostics = SavedSuppress;
    clearPendingErrors();
    HadError = SavedHadError;
    ErrorCount = SavedErrors;
    WarningCount = SavedWarnings;
    ActiveLexerStorage = std::move(SavedBuf);
    ActiveLexerBuf = SavedActiveBuf;

    // Account for MCAssembler Thumb-2 branch relaxation (tBcc -> t2Bcc,
    // tB -> t2B) when the branch target is outside narrow encoding range, in
    // another section, external, or globally exported.
    if (Measured == 2 && EmittedCount == 1 && !BranchTarget.empty() &&
        !Mnemonic.ends_with_insensitive(".n")) {
      StringRef OpName = MCII->getName(SingleOpcode);
      bool IsCond = (OpName == "tBcc");
      bool IsUncond = (OpName == "tB");
      if (IsCond || IsUncond) {
        int64_t MinDisp = IsCond ? -256 : -2048;
        int64_t MaxDisp = IsCond ? 254 : 2046;
        uint64_t CurOff = AreaOffsets[CurAreaCanonicalKey];
        if (!IsPass1 && !LabelForPass1.empty()) {
          auto SelfIt = Pass1LabelLocations.find(LabelForPass1);
          if (SelfIt != Pass1LabelLocations.end() &&
              SelfIt->second.AreaKey == CurAreaCanonicalKey)
            CurOff = SelfIt->second.Offset;
        }
        auto TgtIt = Pass1LabelLocations.find(BranchTarget);
        if (TgtIt != Pass1LabelLocations.end()) {
          bool IsGlobal = ExportedSymbols.contains(BranchTarget) ||
                          Pass1ExportedSymbols.contains(BranchTarget);
          if (IsGlobal || TgtIt->second.AreaKey != CurAreaCanonicalKey) {
            Measured = 4;
          } else {
            int64_t Disp = static_cast<int64_t>(TgtIt->second.Offset) -
                           static_cast<int64_t>(CurOff) - 4;
            if (Disp < MinDisp || Disp > MaxDisp)
              Measured = 4;
          }
        } else if (IsPass1) {
          if (ImportedSymbols.contains(BranchTarget)) {
            Measured = 4;
          } else if (!LabelForPass1.empty()) {
            Pass1PendingBranches.push_back({LabelForPass1.str(), BranchTarget,
                                            CurAreaCanonicalKey, CurOff,
                                            IsCond});
          }
        } else {
          // Pass 2 has complete Pass1LabelLocations; missing means external.
          Measured = 4;
        }
      }
    }

    if (Measured > 0)
      return Measured;
  }

  if (Mnemonic.ends_with_insensitive(".n"))
    return 2;
  return 4;
}

bool ArmAsmParserImpl::parseTargetInstruction(StringRef Label,
                                              StringRef Mnemonic,
                                              StringRef Operands) {
  if (!Label.empty()) {
    ensureSectionEmitted();
    emitLabelIfPresent(Label);
  }
  if (Mnemonic.empty())
    return false;

  if (IsPass1) {
    checkForValidSection();
    StringRef UnquotedLbl =
        Label.empty() ? StringRef() : unquoteArmAsmIdentifier(Label);
    int64_t InstSz = measureInstructionSize(Mnemonic, Operands, UnquotedLbl);
    if (!UnquotedLbl.empty())
      SymbolSizes[UnquotedLbl] = InstSz;
    AreaOffsets[CurAreaCanonicalKey] += static_cast<uint64_t>(InstSz);
    return false;
  }

  ensureSectionEmitted();

  bool LocalErr = false;
  std::string RewrittenOps = rewriteLocalLabelRefsInOperands(Operands, LocalErr);
  if (LocalErr)
    return true;

  if (!Label.empty()) {
    StringRef UnquotedLbl = unquoteArmAsmIdentifier(Label);
    int64_t InstSz = measureInstructionSize(Mnemonic, RewrittenOps, UnquotedLbl);
    SymbolSizes[UnquotedLbl] = InstSz;
    AreaOffsets[CurAreaCanonicalKey] += static_cast<uint64_t>(InstSz);
  } else if (Opts.Is64Bit || !CurThumbMode) {
    AreaOffsets[CurAreaCanonicalKey] +=
        (Mnemonic.equals_insensitive("ADRL") ||
         (!Opts.Is64Bit && Mnemonic.equals_insensitive("MOV32")))
            ? 8
            : 4;
  }

  std::string InstText;
  if (!Opts.Is64Bit) {
    if (auto Trap = lookupWinArm32TrapPseudo(Mnemonic)) {
      if (!RewrittenOps.empty())
        return emitArmError(2075, "unexpected operand for " + Mnemonic);
      if (CurThumbMode) {
        InstText = "udf #" + std::to_string(Trap->first) + "\n";
      } else {
        if (Trap->second < 0)
          return emitArmError(2502, Mnemonic + " is only supported in Thumb mode");
        InstText = "udf #" + std::to_string(Trap->second) + "\n";
      }
    }
  }
  if (InstText.empty()) {
    InstText = Mnemonic.lower();
    if (!RewrittenOps.empty()) {
      InstText.push_back(' ');
      InstText.append(RewrittenOps);
    }
    InstText.push_back('\n');
  }

  // Register the expanded instruction line in SourceMgr so every SMLoc passed
  // into MCTargetAsmParser, MCInst, ConstantPools, and MCFixup remains valid
  // through MCAssembler layout and WinCOFFObjectWriter error reporting.
  unsigned InstBufID = SrcMgr.AddNewSourceBuffer(
      MemoryBuffer::getMemBufferCopy(InstText, CurLoc.Filename), CurLoc.Loc);
  ActiveLexerBuf = SrcMgr.getMemoryBuffer(InstBufID)->getBuffer();

  Lexer.setBuffer(ActiveLexerBuf, nullptr, /*EndStatementAtEOF=*/true);
  Lexer.Lex();

  SMLoc IDLoc = CurLoc.Loc.isValid() ? CurLoc.Loc : getTok().getLoc();
  ParseInstructionInfo Info;
  SmallVector<std::unique_ptr<MCParsedAsmOperand>, 8> ParsedOperands;

  StringRef Name;
  if (parseIdentifier(Name))
    return emitArmError(2034, "unknown opcode: " + Mnemonic);

  LastEmitSym = Ctx.createTempSymbol();
  LastEmitSize = 0;
  Out.emitLabel(LastEmitSym);
  CurLinePCSym = LastEmitSym;
  if (DebugInfo)
    DebugInfo->recordLine(CurSection, CurLoc.Filename, CurLoc.LineNo);

  if (getTargetParser().parseInstruction(Info, Name, IDLoc, ParsedOperands)) {
    printPendingErrors();
    return true;
  }

  unsigned Opcode = 0;
  uint64_t ErrorInfo = 0;
  if (getTargetParser().matchAndEmitInstruction(IDLoc, Opcode, ParsedOperands,
                                                Out, ErrorInfo,
                                                /*MatchingInlineAsm=*/false)) {
    printPendingErrors();
    return true;
  }

  return printPendingErrors();
}

bool ArmAsmParserImpl::processExpandedLine(StringRef Label, StringRef Op,
                                           StringRef Args) {
  ++CurEventSeq;
  CurLinePCSym = nullptr;
  if (!Label.empty() || !Op.equals_insensitive("RELOC"))
    flushPendingData();
  if (Op.empty()) {
    if (!Label.empty()) {
      checkForValidSection();
      emitLabelIfPresent(Label);
      SymbolSizes.try_emplace(unquoteArmAsmIdentifier(Label), 0);
    }
    return false;
  }

  if (auto DirRes = tryParseDirective(Label, Op, Args))
    return *DirRes;

  return parseTargetInstruction(Label, Op, Args);
}

bool ArmAsmParserImpl::Run(bool NoInitialTextSection, bool NoFinalize) {
  if (HadError)
    return true;

  const MemoryBuffer *MainBuf = SrcMgr.getMemoryBuffer(SrcMgr.getMainFileID());
  if (!MainBuf)
    return emitArmError(2001, "missing main input buffer");

  std::string MainFile = Opts.InputFilename.empty()
                             ? MainBuf->getBufferIdentifier().str()
                             : Opts.InputFilename;
  CurLoc.Filename = MainFile;

  ArmAsmControlEngine Control(*this);

  auto RunSinglePass = [&](bool Pass1) {
    IsPass1 = Pass1;
    ReachedEnd = false;
    Vars.clear();
    Control.clearMacros();
    MacroCallStack.clear();
    Symbols.clear();
    RegisterAliases.clear();
    BasedFields.clear();
    ExportedSymbols.clear();
    ImportedSymbols.clear();
    DefinedLabels.clear();
    Areas.clear();
    AreaOffsets.clear();
    NextAreaUniqueID = 1;
    CurSection = nullptr;
    CurAreaName.clear();
    CurAreaCanonicalKey.clear();
    CurAreaIsCode = true;
    CurAreaNoInit = false;
    CurAreaAlignLog2 = Opts.Is64Bit ? 3 : 2;
    CurSectionSwitched = false;
    CurThumbMode = !Opts.Is64Bit && !Opts.UseArmMode;
    CurLocalScopeID = 1;
    CurRoutineName.clear();
    CurMacroDepth = 0;
    CurEventSeq = 0;
    StorageMapCounter = 0;
    StorageMapBaseReg.clear();
    StorageMapBaseRegNum = -1;
    InProc = false;
    CurProcName.clear();
    PendingData.reset();
    LastEmitSym = nullptr;
    LastEmitSize = 0;
    CurLinePCSym = nullptr;
    DebugInfo.reset();

    if (!Pass1) {
      emitCommandLineMetadata();
      if (Opts.DebugInfo && Ctx.getTargetTriple().isOSBinFormatCOFF())
        DebugInfo = std::make_unique<ArmAsmDebugInfo>(Ctx, Out, SrcMgr, Opts);
    }

    if (Control.executePredefines())
      return;

    Control.executeMainBuffer(MainBuf->getBuffer(), MainFile);
    flushPendingData();
    if (Pass1) {
      // Refine forward Thumb-2 branch sizes now that Pass1LabelLocations is
      // complete for the entire translation unit.
      for (const Pass1BranchInfo &B : Pass1PendingBranches) {
        int64_t MinDisp = B.IsCond ? -256 : -2048;
        int64_t MaxDisp = B.IsCond ? 254 : 2046;
        auto TgtIt = Pass1LabelLocations.find(B.TargetName);
        if (TgtIt == Pass1LabelLocations.end() ||
            TgtIt->second.AreaKey != B.AreaKey ||
            Pass1ExportedSymbols.contains(B.TargetName)) {
          SymbolSizes[B.LabelName] = 4;
        } else {
          int64_t Disp = static_cast<int64_t>(TgtIt->second.Offset) -
                         static_cast<int64_t>(B.Offset) - 4;
          SymbolSizes[B.LabelName] = (Disp < MinDisp || Disp > MaxDisp) ? 4 : 2;
        }
      }
    } else {
      getTargetParser().onEndOfFile();
      if (MCTargetStreamer *TS = Out.getTargetStreamer())
        TS->emitConstantPools();
      if (DebugInfo && !HadError)
        DebugInfo->emit([this](unsigned Code, const Twine &Msg) {
          emitArmError(Code, Msg);
        });
    }
  };

  // Pass 1: execute control flow and collect forward definitions & local labels.
  RunSinglePass(/*Pass1=*/true);
  if (HadError)
    return true;

  // Pass 2: execute control flow and emit to MCStreamer.
  RunSinglePass(/*Pass1=*/false);

  if (!ReachedEnd && !HadError && !Ctx.hadError())
    emitArmWarning(4002, "missing END directive at end of file");

  if (!NoFinalize && !HadError && !Ctx.hadError())
    Out.finish();

  return HadError || Ctx.hadError();
}

MCArmAsmParser *llvm::createMCArmAsmParser(SourceMgr &SM, MCContext &Ctx,
                                           MCStreamer &Out,
                                           const MCAsmInfo &MAI,
                                           const ArmAsmParserOptions &Opts,
                                           const MCInstrInfo *MCII) {
  return new ArmAsmParserImpl(SM, Ctx, Out, MAI, Opts, MCII);
}
