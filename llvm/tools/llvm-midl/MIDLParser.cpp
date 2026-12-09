//===- MIDLParser.cpp - Lexer, parser, and WinRT lowering for llvm-midl ---===//
//
// Part of the LLVM Project, under the Apache License v2.0 with LLVM Exceptions.
// See https://llvm.org/LICENSE.txt for license information.
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
//
//===----------------------------------------------------------------------===//

#include "MIDLAST.h"

#include "llvm/ADT/SmallString.h"
#include "llvm/ADT/StringExtras.h"
#include "llvm/ADT/StringMap.h"
#include "llvm/Support/Endian.h"
#include "llvm/Support/FormatVariadic.h"
#include "llvm/Support/SHA1.h"
#include "llvm/Support/raw_ostream.h"

#include <cctype>
#include <cstdlib>
#include <cstring>

using namespace llvm;
using namespace llvm::midl;

//===----------------------------------------------------------------------===//
// Shared AST / GUID Helpers
//===----------------------------------------------------------------------===//

StringRef llvm::midl::getArchGuardMacro(TargetEnv Env) {
  switch (Env) {
  case TargetEnv::Win32:
    return "_M_IX86";
  case TargetEnv::X64:
    return "_M_AMD64";
  case TargetEnv::Arm32:
    return "_M_ARM";
  case TargetEnv::Arm64:
    return "_M_ARM64";
  case TargetEnv::IA64:
    return "_M_IA64";
  }
  return "_M_AMD64";
}

uint32_t llvm::midl::getPointerSize(TargetEnv Env) {
  switch (Env) {
  case TargetEnv::Win32:
  case TargetEnv::Arm32:
    return 4;
  case TargetEnv::X64:
  case TargetEnv::Arm64:
  case TargetEnv::IA64:
    return 8;
  }
  return 8;
}

bool Guid::isZero() const {
  if (Data1 || Data2 || Data3)
    return false;
  for (uint8_t B : Data4)
    if (B)
      return false;
  return true;
}

std::string Guid::toString() const {
  return formatv(
             "{0:x-8}-{1:x-4}-{2:x-4}-{3:x-2}{4:x-2}-"
             "{5:x-2}{6:x-2}{7:x-2}{8:x-2}{9:x-2}{10:x-2}",
             Data1, Data2, Data3, Data4[0], Data4[1], Data4[2], Data4[3],
             Data4[4], Data4[5], Data4[6], Data4[7])
      .str();
}

std::string Guid::toMacroArgs() const {
  return formatv("0x{0:x-8},0x{1:x-4},0x{2:x-4},0x{3:x-2},0x{4:x-2},"
                 "0x{5:x-2},0x{6:x-2},0x{7:x-2},0x{8:x-2},0x{9:x-2},0x{10:x-2}",
                 Data1, Data2, Data3, Data4[0], Data4[1], Data4[2], Data4[3],
                 Data4[4], Data4[5], Data4[6], Data4[7])
      .str();
}

std::array<uint8_t, 16> Guid::toWindowsBytes() const {
  std::array<uint8_t, 16> B{};
  support::endian::write32le(B.data() + 0, Data1);
  support::endian::write16le(B.data() + 4, Data2);
  support::endian::write16le(B.data() + 6, Data3);
  std::memcpy(B.data() + 8, Data4.data(), 8);
  return B;
}

std::optional<Guid> Guid::parse(StringRef Raw) {
  StringRef S = Raw.trim();
  if (S.size() >= 2 &&
      ((S.front() == '"' && S.back() == '"') ||
       (S.front() == '{' && S.back() == '}')))
    S = S.drop_front().drop_back();

  // Expect 8-4-4-4-12 = 36 characters.
  if (S.size() != 36 || S[8] != '-' || S[13] != '-' || S[18] != '-' ||
      S[23] != '-')
    return std::nullopt;

  auto parseHex = [](StringRef H, uint64_t &Out) -> bool {
    return !H.getAsInteger(16, Out);
  };

  uint64_t D1 = 0, D2 = 0, D3 = 0, D4Hi = 0, D4Lo = 0;
  if (!parseHex(S.slice(0, 8), D1) || !parseHex(S.slice(9, 13), D2) ||
      !parseHex(S.slice(14, 18), D3) || !parseHex(S.slice(19, 23), D4Hi) ||
      !parseHex(S.slice(24, 36), D4Lo))
    return std::nullopt;

  Guid G;
  G.Data1 = static_cast<uint32_t>(D1);
  G.Data2 = static_cast<uint16_t>(D2);
  G.Data3 = static_cast<uint16_t>(D3);
  G.Data4[0] = static_cast<uint8_t>((D4Hi >> 8) & 0xFF);
  G.Data4[1] = static_cast<uint8_t>(D4Hi & 0xFF);
  for (int I = 0; I < 6; ++I)
    G.Data4[2 + I] = static_cast<uint8_t>((D4Lo >> (40 - I * 8)) & 0xFF);
  return G;
}

Guid Guid::computeWinRTUUIDv5(StringRef SignatureSeed) {
  // Standard WinRT parameterized / synthesized interface namespace UUID:
  // 11f47ad5-7b73-42c0-abae-878b1e16adee (in RFC 4122 network byte order).
  static constexpr uint8_t WinRTNamespaceBE[16] = {
      0x11, 0xF4, 0x7A, 0xD5, 0x7B, 0x73, 0x42, 0xC0,
      0xAB, 0xAE, 0x87, 0x8B, 0x1E, 0x16, 0xAD, 0xEE};

  SHA1 Hasher;
  Hasher.update(ArrayRef<uint8_t>(WinRTNamespaceBE, 16));
  Hasher.update(SignatureSeed);
  std::array<uint8_t, 20> Digest = Hasher.final();

  // RFC 4122 Section 4.3 UUIDv5 (big-endian fields converted to Guid struct).
  Digest[6] = static_cast<uint8_t>((Digest[6] & 0x0F) | 0x50); // Version 5
  Digest[8] = static_cast<uint8_t>((Digest[8] & 0x3F) | 0x80); // Variant RFC4122

  Guid G;
  G.Data1 = support::endian::read32be(Digest.data() + 0);
  G.Data2 = support::endian::read16be(Digest.data() + 4);
  G.Data3 = support::endian::read16be(Digest.data() + 6);
  std::memcpy(G.Data4.data(), Digest.data() + 8, 8);
  return G;
}

bool AttributeList::has(StringRef Name) const { return find(Name) != nullptr; }

const Attribute *AttributeList::find(StringRef Name) const {
  for (const auto &A : Items)
    if (A.Name.size() == Name.size() &&
        StringRef(A.Name).equals_insensitive(Name))
      return &A;
  return nullptr;
}

std::optional<std::string> AttributeList::getFirstArg(StringRef Name) const {
  if (const Attribute *A = find(Name))
    if (!A->Args.empty())
      return A->Args[0];
  return std::nullopt;
}

std::optional<Guid> AttributeList::getUuid() const {
  if (auto Raw = getFirstArg("uuid"))
    return Guid::parse(*Raw);
  return std::nullopt;
}

std::pair<uint16_t, uint16_t> AttributeList::getVersion() const {
  auto Raw = getFirstArg("version");
  if (!Raw)
    return {0, 0};
  StringRef S(*Raw);
  auto [MajStr, MinStr] = S.split('.');
  uint64_t Maj = 0, Min = 0;
  MajStr.trim().getAsInteger(0, Maj);
  if (!MinStr.empty())
    MinStr.trim().getAsInteger(0, Min);
  return {static_cast<uint16_t>(Maj), static_cast<uint16_t>(Min)};
}

std::string TypeRef::toCType(bool WinRT, bool NsPrefix, bool IsCpp,
                             StringRef CurNamespace) const {
  std::string Out;
  if (IsConst)
    Out += "const ";

  auto mapWinRTPrimitive = [](StringRef N) -> std::optional<StringRef> {
    if (N == "Boolean" || N == "boolean")
      return StringRef("boolean");
    if (N == "Int8")
      return StringRef("INT8");
    if (N == "UInt8" || N == "Byte")
      return StringRef("BYTE");
    if (N == "Int16")
      return StringRef("INT16");
    if (N == "UInt16")
      return StringRef("UINT16");
    if (N == "Int32" || N == "INT32")
      return StringRef("INT32");
    if (N == "UInt32" || N == "UINT32")
      return StringRef("UINT32");
    if (N == "Int64" || N == "INT64")
      return StringRef("INT64");
    if (N == "UInt64" || N == "UINT64")
      return StringRef("UINT64");
    if (N == "Single")
      return StringRef("FLOAT");
    if (N == "Double")
      return StringRef("DOUBLE");
    if (N == "Char" || N == "Char16")
      return StringRef("WCHAR");
    if (N == "String" || N == "HSTRING")
      return StringRef("HSTRING");
    if (N == "Guid" || N == "GUID")
      return StringRef("GUID");
    if (N == "Object")
      return StringRef("IInspectable *");
    return std::nullopt;
  };

  if (WinRT) {
    if (auto Mapped = mapWinRTPrimitive(BaseName)) {
      Out += Mapped->str();
    } else if (BaseName.find('.') != std::string::npos) {
      if (IsCpp) {
        if (NsPrefix)
          Out += "ABI::";
        for (char C : BaseName) {
          if (C == '.')
            Out += "::";
          else
            Out.push_back(C);
        }
      } else {
        Out += "__x_";
        if (NsPrefix)
          Out += "ABI_C";
        for (char C : BaseName) {
          if (C == '.')
            Out += "_C";
          else
            Out.push_back(C);
        }
      }
    } else if (!IsCpp && !CurNamespace.empty() && BaseName != "void" &&
               BaseName != "HRESULT" && BaseName != "IInspectable" &&
               BaseName != "IUnknown" && BaseName != "EventRegistrationToken") {
      Out += "__x_";
      if (NsPrefix)
        Out += "ABI_C";
      for (char C : CurNamespace) {
        if (C == '.')
          Out += "_C";
        else
          Out.push_back(C);
      }
      Out += "_C";
      Out += BaseName;
    } else {
      Out += BaseName;
    }
  } else {
    if (IsStructTag)
      Out += "struct ";
    else if (IsEnumTag)
      Out += "enum ";
    else if (IsUnionTag)
      Out += "union ";
    if (IsUnsigned)
      Out += "unsigned ";
    else if (IsSigned)
      Out += "signed ";
    Out += BaseName;
  }

  for (int I = 0; I < PointerDepth; ++I) {
    if (I == 0 && !Out.empty() && Out.back() != '*' && Out.back() != ' ')
      Out += " ";
    Out += "*";
  }
  return Out;
}

