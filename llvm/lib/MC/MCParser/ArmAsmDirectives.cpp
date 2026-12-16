//===- ArmAsmDirectives.cpp - Microsoft ARMASM Core Directives ------------===//
//
// Part of the LLVM Project, under the Apache License v2.0 with LLVM Exceptions.
// See https://llvm.org/LICENSE.txt for license information.
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
//
//===----------------------------------------------------------------------===//
//
// Implements ARMASM section, linkage, symbol, data, storage, alignment,
// binary include, and mode directives cleanly over MCStreamer.
//
//===----------------------------------------------------------------------===//

#include "ArmAsmParserImpl.h"
#include "ArmAsmDebugInfo.h"
#include "llvm/ADT/APFloat.h"
#include "llvm/ADT/SmallString.h"
#include "llvm/ADT/StringExtras.h"
#include "llvm/BinaryFormat/COFF.h"
#include "llvm/MC/MCContext.h"
#include "llvm/MC/MCExpr.h"
#include "llvm/MC/MCParser/MCTargetAsmParser.h"
#include "llvm/MC/MCSectionCOFF.h"
#include "llvm/MC/MCStreamer.h"
#include "llvm/MC/MCSubtargetInfo.h"
#include "llvm/MC/MCSymbol.h"
#include "llvm/Support/Alignment.h"
#include "llvm/Support/FileSystem.h"
#include "llvm/Support/MathExtras.h"
#include "llvm/Support/MemoryBuffer.h"
#include "llvm/Support/Path.h"

using namespace llvm;

