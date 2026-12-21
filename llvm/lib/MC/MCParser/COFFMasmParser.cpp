//===- COFFMasmParser.cpp - COFF MASM Assembly Parser ---------------------===//
//
// Part of the LLVM Project, under the Apache License v2.0 with LLVM Exceptions.
// See https://llvm.org/LICENSE.txt for license information.
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
//
//===----------------------------------------------------------------------===//

#include "llvm/ADT/StringRef.h"
#include "llvm/ADT/Twine.h"
#include "llvm/BinaryFormat/COFF.h"
#include "llvm/MC/MCAsmMacro.h"
#include "llvm/MC/MCContext.h"
#include "llvm/MC/MCParser/AsmLexer.h"
#include "llvm/MC/MCParser/MCAsmParserExtension.h"
#include "llvm/MC/MCParser/MCTargetAsmParser.h"
#include "llvm/MC/MCParser/MasmParser.h"
#include "llvm/MC/MCSectionCOFF.h"
#include "llvm/MC/MCStreamer.h"
#include "llvm/MC/MCSymbolCOFF.h"
#include "llvm/MC/SectionKind.h"
#include "llvm/Support/SMLoc.h"
#include "llvm/TargetParser/Triple.h"
#include <cstdint>

using namespace llvm;

namespace {

class COFFMasmParser : public MCAsmParserExtension {
  template <bool (COFFMasmParser::*HandlerMethod)(StringRef, SMLoc)>
  void addDirectiveHandler(StringRef Directive) {
    MCAsmParser::ExtensionDirectiveHandler Handler =
        std::make_pair(this, HandleDirective<COFFMasmParser, HandlerMethod>);
    getParser().addDirectiveHandler(Directive, Handler);
  }

  bool parseSectionSwitch(StringRef SectionName, unsigned Characteristics);

  bool parseSectionSwitch(StringRef SectionName, unsigned Characteristics,
                          StringRef COMDATSymName, COFF::COMDATType Type,
                          Align Alignment);

  bool parseDirectiveProc(StringRef, SMLoc);
  bool parseDirectiveEndProc(StringRef, SMLoc);
  bool parseDirectiveProto(StringRef, SMLoc);
  bool parseDirectiveInvoke(StringRef, SMLoc);

  // High-level control flow directives (32-bit x86).
  bool parseHllDirectiveIf(StringRef, SMLoc);
  bool parseHllDirectiveElseIf(StringRef, SMLoc);
  bool parseHllDirectiveElse(StringRef, SMLoc);
  bool parseHllDirectiveEndIf(StringRef, SMLoc);
  bool parseHllDirectiveWhile(StringRef, SMLoc);
  bool parseHllDirectiveEndW(StringRef, SMLoc);
  bool parseHllDirectiveRepeat(StringRef, SMLoc);
  bool parseHllDirectiveUntil(StringRef, SMLoc);
  bool parseHllDirectiveUntilCxz(StringRef, SMLoc);
  bool parseHllDirectiveBreak(StringRef, SMLoc);
  bool parseHllDirectiveContinue(StringRef, SMLoc);

  struct HllBlock {
    enum Kind { HK_IF, HK_WHILE, HK_REPEAT } BlockKind;
    std::string StartLabel;
    std::string NextLabel;
    std::string EndLabel;
    bool HasElse = false;
  };
  SmallVector<HllBlock, 8> HllStack;
  unsigned HllLabelCounter = 0;

  std::string nextHllLabel() {
    return ("__masm_hll_" + Twine(HllLabelCounter++)).str();
  }
  bool collectHllConditionTokens(SmallVectorImpl<AsmToken> &Toks,
                                 SMLoc &ResumeLoc);
  bool emitHllCondition(ArrayRef<AsmToken> Toks, SMLoc ErrLoc,
                        StringRef TargetLabel, bool BranchOnTrue,
                        raw_ostream &OS);
  bool parseDirectiveSegment(StringRef, SMLoc);
  bool parseDirectiveSegmentEnd(StringRef, SMLoc);
  bool parseDirectiveIncludelib(StringRef, SMLoc);
  bool parseDirectiveOption(StringRef, SMLoc);
  bool parseDirectiveCpu(StringRef, SMLoc);
  bool parseDirectiveModel(StringRef, SMLoc);

  bool parseDirectiveAlias(StringRef, SMLoc);
  bool parseDirectiveAssume(StringRef, SMLoc);
  bool parseDirectiveSafeSEH(StringRef, SMLoc);

  bool parseSEHDirectiveAllocStack(StringRef, SMLoc);
  bool parseSEHDirectiveFreeStack(StringRef, SMLoc);
  bool parseSEHDirectiveEndProlog(StringRef, SMLoc);
  bool parseSEHDirectiveBeginEpilog(StringRef, SMLoc);
  bool parseSEHDirectiveEndEpilog(StringRef, SMLoc);

  /// Check that we are inside a PROC FRAME.
  bool ensureInsideFrame(SMLoc Loc);
  /// Check that we are in the prolog (before .endprolog).
  bool ensureInProlog(SMLoc Loc);
  /// Check that we are inside a .beginepilog/.endepilog block.
  bool ensureInEpilog(SMLoc Loc);

  bool IgnoreDirective(StringRef, SMLoc) {
    while (!getLexer().is(AsmToken::EndOfStatement) &&
           !getLexer().is(AsmToken::Eof)) {
      Lex();
    }
    return false;
  }

  void Initialize(MCAsmParser &Parser) override {
    // Call the base implementation.
    MCAsmParserExtension::Initialize(Parser);

    // x64 directives
    addDirectiveHandler<&COFFMasmParser::parseSEHDirectiveAllocStack>(
        ".allocstack");
    addDirectiveHandler<&COFFMasmParser::parseSEHDirectiveFreeStack>(
        ".freestack");
    addDirectiveHandler<&COFFMasmParser::parseSEHDirectiveEndProlog>(
        ".endprolog");
    addDirectiveHandler<&COFFMasmParser::parseSEHDirectiveBeginEpilog>(
        ".beginepilog");
    addDirectiveHandler<&COFFMasmParser::parseSEHDirectiveEndEpilog>(
        ".endepilog");

    // Code label directives
    // label
    // org

    // Conditional control flow directives
    addDirectiveHandler<&COFFMasmParser::parseHllDirectiveBreak>(".break");
    addDirectiveHandler<&COFFMasmParser::parseHllDirectiveContinue>(
        ".continue");
    addDirectiveHandler<&COFFMasmParser::parseHllDirectiveElse>(".else");
    addDirectiveHandler<&COFFMasmParser::parseHllDirectiveElseIf>(".elseif");
    addDirectiveHandler<&COFFMasmParser::parseHllDirectiveEndIf>(".endif");
    addDirectiveHandler<&COFFMasmParser::parseHllDirectiveEndW>(".endw");
    addDirectiveHandler<&COFFMasmParser::parseHllDirectiveIf>(".if");
    addDirectiveHandler<&COFFMasmParser::parseHllDirectiveRepeat>(".repeat");
    addDirectiveHandler<&COFFMasmParser::parseHllDirectiveUntil>(".until");
    addDirectiveHandler<&COFFMasmParser::parseHllDirectiveUntilCxz>(
        ".untilcxz");
    addDirectiveHandler<&COFFMasmParser::parseHllDirectiveWhile>(".while");

    // Data allocation directives
    // align
    // even
    // mmword
    // tbyte
    // xmmword
    // ymmword

    // Listing control directives
    addDirectiveHandler<&COFFMasmParser::IgnoreDirective>(".cref");
    addDirectiveHandler<&COFFMasmParser::IgnoreDirective>(".lall");
    addDirectiveHandler<&COFFMasmParser::IgnoreDirective>(".lfcond");
    addDirectiveHandler<&COFFMasmParser::IgnoreDirective>(".list");
    addDirectiveHandler<&COFFMasmParser::IgnoreDirective>(".listall");
    addDirectiveHandler<&COFFMasmParser::IgnoreDirective>(".listif");
    addDirectiveHandler<&COFFMasmParser::IgnoreDirective>(".listmacro");
    addDirectiveHandler<&COFFMasmParser::IgnoreDirective>(".listmacroall");
    addDirectiveHandler<&COFFMasmParser::IgnoreDirective>(".nocref");
    addDirectiveHandler<&COFFMasmParser::IgnoreDirective>(".nolist");
    addDirectiveHandler<&COFFMasmParser::IgnoreDirective>(".nolistif");
    addDirectiveHandler<&COFFMasmParser::IgnoreDirective>(".nolistmacro");
    addDirectiveHandler<&COFFMasmParser::IgnoreDirective>("page");
    addDirectiveHandler<&COFFMasmParser::IgnoreDirective>(".sall");
    addDirectiveHandler<&COFFMasmParser::IgnoreDirective>(".sfcond");
    addDirectiveHandler<&COFFMasmParser::IgnoreDirective>("subtitle");
    addDirectiveHandler<&COFFMasmParser::IgnoreDirective>("subttl");
    addDirectiveHandler<&COFFMasmParser::IgnoreDirective>(".tfcond");
    addDirectiveHandler<&COFFMasmParser::IgnoreDirective>("title");
    addDirectiveHandler<&COFFMasmParser::IgnoreDirective>(".xall");
    addDirectiveHandler<&COFFMasmParser::IgnoreDirective>(".xcref");
    addDirectiveHandler<&COFFMasmParser::IgnoreDirective>(".xlist");

    // Macro directives
    // goto

    // Miscellaneous directives
    addDirectiveHandler<&COFFMasmParser::parseDirectiveAlias>("alias");
    addDirectiveHandler<&COFFMasmParser::parseDirectiveAssume>("assume");
    addDirectiveHandler<&COFFMasmParser::IgnoreDirective>(".fpo");
    addDirectiveHandler<&COFFMasmParser::parseDirectiveIncludelib>(
        "includelib");
    addDirectiveHandler<&COFFMasmParser::parseDirectiveOption>("option");
    // popcontext
    // pushcontext
    addDirectiveHandler<&COFFMasmParser::parseDirectiveSafeSEH>(".safeseh");

    // Procedure directives
    addDirectiveHandler<&COFFMasmParser::parseDirectiveEndProc>("endp");
    addDirectiveHandler<&COFFMasmParser::parseDirectiveInvoke>("invoke");
    addDirectiveHandler<&COFFMasmParser::parseDirectiveProc>("proc");
    addDirectiveHandler<&COFFMasmParser::parseDirectiveProto>("proto");

    // Processor directives
    addDirectiveHandler<&COFFMasmParser::parseDirectiveCpu>(".386");
    addDirectiveHandler<&COFFMasmParser::parseDirectiveCpu>(".386p");
    addDirectiveHandler<&COFFMasmParser::IgnoreDirective>(".387");
    addDirectiveHandler<&COFFMasmParser::parseDirectiveCpu>(".486");
    addDirectiveHandler<&COFFMasmParser::parseDirectiveCpu>(".486p");
    addDirectiveHandler<&COFFMasmParser::parseDirectiveCpu>(".586");
    addDirectiveHandler<&COFFMasmParser::parseDirectiveCpu>(".586p");
    addDirectiveHandler<&COFFMasmParser::parseDirectiveCpu>(".686");
    addDirectiveHandler<&COFFMasmParser::parseDirectiveCpu>(".686p");
    addDirectiveHandler<&COFFMasmParser::IgnoreDirective>(".k3d");
    addDirectiveHandler<&COFFMasmParser::IgnoreDirective>(".mmx");
    addDirectiveHandler<&COFFMasmParser::IgnoreDirective>(".xmm");

    // Scope directives
    // comm
    // externdef

    // Segment directives
    // .alpha (32-bit only, order segments alphabetically)
    // .dosseg (32-bit only, order segments in DOS convention)
    // .seq (32-bit only, order segments sequentially)
    addDirectiveHandler<&COFFMasmParser::parseDirectiveSegmentEnd>("ends");
    // group (32-bit only)
    addDirectiveHandler<&COFFMasmParser::parseDirectiveSegment>("segment");

    // Simplified segment directives
    addDirectiveHandler<&COFFMasmParser::parseSectionDirectiveCode>(".code");
    addDirectiveHandler<&COFFMasmParser::parseSectionDirectiveReadOnlyData>(
        ".const");
    addDirectiveHandler<&COFFMasmParser::parseSectionDirectiveInitializedData>(
        ".data");
    addDirectiveHandler<
        &COFFMasmParser::parseSectionDirectiveUninitializedData>(".data?");
    // .exit
    // .fardata
    // .fardata?
    addDirectiveHandler<&COFFMasmParser::parseDirectiveModel>(".model");
    // .stack
    // .startup

    // String directives, written <name> <directive> <params>
    // catstr (equivalent to <name> TEXTEQU <params>)
    // instr (equivalent to <name> = @InStr(<params>))
    // sizestr (equivalent to <name> = @SizeStr(<params>))
    // substr (equivalent to <name> TEXTEQU @SubStr(<params>))

    // Structure and record directives
    // record
    // typedef
  }

