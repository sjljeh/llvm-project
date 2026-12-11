//===- COFFAsmParser.cpp - COFF Assembly Parser ---------------------------===//
//
// Part of the LLVM Project, under the Apache License v2.0 with LLVM Exceptions.
// See https://llvm.org/LICENSE.txt for license information.
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
//
//===----------------------------------------------------------------------===//

#include "llvm/ADT/StringRef.h"
#include "llvm/ADT/StringSwitch.h"
#include "llvm/ADT/Twine.h"
#include "llvm/BinaryFormat/COFF.h"
#include "llvm/MC/MCContext.h"
#include "llvm/MC/MCDirectives.h"
#include "llvm/MC/MCParser/AsmLexer.h"
#include "llvm/MC/MCParser/MCAsmParserExtension.h"
#include "llvm/MC/MCSectionCOFF.h"
#include "llvm/MC/MCStreamer.h"
#include "llvm/MC/MCWin64EH.h"
#include "llvm/Support/NTRISCWinEH.h"
#include "llvm/Support/SMLoc.h"
#include "llvm/TargetParser/Triple.h"
#include <cassert>
#include <cstdint>
#include <limits>

using namespace llvm;

namespace {

static bool isIA64ShortDataSection(StringRef SectionName) {
  auto Matches = [&](StringRef Base) {
    return SectionName == Base ||
           (SectionName.starts_with(Base) && SectionName[Base.size()] == '$');
  };
  return Matches(".sdata") || Matches(".sbss") || Matches(".srdata");
}

static bool getMicrosoftSectionProperties(StringRef Section,
                                          unsigned &Characteristics,
                                          Align &Alignment) {
  if (Section == ".text") {
    Characteristics = COFF::IMAGE_SCN_CNT_CODE | COFF::IMAGE_SCN_MEM_EXECUTE |
                      COFF::IMAGE_SCN_MEM_READ;
  } else if (Section == ".data") {
    Characteristics = COFF::IMAGE_SCN_CNT_INITIALIZED_DATA |
                      COFF::IMAGE_SCN_MEM_READ | COFF::IMAGE_SCN_MEM_WRITE;
  } else if (Section == ".bss") {
    Characteristics = COFF::IMAGE_SCN_CNT_UNINITIALIZED_DATA |
                      COFF::IMAGE_SCN_MEM_READ | COFF::IMAGE_SCN_MEM_WRITE;
  } else if (Section == ".rdata" || Section == ".ydata" ||
             Section == ".xdata") {
    Characteristics =
        COFF::IMAGE_SCN_CNT_INITIALIZED_DATA | COFF::IMAGE_SCN_MEM_READ;
    Alignment = Align(8);
  } else if (Section == ".pdata") {
    Characteristics =
        COFF::IMAGE_SCN_CNT_INITIALIZED_DATA | COFF::IMAGE_SCN_MEM_READ;
    Alignment = Align(4);
  } else if (Section == ".reldata" || Section == ".tocd" ||
             Section == ".sdata") {
    Characteristics = COFF::IMAGE_SCN_CNT_INITIALIZED_DATA |
                      COFF::IMAGE_SCN_MEM_READ | COFF::IMAGE_SCN_MEM_WRITE;
    Alignment = Align(8);
  } else if (Section == ".debug$S") {
    Characteristics = COFF::IMAGE_SCN_CNT_INITIALIZED_DATA |
                      COFF::IMAGE_SCN_MEM_READ |
                      COFF::IMAGE_SCN_MEM_DISCARDABLE;
  } else {
    return false;
  }
  return true;
}

class COFFAsmParser : public MCAsmParserExtension {
  bool IsPPCWinCOFF = false;
  template<bool (COFFAsmParser::*HandlerMethod)(StringRef, SMLoc)>
  void addDirectiveHandler(StringRef Directive) {
    MCAsmParser::ExtensionDirectiveHandler Handler = std::make_pair(
        this, HandleDirective<COFFAsmParser, HandlerMethod>);
    getParser().addDirectiveHandler(Directive, Handler);
  }

  bool parseSectionSwitch(StringRef Section, unsigned Characteristics,
                          Align Alignment = Align(1));

  bool parseSectionSwitch(StringRef Section, unsigned Characteristics,
                          StringRef COMDATSymName, COFF::COMDATType Type,
                          unsigned UniqueID, Align Alignment = Align(1),
                          bool OmitAlignment = false);