namespace {

/// Parse an AREA section specification of the form:
///   `|name|` or `name` or `|name|{|comdat|}` or `name{comdat}`.
bool parseAreaSpec(StringRef Spec, std::string &SecName,
                   std::string &ComdatKey, std::string &CanonicalKey) {
  Spec = Spec.trim();
  if (Spec.empty())
    return false;

  StringRef RawSec;
  StringRef Rest;
  if (Spec.front() == '|') {
    size_t CloseBar = Spec.find('|', 1);
    if (CloseBar == StringRef::npos)
      return false;
    RawSec = Spec.slice(1, CloseBar);
    Rest = Spec.substr(CloseBar + 1).trim();
  } else {
    size_t Brace = Spec.find('{');
    if (Brace == StringRef::npos) {
      RawSec = Spec;
      Rest = "";
    } else {
      RawSec = Spec.slice(0, Brace).trim();
      Rest = Spec.substr(Brace).trim();
    }
  }

  SecName = RawSec.str();
  ComdatKey.clear();

  if (!Rest.empty()) {
    if (!Rest.starts_with('{') || !Rest.ends_with('}'))
      return false;
    StringRef Inner = Rest.slice(1, Rest.size() - 1).trim();
    ComdatKey = unquoteArmAsmIdentifier(Inner).str();
    if (ComdatKey.empty())
      return false;
  }

  CanonicalKey = SecName;
  if (!ComdatKey.empty()) {
    CanonicalKey.push_back('{');
    CanonicalKey.append(ComdatKey);
    CanonicalKey.push_back('}');
  }
  return !SecName.empty();
}

/// Evaluate a constant integer expression using ArmAsmExpr.
bool evalConstInt(ArmAsmParserImpl &P, StringRef ExprStr, int64_t &ValOut) {
  ArmAsmValue Val;
  ArmAsmDiag Diag;
  ArmAsmExprContext EC = P.makeExprContext(/*AllowSymbolic=*/false);
  if (!evaluateArmAsmExpr(ExprStr, EC, Val, Diag)) {
    P.emitArmError(Diag.Code ? Diag.Code : 2173, Diag.Message);
    return false;
  }
  if (!Val.isArithmetic()) {
    P.emitArmError(2007, "expected constant arithmetic expression");
    return false;
  }
  ValOut = Val.getArithmetic();
  return true;
}

/// Evaluate an integer or symbolic MCExpr.
bool evalDataExpr(ArmAsmParserImpl &P, StringRef ExprStr,
                  const MCExpr *&ExprOut, std::optional<int64_t> &ConstOut) {
  ArmAsmValue Val;
  ArmAsmDiag Diag;
  ArmAsmExprContext EC = P.makeExprContext(/*AllowSymbolic=*/true);
  if (!evaluateArmAsmExpr(ExprStr, EC, Val, Diag)) {
    P.emitArmError(Diag.Code ? Diag.Code : 2173, Diag.Message);
    return false;
  }
  if (Val.isArithmetic()) {
    ConstOut = Val.getArithmetic();
    ExprOut = MCConstantExpr::create(Val.getArithmetic(), P.getContext());
    return true;
  }
  if (Val.isSymbolic()) {
    ConstOut = std::nullopt;
    ExprOut = Val.getExpr();
    return true;
  }
  P.emitArmError(2007, "expected arithmetic or symbolic expression");
  return false;
}

bool isValueInWidthRange(int64_t Val, unsigned Width) {
  if (Width >= 8)
    return true;
  unsigned Bits = Width * 8;
  return isIntN(Bits, Val) || isUIntN(Bits, static_cast<uint64_t>(Val));
}

bool emitAlignedDataHeader(ArmAsmParserImpl &P, StringRef Label,
                           unsigned AlignBytes, bool Aligned) {
  P.ensureSectionEmitted();
  if (Aligned && AlignBytes > 1) {
    uint64_t &Off = P.AreaOffsets[P.CurAreaCanonicalKey];
    Off = alignTo(Off, AlignBytes);
    if (!P.IsPass1)
      P.getStreamer().emitValueToAlignment(Align(AlignBytes), 0);
  }
  P.emitLabelIfPresent(Label);
  if (!P.IsPass1) {
    P.CurLinePCSym = P.getContext().createTempSymbol();
    P.getStreamer().emitLabel(P.CurLinePCSym);
  }
  return false;
}

bool handleArea(ArmAsmParserImpl &P, StringRef Label, StringRef Args) {
  if (!Label.empty())
    return P.emitArmError(2078,
                          "AREA directive cannot define a starting line symbol");

  auto Parts = splitArmAsmOperands(Args);
  if (Parts.empty())
    return P.emitArmError(2075, "expected section name in AREA directive");

  std::string SecName, ComdatKey, CanonicalKey;
  if (!parseAreaSpec(Parts[0], SecName, ComdatKey, CanonicalKey))
    return P.emitArmError(2084,
                          "improper line syntax; usage: <section_name>{<Comdat_Symbol>}");

  bool HasCode = false;
  bool HasData = false;
  bool HasReadOnly = false;
  bool HasReadWrite = false;
  bool HasNoInit = false;
  bool HasAlign = false;
  unsigned AlignLog2 = P.Opts.Is64Bit ? 3 : 2;
  std::string AssocSpec;

  for (size_t I = 1; I < Parts.size(); ++I) {
    StringRef Attr = Parts[I].trim();
    if (Attr.empty())
      continue;
    std::string Upper = Attr.upper();
    StringRef U(Upper);

    if (U == "CODE") {
      HasCode = true;
    } else if (U == "DATA") {
      HasData = true;
    } else if (U == "READONLY") {
      HasReadOnly = true;
    } else if (U == "READWRITE") {
      HasReadWrite = true;
    } else if (U == "NOINIT") {
      HasNoInit = true;
    } else if (U == "PDATA") {
      HasData = true;
      HasReadOnly = true;
    } else if (U == "THUMB") {
      HasCode = true;
    } else if (U == "ARM") {
      HasCode = true;
    } else if (U == "CODEALIGN" || U == "ZEROALIGN" || U == "COMDEF" ||
               U == "COMMON" || U == "ENTRY" || U == "NOALLOC") {
      // Accepted MS AREA attributes.
    } else if (U.starts_with("ALIGN=")) {
      StringRef ValStr = Attr.substr(6).trim();
      int64_t A = 0;
      if (!evalConstInt(P, ValStr, A) || A < 0 || A > 13)
        return P.emitArmError(2209, "ALIGN value out of range (0..13)");
      AlignLog2 = static_cast<unsigned>(A);
      HasAlign = true;
    } else if (U.starts_with("ASSOC=")) {
      AssocSpec = Attr.substr(6).trim().str();
    } else {
      return P.emitArmError(2041, "unknown section flag: " + Attr);
    }
  }

  // Re-entering an already-created AREA reuses its exact MCSectionCOFF.
  if (!P.IsPass1 && P.CurSectionSwitched)
    P.getTargetParser().flushPendingInstructions(P.getStreamer());
  P.LastEmitSym = nullptr;
  P.LastEmitSize = 0;
  P.CurLinePCSym = nullptr;
  P.CurLocalScopeID++;
  P.CurRoutineName.clear();
  auto ExistingIt = P.Areas.find(CanonicalKey);
  if (ExistingIt != P.Areas.end()) {
    auto &Rec = ExistingIt->second;
    if (HasAlign && AlignLog2 > Rec.AlignLog2) {
      Rec.AlignLog2 = AlignLog2;
      if (Rec.Section)
        Rec.Section->setAlignment(Align(1ULL << AlignLog2));
    }
    P.CurSection = Rec.Section;
    P.CurAreaName = SecName;
    P.CurAreaCanonicalKey = CanonicalKey;
    P.CurAreaIsCode = Rec.IsCode;
    P.CurAreaNoInit = Rec.NoInit;
    P.CurAreaAlignLog2 = Rec.AlignLog2;
    P.CurSectionSwitched = false;
    return false;
  }

  // Default AREA type if neither CODE nor DATA was given.
  if (!HasCode && !HasData)
    HasData = true;
  if (!HasReadOnly && !HasReadWrite) {
    if (HasCode)
      HasReadOnly = true;
    else
      HasReadWrite = true;
  }

  unsigned Chars = COFF::IMAGE_SCN_MEM_READ;
  if (HasCode) {
    Chars |= COFF::IMAGE_SCN_CNT_CODE | COFF::IMAGE_SCN_MEM_EXECUTE;
  } else if (HasNoInit) {
    Chars |= COFF::IMAGE_SCN_CNT_UNINITIALIZED_DATA;
  } else {
    Chars |= COFF::IMAGE_SCN_CNT_INITIALIZED_DATA;
  }
  if (HasReadWrite && !HasReadOnly)
    Chars |= COFF::IMAGE_SCN_MEM_WRITE;

  std::string AssocComdat;
  if (!AssocSpec.empty()) {
    std::string AssocSecName, AssocKey;
    if (!parseAreaSpec(AssocSpec, AssocSecName, AssocComdat, AssocKey) ||
        AssocComdat.empty())
      return P.emitArmError(
          2084, "improper line syntax; usage: <section_name>{<Comdat_Symbol>}");
    Chars |= COFF::IMAGE_SCN_LNK_COMDAT;
  } else if (!ComdatKey.empty()) {
    Chars |= COFF::IMAGE_SCN_LNK_COMDAT;
  }

  MCSectionCOFF *Sec = nullptr;
  if (!P.IsPass1) {
    if (!AssocComdat.empty()) {
      unsigned UID = P.NextAreaUniqueID++;
      Sec = P.getContext().getCOFFSection(
          SecName, Chars, AssocComdat, COFF::IMAGE_COMDAT_SELECT_ASSOCIATIVE,
          UID);
    } else if (!ComdatKey.empty()) {
      Sec = P.getContext().getCOFFSection(
          SecName, Chars, ComdatKey, COFF::IMAGE_COMDAT_SELECT_NODUPLICATES);
    } else {
      Sec = P.getContext().getCOFFSection(SecName, Chars);
    }
    Sec->setAlignment(Align(1ULL << AlignLog2));
  }

  ArmAsmParserImpl::AreaRecord Rec;
  Rec.Section = Sec;
  Rec.ComdatKey = ComdatKey;
  Rec.AlignLog2 = AlignLog2;
  Rec.IsCode = HasCode;
  Rec.NoInit = HasNoInit;
  P.Areas[CanonicalKey] = Rec;

  P.CurSection = Sec;
  P.CurAreaName = SecName;
  P.CurAreaCanonicalKey = CanonicalKey;
  P.CurAreaIsCode = HasCode;
  P.CurAreaNoInit = HasNoInit;
  P.CurAreaAlignLog2 = AlignLog2;
  P.CurSectionSwitched = false;
  return false;
}

bool handleProc(ArmAsmParserImpl &P, StringRef Label, StringRef Args) {
  if (Label.empty())
    return P.emitArmError(2075, "PROC directive requires a label");

  P.ensureSectionEmitted();
  StringRef Name = unquoteArmAsmIdentifier(Label);
  if (Name.empty())
    return P.emitArmError(2075, "PROC directive requires a non-empty label");
  P.InProc = true;
  P.CurProcName = Name.str();
  P.DefinedLabels[Name] = true;
  P.SymbolSizes.try_emplace(Name, 0);
  if (P.IsPass1) {
    P.Pass1LabelLocations[Name] = {P.CurAreaCanonicalKey,
                                   P.AreaOffsets[P.CurAreaCanonicalKey]};
  } else {
    MCSymbol *Sym = P.getContext().getOrCreateSymbol(Name);
    bool IsGlobal =
        P.ExportedSymbols.contains(Name) || P.Pass1ExportedSymbols.contains(Name);
    if (P.getContext().getTargetTriple().isOSBinFormatCOFF()) {
      P.getStreamer().beginCOFFSymbolDef(Sym);
      P.getStreamer().emitCOFFSymbolStorageClass(
          IsGlobal ? COFF::IMAGE_SYM_CLASS_EXTERNAL
                   : COFF::IMAGE_SYM_CLASS_STATIC);
      P.getStreamer().emitCOFFSymbolType(COFF::IMAGE_SYM_DTYPE_FUNCTION
                                         << COFF::SCT_COMPLEX_TYPE_SHIFT);
      P.getStreamer().endCOFFSymbolDef();
    }
    P.getStreamer().emitLabel(Sym);
    if (P.DebugInfo)
      P.DebugInfo->onProcBegin(Sym, Name, IsGlobal);
  }
  return false;
}

bool handleEndp(ArmAsmParserImpl &P, StringRef Label) {
  if (!Label.empty() && unquoteArmAsmIdentifier(Label) != P.CurProcName)
    P.emitLabelIfPresent(Label);
  if (!P.IsPass1 && P.DebugInfo)
    P.DebugInfo->onProcEnd();
  P.InProc = false;
  P.CurProcName.clear();
  return false;
}

bool handleExport(ArmAsmParserImpl &P, StringRef Label, StringRef Args) {
  if (!Label.empty())
    return P.emitArmError(2078,
                          "EXPORT directive cannot define a starting line symbol");
  StringRef Rest = Args.trim();
  if (Rest.empty())
    return P.emitArmError(2075, "expected symbol name in EXPORT directive");

  // Parse symbol name followed by optional [DATA]/[FUNC]/[WEAK] or , WEAK.
  StringRef SymToken;
  StringRef Attrs;
  if (Rest.front() == '|') {
    size_t EndBar = Rest.find('|', 1);
    if (EndBar == StringRef::npos)
      return P.emitArmError(2003, "unterminated bar-quoted identifier");
    SymToken = Rest.slice(0, EndBar + 1);
    Attrs = Rest.substr(EndBar + 1).trim();
  } else {
    size_t Sep = Rest.find_first_of(" \t,[");
    if (Sep == StringRef::npos) {
      SymToken = Rest;
    } else {
      SymToken = Rest.slice(0, Sep);
      Attrs = Rest.substr(Sep).trim();
    }
  }

  StringRef SymName = unquoteArmAsmIdentifier(SymToken);
  if (SymName.empty())
    return P.emitArmError(2075, "expected symbol name in EXPORT directive");
  bool IsWeak = false;
  if (!Attrs.empty()) {
    if (Attrs.starts_with('[')) {
      size_t Close = Attrs.find(']');
      if (Close == StringRef::npos)
        return P.emitArmError(2075, "improper line syntax; expected: ']'");
      StringRef Inner = Attrs.slice(1, Close).trim();
      StringRef Trailing = Attrs.substr(Close + 1).trim();
      if (!Trailing.empty())
        return P.emitArmError(2075, "unexpected trailing tokens in EXPORT: " +
                                        Trailing);
      auto AttrList = splitArmAsmOperands(Inner);
      for (StringRef A : AttrList) {
        if (A.equals_insensitive("WEAK"))
          IsWeak = true;
        else if (A.equals_insensitive("DATA") || A.equals_insensitive("FUNC") ||
                 A.equals_insensitive("DYNAMIC")) {
          // Accepted attributes.
        } else if (!A.empty()) {
          return P.emitArmError(2039, "unknown EXPORT attribute: " + A);
        }
      }
    } else if (Attrs.starts_with(',')) {
      StringRef AfterComma = Attrs.drop_front().trim();
      if (AfterComma.equals_insensitive("WEAK"))
        IsWeak = true;
      else if (AfterComma.equals_insensitive("DYNAMIC") ||
               AfterComma.equals_insensitive("DATA") ||
               AfterComma.equals_insensitive("FUNC")) {
        // Accepted attributes.
      } else {
        return P.emitArmError(2039, "unknown EXPORT attribute: " + AfterComma);
      }
    } else {
      return P.emitArmError(2075,
                            "unexpected token in EXPORT directive: " + Attrs);
    }
  }

  P.ExportedSymbols[SymName] = true;
  if (P.IsPass1)
    P.Pass1ExportedSymbols[SymName] = true;
  if (!P.IsPass1) {
    MCSymbol *Sym = P.getContext().getOrCreateSymbol(SymName);
    P.getStreamer().emitSymbolAttribute(Sym,
                                        IsWeak ? MCSA_Weak : MCSA_Global);
  }
  return false;
}

bool handleImport(ArmAsmParserImpl &P, StringRef Label, StringRef Args) {
  if (!Label.empty())
    return P.emitArmError(2078,
                          "IMPORT directive cannot define a starting line symbol");
  StringRef Rest = Args.trim();
  if (Rest.empty())
    return P.emitArmError(2075, "expected symbol name in IMPORT directive");

  StringRef SymToken;
  StringRef Attrs;
  if (Rest.front() == '|') {
    size_t EndBar = Rest.find('|', 1);
    if (EndBar == StringRef::npos)
      return P.emitArmError(2003, "unterminated bar-quoted identifier");
    SymToken = Rest.slice(0, EndBar + 1);
    Attrs = Rest.substr(EndBar + 1).trim();
  } else {
    size_t Sep = Rest.find_first_of(" \t,[");
    if (Sep == StringRef::npos) {
      SymToken = Rest;
    } else {
      SymToken = Rest.slice(0, Sep);
      Attrs = Rest.substr(Sep).trim();
    }
  }

  StringRef SymName = unquoteArmAsmIdentifier(SymToken);
  if (SymName.empty())
    return P.emitArmError(2075, "expected symbol name in IMPORT directive");
  std::string WeakFallback;

  if (!Attrs.empty()) {
    if (Attrs.starts_with('[')) {
      size_t Close = Attrs.find(']');
      if (Close == StringRef::npos)
        return P.emitArmError(2075, "improper line syntax; expected: ']'");
      StringRef Trailing = Attrs.substr(Close + 1).trim();
      if (!Trailing.empty())
        return P.emitArmError(2075, "unexpected trailing tokens in IMPORT: " +
                                        Trailing);
      // Matches real MS armasm/armasm64 warning A4039.
      if (!P.IsPass1)
        P.emitArmWarning(
            4039,
            "[ attribute does not pertain to a relocatable module; ignored");
    } else if (Attrs.starts_with(',')) {
      StringRef AfterComma = Attrs.drop_front().trim();
      if (AfterComma.starts_with_insensitive("WEAK") &&
          (AfterComma.size() == 4 || AfterComma[4] == ' ' ||
           AfterComma[4] == '\t' || AfterComma[4] == ',')) {
        StringRef Tail = AfterComma.drop_front(4).trim();
        if (Tail.empty()) {
          // Matches real MS armasm/armasm64 warning A4080.
          if (!P.IsPass1)
            P.emitArmWarning(
                4080,
                "improper line syntax; missing weak alias; symbol defined as external");
        } else {
          WeakFallback = unquoteArmAsmIdentifier(Tail).str();
          if (WeakFallback.empty())
            return P.emitArmError(2075, "expected weak alias symbol in IMPORT");
        }
      } else if (AfterComma.equals_insensitive("DYNAMIC")) {
        // Accepted attribute.
      } else {
        return P.emitArmError(2039, "unknown IMPORT attribute: " + AfterComma);
      }
    } else {
      return P.emitArmError(2075,
                            "unexpected token in IMPORT directive: " + Attrs);
    }
  }

  P.ImportedSymbols[SymName] = true;
  if (!P.IsPass1) {
    MCSymbol *Sym = P.getContext().getOrCreateSymbol(SymName);
    if (!WeakFallback.empty()) {
      MCSymbol *Fallback = P.getContext().getOrCreateSymbol(WeakFallback);
      P.getStreamer().emitWeakReference(Sym, Fallback);
    } else {
      P.getStreamer().emitSymbolAttribute(Sym, MCSA_Global);
    }
  }
  return false;
}

bool handleAlias(ArmAsmParserImpl &P, StringRef Label, StringRef Args) {
  if (!Label.empty())
    return P.emitArmError(
        2078,
        "improper line syntax; ALIAS directive can not define a starting line symbol");

  auto Parts = splitArmAsmOperands(Args);
  if (Parts.size() != 2)
    return P.emitArmError(2177, "improper line syntax; expected comma");

  StringRef TargetName = unquoteArmAsmIdentifier(Parts[0].trim());
  StringRef AliasName = unquoteArmAsmIdentifier(Parts[1].trim());
  if (TargetName.empty() || AliasName.empty())
    return P.emitArmError(2075, "expected symbol names in ALIAS directive");

  if (!P.IsPass1) {
    MCSymbol *TargetSym = P.getContext().getOrCreateSymbol(TargetName);
    MCSymbol *AliasSym = P.getContext().getOrCreateSymbol(AliasName);
    P.getStreamer().emitAssignment(
        AliasSym, MCSymbolRefExpr::create(TargetSym, P.getContext()));
  }
  return false;
}

bool handleCommon(ArmAsmParserImpl &P, StringRef Label, StringRef Args) {
  auto Parts = splitArmAsmOperands(Args);
  if (Parts.empty() || Parts.size() > 3)
    return P.emitArmError(2075, "usage: COMMON symbol [, size [, align]]");

  StringRef SymName = unquoteArmAsmIdentifier(Parts[0].trim());
  if (SymName.empty())
    return P.emitArmError(2075, "expected symbol name in COMMON directive");
  int64_t Size = 0;
  if (Parts.size() >= 2 && (!evalConstInt(P, Parts[1], Size) || Size < 0))
    return P.emitArmError(2209, "invalid COMMON size");

  uint64_t Alignment = 4;
  if (Parts.size() == 3) {
    int64_t A = 0;
    if (!evalConstInt(P, Parts[2], A) || A <= 0 || !isPowerOf2_64(A) ||
        A > 8192)
      return P.emitArmError(
          2209, "COMMON alignment must be a power of two (1..8192)");
    Alignment = static_cast<uint64_t>(A);
  }

  P.SymbolSizes[SymName] = Size;
  if (!P.IsPass1) {
    MCSymbol *Sym = P.getContext().getOrCreateSymbol(SymName);
    if (Size == 0)
      P.getStreamer().emitSymbolAttribute(Sym, MCSA_Global);
    else
      P.getStreamer().emitCommonSymbol(Sym, static_cast<uint64_t>(Size),
                                       Align(Alignment));
  }
  return false;
}

bool handleEqu(ArmAsmParserImpl &P, StringRef Label, StringRef Args) {
  if (Label.empty())
    return P.emitArmError(2075, "EQU directive requires a label");

  auto Parts = splitArmAsmOperands(Args);
  if (Parts.empty())
    return P.emitArmError(2075, "EQU directive requires an expression");

  ArmAsmValue Val;
  ArmAsmDiag Diag;
  ArmAsmExprContext EC = P.makeExprContext(/*AllowSymbolic=*/true);
  if (!evaluateArmAsmExpr(Parts[0], EC, Val, Diag)) {
    P.emitArmError(Diag.Code ? Diag.Code : 2173, Diag.Message);
    return true;
  }

  StringRef Name = unquoteArmAsmIdentifier(Label);
  if (Name.empty())
    return P.emitArmError(2075, "EQU directive requires a non-empty label");
  P.Symbols[Name] = Val;
  if (P.IsPass1 && !Val.isSymbolic())
    P.Pass1Symbols[Name] = Val;

  if (!P.IsPass1 && P.ExportedSymbols.contains(Name)) {
    MCSymbol *Sym = P.getContext().getOrCreateSymbol(Name);
    if (Val.isArithmetic()) {
      P.getStreamer().emitAssignment(
          Sym, MCConstantExpr::create(Val.getArithmetic(), P.getContext()));
    } else if (Val.isSymbolic()) {
      P.getStreamer().emitAssignment(Sym, Val.getExpr());
    }
  }
  return false;
}

bool handleDcb(ArmAsmParserImpl &P, StringRef Label, StringRef Args) {
  if (P.CurAreaNoInit)
    return P.emitArmError(2085, "cannot emit initialized data in NOINIT area");
  emitAlignedDataHeader(P, Label, 1, /*Aligned=*/false);
  auto Items = splitArmAsmOperands(Args);
  if (Items.empty())
    return P.emitArmError(2075, "expected operand(s) for DCB");

  int64_t TotalBytes = 0;
  for (StringRef Item : Items) {
    ArmAsmValue Val;
    ArmAsmDiag Diag;
    ArmAsmExprContext EC = P.makeExprContext(/*AllowSymbolic=*/true);
    if (!evaluateArmAsmExpr(Item, EC, Val, Diag)) {
      P.emitArmError(Diag.Code ? Diag.Code : 2173, Diag.Message);
      return true;
    }
    if (Val.isString()) {
      unsigned Len = static_cast<unsigned>(Val.getString().size());
      TotalBytes += static_cast<int64_t>(Len);
      if (!P.IsPass1) {
        MCSymbol *AtSym = P.getContext().createTempSymbol();
        P.getStreamer().emitLabel(AtSym);
        P.LastEmitSym = AtSym;
        P.LastEmitSize = Len;
        P.getStreamer().emitBytes(Val.getString());
      }
    } else if (Val.isArithmetic()) {
      if (!isValueInWidthRange(Val.getArithmetic(), 1))
        return P.emitArmError(2209, "Immediate value " +
                                        Twine(Val.getArithmetic()) +
                                        " out of range");
      TotalBytes += 1;
      if (!P.IsPass1) {
        MCSymbol *AtSym = P.getContext().createTempSymbol();
        P.getStreamer().emitLabel(AtSym);
        P.LastEmitSym = AtSym;
        P.LastEmitSize = 1;
        P.getStreamer().emitInt8(static_cast<uint8_t>(Val.getArithmetic()));
      }
    } else if (Val.isSymbolic()) {
      TotalBytes += 1;
      if (!P.IsPass1) {
        MCSymbol *AtSym = P.getContext().createTempSymbol();
        P.getStreamer().emitLabel(AtSym);
        P.LastEmitSym = AtSym;
        P.LastEmitSize = 1;
        P.getStreamer().emitValue(Val.getExpr(), 1, P.CurLoc.Loc);
      }
    } else {
      return P.emitArmError(2007, "invalid operand type for DCB");
    }
  }

  P.AreaOffsets[P.CurAreaCanonicalKey] += static_cast<uint64_t>(TotalBytes);
  if (!Label.empty())
    P.SymbolSizes[unquoteArmAsmIdentifier(Label)] = TotalBytes;
  return false;
}

bool splitSymbolPlusAddend(const MCExpr *Expr, MCSymbol *&BaseSym,
                           int64_t &Addend) {
  if (auto *SRE = dyn_cast<MCSymbolRefExpr>(Expr)) {
    BaseSym = const_cast<MCSymbol *>(&SRE->getSymbol());
    Addend = 0;
    return true;
  }
  if (auto *Bin = dyn_cast<MCBinaryExpr>(Expr)) {
    int64_t Const = 0;
    if (Bin->getOpcode() == MCBinaryExpr::Add) {
      if (splitSymbolPlusAddend(Bin->getLHS(), BaseSym, Addend) &&
          Bin->getRHS()->evaluateAsAbsolute(Const)) {
        Addend += Const;
        return true;
      }
      if (splitSymbolPlusAddend(Bin->getRHS(), BaseSym, Addend) &&
          Bin->getLHS()->evaluateAsAbsolute(Const)) {
        Addend += Const;
        return true;
      }
    } else if (Bin->getOpcode() == MCBinaryExpr::Sub) {
      if (splitSymbolPlusAddend(Bin->getLHS(), BaseSym, Addend) &&
          Bin->getRHS()->evaluateAsAbsolute(Const)) {
        Addend -= Const;
        return true;
      }
    }
  }
  return false;
}

StringRef getCOFFRelocName(bool Is64Bit, uint64_t Type) {
  if (Is64Bit) {
    switch (Type) {
    case COFF::IMAGE_REL_ARM64_ABSOLUTE:
      return "IMAGE_REL_ARM64_ABSOLUTE";
    case COFF::IMAGE_REL_ARM64_ADDR32:
      return "IMAGE_REL_ARM64_ADDR32";
    case COFF::IMAGE_REL_ARM64_ADDR32NB:
      return "IMAGE_REL_ARM64_ADDR32NB";
    case COFF::IMAGE_REL_ARM64_BRANCH26:
      return "IMAGE_REL_ARM64_BRANCH26";
    case COFF::IMAGE_REL_ARM64_PAGEBASE_REL21:
      return "IMAGE_REL_ARM64_PAGEBASE_REL21";
    case COFF::IMAGE_REL_ARM64_REL21:
      return "IMAGE_REL_ARM64_REL21";
    case COFF::IMAGE_REL_ARM64_PAGEOFFSET_12A:
      return "IMAGE_REL_ARM64_PAGEOFFSET_12A";
    case COFF::IMAGE_REL_ARM64_PAGEOFFSET_12L:
      return "IMAGE_REL_ARM64_PAGEOFFSET_12L";
    case COFF::IMAGE_REL_ARM64_SECREL:
      return "IMAGE_REL_ARM64_SECREL";
    case COFF::IMAGE_REL_ARM64_SECREL_LOW12A:
      return "IMAGE_REL_ARM64_SECREL_LOW12A";
    case COFF::IMAGE_REL_ARM64_SECREL_HIGH12A:
      return "IMAGE_REL_ARM64_SECREL_HIGH12A";
    case COFF::IMAGE_REL_ARM64_SECREL_LOW12L:
      return "IMAGE_REL_ARM64_SECREL_LOW12L";
    case COFF::IMAGE_REL_ARM64_TOKEN:
      return "IMAGE_REL_ARM64_TOKEN";
    case COFF::IMAGE_REL_ARM64_SECTION:
      return "IMAGE_REL_ARM64_SECTION";
    case COFF::IMAGE_REL_ARM64_ADDR64:
      return "IMAGE_REL_ARM64_ADDR64";
    case COFF::IMAGE_REL_ARM64_BRANCH19:
      return "IMAGE_REL_ARM64_BRANCH19";
    case COFF::IMAGE_REL_ARM64_BRANCH14:
      return "IMAGE_REL_ARM64_BRANCH14";
    case COFF::IMAGE_REL_ARM64_REL32:
      return "IMAGE_REL_ARM64_REL32";
    default:
      return "";
    }
  }
  switch (Type) {
  case COFF::IMAGE_REL_ARM_ABSOLUTE:
    return "IMAGE_REL_ARM_ABSOLUTE";
  case COFF::IMAGE_REL_ARM_ADDR32:
    return "IMAGE_REL_ARM_ADDR32";
  case COFF::IMAGE_REL_ARM_ADDR32NB:
    return "IMAGE_REL_ARM_ADDR32NB";
  case COFF::IMAGE_REL_ARM_BRANCH24:
    return "IMAGE_REL_ARM_BRANCH24";
  case COFF::IMAGE_REL_ARM_BRANCH11:
    return "IMAGE_REL_ARM_BRANCH11";
  case COFF::IMAGE_REL_ARM_TOKEN:
    return "IMAGE_REL_ARM_TOKEN";
  case COFF::IMAGE_REL_ARM_BLX24:
    return "IMAGE_REL_ARM_BLX24";
  case COFF::IMAGE_REL_ARM_BLX11:
    return "IMAGE_REL_ARM_BLX11";
  case COFF::IMAGE_REL_ARM_REL32:
    return "IMAGE_REL_ARM_REL32";
  case COFF::IMAGE_REL_ARM_SECTION:
    return "IMAGE_REL_ARM_SECTION";
  case COFF::IMAGE_REL_ARM_SECREL:
    return "IMAGE_REL_ARM_SECREL";
  case COFF::IMAGE_REL_ARM_MOV32A:
    return "IMAGE_REL_ARM_MOV32A";
  case COFF::IMAGE_REL_ARM_MOV32T:
    return "IMAGE_REL_ARM_MOV32T";
  case COFF::IMAGE_REL_ARM_BRANCH20T:
    return "IMAGE_REL_ARM_BRANCH20T";
  case COFF::IMAGE_REL_ARM_BRANCH24T:
    return "IMAGE_REL_ARM_BRANCH24T";
  case COFF::IMAGE_REL_ARM_BLX23T:
    return "IMAGE_REL_ARM_BLX23T";
  case COFF::IMAGE_REL_ARM_PAIR:
    return "IMAGE_REL_ARM_PAIR";
  default:
    return "";
  }
}

bool handleDcInt(ArmAsmParserImpl &P, StringRef Label, StringRef Args,
                 unsigned Width, bool Aligned) {
  if (P.CurAreaNoInit)
    return P.emitArmError(2085, "cannot emit initialized data in NOINIT area");
  // Microsoft armasm and armasm64 cap natural alignment of DCQ to 4 bytes.
  emitAlignedDataHeader(P, Label, std::min(Width, 4u), Aligned);
  auto Items = splitArmAsmOperands(Args);
  if (Items.empty())
    return P.emitArmError(2075, "expected operand(s) for data directive");

  int64_t TotalBytes = 0;
  for (StringRef Item : Items) {
    P.flushPendingData();
    const MCExpr *Expr = nullptr;
    std::optional<int64_t> ConstVal;
    if (!evalDataExpr(P, Item, Expr, ConstVal))
      return true;
    if (ConstVal && !isValueInWidthRange(*ConstVal, Width))
      return P.emitArmError(2209, "Immediate value " + Twine(*ConstVal) +
                                      " out of range");
    TotalBytes += Width;
    if (!P.IsPass1) {
      MCSymbol *AtSym = P.getContext().createTempSymbol();
      P.getStreamer().emitLabel(AtSym);
      P.LastEmitSym = AtSym;
      P.LastEmitSize = Width;
      if (ConstVal) {
        uint64_t Raw = static_cast<uint64_t>(*ConstVal);
        if (Width < 8)
          Raw &= maskTrailingOnes<uint64_t>(Width * 8);
        P.getStreamer().emitIntValue(Raw, Width);
      } else {
        MCSymbol *BaseSym = nullptr;
        int64_t Addend = 0;
        splitSymbolPlusAddend(Expr, BaseSym, Addend);
        P.PendingData = {Width, Expr, BaseSym, Addend, AtSym, P.CurLoc.Loc};
      }
    }
  }

  P.AreaOffsets[P.CurAreaCanonicalKey] += static_cast<uint64_t>(TotalBytes);
  if (!Label.empty())
    P.SymbolSizes[unquoteArmAsmIdentifier(Label)] = TotalBytes;
  return false;
}

bool handleReloc(ArmAsmParserImpl &P, StringRef Label, StringRef Args) {
  if (!Label.empty())
    return P.emitArmError(
        2078, "RELOC directive cannot define a starting line symbol");

  auto Parts = splitArmAsmOperands(Args);
  if (Parts.empty() || Parts.size() > 2)
    return P.emitArmError(2075, "usage: RELOC reloc-type [, symbol]");

  int64_t RelocType = 0;
  if (!evalConstInt(P, Parts[0], RelocType) || RelocType < 0)
    return P.emitArmError(2209, "invalid RELOC type");

  StringRef RelocName =
      getCOFFRelocName(P.Opts.Is64Bit, static_cast<uint64_t>(RelocType));
  if (RelocName.empty())
    return P.emitArmError(2209,
                          "unsupported COFF relocation type: " + Twine(RelocType));

  if (P.IsPass1)
    return false;

  MCContext &Ctx = P.getContext();
  MCSymbol *ExplicitSym = nullptr;
  if (Parts.size() == 2) {
    bool LocalErr = false;
    std::string Rewritten =
        P.rewriteLocalLabelRefsInOperands(Parts[1].trim(), LocalErr);
    if (LocalErr)
      return true;
    StringRef SymName = unquoteArmAsmIdentifier(StringRef(Rewritten).trim());
    if (SymName.empty())
      return P.emitArmError(2075, "expected symbol name in RELOC directive");
    ExplicitSym = Ctx.getOrCreateSymbol(SymName);
  }

  if (P.PendingData) {
    auto PD = *P.PendingData;
    P.PendingData.reset();
    MCSymbol *TargetSym = ExplicitSym ? ExplicitSym : PD.BaseSym;
    if (!TargetSym)
      return P.emitArmError(
          2075, "preceding expression has no single symbol for RELOC");
    P.getStreamer().emitIntValue(static_cast<uint64_t>(PD.Addend), PD.Width);
    const MCExpr *OffsetExpr = MCSymbolRefExpr::create(PD.AtSym, Ctx);
    const MCExpr *TargetExpr = MCSymbolRefExpr::create(TargetSym, Ctx);
    P.getStreamer().emitRelocDirective(*OffsetExpr, RelocName, TargetExpr,
                                       P.CurLoc.Loc);
    return false;
  }

  if (!P.LastEmitSym)
    return P.emitArmError(
        2075, "RELOC directive must follow an instruction or data directive");

  if (P.LastEmitSize > 0) {
    unsigned NeededSize = 0;
    if (RelocName.ends_with("_ADDR64"))
      NeededSize = 8;
    else if (RelocName.ends_with("_SECTION"))
      NeededSize = 2;
    else if (RelocName.ends_with("_ADDR32") ||
             RelocName.ends_with("_ADDR32NB") ||
             RelocName.ends_with("_SECREL") || RelocName.ends_with("_REL32"))
      NeededSize = 4;
    if (NeededSize > P.LastEmitSize)
      P.emitArmWarning(4205,
                       "Previous data definition too small for requested "
                       "relocation; emitting anyway");
  }

  const MCExpr *OffsetExpr = MCSymbolRefExpr::create(P.LastEmitSym, Ctx);
  const MCExpr *TargetExpr =
      ExplicitSym ? MCSymbolRefExpr::create(ExplicitSym, Ctx) : nullptr;
  if (!TargetExpr && RelocType != 0)
    return P.emitArmError(
        2075, "RELOC requires a target symbol when preceding item has none");

  P.getStreamer().emitRelocDirective(*OffsetExpr, RelocName, TargetExpr,
                                     P.CurLoc.Loc);
  return false;
}

bool handleDcFloat(ArmAsmParserImpl &P, StringRef Label, StringRef Args,
                   bool IsDouble, bool Aligned) {
  if (P.CurAreaNoInit)
    return P.emitArmError(2085, "cannot emit initialized data in NOINIT area");
  unsigned Width = IsDouble ? 8 : 4;
  // Microsoft armasm and armasm64 cap natural alignment of DCFD to 4 bytes.
  emitAlignedDataHeader(P, Label, std::min(Width, 4u), Aligned);
  auto Items = splitArmAsmOperands(Args);
  if (Items.empty())
    return P.emitArmError(2075, "expected floating-point operand(s)");

  int64_t TotalBytes = 0;
  const fltSemantics &Sem =
      IsDouble ? APFloat::IEEEdouble() : APFloat::IEEEsingle();

  for (StringRef Item : Items) {
    StringRef S = Item.trim();
    APFloat F(Sem);
    Expected<APFloat::opStatus> Status =
        F.convertFromString(S, APFloat::rmNearestTiesToEven);
    if (!Status) {
      consumeError(Status.takeError());
      // Fall back to constant expression converted to float.
      int64_t IntVal = 0;
      if (!evalConstInt(P, S, IntVal))
        return true;
      F.convertFromAPInt(APInt(64, static_cast<uint64_t>(IntVal), true),
                         /*IsSigned=*/true, APFloat::rmNearestTiesToEven);
    }
    TotalBytes += Width;
    if (!P.IsPass1) {
      APInt Bits = F.bitcastToAPInt();
      P.getStreamer().emitIntValue(Bits.getZExtValue(), Width);
    }
  }

  P.AreaOffsets[P.CurAreaCanonicalKey] += static_cast<uint64_t>(TotalBytes);
  if (!Label.empty())
    P.SymbolSizes[unquoteArmAsmIdentifier(Label)] = TotalBytes;
  return false;
}

bool handleSpace(ArmAsmParserImpl &P, StringRef Label, StringRef Args) {
  P.ensureSectionEmitted();
  P.emitLabelIfPresent(Label);

  int64_t Count = 0;
  if (!evalConstInt(P, Args, Count) || Count < 0)
    return P.emitArmError(2209, "invalid SPACE size");

  P.AreaOffsets[P.CurAreaCanonicalKey] += static_cast<uint64_t>(Count);
  if (!Label.empty())
    P.SymbolSizes[unquoteArmAsmIdentifier(Label)] = Count;
  if (!P.IsPass1 && Count > 0)
    P.getStreamer().emitZeros(static_cast<uint64_t>(Count));
  return false;
}

bool handleFill(ArmAsmParserImpl &P, StringRef Label, StringRef Args) {
  P.ensureSectionEmitted();
  P.emitLabelIfPresent(Label);

  auto Parts = splitArmAsmOperands(Args);
  if (Parts.empty() || Parts.size() > 3)
    return P.emitArmError(2075, "usage: FILL expr [, value [, valuesize]]");

  int64_t NumBytes = 0;
  if (!evalConstInt(P, Parts[0], NumBytes) || NumBytes < 0)
    return P.emitArmError(2209, "invalid FILL byte count");

  int64_t Value = 0;
  if (Parts.size() >= 2 && !evalConstInt(P, Parts[1], Value))
    return true;

  int64_t ValueSize = 1;
  if (Parts.size() == 3) {
    if (!evalConstInt(P, Parts[2], ValueSize) ||
        (ValueSize != 1 && ValueSize != 2 && ValueSize != 4))
      return P.emitArmError(2209, "FILL valuesize must be 1, 2, or 4");
  }

  if (P.CurAreaNoInit && Value != 0)
    return P.emitArmError(2085, "cannot emit non-zero FILL in NOINIT area");

  if (NumBytes % ValueSize != 0)
    return P.emitArmError(2219, "Fill size must be a multiple of value size");

  if (Value < 0 || !isUIntN(static_cast<unsigned>(ValueSize * 8),
                            static_cast<uint64_t>(Value)))
    return P.emitArmError(2209, "Immediate value " + Twine(Value) +
                                    " out of range");

  P.AreaOffsets[P.CurAreaCanonicalKey] += static_cast<uint64_t>(NumBytes);
  if (!Label.empty())
    P.SymbolSizes[unquoteArmAsmIdentifier(Label)] = NumBytes;

  if (!P.IsPass1 && NumBytes > 0) {
    if (P.CurAreaNoInit) {
      P.getStreamer().emitZeros(static_cast<uint64_t>(NumBytes));
    } else if (ValueSize == 1) {
      P.getStreamer().emitFill(static_cast<uint64_t>(NumBytes),
                               static_cast<uint8_t>(Value));
    } else {
      const MCExpr *CountExpr =
          MCConstantExpr::create(NumBytes / ValueSize, P.getContext());
      P.getStreamer().emitFill(*CountExpr, ValueSize, Value, P.CurLoc.Loc);
    }
  }
  return false;
}

bool handleAlign(ArmAsmParserImpl &P, StringRef Label, StringRef Args) {
  P.ensureSectionEmitted();
  auto Parts = splitArmAsmOperands(Args);

  int64_t Alignment = 4;
  int64_t Offset = 0;
  int64_t Pad = 0;
  int64_t PadSize = 1;
  bool HasExplicitPad = false;

  if (Parts.size() >= 1 && !Parts[0].empty()) {
    if (!evalConstInt(P, Parts[0], Alignment) || Alignment <= 0 ||
        !isPowerOf2_64(static_cast<uint64_t>(Alignment)) || Alignment > 8192)
      return P.emitArmError(2209,
                            "ALIGN value must be a power of two (1..8192)");
  }
  if (Parts.size() >= 2 && !Parts[1].empty()) {
    if (!evalConstInt(P, Parts[1], Offset))
      return true;
  }
  if (Parts.size() >= 3 && !Parts[2].empty()) {
    if (!evalConstInt(P, Parts[2], Pad))
      return true;
    HasExplicitPad = true;
  }
  if (Parts.size() >= 4 && !Parts[3].empty()) {
    if (!evalConstInt(P, Parts[3], PadSize) ||
        (PadSize != 1 && PadSize != 2 && PadSize != 4))
      return P.emitArmError(2209, "ALIGN padsize must be 1, 2, or 4");
  }
  if (HasExplicitPad &&
      !isValueInWidthRange(Pad, static_cast<unsigned>(PadSize)))
    return P.emitArmError(2209, "Immediate value " + Twine(Pad) +
                                    " out of range");

  uint64_t AlignU = static_cast<uint64_t>(Alignment);
  uint64_t AreaAlignBytes = 1ULL << P.CurAreaAlignLog2;
  if (!P.IsPass1 && AlignU > AreaAlignBytes) {
    P.emitArmWarning(
        4228,
        "Alignment value exceeds AREA alignment; alignment not guaranteed");
  }

  uint64_t TargetRem = 0;
  if (Offset < 0 || static_cast<uint64_t>(Offset) >= AlignU) {
    if (!P.IsPass1) {
      P.emitArmWarning(
          4071,
          "improper alignment value " + Twine(Offset) +
              "; alignment offset should be positive and smaller than "
              "alignment; truncated");
    }
    TargetRem = (Offset < 0) ? 0 : (static_cast<uint64_t>(Offset) % AlignU);
  } else {
    TargetRem = static_cast<uint64_t>(Offset);
  }

  uint64_t &CurPos = P.AreaOffsets[P.CurAreaCanonicalKey];
  uint64_t Rem = CurPos % AlignU;
  uint64_t Need =
      (TargetRem >= Rem) ? (TargetRem - Rem) : (AlignU - Rem + TargetRem);

  if (HasExplicitPad && PadSize > 1 &&
      (Need % static_cast<uint64_t>(PadSize)) != 0)
    return P.emitArmError(
        2226,
        "The given alignment pad doesn't evenly divide the number of padding "
        "bytes");

  CurPos += Need;

  if (!P.IsPass1) {
    P.getTargetParser().flushPendingInstructions(P.getStreamer());
    if (TargetRem == 0) {
      Align A(AlignU);
      if (P.CurAreaIsCode && !HasExplicitPad) {
        P.getStreamer().emitCodeAlignment(A, *P.getContext().getSubtargetInfo());
      } else {
        P.getStreamer().emitValueToAlignment(A, Pad,
                                             static_cast<uint8_t>(PadSize));
      }
    } else if (Need > 0) {
      if (!HasExplicitPad) {
        P.getStreamer().emitZeros(Need);
      } else if (PadSize == 1) {
        P.getStreamer().emitFill(Need, static_cast<uint8_t>(Pad));
      } else {
        const MCExpr *CountExpr =
            MCConstantExpr::create(Need / PadSize, P.getContext());
        P.getStreamer().emitFill(*CountExpr, PadSize, Pad, P.CurLoc.Loc);
      }
    }
  }

  P.emitLabelIfPresent(Label);
  return false;
}

bool handleIncbin(ArmAsmParserImpl &P, StringRef Label, StringRef Args) {
  if (P.CurAreaNoInit)
    return P.emitArmError(2085, "cannot emit INCBIN data in NOINIT area");
  P.ensureSectionEmitted();
  P.emitLabelIfPresent(Label);

  auto Parts = splitArmAsmOperands(Args);
  if (Parts.empty() || Parts.size() > 3)
    return P.emitArmError(2075, "usage: INCBIN filename [, offset [, length]]");

  StringRef Raw = Parts[0].trim();
  if (Raw.empty())
    return P.emitArmError(2075, "INCBIN requires a filename");
  if (Raw.size() >= 2 && Raw.front() == '"' && Raw.back() == '"')
    Raw = Raw.slice(1, Raw.size() - 1);

  auto Resolved = P.resolveIncludePath(Raw);
  if (!Resolved)
    return P.emitArmError(2029, "cannot open INCBIN file: " + Raw);

  ErrorOr<std::unique_ptr<MemoryBuffer>> Buf = MemoryBuffer::getFile(*Resolved);
  if (!Buf)
    return P.emitArmError(2029, "cannot read INCBIN file: " + *Resolved);

  StringRef Bytes = (*Buf)->getBuffer();
  uint64_t Offset = 0;
  uint64_t Length = Bytes.size();
  if (Parts.size() >= 2 && !Parts[1].empty()) {
    int64_t OffVal = 0;
    if (!evalConstInt(P, Parts[1], OffVal) || OffVal < 0 ||
        static_cast<uint64_t>(OffVal) > Bytes.size())
      return P.emitArmError(2209, "INCBIN offset out of range");
    Offset = static_cast<uint64_t>(OffVal);
    Length = Bytes.size() - Offset;
  }
  if (Parts.size() == 3 && !Parts[2].empty()) {
    int64_t LenVal = 0;
    if (!evalConstInt(P, Parts[2], LenVal) || LenVal < 0 ||
        static_cast<uint64_t>(LenVal) > Bytes.size() - Offset)
      return P.emitArmError(2209, "INCBIN length out of range");
    Length = static_cast<uint64_t>(LenVal);
  }
  Bytes = Bytes.slice(Offset, Offset + Length);

  P.AreaOffsets[P.CurAreaCanonicalKey] += Bytes.size();
  if (!Label.empty())
    P.SymbolSizes[unquoteArmAsmIdentifier(Label)] =
        static_cast<int64_t>(Bytes.size());

  if (!P.IsPass1)
    P.getStreamer().emitBytes(Bytes);
  return false;
}

bool handleModeSwitch(ArmAsmParserImpl &P, StringRef Label, bool WantThumb) {
  P.emitLabelIfPresent(Label);
  if (P.Opts.Is64Bit)
    return P.emitArmError(2034, "ARM/THUMB mode directive is not valid on ARM64");
  if (!WantThumb && P.Opts.CoffThumb2Only)
    return P.emitArmError(2034, "ARM mode disallowed under -coff_thumb2_only");

  P.CurThumbMode = WantThumb;
  if (!P.IsPass1) {
    P.ensureSectionEmitted();
    P.getTargetParser().flushPendingInstructions(P.getStreamer());
    P.ActiveLexerStorage = "\n";
    P.ActiveLexerBuf = StringRef(P.ActiveLexerStorage);
    P.getLexer().setBuffer(P.ActiveLexerBuf, nullptr, true);
    P.getLexer().Lex();
    P.getTargetParser().parseDirective(
        AsmToken(AsmToken::Identifier, WantThumb ? ".thumb" : ".arm"));
  }
  return false;
}

bool handleMap(ArmAsmParserImpl &P, StringRef Label, StringRef Args) {
  if (!Label.empty())
    return P.emitArmError(2078,
                          "MAP directive cannot define a starting line symbol");

  auto Parts = splitArmAsmOperands(Args);
  if (Parts.empty() || Parts.size() > 2)
    return P.emitArmError(2075, "usage: MAP expr [, base-register]");

  int64_t StartOffset = 0;
  if (!evalConstInt(P, Parts[0], StartOffset))
    return true;

  P.StorageMapCounter = StartOffset;
  P.StorageMapBaseReg.clear();
  P.StorageMapBaseRegNum = -1;

  if (Parts.size() == 2) {
    StringRef RegName = unquoteArmAsmIdentifier(Parts[1].trim());
    if (RegName.empty())
      return P.emitArmError(2005, "expected base register in MAP directive");
    // Resolve register alias if present.
    if (auto Alias = P.lookUpRegisterAlias(RegName)) {
      P.StorageMapBaseReg =
          (Twine(Alias->Class) + Twine(Alias->Number)).str();
      P.StorageMapBaseRegNum = Alias->Number;
    } else if (auto RegNum =
                   lookupArmAsmBuiltinRegConst(RegName, P.Opts.Is64Bit)) {
      P.StorageMapBaseReg = RegName.str();
      P.StorageMapBaseRegNum = *RegNum;
    } else {
      return P.emitArmError(2005, "invalid base register in MAP: " + RegName);
    }
  }
  return false;
}

bool handleField(ArmAsmParserImpl &P, StringRef Label, StringRef Args) {
  int64_t Size = 0;
  if (!evalConstInt(P, Args, Size) || Size < 0)
    return P.emitArmError(2209, "invalid FIELD size");

  if (!Label.empty()) {
    StringRef Name = unquoteArmAsmIdentifier(Label);
    if (Name.empty())
      return P.emitArmError(2075, "FIELD directive requires a non-empty label");
    if (P.StorageMapBaseReg.empty()) {
      ArmAsmValue Val = ArmAsmValue::makeArithmetic(P.StorageMapCounter);
      P.Symbols[Name] = Val;
      if (P.IsPass1)
        P.Pass1Symbols[Name] = Val;
      P.BasedFields.erase(Name);
    } else {
      ArmAsmValue Val = ArmAsmValue::makeRegisterRelative(
          P.StorageMapBaseReg, P.StorageMapCounter, P.StorageMapBaseRegNum);
      P.Symbols[Name] = Val;
      if (P.IsPass1)
        P.Pass1Symbols[Name] = Val;
      P.BasedFields[Name] = {P.StorageMapBaseReg, P.StorageMapCounter};
    }
  }

  P.StorageMapCounter += Size;
  return false;
}

bool handleLtorg(ArmAsmParserImpl &P, StringRef Label, StringRef Args) {
  if (!Args.trim().empty())
    return P.emitArmError(2075, "LTORG directive does not take operands");

  P.ensureSectionEmitted();
  P.emitLabelIfPresent(Label);

  if (!P.IsPass1) {
    P.getTargetParser().flushPendingInstructions(P.getStreamer());
    P.ActiveLexerStorage = "\n";
    P.ActiveLexerBuf = StringRef(P.ActiveLexerStorage);
    P.getLexer().setBuffer(P.ActiveLexerBuf, nullptr, true);
    P.getLexer().Lex();
    P.getTargetParser().parseDirective(
        AsmToken(AsmToken::Identifier, ".ltorg"));
  }
  return false;
}

bool handleRegAlias(ArmAsmParserImpl &P, StringRef Label, StringRef Op,
                    StringRef Args, char RegClass, unsigned MaxNum) {
  if (Label.empty())
    return P.emitArmError(2075, Op + " directive requires a label");

  StringRef AliasName = unquoteArmAsmIdentifier(Label);
  if (AliasName.empty())
    return P.emitArmError(2075, Op + " directive requires a label");

  StringRef Rhs = Args.trim();
  if (Rhs.empty())
    return P.emitArmError(2075, "expected register or register number after " +
                                    Op);

  std::optional<unsigned> RegNum;
  StringRef UnquotedRhs = unquoteArmAsmIdentifier(Rhs);
  std::string LowerRhs = UnquotedRhs.lower();
  StringRef LR(LowerRhs);

  // 1. Check an existing register alias of the same register class.
  if (auto Existing = P.lookUpRegisterAlias(UnquotedRhs)) {
    if (Existing->Class != RegClass)
      return P.emitArmError(2005, "register class mismatch for " + Op + ": " +
                                      UnquotedRhs);
    RegNum = Existing->Number;
  }

  // 2. Check a built-in register name matching this directive's class.
  if (!RegNum) {
    if (RegClass == 'r' && !P.Opts.Is64Bit) {
      bool IsNonGprPrefix =
          LR.size() >= 2 && isDigit(static_cast<unsigned char>(LR[1])) &&
          (LR[0] == 's' || LR[0] == 'd' || LR[0] == 'q' || LR[0] == 'c');
      if (!IsNonGprPrefix) {
        if (auto N = lookupArmAsmBuiltinRegConst(LR, /*Is64Bit=*/false))
          RegNum = static_cast<unsigned>(*N);
      }
    } else if (LR.size() >= 2 && LR[0] == RegClass) {
      unsigned N = 0;
      if (!LR.drop_front().getAsInteger(10, N) && N <= MaxNum)
        RegNum = N;
    }
  }

  // 3. Fall back to a constant arithmetic expression in [0, MaxNum].
  if (!RegNum) {
    int64_t Val = 0;
    if (!evalConstInt(P, Rhs, Val))
      return true;
    if (Val < 0 || static_cast<uint64_t>(Val) > MaxNum)
      return P.emitArmError(2209,
                            "register number out of range for " + Op + ": " +
                                Twine(Val));
    RegNum = static_cast<unsigned>(Val);
  }

  ArmAsmRegisterAlias Alias = {RegClass, *RegNum};
  P.RegisterAliases[AliasName] = Alias;
  if (P.IsPass1)
    P.Pass1RegisterAliases[AliasName] = Alias;
  return false;
}

bool handleRout(ArmAsmParserImpl &P, StringRef Label, StringRef Args) {
  if (!Args.trim().empty())
    return P.emitArmError(2075, "ROUT directive does not take operands");

  P.CurLocalScopeID++;
  if (!Label.empty()) {
    StringRef Name = unquoteArmAsmIdentifier(Label);
    if (Name.empty())
      return P.emitArmError(2075, "ROUT directive requires a non-empty label");
    P.CurRoutineName = Name.str();
    P.ensureSectionEmitted();
    P.emitLabelIfPresent(Label);
  } else {
    P.CurRoutineName.clear();
  }
  return false;
}

} // namespace

