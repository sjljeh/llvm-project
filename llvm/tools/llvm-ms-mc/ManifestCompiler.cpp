//===-- ManifestCompiler.cpp - ETW XML Manifest Compiler --------*- C++ -*-===//
//
// Part of the LLVM Project, under the Apache License v2.0 with LLVM Exceptions.
// See https://llvm.org/LICENSE.txt for license information.
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
//
//===----------------------------------------------------------------------===//
//
// Compiles Windows ETW XML instrumentation manifests (.man) into:
//   - Binary WEVT_TEMPLATE (<base>TEMP.BIN) with CRIM v5.1 header, WEVT
//     provider blocks (CHAN, MAPS/VMAP/BMAP, TTBL/TEMP + BinXml + SHA-1 UUIDv5,
//     PRVA, OPCO, LEVL, TASK, KEYW, EVNT),
//   - Win32 message table resources (MSG00001.bin / <base>_MSG00001.bin),
//   - Resource script (<base>.rc),
//   - C/C++ ETW logging header (<base>.h) for -um, -km, -co, -p, -P,
//     -contextSuffix, and -z.
//
//===----------------------------------------------------------------------===//

#include "ManifestCompiler.h"
#include "McUtils.h"

#include "llvm/ADT/ArrayRef.h"
#include "llvm/ADT/DenseSet.h"
#include "llvm/ADT/SmallString.h"
#include "llvm/ADT/SmallVector.h"
#include "llvm/ADT/StringExtras.h"
#include "llvm/ADT/StringRef.h"
#include "llvm/ADT/Twine.h"
#include "llvm/Support/ConvertUTF.h"
#include "llvm/Support/Endian.h"
#include "llvm/Support/MathExtras.h"
#include "llvm/Support/MemoryBuffer.h"
#include "llvm/Support/Path.h"
#include "llvm/Support/WindowsGUID.h"
#include "llvm/Support/raw_ostream.h"

#include <algorithm>
#include <array>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <map>
#include <optional>
#include <set>
#include <string>
#include <utility>
#include <vector>

using namespace llvm;
using namespace llvm::msmc;
using namespace llvm::support::endian;

namespace {

//===----------------------------------------------------------------------===//
// Diagnostics & Low-Level Encoding Helpers
//===----------------------------------------------------------------------===//

[[noreturn]] static void failManifest(const Twine &Msg) {
  reportError(Msg);
}

static void appendU8(std::vector<uint8_t> &Buf, uint8_t V) { Buf.push_back(V); }

static void appendU16(std::vector<uint8_t> &Buf, uint16_t V) {
  uint8_t Bytes[2];
  write16le(Bytes, V);
  Buf.insert(Buf.end(), Bytes, Bytes + sizeof(Bytes));
}

static void appendU32(std::vector<uint8_t> &Buf, uint32_t V) {
  uint8_t Bytes[4];
  write32le(Bytes, V);
  Buf.insert(Buf.end(), Bytes, Bytes + sizeof(Bytes));
}

static void appendU64(std::vector<uint8_t> &Buf, uint64_t V) {
  uint8_t Bytes[8];
  write64le(Bytes, V);
  Buf.insert(Buf.end(), Bytes, Bytes + sizeof(Bytes));
}

static void patchU32(std::vector<uint8_t> &Buf, size_t Off, uint32_t V) {
  write32le(Buf.data() + Off, V);
}

static void appendTag(std::vector<uint8_t> &Buf, const char Tag[4]) {
  Buf.insert(Buf.end(), Tag, Tag + 4);
}

static void padTo4(std::vector<uint8_t> &Buf) {
  while (Buf.size() & 3u)
    Buf.push_back(0);
}

static void appendGuidLE(std::vector<uint8_t> &Buf, const WindowsGUID &G) {
  std::array<uint8_t, 16> Bytes = G.toWindowsBytes();
  Buf.insert(Buf.end(), Bytes.begin(), Bytes.end());
}

static std::string formatGuidCInit(const WindowsGUID &G) {
  std::string S;
  raw_string_ostream OS(S);
  OS << "{0x" << utohexstr(G.Data1, /*LowerCase=*/true, 8) << ", 0x"
     << utohexstr(G.Data2, true, 4) << ", 0x" << utohexstr(G.Data3, true, 4)
     << ", {";
  for (size_t I = 0; I < 8; ++I) {
    if (I > 0)
      OS << ", ";
    OS << "0x" << utohexstr(G.Data4[I], true, 2);
  }
  OS << "}}";
  OS.flush();
  return S;
}

static std::string decodeManifestToUTF8(StringRef Raw, bool ForceUTF16LE) {
  const auto *Bytes = reinterpret_cast<const uint8_t *>(Raw.data());
  size_t Len = Raw.size();

  if (Len >= 3 && Bytes[0] == 0xEF && Bytes[1] == 0xBB && Bytes[2] == 0xBF)
    return Raw.drop_front(3).str();

  bool IsUTF16LE = false;
  bool IsUTF16BE = false;
  size_t StartOff = 0;

  if (Len >= 2 && Bytes[0] == 0xFF && Bytes[1] == 0xFE) {
    IsUTF16LE = true;
    StartOff = 2;
  } else if (Len >= 2 && Bytes[0] == 0xFE && Bytes[1] == 0xFF) {
    IsUTF16BE = true;
    StartOff = 2;
  } else if (ForceUTF16LE || (Len >= 4 && Bytes[0] == '<' && Bytes[1] == 0)) {
    IsUTF16LE = true;
    StartOff = 0;
  } else if (Len >= 4 && Bytes[0] == 0 && Bytes[1] == '<') {
    IsUTF16BE = true;
    StartOff = 0;
  }

  if (IsUTF16LE || IsUTF16BE) {
    if ((Len - StartOff) % 2 != 0)
      failManifest("UTF-16 manifest has an odd byte count");
    SmallVector<UTF16, 0> U16;
    U16.reserve((Len - StartOff) / 2);
    for (size_t I = StartOff; I < Len; I += 2) {
      U16.push_back(IsUTF16BE ? read16be(Bytes + I) : read16le(Bytes + I));
    }
    std::string Out;
    if (!convertUTF16ToUTF8String(U16, Out))
      failManifest("invalid UTF-16 sequence in manifest");
    return Out;
  }

  return Raw.str();
}

static SmallVector<UTF16, 64> toUTF16(StringRef S) {
  SmallVector<UTF16, 64> Out;
  if (!convertUTF8ToUTF16String(S, Out))
    failManifest("invalid UTF-8 string in manifest: '" + S + "'");
  return Out;
}

static uint32_t appendWevtString(std::vector<uint8_t> &Buf, StringRef S) {
  padTo4(Buf);
  uint32_t Off = static_cast<uint32_t>(Buf.size());
  SmallVector<UTF16, 64> W = toUTF16(S);
  uint32_t ByteLen =
      static_cast<uint32_t>(alignTo(4u + (W.size() + 1u) * 2u, 4u));
  appendU32(Buf, ByteLen);
  for (UTF16 C : W)
    appendU16(Buf, C);
  appendU16(Buf, 0);
  while (Buf.size() < Off + ByteLen)
    Buf.push_back(0);
  return Off;
}

static std::string sanitizeCIdent(StringRef S) {
  std::string Out;
  Out.reserve(S.size());
  for (char C : S) {
    if (isAlnum(C) || C == '_')
      Out.push_back(C);
    else
      Out.push_back('_');
  }
  if (!Out.empty() && isDigit(Out[0]))
    Out.insert(Out.begin(), '_');
  return Out;
}

//===----------------------------------------------------------------------===//
// Self-Contained XML DOM Parser
//===----------------------------------------------------------------------===//

static StringRef stripXmlPrefix(StringRef Name) {
  size_t Colon = Name.find(':');
  return (Colon != StringRef::npos) ? Name.drop_front(Colon + 1) : Name;
}

struct XmlNode {
  std::string Name; // Namespace-stripped local tag name
  std::vector<std::pair<std::string, std::string>> Attrs;
  std::vector<XmlNode> Children;
  std::string Text;

  StringRef getAttr(StringRef LocalName) const {
    for (const auto &KV : Attrs) {
      if (stripXmlPrefix(KV.first) == LocalName)
        return KV.second;
    }
    return "";
  }

  bool hasAttr(StringRef LocalName) const {
    for (const auto &KV : Attrs) {
      if (stripXmlPrefix(KV.first) == LocalName)
        return true;
    }
    return false;
  }

  const XmlNode *findChild(StringRef LocalName) const {
    for (const XmlNode &C : Children) {
      if (C.Name == LocalName)
        return &C;
    }
    return nullptr;
  }
};

class XmlParser {
public:
  XmlParser(StringRef File, StringRef Src) : File(File), Src(Src) {}

  XmlNode parseDocument() {
    skipMisc();
    if (Pos >= Src.size() || Src[Pos] != '<')
      error("expected root XML element");
    XmlNode Root = parseElement();
    return Root;
  }

private:
  StringRef File;
  StringRef Src;
  size_t Pos = 0;

  [[noreturn]] void error(const Twine &Msg) const {
    unsigned Line = 1;
    for (size_t I = 0; I < Pos && I < Src.size(); ++I)
      if (Src[I] == '\n')
        ++Line;
    failManifest(File + ":" + Twine(Line) + ": XML error: " + Msg);
  }

  bool startsWith(StringRef Prefix) const {
    return Src.drop_front(Pos).starts_with(Prefix);
  }

  void skipWS() {
    while (Pos < Src.size() && (Src[Pos] == ' ' || Src[Pos] == '\t' ||
                                Src[Pos] == '\r' || Src[Pos] == '\n'))
      ++Pos;
  }

  void skipMisc() {
    while (Pos < Src.size()) {
      skipWS();
      if (startsWith("<!--")) {
        size_t End = Src.find("-->", Pos + 4);
        if (End == StringRef::npos)
          error("unterminated XML comment");
        Pos = End + 3;
      } else if (startsWith("<?")) {
        size_t End = Src.find("?>", Pos + 2);
        if (End == StringRef::npos)
          error("unterminated XML processing instruction");
        Pos = End + 2;
      } else if (startsWith("<!DOCTYPE") || startsWith("<!doctype")) {
        Pos += 9;
        int Depth = 1;
        while (Pos < Src.size() && Depth > 0) {
          if (Src[Pos] == '<')
            ++Depth;
          else if (Src[Pos] == '>')
            --Depth;
          ++Pos;
        }
      } else {
        break;
      }
    }
  }

  std::string decodeEntities(StringRef Raw) const {
    std::string Out;
    Out.reserve(Raw.size());
    size_t I = 0;
    while (I < Raw.size()) {
      if (Raw[I] == '&') {
        size_t Semi = Raw.find(';', I + 1);
        if (Semi != StringRef::npos) {
          StringRef Ent = Raw.slice(I + 1, Semi);
          if (Ent == "lt") {
            Out.push_back('<');
            I = Semi + 1;
            continue;
          }
          if (Ent == "gt") {
            Out.push_back('>');
            I = Semi + 1;
            continue;
          }
          if (Ent == "amp") {
            Out.push_back('&');
            I = Semi + 1;
            continue;
          }
          if (Ent == "quot") {
            Out.push_back('"');
            I = Semi + 1;
            continue;
          }
          if (Ent == "apos") {
            Out.push_back('\'');
            I = Semi + 1;
            continue;
          }
          if (Ent.starts_with("#")) {
            StringRef Num = Ent.drop_front(1);
            unsigned Radix = 10;
            if (Num.consume_front("x") || Num.consume_front("X"))
              Radix = 16;
            uint32_t CP = 0;
            if (!Num.empty() && !Num.getAsInteger(Radix, CP)) {
              if (CP == 0 || (CP >= 0xD800u && CP <= 0xDFFFu) ||
                  CP > 0x10FFFFu)
                error("invalid XML numeric character reference '&" + Ent + ";'");
              const UTF32 *SrcStart = &CP;
              const UTF32 *SrcEnd = SrcStart + 1;
              UTF8 Buf[4];
              UTF8 *DstStart = Buf;
              ConversionResult CR = ConvertUTF32toUTF8(
                  &SrcStart, SrcEnd, &DstStart, Buf + sizeof(Buf),
                  strictConversion);
              if (CR != conversionOK)
                error("invalid XML numeric character reference '&" + Ent + ";'");
              Out.append(reinterpret_cast<const char *>(Buf),
                         static_cast<size_t>(DstStart - Buf));
              I = Semi + 1;
              continue;
            }
          }
        }
      }
      Out.push_back(Raw[I++]);
    }
    return Out;
  }

  std::string parseName() {
    size_t Start = Pos;
    while (Pos < Src.size()) {
      char C = Src[Pos];
      if (isAlnum(C) || C == '_' || C == '-' || C == '.' || C == ':')
        ++Pos;
      else
        break;
    }
    if (Pos == Start)
      error("expected XML identifier");
    return Src.slice(Start, Pos).str();
  }

  std::string parseAttrValue() {
    if (Pos >= Src.size() || (Src[Pos] != '"' && Src[Pos] != '\''))
      error("expected quoted attribute value");
    char Quote = Src[Pos++];
    size_t Start = Pos;
    while (Pos < Src.size() && Src[Pos] != Quote)
      ++Pos;
    if (Pos >= Src.size())
      error("unterminated attribute value");
    StringRef Raw = Src.slice(Start, Pos);
    ++Pos; // closing quote
    return decodeEntities(Raw);
  }

  static constexpr unsigned MaxNestingDepth = 256;