  bool parseSectionDirectiveCode(StringRef, SMLoc Loc) {
    unsigned Mode = getContext().getTargetTriple().isArch64Bit() ? 64 : 32;
    if (getParser().getTargetParser().setCodeMode(Mode))
      return Error(Loc, "unsupported code mode");
    return parseSectionSwitch(".text", COFF::IMAGE_SCN_CNT_CODE |
                                           COFF::IMAGE_SCN_MEM_EXECUTE |
                                           COFF::IMAGE_SCN_MEM_READ);
  }

  bool parseSectionDirectiveReadOnlyData(StringRef, SMLoc) {
    return parseSectionSwitch(".rdata", COFF::IMAGE_SCN_CNT_INITIALIZED_DATA |
                                            COFF::IMAGE_SCN_MEM_READ);
  }

  bool parseSectionDirectiveInitializedData(StringRef, SMLoc) {
    return parseSectionSwitch(".data", COFF::IMAGE_SCN_CNT_INITIALIZED_DATA |
                                           COFF::IMAGE_SCN_MEM_READ |
                                           COFF::IMAGE_SCN_MEM_WRITE);
  }

  bool parseSectionDirectiveUninitializedData(StringRef, SMLoc) {
    return parseSectionSwitch(".bss", COFF::IMAGE_SCN_CNT_UNINITIALIZED_DATA |
                                          COFF::IMAGE_SCN_MEM_READ |
                                          COFF::IMAGE_SCN_MEM_WRITE);
  }

  /// Stack of active procedure definitions.
  SmallVector<StringRef, 1> CurrentProcedures;
  SmallVector<bool, 1> CurrentProceduresFramed;
  SmallVector<bool, 1> CurrentProceduresHasHandler;
  SmallVector<bool, 1> CurrentProceduresHasV2Epilog;

  /// Segment names and the code modes to restore when they end.
  SmallVector<std::pair<StringRef, unsigned>, 1> CurrentSegments;

public:
  COFFMasmParser() = default;
};

} // end anonymous namespace.

bool COFFMasmParser::parseSectionSwitch(StringRef SectionName,
                                        unsigned Characteristics) {
  return parseSectionSwitch(SectionName, Characteristics, "",
                            (COFF::COMDATType)0, Align(16));
}

bool COFFMasmParser::parseSectionSwitch(StringRef SectionName,
                                        unsigned Characteristics,
                                        StringRef COMDATSymName,
                                        COFF::COMDATType Type,
                                        Align Alignment) {
  if (getLexer().isNot(AsmToken::EndOfStatement))
    return TokError("unexpected token in section switching directive");
  Lex();

  MCSection *Section = getContext().getCOFFSection(SectionName, Characteristics,
                                                   COMDATSymName, Type);
  Section->setAlignment(Alignment);
  getStreamer().switchSection(Section);

  return false;
}

bool COFFMasmParser::parseDirectiveSegment(StringRef Directive, SMLoc Loc) {
  StringRef SegmentName;
  if (!getLexer().is(AsmToken::Identifier))
    return TokError("expected identifier in directive");
  SegmentName = getTok().getIdentifier();
  Lex();

  StringRef SectionName = SegmentName;
  SmallVector<char, 247> SectionNameVector;

  StringRef Class;
  if (SegmentName == "_TEXT" || SegmentName.starts_with("_TEXT$")) {
    if (SegmentName.size() == 5) {
      SectionName = ".text";
    } else {
      SectionName =
          (".text$" + SegmentName.substr(6)).toStringRef(SectionNameVector);
    }
    Class = "CODE";
  }

  // Parse all options to end of statement.
  // Alignment defaults to PARA if unspecified.
  int64_t Alignment = 16;
  // Default flags are used only if no characteristics are set.
  bool DefaultCharacteristics = true;
  unsigned Flags = 0;
  unsigned CodeMode = 0;
  // "obsolete" according to the documentation, but still supported.
  bool Readonly = false;
  while (getLexer().isNot(AsmToken::EndOfStatement)) {
    switch (getTok().getKind()) {
    default:
      break;
    case AsmToken::String: {
      // Class identifier; overrides Kind.
      Class = getTok().getStringContents();
      Lex();
      break;
    }
    case AsmToken::Identifier: {
      SMLoc KeywordLoc = getTok().getLoc();
      StringRef Keyword;
      if (getParser().parseIdentifier(Keyword)) {
        llvm_unreachable("failed to parse identifier at an identifier token");
      }
      if (Keyword.equals_insensitive("byte")) {
        Alignment = 1;
      } else if (Keyword.equals_insensitive("word")) {
        Alignment = 2;
      } else if (Keyword.equals_insensitive("dword")) {
        Alignment = 4;
      } else if (Keyword.equals_insensitive("para")) {
        Alignment = 16;
      } else if (Keyword.equals_insensitive("page")) {
        Alignment = 256;
      } else if (Keyword.equals_insensitive("align")) {
        if (getParser().parseToken(AsmToken::LParen) ||
            getParser().parseIntToken(Alignment,
                                      "Expected integer alignment") ||
            getParser().parseToken(AsmToken::RParen)) {
          return Error(getTok().getLoc(),
                       "Expected (n) following ALIGN in SEGMENT directive");
        }
        if (!isPowerOf2_64(Alignment) || Alignment > 8192) {
          return Error(KeywordLoc,
                       "ALIGN argument must be a power of 2 from 1 to 8192");
        }
      } else if (Keyword.equals_insensitive("alias")) {
        if (getParser().parseToken(AsmToken::LParen) ||
            !getTok().is(AsmToken::String))
          return Error(
              getTok().getLoc(),
              "Expected (string) following ALIAS in SEGMENT directive");
        SectionName = getTok().getStringContents();
        Lex();
        if (getParser().parseToken(AsmToken::RParen))
          return Error(
              getTok().getLoc(),
              "Expected (string) following ALIAS in SEGMENT directive");
      } else if (Keyword.equals_insensitive("readonly")) {
        Readonly = true;
      } else if (Keyword.equals_insensitive("use16")) {
        CodeMode = 16;
      } else if (Keyword.equals_insensitive("use32")) {
        CodeMode = 32;
      } else if (Keyword.equals_insensitive("use64")) {
        CodeMode = 64;
      } else if (Keyword.equals_insensitive("public")) {
        // Same-named COFF sections are combined by default.
      } else {
        unsigned Characteristic =
            StringSwitch<unsigned>(Keyword)
                .CaseLower("info", COFF::IMAGE_SCN_LNK_INFO)
                .CaseLower("read", COFF::IMAGE_SCN_MEM_READ)
                .CaseLower("write", COFF::IMAGE_SCN_MEM_WRITE)
                .CaseLower("execute", COFF::IMAGE_SCN_MEM_EXECUTE)
                .CaseLower("shared", COFF::IMAGE_SCN_MEM_SHARED)
                .CaseLower("nopage", COFF::IMAGE_SCN_MEM_NOT_PAGED)
                .CaseLower("nocache", COFF::IMAGE_SCN_MEM_NOT_CACHED)
                .CaseLower("discard", COFF::IMAGE_SCN_MEM_DISCARDABLE)
                .Default(-1);
        if (Characteristic == static_cast<unsigned>(-1)) {
          return Error(KeywordLoc,
                       "Expected characteristic in SEGMENT directive; found '" +
                           Keyword + "'");
        }
        Flags |= Characteristic;
        DefaultCharacteristics = false;
      }
    }
    }
  }

  SectionKind Kind = StringSwitch<SectionKind>(Class)
                         .CaseLower("data", SectionKind::getData())
                         .CaseLower("code", SectionKind::getText())
                         .CaseLower("const", SectionKind::getReadOnly())
                         .CaseLower("bss", SectionKind::getBSS())
                         .Default(SectionKind::getData());
  if (Kind.isText()) {
    if (DefaultCharacteristics) {
      Flags |= COFF::IMAGE_SCN_MEM_EXECUTE | COFF::IMAGE_SCN_MEM_READ;
    }
    Flags |= COFF::IMAGE_SCN_CNT_CODE;
  } else {
    if (DefaultCharacteristics) {
      Flags |= COFF::IMAGE_SCN_MEM_READ | COFF::IMAGE_SCN_MEM_WRITE;
    }
    Flags |= Kind.isBSS() ? COFF::IMAGE_SCN_CNT_UNINITIALIZED_DATA
                          : COFF::IMAGE_SCN_CNT_INITIALIZED_DATA;
  }
  if (Readonly) {
    Flags &= ~COFF::IMAGE_SCN_MEM_WRITE;
  }
  if (CodeMode == 16) {
    Flags |= COFF::IMAGE_SCN_MEM_16BIT;
  }

  unsigned PreviousCodeMode = getParser().getTargetParser().getCodeMode();
  if (CodeMode && getParser().getTargetParser().setCodeMode(CodeMode))
    return Error(Loc, "unsupported code mode in SEGMENT directive");

  MCSection *Section = getContext().getCOFFSection(SectionName, Flags, "",
                                                   (COFF::COMDATType)(0));
  if (CodeMode == 16) {
    static_cast<MCSectionCOFF *>(Section)->addCharacteristics(
        COFF::IMAGE_SCN_MEM_16BIT);
  }
  if (Alignment != 0) {
    Section->setAlignment(Align(Alignment));
  }
  getStreamer().pushSection();
  CurrentSegments.emplace_back(SegmentName, PreviousCodeMode);
  cast<MCMasmParser>(getParser()).pushSegment(SegmentName, Kind.isText());
  getStreamer().switchSection(Section);
  return false;
}

/// parseDirectiveSegmentEnd
///  ::= identifier "ends"
bool COFFMasmParser::parseDirectiveSegmentEnd(StringRef Directive, SMLoc Loc) {
  StringRef SegmentName;
  if (!getLexer().is(AsmToken::Identifier))
    return TokError("expected identifier in directive");
  SegmentName = getTok().getIdentifier();
  Lex();

  if (CurrentSegments.empty())
    return Error(Loc, "ENDS directive without matching SEGMENT");
  bool CaseSensitive =
      cast<MCMasmParser>(getParser()).isCaseSensitiveIdentifiers();
  bool Matches =
      CaseSensitive
          ? SegmentName == CurrentSegments.back().first
          : SegmentName.equals_insensitive(CurrentSegments.back().first);
  if (!Matches)
    return Error(Loc, "mismatched SEGMENT and ENDS directives");

  unsigned PreviousCodeMode = CurrentSegments.back().second;
  if (PreviousCodeMode &&
      PreviousCodeMode != getParser().getTargetParser().getCodeMode() &&
      getParser().getTargetParser().setCodeMode(PreviousCodeMode))
    return Error(Loc, "unsupported code mode in ENDS directive");
  CurrentSegments.pop_back();
  cast<MCMasmParser>(getParser()).popSegment();
  if (!getStreamer().popSection())
    llvm_unreachable("missing section saved by SEGMENT directive");
  return false;
}