  bool parseSectionName(StringRef &SectionName);
  bool parseSectionFlags(StringRef SectionName, StringRef FlagsString,
                         unsigned *Flags, Align *Alignment);
  void Initialize(MCAsmParser &Parser) override {
    // Call the base implementation.
    MCAsmParserExtension::Initialize(Parser);

    IsPPCWinCOFF =
        Parser.getContext().getTargetTriple().getArch() == Triple::ppcle;

    addDirectiveHandler<&COFFAsmParser::parseSectionDirectiveText>(".text");
    addDirectiveHandler<&COFFAsmParser::parseSectionDirectiveData>(".data");
    addDirectiveHandler<&COFFAsmParser::parseSectionDirectiveBSS>(".bss");
    addDirectiveHandler<&COFFAsmParser::parseDirectiveMicrosoftSection>(
        ".rdata");
    addDirectiveHandler<&COFFAsmParser::parseDirectiveMicrosoftSection>(
        ".ydata");
    addDirectiveHandler<&COFFAsmParser::parseDirectiveMicrosoftSection>(
        ".pdata");
    addDirectiveHandler<&COFFAsmParser::parseDirectiveMicrosoftSection>(
        ".reldata");
    addDirectiveHandler<&COFFAsmParser::parseDirectiveMicrosoftSection>(
        ".debug$S");
    addDirectiveHandler<&COFFAsmParser::parseDirectiveSection>(".section");
    if (IsPPCWinCOFF) {
      addDirectiveHandler<&COFFAsmParser::parseDirectiveSection>(
          ".new_section");
      addDirectiveHandler<&COFFAsmParser::parseDirectiveMicrosoftSection>(
          ".tocd");
      addDirectiveHandler<&COFFAsmParser::parseDirectiveMicrosoftSection>(
          ".xdata");
      addDirectiveHandler<&COFFAsmParser::parseDirectiveMicrosoftSection>(
          ".sdata");
      addDirectiveHandler<&COFFAsmParser::parseDirectiveComdat>(".comdat");
      addDirectiveHandler<&COFFAsmParser::parseDirectivePrevious>(".previous");
    }
    addDirectiveHandler<&COFFAsmParser::parseDirectivePushSection>(
        ".pushsection");
    addDirectiveHandler<&COFFAsmParser::parseDirectivePopSection>(
        ".popsection");
    addDirectiveHandler<&COFFAsmParser::parseDirectiveDef>(".def");
    addDirectiveHandler<&COFFAsmParser::parseDirectiveScl>(".scl");
    addDirectiveHandler<&COFFAsmParser::parseDirectiveType>(".type");
    addDirectiveHandler<&COFFAsmParser::parseDirectiveEndef>(".endef");
    addDirectiveHandler<&COFFAsmParser::parseDirectiveSecRel32>(".secrel32");
    addDirectiveHandler<&COFFAsmParser::parseDirectiveSymIdx>(".symidx");
    addDirectiveHandler<&COFFAsmParser::parseDirectiveSafeSEH>(".safeseh");
    addDirectiveHandler<&COFFAsmParser::parseDirectiveSecIdx>(".secidx");
    addDirectiveHandler<&COFFAsmParser::parseDirectiveLinkOnce>(".linkonce");
    addDirectiveHandler<&COFFAsmParser::parseDirectiveRVA>(".rva");
    addDirectiveHandler<&COFFAsmParser::parseDirectiveSymbolAttribute>(".weak");
    addDirectiveHandler<&COFFAsmParser::parseDirectiveSymbolAttribute>(
        ".weak_anti_dep");
    addDirectiveHandler<&COFFAsmParser::parseDirectiveCGProfile>(".cg_profile");
    addDirectiveHandler<&COFFAsmParser::parseDirectiveSecNum>(".secnum");
    addDirectiveHandler<&COFFAsmParser::parseDirectiveSecOffset>(".secoffset");

    // Win64 EH directives.
    addDirectiveHandler<&COFFAsmParser::parseSEHDirectiveStartProc>(
        ".seh_proc");
    addDirectiveHandler<&COFFAsmParser::parseSEHDirectiveEndProc>(
        ".seh_endproc");
    addDirectiveHandler<&COFFAsmParser::parseSEHDirectiveEndFuncletOrFunc>(
        ".seh_endfunclet");
    addDirectiveHandler<&COFFAsmParser::parseSEHDirectiveSplitChained>(
        ".seh_splitchained");
    addDirectiveHandler<&COFFAsmParser::parseSEHDirectiveHandler>(
        ".seh_handler");
    addDirectiveHandler<&COFFAsmParser::parseSEHDirectiveHandlerData>(
        ".seh_handlerdata");
    addDirectiveHandler<&COFFAsmParser::parseSEHDirectiveAllocStack>(
        ".seh_stackalloc");
    addDirectiveHandler<&COFFAsmParser::parseSEHDirectiveEndProlog>(
        ".seh_endprologue");
    addDirectiveHandler<&COFFAsmParser::ParseSEHDirectiveBeginEpilog>(
        ".seh_startepilogue");
    addDirectiveHandler<&COFFAsmParser::ParseSEHDirectiveEndEpilog>(
        ".seh_endepilogue");
    addDirectiveHandler<&COFFAsmParser::ParseSEHDirectiveUnwindV2Start>(
        ".seh_unwindv2start");
    addDirectiveHandler<&COFFAsmParser::ParseSEHDirectiveUnwindVersion>(
        ".seh_unwindversion");

    // NTUW state-rule directives for Alpha, MIPS and PowerPC. RISC-V's
    // target parser claims the same spellings for RVUW first.
    if (Parser.getContext().getTargetTriple().usesNTRISCTableUnwind()) {
      for (unsigned Opcode = 0; Opcode < 0x20; ++Opcode)
        if (const char *Name = NTRISCWinEH::getDirectiveName(Opcode))
          addDirectiveHandler<&COFFAsmParser::parseSEHDirectiveStateRule>(
              (Twine(".seh_") + Name).str());
      addDirectiveHandler<&COFFAsmParser::parseSEHDirectiveEstablisher>(
          ".seh_establisher");
    }
  }

  bool parseSectionDirectiveText(StringRef, SMLoc) {
    return parseSectionSwitch(".text", COFF::IMAGE_SCN_CNT_CODE |
                                           COFF::IMAGE_SCN_MEM_EXECUTE |
                                           COFF::IMAGE_SCN_MEM_READ,
                              IsPPCWinCOFF ? Align(8) : Align(1));
  }

  bool parseSectionDirectiveData(StringRef, SMLoc) {
    return parseSectionSwitch(".data", COFF::IMAGE_SCN_CNT_INITIALIZED_DATA |
                                           COFF::IMAGE_SCN_MEM_READ |
                                           COFF::IMAGE_SCN_MEM_WRITE,
                              IsPPCWinCOFF ? Align(8) : Align(1));
  }

  bool parseSectionDirectiveBSS(StringRef, SMLoc) {
    return parseSectionSwitch(".bss", COFF::IMAGE_SCN_CNT_UNINITIALIZED_DATA |
                                          COFF::IMAGE_SCN_MEM_READ |
                                          COFF::IMAGE_SCN_MEM_WRITE);
  }