  XmlNode parseElement(unsigned Depth = 0) {
    if (Depth > MaxNestingDepth)
      error("XML nesting depth exceeds maximum (" + Twine(MaxNestingDepth) +
            ")");
    if (Pos >= Src.size() || Src[Pos] != '<')
      error("expected '<'");
    ++Pos;
    std::string FullName = parseName();
    XmlNode Node;
    Node.Name = stripXmlPrefix(FullName).str();

    bool StartClosed = false;
    while (Pos < Src.size()) {
      skipWS();
      if (Pos >= Src.size())
        error("unterminated start tag '<" + Node.Name + ">'");
      if (startsWith("/>")) {
        Pos += 2;
        return Node;
      }
      if (Src[Pos] == '>') {
        ++Pos;
        StartClosed = true;
        break;
      }
      std::string AttrName = parseName();
      skipWS();
      if (Pos >= Src.size() || Src[Pos] != '=')
        error("expected '=' after attribute '" + AttrName + "'");
      ++Pos;
      skipWS();
      std::string AttrVal = parseAttrValue();
      Node.Attrs.emplace_back(std::move(AttrName), std::move(AttrVal));
    }
    if (!StartClosed)
      error("unterminated start tag '<" + Node.Name + ">'");

    while (Pos < Src.size()) {
      if (startsWith("<!--")) {
        size_t End = Src.find("-->", Pos + 4);
        if (End == StringRef::npos)
          error("unterminated XML comment");
        Pos = End + 3;
        continue;
      }
      if (startsWith("<![CDATA[")) {
        size_t End = Src.find("]]>", Pos + 9);
        if (End == StringRef::npos)
          error("unterminated CDATA section");
        Node.Text += Src.slice(Pos + 9, End).str();
        Pos = End + 3;
        continue;
      }
      if (startsWith("<?")) {
        size_t End = Src.find("?>", Pos + 2);
        if (End == StringRef::npos)
          error("unterminated processing instruction");
        Pos = End + 2;
        continue;
      }
      if (startsWith("</")) {
        Pos += 2;
        std::string CloseName = parseName();
        skipWS();
        if (Pos >= Src.size() || Src[Pos] != '>')
          error("expected '>' in closing tag");
        ++Pos;
        if (stripXmlPrefix(CloseName) != Node.Name)
          error("mismatched closing tag '</" + CloseName + ">' for '<" +
                Node.Name + ">'");
        return Node;
      }
      if (Src[Pos] == '<') {
        Node.Children.push_back(parseElement(Depth + 1));
        continue;
      }
      size_t TextStart = Pos;
      while (Pos < Src.size() && Src[Pos] != '<')
        ++Pos;
      Node.Text += decodeEntities(Src.slice(TextStart, Pos));
    }
    error("unterminated XML element '<" + Node.Name + ">'");
  }
};

//===----------------------------------------------------------------------===//
// ETW Manifest Data Model & Type Tables
//===----------------------------------------------------------------------===//

static bool parseUInt64Val(StringRef S, uint64_t &Out) {
  S = S.trim();
  if (S.empty())
    return false;
  unsigned Radix = 10;
  if (S.consume_front_insensitive("0x"))
    Radix = 16;
  return !S.empty() && !S.getAsInteger(Radix, Out);
}

struct ScalarTypeInfo {
  const char *WinName;
  uint8_t InType;
  uint8_t DefaultOutType;
  char ScalarLetter;
  char ArrayLetter;
  const char *ScalarCType;
  const char *ElemCType;
};

static constexpr ScalarTypeInfo kScalarTypes[] = {
    {"win:UnicodeString", 1, 1, 'z', 'Z', "PCWSTR", "WCHAR"},
    {"win:AnsiString", 2, 1, 's', 'S', "PCSTR", "char"},
    {"win:Int8", 3, 3, 'c', 'C', "const signed char", "const signed char"},
    {"win:UInt8", 4, 4, 'u', 'U', "const unsigned char", "const unsigned char"},
    {"win:Int16", 5, 5, 'l', 'L', "const signed short", "const signed short"},
    {"win:UInt16", 6, 6, 'h', 'H', "const unsigned short", "const unsigned short"},
    {"win:Int32", 7, 7, 'd', 'D', "const signed int", "const signed int"},
    {"win:UInt32", 8, 8, 'q', 'Q', "const unsigned int", "const unsigned int"},
    {"win:Int64", 9, 9, 'i', 'I', "const signed __int64", "const signed __int64"},
    {"win:UInt64", 10, 10, 'x', 'X', "const unsigned __int64", "const unsigned __int64"},
    {"win:Float", 11, 11, 'f', 'F', "const float", "const float"},
    {"win:Double", 12, 12, 'g', 'G', "const double", "const double"},
    {"win:Boolean", 13, 13, 't', 'T', "const signed int", "const signed int"},
    {"win:Binary", 14, 15, 'b', 'B', "const unsigned char*", "const unsigned char"},
    {"win:GUID", 15, 14, 'j', 'J', "const GUID*", "const GUID"},
    {"win:Pointer", 16, 19, 'p', 'P', "const void*", "const void*"},
    {"win:FILETIME", 17, 2, 'm', 'M', "const FILETIME*", "const FILETIME"},
    {"win:SYSTEMTIME", 18, 2, 'y', 'Y', "const SYSTEMTIME*", "const SYSTEMTIME"},
    {"win:SID", 19, 1, 'k', 'K', "const SID*", "const SID"},
    {"win:HexInt32", 20, 18, 'q', 'Q', "const unsigned int", "const unsigned int"},
    {"win:HexInt64", 21, 19, 'x', 'X', "const unsigned __int64", "const unsigned __int64"},
};

static const ScalarTypeInfo *findScalarType(StringRef InTypeName) {
  for (const ScalarTypeInfo &T : kScalarTypes) {
    if (InTypeName.equals_insensitive(T.WinName))
      return &T;
  }
  return nullptr;
}

static uint8_t resolveOutType(StringRef OutTypeName, uint8_t DefaultOut) {
  if (OutTypeName.empty())
    return DefaultOut;
  struct OutMap {
    const char *Name;
    uint8_t Code;
  };
  static constexpr OutMap kOutTypes[] = {
      {"xs:string", 1},          {"xs:dateTime", 2},
      {"xs:byte", 3},            {"xs:unsignedByte", 4},
      {"xs:short", 5},           {"xs:unsignedShort", 6},
      {"xs:int", 7},             {"xs:unsignedInt", 8},
      {"xs:long", 9},            {"xs:unsignedLong", 10},
      {"xs:float", 11},          {"xs:double", 12},
      {"xs:boolean", 13},        {"xs:GUID", 14},
      {"win:GUID", 14},          {"xs:hexBinary", 15},
      {"win:HexBinary", 15},     {"win:HexInt8", 16},
      {"win:HexInt16", 17},      {"win:HexInt32", 18},
      {"win:HexInt64", 19},      {"win:PID", 20},
      {"win:TID", 21},           {"win:Port", 22},
      {"win:IPv4", 23},          {"win:IPv6", 24},
      {"win:SocketAddress", 25}, {"win:Xml", 26},
      {"win:ErrorCode", 27},     {"win:Win32Error", 28},
      {"win:NTSTATUS", 29},      {"win:HRESULT", 30},
      {"win:CultureInsensitiveDateTime", 31},
      {"win:Json", 32},          {"win:Utf8", 33},
      {"win:Pkcs7WithTypeInfo", 34},
      {"win:CodePointer", 35},   {"win:DateTimeUtc", 36},
  };
  for (const OutMap &M : kOutTypes)
    if (OutTypeName.equals_insensitive(M.Name))
      return M.Code;
  return DefaultOut;
}

static std::optional<uint16_t> lookupCultureLangId(StringRef Culture) {
  struct LangEntry {
    const char *Name;
    uint16_t Id;
  };
  static constexpr LangEntry kLangs[] = {
      {"en-us", 0x0409}, {"en-gb", 0x0809}, {"de-de", 0x0407},
      {"fr-fr", 0x040C}, {"es-es", 0x0C0A}, {"it-it", 0x0410},
      {"ja-jp", 0x0411}, {"ko-kr", 0x0412}, {"zh-cn", 0x0804},
      {"zh-tw", 0x0404}, {"ru-ru", 0x0419}, {"pt-br", 0x0416},
      {"nl-nl", 0x0413}, {"pl-pl", 0x0415}, {"sv-se", 0x041D},
  };
  for (const LangEntry &E : kLangs)
    if (Culture.equals_insensitive(E.Name))
      return E.Id;
  return std::nullopt;
}

struct ChannelDef {
  std::string Chid;
  std::string Name;
  std::string Symbol;
  std::string Type; // Admin, Operational, Analytic, Debug, or empty
  std::string MessageRef;
  bool IsImported = false;
  bool Enabled = false;
  uint32_t Value = 0;
  uint64_t KeywordMask = 0;
  uint32_t MessageId = 0xFFFFFFFFu;
  uint32_t WevtEntryOff = 0;
};

struct LevelDef {
  std::string Name;
  std::string Symbol;
  std::string MessageRef;
  uint32_t Value = 0;
  bool IsBuiltIn = false;
  uint32_t MessageId = 0xFFFFFFFFu;
  uint32_t WevtEntryOff = 0;
};

struct TaskDef {
  std::string Name;
  std::string Symbol;
  std::string MessageRef;
  uint32_t Value = 0;
  WindowsGUID EventGuid;
  bool HasEventGuid = false;
  uint32_t MessageId = 0xFFFFFFFFu;
  uint32_t WevtEntryOff = 0;
};

struct OpcodeDef {
  std::string Name;
  std::string Symbol;
  std::string MessageRef;
  uint32_t Value = 0;
  uint32_t TaskValue = 0;
  bool IsBuiltIn = false;
  uint32_t MessageId = 0xFFFFFFFFu;
  uint32_t WevtEntryOff = 0;
};

struct KeywordDef {
  std::string Name;
  std::string Symbol;
  std::string MessageRef;
  uint64_t Mask = 0;
  uint32_t MessageId = 0xFFFFFFFFu;
  uint32_t WevtEntryOff = 0;
};

struct MapEntryDef {
  uint32_t Value = 0;
  std::string MessageRef;
  uint32_t MessageId = 0xFFFFFFFFu;
};

struct MapDef {
  std::string Name;
  bool IsBitMap = false;
  std::vector<MapEntryDef> Entries;
  uint32_t WevtMapOff = 0;
};

struct TemplateDataDef {
  std::string Name;
  const ScalarTypeInfo *Type = nullptr;
  uint8_t OutType = 0;
  std::string MapName;
  int MapIndex = -1;
  bool HasFixedLength = false;
  bool HasVarLength = false;
  uint16_t LengthVal = 0; // fixed length or 0-based ref property index
  std::string LengthAttr;
  bool HasFixedCount = false;
  bool HasVarCount = false;
  uint16_t CountVal = 0; // fixed count or 0-based ref property index
  std::string CountAttr;
};

struct TemplateDef {
  std::string Tid;
  std::vector<TemplateDataDef> Items;
  uint32_t WevtTempOff = 0;
};

struct EventDef {
  uint16_t Value = 0;
  uint8_t Version = 0;
  std::string Symbol;
  std::string ChannelRef;
  std::string LevelRef;
  std::string TaskRef;
  std::string OpcodeRef;
  std::string KeywordsRef;
  std::string TemplateRef;
  std::string MessageRef;

  int ChannelIndex = -1;
  int LevelIndex = -1;
  int TaskIndex = -1;
  int OpcodeIndex = -1;
  int TemplateIndex = -1;
  std::vector<int> KeywordIndices;

  uint8_t ChannelVal = 0;
  uint8_t LevelVal = 0;
  uint8_t OpcodeVal = 0;
  uint16_t TaskVal = 0;
  uint64_t FullKeywords = 0;
  uint32_t MessageId = 0xFFFFFFFFu;
};

struct ProviderDef {
  std::string Name;
  std::string Symbol;
  std::string ResourceFileName;
  std::string MessageFileName;
  std::string MessageRef;
  WindowsGUID ProviderGuid;
  uint32_t MessageId = 0xFFFFFFFFu;

  std::vector<ChannelDef> Channels;
  std::vector<LevelDef> Levels;
  std::vector<TaskDef> Tasks;
  std::vector<OpcodeDef> Opcodes;
  std::vector<KeywordDef> Keywords;
  std::vector<MapDef> Maps;
  std::vector<TemplateDef> Templates;
  std::vector<EventDef> Events;
};

struct CultureTable {
  std::string Culture;
  uint16_t LangId = 0x0409;
  std::map<std::string, std::string> Strings;
  std::map<uint32_t, std::string> Messages; // MessageId -> text
};

struct ManifestModel {
  std::vector<ProviderDef> Providers;
  std::vector<CultureTable> Cultures;
  // Ordered list of (stringId -> messageId) for header #define MSG_...
  std::vector<std::pair<std::string, uint32_t>> HeaderMessageDefines;
  std::set<std::string> DefinedStringIds;

  uint32_t NextKeywordMsgId = 0x10000001u;
  uint32_t NextChanProvMsgId = 0x90000001u;
  uint32_t NextValueMapMsgId = 0xD0000001u;
  uint32_t NextBitMapMsgId = 0xF0000001u;

  static std::string extractStringId(StringRef MsgRef) {
    MsgRef = MsgRef.trim();
    if (MsgRef.starts_with("$(string.") && MsgRef.ends_with(")"))
      return MsgRef.slice(9, MsgRef.size() - 1).str();
    return "";
  }

