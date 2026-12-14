//===-- llvm-ms-mc.cpp - Microsoft-compatible Message Compiler -*- C++ -*-===//
//
// Part of the LLVM Project, under the Apache License v2.0 with LLVM Exceptions.
// See https://llvm.org/LICENSE.txt for license information.
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
//
//===----------------------------------------------------------------------===//

#include "llvm/ADT/DenseMap.h"
#include "llvm/ADT/STLExtras.h"
#include "llvm/ADT/SmallString.h"
#include "llvm/ADT/SmallVector.h"
#include "llvm/ADT/StringExtras.h"
#include "llvm/ADT/StringMap.h"
#include "llvm/Option/Arg.h"
#include "llvm/Option/ArgList.h"
#include "llvm/Option/Option.h"
#include "llvm/Support/ConvertUTF.h"
#include "llvm/Support/Driver.h"
#include "llvm/Support/Endian.h"
#include "llvm/Support/FileSystem.h"
#include "llvm/Support/MathExtras.h"
#include "llvm/Support/MemoryBuffer.h"
#include "llvm/Support/Path.h"
#include "llvm/Support/WithColor.h"
#include "llvm/Support/raw_ostream.h"

#ifdef _WIN32
#include "llvm/Support/Windows/WindowsSupport.h"
#endif

#include <algorithm>
#include <climits>
#include <map>
#include <optional>
#include <set>
#include <string>
#include <system_error>
#include <utility>
#include <vector>

using namespace llvm;
using namespace llvm::opt;