std::string TypeRef::toWinRTSeedType(StringRef CurNamespace) const {
  std::string Base = BaseName;
  if (Base == "INT32" || Base == "int" || Base == "long")
    Base = "Int32";
  else if (Base == "UINT32" || Base == "unsigned int" || Base == "unsigned long")
    Base = "UInt32";
  else if (Base == "INT64" || Base == "hyper")
    Base = "Int64";
  else if (Base == "UINT64")
    Base = "UInt64";
  else if (Base == "INT16" || Base == "short")
    Base = "Int16";
  else if (Base == "UINT16")
    Base = "UInt16";
  else if (Base == "BYTE" || Base == "byte")
    Base = "UInt8";
  else if (Base == "FLOAT" || Base == "float")
    Base = "Single";
  else if (Base == "DOUBLE" || Base == "double")
    Base = "Double";
  else if (Base == "boolean" || Base == "bool")
    Base = "Boolean";
  else if (Base == "HSTRING")
    Base = "String";
  else if (Base == "WCHAR" || Base == "wchar_t")
    Base = "Char";
  else if (Base == "GUID")
    Base = "Guid";
  else if (Base != "void" && Base != "HRESULT" && Base != "Boolean" &&
           Base != "Int8" && Base != "UInt8" && Base != "Int16" &&
           Base != "UInt16" && Base != "Int32" && Base != "UInt32" &&
           Base != "Int64" && Base != "UInt64" && Base != "Single" &&
           Base != "Double" && Base != "Char" && Base != "String" &&
           Base != "Guid" && Base != "Object" && Base != "IInspectable" &&
           Base.find('.') == std::string::npos && !CurNamespace.empty()) {
    Base = (CurNamespace + "." + Base).str();
  }
  for (int I = 0; I < PointerDepth; ++I)
    Base += "*";
  return Base;
}

std::string MethodDecl::getEffectiveName() const {
  if (Attrs.has("propget"))
    return "get_" + Name;
  if (Attrs.has("propput"))
    return "put_" + Name;
  if (Attrs.has("propputref"))
    return "putref_" + Name;
  return Name;
}

bool MIDLUnit::hasObjectInterfaces() const {
  for (const auto &I : Interfaces)
    if (!I.IsForwardDecl && I.isObjectInterface())
      return true;
  for (const auto &L : Libraries)
    for (const auto &I : L.Interfaces)
      if (!I.IsForwardDecl && I.isObjectInterface())
        return true;
  return !RuntimeClasses.empty();
}

bool MIDLUnit::hasRpcInterfaces() const {
  for (const auto &I : Interfaces)
    if (!I.IsForwardDecl && !I.isObjectInterface())
      return true;
  return false;
}

const InterfaceDecl *MIDLUnit::findInterface(StringRef Name) const {
  for (const auto &I : Interfaces)
    if (!I.IsForwardDecl && I.Name == Name)
      return &I;
  for (const auto &L : Libraries)
    for (const auto &I : L.Interfaces)
      if (!I.IsForwardDecl && I.Name == Name)
        return &I;
  return nullptr;
}

//===----------------------------------------------------------------------===//
// IDL Lexer
//===----------------------------------------------------------------------===//

namespace {

enum class TokKind {
  Eof,
  Ident,
  Number,
  String,
  Char,
  LBracket,
  RBracket,
  LParen,
  RParen,
  LBrace,
  RBrace,
  Semi,
  Colon,
  ColonColon,
  Comma,
  Dot,
  Star,
  Amp,
  Equal,
  Less,
  Greater,
  Plus,
  Minus,
  Slash,
  Percent,
  Pipe,
  Caret,
  Tilde,
  Bang,
  Question,
  ShiftLeft,
  ShiftRight,
};

struct Token {
  TokKind Kind = TokKind::Eof;
  std::string Text;
  SourceLoc Loc;
};

class Lexer {
public:
  Lexer(StringRef Src, StringRef File) : Src(Src), CurFile(File.str()) {}

  Expected<std::vector<Token>> tokenize() {
    std::vector<Token> Tokens;
    while (Pos < Src.size()) {
      skipWhitespaceAndComments();
      if (Pos >= Src.size())
        break;

      // Preprocessor line directives (#line N "file" or # N "file")
      if (Src[Pos] == '#' && AtLineStart) {
        parseLineDirective();
        continue;
      }

      AtLineStart = false;
      SourceLoc Loc{CurFile, Line, Col};
      char C = Src[Pos];

      // Wide string / char prefix
      if (C == 'L' && Pos + 1 < Src.size() &&
          (Src[Pos + 1] == '"' || Src[Pos + 1] == '\'')) {
        advance();
        C = Src[Pos];
      }

      if (C == '"') {
        auto S = lexString(Loc);
        if (!S)
          return S.takeError();
        Tokens.push_back({TokKind::String, std::move(*S), Loc});
        continue;
      }
      if (C == '\'') {
        auto Ch = lexChar(Loc);
        if (!Ch)
          return Ch.takeError();
        Tokens.push_back({TokKind::Char, std::move(*Ch), Loc});
        continue;
      }
      if (std::isalpha(static_cast<unsigned char>(C)) || C == '_') {
        size_t Start = Pos;
        while (Pos < Src.size() &&
               (std::isalnum(static_cast<unsigned char>(Src[Pos])) ||
                Src[Pos] == '_'))
          advance();
        Tokens.push_back(
            {TokKind::Ident, Src.slice(Start, Pos).str(), Loc});
        continue;
      }
      if (std::isdigit(static_cast<unsigned char>(C))) {
        size_t Start = Pos;
        while (Pos < Src.size() &&
               (std::isalnum(static_cast<unsigned char>(Src[Pos])) ||
                Src[Pos] == '.'))
          advance();
        Tokens.push_back(
            {TokKind::Number, Src.slice(Start, Pos).str(), Loc});
        continue;
      }

      // Two-character tokens
      if (Pos + 1 < Src.size()) {
        char N = Src[Pos + 1];
        if (C == ':' && N == ':') {
          advance();
          advance();
          Tokens.push_back({TokKind::ColonColon, "::", Loc});
          continue;
        }
        if (C == '<' && N == '<') {
          advance();
          advance();
          Tokens.push_back({TokKind::ShiftLeft, "<<", Loc});
          continue;
        }
        if (C == '>' && N == '>') {
          advance();
          advance();
          Tokens.push_back({TokKind::ShiftRight, ">>", Loc});
          continue;
        }
      }

      advance();
      TokKind K = TokKind::Eof;
      switch (C) {
      case '[': K = TokKind::LBracket; break;
      case ']': K = TokKind::RBracket; break;
      case '(': K = TokKind::LParen; break;
      case ')': K = TokKind::RParen; break;
      case '{': K = TokKind::LBrace; break;
      case '}': K = TokKind::RBrace; break;
      case ';': K = TokKind::Semi; break;
      case ':': K = TokKind::Colon; break;
      case ',': K = TokKind::Comma; break;
      case '.': K = TokKind::Dot; break;
      case '*': K = TokKind::Star; break;
      case '&': K = TokKind::Amp; break;
      case '=': K = TokKind::Equal; break;
      case '<': K = TokKind::Less; break;
      case '>': K = TokKind::Greater; break;
      case '+': K = TokKind::Plus; break;
      case '-': K = TokKind::Minus; break;
      case '/': K = TokKind::Slash; break;
      case '%': K = TokKind::Percent; break;
      case '|': K = TokKind::Pipe; break;
      case '^': K = TokKind::Caret; break;
      case '~': K = TokKind::Tilde; break;
      case '!': K = TokKind::Bang; break;
      case '?': K = TokKind::Question; break;
      default:
        return createStringError(inconvertibleErrorCode(),
                                 formatv("{0}:{1}:{2}: error: unexpected character '{3}'",
                                         Loc.File, Loc.Line, Loc.Col, C));
      }
      Tokens.push_back({K, std::string(1, C), Loc});
    }
    Tokens.push_back({TokKind::Eof, "", {CurFile, Line, Col}});
    return Tokens;
  }

private:
  StringRef Src;
  std::string CurFile;
  size_t Pos = 0;
  unsigned Line = 1;
  unsigned Col = 1;
  bool AtLineStart = true;

  void advance() {
    if (Pos < Src.size()) {
      if (Src[Pos] == '\n') {
        ++Line;
        Col = 1;
        AtLineStart = true;
      } else {
        ++Col;
      }
      ++Pos;
    }
  }

