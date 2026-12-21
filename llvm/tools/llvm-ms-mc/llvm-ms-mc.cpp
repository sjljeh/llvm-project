//===-- llvm-ms-mc.cpp - Microsoft-compatible Message Compiler -*- C++ -*-===//
//
// Part of the LLVM Project, under the Apache License v2.0 with LLVM Exceptions.
// See https://llvm.org/LICENSE.txt for license information.
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
//
//===----------------------------------------------------------------------===//

#include "ManifestCompiler.h"
#include "McUtils.h"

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
#include "llvm/Support/MemoryBuffer.h"
#include "llvm/Support/Path.h"
#include "llvm/Support/raw_ostream.h"

#include <algorithm>
#include <map>
#include <optional>
#include <set>
#include <string>
#include <utility>
#include <vector>

using namespace llvm;
using namespace llvm::msmc;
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
  MessageOutputFormat OutFormat;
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

public:
  MessageCompiler(bool Customer, bool Decimal, bool NullTerminate, bool Ole2,
                  MessageOutputFormat OutFormat,
                  std::optional<uint32_t> MaxLength)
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

      std::vector<MessageResourceInput> ResEntries;
      ResEntries.reserve(LanguageMessages.size());
      for (const auto &[Id, Text] : LanguageMessages) {
        StringRef Body = Text->Text;
        if (NullTerminate)
          Body.consume_back("\r\n");
        ResEntries.push_back({Id, Body, Text->Language.CodePage});
      }
      std::vector<uint8_t> Binary =
          buildMessageResourceTable(ResEntries, OutFormat);

      std::string BinName;
      if (IncludeBasename)
        BinName = (Basename + "_" + Language.Suffix + ".bin").str();
      else
        BinName = Language.Suffix + ".bin";
      SmallString<256> BinPath(Directory);
      sys::path::append(BinPath, BinName);
      writeBinaryFile(BinPath, Binary);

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
expandAndNormalizeArgs(ArrayRef<const char *> RawArgs,
                       SmallVectorImpl<std::string> &PositionalInputs) {
  SmallVector<std::string, 16> Result;
  bool ExpectValue = false;
  bool SawDashDash = false;
  for (const char *Raw : RawArgs) {
    StringRef S(Raw);
    if (SawDashDash) {
      PositionalInputs.push_back(S.str());
      continue;
    }
    if (ExpectValue) {
      Result.push_back(S.str());
      ExpectValue = false;
      continue;
    }
    if (S == "--") {
      SawDashDash = true;
      continue;
    }
    if (S.size() < 2 || (S[0] != '-' && S[0] != '/')) {
      Result.push_back(S.str());
      continue;
    }
    char Prefix = S[0];
    StringRef Body = S.drop_front(1);
    if (Prefix == '/' && (Body.contains('/') || sys::fs::exists(S))) {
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
    if (Body.equals_insensitive("um")) {
      Result.push_back("-um");
      continue;
    }
    if (Body.equals_insensitive("km")) {
      Result.push_back("-km");
      continue;
    }
    if (Body.equals_insensitive("co")) {
      Result.push_back("-co");
      continue;
    }
    auto matchMultiCharJS = [&](StringRef Canonical) -> bool {
      if (Body.equals_insensitive(Canonical)) {
        Result.push_back(("-" + Canonical).str());
        ExpectValue = true;
        return true;
      }
      if (Body.size() > Canonical.size() &&
          Body.take_front(Canonical.size()).equals_insensitive(Canonical)) {
        Result.push_back(
            ("-" + Canonical + Body.drop_front(Canonical.size())).str());
        return true;
      }
      return false;
    };
    if (matchMultiCharJS("contextSuffix") || matchMultiCharJS("wdEncoding") ||
        matchMultiCharJS("wdInsert"))
      continue;
    if (Body[0] == 'p' || Body[0] == 'P' || Body[0] == 'w' || Body[0] == 'W' ||
        Body[0] == 's') {
      if (Body.size() == 1) {
        Result.push_back(std::string("-") + Body[0]);
        ExpectValue = true;
      } else {
        Result.push_back(std::string("-") + Body[0] + Body.drop_front(1).str());
      }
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
  SmallVector<std::string, 4> PositionalInputs;
  SmallVector<std::string, 16> ExpandedStorage =
      expandAndNormalizeArgs(ArrayRef(Argv + 1, Argc - 1), PositionalInputs);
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
  Inputs.insert(Inputs.end(), PositionalInputs.begin(), PositionalInputs.end());
  if (Inputs.empty())
    reportError("no input file specified");

  StringRef FirstInputPath = Inputs.front();
  ErrorOr<std::unique_ptr<MemoryBuffer>> InputBuffer =
      MemoryBuffer::getFile(FirstInputPath, /*IsText=*/false);
  if (!InputBuffer)
    reportError(FirstInputPath + ": " + InputBuffer.getError().message());

  bool UnicodeInput = false;
  if (Arg *A = Args.getLastArg(OPT_input_ansi, OPT_input_unicode))
    UnicodeInput = A->getOption().matches(OPT_input_unicode);

  for (const Arg *A : Args.filtered(OPT_summary_dir, OPT_wmi_dir, OPT_wmi_file,
                                    OPT_wd_encoding, OPT_wd_insert)) {
    reportWarning("option '" + A->getSpelling() +
                  "' is not implemented and will be ignored");
  }

  if (msmc::isManifestInput(FirstInputPath, (*InputBuffer)->getBuffer())) {
    msmc::ManifestOptions MOpts;
    MOpts.InputFiles = std::move(Inputs);
    MOpts.HeaderDir = Args.getLastArgValue(OPT_header_dir, ".").str();
    MOpts.ResourceDir = Args.getLastArgValue(OPT_resource_dir, ".").str();
    MOpts.Basename = Args.getLastArgValue(OPT_basename, "").str();
    MOpts.HeaderExtension = Args.getLastArgValue(OPT_header_extension, "h").str();
    MOpts.Encoding = Args.getLastArgValue(OPT_codepage, "ansi").str();
    MOpts.FuncPrefix = Args.getLastArgValue(OPT_func_prefix, "").str();
    MOpts.RemovePrefix = Args.getLastArgValue(OPT_remove_prefix, "").str();
    MOpts.ContextSuffix =
        Args.getLastArgValue(OPT_context_suffix, "ForContext").str();
    if (Arg *A = Args.getLastArg(OPT_user_mode, OPT_kernel_mode))
      MOpts.KernelMode = A->getOption().matches(OPT_kernel_mode);
    MOpts.Callout = Args.hasArg(OPT_callout);
    MOpts.IncludeBasenameInBin =
        Args.hasArg(OPT_binary_name) || Args.hasArg(OPT_basename);
    MOpts.NullTerminate = Args.hasArg(OPT_null_terminate);
    MOpts.UnicodeInput = UnicodeInput;
    MOpts.Verbose = Args.hasArg(OPT_verbose);
    return msmc::compileManifests(MOpts);
  }

  if (Inputs.size() != 1)
    reportError("more than one input file specified");
  StringRef InputPath = Inputs.front();

  MessageOutputFormat OutFormat = MessageOutputFormat::Unicode;
  if (Arg *A = Args.getLastArg(OPT_output_ansi, OPT_output_unicode,
                               OPT_output_utf8)) {
    if (A->getOption().matches(OPT_output_ansi))
      OutFormat = MessageOutputFormat::Ansi;
    else if (A->getOption().matches(OPT_output_utf8))
      OutFormat = MessageOutputFormat::Utf8;
    else
      OutFormat = MessageOutputFormat::Unicode;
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