namespace {

enum ID {
  OPT_INVALID = 0,
#define OPTION(...) LLVM_MAKE_OPT_ID(__VA_ARGS__),
#include "Opts.inc"
#undef OPTION
};

#define OPTTABLE_CODE
#include "Opts.inc"

class MsMcOptTable : public opt::OptTable {
public:
  MsMcOptTable() : OptTable(optionTables(), /*IgnoreCase=*/false) {}
};

enum class OutputFormat {
  Ansi,
  Unicode,
  Utf8,
};

struct NamedValue {
  std::string Name;
  uint32_t Value;
  std::string Symbol;
};

struct LanguageInfo {
  std::string Name;
  uint32_t Id;
  std::string Suffix;
  uint32_t CodePage = 0;
};

struct MessageText {
  LanguageInfo Language;
  std::string Text;
  size_t LineNumber = 0;
  bool Synthesized = false;
};

struct MessageCodeSpec {
  bool IsRelative = false;
  uint32_t Value = 0;
};

struct Message {
  size_t LineNumber = 0;
  MessageCodeSpec CodeSpec;
  uint32_t Code = 0;
  uint32_t Severity = 0;
  uint32_t Facility = 0;
  uint32_t OutputBase = 16;
  std::string Typedef;
  std::string Symbol;
  std::vector<MessageText> Texts;
  std::vector<std::string> HeaderComments;
};

struct Block {
  uint32_t LowId;
  uint32_t HighId;
  SmallVector<char, 0> Entries;
};

[[noreturn]] static void reportError(const Twine &Message) {
  WithColor::error(errs(), "llvm-ms-mc") << Message << '\n';
  exit(1);
}

static void reportWarning(const Twine &Message) {
  WithColor::warning(errs(), "llvm-ms-mc") << Message << '\n';
}

static void append16(SmallVectorImpl<char> &Output, uint16_t Value) {
  char Bytes[2];
  support::endian::write16le(Bytes, Value);
  Output.append(Bytes, Bytes + sizeof(Bytes));
}

static void append32(SmallVectorImpl<char> &Output, uint32_t Value) {
  char Bytes[4];
  support::endian::write32le(Bytes, Value);
  Output.append(Bytes, Bytes + sizeof(Bytes));
}

static UTF16 cp1252ToUnicode(uint8_t C) {
  static constexpr UTF16 Map80[] = {
      0x20ac, 0x0081, 0x201a, 0x0192, 0x201e, 0x2026, 0x2020, 0x2021,
      0x02c6, 0x2030, 0x0160, 0x2039, 0x0152, 0x008d, 0x017d, 0x008f,
      0x0090, 0x2018, 0x2019, 0x201c, 0x201d, 0x2022, 0x2013, 0x2014,
      0x02dc, 0x2122, 0x0161, 0x203a, 0x0153, 0x009d, 0x017e, 0x0178,
  };
  if (C >= 0x80 && C <= 0x9f)
    return Map80[C - 0x80];
  return C;
}

static uint8_t unicodeToCp1252(UTF16 C) {
  if (C <= 0x7f || (C >= 0xa0 && C <= 0xff))
    return static_cast<uint8_t>(C);
  for (uint16_t Byte = 0x80; Byte <= 0x9f; ++Byte)
    if (cp1252ToUnicode(static_cast<uint8_t>(Byte)) == C)
      return static_cast<uint8_t>(Byte);
  switch (C) {
  case 0x0102:
    return 'A';
  case 0x0103:
    return 'a';
  case 0x0106:
    return 'C';
  case 0x0107:
    return 'c';
  case 0x0118:
    return 'E';
  case 0x0119:
    return 'e';
  case 0x0141:
    return 'L';
  case 0x0142:
    return 'l';
  case 0x0143:
    return 'N';
  case 0x0144:
    return 'n';
  case 0x015a:
    return 'S';
  case 0x015b:
    return 's';
  case 0x017b:
    return 'Z';
  case 0x017c:
    return 'z';
  case 0x03b1:
    return 'a';
  case 0x03b2:
    return 0xdf;
  case 0x221e:
    return '8';
  default:
    return '?';
  }
}

static uint8_t unicodeToCp1251(UTF16 C) {
  static constexpr UTF16 Map80BF[64] = {
      0x0402, 0x0403, 0x201a, 0x0453, 0x201e, 0x2026, 0x2020, 0x2021,
      0x20ac, 0x2030, 0x0409, 0x2039, 0x040a, 0x040c, 0x040b, 0x040f,
      0x0452, 0x2018, 0x2019, 0x201c, 0x201d, 0x2022, 0x2013, 0x2014,
      0x0000, 0x2122, 0x0459, 0x203a, 0x045a, 0x045c, 0x045b, 0x045f,
      0x00a0, 0x040e, 0x045e, 0x0408, 0x00a4, 0x0490, 0x00a6, 0x00a7,
      0x0401, 0x00a9, 0x0404, 0x00ab, 0x00ac, 0x00ad, 0x00ae, 0x0407,
      0x00b0, 0x00b1, 0x0406, 0x0456, 0x0491, 0x00b5, 0x00b6, 0x00b7,
      0x0451, 0x2116, 0x0454, 0x00bb, 0x0458, 0x0405, 0x0455, 0x0457,
  };
  if (C <= 0x7f)
    return static_cast<uint8_t>(C);
  if (C >= 0x0410 && C <= 0x044f)
    return static_cast<uint8_t>(0xc0 + (C - 0x0410));
  for (size_t I = 0; I < std::size(Map80BF); ++I)
    if (Map80BF[I] != 0 && Map80BF[I] == C)
      return static_cast<uint8_t>(0x80 + I);
  return '?';
}

static std::string encodePortableCodePage(ArrayRef<UTF16> UTF16Text,
                                          uint32_t CodePage) {
  std::string Output;
  Output.reserve(UTF16Text.size());
  for (size_t I = 0, E = UTF16Text.size(); I < E; ++I) {
    UTF16 C = UTF16Text[I];
    if (C >= 0xd800 && C <= 0xdbff && I + 1 < E && UTF16Text[I + 1] >= 0xdc00 &&
        UTF16Text[I + 1] <= 0xdfff) {
      ++I;
      Output.push_back('?');
      continue;
    }
    if (CodePage == 1251) {
      Output.push_back(static_cast<char>(unicodeToCp1251(C)));
    } else if (CodePage == 932) {
      if (C <= 0x7f) {
        Output.push_back(static_cast<char>(C));
      } else if (C >= 0xff61 && C <= 0xff9f) {
        Output.push_back(static_cast<char>(0xa1 + (C - 0xff61)));
      } else if (C >= 0x3041 && C <= 0x3093) {
        Output.push_back(static_cast<char>(0x82));
        Output.push_back(static_cast<char>(0x9f + (C - 0x3041)));
      } else if (C >= 0x30a1 && C <= 0x30f6) {
        uint8_t Trail = static_cast<uint8_t>(0x40 + (C - 0x30a1));
        if (Trail >= 0x7f)
          ++Trail;
        Output.push_back(static_cast<char>(0x83));
        Output.push_back(static_cast<char>(Trail));
      } else {
        Output.push_back('?');
      }
    } else {
      Output.push_back(static_cast<char>(unicodeToCp1252(C)));
    }
  }
  return Output;
}

static std::string encodeAnsi(StringRef Input, uint32_t CodePage = 0) {
  if (Input.empty())
    return "";
  if (CodePage == 65001)
    return Input.str();

  SmallVector<UTF16, 0> UTF16Text;
  if (!convertUTF8ToUTF16String(Input, UTF16Text))
    reportError("unable to encode generated text");

#ifdef _WIN32
  if (UTF16Text.size() <= static_cast<size_t>(INT_MAX)) {
    UINT WinCP = CodePage == 0 ? CP_ACP : static_cast<UINT>(CodePage);
    int Needed = ::WideCharToMultiByte(
        WinCP, 0, reinterpret_cast<const wchar_t *>(UTF16Text.data()),
        static_cast<int>(UTF16Text.size()), nullptr, 0, nullptr, nullptr);
    if (Needed > 0) {
      std::string Output(static_cast<size_t>(Needed), '\0');
      int Written = ::WideCharToMultiByte(
          WinCP, 0, reinterpret_cast<const wchar_t *>(UTF16Text.data()),
          static_cast<int>(UTF16Text.size()), Output.data(), Needed, nullptr,
          nullptr);
      if (Written == Needed)
        return Output;
    }
  }
#endif

  return encodePortableCodePage(UTF16Text, CodePage);
}

static void writeFile(StringRef Path, StringRef Contents) {
  std::error_code EC;
  raw_fd_ostream OS(Path, EC, sys::fs::OF_None);
  if (EC)
    reportError(Path + ": " + EC.message());
  OS.write(Contents.data(), Contents.size());
  OS.flush();
  if (OS.has_error()) {
    std::error_code WriteEC = OS.error();
    OS.clear_error();
    reportError(Path + ": " + WriteEC.message());
  }
}

static void writeTextFile(StringRef Path, StringRef Contents,
                          StringRef Encoding) {
  std::string Output;
  if (Encoding.equals_insensitive("utf-8")) {
    Output = "\xef\xbb\xbf";
    Output += Contents;
  } else if (Encoding.equals_insensitive("utf-16")) {
    SmallVector<UTF16, 0> UTF16Text;
    if (!convertUTF8ToUTF16String(Contents, UTF16Text))
      reportError("unable to encode generated text");
    SmallVector<char, 0> Bytes;
    append16(Bytes, UNI_UTF16_BYTE_ORDER_MARK_NATIVE);
    for (UTF16 C : UTF16Text)
      append16(Bytes, C);
    Output.assign(Bytes.begin(), Bytes.end());
  } else if (Encoding.equals_insensitive("ansi")) {
    Output = encodeAnsi(Contents);
  } else {
    reportError("unsupported output code page '" + Encoding + "'");
  }
  writeFile(Path, Output);
}

static std::string withCRLF(StringRef Input) {
  std::string Output;
  Output.reserve(Input.size() + Input.count('\n'));
  for (size_t I = 0, E = Input.size(); I < E; ++I) {
    if (Input[I] == '\n' && (I == 0 || Input[I - 1] != '\r'))
      Output.push_back('\r');
    Output.push_back(Input[I]);
  }
  return Output;
}

static std::string escapeRCString(StringRef Input) {
  std::string Output;
  Output.reserve(Input.size());
  for (char C : Input) {
    if (C == '"')
      Output += "\"\"";
    else if (C == '\\')
      Output += "\\\\";
    else
      Output.push_back(C);
  }
  return Output;
}

static void validateBinSuffix(StringRef Suffix, size_t LineNumber) {
  if (Suffix.empty() || Suffix == "." || Suffix == ".." ||
      Suffix.contains(".."))
    reportError("line " + Twine(LineNumber) +
                ": invalid binary filename suffix '" + Suffix + "'");
  for (unsigned char C : Suffix) {
    if (C < 0x20 || C == '/' || C == '\\' || C == ':' || C == '"')
      reportError("line " + Twine(LineNumber) +
                  ": invalid binary filename suffix '" + Suffix + "'");
  }
}

static SmallVector<StringRef, 32> tokenizeDefinitionList(StringRef List) {
  SmallVector<StringRef, 32> Tokens;
  size_t I = 0, E = List.size();
  while (I < E) {
    while (I < E && isSpace(List[I]))
      ++I;
    if (I >= E)
      break;
    if (List[I] == '=' || List[I] == ':') {
      Tokens.push_back(List.substr(I, 1));
      ++I;
    } else {
      size_t Start = I;
      while (I < E && !isSpace(List[I]) && List[I] != '=' && List[I] != ':')
        ++I;
      Tokens.push_back(List.substr(Start, I - Start));
    }
  }
  return Tokens;
}

static StringRef stripInlineComment(StringRef Value) {
  size_t Semi = Value.find(';');
  if (Semi != StringRef::npos)
    Value = Value.take_front(Semi);
  return Value.trim();
}

struct DirectivePair {
  StringRef Key;
  StringRef Value;
};

/// Split a header/directive line (with inline ';' comments already stripped)
/// into one or more Key=Value pairs, matching mc.exe's support for
/// multi-attribute header lines such as:
///   MessageId=0x0001 Facility=Serial Severity=Informational SymbolicName=FOO
static SmallVector<DirectivePair, 4> tokenizeDirectiveLine(StringRef Line) {
  SmallVector<DirectivePair, 4> Pairs;
  SmallVector<std::pair<size_t, size_t>, 4> KeyRanges; // [KeyStart, EqPos]
  size_t PrevEqEnd = 0;
  for (size_t Pos = 0; Pos < Line.size(); ++Pos) {
    if (Line[Pos] != '=')
      continue;
    size_t KeyEnd = Pos;
    while (KeyEnd > PrevEqEnd && isSpace(Line[KeyEnd - 1]))
      --KeyEnd;
    size_t KeyStart = KeyEnd;
    while (KeyStart > PrevEqEnd && !isSpace(Line[KeyStart - 1]))
      --KeyStart;
    if (KeyStart == KeyEnd)
      continue;
    KeyRanges.push_back({KeyStart, Pos});
    PrevEqEnd = Pos + 1;
  }
  for (size_t I = 0; I < KeyRanges.size(); ++I) {
    size_t KeyStart = (I == 0 && KeyRanges[I].first != 0) ? 0
                                                          : KeyRanges[I].first;
    size_t EqPos = KeyRanges[I].second;
    StringRef Key = Line.slice(KeyStart, EqPos).trim();
    size_t ValStart = EqPos + 1;
    size_t ValEnd =
        (I + 1 < KeyRanges.size()) ? KeyRanges[I + 1].first : Line.size();
    StringRef Value = Line.slice(ValStart, ValEnd).trim();
    Pairs.push_back({Key, Value});
  }
  return Pairs;
}

static bool tryParseMcNumber(StringRef Value, uint32_t &Out) {
  Value = Value.trim();
  if (Value.empty())
    return false;
  unsigned Radix = 10;
  if (Value.consume_front_insensitive("0x")) {
    Radix = 16;
    if (Value.empty())
      return false;
  }
  uint64_t Result = 0;
  if (Value.getAsInteger(Radix, Result) || Result > UINT32_MAX)
    return false;
  Out = static_cast<uint32_t>(Result);
  return true;
}

static size_t measureMcMessageLength(StringRef Text) {
  SmallVector<StringRef, 8> TextLines;
  Text.split(TextLines, "\r\n", /*MaxSplit=*/-1, /*KeepEmpty=*/true);
  if (!TextLines.empty() && TextLines.back().empty())
    TextLines.pop_back();
  size_t Total = 0;
  SmallVector<UTF16, 64> UTF16Line;
  for (StringRef Line : TextLines) {
    UTF16Line.clear();
    if (!convertUTF8ToUTF16String(Line, UTF16Line))
      reportError("unable to encode message text");
    Total += UTF16Line.size() + 1;
  }
  return Total;
}

class MessageCompiler {
  bool Customer;
  bool Decimal;
  bool NullTerminate;
  bool Ole2;
  OutputFormat OutFormat;
  std::optional<uint32_t> MaxLength;
  std::string Typedef;
  uint32_t OutputBase;
  std::vector<NamedValue> FacilityDefinitions;
  std::vector<NamedValue> SeverityDefinitions;
  StringMap<uint32_t> Facilities;
  StringMap<uint32_t> Severities;
  StringMap<LanguageInfo> Languages;
  std::vector<LanguageInfo> LanguageOrder;
  std::vector<std::string> HeaderComments;
  std::vector<Message> Messages;
  std::set<uint32_t> SeenMessageIds;
  DenseMap<uint32_t, uint32_t> LastCodeByFacility;
  uint32_t LastSeverity = 0;
  uint32_t LastFacility = 0;