  void skipWhitespaceAndComments() {
    while (Pos < Src.size()) {
      char C = Src[Pos];
      if (C == ' ' || C == '\t' || C == '\r' || C == '\n' || C == '\f' ||
          C == '\v') {
        advance();
        continue;
      }
      if (C == '/' && Pos + 1 < Src.size() && Src[Pos + 1] == '/') {
        while (Pos < Src.size() && Src[Pos] != '\n')
          advance();
        continue;
      }
      if (C == '/' && Pos + 1 < Src.size() && Src[Pos + 1] == '*') {
        advance();
        advance();
        while (Pos + 1 < Src.size() &&
               !(Src[Pos] == '*' && Src[Pos + 1] == '/'))
          advance();
        if (Pos + 1 < Src.size()) {
          advance();
          advance();
        }
        continue;
      }
      break;
    }
  }

  void parseLineDirective() {
    // Skip '#'
    advance();
    size_t LineStart = Pos;
    while (Pos < Src.size() && Src[Pos] != '\n')
      advance();
    StringRef Dir = Src.slice(LineStart, Pos).trim();
    if (Dir.consume_front("line"))
      Dir = Dir.ltrim();
    unsigned NewLine = 0;
    size_t NumEnd = 0;
    while (NumEnd < Dir.size() &&
           std::isdigit(static_cast<unsigned char>(Dir[NumEnd])))
      ++NumEnd;
    if (NumEnd > 0 && !Dir.slice(0, NumEnd).getAsInteger(10, NewLine)) {
      Line = NewLine > 0 ? NewLine - 1 : 0;
      StringRef Rest = Dir.slice(NumEnd, Dir.size()).ltrim();
      if (Rest.starts_with("\"")) {
        size_t CloseQ = Rest.find('"', 1);
        if (CloseQ != StringRef::npos)
          CurFile = Rest.slice(1, CloseQ).str();
      }
    }
    if (Pos < Src.size() && Src[Pos] == '\n')
      advance();
  }

  Expected<std::string> lexString(const SourceLoc &Loc) {
    advance(); // opening '"'
    std::string Out;
    while (Pos < Src.size() && Src[Pos] != '"') {
      if (Src[Pos] == '\n')
        return createStringError(
            inconvertibleErrorCode(),
            formatv("{0}:{1}:{2}: error: unterminated string literal",
                    Loc.File, Loc.Line, Loc.Col));
      if (Src[Pos] == '\\' && Pos + 1 < Src.size()) {
        advance();
        char Esc = Src[Pos];
        advance();
        switch (Esc) {
        case 'n': Out.push_back('\n'); break;
        case 'r': Out.push_back('\r'); break;
        case 't': Out.push_back('\t'); break;
        case '\\': Out.push_back('\\'); break;
        case '"': Out.push_back('"'); break;
        case '\'': Out.push_back('\''); break;
        case '0': Out.push_back('\0'); break;
        default: Out.push_back(Esc); break;
        }
      } else {
        Out.push_back(Src[Pos]);
        advance();
      }
    }
    if (Pos >= Src.size())
      return createStringError(
          inconvertibleErrorCode(),
          formatv("{0}:{1}:{2}: error: unterminated string literal",
                  Loc.File, Loc.Line, Loc.Col));
    advance(); // closing '"'
    return Out;
  }

  Expected<std::string> lexChar(const SourceLoc &Loc) {
    advance(); // opening '\''
    std::string Out;
    while (Pos < Src.size() && Src[Pos] != '\'') {
      if (Src[Pos] == '\\' && Pos + 1 < Src.size()) {
        Out.push_back(Src[Pos]);
        advance();
      }
      Out.push_back(Src[Pos]);
      advance();
    }
    if (Pos >= Src.size())
      return createStringError(
          inconvertibleErrorCode(),
          formatv("{0}:{1}:{2}: error: unterminated character literal",
                  Loc.File, Loc.Line, Loc.Col));
    advance();
    return Out;
  }
};

//===----------------------------------------------------------------------===//
// Recursive-Descent IDL Parser
//===----------------------------------------------------------------------===//

class Parser {
public:
  Parser(std::vector<Token> Toks, StringRef File, const MidlOptions &Opts)
      : Toks(std::move(Toks)), Opts(Opts) {
    Unit.SourceFile = File.str();
  }

  Expected<MIDLUnit> parse() {
    while (!at(TokKind::Eof)) {
      if (Error E = parseTopLevelItem(/*InLibrary=*/nullptr))
        return std::move(E);
    }
    (void)Opts;
    return std::move(Unit);
  }

private:
  std::vector<Token> Toks;
  size_t Idx = 0;
  const MidlOptions &Opts;
  MIDLUnit Unit;
  std::string CurNamespace;
  StringMap<int64_t> ConstValues;

  const Token &cur() const { return Toks[Idx]; }
  const Token &peek(size_t Offset) const {
    return (Idx + Offset < Toks.size()) ? Toks[Idx + Offset] : Toks.back();
  }
  bool at(TokKind K) const { return cur().Kind == K; }
  bool atIdent(StringRef S) const {
    return cur().Kind == TokKind::Ident && cur().Text == S;
  }
  Token consume() {
    Token T = cur();
    if (Idx + 1 < Toks.size())
      ++Idx;
    return T;
  }
  bool match(TokKind K) {
    if (at(K)) {
      consume();
      return true;
    }
    return false;
  }
  bool matchIdent(StringRef S) {
    if (atIdent(S)) {
      consume();
      return true;
    }
    return false;
  }

  Error errorHere(const Twine &Msg) const {
    const SourceLoc &L = cur().Loc;
    return createStringError(
        inconvertibleErrorCode(),
        formatv("{0}:{1}:{2}: error: {3}", L.File, L.Line, L.Col, Msg.str()));
  }

  Error expect(TokKind K, StringRef What) {
    if (at(K)) {
      consume();
      return Error::success();
    }
    return errorHere("expected " + What + ", got '" + cur().Text + "'");
  }

  void skipBalanced(TokKind Open, TokKind Close) {
    if (!match(Open))
      return;
    int Depth = 1;
    while (!at(TokKind::Eof) && Depth > 0) {
      if (at(Open))
        ++Depth;
      else if (at(Close))
        --Depth;
      consume();
    }
  }

  Expected<AttributeList> parseAttributes() {
    AttributeList List;
    while (match(TokKind::LBracket)) {
      while (!at(TokKind::RBracket) && !at(TokKind::Eof)) {
        if (!at(TokKind::Ident))
          return errorHere("expected attribute name");
        Attribute Attr;
        Attr.Loc = cur().Loc;
        Attr.Name = consume().Text;

        if (match(TokKind::LParen)) {
          // Parse comma-separated attribute arguments, carefully preserving
          // GUIDs (11111111-2222-...), dotted names, expressions, and strings.
          while (!at(TokKind::RParen) && !at(TokKind::Eof)) {
            std::string Arg;
            int ParenDepth = 0;
            while (!at(TokKind::Eof)) {
              if (ParenDepth == 0 &&
                  (at(TokKind::Comma) || at(TokKind::RParen)))
                break;
              if (at(TokKind::LParen))
                ++ParenDepth;
              else if (at(TokKind::RParen))
                --ParenDepth;
              Token T = consume();
              if (T.Kind == TokKind::String)
                Arg += T.Text;
              else
                Arg += T.Text;
            }
            Attr.Args.push_back(std::move(Arg));
            if (!match(TokKind::Comma))
              break;
          }
          if (Error E = expect(TokKind::RParen, "')' after attribute arguments"))
            return std::move(E);
        }
        List.Items.push_back(std::move(Attr));
        if (!match(TokKind::Comma))
          break;
      }
      if (Error E = expect(TokKind::RBracket, "']' after attribute list"))
        return std::move(E);
    }
    return List;
  }

  Expected<std::string> parseQualifiedName() {
    if (!at(TokKind::Ident))
      return errorHere("expected identifier");
    std::string Name = consume().Text;
    while (match(TokKind::Dot) || match(TokKind::ColonColon)) {
      if (!at(TokKind::Ident))
        return errorHere("expected identifier after '.' or '::'");
      Name += ".";
      Name += consume().Text;
    }
    return Name;
  }