/// parseDirectiveIncludelib
///  ::= "includelib" identifier
bool COFFMasmParser::parseDirectiveIncludelib(StringRef Directive, SMLoc Loc) {
  StringRef Lib;
  if (getParser().parseIdentifier(Lib))
    return TokError("expected identifier in includelib directive");

  unsigned Flags = COFF::IMAGE_SCN_MEM_PRELOAD | COFF::IMAGE_SCN_MEM_16BIT;
  getStreamer().pushSection();
  getStreamer().switchSection(getContext().getCOFFSection(
      ".drectve", Flags, "", (COFF::COMDATType)(0)));
  getStreamer().emitBytes("/DEFAULTLIB:");
  getStreamer().emitBytes(Lib);
  getStreamer().emitBytes(" ");
  getStreamer().popSection();
  return false;
}

/// parseDirectiveOption
///  ::= "option" option-list
bool COFFMasmParser::parseDirectiveCpu(StringRef Directive, SMLoc Loc) {
  unsigned Flags = StringSwitch<unsigned>(Directive)
                       .CaseLower(".386", 0x0D0F)
                       .CaseLower(".386p", 0x0D8F)
                       .CaseLower(".486", 0x0D1F)
                       .CaseLower(".486p", 0x0D9F)
                       .CaseLower(".586", 0x0D3F)
                       .CaseLower(".586p", 0x0DBF)
                       .CaseLower(".686", 0x0D5F)
                       .CaseLower(".686p", 0x0DDF)
                       .Default(0x0D0F);
  cast<MCMasmParser>(getParser()).setCpuFlags(Flags);
  return IgnoreDirective(Directive, Loc);
}

bool COFFMasmParser::parseDirectiveModel(StringRef Directive, SMLoc Loc) {
  unsigned Model = 7;
  unsigned Interface = 0;
  MasmCallingConv CC = MasmCallingConv::None;
  if (getTok().is(AsmToken::Identifier)) {
    StringRef ModelStr = getTok().getIdentifier();
    Model = StringSwitch<unsigned>(ModelStr)
                .CaseLower("tiny", 1)
                .CaseLower("small", 2)
                .CaseLower("compact", 3)
                .CaseLower("medium", 4)
                .CaseLower("large", 5)
                .CaseLower("huge", 6)
                .CaseLower("flat", 7)
                .Default(7);
    Lex();
    while (parseOptionalToken(AsmToken::Comma)) {
      if (!getTok().is(AsmToken::Identifier))
        break;
      StringRef Opt = getTok().getIdentifier();
      unsigned Lang = StringSwitch<unsigned>(Opt)
                          .CaseLower("c", 1)
                          .CaseLower("syscall", 2)
                          .CaseLower("stdcall", 3)
                          .CaseLower("pascal", 4)
                          .CaseLower("fortran", 5)
                          .CaseLower("basic", 6)
                          .Default(0);
      if (Lang != 0) {
        Interface = Lang;
        if (auto ParsedCC =
                cast<MCMasmParser>(getParser()).parseCallingConvKeyword(Opt))
          CC = *ParsedCC;
      }
      Lex();
    }
  }
  auto &MasmP = cast<MCMasmParser>(getParser());
  MasmP.setMemoryModel(Model, Interface);
  if (Model == 7)
    MasmP.setFlatModelAssumptions();
  if (Interface != 0)
    MasmP.setDefaultCallingConv(CC);
  return IgnoreDirective(Directive, Loc);
}

bool COFFMasmParser::parseDirectiveOption(StringRef Directive, SMLoc Loc) {
  auto &MasmP = cast<MCMasmParser>(getParser());
  auto parseOption = [&]() -> bool {
    StringRef Option;
    if (getParser().parseIdentifier(Option))
      return TokError("expected identifier for option name");
    if (Option.equals_insensitive("prologue")) {
      StringRef MacroId;
      if (parseToken(AsmToken::Colon) || getParser().parseIdentifier(MacroId))
        return TokError("expected :macroId after OPTION PROLOGUE");
      if (MacroId.equals_insensitive("none")) {
        MasmP.setPrologueEnabled(false);
        return false;
      }
      if (MacroId.equals_insensitive("prologuedef")) {
        MasmP.setPrologueEnabled(true);
        return false;
      }
      return TokError("OPTION PROLOGUE is currently unsupported");
    }
    if (Option.equals_insensitive("epilogue")) {
      StringRef MacroId;
      if (parseToken(AsmToken::Colon) || getParser().parseIdentifier(MacroId))
        return TokError("expected :macroId after OPTION EPILOGUE");
      if (MacroId.equals_insensitive("none")) {
        MasmP.setEpilogueEnabled(false);
        return false;
      }
      if (MacroId.equals_insensitive("epiloguedef")) {
        MasmP.setEpilogueEnabled(true);
        return false;
      }
      return TokError("OPTION EPILOGUE is currently unsupported");
    }
    if (Option.equals_insensitive("dotname")) {
      MasmP.setDotName(true);
      return false;
    }
    if (Option.equals_insensitive("nodotname")) {
      MasmP.setDotName(false);
      return false;
    }
    if (Option.equals_insensitive("scoped")) {
      MasmP.setScopedLabels(true);
      return false;
    }
    if (Option.equals_insensitive("noscoped")) {
      MasmP.setScopedLabels(false);
      return false;
    }
    if (Option.equals_insensitive("casemap")) {
      StringRef Mode;
      if (parseToken(AsmToken::Colon) || getParser().parseIdentifier(Mode))
        return TokError("expected :mode after OPTION CASEMAP");
      if (Mode.equals_insensitive("none")) {
        MasmP.setCaseMap(MasmCaseMap::None);
        return false;
      }
      if (Mode.equals_insensitive("all")) {
        MasmP.setCaseMap(MasmCaseMap::All);
        return false;
      }
      if (Mode.equals_insensitive("notpublic")) {
        MasmP.setCaseMap(MasmCaseMap::NotPublic);
        return false;
      }
      return TokError("invalid OPTION CASEMAP mode '" + Mode + "'");
    }
    if (Option.equals_insensitive("proc")) {
      StringRef Vis;
      if (parseToken(AsmToken::Colon) || getParser().parseIdentifier(Vis))
        return TokError("expected :visibility after OPTION PROC");
      if (Vis.equals_insensitive("public") || Vis.equals_insensitive("export")) {
        MasmP.setDefaultProcPublic(true);
        return false;
      }
      if (Vis.equals_insensitive("private")) {
        MasmP.setDefaultProcPublic(false);
        return false;
      }
      return TokError("invalid OPTION PROC visibility '" + Vis + "'");
    }
    if (Option.equals_insensitive("nokeyword")) {
      if (parseToken(AsmToken::Colon))
        return TokError("expected :<keywords> after OPTION NOKEYWORD");
      std::string Keywords;
      if (getTok().isNot(AsmToken::Less) ||
          getParser().parseAngleBracketString(Keywords))
        return TokError("expected <keywords> after OPTION NOKEYWORD:");
      StringRef Remaining(Keywords);
      while (!Remaining.empty()) {
        Remaining = Remaining.ltrim(" \t,");
        if (Remaining.empty())
          break;
        size_t End = Remaining.find_first_of(" \t,");
        StringRef KW = Remaining.slice(0, End);
        MasmP.disableKeyword(KW);
        Remaining = (End == StringRef::npos) ? StringRef() : Remaining.substr(End);
      }
      return false;
    }
    if (Option.equals_insensitive("language")) {
      StringRef Lang;
      if (parseToken(AsmToken::Colon) || getParser().parseIdentifier(Lang))
        return TokError("expected :language after OPTION LANGUAGE");
      MasmCallingConv CC =
          StringSwitch<MasmCallingConv>(Lang)
              .CaseLower("c", MasmCallingConv::C)
              .CaseLower("syscall", MasmCallingConv::Syscall)
              .CaseLower("stdcall", MasmCallingConv::Stdcall)
              .CaseLower("pascal", MasmCallingConv::Pascal)
              .CaseLower("fortran", MasmCallingConv::Fortran)
              .CaseLower("basic", MasmCallingConv::Basic)
              .CaseLower("fastcall", MasmCallingConv::Fastcall)
              .Default(MasmCallingConv::None);
      if (CC == MasmCallingConv::None)
        return TokError("invalid OPTION LANGUAGE '" + Lang + "'");
      MasmP.setDefaultCallingConv(CC);
      return false;
    }
    if (Option.equals_insensitive("oldstructs") ||
        Option.equals_insensitive("nooldstructs") ||
        Option.equals_insensitive("oldmacros") ||
        Option.equals_insensitive("nooldmacros") ||
        Option.equals_insensitive("expr32") ||
        Option.equals_insensitive("expr16") ||
        Option.equals_insensitive("ljmp") ||
        Option.equals_insensitive("noljmp") ||
        Option.equals_insensitive("m510") ||
        Option.equals_insensitive("nom510") ||
        Option.equals_insensitive("readonly") ||
        Option.equals_insensitive("noreadonly") ||
        Option.equals_insensitive("emulator") ||
        Option.equals_insensitive("noemulator") ||
        Option.equals_insensitive("nosignextend")) {
      return false;
    }
    if (Option.equals_insensitive("offset") ||
        Option.equals_insensitive("segment") ||
        Option.equals_insensitive("setif2")) {
      if (parseToken(AsmToken::Colon))
        return TokError("expected :value after OPTION " + Option);
      if (getTok().is(AsmToken::Identifier) || getTok().is(AsmToken::Integer)) {
        Lex();
        return false;
      }
      return TokError("expected value after OPTION " + Option + ":");
    }
    return TokError("OPTION '" + Option + "' is currently unsupported");
  };

  if (parseMany(parseOption))
    return addErrorSuffix(" in OPTION directive");
  return false;
}