  uint32_t parseNumber(StringRef Value, size_t LineNumber) const {
    uint32_t Result = 0;
    if (!tryParseMcNumber(Value, Result))
      reportError("line " + Twine(LineNumber) + ": invalid integer '" + Value +
                  "'");
    return Result;
  }

  MessageCodeSpec parseMessageCode(StringRef Value, size_t LineNumber) const {
    Value = Value.trim();
    if (Value.empty())
      return {/*IsRelative=*/true, /*Value=*/1};
    if (Value.consume_front("+")) {
      uint32_t Delta = parseNumber(Value.trim(), LineNumber);
      return {/*IsRelative=*/true, Delta};
    }
    uint32_t Code = parseNumber(Value, LineNumber);
    if (Code > 0xffff)
      reportError("line " + Twine(LineNumber) + ": message ID " + Twine(Code) +
                  " out of range (0..0xffff)");
    return {/*IsRelative=*/false, Code};
  }

  uint32_t resolveValue(StringRef Name, const StringMap<uint32_t> &Values,
                        size_t LineNumber) const {
    auto It = Values.find(Name.lower());
    if (It != Values.end())
      return It->second;
    uint32_t Result = 0;
    if (tryParseMcNumber(Name, Result))
      return Result;
    reportError("line " + Twine(LineNumber) + ": unknown name '" + Name + "'");
  }

  std::string collectDefinitionList(ArrayRef<StringRef> Lines, size_t &Index,
                                    StringRef Line) const {
    size_t Open = Line.find('(');
    if (Open == StringRef::npos)
      reportError("line " + Twine(Index + 1) + ": expected '('");

    std::string Result;
    StringRef Rest = Line.drop_front(Open + 1);
    while (true) {
      size_t Comment = Rest.find(';');
      if (Comment != StringRef::npos)
        Rest = Rest.take_front(Comment);
      size_t Close = Rest.find(')');
      StringRef Part = Close == StringRef::npos ? Rest : Rest.take_front(Close);
      Result += Part.str();
      Result.push_back(' ');
      if (Close != StringRef::npos)
        return Result;
      if (++Index >= Lines.size())
        reportError("unterminated name list");
      Rest = Lines[Index].trim();
    }
  }