MCSymbol *ArmAsmParserImpl::emitLabelIfPresent(StringRef Label) {
  if (Label.empty())
    return nullptr;

  ensureSectionEmitted();
  if (!IsPass1)
    getTargetParser().flushPendingInstructions(Out);

  unsigned LocalNum = 0;
  StringRef RoutName;
  if (parseNumericLocalLabelDef(Label, LocalNum, RoutName)) {
    if (!RoutName.empty() && !CurRoutineName.empty() &&
        RoutName != CurRoutineName) {
      emitArmError(2052, "local label routine name '" + RoutName +
                             "' does not match active ROUT '" +
                             CurRoutineName + "'");
      return nullptr;
    }
    if (IsPass1) {
      std::string InternalName =
          (".Larmasm_local_" + Twine(CurLocalScopeID) + "_" +
           Twine(LocalLabelDefs.size()))
              .str();
      LocalLabelDefs.push_back({CurLocalScopeID, CurMacroDepth, CurEventSeq,
                                LocalNum, RoutName.str(), InternalName});
      LocalLabelByEvent[CurEventSeq] = InternalName;
      Pass1LabelLocations[InternalName] = {CurAreaCanonicalKey,
                                           AreaOffsets[CurAreaCanonicalKey]};
      return nullptr;
    }
    auto It = LocalLabelByEvent.find(CurEventSeq);
    if (It == LocalLabelByEvent.end())
      return nullptr;
    MCSymbol *Sym = Ctx.getOrCreateSymbol(It->second);
    Out.emitLabel(Sym);
    return Sym;
  }

  StringRef Name = unquoteArmAsmIdentifier(Label);
  if (Name.empty()) {
    emitArmError(2075, "empty symbol name");
    return nullptr;
  }
  DefinedLabels[Name] = true;
  if (IsPass1) {
    Pass1LabelLocations[Name] = {CurAreaCanonicalKey,
                                 AreaOffsets[CurAreaCanonicalKey]};
    return nullptr;
  }
  MCSymbol *Sym = Ctx.getOrCreateSymbol(Name);
  Out.emitLabel(Sym);
  return Sym;
}