/// parseDirectiveProc
/// TODO(epastor): Implement parameters and other attributes.
/// Partially from
/// https://learn.microsoft.com/en-us/cpp/assembler/masm/proc?view=msvc-170
///  ::= label "proc" [[distance]] [[visibility]] [["frame"]]
///          statements
///      label "endproc"
bool COFFMasmParser::parseDirectiveProc(StringRef Directive, SMLoc Loc) {
  if (!getStreamer().getCurrentFragment())
    return Error(getTok().getLoc(), "expected section directive");

  auto &MasmP = cast<MCMasmParser>(getParser());
  StringRef DisplayName = getTok().getString();
  if (!MasmP.isDotName() && DisplayName.starts_with("."))
    return Error(getTok().getLoc(),
                 "leading '.' in identifier '" + DisplayName +
                     "' requires OPTION DOTNAME");
  StringRef ProcName;
  if (getParser().parseIdentifier(ProcName))
    return Error(Loc, "expected identifier for procedure");
  if (getLexer().is(AsmToken::Identifier)) {
    StringRef nextVal = getTok().getString();
    SMLoc nextLoc = getTok().getLoc();
    if (nextVal.equals_insensitive("far")) {
      // TODO(epastor): Handle far procedure definitions.
      Lex();
      return Error(nextLoc, "far procedure definitions not yet supported");
    }
    if (nextVal.equals_insensitive("near")) {
      Lex();
    }
  }

  MasmCallingConv ExplicitCC = MasmCallingConv::None;
  bool HasExplicitCC = false;
  if (getLexer().is(AsmToken::Identifier)) {
    if (auto ParsedCC = MasmP.parseCallingConvKeyword(getTok().getString())) {
      ExplicitCC = *ParsedCC;
      HasExplicitCC = true;
      Lex();
    }
  }

  bool External = MasmP.isDefaultProcPublic();
  if (getLexer().is(AsmToken::Identifier)) {
    StringRef nextVal = getTok().getString();
    SMLoc nextLoc = getTok().getLoc();
    if (nextVal.equals_insensitive("public")) {
      Lex();
      External = true;
    } else if (nextVal.equals_insensitive("private")) {
      Lex();
      External = false;
    } else if (nextVal.equals_insensitive("export")) {
      // TODO(xfding): Emit export visibility.
      Lex();
      return Error(nextLoc, "export procedure definitions not yet supported");
    }
  }

  bool Framed = false;
  MCSymbol *Handler = nullptr;
  if (getLexer().is(AsmToken::Identifier) &&
      getTok().getString().equals_insensitive("frame")) {
    Lex();
    if (parseOptionalToken(AsmToken::Colon) && getParser().parseSymbol(Handler))
      return Error(getTok().getLoc(),
                   "expected exception handler after FRAME:");
    Framed = true;
  }

  // Optional USES reg1 [reg2 ...]
  SmallVector<MCRegister, 4> UsesRegs;
  if (getLexer().is(AsmToken::Identifier) &&
      getTok().getString().equals_insensitive("uses")) {
    if (Framed)
      return Error(getTok().getLoc(),
                   "USES is not allowed in a PROC FRAME procedure");
    Lex();
    bool Is64Bit = getContext().getTargetTriple().isArch64Bit();
    auto isPushableGPR = [Is64Bit](StringRef Name) {
      bool Is16 = StringSwitch<bool>(Name)
                      .CasesLower({"ax", "bx", "cx", "dx", "si", "di", "bp",
                                   "sp"},
                                  true)
                      .Default(false);
      if (Is16)
        return true;
      if (Is64Bit)
        return StringSwitch<bool>(Name)
            .CasesLower({"rax", "rbx", "rcx", "rdx", "rsi", "rdi", "rbp", "rsp",
                         "r8", "r9", "r10", "r11", "r12", "r13", "r14", "r15",
                         "r8w", "r9w", "r10w", "r11w", "r12w", "r13w", "r14w",
                         "r15w"},
                        true)
            .Default(false);
      return StringSwitch<bool>(Name)
          .CasesLower({"eax", "ebx", "ecx", "edx", "esi", "edi", "ebp", "esp"},
                      true)
          .Default(false);
    };
    while (getLexer().is(AsmToken::Identifier)) {
      // Stop if this identifier starts a typed parameter ("name:type").
      if (getParser().getLexer().peekTok().is(AsmToken::Colon))
        break;
      SMLoc RegTokLoc = getTok().getLoc();
      StringRef RegName = getTok().getString();
      MCRegister Reg;
      SMLoc RegStart, RegEnd;
      if (!getParser().getTargetParser().tryParseRegister(Reg, RegStart, RegEnd)
               .isSuccess())
        return Error(RegTokLoc, "expected register in USES list");
      if (!isPushableGPR(RegName))
        return Error(RegTokLoc,
                     "invalid register '" + RegName + "' in USES list");
      UsesRegs.push_back(Reg);
    }
  }

  // Optional parameter list: [, ] name[:type] [, name[:type]]*
  struct ParsedParam {
    std::string Name;
    AsmTypeInfo Type;
    bool IsVararg = false;
  };
  SmallVector<ParsedParam, 8> Params;
  bool HasParamComma = parseOptionalToken(AsmToken::Comma);
  if (HasParamComma ||
      (getLexer().is(AsmToken::Identifier) &&
       getParser().getLexer().peekTok().is(AsmToken::Colon))) {
    unsigned WordSize = getContext().getTargetTriple().isArch64Bit() ? 8 : 4;
    while (true) {
      StringRef ParamName;
      SMLoc ParamLoc = getTok().getLoc();
      if (getParser().parseIdentifier(ParamName))
        return Error(ParamLoc, "expected parameter name in PROC directive");

      AsmTypeInfo ParamType;
      ParamType.Name = (WordSize == 8) ? "qword" : "dword";
      ParamType.Size = WordSize;
      ParamType.ElementSize = WordSize;
      ParamType.Length = 1;
      bool IsVararg = false;

      if (parseOptionalToken(AsmToken::Colon)) {
        if (getTok().is(AsmToken::Identifier) &&
            getTok().getIdentifier().equals_insensitive("vararg")) {
          Lex();
          IsVararg = true;
        } else {
          bool HasDataType = false;
          if (MasmP.parseTypeSpecifier(ParamType, HasDataType,
                                       /*AllowAbs=*/false))
            return addErrorSuffix(" in PROC parameter list");
          if (!HasDataType || ParamType.Size == 0) {
            ParamType.Size = WordSize;
            ParamType.ElementSize = WordSize;
            ParamType.Length = 1;
          }
        }
      }

      Params.push_back(ParsedParam{ParamName.str(), ParamType, IsVararg});
      if (!parseOptionalToken(AsmToken::Comma))
        break;
    }
  }

  if (parseEOL())
    return addErrorSuffix(" in '" + Twine(Directive) + "' directive");

  MasmCallingConv PendingCC = MasmCallingConv::None;
  bool PendingHasExplicitCC = false;
  bool WasPendingPublic =
      MasmP.consumePendingPublic(ProcName, &PendingCC, &PendingHasExplicitCC);
  if (WasPendingPublic)
    External = true;

  MasmCallingConv EffectiveCC =
      HasExplicitCC ? ExplicitCC
                    : (WasPendingPublic && PendingHasExplicitCC
                           ? PendingCC
                           : MasmP.getDefaultCallingConv());

  unsigned WordSize = getContext().getTargetTriple().isArch64Bit() ? 8 : 4;
  unsigned ParamBytes = 0;
  SmallVector<unsigned, 8> SlotSizes;
  for (const ParsedParam &P : Params) {
    unsigned Slot =
        P.IsVararg ? 0 : std::max<unsigned>(WordSize, alignTo(P.Type.Size, WordSize));
    SlotSizes.push_back(Slot);
    ParamBytes += Slot;
  }

  std::optional<unsigned> DecorateBytes;
  if (EffectiveCC == MasmCallingConv::Stdcall ||
      EffectiveCC == MasmCallingConv::Fastcall)
    DecorateBytes = ParamBytes;

  MCSymbol *Sym =
      MasmP.getOrCreateDecoratedSymbol(ProcName, EffectiveCC, DecorateBytes);

  // Define symbol as simple function
  auto *COFFSym = static_cast<MCSymbolCOFF *>(Sym);
  COFFSym->setExternal(COFFSym->isExternal() || External);
  COFFSym->setType(COFF::IMAGE_SYM_DTYPE_FUNCTION
                   << COFF::SCT_COMPLEX_TYPE_SHIFT);

  if (Framed) {
    getStreamer().emitWinCFIStartProc(Sym, Loc);
    if (Handler)
      getStreamer().emitWinEHHandler(Handler, /*Unwind=*/true,
                                     /*Except=*/true, Loc);
  }
  getStreamer().emitLabel(Sym, Loc);

  CurrentProcedures.push_back(ProcName);
  CurrentProceduresFramed.push_back(Framed);
  CurrentProceduresHasHandler.push_back(Handler != nullptr);
  CurrentProceduresHasV2Epilog.push_back(false);
  MasmP.enterProcedure(Sym, DisplayName, Loc);
  MasmP.setProcedureFrame(EffectiveCC, ParamBytes, !Params.empty(), UsesRegs,
                          Framed);

  MasmProtoInfo ProcProto;
  ProcProto.Name = ProcName.str();
  ProcProto.CallingConv = EffectiveCC;
  ProcProto.ParamBytes = ParamBytes;
  for (size_t I = 0; I < Params.size(); ++I) {
    if (Params[I].IsVararg)
      ProcProto.IsVararg = true;
    else
      ProcProto.ParamSizes.push_back(SlotSizes[I]);
  }
  MasmP.registerPrototype(ProcProto, /*RegisterExternDef=*/false);

  int64_t BaseParamOffset = WordSize * 2; // [ebp+8] on x86, [rbp+16] on x64
  bool ReverseArgs = (EffectiveCC == MasmCallingConv::Pascal ||
                      EffectiveCC == MasmCallingConv::Basic ||
                      EffectiveCC == MasmCallingConv::Fortran);
  if (ReverseArgs) {
    int64_t CurOffset = BaseParamOffset;
    for (size_t I = Params.size(); I > 0; --I) {
      MasmP.addProcedureParam(Params[I - 1].Name, Params[I - 1].Type, CurOffset);
      CurOffset += SlotSizes[I - 1];
    }
  } else {
    int64_t CurOffset = BaseParamOffset;
    for (size_t I = 0; I < Params.size(); ++I) {
      MasmP.addProcedureParam(Params[I].Name, Params[I].Type, CurOffset);
      CurOffset += SlotSizes[I];
    }
  }
  return false;
}
bool COFFMasmParser::parseDirectiveEndProc(StringRef Directive, SMLoc Loc) {
  StringRef Label;
  SMLoc LabelLoc = getTok().getLoc();
  if (getParser().parseIdentifier(Label))
    return Error(LabelLoc, "expected identifier for procedure end");

  if (CurrentProcedures.empty())
    return Error(Loc, "endp outside of procedure block");
  bool CaseSensitive =
      cast<MCMasmParser>(getParser()).isCaseSensitiveIdentifiers();
  bool Matches =
      CaseSensitive
          ? CurrentProcedures.back() == Label
          : CurrentProcedures.back().equals_insensitive(Label);
  if (!Matches)
    return Error(LabelLoc, "endp does not match current procedure '" +
                               CurrentProcedures.back() + "'");

  bool MissingEndProlog = false;
  if (CurrentProceduresFramed.back()) {
    if (!getStreamer().isWinCFIPrologEnded())
      MissingEndProlog = true;
    if (CurrentProceduresHasHandler.back()) {
      // Match ml64.exe: PROC FRAME:<handler> always appends a 4-byte zero
      // HandlerData word after the exception handler RVA in .xdata so the
      // following function's UNWIND_INFO is never aliased as HandlerData.
      MCSection *TextSec = getStreamer().getCurrentSectionOnly();
      getStreamer().emitWinEHHandlerData(Loc);
      getStreamer().emitInt32(0);
      getStreamer().switchSection(TextSec);
    }
    getStreamer().emitWinCFIEndProc(Loc);
  }
  cast<MCMasmParser>(getParser()).exitProcedure();
  CurrentProcedures.pop_back();
  CurrentProceduresFramed.pop_back();
  CurrentProceduresHasHandler.pop_back();
  CurrentProceduresHasV2Epilog.pop_back();
  if (MissingEndProlog)
    return Error(Loc, "Missing .ENDPROLOG");
  if (parseEOL())
    return addErrorSuffix(" in '" + Twine(Directive) + "' directive");
  return false;
}