  void parseNamedValues(ArrayRef<StringRef> Lines, size_t &Index,
                        StringRef Line, StringMap<uint32_t> &Values,
                        std::vector<NamedValue> &Definitions,
                        uint32_t MaxValue, StringRef KindName) {
    std::string List = collectDefinitionList(Lines, Index, Line);
    SmallVector<StringRef, 32> Tokens = tokenizeDefinitionList(List);
    size_t I = 0;
    while (I < Tokens.size()) {
      StringRef Name = Tokens[I++];
      if (Name == "=" || Name == ":" || I >= Tokens.size() || Tokens[I] != "=")
        reportError("line " + Twine(Index + 1) +
                    ": expected a name definition");
      ++I; // consume '='
      if (I >= Tokens.size() || Tokens[I] == "=" || Tokens[I] == ":")
        reportError("line " + Twine(Index + 1) +
                    ": expected a numeric value for '" + Name + "'");
      uint32_t Value = parseNumber(Tokens[I++], Index + 1);
      if (Value > MaxValue)
        reportError("line " + Twine(Index + 1) + ": " + KindName + " value " +
                    Twine(Value) + " out of range (0..0x" +
                    utohexstr(MaxValue, true) + ")");
      StringRef Symbol;
      if (I < Tokens.size() && Tokens[I] == ":") {
        ++I;
        if (I >= Tokens.size() || Tokens[I] == "=" || Tokens[I] == ":")
          reportError("line " + Twine(Index + 1) +
                      ": expected symbol name after ':'");
        Symbol = Tokens[I++];
      }
      Values[Name.lower()] = Value;
      NamedValue Entry{Name.str(), Value, Symbol.str()};
      auto It = llvm::find_if(Definitions, [&](const NamedValue &Existing) {
        return StringRef(Existing.Name).equals_insensitive(Name);
      });
      if (It != Definitions.end()) {
        reportWarning("line " + Twine(Index + 1) + ": redefining value of '" +
                      Name + "'");
        *It = std::move(Entry);
      } else {
        Definitions.push_back(std::move(Entry));
      }
    }
  }

  void parseLanguages(ArrayRef<StringRef> Lines, size_t &Index,
                      StringRef Line) {
    std::string List = collectDefinitionList(Lines, Index, Line);
    SmallVector<StringRef, 32> Tokens = tokenizeDefinitionList(List);
    size_t I = 0;
    while (I < Tokens.size()) {
      StringRef Name = Tokens[I++];
      if (Name == "=" || Name == ":" || I >= Tokens.size() || Tokens[I] != "=")
        reportError("line " + Twine(Index + 1) +
                    ": invalid language definition");
      ++I; // consume '='
      if (I >= Tokens.size() || Tokens[I] == "=" || Tokens[I] == ":")
        reportError("line " + Twine(Index + 1) +
                    ": invalid language definition");
      uint32_t Id = parseNumber(Tokens[I++], Index + 1);
      if (Id > 0xffff)
        reportError("line " + Twine(Index + 1) + ": language ID " + Twine(Id) +
                    " out of range (0..0xffff)");
      if (I >= Tokens.size() || Tokens[I] != ":")
        reportError("line " + Twine(Index + 1) +
                    ": invalid language definition");
      ++I; // consume ':'
      if (I >= Tokens.size() || Tokens[I] == "=" || Tokens[I] == ":")
        reportError("line " + Twine(Index + 1) +
                    ": invalid language definition");
      StringRef Suffix = Tokens[I++];
      validateBinSuffix(Suffix, Index + 1);
      // Optional ':codepage' suffix (e.g. Japanese=0x411:MSG00411:932).
      uint32_t CodePage = 0;
      if (I < Tokens.size() && Tokens[I] == ":") {
        ++I;
        if (I >= Tokens.size() || Tokens[I] == "=" || Tokens[I] == ":")
          reportError("line " + Twine(Index + 1) +
                      ": expected code page after ':' in language definition");
        CodePage = parseNumber(Tokens[I++], Index + 1);
        if (CodePage > 0xffff)
          reportError("line " + Twine(Index + 1) + ": invalid code page " +
                      Twine(CodePage));
      }

      LanguageInfo Language{Name.str(), Id, Suffix.str(), CodePage};
      std::string Key = Name.lower();
      auto It = Languages.find(Key);
      if (It != Languages.end()) {
        It->second = Language;
        for (LanguageInfo &Existing : LanguageOrder) {
          if (StringRef(Existing.Name).equals_insensitive(Name)) {
            Existing = Language;
            break;
          }
        }
      } else {
        Languages[Key] = Language;
        LanguageOrder.push_back(std::move(Language));
      }
    }
  }

  uint32_t messageId(const Message &M) const {
    return (M.Code & 0xffff) | ((M.Facility & 0xfff) << 16) |
           ((M.Severity & 3) << 30) | (Customer ? 0x20000000 : 0);
  }

  void finalizeMessage(Message &&M) {
    if (M.Texts.empty())
      reportError("line " + Twine(M.LineNumber) +
                  ": message has no language text");
    uint32_t &FacLastCode = LastCodeByFacility[M.Facility];
    if (M.CodeSpec.IsRelative) {
      if (uint64_t(FacLastCode) + M.CodeSpec.Value > 0xffff)
        reportError("line " + Twine(M.LineNumber) +
                    ": message ID overflows 16-bit range");
      M.Code = FacLastCode + M.CodeSpec.Value;
    } else {
      M.Code = M.CodeSpec.Value;
    }
    FacLastCode = M.Code;

    uint32_t Id = messageId(M);
    if (!SeenMessageIds.insert(Id).second)
      reportError("line " + Twine(M.LineNumber) + ": duplicate message ID 0x" +
                  utohexstr(Id, false, 8));

    for (MessageText &MT : M.Texts) {
      if (MT.Synthesized) {
        if (M.Symbol.empty())
          MT.Text = "No symbolic name defined for0x" +
                    utohexstr(Id, false, 8) + "L\r\n";
        else
          MT.Text = M.Symbol + "\r\n";
      }
      if (MaxLength) {
        size_t CharLen = measureMcMessageLength(MT.Text);
        if (CharLen > *MaxLength)
          reportWarning("line " + Twine(MT.LineNumber) +
                        ": message text length (" + Twine(CharLen) +
                        ") exceeds maximum length (" + Twine(*MaxLength) + ")");
      }
    }
    Messages.push_back(std::move(M));
  }

  SmallVector<char, 0> encodeEntry(StringRef Text, uint32_t CodePage) const {
    if (NullTerminate)
      Text.consume_back("\r\n");

    SmallVector<char, 0> EncodedText;
    uint16_t Flags = 0;
    size_t TerminatorSize = 1;
    switch (OutFormat) {
    case OutputFormat::Unicode: {
      Flags = 1;
      TerminatorSize = 2;
      SmallVector<UTF16, 0> UTF16Text;
      if (!convertUTF8ToUTF16String(Text, UTF16Text))
        reportError("unable to encode message text");
      for (UTF16 C : UTF16Text)
        append16(EncodedText, C);
      break;
    }
    case OutputFormat::Utf8:
      Flags = 2;
      TerminatorSize = 1;
      EncodedText.append(Text.begin(), Text.end());
      break;
    case OutputFormat::Ansi: {
      Flags = 0;
      TerminatorSize = 1;
      std::string Ansi = encodeAnsi(Text, CodePage);
      EncodedText.append(Ansi.begin(), Ansi.end());
      break;
    }
    }

    size_t Length = alignTo(4 + EncodedText.size() + TerminatorSize, 4);
    if (Length > UINT16_MAX)
      reportError("message text is too long");
    SmallVector<char, 0> Entry;
    append16(Entry, static_cast<uint16_t>(Length));
    append16(Entry, Flags);
    Entry.append(EncodedText);
    Entry.resize(Length, 0);
    return Entry;
  }