  bool parseDirectiveSection(StringRef, SMLoc);
  bool parseDirectiveMicrosoftSection(StringRef, SMLoc);
  bool parseSectionArguments(StringRef, SMLoc);
  bool parseDirectivePushSection(StringRef, SMLoc);
  bool parseDirectivePopSection(StringRef, SMLoc);
  bool parseDirectivePrevious(StringRef, SMLoc);
  bool parseDirectiveComdat(StringRef, SMLoc);
  bool parseDirectiveDef(StringRef, SMLoc);
  bool parseDirectiveScl(StringRef, SMLoc);
  bool parseDirectiveType(StringRef, SMLoc);
  bool parseDirectiveEndef(StringRef, SMLoc);
  bool parseDirectiveSecRel32(StringRef, SMLoc);
  bool parseDirectiveSecIdx(StringRef, SMLoc);
  bool parseDirectiveSafeSEH(StringRef, SMLoc);
  bool parseDirectiveSymIdx(StringRef, SMLoc);
  bool parseCOMDATType(COFF::COMDATType &Type);
  bool parseDirectiveLinkOnce(StringRef, SMLoc);
  bool parseDirectiveRVA(StringRef, SMLoc);
  bool parseDirectiveCGProfile(StringRef, SMLoc);
  bool parseDirectiveSecNum(StringRef, SMLoc);
  bool parseDirectiveSecOffset(StringRef, SMLoc);

  // Win64 EH directives.
  bool parseSEHDirectiveStartProc(StringRef, SMLoc);
  bool parseSEHDirectiveEndProc(StringRef, SMLoc);
  bool parseSEHDirectiveEndFuncletOrFunc(StringRef, SMLoc);
  bool parseSEHDirectiveSplitChained(StringRef, SMLoc);
  bool parseSEHDirectiveHandler(StringRef, SMLoc);
  bool parseSEHDirectiveHandlerData(StringRef, SMLoc);
  bool parseSEHDirectiveAllocStack(StringRef, SMLoc);
  bool parseSEHDirectiveStateRule(StringRef, SMLoc);
  bool parseSEHDirectiveEstablisher(StringRef, SMLoc);
  bool parseNTUWRegister(unsigned &Register, NTRISCWinEH::RegisterClass C,
                         bool AllowCFA = false);
  bool parseSEHDirectiveEndProlog(StringRef, SMLoc);
  bool ParseSEHDirectiveBeginEpilog(StringRef, SMLoc);
  bool ParseSEHDirectiveEndEpilog(StringRef, SMLoc);
  bool ParseSEHDirectiveUnwindV2Start(StringRef, SMLoc);
  bool ParseSEHDirectiveUnwindVersion(StringRef, SMLoc);

  bool parseAtUnwindOrAtExcept(bool &unwind, bool &except);
  bool parseDirectiveSymbolAttribute(StringRef Directive, SMLoc);

public:
  COFFAsmParser() = default;
};

} // end anonymous namespace.

bool COFFAsmParser::parseSectionFlags(StringRef SectionName,
                                      StringRef FlagsString, unsigned *Flags,
                                      Align *Alignment) {
  enum {
    None = 0,
    Alloc = 1 << 0,
    Code = 1 << 1,
    Load = 1 << 2,
    InitData = 1 << 3,
    Shared = 1 << 4,
    NoLoad = 1 << 5,
    NoRead = 1 << 6,
    NoWrite = 1 << 7,
    Discardable = 1 << 8,
    Info = 1 << 9,
  };

  bool ReadOnlyRemoved = false;
  bool HasAlignment = false;
  bool ExplicitInitData = false;
  unsigned SecFlags = None;

  for (char FlagChar : FlagsString) {
    switch (FlagChar) {
    case 'a':
      // Ignored.
      break;

    case 'b': // bss section
      SecFlags |= Alloc;
      if (ExplicitInitData)
        return TokError("conflicting section flags 'b' and 'd'.");
      SecFlags &= ~(InitData | Load);
      break;

    case 'c': // PASM code section
      if (!IsPPCWinCOFF)
        return TokError("unknown flag");
      SecFlags |= Code;
      SecFlags &= ~(Alloc | InitData);
      if ((SecFlags & NoLoad) == 0)
        SecFlags |= Load;
      if (!ReadOnlyRemoved)
        SecFlags |= NoWrite;
      break;

    case 'd': // data section
      ExplicitInitData = true;
      SecFlags |= InitData;
      if (SecFlags & Alloc)
        return TokError("conflicting section flags 'b' and 'd'.");
      SecFlags &= ~NoWrite;
      if ((SecFlags & NoLoad) == 0)
        SecFlags |= Load;
      break;

    case 'n': // section is not loaded
      SecFlags |= NoLoad;
      SecFlags &= ~Load;
      break;

    case 'D': // discardable
      SecFlags |= Discardable;
      break;

    case 'r': // read-only
      ReadOnlyRemoved = false;
      SecFlags |= NoWrite;
      if ((SecFlags & (Code | Alloc)) == 0)
        SecFlags |= InitData;
      if ((SecFlags & (NoLoad | Alloc)) == 0)
        SecFlags |= Load;
      break;

    case 's': // shared section
      SecFlags |= Shared | InitData;
      SecFlags &= ~NoWrite;
      if ((SecFlags & NoLoad) == 0)
        SecFlags |= Load;
      break;

    case 'w': // writable
      SecFlags &= ~NoWrite;
      ReadOnlyRemoved = true;
      break;

    case 'x': // executable section
      SecFlags |= Code;
      if ((SecFlags & NoLoad) == 0)
        SecFlags |= Load;
      if (!ReadOnlyRemoved)
        SecFlags |= NoWrite;
      break;

    case 'y': // not readable
      SecFlags |= NoRead | NoWrite;
      break;

    case 'i': // info
      SecFlags |= Info;
      break;

    default:
      if (IsPPCWinCOFF && FlagChar >= '0' && FlagChar <= '9') {
        if (HasAlignment)
          return TokError("multiple section alignment flags");
        HasAlignment = true;
        *Alignment = Align(uint64_t(1) << (FlagChar - '0'));
        break;
      }
      return TokError("unknown flag");
    }
  }

  *Flags = 0;

  if (SecFlags == None)
    SecFlags = InitData;

  if (SecFlags & Code)
    *Flags |= COFF::IMAGE_SCN_CNT_CODE | COFF::IMAGE_SCN_MEM_EXECUTE;
  if (SecFlags & InitData)
    *Flags |= COFF::IMAGE_SCN_CNT_INITIALIZED_DATA;
  if ((SecFlags & Alloc) && (SecFlags & Load) == 0)
    *Flags |= COFF::IMAGE_SCN_CNT_UNINITIALIZED_DATA;
  if (SecFlags & NoLoad)
    *Flags |= COFF::IMAGE_SCN_LNK_REMOVE;
  if ((SecFlags & Discardable) ||
      MCSectionCOFF::isImplicitlyDiscardable(SectionName))
    *Flags |= COFF::IMAGE_SCN_MEM_DISCARDABLE;
  if ((SecFlags & NoRead) == 0)
    *Flags |= COFF::IMAGE_SCN_MEM_READ;
  if ((SecFlags & NoWrite) == 0)
    *Flags |= COFF::IMAGE_SCN_MEM_WRITE;
  if (SecFlags & Shared)
    *Flags |= COFF::IMAGE_SCN_MEM_SHARED;
  if (SecFlags & Info)
    *Flags |= COFF::IMAGE_SCN_LNK_INFO;

  return false;
}