  Expected<TypeRef> parseTypeRef() {
    TypeRef TR;
    // Leading qualifiers / storage / SAL-like specifiers
    bool KeepReading = true;
    while (KeepReading) {
      KeepReading = false;
      if (matchIdent("const")) {
        TR.IsConst = true;
        KeepReading = true;
      } else if (matchIdent("unsigned")) {
        TR.IsUnsigned = true;
        KeepReading = true;
      } else if (matchIdent("signed")) {
        TR.IsSigned = true;
        KeepReading = true;
      } else if (matchIdent("struct")) {
        TR.IsStructTag = true;
        KeepReading = true;
      } else if (matchIdent("enum")) {
        TR.IsEnumTag = true;
        KeepReading = true;
      } else if (matchIdent("union")) {
        TR.IsUnionTag = true;
        KeepReading = true;
      } else if (matchIdent("volatile") || matchIdent("far") ||
                 matchIdent("near") || matchIdent("__RPC_FAR") ||
                 matchIdent("MIDL_PASS")) {
        KeepReading = true;
      }
    }

    if (at(TokKind::Ident)) {
      auto QName = parseQualifiedName();
      if (!QName)
        return QName.takeError();
      TR.BaseName = std::move(*QName);

      // Handle multi-word C integer types: "long long", "short int", "long int",
      // "__int64", "unsigned long", etc.
      if (TR.BaseName == "long" && (atIdent("long") || atIdent("int"))) {
        TR.BaseName += " ";
        TR.BaseName += consume().Text;
      } else if (TR.BaseName == "short" && atIdent("int")) {
        TR.BaseName += " ";
        TR.BaseName += consume().Text;
      }
    } else if (TR.IsUnsigned || TR.IsSigned) {
      TR.BaseName = "int";
    } else {
      return errorHere("expected type name");
    }

    // Optional trailing const (e.g. "long const *")
    if (matchIdent("const"))
      TR.IsConst = true;

    // Optional generic arguments: IVector<Int32>
    if (match(TokKind::Less)) {
      while (!at(TokKind::Greater) && !at(TokKind::Eof)) {
        auto Arg = parseTypeRef();
        if (!Arg)
          return Arg.takeError();
        TR.GenericArgs.push_back(std::move(*Arg));
        if (!match(TokKind::Comma))
          break;
      }
      if (Error E = expect(TokKind::Greater, "'>' after generic type arguments"))
        return std::move(E);
    }

    // Pointer stars (and pointer-level const/attributes)
    while (at(TokKind::Star) || at(TokKind::LBracket)) {
      if (match(TokKind::Star)) {
        ++TR.PointerDepth;
        matchIdent("const");
      } else if (at(TokKind::LBracket)) {
        // Inline pointer attributes like [unique] *
        auto Ignored = parseAttributes();
        if (!Ignored)
          return Ignored.takeError();
      }
    }
    return TR;
  }

  Expected<int64_t> parseConstExpr() {
    return parseBitOr();
  }

  Expected<int64_t> parseBitOr() {
    auto LHS = parseBitXor();
    if (!LHS)
      return LHS.takeError();
    int64_t Val = *LHS;
    while (match(TokKind::Pipe)) {
      auto RHS = parseBitXor();
      if (!RHS)
        return RHS.takeError();
      Val |= *RHS;
    }
    return Val;
  }

  Expected<int64_t> parseBitXor() {
    auto LHS = parseBitAnd();
    if (!LHS)
      return LHS.takeError();
    int64_t Val = *LHS;
    while (match(TokKind::Caret)) {
      auto RHS = parseBitAnd();
      if (!RHS)
        return RHS.takeError();
      Val ^= *RHS;
    }
    return Val;
  }

  Expected<int64_t> parseBitAnd() {
    auto LHS = parseShift();
    if (!LHS)
      return LHS.takeError();
    int64_t Val = *LHS;
    while (match(TokKind::Amp)) {
      auto RHS = parseShift();
      if (!RHS)
        return RHS.takeError();
      Val &= *RHS;
    }
    return Val;
  }

  Expected<int64_t> parseShift() {
    auto LHS = parseAdd();
    if (!LHS)
      return LHS.takeError();
    int64_t Val = *LHS;
    while (at(TokKind::ShiftLeft) || at(TokKind::ShiftRight)) {
      bool IsLeft = consume().Kind == TokKind::ShiftLeft;
      auto RHS = parseAdd();
      if (!RHS)
        return RHS.takeError();
      Val = IsLeft ? (Val << *RHS) : (Val >> *RHS);
    }
    return Val;
  }

  Expected<int64_t> parseAdd() {
    auto LHS = parseMul();
    if (!LHS)
      return LHS.takeError();
    int64_t Val = *LHS;
    while (at(TokKind::Plus) || at(TokKind::Minus)) {
      bool IsAdd = consume().Kind == TokKind::Plus;
      auto RHS = parseMul();
      if (!RHS)
        return RHS.takeError();
      Val = IsAdd ? (Val + *RHS) : (Val - *RHS);
    }
    return Val;
  }

  Expected<int64_t> parseMul() {
    auto LHS = parseUnary();
    if (!LHS)
      return LHS.takeError();
    int64_t Val = *LHS;
    while (at(TokKind::Star) || at(TokKind::Slash) || at(TokKind::Percent)) {
      TokKind Op = consume().Kind;
      auto RHS = parseUnary();
      if (!RHS)
        return RHS.takeError();
      if (Op == TokKind::Star)
        Val *= *RHS;
      else if (Op == TokKind::Slash && *RHS != 0)
        Val /= *RHS;
      else if (Op == TokKind::Percent && *RHS != 0)
        Val %= *RHS;
    }
    return Val;
  }

  Expected<int64_t> parseUnary() {
    if (match(TokKind::Plus))
      return parseUnary();
    if (match(TokKind::Minus)) {
      auto V = parseUnary();
      if (!V)
        return V.takeError();
      return -*V;
    }
    if (match(TokKind::Tilde)) {
      auto V = parseUnary();
      if (!V)
        return V.takeError();
      return ~*V;
    }
    if (match(TokKind::LParen)) {
      auto V = parseConstExpr();
      if (!V)
        return V.takeError();
      if (Error E = expect(TokKind::RParen, "')' in constant expression"))
        return std::move(E);
      return V;
    }
    if (at(TokKind::Number)) {
      std::string NumText = consume().Text;
      StringRef S = NumText;
      while (!S.empty() &&
             (S.back() == 'u' || S.back() == 'U' || S.back() == 'l' ||
              S.back() == 'L'))
        S = S.drop_back();
      int64_t Val = 0;
      uint64_t UVal = 0;
      if (!S.getAsInteger(0, Val))
        return Val;
      if (!S.getAsInteger(0, UVal))
        return static_cast<int64_t>(UVal);
      return errorHere("invalid integer literal '" + S + "'");
    }
    if (at(TokKind::Ident)) {
      std::string Name = consume().Text;
      auto It = ConstValues.find(Name);
      if (It != ConstValues.end())
        return It->second;
      return 0;
    }
    return errorHere("expected constant expression");
  }

  Error parseTopLevelItem(LibraryDecl *InLib) {
    // Allow stray semicolons.
    if (match(TokKind::Semi))
      return Error::success();

    // import "foo.idl";
    if (matchIdent("import")) {
      do {
        if (!at(TokKind::String))
          return errorHere("expected string literal after 'import'");
        Unit.Imports.push_back(consume().Text);
      } while (match(TokKind::Comma));
      return expect(TokKind::Semi, "';' after import");
    }

    // importlib("stdole2.tlb");
    if (matchIdent("importlib")) {
      if (Error E = expect(TokKind::LParen, "'(' after importlib"))
        return E;
      if (!at(TokKind::String))
        return errorHere("expected string literal in importlib");
      std::string Lib = consume().Text;
      if (Error E = expect(TokKind::RParen, "')' after importlib"))
        return E;
      match(TokKind::Semi);
      if (InLib)
        InLib->ImportLibs.push_back(std::move(Lib));
      return Error::success();
    }

    // cpp_quote("...")
    if (matchIdent("cpp_quote")) {
      SourceLoc Loc = cur().Loc;
      if (Error E = expect(TokKind::LParen, "'(' after cpp_quote"))
        return E;
      if (!at(TokKind::String))
        return errorHere("expected string literal in cpp_quote");
      std::string Text = consume().Text;
      if (Error E = expect(TokKind::RParen, "')' after cpp_quote"))
        return E;
      match(TokKind::Semi);
      Unit.CppQuotes.push_back({std::move(Text), Loc});
      Unit.Order.push_back({TopLevelKind::CppQuote, Unit.CppQuotes.size() - 1});
      return Error::success();
    }

    // namespace Foo.Bar { ... }
    if (matchIdent("namespace")) {
      auto NS = parseQualifiedName();
      if (!NS)
        return NS.takeError();
      if (Error E = expect(TokKind::LBrace, "'{' after namespace"))
        return E;
      std::string SavedNS = CurNamespace;
      CurNamespace = CurNamespace.empty() ? *NS : (CurNamespace + "." + *NS);
      while (!at(TokKind::RBrace) && !at(TokKind::Eof)) {
        if (Error E = parseTopLevelItem(InLib))
          return E;
      }
      CurNamespace = std::move(SavedNS);
      if (Error E = expect(TokKind::RBrace, "'}' closing namespace"))
        return E;
      match(TokKind::Semi);
      return Error::success();
    }

    // declare { ... } (MIDL 3.0 parameterized interface declarations)
    if (matchIdent("declare")) {
      skipBalanced(TokKind::LBrace, TokKind::RBrace);
      match(TokKind::Semi);
      return Error::success();
    }

    // Parse leading attributes [ ... ]
    auto AttrsOrErr = parseAttributes();
    if (!AttrsOrErr)
      return AttrsOrErr.takeError();
    AttributeList Attrs = std::move(*AttrsOrErr);

    if (at(TokKind::Eof))
      return Error::success();

    if (atIdent("typedef"))
      return parseTypedef(std::move(Attrs), InLib);
    if (atIdent("enum"))
      return parseEnum(std::move(Attrs), /*IsTypedef=*/false, InLib);
    if (atIdent("struct") || atIdent("union"))
      return parseStruct(std::move(Attrs), /*IsTypedef=*/false, InLib);
    if (atIdent("const"))
      return parseConst(std::move(Attrs), InLib);
    if (atIdent("interface") || atIdent("dispinterface"))
      return parseInterface(std::move(Attrs), InLib);
    if (atIdent("coclass"))
      return parseCoClass(std::move(Attrs), InLib);
    if (atIdent("runtimeclass"))
      return parseRuntimeClass(std::move(Attrs));
    if (atIdent("delegate"))
      return parseDelegate(std::move(Attrs));
    if (atIdent("apicontract"))
      return parseApiContract(std::move(Attrs));
    if (atIdent("attribute")) {
      consume();
      if (at(TokKind::Ident))
        consume();
      skipBalanced(TokKind::LBrace, TokKind::RBrace);
      match(TokKind::Semi);
      return Error::success();
    }
    if (atIdent("module"))
      return parseModule(std::move(Attrs), InLib);
    if (atIdent("library"))
      return parseLibrary(std::move(Attrs));

    return errorHere("unexpected token '" + cur().Text + "' at top level");
  }