  std::vector<Block> makeBlocks(
      const std::map<uint32_t, const MessageText *> &LanguageMessages) const {
    std::vector<Block> Blocks;
    for (const auto &[Id, Text] : LanguageMessages) {
      if (Blocks.empty() || Id != Blocks.back().HighId + 1)
        Blocks.push_back({Id, Id, {}});
      else
        Blocks.back().HighId = Id;
      SmallVector<char, 0> Entry =
          encodeEntry(Text->Text, Text->Language.CodePage);
      Blocks.back().Entries.append(Entry);
    }
    return Blocks;
  }

public:
  MessageCompiler(bool Customer, bool Decimal, bool NullTerminate, bool Ole2,
                  OutputFormat OutFormat, std::optional<uint32_t> MaxLength)
      : Customer(Customer), Decimal(Decimal), NullTerminate(NullTerminate),
        Ole2(Ole2), OutFormat(OutFormat), MaxLength(MaxLength),
        OutputBase(Decimal ? 10 : 16) {
    Facilities["system"] = 0;
    Facilities["application"] = 0;
    Severities["success"] = 0;
    Severities["informational"] = 1;
    Severities["warning"] = 2;
    Severities["error"] = 3;
    LanguageInfo English{"English", 0x409, "MSG00001", 0};
    Languages["english"] = English;
    LanguageOrder.push_back(std::move(English));
  }

  void parse(StringRef Input) {
    SmallVector<StringRef, 0> Lines;
    Input.split(Lines, '\n', /*MaxSplit=*/-1, /*KeepEmpty=*/true);
    for (StringRef &Line : Lines)
      Line.consume_back("\r");

    std::optional<Message> Current;
    for (size_t Index = 0; Index < Lines.size(); ++Index) {
      StringRef Line = Lines[Index];
      StringRef Trimmed = Line.trim();
      if (Trimmed.empty())
        continue;
      if (Trimmed.starts_with(";")) {
        size_t Semicolon = Line.find(';');
        std::vector<std::string> &Comments =
            Current ? Current->HeaderComments : HeaderComments;
        std::string Comment = Line.drop_front(Semicolon + 1).str();
        if (Index + 1 < Lines.size())
          Comment.push_back('\n');
        Comments.push_back(std::move(Comment));
        continue;
      }

      size_t Eq = Trimmed.find('=');
      if (Eq == StringRef::npos)
        reportError("line " + Twine(Index + 1) +
                    ": expected '=' in directive '" + Trimmed + "'");
      StringRef FirstKey = Trimmed.take_front(Eq).trim();

      if (FirstKey.equals_insensitive("SeverityNames")) {
        parseNamedValues(Lines, Index, Trimmed, Severities, SeverityDefinitions,
                         3, "severity");
        continue;
      }
      if (FirstKey.equals_insensitive("FacilityNames")) {
        parseNamedValues(Lines, Index, Trimmed, Facilities, FacilityDefinitions,
                         0xfff, "facility");
        continue;
      }
      if (FirstKey.equals_insensitive("LanguageNames")) {
        parseLanguages(Lines, Index, Trimmed);
        continue;
      }

      StringRef Clean = stripInlineComment(Trimmed);
      SmallVector<DirectivePair, 4> Pairs = tokenizeDirectiveLine(Clean);
      if (Pairs.empty())
        reportError("line " + Twine(Index + 1) + ": unknown directive ''");

      size_t DirectiveLine = Index + 1;
      for (size_t PairIdx = 0; PairIdx < Pairs.size(); ++PairIdx) {
        StringRef Key = Pairs[PairIdx].Key;
        StringRef Value = Pairs[PairIdx].Value;
        if (Key.equals_insensitive("MessageIdTypedef")) {
          Typedef = Value.str();
        } else if (Key.equals_insensitive("OutputBase")) {
          uint32_t Base = parseNumber(Value, DirectiveLine);
          if (Base != 10 && Base != 16)
            reportError("line " + Twine(DirectiveLine) +
                        ": invalid OutputBase '" + Value +
                        "' (expected 10 or 16)");
          OutputBase = Base;
        } else if (Key.equals_insensitive("MessageId")) {
          if (Current)
            finalizeMessage(std::move(*Current));
          Current.emplace();
          Current->LineNumber = DirectiveLine;
          Current->CodeSpec = parseMessageCode(Value, DirectiveLine);
          Current->Severity = LastSeverity;
          Current->Facility = LastFacility;
          Current->OutputBase = OutputBase;
          Current->Typedef = Typedef;
        } else if (Key.equals_insensitive("Severity")) {
          if (!Current)
            reportError("line " + Twine(DirectiveLine) +
                        ": severity outside a message");
          uint32_t Sev = resolveValue(Value, Severities, DirectiveLine);
          if (Sev > 3)
            reportError("line " + Twine(DirectiveLine) + ": severity value " +
                        Twine(Sev) + " out of range (0..3)");
          Current->Severity = Sev;
          LastSeverity = Sev;
        } else if (Key.equals_insensitive("Facility")) {
          if (!Current)
            reportError("line " + Twine(DirectiveLine) +
                        ": facility outside a message");
          uint32_t Fac = resolveValue(Value, Facilities, DirectiveLine);
          if (Fac > 0xfff)
            reportError("line " + Twine(DirectiveLine) + ": facility value " +
                        Twine(Fac) + " out of range (0..0xfff)");
          Current->Facility = Fac;
          LastFacility = Fac;
        } else if (Key.equals_insensitive("SymbolicName")) {
          if (!Current)
            reportError("line " + Twine(DirectiveLine) +
                        ": symbolic name outside a message");
          Current->Symbol = Value.str();
        } else if (Key.equals_insensitive("Language")) {
          if (PairIdx + 1 < Pairs.size())
            reportError("line " + Twine(DirectiveLine) +
                        ": unexpected directive '" + Pairs[PairIdx + 1].Key +
                        "' after Language");
          if (!Current)
            reportError("line " + Twine(DirectiveLine) +
                        ": language outside a message");
          auto Language = Languages.find(Value.lower());
          if (Language == Languages.end())
            reportError("line " + Twine(DirectiveLine) +
                        ": unknown language '" + Value + "'");
          for (const MessageText &Existing : Current->Texts) {
            if (Existing.Language.Id == Language->second.Id ||
                StringRef(Existing.Language.Name)
                    .equals_insensitive(Language->second.Name))
              reportError("line " + Twine(DirectiveLine) +
                          ": duplicate language '" + Value + "' in message");
          }
          size_t LangLine = DirectiveLine;
          std::string Text;
          bool Terminated = false;
          bool HasLines = false;
          while (++Index < Lines.size()) {
            if (Lines[Index] == ".") {
              Terminated = true;
              break;
            }
            HasLines = true;
            Text += Lines[Index];
            Text += "\r\n";
          }
          if (!Terminated)
            reportError("unterminated message text");
          Current->Texts.push_back(
              {Language->second, std::move(Text), LangLine, !HasLines});
        } else {
          reportError("line " + Twine(DirectiveLine) + ": unknown directive '" +
                      Key + "'");
        }
      }
    }
    if (Current)
      finalizeMessage(std::move(*Current));

    if (!Messages.empty()) {
      for (const LanguageInfo &Language : LanguageOrder) {
        bool Used = llvm::any_of(Messages, [&](const Message &M) {
          return llvm::any_of(M.Texts, [&](const MessageText &MT) {
            return StringRef(MT.Language.Name)
                .equals_insensitive(Language.Name);
          });
        });
        if (!Used)
          continue;
        for (const Message &M : Messages) {
          bool Present = llvm::any_of(M.Texts, [&](const MessageText &MT) {
            return StringRef(MT.Language.Name)
                .equals_insensitive(Language.Name);
          });
          if (!Present) {
            uint32_t Id = messageId(M);
            std::string HexId = utohexstr(Id, /*LowerCase=*/true);
            if (HexId.size() < 4)
              HexId.insert(0, 4 - HexId.size(), '0');
            std::string MsgDesc =
                M.Symbol.empty()
                    ? ("0x" + utohexstr(Id, /*LowerCase=*/true, 8))
                    : ("\"" + M.Symbol + "\" (0x" + HexId + ")");
            reportWarning("line " + Twine(M.LineNumber) + ": message " +
                          MsgDesc + " has no translation for language " +
                          Language.Name + " (0x" +
                          utohexstr(Language.Id, /*LowerCase=*/true, 4) + ")");
          }
        }
      }
    }
  }