bool COFFMasmParser::parseDirectiveProto(StringRef Directive, SMLoc Loc) {
  auto &MasmP = cast<MCMasmParser>(getParser());
  StringRef ProtoName;
  if (getParser().parseIdentifier(ProtoName))
    return Error(Loc, "expected identifier for PROTO");

  // Optional NEAR / FAR distance.
  if (getLexer().is(AsmToken::Identifier)) {
    StringRef TokStr = getTok().getString();
    if (TokStr.equals_insensitive("near") || TokStr.equals_insensitive("far") ||
        TokStr.equals_insensitive("near16") ||
        TokStr.equals_insensitive("near32") ||
        TokStr.equals_insensitive("far16") ||
        TokStr.equals_insensitive("far32"))
      Lex();
  }

  // Optional calling convention.
  MasmCallingConv EffectiveCC = MasmP.getDefaultCallingConv();
  if (getLexer().is(AsmToken::Identifier)) {
    if (auto ParsedCC = MasmP.parseCallingConvKeyword(getTok().getString())) {
      EffectiveCC = *ParsedCC;
      Lex();
    }
  }

  // Optional parameter list: [, ] [name]:type [, [name]:type]*
  parseOptionalToken(AsmToken::Comma);
  unsigned WordSize = getContext().getTargetTriple().isArch64Bit() ? 8 : 4;
  MasmProtoInfo Proto;
  Proto.Name = ProtoName.str();
  Proto.CallingConv = EffectiveCC;

  while (!getLexer().is(AsmToken::EndOfStatement) &&
         !getLexer().is(AsmToken::Eof)) {
    // Optional parameter name before ':'.
    if (getLexer().is(AsmToken::Identifier) &&
        getParser().getLexer().peekTok().is(AsmToken::Colon))
      Lex();
    if (parseToken(AsmToken::Colon))
      return addErrorSuffix(" in PROTO parameter list");

    if (getLexer().is(AsmToken::Identifier) &&
        getTok().getIdentifier().equals_insensitive("vararg")) {
      Lex();
      Proto.IsVararg = true;
    } else {
      AsmTypeInfo ParamType;
      bool HasDataType = false;
      if (MasmP.parseTypeSpecifier(ParamType, HasDataType, /*AllowAbs=*/false))
        return addErrorSuffix(" in PROTO parameter list");
      unsigned Sz = (HasDataType && ParamType.Size > 0) ? ParamType.Size
                                                        : WordSize;
      unsigned Slot = std::max<unsigned>(WordSize, alignTo(Sz, WordSize));
      Proto.ParamSizes.push_back(Slot);
      Proto.ParamBytes += Slot;
    }
    if (!parseOptionalToken(AsmToken::Comma))
      break;
  }

  if (parseEOL())
    return addErrorSuffix(" in '" + Twine(Directive) + "' directive");

  MasmP.registerPrototype(Proto, /*RegisterExternDef=*/true);
  return false;
}

static void appendMasmToken(std::string &Out, const AsmToken &Tok,
                            bool &NeedSpace) {
  StringRef S = Tok.getString();
  bool NoSpaceBefore = Tok.is(AsmToken::RParen) || Tok.is(AsmToken::RBrac) ||
                       Tok.is(AsmToken::Dot) || Tok.is(AsmToken::Colon);
  if (NeedSpace && !NoSpaceBefore)
    Out.push_back(' ');
  Out.append(S.data(), S.size());
  NeedSpace = !(Tok.is(AsmToken::LParen) || Tok.is(AsmToken::LBrac) ||
                Tok.is(AsmToken::Dot) || Tok.is(AsmToken::Colon));
}

static bool stripAddrPrefix(StringRef Expr, StringRef &Inner) {
  if (Expr.size() > 5 && Expr.take_front(5).equals_insensitive("addr ")) {
    Inner = Expr.drop_front(5).trim();
    return true;
  }
  return false;
}

static bool exprMentionsAnyReg(StringRef Expr, ArrayRef<StringRef> Regs) {
  auto isIdentChar = [](char C) {
    return isAlnum(C) || C == '_' || C == '$' || C == '@' || C == '?';
  };
  size_t I = 0;
  while (I < Expr.size()) {
    if (!isIdentChar(Expr[I])) {
      ++I;
      continue;
    }
    size_t Start = I;
    while (I < Expr.size() && isIdentChar(Expr[I]))
      ++I;
    StringRef Word = Expr.slice(Start, I);
    for (StringRef Reg : Regs)
      if (Word.equals_insensitive(Reg))
        return true;
  }
  return false;
}

bool COFFMasmParser::parseDirectiveInvoke(StringRef Directive, SMLoc Loc) {
  if (getContext().getTargetTriple().isArch64Bit())
    return Error(Loc, "INVOKE directive is not supported in 64-bit mode");

  auto &MasmP = cast<MCMasmParser>(getParser());

  // Collect comma-separated arguments (arg 0 is the call target).
  SmallVector<std::string, 8> RawArgs;
  std::string Current;
  unsigned ParenDepth = 0;
  unsigned BrackDepth = 0;
  bool NeedSpace = false;

  while (!getLexer().is(AsmToken::EndOfStatement) &&
         !getLexer().is(AsmToken::Eof)) {
    const AsmToken &Tok = getTok();
    if (ParenDepth == 0 && BrackDepth == 0 && Tok.is(AsmToken::Comma)) {
      RawArgs.push_back(StringRef(Current).trim().str());
      Current.clear();
      NeedSpace = false;
      Lex();
      continue;
    }
    if (Tok.is(AsmToken::LParen))
      ++ParenDepth;
    else if (Tok.is(AsmToken::RParen) && ParenDepth > 0)
      --ParenDepth;
    else if (Tok.is(AsmToken::LBrac))
      ++BrackDepth;
    else if (Tok.is(AsmToken::RBrac) && BrackDepth > 0)
      --BrackDepth;

    appendMasmToken(Current, Tok, NeedSpace);
    Lex();
  }
  if (!StringRef(Current).trim().empty())
    RawArgs.push_back(StringRef(Current).trim().str());

  if (RawArgs.empty())
    return Error(Loc, "expected target procedure in INVOKE directive");

  SMLoc ResumeLoc = getTok().getLoc();
  StringRef Target = RawArgs[0];
  ArrayRef<std::string> CallArgs(RawArgs.data() + 1, RawArgs.size() - 1);

  MasmProtoInfo Proto;
  bool HasProto = MasmP.lookupPrototype(Target, Proto);
  MasmCallingConv CC =
      HasProto ? Proto.CallingConv : MasmP.getDefaultCallingConv();
  bool IsVararg = HasProto && Proto.IsVararg;

  bool PushLeftToRight = (CC == MasmCallingConv::Pascal ||
                          CC == MasmCallingConv::Basic ||
                          CC == MasmCallingConv::Fortran);
  bool IsFastcall = (CC == MasmCallingConv::Fastcall);
  bool CallerCleanup =
      IsVararg || CC == MasmCallingConv::C || CC == MasmCallingConv::Syscall ||
      CC == MasmCallingConv::None;

  auto IsFrameOrBracketAddr = [&](StringRef Expr) {
    if (Expr.contains('['))
      return true;
    size_t End = Expr.find_first_of(".[+- \t");
    StringRef Base = Expr.slice(0, End);
    MasmFrameVar FVar;
    return MasmP.lookupFrameVar(Base, FVar);
  };

  std::string Gen;
  raw_string_ostream OS(Gen);
  unsigned PushedBytes = 0;

  auto EmitPushArg = [&](StringRef Arg) {
    StringRef Trimmed = Arg.trim();
    StringRef Inner;
    if (stripAddrPrefix(Trimmed, Inner)) {
      if (IsFrameOrBracketAddr(Inner)) {
        OS << "lea eax, " << Inner << "\n";
        OS << "push eax\n";
      } else {
        OS << "push OFFSET " << Inner << "\n";
      }
      PushedBytes += 4;
      return;
    }
    OS << "push " << Trimmed << "\n";
    PushedBytes += 4;
  };

  auto EmitRegArg = [&](StringRef RegName, StringRef Arg) {
    StringRef Trimmed = Arg.trim();
    StringRef Inner;
    if (stripAddrPrefix(Trimmed, Inner)) {
      if (IsFrameOrBracketAddr(Inner))
        OS << "lea " << RegName << ", " << Inner << "\n";
      else
        OS << "mov " << RegName << ", OFFSET " << Inner << "\n";
      return;
    }
    if (!Trimmed.equals_insensitive(RegName))
      OS << "mov " << RegName << ", " << Trimmed << "\n";
  };

  if (IsFastcall) {
    // Push arguments 2..N-1 right-to-left, then load arg 0 -> ecx, arg 1 -> edx
    // without clobbering a register still referenced by the other argument.
    for (size_t I = CallArgs.size(); I > 2; --I)
      EmitPushArg(CallArgs[I - 1]);
    if (CallArgs.size() >= 2) {
      StringRef A0 = StringRef(CallArgs[0]).trim();
      StringRef A1 = StringRef(CallArgs[1]).trim();
      static const StringRef EdxRegs[] = {"edx", "dx", "dl", "dh"};
      static const StringRef EcxRegs[] = {"ecx", "cx", "cl", "ch"};
      static const StringRef EaxRegs[] = {"eax", "ax", "al", "ah"};
      bool A0UsesEdx = exprMentionsAnyReg(A0, EdxRegs);
      bool A1UsesEcx = exprMentionsAnyReg(A1, EcxRegs);
      if (!A0UsesEdx) {
        EmitRegArg("edx", A1);
        EmitRegArg("ecx", A0);
      } else if (!A1UsesEcx) {
        EmitRegArg("ecx", A0);
        EmitRegArg("edx", A1);
      } else if (A0.equals_insensitive("edx") && A1.equals_insensitive("ecx")) {
        OS << "xchg ecx, edx\n";
      } else if (!exprMentionsAnyReg(A1, EaxRegs)) {
        EmitRegArg("eax", A0);
        EmitRegArg("edx", A1);
        OS << "mov ecx, eax\n";
      } else {
        OS << "push eax\n";
        EmitRegArg("eax", A0);
        OS << "xchg eax, [esp]\n";
        EmitRegArg("edx", A1);
        OS << "pop ecx\n";
      }
    } else if (CallArgs.size() == 1) {
      EmitRegArg("ecx", CallArgs[0]);
    }
  } else if (PushLeftToRight) {
    for (size_t I = 0; I < CallArgs.size(); ++I)
      EmitPushArg(CallArgs[I]);
  } else {
    for (size_t I = CallArgs.size(); I > 0; --I)
      EmitPushArg(CallArgs[I - 1]);
  }

  OS << "call " << Target << "\n";
  if (CallerCleanup && PushedBytes > 0)
    OS << "add esp, " << PushedBytes << "\n";

  MasmP.injectGeneratedSource(Gen, ResumeLoc, "<invoke>");
  return false;
}

bool COFFMasmParser::collectHllConditionTokens(SmallVectorImpl<AsmToken> &Toks,
                                               SMLoc &ResumeLoc) {
  while (!getLexer().is(AsmToken::EndOfStatement) &&
         !getLexer().is(AsmToken::Eof)) {
    Toks.push_back(getTok());
    Lex();
  }
  ResumeLoc = getTok().getLoc();
  return false;
}