  Error parseTypedef(AttributeList Attrs, LibraryDecl *InLib) {
    SourceLoc Loc = consume().Loc; // 'typedef'
    auto ExtraAttrs = parseAttributes();
    if (!ExtraAttrs)
      return ExtraAttrs.takeError();
    Attrs.Items.insert(Attrs.Items.end(), ExtraAttrs->Items.begin(),
                       ExtraAttrs->Items.end());

    if (atIdent("enum"))
      return parseEnum(std::move(Attrs), /*IsTypedef=*/true, InLib);
    if (atIdent("struct") || atIdent("union"))
      return parseStruct(std::move(Attrs), /*IsTypedef=*/true, InLib);

    auto Underlying = parseTypeRef();
    if (!Underlying)
      return Underlying.takeError();
    if (!at(TokKind::Ident))
      return errorHere("expected typedef alias name");
    std::string Alias = consume().Text;
    if (match(TokKind::LBracket)) {
      Underlying->IsArray = true;
      while (!at(TokKind::RBracket) && !at(TokKind::Eof))
        Underlying->ArraySizeExpr += consume().Text;
      if (Error E = expect(TokKind::RBracket, "']'"))
        return E;
    }
    if (Error E = expect(TokKind::Semi, "';' after typedef"))
      return E;

    TypedefDecl TD{std::move(Attrs), std::move(*Underlying), std::move(Alias),
                   CurNamespace, Loc};
    if (InLib) {
      InLib->Typedefs.push_back(std::move(TD));
    } else {
      Unit.Typedefs.push_back(std::move(TD));
      Unit.Order.push_back({TopLevelKind::Typedef, Unit.Typedefs.size() - 1});
    }
    return Error::success();
  }

  Error parseEnum(AttributeList Attrs, bool IsTypedef, LibraryDecl *InLib) {
    SourceLoc Loc = consume().Loc; // 'enum'
    EnumDecl ED;
    ED.Attrs = std::move(Attrs);
    ED.Namespace = CurNamespace;
    ED.Loc = Loc;

    if (at(TokKind::Ident))
      ED.Name = consume().Text;

    // Optional underlying type (e.g. "enum Foo : uint")
    if (match(TokKind::Colon)) {
      auto Ignored = parseTypeRef();
      if (!Ignored)
        return Ignored.takeError();
    }

    if (Error E = expect(TokKind::LBrace, "'{' in enum"))
      return E;

    int64_t NextVal = 0;
    while (!at(TokKind::RBrace) && !at(TokKind::Eof)) {
      auto EnumAttrs = parseAttributes();
      if (!EnumAttrs)
        return EnumAttrs.takeError();
      if (!at(TokKind::Ident))
        return errorHere("expected enumerator name");
      EnumeratorDecl Ev;
      Ev.Loc = cur().Loc;
      Ev.Name = consume().Text;
      if (match(TokKind::Equal)) {
        auto ValOrErr = parseConstExpr();
        if (!ValOrErr)
          return ValOrErr.takeError();
        Ev.Value = *ValOrErr;
        Ev.HasExplicitValue = true;
        NextVal = Ev.Value + 1;
      } else {
        Ev.Value = NextVal++;
      }
      ConstValues[Ev.Name] = Ev.Value;
      ED.Values.push_back(std::move(Ev));
      if (!match(TokKind::Comma))
        break;
    }

    if (Error E = expect(TokKind::RBrace, "'}' closing enum"))
      return E;

    if (IsTypedef) {
      if (at(TokKind::Ident))
        ED.TypedefName = consume().Text;
      // Handle optional pointer typedef alias like ", *PMyEnum"
      while (match(TokKind::Comma)) {
        while (match(TokKind::Star))
          ;
        if (at(TokKind::Ident))
          consume();
      }
    }
    if (Error E = expect(TokKind::Semi, "';' after enum"))
      return E;

    if (InLib) {
      InLib->Enums.push_back(std::move(ED));
    } else {
      Unit.Enums.push_back(std::move(ED));
      Unit.Order.push_back({TopLevelKind::Enum, Unit.Enums.size() - 1});
    }
    return Error::success();
  }

  Error parseStruct(AttributeList Attrs, bool IsTypedef, LibraryDecl *InLib) {
    Token Kw = consume(); // 'struct' or 'union'
    StructDecl SD;
    SD.Attrs = std::move(Attrs);
    SD.IsUnion = (Kw.Text == "union");
    SD.Namespace = CurNamespace;
    SD.Loc = Kw.Loc;

    if (at(TokKind::Ident))
      SD.Name = consume().Text;

    // Forward struct declaration: "struct Foo;"
    if (!IsTypedef && match(TokKind::Semi))
      return Error::success();

    if (Error E = expect(TokKind::LBrace, "'{' in struct/union"))
      return E;

    while (!at(TokKind::RBrace) && !at(TokKind::Eof)) {
      auto FAttrs = parseAttributes();
      if (!FAttrs)
        return FAttrs.takeError();
      auto FType = parseTypeRef();
      if (!FType)
        return FType.takeError();
      if (!at(TokKind::Ident))
        return errorHere("expected field name in struct");
      FieldDecl FD;
      FD.Attrs = std::move(*FAttrs);
      FD.Type = std::move(*FType);
      FD.Loc = cur().Loc;
      FD.Name = consume().Text;
      if (match(TokKind::LBracket)) {
        FD.Type.IsArray = true;
        while (!at(TokKind::RBracket) && !at(TokKind::Eof))
          FD.Type.ArraySizeExpr += consume().Text;
        if (Error E = expect(TokKind::RBracket, "']'"))
          return E;
      }
      if (Error E = expect(TokKind::Semi, "';' after struct field"))
        return E;
      SD.Fields.push_back(std::move(FD));
    }

    if (Error E = expect(TokKind::RBrace, "'}' closing struct"))
      return E;

    if (IsTypedef) {
      if (at(TokKind::Ident))
        SD.TypedefName = consume().Text;
      while (match(TokKind::Comma)) {
        while (match(TokKind::Star))
          ;
        if (at(TokKind::Ident))
          consume();
      }
    }
    if (Error E = expect(TokKind::Semi, "';' after struct"))
      return E;

    if (InLib) {
      InLib->Structs.push_back(std::move(SD));
    } else {
      Unit.Structs.push_back(std::move(SD));
      Unit.Order.push_back({TopLevelKind::Struct, Unit.Structs.size() - 1});
    }
    return Error::success();
  }

  Error parseConst(AttributeList Attrs, LibraryDecl *InLib) {
    SourceLoc Loc = consume().Loc; // 'const'
    auto TR = parseTypeRef();
    if (!TR)
      return TR.takeError();
    if (!at(TokKind::Ident))
      return errorHere("expected constant name");
    std::string Name = consume().Text;
    if (Error E = expect(TokKind::Equal, "'=' in const declaration"))
      return E;
    std::string Expr;
    while (!at(TokKind::Semi) && !at(TokKind::Eof)) {
      Token T = consume();
      if (T.Kind == TokKind::String)
        Expr += "\"" + T.Text + "\"";
      else
        Expr += T.Text;
    }
    if (Error E = expect(TokKind::Semi, "';' after const declaration"))
      return E;

    ConstDecl CD{std::move(Attrs), std::move(*TR), std::move(Name),
                 std::move(Expr), CurNamespace, Loc};
    if (InLib) {
      InLib->Constants.push_back(std::move(CD));
    } else {
      Unit.Constants.push_back(std::move(CD));
      Unit.Order.push_back({TopLevelKind::Const, Unit.Constants.size() - 1});
    }
    return Error::success();
  }

  Expected<std::vector<ParamDecl>> parseParamList() {
    std::vector<ParamDecl> Params;
    if (Error E = expect(TokKind::LParen, "'(' for parameter list"))
      return std::move(E);

    while (!at(TokKind::RParen) && !at(TokKind::Eof)) {
      // Handle "(void)"
      if (atIdent("void") && peek(1).Kind == TokKind::RParen) {
        consume();
        break;
      }
      auto PAttrs = parseAttributes();
      if (!PAttrs)
        return PAttrs.takeError();
      auto PType = parseTypeRef();
      if (!PType)
        return PType.takeError();

      ParamDecl P;
      P.Attrs = std::move(*PAttrs);
      P.Type = std::move(*PType);
      P.Loc = cur().Loc;
      if (at(TokKind::Ident)) {
        P.Name = consume().Text;
      } else {
        P.Name = "p" + std::to_string(Params.size());
      }
      if (match(TokKind::LBracket)) {
        P.Type.IsArray = true;
        while (!at(TokKind::RBracket) && !at(TokKind::Eof))
          P.Type.ArraySizeExpr += consume().Text;
        if (Error E = expect(TokKind::RBracket, "']'"))
          return std::move(E);
      }
      Params.push_back(std::move(P));
      if (!match(TokKind::Comma))
        break;
    }
    if (Error E = expect(TokKind::RParen, "')' closing parameter list"))
      return std::move(E);
    return Params;
  }