std::optional<std::string>
ArmAsmParserImpl::resolveIncludePath(StringRef Filename) const {
  if (sys::path::is_absolute(Filename)) {
    if (sys::fs::exists(Filename))
      return Filename.str();
    return std::nullopt;
  }

  // 1. Relative to current source file directory.
  StringRef CurFile = CurLoc.Filename.empty() ? StringRef(Opts.InputFilename)
                                              : StringRef(CurLoc.Filename);
  if (!CurFile.empty() && CurFile != "-") {
    SmallString<256> Cand = sys::path::parent_path(CurFile);
    if (!Cand.empty()) {
      sys::path::append(Cand, Filename);
      if (sys::fs::exists(Cand))
        return Cand.str().str();
    }
  }

  // 2. Relative to current working directory.
  if (sys::fs::exists(Filename))
    return Filename.str();

  // 3. -I include directories.
  for (StringRef Dir : Opts.IncludeDirs) {
    SmallString<256> Cand(Dir);
    sys::path::append(Cand, Filename);
    if (sys::fs::exists(Cand))
      return Cand.str().str();
  }
  return std::nullopt;
}

std::optional<bool> ArmAsmParserImpl::tryParseDirective(StringRef Label,
                                                        StringRef Op,
                                                        StringRef Args) {
  std::string Upper = Op.upper();
  StringRef U(Upper);

  if (U == "AREA")
    return handleArea(*this, Label, Args);
  if (U == "PROC" || U == "FUNCTION")
    return handleProc(*this, Label, Args);
  if (U == "ENDP" || U == "ENDFUNC")
    return handleEndp(*this, Label);
  if (U == "EXPORT" || U == "GLOBAL")
    return handleExport(*this, Label, Args);
  if (U == "IMPORT" || U == "EXTERN")
    return handleImport(*this, Label, Args);
  if (U == "ALIAS")
    return handleAlias(*this, Label, Args);
  if (U == "COMMON")
    return handleCommon(*this, Label, Args);
  if (U == "EQU" || U == "*")
    return handleEqu(*this, Label, Args);
  if (U == "MAP" || U == "^")
    return handleMap(*this, Label, Args);
  if (U == "FIELD" || U == "#")
    return handleField(*this, Label, Args);
  if (U == "ROUT")
    return handleRout(*this, Label, Args);
  if (U == "LTORG")
    return handleLtorg(*this, Label, Args);

  if (U == "RN") {
    if (Opts.Is64Bit)
      return emitArmError(2034, "RN directive is not valid on ARM64");
    return handleRegAlias(*this, Label, Op, Args, 'r', 15);
  }
  if (U == "XN" || U == "WN") {
    return emitArmError(2034, "unknown opcode: " + Op);
  }
  if (U == "SN")
    return handleRegAlias(*this, Label, Op, Args, 's', 31);
  if (U == "DN")
    return handleRegAlias(*this, Label, Op, Args, 'd', 31);
  if (U == "QN")
    return handleRegAlias(*this, Label, Op, Args, 'q', Opts.Is64Bit ? 31 : 15);
  if (U == "VN") {
    if (!Opts.Is64Bit)
      return emitArmError(2034, "VN directive is only valid on ARM64");
    return handleRegAlias(*this, Label, Op, Args, 'v', 31);
  }
  if (U == "CN") {
    if (Opts.Is64Bit)
      return emitArmError(2034, "CN directive is not valid on ARM64");
    return handleRegAlias(*this, Label, Op, Args, 'c', 15);
  }
  if (U == "CP") {
    if (Opts.Is64Bit)
      return emitArmError(2034, "CP directive is not valid on ARM64");
    return handleRegAlias(*this, Label, Op, Args, 'p', 15);
  }

  if (U == "DCB" || U == "=")
    return handleDcb(*this, Label, Args);
  if (U == "DCW")
    return handleDcInt(*this, Label, Args, 2, /*Aligned=*/true);
  if (U == "DCWU")
    return handleDcInt(*this, Label, Args, 2, /*Aligned=*/false);
  if (U == "DCD" || U == "&")
    return handleDcInt(*this, Label, Args, 4, /*Aligned=*/true);
  if (U == "DCDU")
    return handleDcInt(*this, Label, Args, 4, /*Aligned=*/false);
  if (U == "DCQ")
    return handleDcInt(*this, Label, Args, 8, /*Aligned=*/true);
  if (U == "DCQU")
    return handleDcInt(*this, Label, Args, 8, /*Aligned=*/false);
  if (U == "DCFS")
    return handleDcFloat(*this, Label, Args, /*IsDouble=*/false,
                         /*Aligned=*/true);
  if (U == "DCFSU")
    return handleDcFloat(*this, Label, Args, /*IsDouble=*/false,
                         /*Aligned=*/false);
  if (U == "DCFD")
    return handleDcFloat(*this, Label, Args, /*IsDouble=*/true,
                         /*Aligned=*/true);
  if (U == "DCFDU")
    return handleDcFloat(*this, Label, Args, /*IsDouble=*/true,
                         /*Aligned=*/false);
  if (U == "DCI")
    return handleDcInt(*this, Label, Args,
                       (!Opts.Is64Bit && CurThumbMode) ? 2 : 4,
                       /*Aligned=*/true);
  if (U == "DCI.N")
    return handleDcInt(*this, Label, Args, 2, /*Aligned=*/true);
  if (U == "DCI.W")
    return handleDcInt(*this, Label, Args, 4, /*Aligned=*/true);

  if (U == "SPACE" || U == "%")
    return handleSpace(*this, Label, Args);
  if (U == "FILL")
    return handleFill(*this, Label, Args);
  if (U == "ALIGN")
    return handleAlign(*this, Label, Args);
  if (U == "RELOC")
    return handleReloc(*this, Label, Args);
  if (U == "INCBIN")
    return handleIncbin(*this, Label, Args);

  if (U == "THUMB" || U == "CODE16")
    return handleModeSwitch(*this, Label, /*WantThumb=*/true);
  if (U == "ARM" || U == "CODE32")
    return handleModeSwitch(*this, Label, /*WantThumb=*/false);

  if (U == "PRESERVE8" || U == "REQUIRE8" || U == "OPT" || U == "TTL" ||
      U == "SUBT" || U == "KEEP" || U == "ENTRY") {
    emitLabelIfPresent(Label);
    return false;
  }

  if (U == "END") {
    emitLabelIfPresent(Label);
    ReachedEnd = true;
    return false;
  }

  return std::nullopt;
}