bool COFFMasmParser::emitHllCondition(ArrayRef<AsmToken> Toks, SMLoc ErrLoc,
                                      StringRef TargetLabel, bool BranchOnTrue,
                                      raw_ostream &OS) {
  auto &MasmP = cast<MCMasmParser>(getParser());

  struct CondParser {
    COFFMasmParser &Self;
    MCMasmParser &MasmP;
    ArrayRef<AsmToken> Toks;
    size_t Pos = 0;
    SMLoc ErrLoc;

    bool atEnd() const { return Pos >= Toks.size(); }
    const AsmToken &cur() const { return Toks[Pos]; }

    static bool isFlagIdent(StringRef S, StringRef &TrueJmp,
                            StringRef &FalseJmp) {
      if (S.equals_insensitive("carry?") || S.equals_insensitive("carry")) {
        TrueJmp = "jc";
        FalseJmp = "jnc";
        return true;
      }
      if (S.equals_insensitive("zero?") || S.equals_insensitive("zero")) {
        TrueJmp = "jz";
        FalseJmp = "jnz";
        return true;
      }
      if (S.equals_insensitive("sign?") || S.equals_insensitive("sign")) {
        TrueJmp = "js";
        FalseJmp = "jns";
        return true;
      }
      if (S.equals_insensitive("overflow?") ||
          S.equals_insensitive("overflow")) {
        TrueJmp = "jo";
        FalseJmp = "jno";
        return true;
      }
      if (S.equals_insensitive("parity?") || S.equals_insensitive("parity")) {
        TrueJmp = "jp";
        FalseJmp = "jnp";
        return true;
      }
      return false;
    }

    static bool isCmpOp(AsmToken::TokenKind K) {
      switch (K) {
      case AsmToken::EqualEqual:
      case AsmToken::ExclaimEqual:
      case AsmToken::Less:
      case AsmToken::LessEqual:
      case AsmToken::Greater:
      case AsmToken::GreaterEqual:
      case AsmToken::Amp:
        return true;
      default:
        return false;
      }
    }

    // Check if an upcoming '(' starts a grouped boolean sub-expression rather
    // than an arithmetic/cast operand.
    bool isBoolGroupLParen(size_t StartIdx) const {
      if (StartIdx >= Toks.size() || !Toks[StartIdx].is(AsmToken::LParen))
        return false;
      unsigned Depth = 0;
      for (size_t I = StartIdx; I < Toks.size(); ++I) {
        if (Toks[I].is(AsmToken::LParen))
          ++Depth;
        else if (Toks[I].is(AsmToken::RParen)) {
          if (--Depth == 0)
            return false;
        } else if (Depth == 1) {
          if (Toks[I].is(AsmToken::AmpAmp) || Toks[I].is(AsmToken::PipePipe) ||
              Toks[I].is(AsmToken::Exclaim) || isCmpOp(Toks[I].getKind()))
            return true;
          if (Toks[I].is(AsmToken::Identifier)) {
            StringRef TJ, FJ;
            StringRef Str = Toks[I].getString();
            if (Str.ends_with("?") && isFlagIdent(Str, TJ, FJ))
              return true;
            if (I + 1 < Toks.size() && Toks[I + 1].is(AsmToken::Question) &&
                isFlagIdent(Str, TJ, FJ))
              return true;
          }
        }
      }
      return false;
    }

    std::string formatOperand(ArrayRef<AsmToken> Slice, bool &IsSigned,
                              bool &IsSingleReg) {
      IsSingleReg = false;
      size_t Start = 0;
      std::string CastPrefix;
      // Handle leading signed cast: SBYTE PTR / SWORD PTR / SDWORD PTR.
      if (Slice.size() >= 2 && Slice[0].is(AsmToken::Identifier) &&
          Slice[1].is(AsmToken::Identifier) &&
          Slice[1].getString().equals_insensitive("ptr")) {
        StringRef Ty = Slice[0].getString();
        if (Ty.equals_insensitive("sbyte")) {
          IsSigned = true;
          CastPrefix = "BYTE PTR ";
          Start = 2;
        } else if (Ty.equals_insensitive("sword")) {
          IsSigned = true;
          CastPrefix = "WORD PTR ";
          Start = 2;
        } else if (Ty.equals_insensitive("sdword")) {
          IsSigned = true;
          CastPrefix = "DWORD PTR ";
          Start = 2;
        }
      }

      // Build operand string from Slice[Start..].
      std::string Out;
      bool NeedSpace = false;
      for (size_t I = Start; I < Slice.size(); ++I)
        appendMasmToken(Out, Slice[I], NeedSpace);

      // Check if remaining operand is a single GP register.
      if (Slice.size() - Start == 1 && Slice[Start].is(AsmToken::Identifier)) {
        StringRef R = Slice[Start].getString();
        if (StringSwitch<bool>(R)
                .CasesLower({"al", "ah", "bl", "bh", "cl", "ch", "dl", "dh",
                             "ax", "bx", "cx", "dx", "si", "di", "bp", "sp",
                             "eax", "ebx", "ecx", "edx", "esi", "edi", "ebp",
                             "esp"},
                            true)
                .Default(false)) {
          IsSingleReg = true;
          // Strip "DWORD PTR " from a bare register operand ("SDWORD PTR eax").
          return Out;
        }
        // Check if this identifier is a signed frame variable.
        MasmFrameVar FVar;
        if (MasmP.lookupFrameVar(R, FVar) &&
            (FVar.Type.Name.equals_insensitive("sbyte") ||
             FVar.Type.Name.equals_insensitive("sword") ||
             FVar.Type.Name.equals_insensitive("sdword")))
          IsSigned = true;
      }

      return CastPrefix + Out;
    }

    bool parseOr(StringRef Target, bool BranchOnTrue, raw_ostream &OS) {
      size_t Start = Pos;
      // Peek if there is a top-level '||'.
      SmallVector<size_t, 4> OrPositions;
      unsigned Depth = 0;
      for (size_t I = Start; I < Toks.size(); ++I) {
        if (Toks[I].is(AsmToken::LParen))
          ++Depth;
        else if (Toks[I].is(AsmToken::RParen)) {
          if (Depth == 0)
            break;
          --Depth;
        } else if (Depth == 0 && Toks[I].is(AsmToken::PipePipe)) {
          OrPositions.push_back(I);
        }
      }
      if (OrPositions.empty())
        return parseAnd(Target, BranchOnTrue, OS);

      std::string Fallthrough;
      if (!BranchOnTrue)
        Fallthrough = Self.nextHllLabel();

      for (size_t Idx = 0; Idx <= OrPositions.size(); ++Idx) {
        bool IsLast = (Idx == OrPositions.size());
        if (BranchOnTrue) {
          if (parseAnd(Target, true, OS))
            return true;
        } else {
          if (!IsLast) {
            if (parseAnd(Fallthrough, true, OS))
              return true;
          } else {
            if (parseAnd(Target, false, OS))
              return true;
          }
        }
        if (!IsLast) {
          if (atEnd() || !cur().is(AsmToken::PipePipe))
            return Self.Error(ErrLoc, "expected '||' in HLL condition");
          ++Pos;
        }
      }
      if (!BranchOnTrue)
        OS << Fallthrough << ":\n";
      return false;
    }

    bool parseAnd(StringRef Target, bool BranchOnTrue, raw_ostream &OS) {
      size_t Start = Pos;
      SmallVector<size_t, 4> AndPositions;
      unsigned Depth = 0;
      for (size_t I = Start; I < Toks.size(); ++I) {
        if (Toks[I].is(AsmToken::LParen))
          ++Depth;
        else if (Toks[I].is(AsmToken::RParen)) {
          if (Depth == 0)
            break;
          --Depth;
        } else if (Depth == 0 && Toks[I].is(AsmToken::PipePipe)) {
          break;
        } else if (Depth == 0 && Toks[I].is(AsmToken::AmpAmp)) {
          AndPositions.push_back(I);
        }
      }
      if (AndPositions.empty())
        return parseNot(Target, BranchOnTrue, OS);

      std::string Fallthrough;
      if (BranchOnTrue)
        Fallthrough = Self.nextHllLabel();

      for (size_t Idx = 0; Idx <= AndPositions.size(); ++Idx) {
        bool IsLast = (Idx == AndPositions.size());
        if (!BranchOnTrue) {
          if (parseNot(Target, false, OS))
            return true;
        } else {
          if (!IsLast) {
            if (parseNot(Fallthrough, false, OS))
              return true;
          } else {
            if (parseNot(Target, true, OS))
              return true;
          }
        }
        if (!IsLast) {
          if (atEnd() || !cur().is(AsmToken::AmpAmp))
            return Self.Error(ErrLoc, "expected '&&' in HLL condition");
          ++Pos;
        }
      }
      if (BranchOnTrue)
        OS << Fallthrough << ":\n";
      return false;
    }

    bool parseNot(StringRef Target, bool BranchOnTrue, raw_ostream &OS) {
      if (!atEnd() && cur().is(AsmToken::Exclaim)) {
        ++Pos;
        return parseNot(Target, !BranchOnTrue, OS);
      }
      if (!atEnd() && isBoolGroupLParen(Pos)) {
        ++Pos; // consume '('
        if (parseOr(Target, BranchOnTrue, OS))
          return true;
        if (atEnd() || !cur().is(AsmToken::RParen))
          return Self.Error(ErrLoc, "expected ')' in HLL condition");
        ++Pos;
        return false;
      }
      return parseAtom(Target, BranchOnTrue, OS);
    }

    bool parseAtom(StringRef Target, bool BranchOnTrue, raw_ostream &OS) {
      if (atEnd())
        return Self.Error(ErrLoc, "expected condition expression");

      // Flag predicates: CARRY?, ZERO?, SIGN?, OVERFLOW?, PARITY?
      if (cur().is(AsmToken::Identifier)) {
        StringRef S = cur().getString();
        StringRef TrueJmp, FalseJmp;
        if (S.ends_with("?") && isFlagIdent(S, TrueJmp, FalseJmp)) {
          ++Pos;
          OS << (BranchOnTrue ? TrueJmp : FalseJmp) << " " << Target << "\n";
          return false;
        }
        if (Pos + 1 < Toks.size() && Toks[Pos + 1].is(AsmToken::Question) &&
            isFlagIdent(S, TrueJmp, FalseJmp)) {
          Pos += 2;
          OS << (BranchOnTrue ? TrueJmp : FalseJmp) << " " << Target << "\n";
          return false;
        }
      }

      // Scan operand tokens until comparison op, '&&', '||', unmatched ')', or end.
      size_t LhsStart = Pos;
      unsigned Depth = 0;
      AsmToken::TokenKind OpKind = AsmToken::Eof;
      while (Pos < Toks.size()) {
        const AsmToken &T = Toks[Pos];
        if (T.is(AsmToken::LParen) || T.is(AsmToken::LBrac))
          ++Depth;
        else if (T.is(AsmToken::RParen) || T.is(AsmToken::RBrac)) {
          if (Depth == 0)
            break;
          --Depth;
        } else if (Depth == 0) {
          if (T.is(AsmToken::AmpAmp) || T.is(AsmToken::PipePipe))
            break;
          if (isCmpOp(T.getKind())) {
            OpKind = T.getKind();
            break;
          }
        }
        ++Pos;
      }
      ArrayRef<AsmToken> LhsSlice = Toks.slice(LhsStart, Pos - LhsStart);
      if (LhsSlice.empty())
        return Self.Error(ErrLoc, "expected operand in HLL condition");

      if (OpKind == AsmToken::Eof) {
        // Bare truthiness test (e.g. ".IF eax", ".WHILE 1", ".IF 0").
        if (LhsSlice.size() == 1 && LhsSlice[0].is(AsmToken::Integer)) {
          bool NonZero = LhsSlice[0].getIntVal() != 0;
          if (NonZero == BranchOnTrue)
            OS << "jmp " << Target << "\n";
          return false;
        }
        bool IsSigned = false, IsReg = false;
        std::string Lhs = formatOperand(LhsSlice, IsSigned, IsReg);
        if (IsReg)
          OS << "test " << Lhs << ", " << Lhs << "\n";
        else
          OS << "cmp " << Lhs << ", 0\n";
        OS << (BranchOnTrue ? "jnz " : "jz ") << Target << "\n";
        return false;
      }

      ++Pos; // consume comparison operator
      size_t RhsStart = Pos;
      Depth = 0;
      while (Pos < Toks.size()) {
        const AsmToken &T = Toks[Pos];
        if (T.is(AsmToken::LParen) || T.is(AsmToken::LBrac))
          ++Depth;
        else if (T.is(AsmToken::RParen) || T.is(AsmToken::RBrac)) {
          if (Depth == 0)
            break;
          --Depth;
        } else if (Depth == 0 &&
                   (T.is(AsmToken::AmpAmp) || T.is(AsmToken::PipePipe))) {
          break;
        }
        ++Pos;
      }
      ArrayRef<AsmToken> RhsSlice = Toks.slice(RhsStart, Pos - RhsStart);
      if (RhsSlice.empty())
        return Self.Error(ErrLoc, "expected right-hand operand in HLL condition");

      bool IsSigned = false;
      bool LhsIsReg = false, RhsIsReg = false;
      std::string Lhs = formatOperand(LhsSlice, IsSigned, LhsIsReg);
      std::string Rhs = formatOperand(RhsSlice, IsSigned, RhsIsReg);

      if (OpKind == AsmToken::Amp) {
        OS << "test " << Lhs << ", " << Rhs << "\n";
        OS << (BranchOnTrue ? "jnz " : "jz ") << Target << "\n";
        return false;
      }

      OS << "cmp " << Lhs << ", " << Rhs << "\n";
      StringRef TrueJmp, FalseJmp;
      switch (OpKind) {
      case AsmToken::EqualEqual:
        TrueJmp = "je";
        FalseJmp = "jne";
        break;
      case AsmToken::ExclaimEqual:
        TrueJmp = "jne";
        FalseJmp = "je";
        break;
      case AsmToken::Less:
        TrueJmp = IsSigned ? "jl" : "jb";
        FalseJmp = IsSigned ? "jge" : "jae";
        break;
      case AsmToken::LessEqual:
        TrueJmp = IsSigned ? "jle" : "jbe";
        FalseJmp = IsSigned ? "jg" : "ja";
        break;
      case AsmToken::Greater:
        TrueJmp = IsSigned ? "jg" : "ja";
        FalseJmp = IsSigned ? "jle" : "jbe";
        break;
      case AsmToken::GreaterEqual:
        TrueJmp = IsSigned ? "jge" : "jae";
        FalseJmp = IsSigned ? "jl" : "jb";
        break;
      default:
        return Self.Error(ErrLoc, "unsupported HLL comparison operator");
      }
      OS << (BranchOnTrue ? TrueJmp : FalseJmp) << " " << Target << "\n";
      return false;
    }
  };

  CondParser CP{*this, MasmP, Toks, 0, ErrLoc};
  if (CP.parseOr(TargetLabel, BranchOnTrue, OS))
    return true;
  if (!CP.atEnd())
    return Error(ErrLoc, "unexpected trailing token in HLL condition");
  return false;
}