  void writeHeader(StringRef Path, StringRef Encoding) const {
    std::string Header;
    raw_string_ostream OS(Header);
    auto WriteComment = [&](StringRef Comment) { OS << Comment; };
    for (StringRef Comment : HeaderComments)
      WriteComment(Comment);
    if (Messages.empty()) {
      OS.flush();
      writeTextFile(Path, withCRLF(Header), Encoding);
      return;
    }
    if (Ole2) {
      OS << "//\n"
            "//  Values are 32 bit values laid out as follows:\n"
            "//\n"
            "//   3 3 2 2 2 2 2 2 2 2 2 2 1 1 1 1 1 1 1 1 1 1\n"
            "//   1 0 9 8 7 6 5 4 3 2 1 0 9 8 7 6 5 4 3 2 1 0 9 8 7 6 5 4 3 2 1 "
            "0\n"
            "//  "
            "+-+-+-+-+-+---------------------+-------------------------------+\n"
            "//  |S|R|C|N|r|    Facility         |               Code            "
            "|\n"
            "//  "
            "+-+-+-+-+-+---------------------+-------------------------------+\n"
            "//\n"
            "//  where\n"
            "//\n"
            "//      S - Severity - indicates success/fail\n"
            "//\n"
            "//          0 - Success\n"
            "//          1 - Fail (COERROR)\n"
            "//\n"
            "//      R - reserved portion of the facility code, corresponds to "
            "NT's\n"
            "//              second severity bit.\n"
            "//\n"
            "//      C - reserved portion of the facility code, corresponds to "
            "NT's\n"
            "//              C field.\n"
            "//\n"
            "//      N - reserved portion of the facility code. Used to indicate "
            "a\n"
            "//              mapped NT status value.\n"
            "//\n"
            "//      r - reserved portion of the facility code. Reserved for "
            "internal\n"
            "//              use. Used to indicate HRESULT values that are not "
            "status\n"
            "//              values, but are instead message ids for display "
            "strings.\n"
            "//\n"
            "//      Facility - is the facility code\n"
            "//\n"
            "//      Code - is the facility's status code\n"
            "//\n"
            "//\n"
            "// Define the facility codes\n"
            "//\n";
    } else {
      OS << "//\n"
            "//  Values are 32 bit values laid out as follows:\n"
            "//\n"
            "//   3 3 2 2 2 2 2 2 2 2 2 2 1 1 1 1 1 1 1 1 1 1\n"
            "//   1 0 9 8 7 6 5 4 3 2 1 0 9 8 7 6 5 4 3 2 1 0 9 8 7 6 5 4 3 2 1 "
            "0\n"
            "//  "
            "+---+-+-+-----------------------+-------------------------------+\n"
            "//  |Sev|C|R|     Facility          |               Code            "
            "|\n"
            "//  "
            "+---+-+-+-----------------------+-------------------------------+\n"
            "//\n"
            "//  where\n"
            "//\n"
            "//      Sev - is the severity code\n"
            "//\n"
            "//          00 - Success\n"
            "//          01 - Informational\n"
            "//          10 - Warning\n"
            "//          11 - Error\n"
            "//\n"
            "//      C - is the Customer code flag\n"
            "//\n"
            "//      R - is a reserved bit\n"
            "//\n"
            "//      Facility - is the facility code\n"
            "//\n"
            "//      Code - is the facility's status code\n"
            "//\n"
            "//\n"
            "// Define the facility codes\n"
            "//\n";
    }

    auto WriteDefinitions = [&](ArrayRef<NamedValue> Definitions) {
      for (const NamedValue &Definition : Definitions) {
        if (Definition.Symbol.empty())
          continue;
        std::string Value = Decimal ? utostr(Definition.Value)
                                    : "0x" + utohexstr(Definition.Value);
        OS << "#define "
           << left_justify(Definition.Symbol,
                           std::max<size_t>(33, Definition.Symbol.size() + 1))
           << Value << '\n';
      }
    };
    WriteDefinitions(FacilityDefinitions);
    OS << "\n\n//\n// Define the severity codes\n//\n";
    WriteDefinitions(SeverityDefinitions);
    OS << "\n\n";

    for (const Message &M : Messages) {
      OS << "//\n// MessageId: ";
      if (M.Symbol.empty())
        OS << "0x" << utohexstr(messageId(M), false, 8)
           << "L (No symbolic name defined)";
      else
        OS << M.Symbol;
      OS << "\n//\n// MessageText:\n//\n";
      if (!M.Texts.empty()) {
        SmallVector<StringRef, 8> TextLines;
        StringRef(M.Texts.front().Text)
            .split(TextLines, "\r\n", /*MaxSplit=*/-1, /*KeepEmpty=*/true);
        if (!TextLines.empty() && TextLines.back().empty())
          TextLines.pop_back();
        for (StringRef TextLine : TextLines) {
          OS << (M.Texts.front().Synthesized ? "//  " : "// ") << TextLine;
          if (TextLine.ends_with("\\"))
            OS << ' ';
          OS << '\n';
        }
      }
      OS << "//\n";
      if (M.Symbol.empty()) {
        OS << "\n\n";
      } else {
        OS << "#define "
           << left_justify(M.Symbol, std::max<size_t>(33, M.Symbol.size() + 1));
        uint32_t RawId = messageId(M);
        std::string Id =
            M.OutputBase == 10
                ? itostr(static_cast<int32_t>(RawId)) + "L"
                : "0x" + utohexstr(RawId, false, 8) + "L";
        if (M.Typedef.empty())
          OS << Id;
        else
          OS << "((" << M.Typedef << ')' << Id << ')';
        OS << "\n\n";
      }
      for (StringRef Comment : M.HeaderComments)
        WriteComment(Comment);
    }

    OS.flush();
    writeTextFile(Path, withCRLF(Header), Encoding);
  }