  uint32_t assignMessage(StringRef MsgRef, uint32_t ExplicitId,
                         StringRef BuiltInFallbackText = "") {
    std::string StrId = extractStringId(MsgRef);
    if (StrId.empty() && BuiltInFallbackText.empty())
      return 0xFFFFFFFFu;

    if (!Cultures.empty()) {
      for (CultureTable &CT : Cultures) {
        if (!StrId.empty()) {
          auto It = CT.Strings.find(StrId);
          if (It != CT.Strings.end())
            CT.Messages[ExplicitId] = It->second;
          else if (!Cultures.front().Strings.empty()) {
            auto FIt = Cultures.front().Strings.find(StrId);
            if (FIt != Cultures.front().Strings.end())
              CT.Messages[ExplicitId] = FIt->second;
          }
        } else if (!BuiltInFallbackText.empty()) {
          CT.Messages[ExplicitId] = BuiltInFallbackText.str();
        }
      }
    } else if (!BuiltInFallbackText.empty()) {
      CultureTable DefaultCT;
      DefaultCT.Culture = "en-US";
      DefaultCT.LangId = 0x0409;
      DefaultCT.Messages[ExplicitId] = BuiltInFallbackText.str();
      Cultures.push_back(std::move(DefaultCT));
    }

    if (!StrId.empty() && DefinedStringIds.insert(StrId).second)
      HeaderMessageDefines.emplace_back(StrId, ExplicitId);

    return ExplicitId;
  }
};

// Built-in Windows levels & opcodes & keywords tables.
static std::optional<std::pair<uint32_t, const char *>>
lookupBuiltInLevel(StringRef Name) {
  struct BuiltIn {
    const char *Name;
    uint32_t Val;
    const char *Display;
  };
  static constexpr BuiltIn kLevels[] = {
      {"win:LogAlways", 0, "LogAlways"},
      {"win:Critical", 1, "Critical"},
      {"win:Error", 2, "Error"},
      {"win:Warning", 3, "Warning"},
      {"win:Informational", 4, "Information"},
      {"win:Verbose", 5, "Verbose"},
  };
  for (const BuiltIn &L : kLevels)
    if (Name.equals_insensitive(L.Name))
      return std::make_pair(L.Val, L.Display);
  return std::nullopt;
}

static std::optional<std::pair<uint32_t, const char *>>
lookupBuiltInOpcode(StringRef Name) {
  struct BuiltIn {
    const char *Name;
    uint32_t Val;
    const char *Display;
  };
  static constexpr BuiltIn kOpcodes[] = {
      {"win:Info", 0, "Info"},
      {"win:Start", 1, "Start"},
      {"win:Stop", 2, "Stop"},
      {"win:DC_Start", 3, "DC_Start"},
      {"win:DC_Stop", 4, "DC_Stop"},
      {"win:Extension", 5, "Extension"},
      {"win:Reply", 6, "Reply"},
      {"win:Resume", 7, "Resume"},
      {"win:Suspend", 8, "Suspend"},
      {"win:Send", 9, "Send"},
      {"win:Receive", 240, "Receive"},
  };
  for (const BuiltIn &O : kOpcodes)
    if (Name.equals_insensitive(O.Name))
      return std::make_pair(O.Val, O.Display);
  return std::nullopt;
}

static std::optional<uint64_t> lookupBuiltInKeyword(StringRef Name) {
  struct BuiltInKw {
    const char *Name;
    uint64_t Mask;
  };
  static constexpr BuiltInKw kKeywords[] = {
      {"win:ResponseTime", 0x0001000000000000ULL},
      {"win:WDIContext", 0x0002000000000000ULL},
      {"win:WDIDiag", 0x0004000000000000ULL},
      {"win:SQM", 0x0008000000000000ULL},
      {"win:AuditFailure", 0x0010000000000000ULL},
      {"win:AuditSuccess", 0x0020000000000000ULL},
      {"win:CorrelationHint", 0x0040000000000000ULL},
      {"win:EventlogClassic", 0x8000000000000000ULL},
  };
  for (const BuiltInKw &K : kKeywords)
    if (Name.equals_insensitive(K.Name))
      return K.Mask;
  return std::nullopt;
}

static void parseManifestIntoModel(StringRef FilePath, const XmlNode &Root,
                                   ManifestModel &Model) {
  if (Root.Name != "instrumentationManifest")
    failManifest(FilePath +
                 ": expected root element <instrumentationManifest>, found <" +
                 Root.Name + ">");

  // 1. Parse <localization> first so string tables are available.
  if (const XmlNode *Loc = Root.findChild("localization")) {
    for (const XmlNode &Res : Loc->Children) {
      if (Res.Name != "resources")
        continue;
      StringRef Culture = Res.getAttr("culture");
      if (Culture.empty())
        Culture = "en-US";
      CultureTable *TargetCT = nullptr;
      for (CultureTable &Existing : Model.Cultures) {
        if (StringRef(Existing.Culture).equals_insensitive(Culture)) {
          TargetCT = &Existing;
          break;
        }
      }
      if (!TargetCT) {
        CultureTable NewCT;
        NewCT.Culture = Culture.str();
        if (auto LangIdOpt = lookupCultureLangId(Culture)) {
          NewCT.LangId = *LangIdOpt;
        } else {
          reportWarning(FilePath + ": unknown culture '" + Culture +
                        "', defaulting to en-US (0x0409)");
          NewCT.LangId = 0x0409;
        }
        Model.Cultures.push_back(std::move(NewCT));
        TargetCT = &Model.Cultures.back();
      }
      if (const XmlNode *ST = Res.findChild("stringTable")) {
        for (const XmlNode &SN : ST->Children) {
          if (SN.Name != "string")
            continue;
          StringRef Id = SN.getAttr("id");
          StringRef Val = SN.getAttr("value");
          if (!Id.empty())
            TargetCT->Strings[Id.str()] = Val.str();
        }
      }
    }
  }
  if (Model.Cultures.empty()) {
    CultureTable DefaultCT;
    DefaultCT.Culture = "en-US";
    DefaultCT.LangId = 0x0409;
    Model.Cultures.push_back(std::move(DefaultCT));
  }

  // 2. Parse <instrumentation><events><provider ...>
  const XmlNode *Inst = Root.findChild("instrumentation");
  if (!Inst)
    return;
  const XmlNode *EventsNode = Inst->findChild("events");
  if (!EventsNode)
    return;

  for (const XmlNode &PNode : EventsNode->Children) {
    if (PNode.Name != "provider")
      continue;
    ProviderDef Prov;
    Prov.Name = PNode.getAttr("name").str();
    Prov.Symbol = PNode.getAttr("symbol").str();
    if (Prov.Symbol.empty())
      Prov.Symbol = sanitizeCIdent(Prov.Name);
    Prov.ResourceFileName = PNode.getAttr("resourceFileName").str();
    Prov.MessageFileName = PNode.getAttr("messageFileName").str();
    Prov.MessageRef = PNode.getAttr("message").str();
    auto ProvGuidOpt = WindowsGUID::parse(PNode.getAttr("guid"));
    if (!ProvGuidOpt)
      failManifest(FilePath + ": invalid provider guid '" +
                   PNode.getAttr("guid") + "'");
    Prov.ProviderGuid = *ProvGuidOpt;

    if (!Prov.MessageRef.empty())
      Prov.MessageId =
          Model.assignMessage(Prov.MessageRef, Model.NextChanProvMsgId++);

    // Channels
    uint32_t NextLocalChanId = 16;
    if (const XmlNode *Chans = PNode.findChild("channels")) {
      for (const XmlNode &CN : Chans->Children) {
        if (CN.Name != "importChannel" && CN.Name != "channel")
          continue;
        ChannelDef Ch;
        Ch.IsImported = (CN.Name == "importChannel");
        Ch.Chid = CN.getAttr("chid").str();
        Ch.Name = CN.getAttr("name").str();
        Ch.Symbol = CN.getAttr("symbol").str();
        Ch.Type = CN.getAttr("type").str();
        Ch.MessageRef = CN.getAttr("message").str();
        Ch.Enabled = CN.getAttr("enabled").equals_insensitive("true") ||
                     CN.getAttr("enabled") == "1";

        StringRef ValAttr = CN.getAttr("value");
        uint64_t ExplicitVal = 0;
        if (!ValAttr.empty()) {
          if (!parseUInt64Val(ValAttr, ExplicitVal) || ExplicitVal > 255)
            failManifest(FilePath + ": invalid channel value '" + ValAttr +
                         "' for channel '" + Ch.Name + "' (must be 0..255)");
          Ch.Value = static_cast<uint32_t>(ExplicitVal);
        } else if (Ch.IsImported) {
          if (StringRef(Ch.Name).equals_insensitive("System"))
            Ch.Value = 8;
          else if (StringRef(Ch.Name).equals_insensitive("Application"))
            Ch.Value = 9;
          else if (StringRef(Ch.Name).equals_insensitive("Security"))
            Ch.Value = 10;
          else {
            if (NextLocalChanId > 255)
              failManifest(FilePath + ": too many channels (exceeds 255)");
            Ch.Value = NextLocalChanId++;
          }
        } else {
          if (NextLocalChanId > 255)
            failManifest(FilePath + ": too many channels (exceeds 255)");
          Ch.Value = NextLocalChanId++;
        }

        if (Ch.Symbol.empty()) {
          std::string Key = !Ch.Chid.empty() ? Ch.Chid : Ch.Name;
          Ch.Symbol = Prov.Symbol + "_CHANNEL_" + sanitizeCIdent(Key);
        }

        size_t ChanIdx = Prov.Channels.size();
        if (ChanIdx < 16)
          Ch.KeywordMask = 1ULL << (63u - ChanIdx);

        if (!Ch.MessageRef.empty()) {
          Ch.MessageId =
              Model.assignMessage(Ch.MessageRef, Model.NextChanProvMsgId++);
        } else if (Ch.IsImported &&
                   (Ch.Value == 8 || Ch.Value == 9 || Ch.Value == 10)) {
          Ch.MessageId = Model.assignMessage("", Model.NextChanProvMsgId++,
                                             Ch.Name);
        }

        Prov.Channels.push_back(std::move(Ch));
      }
    }

    // Levels (custom)
    if (const XmlNode *Lvls = PNode.findChild("levels")) {
      for (const XmlNode &LN : Lvls->Children) {
        if (LN.Name != "level")
          continue;
        LevelDef L;
        L.Name = LN.getAttr("name").str();
        L.Symbol = LN.getAttr("symbol").str();
        L.MessageRef = LN.getAttr("message").str();
        uint64_t Val = 0;
        if (!parseUInt64Val(LN.getAttr("value"), Val) || Val > 255)
          failManifest(FilePath + ": invalid level value for '" + L.Name + "'");
        L.Value = static_cast<uint32_t>(Val);
        if (!L.MessageRef.empty())
          L.MessageId =
              Model.assignMessage(L.MessageRef, 0x50000000u | (L.Value & 0xFFu));
        Prov.Levels.push_back(std::move(L));
      }
    }

    // Opcodes (custom)
    if (const XmlNode *Ops = PNode.findChild("opcodes")) {
      for (const XmlNode &ON : Ops->Children) {
        if (ON.Name != "opcode")
          continue;
        OpcodeDef O;
        O.Name = ON.getAttr("name").str();
        O.Symbol = ON.getAttr("symbol").str();
        O.MessageRef = ON.getAttr("message").str();
        uint64_t Val = 0;
        if (!parseUInt64Val(ON.getAttr("value"), Val) || Val > 255)
          failManifest(FilePath + ": invalid opcode value for '" + O.Name + "'");
        O.Value = static_cast<uint32_t>(Val);
        if (!O.MessageRef.empty())
          O.MessageId =
              Model.assignMessage(O.MessageRef, 0x30000000u | (O.Value & 0xFFFFu));
        Prov.Opcodes.push_back(std::move(O));
      }
    }

    // Tasks
    if (const XmlNode *Tasks = PNode.findChild("tasks")) {
      for (const XmlNode &TN : Tasks->Children) {
        if (TN.Name != "task")
          continue;
        TaskDef T;
        T.Name = TN.getAttr("name").str();
        T.Symbol = TN.getAttr("symbol").str();
        T.MessageRef = TN.getAttr("message").str();
        uint64_t Val = 0;
        if (!parseUInt64Val(TN.getAttr("value"), Val) || Val > 0xFFFF)
          failManifest(FilePath + ": invalid task value for '" + T.Name + "'");
        T.Value = static_cast<uint32_t>(Val);
        StringRef EvGuid = TN.getAttr("eventGUID");
        if (!EvGuid.empty()) {
          auto TaskGuidOpt = WindowsGUID::parse(EvGuid);
          if (!TaskGuidOpt)
            failManifest(FilePath + ": invalid task eventGUID '" + EvGuid + "'");
          T.EventGuid = *TaskGuidOpt;
          T.HasEventGuid = true;
        }
        if (!T.MessageRef.empty())
          T.MessageId =
              Model.assignMessage(T.MessageRef, 0x70000000u | (T.Value & 0xFFFFu));
        Prov.Tasks.push_back(std::move(T));
      }
    }

    // Keywords
    if (const XmlNode *Kws = PNode.findChild("keywords")) {
      for (const XmlNode &KN : Kws->Children) {
        if (KN.Name != "keyword")
          continue;
        KeywordDef K;
        K.Name = KN.getAttr("name").str();
        K.Symbol = KN.getAttr("symbol").str();
        K.MessageRef = KN.getAttr("message").str();
        uint64_t Mask = 0;
        if (!parseUInt64Val(KN.getAttr("mask"), Mask))
          failManifest(FilePath + ": invalid keyword mask for '" + K.Name + "'");
        K.Mask = Mask;
        if (!K.MessageRef.empty())
          K.MessageId =
              Model.assignMessage(K.MessageRef, Model.NextKeywordMsgId++);
        Prov.Keywords.push_back(std::move(K));
      }
    }

    // Maps (valueMap / bitMap)
    if (const XmlNode *Maps = PNode.findChild("maps")) {
      for (const XmlNode &MN : Maps->Children) {
        if (MN.Name != "valueMap" && MN.Name != "bitMap")
          continue;
        MapDef M;
        M.Name = MN.getAttr("name").str();
        M.IsBitMap = (MN.Name == "bitMap");
        for (const XmlNode &EN : MN.Children) {
          if (EN.Name != "map")
            continue;
          MapEntryDef ME;
          uint64_t Val = 0;
          if (!parseUInt64Val(EN.getAttr("value"), Val) || Val > UINT32_MAX)
            failManifest(FilePath + ": invalid map value in '" + M.Name + "'");
          ME.Value = static_cast<uint32_t>(Val);
          ME.MessageRef = EN.getAttr("message").str();
          uint32_t MsgId = M.IsBitMap ? Model.NextBitMapMsgId++
                                      : Model.NextValueMapMsgId++;
          ME.MessageId = Model.assignMessage(ME.MessageRef, MsgId);
          M.Entries.push_back(std::move(ME));
        }
        Prov.Maps.push_back(std::move(M));
      }
    }

    // Templates
    if (const XmlNode *Tmpls = PNode.findChild("templates")) {
      for (const XmlNode &TN : Tmpls->Children) {
        if (TN.Name != "template")
          continue;
        TemplateDef T;
        T.Tid = TN.getAttr("tid").str();
        for (const XmlNode &DN : TN.Children) {
          if (DN.Name != "data")
            continue;
          TemplateDataDef D;
          D.Name = DN.getAttr("name").str();
          StringRef InType = DN.getAttr("inType");
          D.Type = findScalarType(InType);
          if (!D.Type)
            failManifest(FilePath + ": unsupported template inType '" + InType +
                         "' in template '" + T.Tid + "'");
          D.OutType = resolveOutType(DN.getAttr("outType"), D.Type->DefaultOutType);
          D.MapName = DN.getAttr("map").str();
          if (!D.MapName.empty()) {
            for (size_t MI = 0; MI < Prov.Maps.size(); ++MI) {
              if (Prov.Maps[MI].Name == D.MapName) {
                D.MapIndex = static_cast<int>(MI);
                break;
              }
            }
            if (D.MapIndex < 0)
              failManifest(FilePath + ": unknown map '" + D.MapName +
                           "' in template '" + T.Tid + "'");
          }
          D.LengthAttr = DN.getAttr("length").str();
          D.CountAttr = DN.getAttr("count").str();
          T.Items.push_back(std::move(D));
        }
        // Resolve length= and count= references (integer literal or field name)
        for (size_t I = 0; I < T.Items.size(); ++I) {
          TemplateDataDef &D = T.Items[I];
          if (!D.LengthAttr.empty()) {
            uint64_t Num = 0;
            if (parseUInt64Val(D.LengthAttr, Num) && Num <= 0xFFFF) {
              D.HasFixedLength = true;
              D.LengthVal = static_cast<uint16_t>(Num);
            } else {
              bool Found = false;
              for (size_t J = 0; J < T.Items.size(); ++J) {
                if (T.Items[J].Name == D.LengthAttr) {
                  D.HasVarLength = true;
                  D.LengthVal = static_cast<uint16_t>(J);
                  Found = true;
                  break;
                }
              }
              if (!Found)
                failManifest(FilePath + ": unknown length field '" +
                             D.LengthAttr + "' in template '" + T.Tid + "'");
            }
          }
          if (!D.CountAttr.empty()) {
            uint64_t Num = 0;
            if (parseUInt64Val(D.CountAttr, Num) && Num <= 0xFFFF) {
              D.HasFixedCount = true;
              D.CountVal = static_cast<uint16_t>(Num);
            } else {
              bool Found = false;
              for (size_t J = 0; J < T.Items.size(); ++J) {
                if (T.Items[J].Name == D.CountAttr) {
                  D.HasVarCount = true;
                  D.CountVal = static_cast<uint16_t>(J);
                  Found = true;
                  break;
                }
              }
              if (!Found)
                failManifest(FilePath + ": unknown count field '" + D.CountAttr +
                             "' in template '" + T.Tid + "'");
            }
          }
        }
        Prov.Templates.push_back(std::move(T));
      }
    }

    // Helper lambdas to ensure referenced built-in levels & opcodes exist in
    // Prov.Levels / Prov.Opcodes (in ascending value order, matching mc.exe).
    auto ensureLevel = [&](StringRef Ref) -> int {
      if (Ref.empty())
        return -1;
      for (size_t I = 0; I < Prov.Levels.size(); ++I)
        if (StringRef(Prov.Levels[I].Name).equals_insensitive(Ref))
          return static_cast<int>(I);
      if (auto BI = lookupBuiltInLevel(Ref)) {
        LevelDef L;
        L.Name = Ref.str();
        L.Value = BI->first;
        L.IsBuiltIn = true;
        L.MessageId = Model.assignMessage("", 0x50000000u | (L.Value & 0xFFu),
                                          BI->second);
        Prov.Levels.push_back(std::move(L));
        return static_cast<int>(Prov.Levels.size() - 1);
      }
      failManifest(FilePath + ": unknown event level '" + Ref + "'");
    };

    auto ensureOpcode = [&](StringRef Ref) -> int {
      if (Ref.empty() || Ref.equals_insensitive("win:Info"))
        return -1;
      for (size_t I = 0; I < Prov.Opcodes.size(); ++I)
        if (StringRef(Prov.Opcodes[I].Name).equals_insensitive(Ref))
          return static_cast<int>(I);
      if (auto BI = lookupBuiltInOpcode(Ref)) {
        OpcodeDef O;
        O.Name = Ref.str();
        O.Value = BI->first;
        O.IsBuiltIn = true;
        O.MessageId = Model.assignMessage("", 0x30000000u | (O.Value & 0xFFFFu),
                                          BI->second);
        Prov.Opcodes.push_back(std::move(O));
        return static_cast<int>(Prov.Opcodes.size() - 1);
      }
      failManifest(FilePath + ": unknown event opcode '" + Ref + "'");
    };

    // Events
    if (const XmlNode *Evs = PNode.findChild("events")) {
      for (const XmlNode &EN : Evs->Children) {
        if (EN.Name != "event")
          continue;
        EventDef E;
        uint64_t Val = 0;
        if (!parseUInt64Val(EN.getAttr("value"), Val) || Val > 0xFFFF)
          failManifest(FilePath + ": invalid event value '" +
                       EN.getAttr("value") + "'");
        E.Value = static_cast<uint16_t>(Val);

        uint64_t Ver = 0;
        if (!EN.getAttr("version").empty()) {
          if (!parseUInt64Val(EN.getAttr("version"), Ver) || Ver > 255)
            failManifest(FilePath + ": invalid event version '" +
                         EN.getAttr("version") + "'");
          E.Version = static_cast<uint8_t>(Ver);
        }
        E.Symbol = EN.getAttr("symbol").str();
        if (E.Symbol.empty())
          E.Symbol = Prov.Symbol + "_Event_" + utostr(E.Value);
        E.ChannelRef = EN.getAttr("channel").str();
        E.LevelRef = EN.getAttr("level").str();
        E.TaskRef = EN.getAttr("task").str();
        E.OpcodeRef = EN.getAttr("opcode").str();
        E.KeywordsRef = EN.getAttr("keywords").str();
        E.TemplateRef = EN.getAttr("template").str();
        E.MessageRef = EN.getAttr("message").str();

        // Channel resolution + Admin channel message validation
        bool IsLegacyChannel = false;
        if (!E.ChannelRef.empty()) {
          for (size_t CI = 0; CI < Prov.Channels.size(); ++CI) {
            if (Prov.Channels[CI].Chid == E.ChannelRef ||
                Prov.Channels[CI].Name == E.ChannelRef) {
              E.ChannelIndex = static_cast<int>(CI);
              break;
            }
          }
          if (E.ChannelIndex < 0)
            failManifest(FilePath + ": unknown channel '" + E.ChannelRef +
                         "' referenced by event '" + E.Symbol + "'");
          const ChannelDef &Ch = Prov.Channels[E.ChannelIndex];
          E.ChannelVal = static_cast<uint8_t>(Ch.Value);
          E.FullKeywords |= Ch.KeywordMask;
          if (Ch.IsImported &&
              (Ch.Value == 8 || Ch.Value == 9 || Ch.Value == 10))
            IsLegacyChannel = true;
          if (StringRef(Ch.Type).equals_insensitive("Admin") &&
              E.MessageRef.empty()) {
            failManifest(FilePath + ": event '" + E.Symbol +
                         "' on Admin channel '" + Ch.Name +
                         "' must specify a 'message' attribute");
          }
        }

        // Level
        E.LevelIndex = ensureLevel(E.LevelRef);
        if (E.LevelIndex >= 0)
          E.LevelVal = static_cast<uint8_t>(Prov.Levels[E.LevelIndex].Value);

        // Task
        if (!E.TaskRef.empty()) {
          for (size_t TI = 0; TI < Prov.Tasks.size(); ++TI) {
            if (Prov.Tasks[TI].Name == E.TaskRef) {
              E.TaskIndex = static_cast<int>(TI);
              break;
            }
          }
          if (E.TaskIndex < 0)
            failManifest(FilePath + ": unknown task '" + E.TaskRef +
                         "' referenced by event '" + E.Symbol + "'");
          E.TaskVal = static_cast<uint16_t>(Prov.Tasks[E.TaskIndex].Value);
        }

        // Opcode
        E.OpcodeIndex = ensureOpcode(E.OpcodeRef);
        if (E.OpcodeIndex >= 0)
          E.OpcodeVal = static_cast<uint8_t>(Prov.Opcodes[E.OpcodeIndex].Value);

        // Keywords (XML whitespace-separated list: space, tab, CR, LF)
        if (!E.KeywordsRef.empty()) {
          StringRef Rem = E.KeywordsRef;
          auto isXmlSpace = [](char C) {
            return C == ' ' || C == '\t' || C == '\r' || C == '\n';
          };
          size_t KPos = 0;
          while (KPos < Rem.size()) {
            while (KPos < Rem.size() && isXmlSpace(Rem[KPos]))
              ++KPos;
            size_t KStart = KPos;
            while (KPos < Rem.size() && !isXmlSpace(Rem[KPos]))
              ++KPos;
            if (KPos == KStart)
              break;
            StringRef KwTok = Rem.slice(KStart, KPos);
            int FoundIdx = -1;
            for (size_t KI = 0; KI < Prov.Keywords.size(); ++KI) {
              if (Prov.Keywords[KI].Name == KwTok) {
                FoundIdx = static_cast<int>(KI);
                break;
              }
            }
            if (FoundIdx >= 0) {
              E.KeywordIndices.push_back(FoundIdx);
              E.FullKeywords |= Prov.Keywords[FoundIdx].Mask;
            } else if (auto BuiltInMask = lookupBuiltInKeyword(KwTok)) {
              E.FullKeywords |= *BuiltInMask;
            } else {
              failManifest(FilePath + ": unknown keyword '" + KwTok +
                           "' referenced by event '" + E.Symbol + "'");
            }
          }
        }

        // Template
        if (!E.TemplateRef.empty()) {
          for (size_t TI = 0; TI < Prov.Templates.size(); ++TI) {
            if (Prov.Templates[TI].Tid == E.TemplateRef) {
              E.TemplateIndex = static_cast<int>(TI);
              break;
            }
          }
          if (E.TemplateIndex < 0)
            failManifest(FilePath + ": unknown template '" + E.TemplateRef +
                         "' referenced by event '" + E.Symbol + "'");
        }

        // Event Message ID
        if (!E.MessageRef.empty()) {
          uint32_t EvMsgId =
              IsLegacyChannel
                  ? (0x00000000u | uint32_t(E.Value))
                  : (0xB0000000u | (uint32_t(E.Version) << 16) |
                     uint32_t(E.Value));
          E.MessageId = Model.assignMessage(E.MessageRef, EvMsgId);
        }

        Prov.Events.push_back(std::move(E));
      }
    }

    // Sort Levels and Opcodes by ascending value while updating event indices.
    auto reorderByValue = [](auto &Vec, auto &Events, auto MemberPtr) {
      std::vector<size_t> Order(Vec.size());
      for (size_t I = 0; I < Vec.size(); ++I)
        Order[I] = I;
      std::stable_sort(Order.begin(), Order.end(), [&](size_t A, size_t B) {
        return Vec[A].Value < Vec[B].Value;
      });
      std::vector<int> OldToNew(Vec.size(), -1);
      std::decay_t<decltype(Vec)> Sorted;
      Sorted.reserve(Vec.size());
      for (size_t NewIdx = 0; NewIdx < Order.size(); ++NewIdx) {
        OldToNew[Order[NewIdx]] = static_cast<int>(NewIdx);
        Sorted.push_back(std::move(Vec[Order[NewIdx]]));
      }
      Vec = std::move(Sorted);
      for (EventDef &Ev : Events) {
        int &Idx = Ev.*MemberPtr;
        if (Idx >= 0)
          Idx = OldToNew[Idx];
      }
    };
    reorderByValue(Prov.Levels, Prov.Events, &EventDef::LevelIndex);
    reorderByValue(Prov.Opcodes, Prov.Events, &EventDef::OpcodeIndex);

    Model.Providers.push_back(std::move(Prov));
  }
}

//===----------------------------------------------------------------------===//
// WEVT_TEMPLATE (<base>TEMP.BIN) Binary Emitter + BinXml + SHA-1 UUIDv5
//===----------------------------------------------------------------------===//

static uint16_t binXmlNameHash(StringRef Name) {
  SmallVector<UTF16, 32> W = toUTF16(Name);
  uint32_t H = 0;
  for (UTF16 C : W)
    H = H * 65599u + C;
  return static_cast<uint16_t>(H & 0xFFFFu);
}

static void appendBinXmlName(std::vector<uint8_t> &Buf, StringRef Name) {
  SmallVector<UTF16, 32> W = toUTF16(Name);
  appendU16(Buf, binXmlNameHash(Name));
  appendU16(Buf, static_cast<uint16_t>(W.size()));
  for (UTF16 C : W)
    appendU16(Buf, C);
  appendU16(Buf, 0);
}

static std::vector<uint8_t> buildTemplateBinXml(const TemplateDef &T) {
  std::vector<uint8_t> B;
  // FragmentHeader: token=0x0F, major=1, minor=1, flags=0
  appendU8(B, 0x0F);
  appendU8(B, 0x01);
  appendU8(B, 0x01);
  appendU8(B, 0x00);

  // <EventData>
  appendU8(B, 0x01); // OpenStartElementTag (no attributes)
  appendU16(B, 0xFFFFu);
  size_t RootSizeOff = B.size();
  appendU32(B, 0); // patched below
  size_t RootContentStart = B.size();

  appendBinXmlName(B, "EventData");
  appendU8(B, 0x02); // CloseStartElementTag

  for (size_t I = 0; I < T.Items.size(); ++I) {
    const TemplateDataDef &D = T.Items[I];
    // <Data Name="...">%I</Data>
    appendU8(B, 0x41); // OpenStartElementTag | HasAttributes
    appendU16(B, 0xFFFFu);
    size_t ElemSizeOff = B.size();
    appendU32(B, 0); // patched below
    size_t ElemContentStart = B.size();

    appendBinXmlName(B, "Data");

    size_t AttrListSizeOff = B.size();
    appendU32(B, 0); // patched below
    size_t AttrListStart = B.size();

    appendU8(B, 0x06); // AttributeToken (last attribute)
    appendBinXmlName(B, "Name");
    appendU8(B, 0x05); // ValueTextToken
    appendU8(B, 0x01); // StringType
    SmallVector<UTF16, 32> ItemW = toUTF16(D.Name);
    appendU16(B, static_cast<uint16_t>(ItemW.size()));
    for (UTF16 C : ItemW)
      appendU16(B, C);

    patchU32(B, AttrListSizeOff,
             static_cast<uint32_t>(B.size() - AttrListStart));

    appendU8(B, 0x02); // CloseStartElementTag
    appendU8(B, 0x0D); // NormalSubstitutionToken
    appendU16(B, static_cast<uint16_t>(I));
    uint8_t SubType = D.Type->InType;
    if (D.HasFixedCount || D.HasVarCount)
      SubType |= 0x80u;
    appendU8(B, SubType);
    appendU8(B, 0x04); // EndElementTag (</Data>)

    patchU32(B, ElemSizeOff,
             static_cast<uint32_t>(B.size() - ElemContentStart));
  }

  appendU8(B, 0x04); // EndElementTag (</EventData>)
  patchU32(B, RootSizeOff, static_cast<uint32_t>(B.size() - RootContentStart));
  appendU8(B, 0x00); // EOF token
  padTo4(B);
  return B;
}

static WindowsGUID computeTemplateGuid(ArrayRef<uint8_t> BinXml) {
  return WindowsGUID::computeSHA1UUID({}, BinXml, /*Version=*/5);
}

static std::vector<uint8_t> emitWevtTemplateBin(ManifestModel &Model) {
  std::vector<uint8_t> Buf;

  // CRIM header (v5.1)
  appendTag(Buf, "CRIM");
  size_t CrimSizeOff = Buf.size();
  appendU32(Buf, 0); // total size (patched)
  appendU16(Buf, 5); // MajorVersion = 5
  appendU16(Buf, 1); // MinorVersion = 1
  appendU32(Buf, static_cast<uint32_t>(Model.Providers.size()));

  std::vector<size_t> ProvDirOffPatches;
  for (const ProviderDef &P : Model.Providers) {
    appendGuidLE(Buf, P.ProviderGuid);
    ProvDirOffPatches.push_back(Buf.size());
    appendU32(Buf, 0); // provider WEVT offset (patched)
  }

  for (size_t PI = 0; PI < Model.Providers.size(); ++PI) {
    ProviderDef &P = Model.Providers[PI];
    padTo4(Buf);
    size_t WevtStart = Buf.size();
    patchU32(Buf, ProvDirOffPatches[PI], static_cast<uint32_t>(WevtStart));

    // Determine which descriptors will be emitted in canonical order:
    // CHAN (5), MAPS (6), TTBL (7), PRVA (13), OPCO (2), LEVL (0),
    // TASK (1), KEYW (3), EVNT (4).
    std::vector<uint32_t> DescTypes;
    if (!P.Channels.empty())
      DescTypes.push_back(5);
    if (!P.Maps.empty())
      DescTypes.push_back(6);
    if (!P.Templates.empty())
      DescTypes.push_back(7);
    DescTypes.push_back(13); // PRVA
    if (!P.Opcodes.empty())
      DescTypes.push_back(2);
    if (!P.Levels.empty())
      DescTypes.push_back(0);
    if (!P.Tasks.empty())
      DescTypes.push_back(1);
    if (!P.Keywords.empty())
      DescTypes.push_back(3);
    if (!P.Events.empty())
      DescTypes.push_back(4);

    appendTag(Buf, "WEVT");
    size_t WevtSizeOff = Buf.size();
    appendU32(Buf, 0); // WEVT size (patched)
    appendU32(Buf, P.MessageId);
    appendU32(Buf, static_cast<uint32_t>(DescTypes.size()));

    std::map<uint32_t, size_t> DescOffPatches;
    for (uint32_t DT : DescTypes) {
      appendU32(Buf, DT);
      DescOffPatches[DT] = Buf.size();
      appendU32(Buf, 0); // offset patched below
    }

    // 1. CHAN (type 5)
    if (!P.Channels.empty()) {
      padTo4(Buf);
      size_t Start = Buf.size();
      patchU32(Buf, DescOffPatches[5], static_cast<uint32_t>(Start));
      appendTag(Buf, "CHAN");
      size_t SizeOff = Buf.size();
      appendU32(Buf, 0);
      appendU32(Buf, static_cast<uint32_t>(P.Channels.size()));

      std::vector<size_t> NamePatches;
      for (ChannelDef &Ch : P.Channels) {
        Ch.WevtEntryOff = static_cast<uint32_t>(Buf.size());
        appendU32(Buf, Ch.IsImported ? 1u : 0u);
        NamePatches.push_back(Buf.size());
        appendU32(Buf, 0);
        appendU32(Buf, Ch.Value);
        appendU32(Buf, Ch.MessageId);
      }
      for (size_t I = 0; I < P.Channels.size(); ++I)
        patchU32(Buf, NamePatches[I], appendWevtString(Buf, P.Channels[I].Name));
      patchU32(Buf, SizeOff, static_cast<uint32_t>(Buf.size() - Start));
    }

    // 2. MAPS (type 6: VMAP / BMAP)
    if (!P.Maps.empty()) {
      padTo4(Buf);
      size_t Start = Buf.size();
      patchU32(Buf, DescOffPatches[6], static_cast<uint32_t>(Start));
      appendTag(Buf, "MAPS");
      size_t SizeOff = Buf.size();
      appendU32(Buf, 0);
      appendU32(Buf, static_cast<uint32_t>(P.Maps.size()));

      std::vector<size_t> MapOffPatches;
      for (size_t I = 0; I < P.Maps.size(); ++I) {
        MapOffPatches.push_back(Buf.size());
        appendU32(Buf, 0);
      }

      std::vector<size_t> MapNamePatches;
      for (size_t I = 0; I < P.Maps.size(); ++I) {
        MapDef &M = P.Maps[I];
        padTo4(Buf);
        size_t MStart = Buf.size();
        M.WevtMapOff = static_cast<uint32_t>(MStart);
        patchU32(Buf, MapOffPatches[I], M.WevtMapOff);

        appendTag(Buf, M.IsBitMap ? "BMAP" : "VMAP");
        uint32_t MSize = static_cast<uint32_t>(20u + M.Entries.size() * 8u);
        appendU32(Buf, MSize);
        MapNamePatches.push_back(Buf.size());
        appendU32(Buf, 0); // nameOffset
        appendU32(Buf, M.IsBitMap ? 1u : 0u);
        appendU32(Buf, static_cast<uint32_t>(M.Entries.size()));
        for (const MapEntryDef &ME : M.Entries) {
          appendU32(Buf, ME.Value);
          appendU32(Buf, ME.MessageId);
        }
      }
      for (size_t I = 0; I < P.Maps.size(); ++I)
        patchU32(Buf, MapNamePatches[I], appendWevtString(Buf, P.Maps[I].Name));
      patchU32(Buf, SizeOff, static_cast<uint32_t>(Buf.size() - Start));
    }

    // 3. TTBL (type 7: TEMP + BinXml + 20-byte WevtTempItem array)
    if (!P.Templates.empty()) {
      padTo4(Buf);
      size_t Start = Buf.size();
      patchU32(Buf, DescOffPatches[7], static_cast<uint32_t>(Start));
      appendTag(Buf, "TTBL");
      size_t SizeOff = Buf.size();
      appendU32(Buf, 0);
      appendU32(Buf, static_cast<uint32_t>(P.Templates.size()));

      for (TemplateDef &T : P.Templates) {
        padTo4(Buf);
        size_t TStart = Buf.size();
        T.WevtTempOff = static_cast<uint32_t>(TStart);

        std::vector<uint8_t> BinXml = buildTemplateBinXml(T);
        WindowsGUID TGuid = computeTemplateGuid(BinXml);

        appendTag(Buf, "TEMP");
        size_t TSizeOff = Buf.size();
        appendU32(Buf, 0); // TEMP size (patched)
        appendU32(Buf, static_cast<uint32_t>(T.Items.size())); // numDescriptors
        appendU32(Buf, static_cast<uint32_t>(T.Items.size())); // numItems
        size_t ItemOffPatch = Buf.size();
        appendU32(Buf, 0); // itemsOffset (patched)
        appendU32(Buf, 1); // eventType = 1
        appendGuidLE(Buf, TGuid);

        Buf.insert(Buf.end(), BinXml.begin(), BinXml.end());
        padTo4(Buf);

        uint32_t ItemsOff = static_cast<uint32_t>(Buf.size());
        patchU32(Buf, ItemOffPatch, ItemsOff);

        std::vector<size_t> ItemNamePatches;
        for (const TemplateDataDef &D : T.Items) {
          uint32_t Flags = 0;
          if (D.HasFixedLength)
            Flags |= 0x02u;
          if (D.HasVarLength)
            Flags |= 0x04u;
          if (D.HasFixedCount)
            Flags |= 0x08u;
          if (D.HasVarCount)
            Flags |= 0x10u;

          uint32_t MapOff =
              (D.MapIndex >= 0) ? P.Maps[D.MapIndex].WevtMapOff : 0u;

          appendU32(Buf, Flags);
          appendU8(Buf, D.Type->InType);
          appendU8(Buf, D.OutType);
          appendU16(Buf, 0);
          appendU32(Buf, MapOff);
          appendU16(Buf, D.CountVal);
          appendU16(Buf, D.LengthVal);
          ItemNamePatches.push_back(Buf.size());
          appendU32(Buf, 0); // nameOffset
        }
        for (size_t I = 0; I < T.Items.size(); ++I)
          patchU32(Buf, ItemNamePatches[I],
                   appendWevtString(Buf, T.Items[I].Name));

        patchU32(Buf, TSizeOff, static_cast<uint32_t>(Buf.size() - TStart));
      }
      patchU32(Buf, SizeOff, static_cast<uint32_t>(Buf.size() - Start));
    }

    // 4. PRVA (type 13: provider name attribute)
    {
      padTo4(Buf);
      size_t Start = Buf.size();
      patchU32(Buf, DescOffPatches[13], static_cast<uint32_t>(Start));
      appendTag(Buf, "PRVA");
      size_t SizeOff = Buf.size();
      appendU32(Buf, 0);
      appendU32(Buf, 1u);          // attribute count = 1
      appendU32(Buf, 0x10000001u); // provider name attribute ID
      uint32_t NameOff = static_cast<uint32_t>(Buf.size() + 4);
      appendU32(Buf, NameOff);
      SmallVector<UTF16, 64> PW = toUTF16(P.Name);
      for (UTF16 C : PW)
        appendU16(Buf, C);
      appendU16(Buf, 0);
      padTo4(Buf);
      patchU32(Buf, SizeOff, static_cast<uint32_t>(Buf.size() - Start));
    }

    // 5. OPCO (type 2)
    if (!P.Opcodes.empty()) {
      padTo4(Buf);
      size_t Start = Buf.size();
      patchU32(Buf, DescOffPatches[2], static_cast<uint32_t>(Start));
      appendTag(Buf, "OPCO");
      size_t SizeOff = Buf.size();
      appendU32(Buf, 0);
      appendU32(Buf, static_cast<uint32_t>(P.Opcodes.size()));

      std::vector<size_t> NamePatches;
      for (OpcodeDef &O : P.Opcodes) {
        O.WevtEntryOff = static_cast<uint32_t>(Buf.size());
        uint32_t EncVal = (O.Value << 16) | (O.TaskValue & 0xFFFFu);
        appendU32(Buf, EncVal);
        appendU32(Buf, O.MessageId);
        NamePatches.push_back(Buf.size());
        appendU32(Buf, 0);
      }
      for (size_t I = 0; I < P.Opcodes.size(); ++I)
        patchU32(Buf, NamePatches[I], appendWevtString(Buf, P.Opcodes[I].Name));
      patchU32(Buf, SizeOff, static_cast<uint32_t>(Buf.size() - Start));
    }

    // 6. LEVL (type 0)
    if (!P.Levels.empty()) {
      padTo4(Buf);
      size_t Start = Buf.size();
      patchU32(Buf, DescOffPatches[0], static_cast<uint32_t>(Start));
      appendTag(Buf, "LEVL");
      size_t SizeOff = Buf.size();
      appendU32(Buf, 0);
      appendU32(Buf, static_cast<uint32_t>(P.Levels.size()));

      std::vector<size_t> NamePatches;
      for (LevelDef &L : P.Levels) {
        L.WevtEntryOff = static_cast<uint32_t>(Buf.size());
        appendU32(Buf, L.Value);
        appendU32(Buf, L.MessageId);
        NamePatches.push_back(Buf.size());
        appendU32(Buf, 0);
      }
      for (size_t I = 0; I < P.Levels.size(); ++I)
        patchU32(Buf, NamePatches[I], appendWevtString(Buf, P.Levels[I].Name));
      patchU32(Buf, SizeOff, static_cast<uint32_t>(Buf.size() - Start));
    }

    // 7. TASK (type 1)
    if (!P.Tasks.empty()) {
      padTo4(Buf);
      size_t Start = Buf.size();
      patchU32(Buf, DescOffPatches[1], static_cast<uint32_t>(Start));
      appendTag(Buf, "TASK");
      size_t SizeOff = Buf.size();
      appendU32(Buf, 0);
      appendU32(Buf, static_cast<uint32_t>(P.Tasks.size()));

      std::vector<size_t> NamePatches;
      for (TaskDef &T : P.Tasks) {
        T.WevtEntryOff = static_cast<uint32_t>(Buf.size());
        appendU32(Buf, T.Value);
        appendU32(Buf, T.MessageId);
        appendGuidLE(Buf, T.EventGuid);
        NamePatches.push_back(Buf.size());
        appendU32(Buf, 0);
      }
      for (size_t I = 0; I < P.Tasks.size(); ++I)
        patchU32(Buf, NamePatches[I], appendWevtString(Buf, P.Tasks[I].Name));
      patchU32(Buf, SizeOff, static_cast<uint32_t>(Buf.size() - Start));
    }

    // 8. KEYW (type 3)
    if (!P.Keywords.empty()) {
      padTo4(Buf);
      size_t Start = Buf.size();
      patchU32(Buf, DescOffPatches[3], static_cast<uint32_t>(Start));
      appendTag(Buf, "KEYW");
      size_t SizeOff = Buf.size();
      appendU32(Buf, 0);
      appendU32(Buf, static_cast<uint32_t>(P.Keywords.size()));

      std::vector<size_t> NamePatches;
      for (KeywordDef &K : P.Keywords) {
        K.WevtEntryOff = static_cast<uint32_t>(Buf.size());
        appendU64(Buf, K.Mask);
        appendU32(Buf, K.MessageId);
        NamePatches.push_back(Buf.size());
        appendU32(Buf, 0);
      }
      for (size_t I = 0; I < P.Keywords.size(); ++I)
        patchU32(Buf, NamePatches[I],
                 appendWevtString(Buf, P.Keywords[I].Name));
      patchU32(Buf, SizeOff, static_cast<uint32_t>(Buf.size() - Start));
    }

    // 9. EVNT (type 4: 48-byte entries + trailing keyword offset arrays)
    if (!P.Events.empty()) {
      padTo4(Buf);
      size_t Start = Buf.size();
      patchU32(Buf, DescOffPatches[4], static_cast<uint32_t>(Start));
      appendTag(Buf, "EVNT");
      size_t SizeOff = Buf.size();
      appendU32(Buf, 0);
      appendU32(Buf, static_cast<uint32_t>(P.Events.size()));
      appendU32(Buf, 0); // reserved

      std::vector<size_t> KwArrPatches(P.Events.size(), 0);
      for (size_t I = 0; I < P.Events.size(); ++I) {
        const EventDef &E = P.Events[I];
        uint32_t TempOff =
            (E.TemplateIndex >= 0) ? P.Templates[E.TemplateIndex].WevtTempOff : 0u;
        uint32_t OpOff =
            (E.OpcodeIndex >= 0) ? P.Opcodes[E.OpcodeIndex].WevtEntryOff : 0u;
        uint32_t LvlOff =
            (E.LevelIndex >= 0) ? P.Levels[E.LevelIndex].WevtEntryOff : 0u;
        uint32_t TaskOff =
            (E.TaskIndex >= 0) ? P.Tasks[E.TaskIndex].WevtEntryOff : 0u;
        uint32_t ChanOff =
            (E.ChannelIndex >= 0) ? P.Channels[E.ChannelIndex].WevtEntryOff : 0u;

        appendU16(Buf, E.Value);
        appendU8(Buf, E.Version);
        appendU8(Buf, E.ChannelVal);
        appendU8(Buf, E.LevelVal);
        appendU8(Buf, E.OpcodeVal);
        appendU16(Buf, E.TaskVal);
        appendU64(Buf, E.FullKeywords);
        appendU32(Buf, E.MessageId);
        appendU32(Buf, TempOff);
        appendU32(Buf, OpOff);
        appendU32(Buf, LvlOff);
        appendU32(Buf, TaskOff);
        appendU32(Buf, static_cast<uint32_t>(E.KeywordIndices.size()));
        KwArrPatches[I] = Buf.size();
        appendU32(Buf, 0); // keywordOffsetsOffset (patched below if non-empty)
        appendU32(Buf, ChanOff);
      }

      for (size_t I = 0; I < P.Events.size(); ++I) {
        const EventDef &E = P.Events[I];
        if (E.KeywordIndices.empty())
          continue;
        uint32_t ArrOff = static_cast<uint32_t>(Buf.size());
        patchU32(Buf, KwArrPatches[I], ArrOff);
        for (int KI : E.KeywordIndices)
          appendU32(Buf, P.Keywords[KI].WevtEntryOff);
      }
      padTo4(Buf);
      patchU32(Buf, SizeOff, static_cast<uint32_t>(Buf.size() - Start));
    }

    padTo4(Buf);
    patchU32(Buf, WevtSizeOff, static_cast<uint32_t>(Buf.size() - WevtStart));
  }

  padTo4(Buf);
  patchU32(Buf, CrimSizeOff, static_cast<uint32_t>(Buf.size()));
  return Buf;
}

//===----------------------------------------------------------------------===//
// Message Table (.bin) & Resource Script (.rc) Emitter
//===----------------------------------------------------------------------===//

static std::vector<uint8_t> buildMessageTableBin(
    const std::map<uint32_t, std::string> &Messages, bool NullTerminate) {
  std::vector<std::string> NormalizedStorage;
  std::vector<MessageResourceInput> Entries;
  NormalizedStorage.reserve(Messages.size());
  Entries.reserve(Messages.size());
  for (const auto &[Id, RawText] : Messages) {
    NormalizedStorage.push_back(NullTerminate ? RawText : (RawText + "\r\n"));
    Entries.push_back({Id, NormalizedStorage.back(), 0});
  }
  return buildMessageResourceTable(Entries, MessageOutputFormat::Unicode);
}

//===----------------------------------------------------------------------===//
// C/C++ ETW Header (.h) Emitter
//===----------------------------------------------------------------------===//

struct TemplateSignatureInfo {
  std::string FuncBaseName; // e.g. McTemplateU0zqqtj or McTemplateCoK0...
  std::string ArgCountMacro;
  std::string CommentTid;
  const TemplateDef *Template = nullptr; // nullptr for empty "(default)"
};

static std::string computeTemplateSigSuffix(const TemplateDef *T) {
  if (!T || T->Items.empty())
    return "";
  std::string Sig;
  for (const TemplateDataDef &D : T->Items) {
    bool IsArr = D.HasFixedCount || D.HasVarCount;
    char Letter = IsArr ? D.Type->ArrayLetter : D.Type->ScalarLetter;
    Sig.push_back(Letter);
    if (D.HasFixedLength) {
      Sig += utostr(D.LengthVal);
    } else if (D.HasVarLength) {
      Sig += "r" + utostr(D.LengthVal);
    }
    if (D.HasFixedCount) {
      Sig += utostr(D.CountVal);
    } else if (D.HasVarCount) {
      Sig += "R" + utostr(D.CountVal);
    }
  }
  return Sig;
}

static std::string buildTemplateBaseName(const TemplateDef *T, bool KernelMode,
                                         bool Callout) {
  std::string Base = Callout ? "McTemplateCo" : "McTemplate";
  Base += KernelMode ? "K0" : "U0";
  Base += computeTemplateSigSuffix(T);
  return Base;
}

static std::string emitHeader(const ManifestModel &Model,
                              const ManifestOptions &Opts) {
  std::string Header;
  raw_string_ostream OS(Header);

  const bool KM = Opts.KernelMode;
  const bool CO = Opts.Callout;
  const std::string Prefix =
      Opts.FuncPrefix.empty() ? std::string("EventWrite") : Opts.FuncPrefix;
  const std::string CtxSuffix =
      Opts.ContextSuffix.empty() ? std::string("ForContext") : Opts.ContextSuffix;

  OS << "//**********************************************************************\n"
        "//* This is an include file generated by llvm-ms-mc.                   *\n"
        "//**********************************************************************\n"
        "#pragma once\n\n"
        "#include <wmistr.h>\n"
        "#include <evntrace.h>\n"
        "#include <evntprov.h>\n\n"
        "#ifndef ETW_INLINE\n"
        "  #ifdef _ETW_KM_\n"
        "    #define ETW_INLINE DECLSPEC_NOINLINE __inline\n"
        "  #else\n"
        "    #define ETW_INLINE __inline\n"
        "  #endif\n"
        "#endif\n\n"
        "#if defined(__cplusplus)\n"
        "extern \"C\" {\n"
        "#endif\n\n"
        "#ifndef MCGEN_DISABLE_PROVIDER_CODE_GENERATION\n\n"
        "#ifndef MCGEN_USE_KERNEL_MODE_APIS\n";
  if (KM)
    OS << "  #define MCGEN_USE_KERNEL_MODE_APIS 1\n";
  else
    OS << "  #ifdef _ETW_KM_\n"
          "    #define MCGEN_USE_KERNEL_MODE_APIS 1\n"
          "  #else\n"
          "    #define MCGEN_USE_KERNEL_MODE_APIS 0\n"
          "  #endif\n";
  OS << "#endif\n\n"
        "#ifndef MCGEN_EVENTREGISTER\n"
        "  #if MCGEN_USE_KERNEL_MODE_APIS\n"
        "    #define MCGEN_EVENTREGISTER EtwRegister\n"
        "  #else\n"
        "    #define MCGEN_EVENTREGISTER EventRegister\n"
        "  #endif\n"
        "#endif\n\n"
        "#ifndef MCGEN_EVENTUNREGISTER\n"
        "  #if MCGEN_USE_KERNEL_MODE_APIS\n"
        "    #define MCGEN_EVENTUNREGISTER EtwUnregister\n"
        "  #else\n"
        "    #define MCGEN_EVENTUNREGISTER EventUnregister\n"
        "  #endif\n"
        "#endif\n\n"
        "#ifndef MCGEN_EVENTWRITETRANSFER\n"
        "  #if MCGEN_USE_KERNEL_MODE_APIS\n"
        "    #define MCGEN_EVENTWRITETRANSFER EtwWriteTransfer\n"
        "  #else\n"
        "    #define MCGEN_EVENTWRITETRANSFER EventWriteTransfer\n"
        "  #endif\n"
        "#endif\n\n"
        "#ifndef MCGEN_EVENT_ENABLED\n"
        "  #define MCGEN_EVENT_ENABLED(EventName) EventEnabled##EventName()\n"
        "#endif\n\n"
        "#ifndef MCGEN_EVENT_ENABLED_FORCONTEXT\n"
        "  #define MCGEN_EVENT_ENABLED_FORCONTEXT(pContext, EventName) "
        "EventEnabled##EventName##_ForContext(pContext)\n"
        "#endif\n\n"
        "#ifndef _mcgen_PASTE2\n"
        "  #define _mcgen_PASTE2(a, b) _mcgen_PASTE2_imp(a, b)\n"
        "  #define _mcgen_PASTE2_imp(a, b) a##b\n"
        "#endif\n\n"
        "#if !defined(MCGEN_TRACE_CONTEXT_DEF)\n"
        "#define MCGEN_TRACE_CONTEXT_DEF\n"
        "typedef struct _MCGEN_TRACE_CONTEXT\n"
        "{\n"
        "    TRACEHANDLE            RegistrationHandle;\n"
        "    TRACEHANDLE            Logger;\n"
        "    ULONGLONG              MatchAnyKeyword;\n"
        "    ULONGLONG              MatchAllKeyword;\n"
        "    ULONG                  Flags;\n"
        "    ULONG                  IsEnabled;\n"
        "    UCHAR                  Level;\n"
        "    UCHAR                  Reserve;\n"
        "    USHORT                 EnableBitsCount;\n"
        "    PULONG                 EnableBitMask;\n"
        "    const ULONGLONG*       EnableKeyWords;\n"
        "    const UCHAR*           EnableLevel;\n"
        "} MCGEN_TRACE_CONTEXT, *PMCGEN_TRACE_CONTEXT;\n"
        "#endif // MCGEN_TRACE_CONTEXT_DEF\n\n"
        "#if !defined(MCGEN_LEVEL_KEYWORD_ENABLED_DEF)\n"
        "#define MCGEN_LEVEL_KEYWORD_ENABLED_DEF\n"
        "FORCEINLINE\n"
        "BOOLEAN\n"
        "McGenLevelKeywordEnabled(\n"
        "    _In_ PMCGEN_TRACE_CONTEXT EnableInfo,\n"
        "    _In_ UCHAR Level,\n"
        "    _In_ ULONGLONG Keyword\n"
        "    )\n"
        "{\n"
        "    if ((Level <= EnableInfo->Level) || (EnableInfo->Level == 0)) {\n"
        "        if ((Keyword == (ULONGLONG)0) ||\n"
        "            ((Keyword & EnableInfo->MatchAnyKeyword) && ((Keyword & EnableInfo->MatchAllKeyword) == EnableInfo->MatchAllKeyword))) {\n"
        "            return TRUE;\n"
        "        }\n"
        "    }\n"
        "    return FALSE;\n"
        "}\n"
        "#endif // MCGEN_LEVEL_KEYWORD_ENABLED_DEF\n\n"
        "#if !defined(MCGEN_EVENT_ENABLED_DEF)\n"
        "#define MCGEN_EVENT_ENABLED_DEF\n"
        "FORCEINLINE\n"
        "BOOLEAN\n"
        "McGenEventEnabled(\n"
        "    _In_ PMCGEN_TRACE_CONTEXT EnableInfo,\n"
        "    _In_ PCEVENT_DESCRIPTOR EventDescriptor\n"
        "    )\n"
        "{\n"
        "    return McGenLevelKeywordEnabled(EnableInfo, EventDescriptor->Level, EventDescriptor->Keyword);\n"
        "}\n"
        "#endif // MCGEN_EVENT_ENABLED_DEF\n\n"
        "#if !defined(MCGEN_ENABLE_CHECK)\n"
        "#define MCGEN_ENABLE_CHECK(Context, Descriptor) (Context.IsEnabled && McGenEventEnabled(&Context, &Descriptor))\n"
        "#endif\n\n"
        "#if !defined(MCGEN_CONTROL_CALLBACK)\n"
        "#define MCGEN_CONTROL_CALLBACK\n"
        "DECLSPEC_NOINLINE __inline\n"
        "VOID\n"
        "__stdcall\n"
        "McGenControlCallbackV2(\n"
        "    _In_ LPCGUID SourceId,\n"
        "    _In_ ULONG ControlCode,\n"
        "    _In_ UCHAR Level,\n"
        "    _In_ ULONGLONG MatchAnyKeyword,\n"
        "    _In_ ULONGLONG MatchAllKeyword,\n"
        "    _In_opt_ PEVENT_FILTER_DESCRIPTOR FilterData,\n"
        "    _Inout_opt_ PVOID CallbackContext\n"
        "    )\n"
        "{\n"
        "    PMCGEN_TRACE_CONTEXT Ctx = (PMCGEN_TRACE_CONTEXT)CallbackContext;\n"
        "    ULONG Ix;\n"
        "    UNREFERENCED_PARAMETER(SourceId);\n"
        "    UNREFERENCED_PARAMETER(FilterData);\n"
        "    if (Ctx == NULL) {\n"
        "        return;\n"
        "    }\n"
        "    switch (ControlCode) {\n"
        "    case EVENT_CONTROL_CODE_ENABLE_PROVIDER:\n"
        "        Ctx->Level = Level;\n"
        "        Ctx->MatchAnyKeyword = MatchAnyKeyword;\n"
        "        Ctx->MatchAllKeyword = MatchAllKeyword;\n"
        "        Ctx->IsEnabled = EVENT_CONTROL_CODE_ENABLE_PROVIDER;\n"
        "        for (Ix = 0; Ix < Ctx->EnableBitsCount; Ix += 1) {\n"
        "            if (McGenLevelKeywordEnabled(Ctx, Ctx->EnableLevel[Ix], Ctx->EnableKeyWords[Ix]) != FALSE) {\n"
        "                Ctx->EnableBitMask[Ix >> 5] |= (1u << (Ix % 32));\n"
        "            } else {\n"
        "                Ctx->EnableBitMask[Ix >> 5] &= ~(1u << (Ix % 32));\n"
        "            }\n"
        "        }\n"
        "        break;\n"
        "    case EVENT_CONTROL_CODE_DISABLE_PROVIDER:\n"
        "        Ctx->IsEnabled = EVENT_CONTROL_CODE_DISABLE_PROVIDER;\n"
        "        Ctx->Level = 0;\n"
        "        Ctx->MatchAnyKeyword = 0;\n"
        "        Ctx->MatchAllKeyword = 0;\n"
        "        if (Ctx->EnableBitsCount > 0) {\n"
        "            RtlZeroMemory(Ctx->EnableBitMask, (((Ctx->EnableBitsCount - 1) / 32) + 1) * sizeof(ULONG));\n"
        "        }\n"
        "        break;\n"
        "    default:\n"
        "        break;\n"
        "    }\n"
        "}\n"
        "#endif // MCGEN_CONTROL_CALLBACK\n\n"
        "#ifndef McGenEventWrite_def\n"
        "#define McGenEventWrite_def\n"
        "#define McGenEventWrite _mcgen_PASTE2(McGenEventWrite_, MCGEN_EVENTWRITETRANSFER)\n"
        "ETW_INLINE\n"
        "ULONG __stdcall\n"
        "McGenEventWrite(\n"
        "    _In_ PMCGEN_TRACE_CONTEXT Context,\n"
        "    _In_ PCEVENT_DESCRIPTOR Descriptor,\n"
        "    _In_opt_ LPCGUID ActivityId,\n"
        "    _In_range_(1, 128) ULONG EventDataCount,\n"
        "    _Inout_updates_(EventDataCount) EVENT_DATA_DESCRIPTOR* EventData\n"
        "    )\n"
        "{\n"
        "    const USHORT UNALIGNED* Traits;\n"
        "    Traits = (const USHORT UNALIGNED*)(UINT_PTR)Context->Logger;\n"
        "    if (Traits == NULL) {\n"
        "        EventData[0].Ptr = 0;\n"
        "        EventData[0].Size = 0;\n"
        "        EventData[0].Reserved = 0;\n"
        "    } else {\n"
        "        EventData[0].Ptr = (ULONGLONG)(UINT_PTR)Traits;\n"
        "        EventData[0].Size = *Traits;\n"
        "        EventData[0].Reserved = 2;\n"
        "    }\n"
        "    return MCGEN_EVENTWRITETRANSFER(\n"
        "        Context->RegistrationHandle,\n"
        "        Descriptor,\n"
        "        ActivityId,\n"
        "        NULL,\n"
        "        EventDataCount,\n"
        "        EventData);\n"
        "}\n"
        "#endif // McGenEventWrite_def\n\n"
        "#if !defined(McGenEventRegisterUnregister)\n"
        "#define McGenEventRegisterUnregister\n"
        "#define McGenEventRegister _mcgen_PASTE2(McGenEventRegister_, MCGEN_EVENTREGISTER)\n"
        "DECLSPEC_NOINLINE __inline\n"
        "ULONG __stdcall\n"
        "McGenEventRegister(\n"
        "    _In_ LPCGUID ProviderId,\n"
        "    _In_opt_ PENABLECALLBACK EnableCallback,\n"
        "    _In_opt_ PVOID CallbackContext,\n"
        "    _Inout_ PREGHANDLE RegHandle\n"
        "    )\n"
        "{\n"
        "    if (*RegHandle != 0) {\n"
        "        return 0;\n"
        "    }\n"
        "    return MCGEN_EVENTREGISTER(ProviderId, EnableCallback, CallbackContext, RegHandle);\n"
        "}\n\n"
        "#define McGenEventUnregister _mcgen_PASTE2(McGenEventUnregister_, MCGEN_EVENTUNREGISTER)\n"
        "DECLSPEC_NOINLINE __inline\n"
        "ULONG __stdcall\n"
        "McGenEventUnregister(_Inout_ PREGHANDLE RegHandle)\n"
        "{\n"
        "    ULONG Error;\n"
        "    if (*RegHandle == 0) {\n"
        "        return 0;\n"
        "    }\n"
        "    Error = MCGEN_EVENTUNREGISTER(*RegHandle);\n"
        "    *RegHandle = (REGHANDLE)0;\n"
        "    return Error;\n"
        "}\n"
        "#endif // McGenEventRegisterUnregister\n\n"
        "#ifndef _mcgen_EVENT_BIT_SET\n"
        "  #if defined(_M_IX86) || defined(_M_X64)\n"
        "    #define _mcgen_EVENT_BIT_SET(EnableBits, BitPosition) ((((const unsigned char*)EnableBits)[(BitPosition) >> 3] & (1u << ((BitPosition) & 7))) != 0)\n"
        "  #else\n"
        "    #define _mcgen_EVENT_BIT_SET(EnableBits, BitPosition) ((EnableBits[(BitPosition) >> 5] & (1u << ((BitPosition) & 31))) != 0)\n"
        "  #endif\n"
        "#endif\n\n"
        "#endif // MCGEN_DISABLE_PROVIDER_CODE_GENERATION\n\n";

  // Collect deduplicated template signatures across all providers.
  std::map<std::string, TemplateSignatureInfo> UniqueTemplates;

  for (const ProviderDef &P : Model.Providers) {
    std::string SanProv = sanitizeCIdent(P.Name);
    OS << "//+++++++++++++++++++++++++++++++++++++++++++++++++++++++++++++++++++++++++++++\n"
          "// Provider \"" << P.Name << "\" event count " << P.Events.size() << "\n"
          "//+++++++++++++++++++++++++++++++++++++++++++++++++++++++++++++++++++++++++++++\n\n"
          "// Provider GUID = " << P.ProviderGuid.formatCanonical(/*Upper=*/false) << "\n"
          "EXTERN_C __declspec(selectany) const GUID " << P.Symbol << " = "
       << formatGuidCInit(P.ProviderGuid) << ";\n\n"
          "#ifndef " << P.Symbol << "_Traits\n"
          "#define " << P.Symbol << "_Traits NULL\n"
          "#endif\n\n";

    if (!P.Channels.empty()) {
      OS << "//\n// Channel\n//\n";
      for (const ChannelDef &Ch : P.Channels) {
        OS << "#define " << Ch.Symbol << " 0x" << utohexstr(Ch.Value, true)
           << "\n";
        OS << "#define " << Ch.Symbol << "_KEYWORD 0x"
           << utohexstr(Ch.KeywordMask, true) << "ULL\n";
      }
      OS << "\n";
    }

    bool AnyCustomLvl = false;
    for (const LevelDef &L : P.Levels)
      if (!L.IsBuiltIn && !L.Symbol.empty())
        AnyCustomLvl = true;
    if (AnyCustomLvl) {
      OS << "//\n// Levels\n//\n";
      for (const LevelDef &L : P.Levels)
        if (!L.IsBuiltIn && !L.Symbol.empty())
          OS << "#define " << L.Symbol << " 0x" << utohexstr(L.Value, true)
             << "\n";
      OS << "\n";
    }

    bool AnyCustomOp = false;
    for (const OpcodeDef &O : P.Opcodes)
      if (!O.IsBuiltIn && !O.Symbol.empty())
        AnyCustomOp = true;
    if (AnyCustomOp) {
      OS << "//\n// Opcodes\n//\n";
      for (const OpcodeDef &O : P.Opcodes)
        if (!O.IsBuiltIn && !O.Symbol.empty())
          OS << "#define " << O.Symbol << " 0x" << utohexstr(O.Value, true)
             << "\n";
      OS << "\n";
    }

    if (!P.Tasks.empty()) {
      OS << "//\n// Tasks\n//\n";
      for (const TaskDef &T : P.Tasks) {
        if (!T.Symbol.empty())
          OS << "#define " << T.Symbol << " 0x" << utohexstr(T.Value, true)
             << "\n";
        if (T.HasEventGuid) {
          OS << "EXTERN_C __declspec(selectany) const GUID "
             << sanitizeCIdent(T.Name) << "Id = "
             << formatGuidCInit(T.EventGuid) << ";\n";
        }
      }
      OS << "\n";
    }

    if (!P.Keywords.empty()) {
      OS << "//\n// Keyword\n//\n";
      for (const KeywordDef &K : P.Keywords) {
        if (!K.Symbol.empty())
          OS << "#define " << K.Symbol << " 0x" << utohexstr(K.Mask, true)
             << "ULL\n";
      }
      OS << "\n";
    }

    // Event Descriptors
    OS << "//\n// Event Descriptors\n//\n";
    for (const EventDef &E : P.Events) {
      OS << "EXTERN_C __declspec(selectany) const EVENT_DESCRIPTOR " << E.Symbol
         << " = {0x" << utohexstr(E.Value, true) << ", 0x"
         << utohexstr(E.Version, true) << ", 0x"
         << utohexstr(E.ChannelVal, true) << ", 0x"
         << utohexstr(E.LevelVal, true) << ", 0x"
         << utohexstr(E.OpcodeVal, true) << ", 0x"
         << utohexstr(E.TaskVal, true) << ", 0x"
         << utohexstr(E.FullKeywords, true) << "ULL};\n";
      OS << "#define " << E.Symbol << "_value 0x" << utohexstr(E.Value, true)
         << "\n";
    }
    OS << "\n";

    OS << "#ifndef MCGEN_DISABLE_PROVIDER_CODE_GENERATION\n\n";

    size_t NumEv = P.Events.size();
    size_t EnableWords = NumEv > 0 ? ((NumEv - 1) / 32 + 1) : 1;
    OS << "EXTERN_C __declspec(selectany) DECLSPEC_CACHEALIGN ULONG " << SanProv
       << "EnableBits[" << EnableWords << "];\n";

    if (NumEv > 0) {
      OS << "EXTERN_C __declspec(selectany) const ULONGLONG " << SanProv
         << "Keywords[" << NumEv << "] = {";
      for (size_t I = 0; I < NumEv; ++I) {
        if (I > 0)
          OS << ", ";
        OS << "0x" << utohexstr(P.Events[I].FullKeywords, true) << "ULL";
      }
      OS << "};\n";

      OS << "EXTERN_C __declspec(selectany) const unsigned char " << SanProv
         << "Levels[" << NumEv << "] = {";
      for (size_t I = 0; I < NumEv; ++I) {
        if (I > 0)
          OS << ", ";
        OS << unsigned(P.Events[I].LevelVal);
      }
      OS << "};\n\n";

      OS << "EXTERN_C __declspec(selectany) MCGEN_TRACE_CONTEXT " << P.Symbol
         << "_Context = {0, (ULONG_PTR)" << P.Symbol
         << "_Traits, 0, 0, 0, 0, 0, 0, " << NumEv << ", " << SanProv
         << "EnableBits, " << SanProv << "Keywords, " << SanProv
         << "Levels};\n\n";
    } else {
      OS << "EXTERN_C __declspec(selectany) MCGEN_TRACE_CONTEXT " << P.Symbol
         << "_Context = {0, (ULONG_PTR)" << P.Symbol
         << "_Traits, 0, 0, 0, 0, 0, 0, 0, NULL, NULL, NULL};\n\n";
    }

    OS << "#define " << SanProv << "Handle (" << P.Symbol
       << "_Context.RegistrationHandle)\n\n"
       << "#define " << P.Symbol << "_EventWriteActivity " << (KM ? 1 : 0)
       << "\n\n"
       << "#ifndef EventRegister" << SanProv << "\n"
       << "#define EventRegister" << SanProv << "() McGenEventRegister(&"
       << P.Symbol << ", McGenControlCallbackV2, &" << P.Symbol << "_Context, &"
       << SanProv << "Handle)\n"
       << "#endif\n\n"
       << "#ifndef EventRegisterByGuid" << SanProv << "\n"
       << "#define EventRegisterByGuid" << SanProv
       << "(Guid) McGenEventRegister(&(Guid), McGenControlCallbackV2, &"
       << P.Symbol << "_Context, &" << SanProv << "Handle)\n"
       << "#endif\n\n"
       << "#ifndef EventUnregister" << SanProv << "\n"
       << "#define EventUnregister" << SanProv << "() McGenEventUnregister(&"
       << SanProv << "Handle)\n"
       << "#endif\n\n";

    // Caller-allocated context support
    OS << "#ifdef MCGEN_ENABLE_FORCONTEXT_CODE_GENERATION\n\n"
       << "typedef struct tagMcGenContext_" << SanProv << " {\n"
       << "    MCGEN_TRACE_CONTEXT Context;\n"
       << "    ULONG EnableBits[" << EnableWords << "];\n"
       << "} McGenContext_" << SanProv << ";\n\n"
       << "#define EventRegister" << SanProv << "_" << CtxSuffix
       << "(pContext) _mcgen_PASTE2(_mcgen_RegisterForContext_" << SanProv
       << "_, MCGEN_EVENTREGISTER)(&" << P.Symbol << ", pContext)\n"
       << "#define EventRegisterByGuid" << SanProv << "_" << CtxSuffix
       << "(Guid, pContext) _mcgen_PASTE2(_mcgen_RegisterForContext_" << SanProv
       << "_, MCGEN_EVENTREGISTER)(&(Guid), pContext)\n"
       << "#define EventUnregister" << SanProv << "_" << CtxSuffix
       << "(pContext) McGenEventUnregister(&(pContext)->Context.RegistrationHandle)\n"
       << "#define " << SanProv << "Handle_" << CtxSuffix
       << "(pContext) ((pContext)->Context.RegistrationHandle)\n\n"
       << "__inline\nULONG __stdcall\n"
       << "_mcgen_PASTE2(_mcgen_RegisterForContext_" << SanProv
       << "_, MCGEN_EVENTREGISTER)(\n"
       << "    _In_ LPCGUID pProviderId,\n"
       << "    _Out_ McGenContext_" << SanProv << "* pContext)\n"
       << "{\n"
       << "    RtlZeroMemory(pContext, sizeof(*pContext));\n"
       << "    pContext->Context.Logger = (ULONG_PTR)" << P.Symbol
       << "_Traits;\n"
       << "    pContext->Context.EnableBitsCount = " << NumEv << ";\n"
       << "    pContext->Context.EnableBitMask = pContext->EnableBits;\n";
    if (NumEv > 0) {
      OS << "    pContext->Context.EnableKeyWords = " << SanProv
         << "Keywords;\n"
         << "    pContext->Context.EnableLevel = " << SanProv << "Levels;\n";
    }
    OS << "    return McGenEventRegister(pProviderId, McGenControlCallbackV2, "
       << "&pContext->Context, &pContext->Context.RegistrationHandle);\n"
       << "}\n\n"
       << "FORCEINLINE\nMcGenContext_" << SanProv << "*\n"
       << "_mcgen_CheckContextType_" << SanProv << "(_In_ McGenContext_"
       << SanProv << "* pContext)\n{\n    return pContext;\n}\n\n"
       << "#endif // MCGEN_ENABLE_FORCONTEXT_CODE_GENERATION\n\n";

    // Per-event Enablement & EventWrite macros
    for (size_t EI = 0; EI < P.Events.size(); ++EI) {
      const EventDef &E = P.Events[EI];
      const TemplateDef *T =
          (E.TemplateIndex >= 0) ? &P.Templates[E.TemplateIndex] : nullptr;
      std::string BaseName = buildTemplateBaseName(T, KM, CO);
      if (!UniqueTemplates.count(BaseName)) {
        TemplateSignatureInfo Info;
        Info.FuncBaseName = BaseName;
        Info.ArgCountMacro = BaseName + "_ARGCOUNT";
        Info.CommentTid = T ? T->Tid : "(default)";
        Info.Template = T;
        UniqueTemplates[BaseName] = std::move(Info);
      }

      StringRef StrippedSym = E.Symbol;
      if (!Opts.RemovePrefix.empty())
        StrippedSym.consume_front(Opts.RemovePrefix);
      std::string WriteName = Prefix + StrippedSym.str();

      std::string ParamList;
      if (T) {
        for (size_t II = 0; II < T->Items.size(); ++II) {
          if (II > 0)
            ParamList += ", ";
          ParamList += sanitizeCIdent(T->Items[II].Name);
        }
      }

      auto joinArgs = [](ArrayRef<std::string> Parts) -> std::string {
        std::string R;
        for (const std::string &Part : Parts) {
          if (Part.empty())
            continue;
          if (!R.empty())
            R += ", ";
          R += Part;
        }
        return R;
      };

      OS << "//\n// Enablement check macro for event \"" << E.Symbol << "\"\n//\n"
         << "#define EventEnabled" << E.Symbol << "() _mcgen_EVENT_BIT_SET("
         << SanProv << "EnableBits, " << EI << ")\n"
         << "#define EventEnabled" << E.Symbol
         << "_ForContext(pContext) _mcgen_EVENT_BIT_SET(_mcgen_CheckContextType_"
         << SanProv << "(pContext)->EnableBits, " << EI << ")\n\n";

      std::string BaseCtxArg = "&" + P.Symbol + "_Context";
      std::string DescArg = "&" + E.Symbol;
      std::string TplMacro = "_mcgen_TEMPLATE_FOR_" + E.Symbol;

      std::string MacroParams =
          KM ? joinArgs({"Activity", ParamList}) : ParamList;
      std::string CallArgs =
          KM ? joinArgs({BaseCtxArg, DescArg, "Activity", ParamList})
             : joinArgs({BaseCtxArg, DescArg, ParamList});

      std::string AssumeCallArgs =
          KM ? joinArgs({BaseCtxArg, DescArg, "NULL", ParamList})
             : joinArgs({BaseCtxArg, DescArg, ParamList});

      std::string CtxMacroParams =
          KM ? joinArgs({"pContext", "Activity", ParamList})
             : joinArgs({"pContext", ParamList});
      std::string CtxCallArgs =
          KM ? joinArgs({"&(pContext)->Context", DescArg, "Activity", ParamList})
             : joinArgs({"&(pContext)->Context", DescArg, ParamList});

      std::string CtxAssumeMacroParams = joinArgs({"pContext", ParamList});
      std::string CtxAssumeCallArgs =
          KM ? joinArgs({"&_mcgen_CheckContextType_" + SanProv +
                             "(pContext)->Context",
                         DescArg, "NULL", ParamList})
             : joinArgs({"&_mcgen_CheckContextType_" + SanProv +
                             "(pContext)->Context",
                         DescArg, ParamList});

      OS << "//\n// Event write macros for event \"" << E.Symbol << "\"\n//\n"
         << "#define " << WriteName << "(" << MacroParams << ") \\\n"
         << "        (MCGEN_EVENT_ENABLED(" << E.Symbol << ") \\\n"
         << "        ? " << TplMacro << "(" << CallArgs << ") : 0)\n"
         << "#define " << WriteName << "_AssumeEnabled(" << ParamList << ") \\\n"
         << "        " << TplMacro << "(" << AssumeCallArgs << ")\n"
         << "#define " << WriteName << "_" << CtxSuffix << "(" << CtxMacroParams
         << ") \\\n"
         << "        (MCGEN_EVENT_ENABLED_FORCONTEXT(pContext, " << E.Symbol
         << ") \\\n"
         << "        ? " << TplMacro << "(" << CtxCallArgs << ") : 0)\n"
         << "#define " << WriteName << "_" << CtxSuffix << "AssumeEnabled("
         << CtxAssumeMacroParams << ") \\\n"
         << "        " << TplMacro << "(" << CtxAssumeCallArgs << ")\n\n"
         << "#define " << TplMacro << " _mcgen_PASTE2(" << BaseName
         << "_, MCGEN_EVENTWRITETRANSFER)\n\n";
    }

    OS << "#endif // MCGEN_DISABLE_PROVIDER_CODE_GENERATION\n\n";
  }

  // Emit deduplicated McTemplate inline functions
  OS << "#ifndef MCGEN_DISABLE_PROVIDER_CODE_GENERATION\n\n"
        "//\n// Template Functions\n//\n\n";

  for (const auto &[Name, Info] : UniqueTemplates) {
    const TemplateDef *T = Info.Template;
    size_t ArgCount = T ? T->Items.size() : 0;

    OS << "// Function for template \"" << Info.CommentTid << "\"\n"
       << "#ifndef " << Name << "_def\n"
       << "#define " << Name << "_def\n"
       << "ETW_INLINE\nULONG\n"
       << "_mcgen_PASTE2(" << Name << "_, MCGEN_EVENTWRITETRANSFER)(\n"
       << "    _In_ PMCGEN_TRACE_CONTEXT Context,\n"
       << "    _In_ PCEVENT_DESCRIPTOR Descriptor";
    if (KM)
      OS << ",\n    _In_opt_ LPCGUID Activity";

    if (T) {
      for (size_t I = 0; I < T->Items.size(); ++I) {
        const TemplateDataDef &D = T->Items[I];
        OS << ",\n    ";
        bool IsArr = D.HasFixedCount || D.HasVarCount;
        uint8_t IT = D.Type->InType;
        if (IsArr) {
          if (D.HasFixedCount)
            OS << "_In_reads_(" << D.CountVal << ") ";
          else
            OS << "_In_reads_(_Arg" << D.CountVal << ") ";
          OS << D.Type->ElemCType << "* _Arg" << I;
        } else if (IT == 14) { // win:Binary
          if (D.HasFixedLength)
            OS << "_In_reads_(" << D.LengthVal << ") ";
          else if (D.HasVarLength)
            OS << "_In_reads_(_Arg" << D.LengthVal << ") ";
          else
            OS << "_In_opt_ ";
          OS << "const unsigned char* _Arg" << I;
        } else if (IT == 1 || IT == 2 || IT == 16) {
          OS << "_In_opt_ " << D.Type->ScalarCType << " _Arg" << I;
        } else {
          OS << "_In_ " << D.Type->ScalarCType << " _Arg" << I;
        }
      }
    }

    OS << "\n    )\n{\n"
       << "#define " << Info.ArgCountMacro << " " << ArgCount << "\n";
    if (CO)
      OS << "    ULONG Error = 0;\n";
    OS << "    EVENT_DATA_DESCRIPTOR EventData[" << Info.ArgCountMacro
       << " + 1];\n\n";

    if (T) {
      for (size_t I = 0; I < T->Items.size(); ++I) {
        const TemplateDataDef &D = T->Items[I];
        std::string Arg = "_Arg" + utostr(I);
        uint8_t IT = D.Type->InType;
        bool IsArr = D.HasFixedCount || D.HasVarCount;

        OS << "    EventDataDescCreate(&EventData[" << (I + 1) << "], ";
        if (IsArr) {
          std::string CntExpr = D.HasFixedCount
                                    ? utostr(D.CountVal)
                                    : ("_Arg" + utostr(D.CountVal));
          OS << Arg << ", (ULONG)(sizeof(" << D.Type->ElemCType << ") * "
             << CntExpr << "));\n";
        } else if (IT == 1) { // UnicodeString
          if (D.HasFixedLength) {
            OS << Arg << ", (ULONG)(sizeof(WCHAR) * " << D.LengthVal << "));\n";
          } else if (D.HasVarLength) {
            OS << Arg << ", (ULONG)(sizeof(WCHAR) * _Arg" << D.LengthVal
               << "));\n";
          } else {
            OS << "(" << Arg << " != NULL) ? " << Arg << " : L\"NULL\", ("
               << Arg << " != NULL) ? (ULONG)((wcslen(" << Arg
               << ") + 1) * sizeof(WCHAR)) : (ULONG)sizeof(L\"NULL\"));\n";
          }
        } else if (IT == 2) { // AnsiString
          if (D.HasFixedLength) {
            OS << Arg << ", (ULONG)(sizeof(char) * " << D.LengthVal << "));\n";
          } else if (D.HasVarLength) {
            OS << Arg << ", (ULONG)(sizeof(char) * _Arg" << D.LengthVal
               << "));\n";
          } else {
            OS << "(" << Arg << " != NULL) ? " << Arg << " : \"NULL\", (" << Arg
               << " != NULL) ? (ULONG)((strlen(" << Arg
               << ") + 1) * sizeof(char)) : (ULONG)sizeof(\"NULL\"));\n";
          }
        } else if (IT == 14) { // Binary
          std::string LenExpr = D.HasFixedLength
                                    ? utostr(D.LengthVal)
                                    : (D.HasVarLength
                                           ? ("_Arg" + utostr(D.LengthVal))
                                           : "0");
          OS << Arg << ", (ULONG)(sizeof(char) * " << LenExpr << "));\n";
        } else if (IT == 15) { // GUID
          OS << Arg << ", sizeof(GUID));\n";
        } else if (IT == 17) { // FILETIME
          OS << Arg << ", sizeof(FILETIME));\n";
        } else if (IT == 18) { // SYSTEMTIME
          OS << Arg << ", sizeof(SYSTEMTIME));\n";
        } else if (IT == 19) { // SID
          OS << "(" << Arg << " != NULL) ? (const void*)" << Arg
             << " : (const void*)\"\\0\\0\\0\\0\\0\\0\\0\", (" << Arg
             << " != NULL) ? (ULONG)(8u + " << Arg
             << "->SubAuthorityCount * 4u) : 8u);\n";
        } else {
          OS << "&" << Arg << ", sizeof(" << D.Type->ScalarCType << "));\n";
        }
      }
      OS << "\n";
    }

    StringRef ActArg = KM ? "Activity" : "NULL";
    if (CO) {
      OS << "    Error = McGenEventWrite(Context, Descriptor, " << ActArg
         << ", " << Info.ArgCountMacro << " + 1, EventData);\n\n"
         << "#ifdef MCGEN_CALLOUT\n"
         << "    MCGEN_CALLOUT(Context->RegistrationHandle, Descriptor, ";
      if (ArgCount > 0)
        OS << Info.ArgCountMacro << ", &EventData[1]);\n";
      else
        OS << "0, NULL);\n";
      OS << "#endif // MCGEN_CALLOUT\n\n"
         << "    return Error;\n";
    } else {
      OS << "    return McGenEventWrite(Context, Descriptor, " << ActArg
         << ", " << Info.ArgCountMacro << " + 1, EventData);\n";
    }
    OS << "}\n#endif // " << Name << "_def\n\n";
  }

  OS << "#endif // MCGEN_DISABLE_PROVIDER_CODE_GENERATION\n\n"
        "#if defined(__cplusplus)\n"
        "}\n"
        "#endif\n\n";

  // Emit #define MSG_<id> macros sorted by message ID
  auto SortedDefs = Model.HeaderMessageDefines;
  std::stable_sort(SortedDefs.begin(), SortedDefs.end(),
                   [](const auto &A, const auto &B) {
                     return A.second < B.second;
                   });
  for (const auto &[StrId, MsgId] : SortedDefs) {
    std::string MacroName = "MSG_" + sanitizeCIdent(StrId);
    OS << "#define "
       << left_justify(MacroName, std::max<size_t>(36, MacroName.size() + 1))
       << " 0x" << utohexstr(MsgId, /*LowerCase=*/false, 8) << "L\n";
  }

  OS.flush();
  return Header;
}

} // namespace