  Error parseInterface(AttributeList Attrs, LibraryDecl *InLib) {
    Token Kw = consume(); // 'interface' or 'dispinterface'
    InterfaceDecl ID;
    ID.Attrs = std::move(Attrs);
    ID.IsDispInterface = (Kw.Text == "dispinterface");
    ID.Namespace = CurNamespace;
    ID.Loc = Kw.Loc;

    if (!at(TokKind::Ident))
      return errorHere("expected interface name");
    ID.Name = consume().Text;

    // Optional base interface(s): ": IUnknown"
    if (match(TokKind::Colon)) {
      auto Base = parseQualifiedName();
      if (!Base)
        return Base.takeError();
      ID.BaseName = std::move(*Base);
      // Skip additional requires interfaces in WinRT (e.g. ": IBase, IOther")
      while (match(TokKind::Comma)) {
        auto Extra = parseQualifiedName();
        if (!Extra)
          return Extra.takeError();
      }
    }

    // Forward declaration: "interface IFoo;"
    if (match(TokKind::Semi)) {
      ID.IsForwardDecl = true;
      if (InLib)
        InLib->Interfaces.push_back(std::move(ID));
      else {
        Unit.Interfaces.push_back(std::move(ID));
        Unit.Order.push_back(
            {TopLevelKind::Interface, Unit.Interfaces.size() - 1});
      }
      return Error::success();
    }

    if (Error E = expect(TokKind::LBrace, "'{' in interface body"))
      return E;

    bool InDispProps = false;
    while (!at(TokKind::RBrace) && !at(TokKind::Eof)) {
      if (match(TokKind::Semi))
        continue;
      if (ID.IsDispInterface && atIdent("properties") &&
          peek(1).Kind == TokKind::Colon) {
        consume();
        consume();
        InDispProps = true;
        continue;
      }
      if (ID.IsDispInterface && atIdent("methods") &&
          peek(1).Kind == TokKind::Colon) {
        consume();
        consume();
        InDispProps = false;
        continue;
      }
      if (ID.IsDispInterface && matchIdent("interface")) {
        auto Ref = parseQualifiedName();
        if (!Ref)
          return Ref.takeError();
        ID.BaseName = std::move(*Ref);
        match(TokKind::Semi);
        continue;
      }
      if (atIdent("cpp_quote")) {
        if (Error E = parseTopLevelItem(InLib))
          return E;
        continue;
      }

      auto MAttrs = parseAttributes();
      if (!MAttrs)
        return MAttrs.takeError();

      if (atIdent("typedef")) {
        if (Error E = parseTypedef(std::move(*MAttrs), InLib))
          return E;
        continue;
      }
      if (atIdent("const")) {
        if (Error E = parseConst(std::move(*MAttrs), InLib))
          return E;
        continue;
      }
      if (matchIdent("event")) {
        auto HandlerType = parseTypeRef();
        if (!HandlerType)
          return HandlerType.takeError();
        if (!at(TokKind::Ident))
          return errorHere("expected event name");
        EventDecl Ev{std::move(*MAttrs), std::move(*HandlerType),
                     consume().Text, cur().Loc};
        if (Error E = expect(TokKind::Semi, "';' after event"))
          return E;
        ID.Events.push_back(std::move(Ev));
        continue;
      }

      auto RetType = parseTypeRef();
      if (!RetType)
        return RetType.takeError();

      // Skip optional calling convention (__stdcall / STDMETHODCALLTYPE)
      if (atIdent("__stdcall") || atIdent("__cdecl") ||
          atIdent("STDMETHODCALLTYPE"))
        consume();

      if (!at(TokKind::Ident))
        return errorHere("expected method or property name in interface");
      SourceLoc MLoc = cur().Loc;
      std::string MName = consume().Text;

      if (InDispProps && match(TokKind::Semi)) {
        ID.DispProperties.push_back(
            {std::move(*MAttrs), std::move(*RetType), std::move(MName), MLoc});
        continue;
      }

      // MIDL 3.0 interface property: "Type Name { get; set; };" or "Type Name;"
      if (at(TokKind::LBrace) || at(TokKind::Semi)) {
        PropertyDecl PD;
        PD.Attrs = std::move(*MAttrs);
        PD.Type = std::move(*RetType);
        PD.Name = std::move(MName);
        PD.Loc = MLoc;
        if (match(TokKind::LBrace)) {
          PD.HasGetter = false;
          PD.HasSetter = false;
          while (!at(TokKind::RBrace) && !at(TokKind::Eof)) {
            if (matchIdent("get"))
              PD.HasGetter = true;
            else if (matchIdent("set"))
              PD.HasSetter = true;
            else
              consume();
            match(TokKind::Semi);
          }
          if (Error E = expect(TokKind::RBrace, "'}' closing property"))
            return E;
          match(TokKind::Semi);
        } else {
          consume(); // ';' -> read-write property
          PD.HasGetter = true;
          PD.HasSetter = true;
        }
        ID.Properties.push_back(std::move(PD));
        continue;
      }

      auto Params = parseParamList();
      if (!Params)
        return Params.takeError();
      if (Error E = expect(TokKind::Semi, "';' after method declaration"))
        return E;

      MethodDecl MD;
      MD.Attrs = std::move(*MAttrs);
      MD.ReturnType = std::move(*RetType);
      MD.Name = std::move(MName);
      MD.Params = std::move(*Params);
      MD.Loc = MLoc;
      ID.Methods.push_back(std::move(MD));
    }

    if (Error E = expect(TokKind::RBrace, "'}' closing interface"))
      return E;
    match(TokKind::Semi);

    if (InLib) {
      InLib->Interfaces.push_back(std::move(ID));
    } else {
      Unit.Interfaces.push_back(std::move(ID));
      Unit.Order.push_back(
          {TopLevelKind::Interface, Unit.Interfaces.size() - 1});
    }
    return Error::success();
  }

  Error parseCoClass(AttributeList Attrs, LibraryDecl *InLib) {
    SourceLoc Loc = consume().Loc; // 'coclass'
    CoClassDecl CC;
    CC.Attrs = std::move(Attrs);
    CC.Namespace = CurNamespace;
    CC.Loc = Loc;
    if (!at(TokKind::Ident))
      return errorHere("expected coclass name");
    CC.Name = consume().Text;

    if (Error E = expect(TokKind::LBrace, "'{' in coclass"))
      return E;
    while (!at(TokKind::RBrace) && !at(TokKind::Eof)) {
      if (match(TokKind::Semi))
        continue;
      auto RAttrs = parseAttributes();
      if (!RAttrs)
        return RAttrs.takeError();
      bool IsDisp = false;
      if (matchIdent("interface")) {
        IsDisp = false;
      } else if (matchIdent("dispinterface")) {
        IsDisp = true;
      } else {
        return errorHere("expected 'interface' or 'dispinterface' in coclass");
      }
      auto IName = parseQualifiedName();
      if (!IName)
        return IName.takeError();
      if (Error E = expect(TokKind::Semi, "';' after coclass interface"))
        return E;
      CC.Interfaces.push_back({std::move(*RAttrs), std::move(*IName), IsDisp});
    }
    if (Error E = expect(TokKind::RBrace, "'}' closing coclass"))
      return E;
    match(TokKind::Semi);

    if (InLib) {
      InLib->CoClasses.push_back(std::move(CC));
    } else {
      Unit.CoClasses.push_back(std::move(CC));
      Unit.Order.push_back({TopLevelKind::CoClass, Unit.CoClasses.size() - 1});
    }
    return Error::success();
  }