/// ParseDirectiveSymbolAttribute
///  ::= { ".weak", ... } [ identifier ( , identifier )* ]
bool COFFAsmParser::parseDirectiveSymbolAttribute(StringRef Directive, SMLoc) {
  MCSymbolAttr Attr = StringSwitch<MCSymbolAttr>(Directive)
    .Case(".weak", MCSA_Weak)
    .Case(".weak_anti_dep", MCSA_WeakAntiDep)
    .Default(MCSA_Invalid);
  assert(Attr != MCSA_Invalid && "unexpected symbol attribute directive!");
  if (getLexer().isNot(AsmToken::EndOfStatement)) {
    while (true) {
      MCSymbol *Sym;

      if (getParser().parseSymbol(Sym))
        return TokError("expected identifier in directive");

      getStreamer().emitSymbolAttribute(Sym, Attr);

      if (getLexer().is(AsmToken::EndOfStatement))
        break;

      if (getLexer().isNot(AsmToken::Comma))
        return TokError("unexpected token in directive");
      Lex();
    }
  }

  Lex();
  return false;
}

bool COFFAsmParser::parseDirectiveCGProfile(StringRef S, SMLoc Loc) {
  return MCAsmParserExtension::parseDirectiveCGProfile(S, Loc);
}

bool COFFAsmParser::parseSectionSwitch(StringRef Section,
                                       unsigned Characteristics,
                                       Align Alignment) {
  return parseSectionSwitch(Section, Characteristics, "", (COFF::COMDATType)0,
                            MCSection::NonUniqueID, Alignment);
}

// Legacy Microsoft RISC assemblers provide shorthand directives for these
// well-known COFF sections. Preserve their default section alignments as
// well as their characteristics.
bool COFFAsmParser::parseDirectiveMicrosoftSection(StringRef Directive, SMLoc) {
  unsigned Characteristics;
  Align Alignment(1);
  bool Found =
      getMicrosoftSectionProperties(Directive, Characteristics, Alignment);
  assert(Found && "unexpected section directive");
  (void)Found;

  if (getLexer().isNot(AsmToken::EndOfStatement))
    return TokError("unexpected token in section switching directive");
  Lex();

  if (getContext().getTargetTriple().getArch() == Triple::ia64 &&
      isIA64ShortDataSection(Directive))
    Characteristics |= COFF::IMAGE_SCN_GPREL;

  MCSectionCOFF *Section =
      getContext().getCOFFSection(Directive, Characteristics);
  Section->ensureMinAlignment(Alignment);
  getStreamer().switchSection(Section);
  return false;
}

bool COFFAsmParser::parseSectionSwitch(StringRef Section,
                                       unsigned Characteristics,
                                       StringRef COMDATSymName,
                                       COFF::COMDATType Type, unsigned UniqueID,
                                       Align Alignment, bool OmitAlignment) {
  if (getLexer().isNot(AsmToken::EndOfStatement))
    return TokError("unexpected token in section switching directive");
  Lex();

  MCSectionCOFF *COFFSection = getContext().getCOFFSection(
      Section, Characteristics, COMDATSymName, Type, UniqueID);
  if (Alignment > Align(1))
    COFFSection->ensureMinAlignment(Alignment);
  if (OmitAlignment)
    COFFSection->setOmitAlignment();
  getStreamer().switchSection(COFFSection);

  return false;
}

bool COFFAsmParser::parseSectionName(StringRef &SectionName) {
  if (!getLexer().is(AsmToken::Identifier) && !getLexer().is(AsmToken::String))
    return true;

  SectionName = getTok().getIdentifier();
  Lex();
  return false;
}

bool COFFAsmParser::parseDirectiveSection(StringRef directive, SMLoc loc) {
  return parseSectionArguments(directive, loc);
}