//===----------------------------------------------------------------------===//
// Public Entry Points
//===----------------------------------------------------------------------===//

bool llvm::msmc::isManifestInput(StringRef InputPath, StringRef RawBytes) {
  if (sys::path::extension(InputPath).equals_insensitive(".man"))
    return true;

  std::string Decoded = decodeManifestToUTF8(RawBytes, /*ForceUTF16LE=*/false);
  StringRef Trimmed = StringRef(Decoded).ltrim(" \t\r\n");
  return Trimmed.starts_with("<");
}

int llvm::msmc::compileManifests(const ManifestOptions &Opts) {
  if (Opts.InputFiles.empty())
    failManifest("no input manifest file specified");

  ManifestModel Model;
  for (const std::string &InputPath : Opts.InputFiles) {
    auto BufOrErr = MemoryBuffer::getFile(InputPath, /*IsText=*/false);
    if (!BufOrErr)
      failManifest(InputPath + ": " + BufOrErr.getError().message());
    std::string UTF8 =
        decodeManifestToUTF8((*BufOrErr)->getBuffer(), Opts.UnicodeInput);
    XmlParser Parser(InputPath, UTF8);
    XmlNode Root = Parser.parseDocument();
    parseManifestIntoModel(InputPath, Root, Model);
    if (Opts.Verbose)
      outs() << "MC: Compiling " << InputPath << '\n';
  }

  SmallString<128> DefaultBase(sys::path::stem(Opts.InputFiles.front()));
  StringRef Basename =
      Opts.Basename.empty() ? StringRef(DefaultBase) : StringRef(Opts.Basename);

  // 1. Emit <Basename>TEMP.BIN
  std::vector<uint8_t> TempBin = emitWevtTemplateBin(Model);
  std::string TempBinName = (Basename + "TEMP.BIN").str();
  SmallString<256> TempBinPath(Opts.ResourceDir);
  sys::path::append(TempBinPath, TempBinName);
  writeBinaryFile(TempBinPath, TempBin);

  // 2. Emit per-culture MSG*.bin files and <Basename>.rc
  std::string RC;
  raw_string_ostream RCStream(RC);
  unsigned BinIndex = 1;
  DenseSet<uint16_t> EmittedLangIds;
  for (const CultureTable &CT : Model.Cultures) {
    if (CT.Messages.empty())
      continue;
    if (!EmittedLangIds.insert(CT.LangId).second) {
      reportWarning("duplicate language ID 0x" +
                    utohexstr(CT.LangId, /*LowerCase=*/true, 4) +
                    " for culture '" + CT.Culture +
                    "'; skipping duplicate resource table");
      continue;
    }
    std::vector<uint8_t> MsgBin =
        buildMessageTableBin(CT.Messages, Opts.NullTerminate);
    SmallString<32> Suffix;
    raw_svector_ostream SuffixOS(Suffix);
    SuffixOS << "MSG";
    std::string Num = utostr(BinIndex++);
    if (Num.size() < 5)
      SuffixOS << std::string(5 - Num.size(), '0');
    SuffixOS << Num;

    std::string BinName = Opts.IncludeBasenameInBin
                              ? (Basename + "_" + Suffix + ".bin").str()
                              : (Suffix + ".bin").str();
    SmallString<256> BinPath(Opts.ResourceDir);
    sys::path::append(BinPath, BinName);
    writeBinaryFile(BinPath, MsgBin);

    uint32_t Primary = CT.LangId & 0x3FFu;
    uint32_t Sub = CT.LangId >> 10;
    RCStream << "LANGUAGE 0x" << utohexstr(Primary, /*LowerCase=*/true)
             << ",0x" << utohexstr(Sub, /*LowerCase=*/true) << "\n1 11 \""
             << escapeRCString(BinName) << "\"\n";
  }
  RCStream << "1 WEVT_TEMPLATE \"" << escapeRCString(TempBinName) << "\"\n";
  RCStream.flush();

  SmallString<256> RCPath(Opts.ResourceDir);
  sys::path::append(RCPath, Basename + ".rc");
  StringRef RCEncoding = StringRef(Opts.Encoding).equals_insensitive("utf-8")
                             ? StringRef("utf-16")
                             : StringRef(Opts.Encoding);
  writeTextFile(RCPath, withCRLF(RC), RCEncoding);

  // 3. Emit <Basename>.<ext> C/C++ header
  StringRef Ext = Opts.HeaderExtension;
  Ext.consume_front(".");
  SmallString<256> HeaderPath(Opts.HeaderDir);
  if (Ext.empty())
    sys::path::append(HeaderPath, Basename);
  else
    sys::path::append(HeaderPath, Basename + "." + Ext);
  std::string HeaderText = emitHeader(Model, Opts);
  writeTextFile(HeaderPath, withCRLF(HeaderText), Opts.Encoding);

  return 0;
}