  Error parseRuntimeClass(AttributeList Attrs) {
    SourceLoc Loc = consume().Loc; // 'runtimeclass'
    RuntimeClassDecl RC;
    RC.Attrs = std::move(Attrs);
    RC.Namespace = CurNamespace;
    RC.Loc = Loc;

    if (!at(TokKind::Ident))
      return errorHere("expected runtimeclass name");
    RC.Name = consume().Text;

    // Optional base class / implemented interfaces in MIDL 3.0:
    // "runtimeclass Foo : Base, IBar"
    if (match(TokKind::Colon)) {
      auto First = parseQualifiedName();
      if (!First)
        return First.takeError();
      RC.BaseName = std::move(*First);
      while (match(TokKind::Comma)) {
        auto Itf = parseQualifiedName();
        if (!Itf)
          return Itf.takeError();
        RC.ImplementedInterfaces.push_back({{}, std::move(*Itf), false});
      }
    }

    if (match(TokKind::Semi)) {
      RC.IsForwardDecl = true;
      Unit.RuntimeClasses.push_back(std::move(RC));
      Unit.Order.push_back(
          {TopLevelKind::RuntimeClass, Unit.RuntimeClasses.size() - 1});
      return Error::success();
    }

    if (Error E = expect(TokKind::LBrace, "'{' in runtimeclass"))
      return E;

    while (!at(TokKind::RBrace) && !at(TokKind::Eof)) {
      if (match(TokKind::Semi))
        continue;
      auto MAttrs = parseAttributes();
      if (!MAttrs)
        return MAttrs.takeError();

      // MIDL 2.0 style: "[default] interface ISampleWidget;"
      if (matchIdent("interface")) {
        auto IName = parseQualifiedName();
        if (!IName)
          return IName.takeError();
        if (Error E = expect(TokKind::Semi, "';' after interface in runtimeclass"))
          return E;
        RC.ImplementedInterfaces.push_back(
            {std::move(*MAttrs), std::move(*IName), false});
        continue;
      }

      // MIDL 3.0 event: "event TypedEventHandler<...> Changed;"
      if (matchIdent("event")) {
        auto Handler = parseTypeRef();
        if (!Handler)
          return Handler.takeError();
        if (!at(TokKind::Ident))
          return errorHere("expected event name");
        EventDecl Ev{std::move(*MAttrs), std::move(*Handler), consume().Text,
                     cur().Loc};
        if (Error E = expect(TokKind::Semi, "';' after event"))
          return E;
        RC.Events.push_back(std::move(Ev));
        continue;
      }

      // Skip optional MIDL 3.0 member modifiers ("static", "overridable",
      // "protected", "unsealed")
      bool IsStatic = false;
      while (atIdent("static") || atIdent("overridable") ||
             atIdent("protected") || atIdent("unsealed")) {
        if (atIdent("static"))
          IsStatic = true;
        consume();
      }
      if (IsStatic)
        MAttrs->Items.push_back({"static", {}, cur().Loc});

      // MIDL 3.0 constructor: "ClassName(...);"
      if (atIdent(RC.Name) && peek(1).Kind == TokKind::LParen) {
        SourceLoc CLoc = cur().Loc;
        std::string CName = consume().Text;
        auto Params = parseParamList();
        if (!Params)
          return Params.takeError();
        if (Error E = expect(TokKind::Semi, "';' after constructor"))
          return E;
        MethodDecl Ctor;
        Ctor.Attrs = std::move(*MAttrs);
        Ctor.Name = std::move(CName);
        Ctor.Params = std::move(*Params);
        Ctor.IsConstructor = true;
        Ctor.Loc = CLoc;
        RC.Constructors.push_back(std::move(Ctor));
        continue;
      }

      // MIDL 3.0 method or property: "Type Name(...);" or "Type Name { get; set; };" or "Type Name;"
      auto MemberType = parseTypeRef();
      if (!MemberType)
        return MemberType.takeError();
      if (!at(TokKind::Ident))
        return errorHere("expected member name in runtimeclass");
      SourceLoc MLoc = cur().Loc;
      std::string MName = consume().Text;

      if (at(TokKind::LParen)) {
        auto Params = parseParamList();
        if (!Params)
          return Params.takeError();
        if (Error E = expect(TokKind::Semi, "';' after method"))
          return E;
        MethodDecl MD;
        MD.Attrs = std::move(*MAttrs);
        MD.ReturnType = std::move(*MemberType);
        MD.Name = std::move(MName);
        MD.Params = std::move(*Params);
        MD.Loc = MLoc;
        RC.Methods.push_back(std::move(MD));
      } else if (match(TokKind::LBrace)) {
        PropertyDecl PD;
        PD.Attrs = std::move(*MAttrs);
        PD.Type = std::move(*MemberType);
        PD.Name = std::move(MName);
        PD.HasGetter = false;
        PD.HasSetter = false;
        PD.Loc = MLoc;
        while (!at(TokKind::RBrace) && !at(TokKind::Eof)) {
          if (matchIdent("get"))
            PD.HasGetter = true;
          else if (matchIdent("set"))
            PD.HasSetter = true;
          else
            consume();
          match(TokKind::Semi);
        }
        if (Error E = expect(TokKind::RBrace, "'}' closing property"))
          return E;
        match(TokKind::Semi);
        RC.Properties.push_back(std::move(PD));
      } else if (match(TokKind::Semi)) {
        PropertyDecl PD;
        PD.Attrs = std::move(*MAttrs);
        PD.Type = std::move(*MemberType);
        PD.Name = std::move(MName);
        PD.HasGetter = true;
        PD.HasSetter = true;
        PD.Loc = MLoc;
        RC.Properties.push_back(std::move(PD));
      } else {
        return errorHere("expected '(', '{', or ';' after runtimeclass member");
      }
    }

    if (Error E = expect(TokKind::RBrace, "'}' closing runtimeclass"))
      return E;
    match(TokKind::Semi);

    Unit.RuntimeClasses.push_back(std::move(RC));
    Unit.Order.push_back(
        {TopLevelKind::RuntimeClass, Unit.RuntimeClasses.size() - 1});
    return Error::success();
  }

  Error parseDelegate(AttributeList Attrs) {
    SourceLoc Loc = consume().Loc; // 'delegate'
    auto RetType = parseTypeRef();
    if (!RetType)
      return RetType.takeError();
    if (!at(TokKind::Ident))
      return errorHere("expected delegate name");
    std::string Name = consume().Text;
    auto Params = parseParamList();
    if (!Params)
      return Params.takeError();
    if (Error E = expect(TokKind::Semi, "';' after delegate"))
      return E;
    Unit.Delegates.push_back({std::move(Attrs), std::move(*RetType),
                              std::move(Name), CurNamespace, std::move(*Params),
                              Loc});
    Unit.Order.push_back({TopLevelKind::Delegate, Unit.Delegates.size() - 1});
    return Error::success();
  }

  Error parseApiContract(AttributeList Attrs) {
    SourceLoc Loc = consume().Loc; // 'apicontract'
    if (!at(TokKind::Ident))
      return errorHere("expected apicontract name");
    std::string Name = consume().Text;
    if (at(TokKind::LBrace))
      skipBalanced(TokKind::LBrace, TokKind::RBrace);
    match(TokKind::Semi);
    Unit.ApiContracts.push_back({std::move(Attrs), std::move(Name),
                                 CurNamespace, Loc});
    Unit.Order.push_back(
        {TopLevelKind::ApiContract, Unit.ApiContracts.size() - 1});
    return Error::success();
  }

  Error parseModule(AttributeList Attrs, LibraryDecl *InLib) {
    SourceLoc Loc = consume().Loc; // 'module'
    ModuleDecl Mod;
    Mod.Attrs = std::move(Attrs);
    Mod.Loc = Loc;
    if (!at(TokKind::Ident))
      return errorHere("expected module name");
    Mod.Name = consume().Text;
    if (Error E = expect(TokKind::LBrace, "'{' in module"))
      return E;
    while (!at(TokKind::RBrace) && !at(TokKind::Eof)) {
      if (match(TokKind::Semi))
        continue;
      auto MAttrs = parseAttributes();
      if (!MAttrs)
        return MAttrs.takeError();
      if (matchIdent("const")) {
        auto T = parseTypeRef();
        if (!T)
          return T.takeError();
        if (!at(TokKind::Ident))
          return errorHere("expected const name in module");
        std::string N = consume().Text;
        if (Error E = expect(TokKind::Equal, "'='"))
          return E;
        std::string Val;
        while (!at(TokKind::Semi) && !at(TokKind::Eof))
          Val += consume().Text;
        if (Error E = expect(TokKind::Semi, "';'"))
          return E;
        Mod.Constants.push_back({std::move(*MAttrs), std::move(*T),
                                 std::move(N), std::move(Val), CurNamespace,
                                 cur().Loc});
        continue;
      }
      auto Ret = parseTypeRef();
      if (!Ret)
        return Ret.takeError();
      if (atIdent("__stdcall") || atIdent("__cdecl"))
        consume();
      if (!at(TokKind::Ident))
        return errorHere("expected function name in module");
      SourceLoc FLoc = cur().Loc;
      std::string FName = consume().Text;
      auto Params = parseParamList();
      if (!Params)
        return Params.takeError();
      if (Error E = expect(TokKind::Semi, "';'"))
        return E;
      Mod.Functions.push_back({std::move(*MAttrs), std::move(*Ret),
                               std::move(FName), std::move(*Params), false,
                               FLoc});
    }
    if (Error E = expect(TokKind::RBrace, "'}' closing module"))
      return E;
    match(TokKind::Semi);

    if (InLib) {
      InLib->Modules.push_back(std::move(Mod));
    } else {
      Unit.Modules.push_back(std::move(Mod));
      Unit.Order.push_back({TopLevelKind::Module, Unit.Modules.size() - 1});
    }
    return Error::success();
  }

  Error parseLibrary(AttributeList Attrs) {
    SourceLoc Loc = consume().Loc; // 'library'
    LibraryDecl Lib;
    Lib.Attrs = std::move(Attrs);
    Lib.Loc = Loc;
    if (!at(TokKind::Ident))
      return errorHere("expected library name");
    Lib.Name = consume().Text;

    if (Error E = expect(TokKind::LBrace, "'{' in library"))
      return E;
    while (!at(TokKind::RBrace) && !at(TokKind::Eof)) {
      if (Error E = parseTopLevelItem(&Lib))
        return E;
    }
    if (Error E = expect(TokKind::RBrace, "'}' closing library"))
      return E;
    match(TokKind::Semi);

    Unit.Libraries.push_back(std::move(Lib));
    Unit.Order.push_back({TopLevelKind::Library, Unit.Libraries.size() - 1});
    return Error::success();
  }
};

} // namespace

Expected<MIDLUnit> llvm::midl::parseIDL(StringRef SourceText,
                                        StringRef Filename,
                                        const MidlOptions &Opts) {
  Lexer L(SourceText, Filename);
  auto ToksOrErr = L.tokenize();
  if (!ToksOrErr)
    return ToksOrErr.takeError();

  Parser P(std::move(*ToksOrErr), Filename, Opts);
  auto UnitOrErr = P.parse();
  if (!UnitOrErr)
    return UnitOrErr.takeError();

  if (Opts.WinRT)
    lowerWinRTUnit(*UnitOrErr, Opts);
  return UnitOrErr;
}

//===----------------------------------------------------------------------===//
// WinRT / MIDL 3.0 Lowering Pass
//===----------------------------------------------------------------------===//