// .section name [, "flags"] [, identifier [ identifier ], identifier]
// .pushsection <same as above>
//
// Supported flags:
//   a: Ignored.
//   b: BSS section (uninitialized data)
//   d: data section (initialized data)
//   n: "noload" section (removed by linker)
//   D: Discardable section
//   r: Readable section
//   s: Shared section
//   w: Writable section
//   x: Executable section
//   y: Not-readable section (clears 'r')
//
// PowerPC Windows COFF also accepts PASM's 'c' code flag and a single digit
// specifying a base-two section alignment.
//
// Subsections are not supported.
bool COFFAsmParser::parseSectionArguments(StringRef Directive, SMLoc) {
  StringRef SectionName;

  if (parseSectionName(SectionName))
    return TokError("expected identifier in directive");

  unsigned Flags = COFF::IMAGE_SCN_CNT_INITIALIZED_DATA |
                   COFF::IMAGE_SCN_MEM_READ |
                   COFF::IMAGE_SCN_MEM_WRITE;
  Align Alignment(1);
  bool OmitAlignment = IsPPCWinCOFF && Directive == ".new_section";

  // PASM uses .new_section to declare a section before selecting it with a
  // section-switching directive. Coalescing the declaration and later switch
  // avoids redundant empty COFF sections while preserving their attributes.
  if (Directive == ".new_section")
    getMicrosoftSectionProperties(SectionName, Flags, Alignment);

  if (getLexer().is(AsmToken::Comma)) {
    Lex();

    if (getLexer().isNot(AsmToken::String))
      return TokError("expected string in directive");

    StringRef FlagsStr = getTok().getStringContents();
    Lex();

    // Explicit protection bits replace the well-known section defaults.
    Alignment = Align(1);
    if (IsPPCWinCOFF) {
      bool HasAlignDigit =
          FlagsStr.find_first_of("0123456789") != StringRef::npos;
      if (HasAlignDigit)
        OmitAlignment = false;
      else if (FlagsStr.contains('c'))
        OmitAlignment = true;
    }

    if (parseSectionFlags(SectionName, FlagsStr, &Flags, &Alignment))
      return true;
  }

  COFF::COMDATType Type = (COFF::COMDATType)0;
  StringRef COMDATSymName;
  if (getLexer().is(AsmToken::Comma) &&
      getLexer().peekTok().getString() != "unique") {
    Type = COFF::IMAGE_COMDAT_SELECT_ANY;
    Lex();

    Flags |= COFF::IMAGE_SCN_LNK_COMDAT;

    if (!getLexer().is(AsmToken::Identifier))
      return TokError("expected comdat type such as 'discard' or 'largest' "
                      "after protection bits");

    if (parseCOMDATType(Type))
      return true;

    if (getLexer().isNot(AsmToken::Comma))
      return TokError("expected comma in directive");
    Lex();

    if (getParser().parseIdentifier(COMDATSymName))
      return TokError("expected identifier in directive");
  }

  int64_t UniqueID = MCSection::NonUniqueID;
  if (maybeParseUniqueID(UniqueID))
    return true;

  if (getLexer().isNot(AsmToken::EndOfStatement))
    return TokError("unexpected token in directive");

  const Triple &T = getContext().getTargetTriple();
  if ((Flags & COFF::IMAGE_SCN_CNT_CODE) &&
      (T.getArch() == Triple::arm || T.getArch() == Triple::thumb))
    Flags |= COFF::IMAGE_SCN_MEM_16BIT;
  if (T.getArch() == Triple::ia64 && isIA64ShortDataSection(SectionName))
    Flags |= COFF::IMAGE_SCN_GPREL;
  parseSectionSwitch(SectionName, Flags, COMDATSymName, Type, UniqueID,
                     Alignment, OmitAlignment);
  return false;
}

bool COFFAsmParser::parseDirectivePushSection(StringRef directive, SMLoc loc) {
  getStreamer().pushSection();

  if (parseSectionArguments(directive, loc)) {
    getStreamer().popSection();
    return true;
  }

  return false;
}

bool COFFAsmParser::parseDirectivePopSection(StringRef, SMLoc) {
  if (!getStreamer().popSection())
    return TokError(".popsection without corresponding .pushsection");
  return false;
}

bool COFFAsmParser::parseDirectivePrevious(StringRef, SMLoc) {
  if (getLexer().isNot(AsmToken::EndOfStatement))
    return TokError("unexpected token in directive");
  Lex();

  MCSectionSubPair PreviousSection = getStreamer().getPreviousSection();
  if (PreviousSection.first == nullptr)
    return TokError(".previous without corresponding .section");
  getStreamer().switchSection(PreviousSection.first, PreviousSection.second);
  return false;
}

/// PASM .comdat directive:
///   .comdat [section,] symbol [, selection]
bool COFFAsmParser::parseDirectiveComdat(StringRef, SMLoc Loc) {
  StringRef First;
  if (getParser().parseIdentifier(First))
    return TokError("expected section or symbol name in '.comdat' directive");

  StringRef SectionName;
  StringRef COMDATSymName;
  unsigned Flags = 0;
  Align Alignment(1);

  if (!First.starts_with("..") && First.starts_with(".") &&
      getLexer().is(AsmToken::Comma)) {
    SectionName = First;
    Lex();
    if (getParser().parseIdentifier(COMDATSymName))
      return TokError("expected COMDAT symbol name in '.comdat' directive");
    if (!getMicrosoftSectionProperties(SectionName, Flags, Alignment))
      Flags = COFF::IMAGE_SCN_CNT_INITIALIZED_DATA | COFF::IMAGE_SCN_MEM_READ |
              COFF::IMAGE_SCN_MEM_WRITE;
  } else {
    COMDATSymName = First;
    const auto *Current = static_cast<const MCSectionCOFF *>(
        getStreamer().getCurrentSectionOnly());
    if (!Current)
      return Error(Loc, "'.comdat' requires an active section");
    SectionName = Current->getName();
    Flags = Current->getCharacteristics();
    Alignment = Current->getAlign();
  }

  COFF::COMDATType Type = COFF::IMAGE_COMDAT_SELECT_ANY;
  if (getLexer().is(AsmToken::Comma)) {
    Lex();
    if (getLexer().is(AsmToken::Integer)) {
      int64_t Val = getTok().getIntVal();
      if (Val < COFF::IMAGE_COMDAT_SELECT_NODUPLICATES ||
          Val > COFF::IMAGE_COMDAT_SELECT_NEWEST)
        return TokError("unrecognized numeric COMDAT selection in '.comdat'");
      Type = static_cast<COFF::COMDATType>(Val);
      Lex();
    } else if (getLexer().is(AsmToken::Identifier)) {
      StringRef TypeId = getTok().getIdentifier();
      if (TypeId.equals_insensitive("any")) {
        Type = COFF::IMAGE_COMDAT_SELECT_ANY;
        Lex();
      } else if (TypeId.equals_insensitive("noduplicates")) {
        Type = COFF::IMAGE_COMDAT_SELECT_NODUPLICATES;
        Lex();
      } else if (TypeId.equals_insensitive("exact_match")) {
        Type = COFF::IMAGE_COMDAT_SELECT_EXACT_MATCH;
        Lex();
      } else if (parseCOMDATType(Type)) {
        return true;
      }
    } else {
      return TokError("expected COMDAT selection type in '.comdat' directive");
    }
  }

  Flags |= COFF::IMAGE_SCN_LNK_COMDAT;
  return parseSectionSwitch(SectionName, Flags, COMDATSymName, Type,
                            MCSection::NonUniqueID, Alignment);
}