bool COFFMasmParser::parseHllDirectiveIf(StringRef Directive, SMLoc Loc) {
  if (getContext().getTargetTriple().isArch64Bit())
    return Error(Loc, "'.IF' directive is not supported in 64-bit mode");

  SmallVector<AsmToken, 16> Toks;
  SMLoc ResumeLoc;
  collectHllConditionTokens(Toks, ResumeLoc);

  HllBlock Block;
  Block.BlockKind = HllBlock::HK_IF;
  Block.NextLabel = nextHllLabel();
  Block.EndLabel = nextHllLabel();

  std::string Gen;
  raw_string_ostream OS(Gen);
  if (emitHllCondition(Toks, Loc, Block.NextLabel, /*BranchOnTrue=*/false, OS))
    return true;

  HllStack.push_back(std::move(Block));
  cast<MCMasmParser>(getParser()).injectGeneratedSource(Gen, ResumeLoc, "<hll>");
  return false;
}

bool COFFMasmParser::parseHllDirectiveElseIf(StringRef Directive, SMLoc Loc) {
  if (HllStack.empty() || HllStack.back().BlockKind != HllBlock::HK_IF ||
      HllStack.back().HasElse)
    return Error(Loc, "'.ELSEIF' without matching '.IF'");

  SmallVector<AsmToken, 16> Toks;
  SMLoc ResumeLoc;
  collectHllConditionTokens(Toks, ResumeLoc);

  HllBlock &Block = HllStack.back();
  std::string OldNext = Block.NextLabel;
  Block.NextLabel = nextHllLabel();

  std::string Gen;
  raw_string_ostream OS(Gen);
  OS << "jmp " << Block.EndLabel << "\n";
  OS << OldNext << ":\n";
  if (emitHllCondition(Toks, Loc, Block.NextLabel, /*BranchOnTrue=*/false, OS))
    return true;

  cast<MCMasmParser>(getParser()).injectGeneratedSource(Gen, ResumeLoc, "<hll>");
  return false;
}

bool COFFMasmParser::parseHllDirectiveElse(StringRef Directive, SMLoc Loc) {
  if (HllStack.empty() || HllStack.back().BlockKind != HllBlock::HK_IF ||
      HllStack.back().HasElse)
    return Error(Loc, "'.ELSE' without matching '.IF'");

  SMLoc ResumeLoc = getTok().getLoc();
  if (getLexer().isNot(AsmToken::EndOfStatement) &&
      getLexer().isNot(AsmToken::Eof))
    return Error(Loc, "unexpected token after '.ELSE'");

  HllBlock &Block = HllStack.back();
  Block.HasElse = true;

  std::string Gen;
  raw_string_ostream OS(Gen);
  OS << "jmp " << Block.EndLabel << "\n";
  OS << Block.NextLabel << ":\n";

  cast<MCMasmParser>(getParser()).injectGeneratedSource(Gen, ResumeLoc, "<hll>");
  return false;
}

bool COFFMasmParser::parseHllDirectiveEndIf(StringRef Directive, SMLoc Loc) {
  if (HllStack.empty() || HllStack.back().BlockKind != HllBlock::HK_IF)
    return Error(Loc, "'.ENDIF' without matching '.IF'");

  SMLoc ResumeLoc = getTok().getLoc();
  if (getLexer().isNot(AsmToken::EndOfStatement) &&
      getLexer().isNot(AsmToken::Eof))
    return Error(Loc, "unexpected token after '.ENDIF'");

  HllBlock Block = HllStack.pop_back_val();
  std::string Gen;
  raw_string_ostream OS(Gen);
  if (!Block.HasElse)
    OS << Block.NextLabel << ":\n";
  OS << Block.EndLabel << ":\n";

  cast<MCMasmParser>(getParser()).injectGeneratedSource(Gen, ResumeLoc, "<hll>");
  return false;
}

bool COFFMasmParser::parseHllDirectiveWhile(StringRef Directive, SMLoc Loc) {
  if (getContext().getTargetTriple().isArch64Bit())
    return Error(Loc, "'.WHILE' directive is not supported in 64-bit mode");

  SmallVector<AsmToken, 16> Toks;
  SMLoc ResumeLoc;
  collectHllConditionTokens(Toks, ResumeLoc);

  HllBlock Block;
  Block.BlockKind = HllBlock::HK_WHILE;
  Block.StartLabel = nextHllLabel();
  Block.NextLabel = Block.StartLabel;
  Block.EndLabel = nextHllLabel();

  std::string Gen;
  raw_string_ostream OS(Gen);
  OS << Block.StartLabel << ":\n";
  if (emitHllCondition(Toks, Loc, Block.EndLabel, /*BranchOnTrue=*/false, OS))
    return true;

  HllStack.push_back(std::move(Block));
  cast<MCMasmParser>(getParser()).injectGeneratedSource(Gen, ResumeLoc, "<hll>");
  return false;
}

bool COFFMasmParser::parseHllDirectiveEndW(StringRef Directive, SMLoc Loc) {
  if (HllStack.empty() || HllStack.back().BlockKind != HllBlock::HK_WHILE)
    return Error(Loc, "'.ENDW' without matching '.WHILE'");

  SMLoc ResumeLoc = getTok().getLoc();
  if (getLexer().isNot(AsmToken::EndOfStatement) &&
      getLexer().isNot(AsmToken::Eof))
    return Error(Loc, "unexpected token after '.ENDW'");

  HllBlock Block = HllStack.pop_back_val();
  std::string Gen;
  raw_string_ostream OS(Gen);
  OS << "jmp " << Block.StartLabel << "\n";
  OS << Block.EndLabel << ":\n";

  cast<MCMasmParser>(getParser()).injectGeneratedSource(Gen, ResumeLoc, "<hll>");
  return false;
}

bool COFFMasmParser::parseHllDirectiveRepeat(StringRef Directive, SMLoc Loc) {
  if (getContext().getTargetTriple().isArch64Bit())
    return Error(Loc, "'.REPEAT' directive is not supported in 64-bit mode");

  SMLoc ResumeLoc = getTok().getLoc();
  if (getLexer().isNot(AsmToken::EndOfStatement) &&
      getLexer().isNot(AsmToken::Eof))
    return Error(Loc, "unexpected token after '.REPEAT'");

  HllBlock Block;
  Block.BlockKind = HllBlock::HK_REPEAT;
  Block.StartLabel = nextHllLabel();
  Block.NextLabel = nextHllLabel();
  Block.EndLabel = nextHllLabel();

  std::string Gen = Block.StartLabel + ":\n";
  HllStack.push_back(std::move(Block));
  cast<MCMasmParser>(getParser()).injectGeneratedSource(Gen, ResumeLoc, "<hll>");
  return false;
}

bool COFFMasmParser::parseHllDirectiveUntil(StringRef Directive, SMLoc Loc) {
  if (HllStack.empty() || HllStack.back().BlockKind != HllBlock::HK_REPEAT)
    return Error(Loc, "'.UNTIL' without matching '.REPEAT'");

  SmallVector<AsmToken, 16> Toks;
  SMLoc ResumeLoc;
  collectHllConditionTokens(Toks, ResumeLoc);

  HllBlock Block = HllStack.pop_back_val();
  std::string Gen;
  raw_string_ostream OS(Gen);
  OS << Block.NextLabel << ":\n";
  if (emitHllCondition(Toks, Loc, Block.StartLabel, /*BranchOnTrue=*/false, OS))
    return true;
  OS << Block.EndLabel << ":\n";

  cast<MCMasmParser>(getParser()).injectGeneratedSource(Gen, ResumeLoc, "<hll>");
  return false;
}

bool COFFMasmParser::parseHllDirectiveUntilCxz(StringRef Directive, SMLoc Loc) {
  if (HllStack.empty() || HllStack.back().BlockKind != HllBlock::HK_REPEAT)
    return Error(Loc, "'.UNTILCXZ' without matching '.REPEAT'");

  SmallVector<AsmToken, 16> Toks;
  SMLoc ResumeLoc;
  collectHllConditionTokens(Toks, ResumeLoc);

  HllBlock Block = HllStack.pop_back_val();
  std::string Gen;
  raw_string_ostream OS(Gen);
  OS << Block.NextLabel << ":\n";
  if (Toks.empty()) {
    OS << "loop " << Block.StartLabel << "\n";
  } else {
    // Support optional ZERO? / !ZERO? / == / != condition with LOOPE / LOOPNE.
    bool Negated = false;
    size_t Idx = 0;
    if (Toks[Idx].is(AsmToken::Exclaim)) {
      Negated = true;
      ++Idx;
    }
    bool IsEqual = false;
    bool EmitCmp = true;
    if (Idx < Toks.size() && Toks[Idx].is(AsmToken::Identifier) &&
        (Toks[Idx].getString().equals_insensitive("zero?") ||
         Toks[Idx].getString().equals_insensitive("zero"))) {
      IsEqual = !Negated;
      EmitCmp = false;
    } else {
      // Split on '==' or '!='.
      size_t OpPos = Toks.size();
      for (size_t I = Idx; I < Toks.size(); ++I) {
        if (Toks[I].is(AsmToken::EqualEqual) ||
            Toks[I].is(AsmToken::ExclaimEqual)) {
          OpPos = I;
          IsEqual = Toks[I].is(AsmToken::EqualEqual);
          break;
        }
      }
      if (OpPos == Toks.size())
        return Error(Loc, "invalid condition in '.UNTILCXZ'");
      if (Negated)
        IsEqual = !IsEqual;
      std::string Lhs, Rhs;
      for (size_t I = Idx; I < OpPos; ++I) {
        if (I > Idx)
          Lhs.push_back(' ');
        Lhs.append(Toks[I].getString());
      }
      for (size_t I = OpPos + 1; I < Toks.size(); ++I) {
        if (I > OpPos + 1)
          Rhs.push_back(' ');
        Rhs.append(Toks[I].getString());
      }
      OS << "cmp " << Lhs << ", " << Rhs << "\n";
    }
    (void)EmitCmp;
    // Loop while condition is FALSE (until condition is TRUE):
    // if condition is '==', continue looping while '!=' (loopne).
    OS << (IsEqual ? "loopne " : "loope ") << Block.StartLabel << "\n";
  }
  OS << Block.EndLabel << ":\n";

  cast<MCMasmParser>(getParser()).injectGeneratedSource(Gen, ResumeLoc, "<hll>");
  return false;
}