void llvm::midl::lowerWinRTUnit(MIDLUnit &Unit, const MidlOptions &Opts) {
  (void)Opts;

  // Lower MIDL 3.0 inline interface properties into [propget]/[propput] methods.
  for (auto &Itf : Unit.Interfaces) {
    if (Itf.IsForwardDecl)
      continue;
    if (Itf.BaseName.empty() && !Itf.IsDispInterface)
      Itf.BaseName = "IInspectable";
    if (!Itf.Attrs.has("object"))
      Itf.Attrs.Items.push_back({"object", {}, Itf.Loc});

    for (const auto &Prop : Itf.Properties) {
      if (Prop.HasGetter) {
        MethodDecl GetM;
        GetM.Attrs = Prop.Attrs;
        GetM.Attrs.Items.push_back({"propget", {}, Prop.Loc});
        GetM.ReturnType.BaseName = "HRESULT";
        GetM.Name = Prop.Name;
        ParamDecl OutP;
        OutP.Attrs.Items.push_back({"out", {}, Prop.Loc});
        OutP.Attrs.Items.push_back({"retval", {}, Prop.Loc});
        OutP.Type = Prop.Type;
        OutP.Type.PointerDepth += 1;
        OutP.Name = "value";
        GetM.Params.push_back(std::move(OutP));
        Itf.Methods.push_back(std::move(GetM));
      }
      if (Prop.HasSetter) {
        MethodDecl PutM;
        PutM.Attrs = Prop.Attrs;
        PutM.Attrs.Items.push_back({"propput", {}, Prop.Loc});
        PutM.ReturnType.BaseName = "HRESULT";
        PutM.Name = Prop.Name;
        ParamDecl InP;
        InP.Attrs.Items.push_back({"in", {}, Prop.Loc});
        InP.Type = Prop.Type;
        InP.Name = "value";
        PutM.Params.push_back(std::move(InP));
        Itf.Methods.push_back(std::move(PutM));
      }
    }
  }

  // Synthesize exclusive default interfaces for MIDL 3.0 runtimeclasses that
  // declare inline methods, properties, or events.
  for (size_t RCIdx = 0; RCIdx < Unit.RuntimeClasses.size(); ++RCIdx) {
    auto &RC = Unit.RuntimeClasses[RCIdx];
    if (RC.IsForwardDecl)
      continue;

    // Add default WinRT runtimeclass attributes if omitted.
    if (!RC.Attrs.has("version") && !RC.Attrs.has("contract"))
      RC.Attrs.Items.push_back({"version", {"1.0"}, RC.Loc});
    if (!RC.Constructors.empty() && !RC.Attrs.has("activatable"))
      RC.Attrs.Items.push_back({"activatable", {"1.0"}, RC.Loc});
    if (!RC.Attrs.has("marshaling_behavior"))
      RC.Attrs.Items.push_back({"marshaling_behavior", {"agile"}, RC.Loc});
    if (!RC.Attrs.has("threading"))
      RC.Attrs.Items.push_back({"threading", {"both"}, RC.Loc});

    if (RC.Methods.empty() && RC.Properties.empty() && RC.Events.empty())
      continue;

    InterfaceDecl Synth;
    Synth.Name = "I" + RC.Name;
    Synth.BaseName = "IInspectable";
    Synth.Namespace = RC.Namespace;
    Synth.IsSynthesizedDefault = true;
    Synth.SynthesizedForClass = RC.Name;
    Synth.Loc = RC.Loc;
    Synth.Attrs.Items.push_back({"object", {}, RC.Loc});
    Synth.Attrs.Items.push_back({"version", {"1.0"}, RC.Loc});
    Synth.Attrs.Items.push_back({"exclusiveto", {RC.Name}, RC.Loc});

    // Lower inline methods to WinRT ABI signatures (HRESULT + [out, retval]).
    for (const auto &M : RC.Methods) {
      MethodDecl ABI;
      ABI.Attrs = M.Attrs;
      ABI.ReturnType.BaseName = "HRESULT";
      ABI.Name = M.Name;
      ABI.Loc = M.Loc;
      for (const auto &P : M.Params) {
        ParamDecl ABIP = P;
        if (!ABIP.Attrs.has("in") && !ABIP.Attrs.has("out"))
          ABIP.Attrs.Items.push_back({"in", {}, P.Loc});
        ABI.Params.push_back(std::move(ABIP));
      }
      if (!M.ReturnType.BaseName.empty() && M.ReturnType.BaseName != "void" &&
          M.ReturnType.BaseName != "HRESULT") {
        ParamDecl RetP;
        RetP.Attrs.Items.push_back({"out", {}, M.Loc});
        RetP.Attrs.Items.push_back({"retval", {}, M.Loc});
        RetP.Type = M.ReturnType;
        RetP.Type.PointerDepth += 1;
        RetP.Name = "result";
        ABI.Params.push_back(std::move(RetP));
      }
      Synth.Methods.push_back(std::move(ABI));
    }

    // Lower inline properties to [propget]/[propput] methods.
    for (const auto &Prop : RC.Properties) {
      Synth.Properties.push_back(Prop);
      if (Prop.HasGetter) {
        MethodDecl GetM;
        GetM.Attrs = Prop.Attrs;
        GetM.Attrs.Items.push_back({"propget", {}, Prop.Loc});
        GetM.ReturnType.BaseName = "HRESULT";
        GetM.Name = Prop.Name;
        GetM.Loc = Prop.Loc;
        ParamDecl OutP;
        OutP.Attrs.Items.push_back({"out", {}, Prop.Loc});
        OutP.Attrs.Items.push_back({"retval", {}, Prop.Loc});
        OutP.Type = Prop.Type;
        OutP.Type.PointerDepth += 1;
        OutP.Name = "value";
        GetM.Params.push_back(std::move(OutP));
        Synth.Methods.push_back(std::move(GetM));
      }
      if (Prop.HasSetter) {
        MethodDecl PutM;
        PutM.Attrs = Prop.Attrs;
        PutM.Attrs.Items.push_back({"propput", {}, Prop.Loc});
        PutM.ReturnType.BaseName = "HRESULT";
        PutM.Name = Prop.Name;
        PutM.Loc = Prop.Loc;
        ParamDecl InP;
        InP.Attrs.Items.push_back({"in", {}, Prop.Loc});
        InP.Type = Prop.Type;
        InP.Name = "value";
        PutM.Params.push_back(std::move(InP));
        Synth.Methods.push_back(std::move(PutM));
      }
    }

    // Lower inline events to add_<Name> / remove_<Name>.
    for (const auto &Ev : RC.Events) {
      Synth.Events.push_back(Ev);
      MethodDecl AddM;
      AddM.ReturnType.BaseName = "HRESULT";
      AddM.Name = "add_" + Ev.Name;
      AddM.Loc = Ev.Loc;
      ParamDecl HandlerP;
      HandlerP.Attrs.Items.push_back({"in", {}, Ev.Loc});
      HandlerP.Type = Ev.HandlerType;
      HandlerP.Type.PointerDepth += 1;
      HandlerP.Name = "handler";
      ParamDecl TokenOutP;
      TokenOutP.Attrs.Items.push_back({"out", {}, Ev.Loc});
      TokenOutP.Attrs.Items.push_back({"retval", {}, Ev.Loc});
      TokenOutP.Type.BaseName = "EventRegistrationToken";
      TokenOutP.Type.PointerDepth = 1;
      TokenOutP.Name = "token";
      AddM.Params.push_back(std::move(HandlerP));
      AddM.Params.push_back(std::move(TokenOutP));
      Synth.Methods.push_back(std::move(AddM));

      MethodDecl RemM;
      RemM.ReturnType.BaseName = "HRESULT";
      RemM.Name = "remove_" + Ev.Name;
      RemM.Loc = Ev.Loc;
      ParamDecl TokenInP;
      TokenInP.Attrs.Items.push_back({"in", {}, Ev.Loc});
      TokenInP.Type.BaseName = "EventRegistrationToken";
      TokenInP.Name = "token";
      RemM.Params.push_back(std::move(TokenInP));
      Synth.Methods.push_back(std::move(RemM));
    }

    // Build canonical signature seed string & compute deterministic RFC 4122
    // UUIDv5.
    std::string FullItfName =
        Synth.Namespace.empty() ? Synth.Name : (Synth.Namespace + "." + Synth.Name);
    std::string Seed = FullItfName + ":";
    for (const auto &M : Synth.Methods) {
      Seed += "HRESULT " + M.getEffectiveName() + "(";
      for (size_t I = 0; I < M.Params.size(); ++I) {
        if (I > 0)
          Seed += ",";
        Seed += M.Params[I].Type.toWinRTSeedType(Synth.Namespace);
      }
      Seed += ");";
    }
    Guid SynthUuid = Guid::computeWinRTUUIDv5(Seed);
    Synth.SeedComment = Seed;
    Synth.Attrs.Items.push_back({"uuid", {SynthUuid.toString()}, RC.Loc});

    Unit.Interfaces.push_back(std::move(Synth));
    Unit.Order.push_back({TopLevelKind::Interface, Unit.Interfaces.size() - 1});

    // Attach [default] interface I<ClassName> to runtimeclass.
    CoClassInterfaceRef Ref;
    Ref.Attrs.Items.push_back({"default", {}, RC.Loc});
    Ref.InterfaceName = "I" + RC.Name;
    RC.ImplementedInterfaces.insert(RC.ImplementedInterfaces.begin(),
                                    std::move(Ref));
  }
}