bool COFFAsmParser::parseDirectiveDef(StringRef, SMLoc) {
  MCSymbol *Sym;

  if (getParser().parseSymbol(Sym))
    return TokError("expected identifier in directive");

  getStreamer().beginCOFFSymbolDef(Sym);

  Lex();
  return false;
}

bool COFFAsmParser::parseDirectiveScl(StringRef, SMLoc) {
  int64_t SymbolStorageClass;
  if (getParser().parseAbsoluteExpression(SymbolStorageClass))
    return true;

  if (getLexer().isNot(AsmToken::EndOfStatement))
    return TokError("unexpected token in directive");

  Lex();
  getStreamer().emitCOFFSymbolStorageClass(SymbolStorageClass);
  return false;
}

bool COFFAsmParser::parseDirectiveType(StringRef, SMLoc) {
  int64_t Type;
  if (getParser().parseAbsoluteExpression(Type))
    return true;

  if (getLexer().isNot(AsmToken::EndOfStatement))
    return TokError("unexpected token in directive");

  Lex();
  getStreamer().emitCOFFSymbolType(Type);
  return false;
}

bool COFFAsmParser::parseDirectiveEndef(StringRef, SMLoc) {
  Lex();
  getStreamer().endCOFFSymbolDef();
  return false;
}

bool COFFAsmParser::parseDirectiveSecRel32(StringRef, SMLoc) {
  MCSymbol *Symbol;
  if (getParser().parseSymbol(Symbol))
    return TokError("expected identifier in directive");

  int64_t Offset = 0;
  SMLoc OffsetLoc;
  if (getLexer().is(AsmToken::Plus)) {
    OffsetLoc = getLexer().getLoc();
    if (getParser().parseAbsoluteExpression(Offset))
      return true;
  }

  if (getLexer().isNot(AsmToken::EndOfStatement))
    return TokError("unexpected token in directive");

  if (Offset < 0 || Offset > std::numeric_limits<uint32_t>::max())
    return Error(
        OffsetLoc,
        "invalid '.secrel32' directive offset, can't be less "
        "than zero or greater than std::numeric_limits<uint32_t>::max()");

  Lex();
  getStreamer().emitCOFFSecRel32(Symbol, Offset);
  return false;
}

bool COFFAsmParser::parseDirectiveRVA(StringRef, SMLoc) {
  auto parseOp = [&]() -> bool {
    MCSymbol *Symbol;
    if (getParser().parseSymbol(Symbol))
      return TokError("expected identifier in directive");

    int64_t Offset = 0;
    SMLoc OffsetLoc;
    if (getLexer().is(AsmToken::Plus) || getLexer().is(AsmToken::Minus)) {
      OffsetLoc = getLexer().getLoc();
      if (getParser().parseAbsoluteExpression(Offset))
        return true;
    }

    if (Offset < std::numeric_limits<int32_t>::min() ||
        Offset > std::numeric_limits<int32_t>::max())
      return Error(OffsetLoc, "invalid '.rva' directive offset, can't be less "
                              "than -2147483648 or greater than "
                              "2147483647");

    getStreamer().emitCOFFImgRel32(Symbol, Offset);
    return false;
  };

  if (getParser().parseMany(parseOp))
    return addErrorSuffix(" in directive");
  return false;
}

bool COFFAsmParser::parseDirectiveSafeSEH(StringRef, SMLoc) {
  MCSymbol *Symbol;
  if (getParser().parseSymbol(Symbol))
    return TokError("expected identifier in directive");

  if (getLexer().isNot(AsmToken::EndOfStatement))
    return TokError("unexpected token in directive");

  Lex();
  getStreamer().emitCOFFSafeSEH(Symbol);
  return false;
}

bool COFFAsmParser::parseDirectiveSecIdx(StringRef, SMLoc) {
  MCSymbol *Symbol;
  if (getParser().parseSymbol(Symbol))
    return TokError("expected identifier in directive");

  if (getLexer().isNot(AsmToken::EndOfStatement))
    return TokError("unexpected token in directive");

  Lex();
  getStreamer().emitCOFFSectionIndex(Symbol);
  return false;
}

bool COFFAsmParser::parseDirectiveSymIdx(StringRef, SMLoc) {
  MCSymbol *Symbol;
  if (getParser().parseSymbol(Symbol))
    return TokError("expected identifier in directive");

  if (getLexer().isNot(AsmToken::EndOfStatement))
    return TokError("unexpected token in directive");

  Lex();
  getStreamer().emitCOFFSymbolIndex(Symbol);
  return false;
}