  void writeDebugHeader(StringRef Path, StringRef Basename,
                        StringRef Encoding) const {
    StringRef TypeName =
        Typedef.empty() ? StringRef("DWORD") : StringRef(Typedef);
    std::string Dbg;
    raw_string_ostream OS(Dbg);
    OS << "//\n"
          "// This file maps message Id values in to a text string that "
          "contains\n"
          "// the symbolic name used for the message Id.  Useful for "
          "debugging\n"
          "// output.\n"
          "//\n"
          "\n"
          "struct {\n"
          "    "
       << TypeName
       << " MessageId;\n"
          "    char *SymbolicName;\n"
          "} "
       << Basename << "SymbolicNames[] = {\n";
    for (const Message &M : Messages) {
      if (M.Symbol.empty())
        continue;
      OS << " (" << TypeName << ") " << M.Symbol << ", (char*) \"" << M.Symbol
         << "\",\n";
    }
    OS << " (" << TypeName
       << ") 0xFFFFFFFF, NULL\n"
          "};\n";
    OS.flush();
    writeTextFile(Path, withCRLF(Dbg), Encoding);
  }

  void writeResources(StringRef Directory, StringRef Basename,
                      bool IncludeBasename, StringRef Encoding) const {
    std::string RC;
    raw_string_ostream RCStream(RC);
    for (const LanguageInfo &Language : LanguageOrder) {
      std::map<uint32_t, const MessageText *> LanguageMessages;
      for (const Message &M : Messages)
        for (const MessageText &Text : M.Texts)
          if (StringRef(Text.Language.Name).equals_insensitive(Language.Name))
            LanguageMessages[messageId(M)] = &Text;
      if (LanguageMessages.empty())
        continue;

      std::vector<Block> Blocks = makeBlocks(LanguageMessages);
      SmallVector<char, 0> Binary;
      append32(Binary, static_cast<uint32_t>(Blocks.size()));
      uint32_t Offset = 4 + static_cast<uint32_t>(Blocks.size()) * 12;
      for (const Block &B : Blocks) {
        append32(Binary, B.LowId);
        append32(Binary, B.HighId);
        append32(Binary, Offset);
        Offset += static_cast<uint32_t>(B.Entries.size());
      }
      for (const Block &B : Blocks)
        Binary.append(B.Entries);

      std::string BinName;
      if (IncludeBasename)
        BinName = (Basename + "_" + Language.Suffix + ".bin").str();
      else
        BinName = Language.Suffix + ".bin";
      SmallString<256> BinPath(Directory);
      sys::path::append(BinPath, BinName);
      writeFile(BinPath, StringRef(Binary.data(), Binary.size()));

      uint32_t PrimaryLanguage = Language.Id & 0x3ff;
      uint32_t SubLanguage = Language.Id >> 10;
      RCStream << "LANGUAGE 0x" << utohexstr(PrimaryLanguage, true) << ",0x"
               << utohexstr(SubLanguage, true) << "\n1 11 \""
               << escapeRCString(BinName) << "\"\n";
    }
    RCStream.flush();

    SmallString<256> RCPath(Directory);
    sys::path::append(RCPath, Basename + ".rc");
    StringRef RCEncoding =
        Encoding.equals_insensitive("utf-8") ? StringRef("utf-16") : Encoding;
    writeTextFile(RCPath, withCRLF(RC), RCEncoding);
  }
};

static std::string decodeInput(StringRef Bytes, bool UnicodeInput) {
  if (Bytes.starts_with("\xef\xbb\xbf")) {
    StringRef UTF8 = Bytes.drop_front(3);
    SmallVector<UTF16, 0> Validation;
    if (!convertUTF8ToUTF16String(UTF8, Validation))
      reportError("invalid UTF-8 input");
    return UTF8.str();
  }

  if (Bytes.size() >= 2 && static_cast<uint8_t>(Bytes[0]) == 0xfe &&
      static_cast<uint8_t>(Bytes[1]) == 0xff)
    reportError("UTF-16BE input is not supported");

  bool HasUTF16LEBOM = Bytes.size() >= 2 &&
                       static_cast<uint8_t>(Bytes[0]) == 0xff &&
                       static_cast<uint8_t>(Bytes[1]) == 0xfe;
  if (UnicodeInput || HasUTF16LEBOM) {
    size_t Offset = HasUTF16LEBOM ? 2 : 0;
    if ((Bytes.size() - Offset) % 2)
      reportError("UTF-16 input has an odd byte count");
    SmallVector<UTF16, 0> UTF16Text;
    for (size_t I = Offset; I < Bytes.size(); I += 2)
      UTF16Text.push_back(
          support::endian::read16le(Bytes.data() + static_cast<ptrdiff_t>(I)));
    std::string UTF8Text;
    if (!convertUTF16ToUTF8String(UTF16Text, UTF8Text))
      reportError("unable to decode UTF-16 input");
    return UTF8Text;
  }

  SmallVector<UTF16, 0> UTF16Text;
  UTF16Text.reserve(Bytes.size());
  for (uint8_t C : Bytes.bytes())
    UTF16Text.push_back(cp1252ToUnicode(C));
  std::string UTF8Text;
  if (!convertUTF16ToUTF8String(UTF16Text, UTF8Text))
    reportError("unable to decode input");
  return UTF8Text;
}

static bool isCaseInsensitiveValueFlag(char C) {
  switch (toLower(C)) {
  case 'e':
  case 'h':
  case 'm':
  case 'r':
  case 'x':
  case 'z':
    return true;
  default:
    return false;
  }
}

static bool tryExpandCombinedFlags(StringRef Body,
                                   SmallVectorImpl<std::string> &Out) {
  if (Body.empty())
    return false;
  SmallVector<std::string, 8> Expanded;
  size_t Pos = 0;
  while (Pos < Body.size()) {
    char C = Body[Pos];
    if (C == 'a' || C == 'A' || C == 'u') {
      Expanded.push_back(std::string("-") + C);
      ++Pos;
    } else if (C == 'U') {
      if (Pos + 1 < Body.size() && Body[Pos + 1] == '8') {
        Expanded.push_back("-U8");
        Pos += 2;
      } else {
        Expanded.push_back("-U");
        ++Pos;
      }
    } else {
      char Lower = toLower(C);
      if (Lower == 'b' || Lower == 'c' || Lower == 'd' || Lower == 'n' ||
          Lower == 'o' || Lower == 'v' || Lower == '?') {
        Expanded.push_back(std::string("-") + Lower);
        ++Pos;
      } else {
        return false;
      }
    }
  }
  Out.append(Expanded.begin(), Expanded.end());
  return true;
}

static SmallVector<std::string, 16>
expandAndNormalizeArgs(ArrayRef<const char *> RawArgs) {
  SmallVector<std::string, 16> Result;
  bool ExpectValue = false;
  for (const char *Raw : RawArgs) {
    StringRef S(Raw);
    if (ExpectValue) {
      Result.push_back(S.str());
      ExpectValue = false;
      continue;
    }
    if (S.size() < 2 || (S[0] != '-' && S[0] != '/')) {
      Result.push_back(S.str());
      continue;
    }
    char Prefix = S[0];
    StringRef Body = S.drop_front(1);
    if (Prefix == '/' && Body.contains('/')) {
      Result.push_back(S.str());
      continue;
    }
    if (Body.equals_insensitive("cp")) {
      Result.push_back("-cp");
      ExpectValue = true;
      continue;
    }
    if (Body.size() > 2 && Body.take_front(2).equals_insensitive("cp")) {
      Result.push_back("-cp" + Body.drop_front(2).str());
      continue;
    }
    if (isCaseInsensitiveValueFlag(Body[0])) {
      char Lower = toLower(Body[0]);
      if (Body.size() == 1) {
        Result.push_back(std::string("-") + Lower);
        ExpectValue = true;
      } else {
        Result.push_back(std::string("-") + Lower + Body.drop_front(1).str());
      }
      continue;
    }
    if (tryExpandCombinedFlags(Body, Result))
      continue;
    Result.push_back(S.str());
  }
  return Result;
}

} // namespace