bool COFFMasmParser::parseHllDirectiveBreak(StringRef Directive, SMLoc Loc) {
  const HllBlock *Loop = nullptr;
  for (const HllBlock &B : llvm::reverse(HllStack)) {
    if (B.BlockKind == HllBlock::HK_WHILE ||
        B.BlockKind == HllBlock::HK_REPEAT) {
      Loop = &B;
      break;
    }
  }
  if (!Loop)
    return Error(Loc, "'.BREAK' outside of '.WHILE' or '.REPEAT' loop");

  std::string Gen;
  raw_string_ostream OS(Gen);
  SMLoc ResumeLoc;
  if (getLexer().is(AsmToken::Identifier) &&
      getTok().getString().equals_insensitive(".if")) {
    Lex();
    SmallVector<AsmToken, 16> Toks;
    collectHllConditionTokens(Toks, ResumeLoc);
    if (emitHllCondition(Toks, Loc, Loop->EndLabel, /*BranchOnTrue=*/true, OS))
      return true;
  } else {
    ResumeLoc = getTok().getLoc();
    if (getLexer().isNot(AsmToken::EndOfStatement) &&
        getLexer().isNot(AsmToken::Eof))
      return Error(Loc, "unexpected token after '.BREAK'");
    OS << "jmp " << Loop->EndLabel << "\n";
  }
  cast<MCMasmParser>(getParser()).injectGeneratedSource(Gen, ResumeLoc, "<hll>");
  return false;
}

bool COFFMasmParser::parseHllDirectiveContinue(StringRef Directive, SMLoc Loc) {
  const HllBlock *Loop = nullptr;
  for (const HllBlock &B : llvm::reverse(HllStack)) {
    if (B.BlockKind == HllBlock::HK_WHILE ||
        B.BlockKind == HllBlock::HK_REPEAT) {
      Loop = &B;
      break;
    }
  }
  if (!Loop)
    return Error(Loc, "'.CONTINUE' outside of '.WHILE' or '.REPEAT' loop");

  std::string Gen;
  raw_string_ostream OS(Gen);
  SMLoc ResumeLoc;
  if (getLexer().is(AsmToken::Identifier) &&
      getTok().getString().equals_insensitive(".if")) {
    Lex();
    SmallVector<AsmToken, 16> Toks;
    collectHllConditionTokens(Toks, ResumeLoc);
    if (emitHllCondition(Toks, Loc, Loop->NextLabel, /*BranchOnTrue=*/true, OS))
      return true;
  } else {
    ResumeLoc = getTok().getLoc();
    if (getLexer().isNot(AsmToken::EndOfStatement) &&
        getLexer().isNot(AsmToken::Eof))
      return Error(Loc, "unexpected token after '.CONTINUE'");
    OS << "jmp " << Loop->NextLabel << "\n";
  }
  cast<MCMasmParser>(getParser()).injectGeneratedSource(Gen, ResumeLoc, "<hll>");
  return false;
}

bool COFFMasmParser::parseDirectiveAlias(StringRef Directive, SMLoc Loc) {
  std::string AliasName, ActualName;
  if (getTok().isNot(AsmToken::Less) ||
      getParser().parseAngleBracketString(AliasName))
    return Error(getTok().getLoc(), "expected <aliasName>");
  if (getParser().parseToken(AsmToken::Equal))
    return addErrorSuffix(" in " + Directive + " directive");
  if (getTok().isNot(AsmToken::Less) ||
      getParser().parseAngleBracketString(ActualName))
    return Error(getTok().getLoc(), "expected <actualName>");

  MCSymbol *Alias = getContext().parseSymbol(AliasName);
  MCSymbol *Actual = getContext().parseSymbol(ActualName);

  getStreamer().emitWeakReference(Alias, Actual);

  return false;
}

bool COFFMasmParser::parseDirectiveAssume(StringRef Directive, SMLoc Loc) {
  auto &MasmP = cast<MCMasmParser>(getParser());
  if (getTok().is(AsmToken::Identifier) &&
      getTok().getIdentifier().equals_insensitive("nothing")) {
    Lex();
    MasmP.clearAssumedRegTypes();
    MasmP.clearAssumedSegments();
    return IgnoreDirective(Directive, Loc);
  }

  auto IsSegRegName = [](StringRef S) {
    return S.equals_insensitive("cs") || S.equals_insensitive("ds") ||
           S.equals_insensitive("es") || S.equals_insensitive("ss") ||
           S.equals_insensitive("fs") || S.equals_insensitive("gs");
  };

  while (!getLexer().is(AsmToken::EndOfStatement) &&
         !getLexer().is(AsmToken::Eof)) {
    StringRef RegTokName = getTok().is(AsmToken::Identifier)
                               ? getTok().getIdentifier()
                               : StringRef();
    MCRegister Reg;
    SMLoc RegStart, RegEnd;
    bool IsReg = getParser()
                     .getTargetParser()
                     .tryParseRegister(Reg, RegStart, RegEnd)
                     .isSuccess();
    if (!IsReg) {
      // Skip non-register assume items (e.g., segment:FLAT, NOTHING).
      while (!getLexer().is(AsmToken::Comma) &&
             !getLexer().is(AsmToken::EndOfStatement) &&
             !getLexer().is(AsmToken::Eof))
        Lex();
      parseOptionalToken(AsmToken::Comma);
      continue;
    }

    if (!parseOptionalToken(AsmToken::Colon)) {
      while (!getLexer().is(AsmToken::Comma) &&
             !getLexer().is(AsmToken::EndOfStatement) &&
             !getLexer().is(AsmToken::Eof))
        Lex();
      parseOptionalToken(AsmToken::Comma);
      continue;
    }

    if (IsSegRegName(RegTokName)) {
      StringRef SegTok;
      if (!getParser().parseIdentifier(SegTok)) {
        if (SegTok.equals_insensitive("nothing") ||
            SegTok.equals_insensitive("error")) {
          MasmP.setAssumedSegment(RegTokName, "");
        } else if (SegTok.equals_insensitive("flat")) {
          MasmP.setAssumedSegment(RegTokName, "flat");
        } else {
          MasmP.setAssumedSegment(RegTokName, SegTok);
        }
      }
    } else if (getTok().is(AsmToken::Identifier)) {
      StringRef TypeTok = getTok().getIdentifier();
      Lex();
      if (TypeTok.equals_insensitive("nothing") ||
          TypeTok.equals_insensitive("error") ||
          TypeTok.equals_insensitive("flat")) {
        MasmP.setAssumedRegType(Reg, "");
      } else if (TypeTok.equals_insensitive("ptr")) {
        if (getTok().is(AsmToken::Identifier)) {
          MasmP.setAssumedRegType(Reg, getTok().getIdentifier());
          Lex();
        }
      } else if ((TypeTok.equals_insensitive("near") ||
                  TypeTok.equals_insensitive("far")) &&
                 getTok().is(AsmToken::Identifier) &&
                 getTok().getIdentifier().equals_insensitive("ptr")) {
        Lex();
        if (getTok().is(AsmToken::Identifier)) {
          MasmP.setAssumedRegType(Reg, getTok().getIdentifier());
          Lex();
        }
      } else {
        MasmP.setAssumedRegType(Reg, TypeTok);
      }
    }

    while (!getLexer().is(AsmToken::Comma) &&
           !getLexer().is(AsmToken::EndOfStatement) &&
           !getLexer().is(AsmToken::Eof))
      Lex();
    parseOptionalToken(AsmToken::Comma);
  }
  return IgnoreDirective(Directive, Loc);
}

bool COFFMasmParser::parseDirectiveSafeSEH(StringRef Directive, SMLoc Loc) {
  StringRef Name;
  SMLoc NameLoc = getTok().getLoc();
  if (getParser().parseIdentifier(Name))
    return TokError("expected identifier in directive");
  if (parseEOL())
    return addErrorSuffix(" in '" + Twine(Directive) + "' directive");
  cast<MCMasmParser>(getParser()).addPendingSafeSEHSymbol(Name, NameLoc);
  return false;
}

bool COFFMasmParser::ensureInsideFrame(SMLoc Loc) {
  if (CurrentProceduresFramed.empty() || !CurrentProceduresFramed.back()) {
    return Error(Loc,
                 "Missing Frame in proc, no unwind code will be generated.");
  }
  return false;
}

bool COFFMasmParser::ensureInProlog(SMLoc Loc) {
  if (ensureInsideFrame(Loc))
    return true;
  if (getStreamer().isWinCFIPrologEnded()) {
    return Error(Loc, "prolog directive must be used inside a prolog");
  }
  return false;
}

bool COFFMasmParser::ensureInEpilog(SMLoc Loc) {
  if (ensureInsideFrame(Loc))
    return true;
  if (!getStreamer().isInEpilogCFI()) {
    return Error(Loc, "epilog directive must be used inside an epilog");
  }
  return false;
}

bool COFFMasmParser::parseSEHDirectiveAllocStack(StringRef /*Directive*/,
                                                 SMLoc Loc) {
  if (ensureInProlog(Loc))
    return true;
  int64_t Size;
  SMLoc SizeLoc = getTok().getLoc();
  if (getParser().parseAbsoluteExpression(Size))
    return Error(SizeLoc, "expected integer size");
  if (Size < 0)
    return Error(SizeLoc, "stack size must be non-negative");
  if (Size % 8 != 0)
    return Error(SizeLoc, "stack size must be a multiple of 8");
  getStreamer().emitWinCFIAllocStack(static_cast<unsigned>(Size), Loc);
  return false;
}

bool COFFMasmParser::parseSEHDirectiveFreeStack(StringRef /*Directive*/,
                                                SMLoc Loc) {
  if (ensureInEpilog(Loc))
    return true;
  int64_t Size;
  SMLoc SizeLoc = getTok().getLoc();
  if (getParser().parseAbsoluteExpression(Size))
    return Error(SizeLoc, "expected integer size");
  if (Size < 0)
    return Error(SizeLoc, "stack size must be non-negative");
  if (Size % 8 != 0)
    return Error(SizeLoc, "stack size must be a multiple of 8");
  getStreamer().emitWinCFIAllocStack(static_cast<unsigned>(Size), Loc);
  return false;
}

bool COFFMasmParser::parseSEHDirectiveEndProlog(StringRef /*Directive*/,
                                                SMLoc Loc) {
  if (ensureInsideFrame(Loc))
    return true;
  getStreamer().emitWinCFIEndProlog(Loc);
  return false;
}

bool COFFMasmParser::parseSEHDirectiveBeginEpilog(StringRef /*Directive*/,
                                                  SMLoc Loc) {
  if (ensureInsideFrame(Loc))
    return true;
  // .beginepilog is only valid after the prolog has ended (.endprolog) and
  // when not already inside an epilog (i.e. after a prior .endepilog or V2
  // epilog terminator).
  if (!getStreamer().isWinCFIPrologEnded() || getStreamer().isInEpilogCFI()) {
    return Error(Loc, ".beginepilog must come after .endprolog or .endepilog");
  }
  if (getStreamer().getDefaultWinCFIUnwindVersion() < 3) {
    if (!CurrentProceduresHasV2Epilog.back()) {
      CurrentProceduresHasV2Epilog.back() = true;
      getStreamer().emitWinCFIUnwindVersion(2, Loc);
    }
    getStreamer().emitWinCFIBeginEpilogue(Loc);
    getStreamer().emitWinCFIUnwindV2Start(Loc);
    return false;
  }
  getStreamer().emitWinCFIBeginEpilogue(Loc);
  return false;
}

bool COFFMasmParser::parseSEHDirectiveEndEpilog(StringRef /*Directive*/,
                                                SMLoc Loc) {
  if (getStreamer().getDefaultWinCFIUnwindVersion() < 3)
    return Error(Loc, "directive '.endepilog' requires /unwindv3");
  if (ensureInEpilog(Loc))
    return true;
  if (!getStreamer().hasCurrentWinEpilogInstructions()) {
    getStreamer().emitWinCFIEndEpilogue(Loc);
    return Error(
        Loc,
        "there must be at least one epilog directive in between .beginepilog "
        "and .endepilog");
  }
  getStreamer().emitWinCFIEndEpilogue(Loc);
  return false;
}

MCAsmParserExtension *llvm::createCOFFMasmParser() {
  return new COFFMasmParser;
}