bool COFFAsmParser::parseDirectiveSecNum(StringRef, SMLoc) {
  MCSymbol *Symbol;
  if (getParser().parseSymbol(Symbol))
    return TokError("expected identifier in directive");

  if (getLexer().isNot(AsmToken::EndOfStatement))
    return TokError("unexpected token in directive");

  Lex();
  getStreamer().emitCOFFSecNumber(Symbol);
  return false;
}

bool COFFAsmParser::parseDirectiveSecOffset(StringRef, SMLoc) {
  MCSymbol *Symbol;
  if (getParser().parseSymbol(Symbol))
    return TokError("expected identifier in directive");

  if (getLexer().isNot(AsmToken::EndOfStatement))
    return TokError("unexpected token in directive");

  Lex();
  getStreamer().emitCOFFSecOffset(Symbol);
  return false;
}

/// ::= [ identifier ]
bool COFFAsmParser::parseCOMDATType(COFF::COMDATType &Type) {
  StringRef TypeId = getTok().getIdentifier();

  Type = StringSwitch<COFF::COMDATType>(TypeId)
    .Case("one_only", COFF::IMAGE_COMDAT_SELECT_NODUPLICATES)
    .Case("discard", COFF::IMAGE_COMDAT_SELECT_ANY)
    .Case("same_size", COFF::IMAGE_COMDAT_SELECT_SAME_SIZE)
    .Case("same_contents", COFF::IMAGE_COMDAT_SELECT_EXACT_MATCH)
    .Case("associative", COFF::IMAGE_COMDAT_SELECT_ASSOCIATIVE)
    .Case("largest", COFF::IMAGE_COMDAT_SELECT_LARGEST)
    .Case("newest", COFF::IMAGE_COMDAT_SELECT_NEWEST)
    .Default((COFF::COMDATType)0);

  if (Type == 0)
    return TokError(Twine("unrecognized COMDAT type '" + TypeId + "'"));

  Lex();

  return false;
}

/// ParseDirectiveLinkOnce
///  ::= .linkonce [ identifier ]
bool COFFAsmParser::parseDirectiveLinkOnce(StringRef, SMLoc Loc) {
  COFF::COMDATType Type = COFF::IMAGE_COMDAT_SELECT_ANY;
  if (getLexer().is(AsmToken::Identifier))
    if (parseCOMDATType(Type))
      return true;

  const MCSectionCOFF *Current =
      static_cast<const MCSectionCOFF *>(getStreamer().getCurrentSectionOnly());

  if (Type == COFF::IMAGE_COMDAT_SELECT_ASSOCIATIVE)
    return Error(Loc, "cannot make section associative with .linkonce");

  if (Current->getCharacteristics() & COFF::IMAGE_SCN_LNK_COMDAT)
    return Error(Loc, Twine("section '") + Current->getName() +
                          "' is already linkonce");

  Current->setSelection(Type);

  if (getLexer().isNot(AsmToken::EndOfStatement))
    return TokError("unexpected token in directive");

  return false;
}

bool COFFAsmParser::parseSEHDirectiveStartProc(StringRef, SMLoc Loc) {
  MCSymbol *Symbol;
  if (getParser().parseSymbol(Symbol))
    return true;

  if (getLexer().isNot(AsmToken::EndOfStatement))
    return TokError("unexpected token in directive");

  Lex();
  getStreamer().emitWinCFIStartProc(Symbol, Loc);
  return false;
}

bool COFFAsmParser::parseSEHDirectiveEndProc(StringRef, SMLoc Loc) {
  Lex();
  getStreamer().emitWinCFIEndProc(Loc);
  return false;
}

bool COFFAsmParser::parseSEHDirectiveEndFuncletOrFunc(StringRef, SMLoc Loc) {
  Lex();
  getStreamer().emitWinCFIFuncletOrFuncEnd(Loc);
  return false;
}

bool COFFAsmParser::parseSEHDirectiveSplitChained(StringRef, SMLoc Loc) {
  Lex();
  getStreamer().emitWinCFISplitChained(Loc);
  return false;
}

bool COFFAsmParser::parseSEHDirectiveHandler(StringRef, SMLoc Loc) {
  MCSymbol *handler;
  if (getParser().parseSymbol(handler))
    return true;

  if (getLexer().isNot(AsmToken::Comma))
    return TokError("you must specify one or both of @unwind or @except");
  Lex();
  bool unwind = false, except = false;
  if (parseAtUnwindOrAtExcept(unwind, except))
    return true;
  if (getLexer().is(AsmToken::Comma)) {
    Lex();
    if (parseAtUnwindOrAtExcept(unwind, except))
      return true;
  }
  if (getLexer().isNot(AsmToken::EndOfStatement))
    return TokError("unexpected token in directive");

  Lex();
  getStreamer().emitWinEHHandler(handler, unwind, except, Loc);
  return false;
}

bool COFFAsmParser::parseSEHDirectiveHandlerData(StringRef, SMLoc Loc) {
  Lex();
  getStreamer().emitWinEHHandlerData();
  return false;
}

bool COFFAsmParser::parseSEHDirectiveAllocStack(StringRef, SMLoc Loc) {
  int64_t Size;
  if (getParser().parseAbsoluteExpression(Size))
    return true;

  if (getLexer().isNot(AsmToken::EndOfStatement))
    return TokError("unexpected token in directive");

  Lex();
  getStreamer().emitWinCFIAllocStack(Size, Loc);
  return false;
}