int llvm_ms_mc_main(int Argc, char **Argv, const ToolContext &) {
  MsMcOptTable Table;
  SmallVector<std::string, 16> ExpandedStorage =
      expandAndNormalizeArgs(ArrayRef(Argv + 1, Argc - 1));
  SmallVector<const char *, 16> ExpandedArgs;
  ExpandedArgs.reserve(ExpandedStorage.size());
  for (const std::string &ArgStr : ExpandedStorage)
    ExpandedArgs.push_back(ArgStr.c_str());

  unsigned MissingArgIndex, MissingArgCount;
  InputArgList Args =
      Table.ParseArgs(ExpandedArgs, MissingArgIndex, MissingArgCount);
  if (MissingArgCount)
    reportError("missing argument to '" +
                StringRef(Args.getArgString(MissingArgIndex)) + "'");
  if (Arg *A = Args.getLastArg(OPT_UNKNOWN))
    reportError("unknown argument '" + A->getAsString(Args) + "'");
  if (Args.hasArg(OPT_help)) {
    Table.printHelp(outs(), "llvm-ms-mc [options] <input.mc>",
                    "Microsoft-compatible Message Compiler");
    return 0;
  }

  std::optional<uint32_t> MaxLength;
  if (Arg *A = Args.getLastArg(OPT_max_length)) {
    uint64_t Val = 0;
    StringRef Raw = A->getValue();
    if (Raw.getAsInteger(10, Val) || Val > UINT32_MAX)
      reportError("invalid maximum length '" + Raw + "'");
    MaxLength = static_cast<uint32_t>(Val);
  }

  std::vector<std::string> Inputs = Args.getAllArgValues(OPT_INPUT);
  if (Inputs.size() != 1)
    reportError(Inputs.empty() ? "no input file specified"
                               : "more than one input file specified");
  StringRef InputPath = Inputs.front();
  ErrorOr<std::unique_ptr<MemoryBuffer>> InputBuffer =
      MemoryBuffer::getFile(InputPath, /*IsText=*/false);
  if (!InputBuffer)
    reportError(InputPath + ": " + InputBuffer.getError().message());

  bool UnicodeInput = false;
  if (Arg *A = Args.getLastArg(OPT_input_ansi, OPT_input_unicode))
    UnicodeInput = A->getOption().matches(OPT_input_unicode);

  OutputFormat OutFormat = OutputFormat::Unicode;
  if (Arg *A = Args.getLastArg(OPT_output_ansi, OPT_output_unicode,
                               OPT_output_utf8)) {
    if (A->getOption().matches(OPT_output_ansi))
      OutFormat = OutputFormat::Ansi;
    else if (A->getOption().matches(OPT_output_utf8))
      OutFormat = OutputFormat::Utf8;
    else
      OutFormat = OutputFormat::Unicode;
  }
  std::string Input = decodeInput((*InputBuffer)->getBuffer(), UnicodeInput);

  MessageCompiler Compiler(Args.hasArg(OPT_customer), Args.hasArg(OPT_decimal),
                           Args.hasArg(OPT_null_terminate), Args.hasArg(OPT_ole2),
                           OutFormat, MaxLength);
  Compiler.parse(Input);

  StringRef HeaderDirectory = Args.getLastArgValue(OPT_header_dir, ".");
  StringRef ResourceDirectory = Args.getLastArgValue(OPT_resource_dir, ".");
  SmallString<128> DefaultBasename(sys::path::stem(InputPath));
  StringRef Basename = Args.getLastArgValue(OPT_basename, DefaultBasename);
  StringRef Extension = Args.getLastArgValue(OPT_header_extension, "h");
  Extension.consume_front(".");
  StringRef Encoding = Args.getLastArgValue(OPT_codepage, "ansi");

  SmallString<256> HeaderPath(HeaderDirectory);
  if (Extension.empty())
    sys::path::append(HeaderPath, Basename);
  else
    sys::path::append(HeaderPath, Basename + "." + Extension);
  Compiler.writeHeader(HeaderPath, Encoding);

  if (Arg *DebugArg = Args.getLastArg(OPT_debug_dir)) {
    SmallString<256> DebugPath(DebugArg->getValue());
    sys::path::append(DebugPath, Basename + ".dbg");
    Compiler.writeDebugHeader(DebugPath, Basename, Encoding);
  }

  bool IncludeBasename =
      Args.hasArg(OPT_binary_name) || Args.hasArg(OPT_basename);
  Compiler.writeResources(ResourceDirectory, Basename, IncludeBasename,
                          Encoding);

  if (Args.hasArg(OPT_verbose))
    outs() << "MC: Compiling " << InputPath << '\n';
  return 0;
}