/// Parses an NTUW register operand of class C: see
/// NTRISCWinEH::parseRegisterName. With AllowCFA, "cfa" parses as register 0.
bool COFFAsmParser::parseNTUWRegister(unsigned &Register,
                                      NTRISCWinEH::RegisterClass C,
                                      bool AllowCFA) {
  std::optional<NTRISCWinEH::Machine> M =
      Win64EH::NTUWUnwindEmitter::getMachine(getContext().getTargetTriple());
  if (!M)
    return TokError("NTUW directives are not supported for this target");
  if (AllowCFA && getLexer().is(AsmToken::Identifier) &&
      getTok().getIdentifier().equals_insensitive("cfa")) {
    Register = 0;
    Lex();
    return false;
  }
  if (getLexer().is(AsmToken::Dollar))
    Lex();
  std::string Text;
  if (getLexer().is(AsmToken::Integer)) {
    int64_t Value = getTok().getIntVal();
    if (Value < 0 || Value > 31)
      return TokError("register number out of range");
    Text = std::to_string(Value);
  } else if (getLexer().is(AsmToken::Identifier)) {
    Text = getTok().getIdentifier().str();
  } else {
    return TokError("expected a register");
  }
  std::optional<unsigned> Value = NTRISCWinEH::parseRegisterName(*M, C, Text);
  if (!Value)
    return TokError(C == NTRISCWinEH::RegisterClass::FPR
                        ? "expected a floating-point register"
                    : C == NTRISCWinEH::RegisterClass::SPR
                        ? "expected lr, cr or ctr"
                        : "expected an integer register");
  Register = *Value;
  Lex();
  return false;
}

/// .seh_<rule> [register] [, operand]
bool COFFAsmParser::parseSEHDirectiveStateRule(StringRef Directive, SMLoc Loc) {
  StringRef Name = Directive.drop_front(strlen(".seh_"));
  unsigned Opcode = 0;
  for (unsigned Op = 0; Op < 0x20 && !Opcode; ++Op)
    if (const char *N = NTRISCWinEH::getDirectiveName(Op); N && Name == N)
      Opcode = Op;
  if (!Opcode)
    return Error(Loc, "unknown NTUW directive");

  unsigned Register = 0;
  int64_t Operand = 0;
  bool NeedComma = false;
  if (NTRISCWinEH::directiveHasRegister(Opcode)) {
    if (parseNTUWRegister(Register, NTRISCWinEH::getRegisterClass(Opcode)))
      return true;
    NeedComma = true;
  }
  if (NTRISCWinEH::directiveHasOperand(Opcode)) {
    if (Opcode == NTRISCWinEH::UOP_ReturnFromGPR &&
        getLexer().is(AsmToken::EndOfStatement)) {
      Operand = 0;
    } else {
      if (NeedComma && getParser().parseComma())
        return true;
      NTRISCWinEH::RegisterClass OperandClass =
          NTRISCWinEH::getOperandRegisterClass(Opcode);
      if (OperandClass != NTRISCWinEH::RegisterClass::None) {
        unsigned Source;
        if (parseNTUWRegister(Source, OperandClass))
          return true;
        Operand = Source;
      } else if (getParser().parseAbsoluteExpression(Operand)) {
        return true;
      }
    }
  }
  if (parseEOL())
    return true;
  getStreamer().emitWinCFIStateRule(Opcode, Register, Operand, Loc);
  return false;
}

/// .seh_establisher (register | cfa), offset
bool COFFAsmParser::parseSEHDirectiveEstablisher(StringRef, SMLoc Loc) {
  unsigned Register;
  int64_t Offset;
  if (parseNTUWRegister(Register, NTRISCWinEH::RegisterClass::GPR,
                        /*AllowCFA=*/true) ||
      getParser().parseComma() || getParser().parseAbsoluteExpression(Offset) ||
      parseEOL())
    return true;
  getStreamer().emitWinCFIEstablisher(Register, Offset, Loc);
  return false;
}

bool COFFAsmParser::parseSEHDirectiveEndProlog(StringRef, SMLoc Loc) {
  Lex();
  getStreamer().emitWinCFIEndProlog(Loc);
  return false;
}

bool COFFAsmParser::ParseSEHDirectiveBeginEpilog(StringRef, SMLoc Loc) {
  Lex();
  getStreamer().emitWinCFIBeginEpilogue(Loc);
  return false;
}

bool COFFAsmParser::ParseSEHDirectiveEndEpilog(StringRef, SMLoc Loc) {
  Lex();
  getStreamer().emitWinCFIEndEpilogue(Loc);
  return false;
}

bool COFFAsmParser::ParseSEHDirectiveUnwindV2Start(StringRef, SMLoc Loc) {
  Lex();
  getStreamer().emitWinCFIUnwindV2Start(Loc);
  return false;
}

bool COFFAsmParser::ParseSEHDirectiveUnwindVersion(StringRef, SMLoc Loc) {
  int64_t Version;
  if (getParser().parseIntToken(Version, "expected unwind version number"))
    return true;

  if ((Version < 1) || (Version > UINT8_MAX))
    return Error(Loc, "invalid unwind version");

  if (getLexer().isNot(AsmToken::EndOfStatement))
    return TokError("unexpected token in directive");

  Lex();
  getStreamer().emitWinCFIUnwindVersion(Version, Loc);
  return false;
}

bool COFFAsmParser::parseAtUnwindOrAtExcept(bool &unwind, bool &except) {
  StringRef identifier;
  if (getLexer().isNot(AsmToken::At) && getLexer().isNot(AsmToken::Percent))
    return TokError("a handler attribute must begin with '@' or '%'");
  SMLoc startLoc = getLexer().getLoc();
  Lex();
  if (getParser().parseIdentifier(identifier))
    return Error(startLoc, "expected @unwind or @except");
  if (identifier == "unwind")
    unwind = true;
  else if (identifier == "except")
    except = true;
  else
    return Error(startLoc, "expected @unwind or @except");
  return false;
}

MCAsmParserExtension *llvm::createCOFFAsmParser() { return new COFFAsmParser; }
