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
#include "llvm/ADT/StringSet.h"
#include "llvm/Support/FileSystem.h"
#include "llvm/Support/FormatVariadic.h"
#include "llvm/Support/MemoryBuffer.h"
#include "llvm/Support/Path.h"
#include "llvm/Support/Process.h"
#include "llvm/Support/raw_ostream.h"

#include <cctype>
#include <climits>
#include <cstdlib>
#include <cstring>
#include <set>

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

uint32_t llvm::midl::countVtblMethods(const InterfaceDecl &Itf) {
  uint32_t Count = 0;
  for (const auto &M : Itf.Methods)
    if (!M.Attrs.has("call_as"))
      ++Count;
  return Count;
}

std::pair<uint32_t, uint32_t>
llvm::midl::computeBaseInterfaceSlots(const MIDLUnit &Unit,
                                      StringRef BaseName) {
  std::set<std::string> Visited;
  uint32_t Slots = 0;
  uint32_t Depth = 0;
  std::string Cur = BaseName.str();
  while (!Cur.empty() && Visited.insert(Cur).second) {
    if (Cur == "IUnknown") {
      Slots += 3;
      Depth += 1;
      return {Slots, Depth};
    }
    if (Cur == "IDispatch") {
      Slots += 7;
      Depth += 2;
      return {Slots, Depth};
    }
    if (Cur == "IInspectable") {
      Slots += 6;
      Depth += 2;
      return {Slots, Depth};
    }
    if (const InterfaceDecl *Parent = Unit.findInterface(Cur)) {
      Slots += countVtblMethods(*Parent);
      Depth += 1;
      Cur = Parent->BaseName.empty() ? "IUnknown" : Parent->BaseName;
    } else {
      Slots += 3;
      Depth += 1;
      return {Slots, Depth};
    }
  }
  return {3, 1};
}

std::optional<std::string>
llvm::midl::resolveSearchPath(StringRef Filename, StringRef RelativeToFile,
                              ArrayRef<std::string> SearchDirs,
                              ArrayRef<StringRef> EnvVars,
                              bool IncludeSystem32) {
  if (sys::path::is_absolute(Filename) && sys::fs::exists(Filename))
    return Filename.str();

  // 1. Directory of the referencing file.
  StringRef CurDir = sys::path::parent_path(RelativeToFile);
  if (!CurDir.empty()) {
    SmallString<256> Cand(CurDir);
    sys::path::append(Cand, Filename);
    if (sys::fs::exists(Cand))
      return std::string(Cand.str());
  }

  // 2. Explicit search directories (/I).
  for (const auto &Dir : SearchDirs) {
    SmallString<256> Cand(Dir);
    sys::path::append(Cand, Filename);
    if (sys::fs::exists(Cand))
      return std::string(Cand.str());
  }

  // 3. Environment variable path lists (e.g. INCLUDE, LIB).
  for (StringRef EnvName : EnvVars) {
    if (auto EnvVal = sys::Process::GetEnv(EnvName)) {
      SmallVector<StringRef, 8> Dirs;
#ifdef _WIN32
      StringRef(*EnvVal).split(Dirs, ';', -1, false);
#else
      StringRef(*EnvVal).split(Dirs, ':', -1, false);
#endif
      for (StringRef Dir : Dirs) {
        SmallString<256> Cand(Dir.trim());
        if (Cand.empty())
          continue;
        sys::path::append(Cand, Filename);
        if (sys::fs::exists(Cand))
          return std::string(Cand.str());
      }
    }
  }

  // 4. Optional %SystemRoot%\System32 fallback (for importlib).
  if (IncludeSystem32) {
    if (auto SysRoot = sys::Process::GetEnv("SystemRoot")) {
      SmallString<256> Cand(*SysRoot);
      sys::path::append(Cand, "System32", Filename);
      if (sys::fs::exists(Cand))
        return std::string(Cand.str());
    }
  }
  return std::nullopt;
}

std::optional<Guid> llvm::midl::parseMidlGuid(StringRef Raw) {
  StringRef S = Raw.trim();
  if (S.size() >= 2 && S.front() == '"' && S.back() == '"')
    S = S.drop_front().drop_back();
  return WindowsGUID::parse(S, /*AllowBraces=*/true, /*RequireBraces=*/false);
}

Guid llvm::midl::computeWinRTUUIDv5(StringRef SignatureSeed) {
  // Standard WinRT parameterized / synthesized interface namespace UUID:
  // 11f47ad5-7b73-42c0-abae-878b1e16adee (in RFC 4122 network byte order).
  static constexpr uint8_t WinRTNamespaceBE[16] = {
      0x11, 0xF4, 0x7A, 0xD5, 0x7B, 0x73, 0x42, 0xC0,
      0xAB, 0xAE, 0x87, 0x8B, 0x1E, 0x16, 0xAD, 0xEE};
  return WindowsGUID::computeUUIDv5(WinRTNamespaceBE, SignatureSeed);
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
    return parseMidlGuid(*Raw);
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

static std::string mangleCGenericArg(const TypeRef &T, bool NsPrefix,
                                     StringRef CurNamespace) {
  StringRef B = T.BaseName;
  if (B == "String" || B == "HSTRING")
    return "HSTRING";
  if (B == "Int32" || B == "INT32")
    return "int";
  if (B == "UInt32" || B == "UINT32")
    return "UINT32";
  if (B == "Int64" || B == "INT64")
    return "INT64";
  if (B == "UInt64" || B == "UINT64")
    return "UINT64";
  if (B == "Int16" || B == "INT16")
    return "INT16";
  if (B == "UInt16" || B == "UINT16")
    return "UINT16";
  if (B == "UInt8" || B == "Byte")
    return "BYTE";
  if (B == "Boolean" || B == "boolean")
    return "boolean";
  if (B == "Single")
    return "FLOAT";
  if (B == "Double")
    return "DOUBLE";
  if (B == "Guid" || B == "GUID")
    return "GUID";
  if (B == "Object" || B == "IInspectable")
    return "IInspectable";
  std::string Raw = T.toCType(/*WinRT=*/true, NsPrefix, /*IsCpp=*/false,
                              CurNamespace);
  std::string Out;
  for (char C : Raw)
    if (std::isalnum(static_cast<unsigned char>(C)) || C == '_')
      Out.push_back(C);
  return Out;
}

std::string TypeRef::toCType(bool WinRT, bool NsPrefix, bool IsCpp,
                             StringRef CurNamespace) const {
  if (IsSafeArray && !WinRT) {
    std::string Out = "SAFEARRAY *";
    for (int I = 0; I < PointerDepth; ++I)
      Out += " *";
    return Out;
  }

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
    if (!GenericArgs.empty()) {
      if (IsCpp) {
        if (BaseName.find('.') != std::string::npos) {
          if (NsPrefix)
            Out += "ABI::";
          for (char C : BaseName) {
            if (C == '.')
              Out += "::";
            else
              Out.push_back(C);
          }
        } else {
          Out += BaseName;
        }
        Out += "<";
        for (size_t I = 0; I < GenericArgs.size(); ++I) {
          if (I > 0)
            Out += ", ";
          Out += GenericArgs[I].toCType(WinRT, NsPrefix, /*IsCpp=*/true,
                                        CurNamespace);
        }
        Out += ">";
      } else {
        // C ABI mangled parameterized interface name: __F<Short>_<Arity>_<Arg>
        StringRef Short = BaseName;
        size_t Dot = Short.rfind('.');
        if (Dot != StringRef::npos)
          Short = Short.slice(Dot + 1, Short.size());
        Out += "__F";
        Out += Short.str();
        Out += "_";
        Out += std::to_string(GenericArgs.size());
        for (const auto &Arg : GenericArgs) {
          Out += "_";
          Out += mangleCGenericArg(Arg, NsPrefix, CurNamespace);
        }
      }
    } else if (auto Mapped = mapWinRTPrimitive(BaseName)) {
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
  std::string Base = WinMDOverrideBase.empty() ? BaseName : WinMDOverrideBase;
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
  else if (Base == "EventRegistrationToken") {
    if (PointerDepth > 0)
      Base = "Windows.Foundation.EventRegistrationToken";
  } else if (Base == "Object" || Base == "IInspectable") {
    Base = "Object*";
  } else if (Base != "void" && Base != "HRESULT" && Base != "Boolean" &&
             Base != "Int8" && Base != "UInt8" && Base != "Int16" &&
             Base != "UInt16" && Base != "Int32" && Base != "UInt32" &&
             Base != "Int64" && Base != "UInt64" && Base != "Single" &&
             Base != "Double" && Base != "Char" && Base != "String" &&
             Base != "Guid" && Base.find('.') == std::string::npos &&
             !CurNamespace.empty()) {
    Base = (CurNamespace + "." + Base).str();
  }

  if (!GenericArgs.empty()) {
    Base += "<";
    for (size_t I = 0; I < GenericArgs.size(); ++I) {
      if (I > 0)
        Base += ",";
      Base += GenericArgs[I].toWinRTSeedType(CurNamespace);
    }
    Base += ">";
  }

  if (IsArray)
    Base = "UInt32," + Base + "*";

  for (int I = 0; I < PointerDepth; ++I)
    Base += "*";
  return Base;
}

std::string MethodDecl::getEffectiveName() const {
  if (auto MN = Attrs.getFirstArg("method_name"))
    return *MN;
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
    if (!I.IsImported && !I.IsForwardDecl && I.isObjectInterface())
      return true;
  for (const auto &L : Libraries)
    for (const auto &I : L.Interfaces)
      if (!I.IsImported && !I.IsForwardDecl && I.isObjectInterface())
        return true;
  for (const auto &RC : RuntimeClasses)
    if (!RC.IsImported)
      return true;
  return false;
}

bool MIDLUnit::hasRpcInterfaces() const {
  for (const auto &I : Interfaces)
    if (!I.IsImported && !I.IsForwardDecl && !I.isObjectInterface())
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

const ReferencedWinMDType *
MIDLUnit::findReferencedWinMDType(StringRef Name, StringRef CurNS) const {
  if (ReferencedWinMDTypes.empty() || Name.empty())
    return nullptr;
  if (Name.contains('.')) {
    auto It = ReferencedWinMDTypes.find(Name);
    return It != ReferencedWinMDTypes.end() ? &It->second : nullptr;
  }
  if (!CurNS.empty()) {
    auto It = ReferencedWinMDTypes.find((CurNS + "." + Name).str());
    if (It != ReferencedWinMDTypes.end())
      return &It->second;
  }
  for (StringRef Prefix :
       {"Windows.Foundation.", "Windows.Foundation.Collections."}) {
    auto It = ReferencedWinMDTypes.find((Prefix + Name).str());
    if (It != ReferencedWinMDTypes.end())
      return &It->second;
  }
  auto It = ReferencedWinMDTypes.find(Name);
  return It != ReferencedWinMDTypes.end() ? &It->second : nullptr;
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
  bool IsWide = false;
};

static std::string unescapeCString(StringRef Raw) {
  std::string Out;
  Out.reserve(Raw.size());
  for (size_t I = 0; I < Raw.size(); ++I) {
    if (Raw[I] == '\\' && I + 1 < Raw.size()) {
      ++I;
      switch (Raw[I]) {
      case 'n': Out.push_back('\n'); break;
      case 'r': Out.push_back('\r'); break;
      case 't': Out.push_back('\t'); break;
      case '\\': Out.push_back('\\'); break;
      case '"': Out.push_back('"'); break;
      case '\'': Out.push_back('\''); break;
      case '0': Out.push_back('\0'); break;
      default: Out.push_back(Raw[I]); break;
      }
    } else {
      Out.push_back(Raw[I]);
    }
  }
  return Out;
}

static int64_t decodeCharLiteral(StringRef Raw) {
  if (Raw.empty())
    return 0;
  if (Raw[0] == '\\' && Raw.size() >= 2) {
    switch (Raw[1]) {
    case 'n': return '\n';
    case 'r': return '\r';
    case 't': return '\t';
    case '\\': return '\\';
    case '\'': return '\'';
    case '"': return '"';
    case '0': return '\0';
    case 'x':
    case 'X': {
      uint64_t V = 0;
      Raw.drop_front(2).getAsInteger(16, V);
      return static_cast<int64_t>(V);
    }
    default:
      if (Raw[1] >= '0' && Raw[1] <= '7') {
        uint64_t V = 0;
        Raw.drop_front(1).getAsInteger(8, V);
        return static_cast<int64_t>(V);
      }
      return static_cast<unsigned char>(Raw[1]);
    }
  }
  return static_cast<unsigned char>(Raw[0]);
}

class Lexer {
public:
  Lexer(StringRef Src, StringRef File) : Src(Src), CurFile(File.str()) {}

  Expected<std::vector<Token>> tokenize() {
    std::vector<Token> Tokens;
    while (Pos < Src.size()) {
      skipWhitespaceAndComments();
      if (Pos >= Src.size())
        break;

      // Preprocessor directives (#line N "file", # N "file", #pragma midl_echo)
      if (Src[Pos] == '#' && AtLineStart) {
        parseLineDirective(Tokens);
        continue;
      }

      AtLineStart = false;
      SourceLoc Loc{CurFile, Line, Col};
      char C = Src[Pos];

      // Wide string / char prefix
      bool IsWide = false;
      if (C == 'L' && Pos + 1 < Src.size() &&
          (Src[Pos + 1] == '"' || Src[Pos + 1] == '\'')) {
        IsWide = true;
        advance();
        C = Src[Pos];
      }

      if (C == '"') {
        auto S = lexString(Loc);
        if (!S)
          return S.takeError();
        Tokens.push_back({TokKind::String, std::move(*S), Loc, IsWide});
        continue;
      }
      if (C == '\'') {
        auto Ch = lexChar(Loc);
        if (!Ch)
          return Ch.takeError();
        Tokens.push_back({TokKind::Char, std::move(*Ch), Loc, IsWide});
        continue;
      }
      // WinRT MIDL 3.0 verbatim identifier escape: `@event`, `@interface`, etc.
      if (C == '@' && Pos + 1 < Src.size() &&
          (std::isalpha(static_cast<unsigned char>(Src[Pos + 1])) ||
           Src[Pos + 1] == '_')) {
        advance(); // skip '@'
        size_t Start = Pos;
        while (Pos < Src.size() &&
               (std::isalnum(static_cast<unsigned char>(Src[Pos])) ||
                Src[Pos] == '_'))
          advance();
        Tokens.push_back(
            {TokKind::Ident, Src.slice(Start, Pos).str(), Loc, false});
        continue;
      }
      if (std::isalpha(static_cast<unsigned char>(C)) || C == '_') {
        size_t Start = Pos;
        while (Pos < Src.size() &&
               (std::isalnum(static_cast<unsigned char>(Src[Pos])) ||
                Src[Pos] == '_'))
          advance();
        Tokens.push_back(
            {TokKind::Ident, Src.slice(Start, Pos).str(), Loc, false});
        continue;
      }
      if (std::isdigit(static_cast<unsigned char>(C))) {
        size_t Start = Pos;
        while (Pos < Src.size() &&
               (std::isalnum(static_cast<unsigned char>(Src[Pos])) ||
                Src[Pos] == '.'))
          advance();
        Tokens.push_back(
            {TokKind::Number, Src.slice(Start, Pos).str(), Loc, false});
        continue;
      }

      // Two-character tokens
      if (Pos + 1 < Src.size()) {
        char N = Src[Pos + 1];
        if (C == ':' && N == ':') {
          advance();
          advance();
          Tokens.push_back({TokKind::ColonColon, "::", Loc, false});
          continue;
        }
        if (C == '<' && N == '<') {
          advance();
          advance();
          Tokens.push_back({TokKind::ShiftLeft, "<<", Loc, false});
          continue;
        }
        if (C == '>' && N == '>') {
          advance();
          advance();
          Tokens.push_back({TokKind::ShiftRight, ">>", Loc, false});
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
        return createStringError(
            inconvertibleErrorCode(),
            formatv("{0}:{1}:{2}: error: unexpected character '{3}'", Loc.File,
                    Loc.Line, Loc.Col, C));
      }
      Tokens.push_back({K, std::string(1, C), Loc, false});
    }
    Tokens.push_back({TokKind::Eof, "", {CurFile, Line, Col}, false});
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

  void parseLineDirective(std::vector<Token> &Tokens) {
    SourceLoc Loc{CurFile, Line, Col};
    // Skip '#'
    advance();
    size_t LineStart = Pos;
    while (Pos < Src.size() && Src[Pos] != '\n')
      advance();
    StringRef Dir = Src.slice(LineStart, Pos).trim();

    // Handle #pragma midl_echo("...") by injecting a synthetic cpp_quote.
    StringRef PragmaRest = Dir;
    if (PragmaRest.consume_front("pragma")) {
      PragmaRest = PragmaRest.ltrim();
      if (PragmaRest.consume_front("midl_echo")) {
        PragmaRest = PragmaRest.trim();
        if (PragmaRest.consume_front("(") && PragmaRest.consume_back(")")) {
          PragmaRest = PragmaRest.trim();
          std::string Text;
          if (PragmaRest.consume_front("\"") && PragmaRest.consume_back("\""))
            Text = unescapeCString(PragmaRest);
          else
            Text = PragmaRest.str();
          Tokens.push_back({TokKind::Ident, "cpp_quote", Loc, false});
          Tokens.push_back({TokKind::LParen, "(", Loc, false});
          Tokens.push_back({TokKind::String, std::move(Text), Loc, false});
          Tokens.push_back({TokKind::RParen, ")", Loc, false});
        }
      }
      if (Pos < Src.size() && Src[Pos] == '\n')
        advance();
      return;
    }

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
      // MIDL allows raw newlines inside string literals (e.g. multi-line
      // helpstring(...) in Windows SDK headers).
      if (Src[Pos] == '\r') {
        advance();
        continue;
      }
      if (Src[Pos] == '\n') {
        Out.push_back(' ');
        advance();
        continue;
      }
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
          formatv("{0}:{1}:{2}: error: unterminated string literal", Loc.File,
                  Loc.Line, Loc.Col));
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
// Import Resolution Context
//===----------------------------------------------------------------------===//

struct ImportContext {
  const MidlOptions &Opts;
  ImportReaderFn Reader;
  StringSet<> VisitedFiles;
  StringMap<int64_t> ConstValues;
  MIDLUnit *RootUnit = nullptr;

  std::optional<std::string> resolveImportPath(StringRef ImportName,
                                               StringRef ImportingFile) const {
    static const StringRef IncludeEnv[] = {"INCLUDE"};
    ArrayRef<StringRef> EnvVars =
        Opts.NoDefInclude ? ArrayRef<StringRef>() : ArrayRef<StringRef>(IncludeEnv);
    return resolveSearchPath(ImportName, ImportingFile, Opts.IncludeDirs,
                             EnvVars, /*IncludeSystem32=*/false);
  }
};

static std::string canonicalizePathKey(StringRef Path) {
  SmallString<256> Real;
  if (!sys::fs::real_path(Path, Real)) {
    std::string S(Real.str());
#ifdef _WIN32
    for (char &C : S)
      C = static_cast<char>(std::tolower(static_cast<unsigned char>(C)));
#endif
    return S;
  }
  std::string S = Path.str();
#ifdef _WIN32
  for (char &C : S)
    C = static_cast<char>(std::tolower(static_cast<unsigned char>(C)));
#endif
  return S;
}

//===----------------------------------------------------------------------===//
// Shared Token Stream Cursor (inherited by Parser and AcfParser)
//===----------------------------------------------------------------------===//

class TokenCursor {
protected:
  explicit TokenCursor(std::vector<Token> Toks) : Toks(std::move(Toks)) {}

  std::vector<Token> Toks;
  size_t Idx = 0;

  const Token &cur() const { return Toks[Idx]; }
  Token &curMut() { return Toks[Idx]; }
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
        if (match(TokKind::Comma))
          continue;
        if (!at(TokKind::Ident))
          return errorHere("expected attribute name");
        Attribute Attr;
        Attr.Loc = cur().Loc;
        Attr.Name = consume().Text;

        if (match(TokKind::LParen)) {
          while (!at(TokKind::RParen) && !at(TokKind::Eof)) {
            std::string Arg;
            int ParenDepth = 0;
            bool SawAny = false;
            bool AllStrings = true;
            TokKind PrevKind = TokKind::Eof;
            while (!at(TokKind::Eof)) {
              if (ParenDepth == 0 &&
                  (at(TokKind::Comma) || at(TokKind::RParen)))
                break;
              if (at(TokKind::LParen))
                ++ParenDepth;
              else if (at(TokKind::RParen))
                --ParenDepth;
              Token T = consume();
              bool PrevWord =
                  PrevKind == TokKind::Ident || PrevKind == TokKind::Number;
              bool CurWord =
                  T.Kind == TokKind::Ident || T.Kind == TokKind::Number;
              if (PrevWord && CurWord)
                Arg.push_back(' ');
              if (T.Kind != TokKind::String)
                AllStrings = false;
              SawAny = true;
              PrevKind = T.Kind;
              Arg += T.Text;
            }
            Attr.Args.push_back(std::move(Arg));
            Attr.ArgIsString.push_back(SawAny && AllStrings);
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
};

//===----------------------------------------------------------------------===//
// Recursive-Descent IDL Parser
//===----------------------------------------------------------------------===//

class Parser : protected TokenCursor {
public:
  Parser(std::vector<Token> Toks, StringRef File, ImportContext &Ctx,
         bool IsImported)
      : TokenCursor(std::move(Toks)), CurFile(File.str()), Ctx(Ctx),
        IsImported(IsImported) {}

  Error parseIntoUnit() {
    while (!at(TokKind::Eof)) {
      if (Error E = parseTopLevelItem(/*InLibrary=*/nullptr))
        return E;
    }
    return Error::success();
  }

private:
  std::string CurFile;
  ImportContext &Ctx;
  bool IsImported = false;
  std::string CurNamespace;

  MIDLUnit &unit() { return *Ctx.RootUnit; }

  Error skipGenericParamList() {
    if (!match(TokKind::Less))
      return Error::success();
    int Depth = 1;
    while (!at(TokKind::Eof) && Depth > 0) {
      if (at(TokKind::Less)) {
        ++Depth;
        consume();
      } else if (at(TokKind::Greater)) {
        --Depth;
        consume();
      } else if (at(TokKind::ShiftRight)) {
        if (Depth >= 2) {
          Depth -= 2;
          consume();
        } else {
          Depth = 0;
          curMut().Kind = TokKind::Greater;
          curMut().Text = ">";
        }
      } else {
        consume();
      }
    }
    if (Depth > 0)
      return errorHere("expected '>' closing generic parameter list");
    return Error::success();
  }

  static bool isSignedUnsignedBaseType(StringRef S) {
    return S == "char" || S == "short" || S == "int" || S == "long" ||
           S == "__int8" || S == "__int16" || S == "__int32" ||
           S == "__int64" || S == "__int3264" || S == "hyper" ||
           S == "small" || S == "wchar_t" || S == "__wchar_t";
  }

  static std::string formatTypeRefForInterfaceRef(const TypeRef &TR) {
    std::string Out = TR.BaseName;
    if (!TR.GenericArgs.empty()) {
      Out += "<";
      for (size_t I = 0; I < TR.GenericArgs.size(); ++I) {
        if (I > 0)
          Out += ", ";
        Out += formatTypeRefForInterfaceRef(TR.GenericArgs[I]);
      }
      Out += ">";
    }
    for (int I = 0; I < TR.PointerDepth; ++I)
      Out += "*";
    return Out;
  }

  static bool isPointerOrTypeQual(StringRef S) {
    return S == "const" || S == "volatile" || S == "far" || S == "_far" ||
           S == "__far" || S == "near" || S == "_near" || S == "__near" ||
           S == "huge" || S == "_huge" || S == "__huge" || S == "FAR" ||
           S == "NEAR" || S == "__RPC_FAR" || S == "MIDL_PASS" ||
           S == "__RPC_UNIQUE_POINTER" || S == "__RPC_REF_POINTER" ||
           S == "__unaligned" || S == "__ptr32" || S == "__ptr64" ||
           S == "__sptr" || S == "__uptr" || S == "__w64" || S == "_W64" ||
           S == "__restrict" || S == "restrict" || S == "POINTER_64" ||
           S == "POINTER_32" || S == "__MIDL_CONST";
  }

  static bool isCallingConv(StringRef S) {
    return S == "__stdcall" || S == "_stdcall" || S == "__cdecl" ||
           S == "_cdecl" || S == "__fastcall" || S == "_fastcall" ||
           S == "__thiscall" || S == "_thiscall" || S == "__vectorcall" ||
           S == "STDMETHODCALLTYPE" || S == "STDAPICALLTYPE" ||
           S == "CALLBACK" || S == "WINAPI" || S == "APIENTRY" ||
           S == "NTAPI" || S == "__RPC_API" || S == "RPC_ENTRY" ||
           S == "PASCAL" || S == "CDECL";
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

  /// Parse the base type portion (without declarator-level '*' stars).
  Expected<TypeRef> parseBaseTypeRef() {
    TypeRef TR;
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
      } else if (at(TokKind::Ident) && isPointerOrTypeQual(cur().Text)) {
        consume();
        KeepReading = true;
      }
    }

    if ((TR.IsUnsigned || TR.IsSigned) &&
        (!at(TokKind::Ident) || !isSignedUnsignedBaseType(cur().Text))) {
      TR.BaseName = "int";
    } else if (at(TokKind::Ident)) {
      auto QName = parseQualifiedName();
      if (!QName)
        return QName.takeError();
      TR.BaseName = std::move(*QName);

      // Handle SAFEARRAY(ElemType)
      if (TR.BaseName == "SAFEARRAY" && match(TokKind::LParen)) {
        TR.IsSafeArray = true;
        auto Elem = parseTypeRef();
        if (!Elem)
          return Elem.takeError();
        TR.GenericArgs.push_back(std::move(*Elem));
        if (Error E = expect(TokKind::RParen, "')' after SAFEARRAY element type"))
          return std::move(E);
      } else {
        // Multi-word C integer/floating types: "long long", "short int",
        // "long int", "long double", "hyper int", etc.
        if (TR.BaseName == "long" &&
            (atIdent("long") || atIdent("int") || atIdent("double"))) {
          TR.BaseName += " ";
          TR.BaseName += consume().Text;
          if (TR.BaseName == "long long" && atIdent("int"))
            consume();
        } else if ((TR.BaseName == "short" || TR.BaseName == "hyper") &&
                   atIdent("int")) {
          TR.BaseName += " ";
          TR.BaseName += consume().Text;
        }
      }
    } else {
      return errorHere("expected type name");
    }

    // Optional trailing const / qualifiers (e.g. "long const *")
    while (at(TokKind::Ident) && isPointerOrTypeQual(cur().Text)) {
      if (cur().Text == "const")
        TR.IsConst = true;
      consume();
    }

    // Optional generic arguments: IVector<Int32>, IMap<String, IVector<Int32>>
    if (match(TokKind::Less)) {
      while (!at(TokKind::Greater) && !at(TokKind::ShiftRight) &&
             !at(TokKind::Eof)) {
        auto Arg = parseTypeRef();
        if (!Arg)
          return Arg.takeError();
        TR.GenericArgs.push_back(std::move(*Arg));
        if (!match(TokKind::Comma))
          break;
      }
      if (at(TokKind::ShiftRight)) {
        // Split '>>' into two '>' tokens by mutating current token to '>'
        // without advancing Idx so the outer generic sees the second '>'.
        curMut().Kind = TokKind::Greater;
        curMut().Text = ">";
      } else if (Error E =
                     expect(TokKind::Greater, "'>' after generic type arguments")) {
        return std::move(E);
      }
    }

    return TR;
  }

  Error parseDeclaratorPointers(TypeRef &TR) {
    while (true) {
      if (match(TokKind::Star)) {
        ++TR.PointerDepth;
        while (at(TokKind::Ident) && isPointerOrTypeQual(cur().Text))
          consume();
      } else if (at(TokKind::LBracket) && peek(1).Kind == TokKind::RBracket) {
        // MIDL 3.0 / WinRT array syntax: `Int32[] input`
        consume();
        consume();
        TR.IsArray = true;
      } else if (at(TokKind::LBracket)) {
        // Inline pointer attributes like `[unique] *`
        auto Ignored = parseAttributes();
        if (!Ignored)
          return Ignored.takeError();
      } else if (at(TokKind::Ident) && isPointerOrTypeQual(cur().Text)) {
        if (cur().Text == "const")
          TR.IsConst = true;
        consume();
      } else {
        break;
      }
    }
    return Error::success();
  }

  Expected<TypeRef> parseTypeRef() {
    auto Base = parseBaseTypeRef();
    if (!Base)
      return Base.takeError();
    if (Error E = parseDeclaratorPointers(*Base))
      return std::move(E);
    return Base;
  }

  Error parseArrayDims(TypeRef &TR) {
    while (match(TokKind::LBracket)) {
      TR.IsArray = true;
      std::string Dim;
      while (!at(TokKind::RBracket) && !at(TokKind::Eof))
        Dim += consume().Text;
      if (Error E = expect(TokKind::RBracket, "']'"))
        return E;
      if (TR.ArrayDims.empty())
        TR.ArraySizeExpr = Dim;
      TR.ArrayDims.push_back(std::move(Dim));
    }
    return Error::success();
  }

  Expected<int64_t> parseConstExpr() { return parseBitOr(); }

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
      if (*RHS < 0 || *RHS >= 64)
        return errorHere("shift count out of range in constant expression");
      unsigned Shift = static_cast<unsigned>(*RHS);
      uint64_t UVal = static_cast<uint64_t>(Val);
      if (IsLeft) {
        Val = static_cast<int64_t>(UVal << Shift);
      } else if (Val >= 0) {
        Val = static_cast<int64_t>(UVal >> Shift);
      } else {
        Val = static_cast<int64_t>(~((~UVal) >> Shift));
      }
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
      uint64_t UL = static_cast<uint64_t>(Val);
      uint64_t UR = static_cast<uint64_t>(*RHS);
      Val = static_cast<int64_t>(IsAdd ? (UL + UR) : (UL - UR));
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
      if (Op == TokKind::Star) {
        Val = static_cast<int64_t>(static_cast<uint64_t>(Val) *
                                   static_cast<uint64_t>(*RHS));
      } else {
        if (*RHS == 0)
          return errorHere("division by zero in constant expression");
        if (Val == INT64_MIN && *RHS == -1) {
          if (Op == TokKind::Slash)
            return errorHere("signed integer overflow in division");
          Val = 0;
        } else {
          Val = (Op == TokKind::Slash) ? (Val / *RHS) : (Val % *RHS);
        }
      }
    }
    return Val;
  }

  /// Check whether '(' ... ')' at current position is a C-style cast
  /// like `(HRESULT)0x80040200L` or `(unsigned long)-1`.
  bool looksLikeCast() const {
    if (!at(TokKind::LParen))
      return false;
    size_t P = Idx + 1;
    if (P >= Toks.size() || Toks[P].Kind != TokKind::Ident)
      return false;
    // Consume type words and stars until ')'.
    while (P < Toks.size() &&
           (Toks[P].Kind == TokKind::Ident || Toks[P].Kind == TokKind::Star))
      ++P;
    if (P >= Toks.size() || Toks[P].Kind != TokKind::RParen)
      return false;
    ++P;
    if (P >= Toks.size())
      return false;
    TokKind After = Toks[P].Kind;
    return After == TokKind::Number || After == TokKind::Char ||
           After == TokKind::Ident || After == TokKind::LParen ||
           After == TokKind::Plus || After == TokKind::Minus ||
           After == TokKind::Tilde;
  }

  Expected<int64_t> parseUnary() {
    if (match(TokKind::Plus))
      return parseUnary();
    if (match(TokKind::Minus)) {
      auto V = parseUnary();
      if (!V)
        return V.takeError();
      return static_cast<int64_t>(0ull - static_cast<uint64_t>(*V));
    }
    if (match(TokKind::Tilde)) {
      auto V = parseUnary();
      if (!V)
        return V.takeError();
      return static_cast<int64_t>(~static_cast<uint64_t>(*V));
    }
    if (at(TokKind::LParen)) {
      if (looksLikeCast()) {
        skipBalanced(TokKind::LParen, TokKind::RParen);
        return parseUnary();
      }
      consume();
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
      if (S.consume_back_insensitive("i64") ||
          S.consume_back_insensitive("i32") ||
          S.consume_back_insensitive("i16") ||
          S.consume_back_insensitive("i8"))
        S.consume_back_insensitive("u");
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
    if (at(TokKind::Char)) {
      std::string Raw = consume().Text;
      return decodeCharLiteral(Raw);
    }
    if (atIdent("sizeof")) {
      consume();
      skipBalanced(TokKind::LParen, TokKind::RParen);
      return 4;
    }
    if (at(TokKind::Ident)) {
      std::string Name = consume().Text;
      auto It = Ctx.ConstValues.find(Name);
      if (It != Ctx.ConstValues.end())
        return It->second;
      return 0;
    }
    return errorHere("expected constant expression");
  }

  Error parseMidlPragma() {
    consume(); // 'midl_pragma'
    if (at(TokKind::Ident))
      consume(); // e.g. 'warning'
    if (at(TokKind::LParen))
      skipBalanced(TokKind::LParen, TokKind::RParen);
    match(TokKind::Semi);
    return Error::success();
  }

  /// Distinguish `const Type Name = Expr;` from a method/function whose return
  /// type begins with `const`, e.g. `const WAVEFORMATEX *GetAudioFormat();`.
  bool isConstDecl() const {
    if (!atIdent("const"))
      return false;
    for (size_t P = Idx + 1; P < Toks.size(); ++P) {
      TokKind K = Toks[P].Kind;
      if (K == TokKind::Equal)
        return true;
      if (K == TokKind::LParen || K == TokKind::Semi || K == TokKind::LBrace ||
          K == TokKind::RBrace)
        return false;
    }
    return false;
  }

  /// Parse `extern "C" { ... }` or `extern [const] Type Name;` declarations
  /// (e.g. `extern const FMTID FMTID_SummaryInformation;` in SDK objidl.idl or
  /// `extern handle_t binding;` in RPC interfaces).
  Error parseExternDecl(LibraryDecl *InLib) {
    consume(); // 'extern'
    if (at(TokKind::String) && peek(1).Kind == TokKind::LBrace) {
      consume(); // linkage string e.g. "C"
      consume(); // '{'
      while (!at(TokKind::RBrace) && !at(TokKind::Eof)) {
        if (Error E = parseTopLevelItem(InLib))
          return E;
      }
      if (Error E = expect(TokKind::RBrace, "'}' closing extern block"))
        return E;
      match(TokKind::Semi);
      return Error::success();
    }
    while (!at(TokKind::Semi) && !at(TokKind::Eof)) {
      if (at(TokKind::LBrace)) {
        skipBalanced(TokKind::LBrace, TokKind::RBrace);
        match(TokKind::Semi);
        return Error::success();
      }
      consume();
    }
    return expect(TokKind::Semi, "';' after extern declaration");
  }

  Error handleImportFile(StringRef ImportName) {
    if (!IsImported)
      unit().Imports.push_back(ImportName.str());

    auto Resolved = Ctx.resolveImportPath(ImportName, CurFile);
    if (!Resolved)
      return Error::success(); // Not found on disk; keep #include only.

    std::string Key = canonicalizePathKey(*Resolved);
    if (!Ctx.VisitedFiles.insert(Key).second)
      return Error::success(); // Already imported.

    std::string ImpText;
    if (Ctx.Reader) {
      auto TextOrErr = Ctx.Reader(*Resolved);
      if (!TextOrErr)
        return TextOrErr.takeError();
      ImpText = std::move(*TextOrErr);
    } else {
      auto Buf = MemoryBuffer::getFile(*Resolved);
      if (!Buf)
        return createStringError(Buf.getError(),
                                 "cannot open imported file '" + *Resolved +
                                     "'");
      ImpText = (*Buf)->getBuffer().str();
    }

    Lexer ImpLexer(ImpText, *Resolved);
    auto ImpToks = ImpLexer.tokenize();
    if (!ImpToks)
      return ImpToks.takeError();

    Parser ImpParser(std::move(*ImpToks), *Resolved, Ctx, /*IsImported=*/true);
    return ImpParser.parseIntoUnit();
  }

  /// Look ahead to decide if `struct`/`union` at `Idx` is a definition (`{`
  /// follows optional tag and optional `switch(...) [name]`).
  bool isStructOrUnionDefinition() const {
    size_t P = Idx + 1; // past 'struct' / 'union'
    if (P < Toks.size() && Toks[P].Kind == TokKind::Ident &&
        Toks[P].Text != "switch")
      ++P;
    if (P < Toks.size() && Toks[P].Kind == TokKind::Ident &&
        Toks[P].Text == "switch") {
      ++P;
      if (P < Toks.size() && Toks[P].Kind == TokKind::LParen) {
        int Depth = 1;
        ++P;
        while (P < Toks.size() && Depth > 0) {
          if (Toks[P].Kind == TokKind::LParen)
            ++Depth;
          else if (Toks[P].Kind == TokKind::RParen)
            --Depth;
          ++P;
        }
      }
      if (P < Toks.size() && Toks[P].Kind == TokKind::Ident)
        ++P;
    }
    return P < Toks.size() && Toks[P].Kind == TokKind::LBrace;
  }

  /// Look ahead to decide if `enum` at `Idx` is a definition (`{` follows
  /// optional tag and optional `: underlying`).
  bool isEnumDefinition() const {
    size_t P = Idx + 1; // past 'enum'
    if (P < Toks.size() && Toks[P].Kind == TokKind::Ident)
      ++P;
    if (P < Toks.size() && Toks[P].Kind == TokKind::Colon) {
      ++P;
      while (P < Toks.size() && Toks[P].Kind == TokKind::Ident)
        ++P;
    }
    return P < Toks.size() && Toks[P].Kind == TokKind::LBrace;
  }

  bool isStructOrEnumDeclStart() const {
    if (atIdent("enum")) {
      if (isEnumDefinition())
        return true;
      // Forward decl: `enum Foo;`
      size_t P = Idx + 1;
      if (P < Toks.size() && Toks[P].Kind == TokKind::Ident)
        ++P;
      return P < Toks.size() && Toks[P].Kind == TokKind::Semi;
    }
    if (atIdent("struct") || atIdent("union")) {
      if (isStructOrUnionDefinition())
        return true;
      // Forward decl: `struct Foo;`
      size_t P = Idx + 1;
      if (P < Toks.size() && Toks[P].Kind == TokKind::Ident)
        ++P;
      return P < Toks.size() && Toks[P].Kind == TokKind::Semi;
    }
    return false;
  }

  Error parseTopLevelItem(LibraryDecl *InLib) {
    // Allow stray semicolons.
    if (match(TokKind::Semi))
      return Error::success();

    // midl_pragma warning(...)
    if (atIdent("midl_pragma"))
      return parseMidlPragma();

    // import "foo.idl";
    if (matchIdent("import")) {
      std::vector<std::string> Files;
      do {
        if (!at(TokKind::String))
          return errorHere("expected string literal after 'import'");
        Files.push_back(consume().Text);
      } while (match(TokKind::Comma));
      if (Error E = expect(TokKind::Semi, "';' after import"))
        return E;
      for (const auto &F : Files)
        if (Error E = handleImportFile(F))
          return E;
      return Error::success();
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
      std::string Text;
      while (at(TokKind::String))
        Text += consume().Text;
      if (Error E = expect(TokKind::RParen, "')' after cpp_quote"))
        return E;
      match(TokKind::Semi);
      if (!IsImported) {
        unit().CppQuotes.push_back({std::move(Text), IsImported, Loc});
        unit().Order.push_back(
            {TopLevelKind::CppQuote, unit().CppQuotes.size() - 1});
      }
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

    // declare_guid(Name, XXXXXXXX-XXXX-XXXX-XXXX-XXXXXXXXXXXX);
    if (matchIdent("declare_guid")) {
      SourceLoc Loc = cur().Loc;
      if (Error E = expect(TokKind::LParen, "'(' after declare_guid"))
        return E;
      if (!at(TokKind::Ident))
        return errorHere("expected GUID symbol name in declare_guid");
      std::string Name = consume().Text;
      if (Error E = expect(TokKind::Comma, "',' after name in declare_guid"))
        return E;
      std::string UuidStr;
      while (!at(TokKind::RParen) && !at(TokKind::Eof))
        UuidStr += consume().Text;
      if (Error E = expect(TokKind::RParen, "')' after declare_guid"))
        return E;
      match(TokKind::Semi);
      if (!IsImported) {
        if (auto G = Guid::parse(UuidStr)) {
          std::string Decl = formatv(
              "EXTERN_GUID( {0}, 0x{1:x-8}, 0x{2:x-4}, 0x{3:x-4}, "
              "0x{4:x-2}, 0x{5:x-2}, 0x{6:x-2}, 0x{7:x-2}, "
              "0x{8:x-2}, 0x{9:x-2}, 0x{10:x-2}, 0x{11:x-2} );",
              Name, G->Data1, G->Data2, G->Data3, G->Data4[0], G->Data4[1],
              G->Data4[2], G->Data4[3], G->Data4[4], G->Data4[5], G->Data4[6],
              G->Data4[7])
                                 .str();
          unit().CppQuotes.push_back({std::move(Decl), IsImported, Loc});
          unit().Order.push_back(
              {TopLevelKind::CppQuote, unit().CppQuotes.size() - 1});
        }
      }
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

    // MIDL 3.0 `unsealed runtimeclass Foo`
    if (atIdent("unsealed")) {
      SourceLoc ULoc = consume().Loc;
      Attrs.Items.push_back({"unsealed", {}, ULoc});
      if (atIdent("runtimeclass"))
        return parseRuntimeClass(std::move(Attrs));
      return errorHere("expected 'runtimeclass' after 'unsealed'");
    }

    if (atIdent("extern") || atIdent("static") || atIdent("inline") ||
        atIdent("__inline") || atIdent("__forceinline"))
      return parseExternDecl(InLib);
    if (atIdent("typedef"))
      return parseTypedef(std::move(Attrs), InLib);
    if (atIdent("enum"))
      return parseEnum(std::move(Attrs), /*IsTypedef=*/false, InLib);
    if (atIdent("struct") || atIdent("union"))
      return parseStruct(std::move(Attrs), /*IsTypedef=*/false, InLib);
    if (atIdent("const")) {
      // Distinguish `const Type Name = Value;` from a C function returning a
      // const-qualified type like `const void * WINAPI CertCreateContext(...);`
      bool HasEqBeforeParen = false;
      for (size_t S = Idx + 1; S < Toks.size(); ++S) {
        TokKind K = Toks[S].Kind;
        if (K == TokKind::Equal) {
          HasEqBeforeParen = true;
          break;
        }
        if (K == TokKind::LParen || K == TokKind::Semi || K == TokKind::Eof)
          break;
      }
      if (HasEqBeforeParen)
        return parseConst(std::move(Attrs), InLib);
    }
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

    // Top-level C function prototype or declaration (common in imported SDK
    // headers like wincrypt.h/virtdisk.h/appmgmt.h and standalone SDK IDLs
    // like mfd3d12.idl): `RetType [WINAPI] Name(Params);` or `Type Var = ...;`
    if (at(TokKind::Ident)) {
      size_t Scan = Idx;
      int ParenDepth = 0;
      bool SawLParen = false;
      bool FoundSemiOrBrace = false;
      while (Scan < Toks.size() && Toks[Scan].Kind != TokKind::Eof) {
        TokKind K = Toks[Scan].Kind;
        if (K == TokKind::LParen) {
          ++ParenDepth;
          SawLParen = true;
        } else if (K == TokKind::RParen && ParenDepth > 0) {
          --ParenDepth;
        } else if (ParenDepth == 0 && (K == TokKind::Semi || K == TokKind::LBrace)) {
          FoundSemiOrBrace = true;
          break;
        } else if (ParenDepth == 0 && K == TokKind::RBrace) {
          break;
        }
        ++Scan;
      }
      if (FoundSemiOrBrace && (IsImported || SawLParen)) {
        SourceLoc DeclLoc = cur().Loc;
        std::string RawDecl;
        while (!at(TokKind::Semi) && !at(TokKind::LBrace) &&
               !at(TokKind::Eof)) {
          if (at(TokKind::LBracket)) {
            skipBalanced(TokKind::LBracket, TokKind::RBracket);
            continue;
          }
          if (!RawDecl.empty() && !at(TokKind::Comma) &&
              !at(TokKind::RParen) && RawDecl.back() != '(')
            RawDecl.push_back(' ');
          RawDecl += consume().Text;
        }
        if (at(TokKind::LBrace)) {
          skipBalanced(TokKind::LBrace, TokKind::RBrace);
          match(TokKind::Semi);
        } else {
          match(TokKind::Semi);
          if (!IsImported && SawLParen && !RawDecl.empty()) {
            RawDecl.push_back(';');
            unit().CppQuotes.push_back({std::move(RawDecl), IsImported, DeclLoc});
            unit().Order.push_back(
                {TopLevelKind::CppQuote, unit().CppQuotes.size() - 1});
          }
        }
        return Error::success();
      }
    }

    return errorHere("unexpected token '" + cur().Text + "' at top level");
  }

  void addTypedef(TypedefDecl TD, LibraryDecl *InLib) {
    if (InLib) {
      InLib->Typedefs.push_back(std::move(TD));
    } else {
      unit().Typedefs.push_back(std::move(TD));
      unit().Order.push_back(
          {TopLevelKind::Typedef, unit().Typedefs.size() - 1});
    }
  }

  Error parseTypedef(AttributeList Attrs, LibraryDecl *InLib) {
    SourceLoc Loc = consume().Loc; // 'typedef'
    auto ExtraAttrs = parseAttributes();
    if (!ExtraAttrs)
      return ExtraAttrs.takeError();
    Attrs.Items.insert(Attrs.Items.end(), ExtraAttrs->Items.begin(),
                       ExtraAttrs->Items.end());

    // Only dispatch to enum/struct body parser when a definition `{` follows!
    if (atIdent("enum") && isEnumDefinition())
      return parseEnum(std::move(Attrs), /*IsTypedef=*/true, InLib);
    if ((atIdent("struct") || atIdent("union")) && isStructOrUnionDefinition())
      return parseStruct(std::move(Attrs), /*IsTypedef=*/true, InLib);

    auto BaseTypeOrErr = parseBaseTypeRef();
    if (!BaseTypeOrErr)
      return BaseTypeOrErr.takeError();
    TypeRef BaseType = std::move(*BaseTypeOrErr);

    // Loop for comma-separated declarators: `typedef unsigned long A, *PA;`
    bool First = true;
    do {
      if (!First) {
        auto DeclAttrs = parseAttributes();
        if (!DeclAttrs)
          return DeclAttrs.takeError();
      }
      First = false;

      TypeRef CurType = BaseType;
      if (Error E = parseDeclaratorPointers(CurType))
        return E;

      std::string PreCallConv;
      while (at(TokKind::Ident) && isCallingConv(cur().Text)) {
        PreCallConv = cur().Text;
        consume();
      }

      // Function pointer typedef: `typedef Ret (__stdcall *PFN)(Params);`
      // or `typedef Ret __stdcall (*PFN)(Params);`
      if (match(TokKind::LParen)) {
        std::string CallConv = std::move(PreCallConv);
        while (at(TokKind::Ident) &&
               (isCallingConv(cur().Text) || isPointerOrTypeQual(cur().Text))) {
          if (isCallingConv(cur().Text))
            CallConv = cur().Text;
          consume();
        }
        while (match(TokKind::Star))
          ;
        while (at(TokKind::Ident) &&
               (isCallingConv(cur().Text) || isPointerOrTypeQual(cur().Text))) {
          if (isCallingConv(cur().Text))
            CallConv = cur().Text;
          consume();
        }
        if (!at(TokKind::Ident))
          return errorHere("expected function pointer typedef name");
        std::string Alias = consume().Text;
        if (Error E = expect(TokKind::RParen, "')' after function pointer name"))
          return E;
        auto Params = parseParamList();
        if (!Params)
          return Params.takeError();

        TypedefDecl TD;
        TD.Attrs = Attrs;
        TD.Underlying = std::move(CurType);
        TD.Name = std::move(Alias);
        TD.Namespace = CurNamespace;
        TD.IsImported = IsImported;
        TD.IsFuncPtr = true;
        TD.CallConv = std::move(CallConv);
        TD.FuncParams = std::move(*Params);
        TD.Loc = Loc;
        addTypedef(std::move(TD), InLib);
        continue;
      }

      if (!at(TokKind::Ident))
        return errorHere("expected typedef alias name");
      std::string Alias = consume().Text;
      if (at(TokKind::LParen))
        skipBalanced(TokKind::LParen, TokKind::RParen);
      if (Error E = parseArrayDims(CurType))
        return E;

      TypedefDecl TD;
      TD.Attrs = Attrs;
      TD.Underlying = std::move(CurType);
      TD.Name = std::move(Alias);
      TD.Namespace = CurNamespace;
      TD.IsImported = IsImported;
      TD.Loc = Loc;
      addTypedef(std::move(TD), InLib);
    } while (match(TokKind::Comma));

    return expect(TokKind::Semi, "';' after typedef");
  }

  Error parseEnum(AttributeList Attrs, bool IsTypedef, LibraryDecl *InLib) {
    SourceLoc Loc = consume().Loc; // 'enum'
    EnumDecl ED;
    ED.Attrs = std::move(Attrs);
    ED.Namespace = CurNamespace;
    ED.IsImported = IsImported;
    ED.Loc = Loc;

    if (at(TokKind::Ident))
      ED.Name = consume().Text;

    // Optional underlying type (e.g. "enum Foo : uint")
    if (match(TokKind::Colon)) {
      auto Ignored = parseTypeRef();
      if (!Ignored)
        return Ignored.takeError();
    }

    // Forward enum declaration: `enum _E;`
    if (!IsTypedef && match(TokKind::Semi)) {
      if (InLib && !ED.Name.empty())
        InLib->ReferencedNames.push_back(ED.Name);
      return Error::success();
    }

    if (Error E = expect(TokKind::LBrace, "'{' in enum"))
      return E;

    int64_t NextVal = 0;
    while (!at(TokKind::RBrace) && !at(TokKind::Eof)) {
      if (atIdent("midl_pragma")) {
        if (Error E = parseMidlPragma())
          return E;
        continue;
      }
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
      Ctx.ConstValues[Ev.Name] = Ev.Value;
      ED.Values.push_back(std::move(Ev));
      if (!match(TokKind::Comma))
        break;
    }

    if (Error E = expect(TokKind::RBrace, "'}' closing enum"))
      return E;

    std::vector<TypedefDecl> ExtraAliases;
    if (IsTypedef) {
      int FirstStars = 0;
      while (true) {
        if (match(TokKind::Star))
          ++FirstStars;
        else if (at(TokKind::Ident) && isPointerOrTypeQual(cur().Text))
          consume();
        else
          break;
      }
      if (at(TokKind::Ident)) {
        std::string FirstAlias = consume().Text;
        if (FirstStars == 0) {
          ED.TypedefName = std::move(FirstAlias);
        } else {
          TypeRef PtrRef;
          PtrRef.IsEnumTag = true;
          PtrRef.BaseName = ED.Name;
          PtrRef.PointerDepth = FirstStars;
          TypedefDecl Extra;
          Extra.Underlying = std::move(PtrRef);
          Extra.Name = std::move(FirstAlias);
          Extra.Namespace = CurNamespace;
          Extra.IsImported = IsImported;
          Extra.Loc = Loc;
          ExtraAliases.push_back(std::move(Extra));
        }
      }
      while (match(TokKind::Comma)) {
        TypeRef PtrRef;
        if (!ED.TypedefName.empty()) {
          PtrRef.BaseName = ED.TypedefName;
        } else {
          PtrRef.IsEnumTag = true;
          PtrRef.BaseName = ED.Name;
        }
        if (Error E = parseDeclaratorPointers(PtrRef))
          return E;
        if (at(TokKind::Ident)) {
          TypedefDecl Extra;
          Extra.Underlying = std::move(PtrRef);
          Extra.Name = consume().Text;
          Extra.Namespace = CurNamespace;
          Extra.IsImported = IsImported;
          Extra.Loc = Loc;
          ExtraAliases.push_back(std::move(Extra));
        }
      }
    }
    if (Error E = expect(TokKind::Semi, "';' after enum"))
      return E;

    if (InLib) {
      InLib->Enums.push_back(std::move(ED));
    } else {
      unit().Enums.push_back(std::move(ED));
      unit().Order.push_back({TopLevelKind::Enum, unit().Enums.size() - 1});
    }
    for (auto &EA : ExtraAliases)
      addTypedef(std::move(EA), InLib);
    return Error::success();
  }

  /// Parse the `{ ... }` body of a struct or union into `SD`.
  Error parseStructBody(StructDecl &SD) {
    if (Error E = expect(TokKind::LBrace, "'{' in struct/union"))
      return E;

    while (!at(TokKind::RBrace) && !at(TokKind::Eof)) {
      if (match(TokKind::Semi))
        continue;
      if (atIdent("midl_pragma")) {
        if (Error E = parseMidlPragma())
          return E;
        continue;
      }

      auto FAttrs = parseAttributes();
      if (!FAttrs)
        return FAttrs.takeError();

      // Encapsulated union case/default labels:
      // `case 1: case 2: [attrs] Type Field;` or `default: ;`
      std::vector<int64_t> PendingCaseValues;
      bool PendingIsDefaultArm = false;
      if (SD.IsUnion) {
        bool SawLabel = false;
        while (atIdent("case") || atIdent("default")) {
          SawLabel = true;
          if (matchIdent("case")) {
            auto CaseVal = parseConstExpr();
            if (!CaseVal)
              return CaseVal.takeError();
            PendingCaseValues.push_back(*CaseVal);
            if (Error E = expect(TokKind::Colon, "':' after union case value"))
              return E;
          } else if (matchIdent("default")) {
            PendingIsDefaultArm = true;
            if (Error E = expect(TokKind::Colon, "':' after union default"))
              return E;
          }
        }
        if (SawLabel) {
          // Attributes may also appear after `case X:`:
          // `case WDT_REMOTE_CALL: [string] wchar_t * pwszName;`
          auto PostLabelAttrs = parseAttributes();
          if (!PostLabelAttrs)
            return PostLabelAttrs.takeError();
          FAttrs->Items.insert(FAttrs->Items.end(),
                               PostLabelAttrs->Items.begin(),
                               PostLabelAttrs->Items.end());
        }
        // Empty union arm: `default: ;` or `[default] ;` or `[case(0)] ;`
        if (match(TokKind::Semi))
          continue;
      }

      // Nested anonymous or named struct/union inside struct/union body!
      if ((atIdent("struct") || atIdent("union")) &&
          isStructOrUnionDefinition()) {
        Token SubKw = consume();
        auto Nested = std::make_shared<StructDecl>();
        Nested->Attrs = std::move(*FAttrs);
        Nested->IsUnion = (SubKw.Text == "union");
        Nested->Namespace = CurNamespace;
        Nested->IsImported = IsImported;
        Nested->Loc = SubKw.Loc;

        if (at(TokKind::Ident) && !atIdent("switch"))
          Nested->Name = consume().Text;

        if (Nested->IsUnion && matchIdent("switch")) {
          if (Error E = expect(TokKind::LParen, "'(' after switch"))
            return E;
          auto SwType = parseTypeRef();
          if (!SwType)
            return SwType.takeError();
          Nested->IsEncapsulatedUnion = true;
          Nested->SwitchType = std::move(*SwType);
          if (at(TokKind::Ident))
            Nested->SwitchName = consume().Text;
          if (Error E = expect(TokKind::RParen, "')' after switch"))
            return E;
          if (at(TokKind::Ident))
            Nested->UnionMemberName = consume().Text;
        }

        if (Error E = parseStructBody(*Nested))
          return E;

        FieldDecl FD;
        FD.CaseValues = std::move(PendingCaseValues);
        FD.IsDefaultArm = PendingIsDefaultArm;
        FD.NestedStruct = Nested;
        FD.Loc = SubKw.Loc;
        if (at(TokKind::Ident)) {
          FD.Name = consume().Text;
          if (Error E = parseArrayDims(FD.Type))
            return E;
        }
        if (Error E = expect(TokKind::Semi, "';' after nested struct/union"))
          return E;
        SD.Fields.push_back(std::move(FD));
        continue;
      }

      // Nested inline enum inside struct/union body:
      // `enum [Tag] { A, B } Field;`
      if (atIdent("enum") && isEnumDefinition()) {
        Token SubKw = consume();
        auto Nested = std::make_shared<EnumDecl>();
        Nested->Attrs = std::move(*FAttrs);
        Nested->Namespace = CurNamespace;
        Nested->IsImported = IsImported;
        Nested->Loc = SubKw.Loc;
        if (at(TokKind::Ident))
          Nested->Name = consume().Text;
        if (Error E = expect(TokKind::LBrace, "'{' in nested enum"))
          return E;
        int64_t NextVal = 0;
        while (!at(TokKind::RBrace) && !at(TokKind::Eof)) {
          auto EnumAttrs = parseAttributes();
          if (!EnumAttrs)
            return EnumAttrs.takeError();
          if (!at(TokKind::Ident))
            return errorHere("expected enumerator name in nested enum");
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
          Ctx.ConstValues[Ev.Name] = Ev.Value;
          Nested->Values.push_back(std::move(Ev));
          if (!match(TokKind::Comma))
            break;
        }
        if (Error E = expect(TokKind::RBrace, "'}' closing nested enum"))
          return E;
        FieldDecl FD;
        FD.CaseValues = std::move(PendingCaseValues);
        FD.IsDefaultArm = PendingIsDefaultArm;
        FD.NestedEnum = Nested;
        FD.Type.BaseName = "int";
        FD.Loc = SubKw.Loc;
        if (at(TokKind::Ident)) {
          FD.Name = consume().Text;
          if (Error E = parseArrayDims(FD.Type))
            return E;
        }
        if (Error E = expect(TokKind::Semi, "';' after nested enum"))
          return E;
        SD.Fields.push_back(std::move(FD));
        continue;
      }

      auto BaseType = parseBaseTypeRef();
      if (!BaseType)
        return BaseType.takeError();

      // Multi-field declaration loop: `long a, b;` or `long *a, b[2];`
      do {
        TypeRef FieldType = *BaseType;
        if (Error E = parseDeclaratorPointers(FieldType))
          return E;

        // Function pointer field: `HRESULT (__stdcall *pfn)(void);`
        if (match(TokKind::LParen)) {
          while (at(TokKind::Ident) &&
                 (isCallingConv(cur().Text) || isPointerOrTypeQual(cur().Text)))
            consume();
          while (match(TokKind::Star))
            ++FieldType.PointerDepth;
          std::string FName;
          SourceLoc FLoc = cur().Loc;
          if (at(TokKind::Ident))
            FName = consume().Text;
          if (Error E = expect(TokKind::RParen, "')' in function pointer field"))
            return E;
          if (at(TokKind::LParen))
            skipBalanced(TokKind::LParen, TokKind::RParen);
          FieldDecl FD;
          FD.Attrs = *FAttrs;
          FD.Type = std::move(FieldType);
          FD.Name = std::move(FName);
          FD.CaseValues = PendingCaseValues;
          FD.IsDefaultArm = PendingIsDefaultArm;
          FD.Loc = FLoc;
          SD.Fields.push_back(std::move(FD));
          continue;
        }

        FieldDecl FD;
        FD.Attrs = *FAttrs;
        FD.Type = std::move(FieldType);
        FD.CaseValues = PendingCaseValues;
        FD.IsDefaultArm = PendingIsDefaultArm;
        FD.Loc = cur().Loc;
        if (at(TokKind::Ident)) {
          FD.Name = consume().Text;
          if (Error E = parseArrayDims(FD.Type))
            return E;
        } else if (!at(TokKind::Colon)) {
          return errorHere("expected field name in struct");
        }

        // Optional bitfield width: `unsigned long flag : 1;` or `: 3;`
        if (match(TokKind::Colon)) {
          auto WidthOrErr = parseConstExpr();
          if (!WidthOrErr)
            return WidthOrErr.takeError();
          FD.BitWidth = static_cast<int>(*WidthOrErr);
        }

        SD.Fields.push_back(std::move(FD));
      } while (match(TokKind::Comma));

      if (Error E = expect(TokKind::Semi, "';' after struct field"))
        return E;
    }

    return expect(TokKind::RBrace, "'}' closing struct");
  }

  Error parseStruct(AttributeList Attrs, bool IsTypedef, LibraryDecl *InLib) {
    Token Kw = consume(); // 'struct' or 'union'
    StructDecl SD;
    SD.Attrs = std::move(Attrs);
    SD.IsUnion = (Kw.Text == "union");
    SD.Namespace = CurNamespace;
    SD.IsImported = IsImported;
    SD.Loc = Kw.Loc;

    if (at(TokKind::Ident) && !atIdent("switch"))
      SD.Name = consume().Text;

    // Forward struct declaration: "struct Foo;"
    if (!IsTypedef && match(TokKind::Semi)) {
      if (InLib && !SD.Name.empty())
        InLib->ReferencedNames.push_back(SD.Name);
      return Error::success();
    }

    // Encapsulated union header: `union _U switch (long disc) u { ... }`
    if (SD.IsUnion && matchIdent("switch")) {
      if (Error E = expect(TokKind::LParen, "'(' after switch"))
        return E;
      auto SwType = parseTypeRef();
      if (!SwType)
        return SwType.takeError();
      SD.IsEncapsulatedUnion = true;
      SD.SwitchType = std::move(*SwType);
      if (at(TokKind::Ident))
        SD.SwitchName = consume().Text;
      if (Error E = expect(TokKind::RParen, "')' after switch"))
        return E;
      if (at(TokKind::Ident))
        SD.UnionMemberName = consume().Text;
    }

    if (Error E = parseStructBody(SD))
      return E;

    std::vector<TypedefDecl> ExtraAliases;
    if (IsTypedef) {
      int FirstStars = 0;
      while (true) {
        if (match(TokKind::Star))
          ++FirstStars;
        else if (at(TokKind::Ident) && isPointerOrTypeQual(cur().Text))
          consume();
        else
          break;
      }
      if (at(TokKind::Ident)) {
        std::string FirstAlias = consume().Text;
        if (FirstStars == 0) {
          SD.TypedefName = std::move(FirstAlias);
        } else {
          TypeRef PtrRef;
          PtrRef.IsStructTag = !SD.IsUnion;
          PtrRef.IsUnionTag = SD.IsUnion;
          PtrRef.BaseName = SD.Name;
          PtrRef.PointerDepth = FirstStars;
          TypedefDecl Extra;
          Extra.Underlying = std::move(PtrRef);
          Extra.Name = std::move(FirstAlias);
          Extra.Namespace = CurNamespace;
          Extra.IsImported = IsImported;
          Extra.Loc = Kw.Loc;
          ExtraAliases.push_back(std::move(Extra));
        }
      }
      while (match(TokKind::Comma)) {
        TypeRef PtrRef;
        if (!SD.TypedefName.empty()) {
          PtrRef.BaseName = SD.TypedefName;
        } else {
          PtrRef.IsStructTag = !SD.IsUnion;
          PtrRef.IsUnionTag = SD.IsUnion;
          PtrRef.BaseName = SD.Name;
        }
        if (Error E = parseDeclaratorPointers(PtrRef))
          return E;
        if (at(TokKind::Ident)) {
          TypedefDecl Extra;
          Extra.Underlying = std::move(PtrRef);
          Extra.Name = consume().Text;
          Extra.Namespace = CurNamespace;
          Extra.IsImported = IsImported;
          Extra.Loc = Kw.Loc;
          ExtraAliases.push_back(std::move(Extra));
        }
      }
    }
    if (Error E = expect(TokKind::Semi, "';' after struct"))
      return E;

    if (InLib) {
      InLib->Structs.push_back(std::move(SD));
    } else {
      unit().Structs.push_back(std::move(SD));
      unit().Order.push_back({TopLevelKind::Struct, unit().Structs.size() - 1});
    }
    for (auto &EA : ExtraAliases)
      addTypedef(std::move(EA), InLib);
    return Error::success();
  }

  std::string formatConstExprTokens() {
    std::string Expr;
    while (!at(TokKind::Semi) && !at(TokKind::Eof)) {
      Token T = consume();
      if (T.Kind == TokKind::String) {
        if (T.IsWide)
          Expr += "L";
        Expr += "\"" + T.Text + "\"";
      } else if (T.Kind == TokKind::Char) {
        if (T.IsWide)
          Expr += "L";
        Expr += "'" + T.Text + "'";
      } else {
        Expr += T.Text;
      }
    }
    return Expr;
  }

  Error parseConst(AttributeList Attrs, LibraryDecl *InLib) {
    SourceLoc Loc = consume().Loc; // 'const'
    auto TR = parseTypeRef();
    if (!TR)
      return TR.takeError();
    if (!at(TokKind::Ident))
      return errorHere("expected constant name");
    std::string Name = consume().Text;
    if (Error E = parseArrayDims(*TR))
      return E;
    if (Error E = expect(TokKind::Equal, "'=' in const declaration"))
      return E;

    // Try evaluating integer constant expressions for downstream enum/case use.
    size_t SavedIdx = Idx;
    if (auto Eval = parseConstExpr()) {
      if (at(TokKind::Semi))
        Ctx.ConstValues[Name] = *Eval;
    } else {
      consumeError(Eval.takeError());
    }
    Idx = SavedIdx;

    std::string Expr = formatConstExprTokens();
    if (Error E = expect(TokKind::Semi, "';' after const declaration"))
      return E;

    ConstDecl CD{std::move(Attrs), std::move(*TR), std::move(Name),
                 std::move(Expr),  CurNamespace,   IsImported,
                 Loc};
    if (InLib) {
      InLib->Constants.push_back(std::move(CD));
    } else {
      unit().Constants.push_back(std::move(CD));
      unit().Order.push_back(
          {TopLevelKind::Const, unit().Constants.size() - 1});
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
      // Handle variadic parameter "..." in [local] interfaces.
      if (at(TokKind::Dot) && peek(1).Kind == TokKind::Dot &&
          peek(2).Kind == TokKind::Dot) {
        ParamDecl VarP;
        VarP.IsVariadic = true;
        VarP.Name = "...";
        VarP.Loc = cur().Loc;
        consume();
        consume();
        consume();
        Params.push_back(std::move(VarP));
        break;
      }
      auto PAttrs = parseAttributes();
      if (!PAttrs)
        return PAttrs.takeError();

      // Optional MIDL 3.0 parameter direction keywords (`ref`, `out`),
      // enabled only in /winrt mode so classic IDL typedefs named `ref`/`out`
      // are never misparsed as parameter modifiers.
      if (Ctx.Opts.WinRT) {
        if (matchIdent("ref")) {
          PAttrs->Items.push_back({"in", {}, cur().Loc});
          PAttrs->Items.push_back({"out", {}, cur().Loc});
        } else if (matchIdent("out")) {
          PAttrs->Items.push_back({"out", {}, cur().Loc});
        }
      }

      auto PType = parseTypeRef();
      if (!PType)
        return PType.takeError();

      ParamDecl P;
      P.Attrs = std::move(*PAttrs);
      P.Type = std::move(*PType);
      P.Loc = cur().Loc;
      {
        size_t Look = 0;
        while (peek(Look).Kind == TokKind::Ident &&
               isCallingConv(peek(Look).Text))
          ++Look;
        if (Look > 0 && peek(Look).Kind == TokKind::LParen) {
          for (size_t I = 0; I < Look; ++I)
            consume();
        }
      }
      if (at(TokKind::LParen)) {
        // Function pointer parameter, e.g. `BOOL (*pfnContinue)(ULONG_PTR)`.
        consume(); // '('
        while (at(TokKind::Ident) && isCallingConv(cur().Text))
          consume();
        while (match(TokKind::Star))
          P.Type.PointerDepth++;
        if (at(TokKind::Ident))
          P.Name = consume().Text;
        else
          P.Name = "p" + std::to_string(Params.size());
        while (!at(TokKind::RParen) && !at(TokKind::Eof))
          consume();
        match(TokKind::RParen);
        if (at(TokKind::LParen))
          skipBalanced(TokKind::LParen, TokKind::RParen);
      } else if (at(TokKind::Ident)) {
        P.Name = consume().Text;
      } else {
        P.Name = "p" + std::to_string(Params.size());
      }
      if (Error E = parseArrayDims(P.Type))
        return std::move(E);
      Params.push_back(std::move(P));
      if (!match(TokKind::Comma))
        break;
    }
    if (Error E = expect(TokKind::RParen, "')' closing parameter list"))
      return std::move(E);
    return Params;
  }

  void synthesizeAsyncInterface(const InterfaceDecl &SyncItf,
                                LibraryDecl *InLib) {
    auto AsyncRaw = SyncItf.Attrs.getFirstArg("async_uuid");
    if (!AsyncRaw)
      return;
    auto AsyncGuid = parseMidlGuid(*AsyncRaw);
    if (!AsyncGuid)
      return;

    InterfaceDecl Async;
    Async.Name = "Async" + SyncItf.Name;
    Async.BaseName = SyncItf.BaseName.empty() ? "IUnknown" : SyncItf.BaseName;
    Async.Namespace = SyncItf.Namespace;
    Async.IsImported = SyncItf.IsImported;
    Async.Loc = SyncItf.Loc;
    Async.Attrs.Items.push_back({"object", {}, SyncItf.Loc});
    Async.Attrs.Items.push_back(
        {"uuid", {AsyncGuid->formatCanonical(/*Upper=*/false)}, SyncItf.Loc});

    for (const auto &M : SyncItf.Methods) {
      if (M.Attrs.has("call_as"))
        continue;
      MethodDecl BeginM;
      BeginM.ReturnType.BaseName = "HRESULT";
      BeginM.Name = "Begin_" + M.Name;
      BeginM.Loc = M.Loc;

      MethodDecl FinishM;
      FinishM.ReturnType = M.ReturnType;
      FinishM.Name = "Finish_" + M.Name;
      FinishM.Loc = M.Loc;

      for (const auto &P : M.Params) {
        bool IsIn = P.Attrs.has("in") || !P.Attrs.has("out");
        bool IsOut = P.Attrs.has("out");
        if (IsIn)
          BeginM.Params.push_back(P);
        if (IsOut)
          FinishM.Params.push_back(P);
      }
      Async.Methods.push_back(std::move(BeginM));
      Async.Methods.push_back(std::move(FinishM));
    }

    if (InLib) {
      InLib->Interfaces.push_back(std::move(Async));
    } else {
      unit().Interfaces.push_back(std::move(Async));
      unit().Order.push_back(
          {TopLevelKind::Interface, unit().Interfaces.size() - 1});
    }
  }

  Error parseInterface(AttributeList Attrs, LibraryDecl *InLib) {
    Token Kw = consume(); // 'interface' or 'dispinterface'
    InterfaceDecl ID;
    ID.Attrs = std::move(Attrs);
    ID.IsDispInterface = (Kw.Text == "dispinterface");
    ID.Namespace = CurNamespace;
    ID.IsImported = IsImported;
    ID.Loc = Kw.Loc;

    if (!at(TokKind::Ident))
      return errorHere("expected interface name");
    ID.Name = consume().Text;

    // Optional generic type parameters: `interface IReference<T>`
    if (at(TokKind::Less)) {
      if (Error E = skipGenericParamList())
        return E;
    }

    // Optional base interface(s): ": IUnknown"
    if (match(TokKind::Colon)) {
      auto Base = parseQualifiedName();
      if (!Base)
        return Base.takeError();
      ID.BaseName = std::move(*Base);
      while (match(TokKind::Comma)) {
        auto Extra = parseTypeRef();
        if (!Extra)
          return Extra.takeError();
        ID.RequiredInterfaces.push_back(std::move(*Extra));
      }
    }

    // Optional MIDL 3.0 `requires IBaseItem, IOther`
    if (matchIdent("requires")) {
      do {
        auto Req = parseTypeRef();
        if (!Req)
          return Req.takeError();
        ID.RequiredInterfaces.push_back(std::move(*Req));
      } while (match(TokKind::Comma));
    }

    // Forward declaration: "interface IFoo;"
    if (match(TokKind::Semi)) {
      ID.IsForwardDecl = true;
      if (InLib) {
        if (!ID.Name.empty())
          InLib->ReferencedNames.push_back(ID.Name);
        InLib->Interfaces.push_back(std::move(ID));
      } else {
        unit().Interfaces.push_back(std::move(ID));
        unit().Order.push_back(
            {TopLevelKind::Interface, unit().Interfaces.size() - 1});
      }
      return Error::success();
    }

    if (Error E = expect(TokKind::LBrace, "'{' in interface body"))
      return E;

    bool InDispProps = false;
    while (!at(TokKind::RBrace) && !at(TokKind::Eof)) {
      if (match(TokKind::Semi))
        continue;
      if (atIdent("midl_pragma")) {
        if (Error E = parseMidlPragma())
          return E;
        continue;
      }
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
      if (atIdent("cpp_quote") || atIdent("import")) {
        if (Error E = parseTopLevelItem(InLib))
          return E;
        continue;
      }
      if (atIdent("extern")) {
        if (Error E = parseExternDecl(InLib))
          return E;
        continue;
      }

      auto MAttrs = parseAttributes();
      if (!MAttrs)
        return MAttrs.takeError();

      if (atIdent("extern")) {
        if (Error E = parseExternDecl(InLib))
          return E;
        continue;
      }
      if (atIdent("typedef")) {
        if (Error E = parseTypedef(std::move(*MAttrs), InLib))
          return E;
        continue;
      }
      if (isConstDecl()) {
        if (Error E = parseConst(std::move(*MAttrs), InLib))
          return E;
        continue;
      }
      // Inner enum/struct/union declarations inside an interface body.
      if (isStructOrEnumDeclStart()) {
        if (atIdent("enum")) {
          if (Error E = parseEnum(std::move(*MAttrs), /*IsTypedef=*/false, InLib))
            return E;
          continue;
        }
        if (atIdent("struct") || atIdent("union")) {
          if (Error E =
                  parseStruct(std::move(*MAttrs), /*IsTypedef=*/false, InLib))
            return E;
          continue;
        }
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
      while (at(TokKind::Ident) && isCallingConv(cur().Text))
        consume();

      if (!at(TokKind::Ident))
        return errorHere("expected method or property name in interface");
      SourceLoc MLoc = cur().Loc;
      std::string MName = consume().Text;

      if (InDispProps && match(TokKind::Semi)) {
        FieldDecl PropField;
        PropField.Attrs = std::move(*MAttrs);
        PropField.Type = std::move(*RetType);
        PropField.Name = std::move(MName);
        PropField.Loc = MLoc;
        ID.DispProperties.push_back(std::move(PropField));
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

    bool HasAsyncUuid = ID.Attrs.has("async_uuid");
    if (InLib) {
      InLib->Interfaces.push_back(std::move(ID));
      if (HasAsyncUuid) {
        InterfaceDecl Copy = InLib->Interfaces.back();
        synthesizeAsyncInterface(Copy, InLib);
      }
    } else {
      unit().Interfaces.push_back(std::move(ID));
      size_t SyncIdx = unit().Interfaces.size() - 1;
      unit().Order.push_back({TopLevelKind::Interface, SyncIdx});
      if (HasAsyncUuid) {
        InterfaceDecl Copy = unit().Interfaces[SyncIdx];
        synthesizeAsyncInterface(Copy, nullptr);
      }
    }
    return Error::success();
  }

  Error parseCoClass(AttributeList Attrs, LibraryDecl *InLib) {
    SourceLoc Loc = consume().Loc; // 'coclass'
    CoClassDecl CC;
    CC.Attrs = std::move(Attrs);
    CC.Namespace = CurNamespace;
    CC.IsImported = IsImported;
    CC.Loc = Loc;
    if (!at(TokKind::Ident))
      return errorHere("expected coclass name");
    CC.Name = consume().Text;

    // Forward coclass declaration: `coclass Foo;`
    if (match(TokKind::Semi)) {
      if (InLib && !CC.Name.empty())
        InLib->ReferencedNames.push_back(CC.Name);
      return Error::success();
    }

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
      unit().CoClasses.push_back(std::move(CC));
      unit().Order.push_back(
          {TopLevelKind::CoClass, unit().CoClasses.size() - 1});
    }
    return Error::success();
  }

  Error parseRuntimeClass(AttributeList Attrs) {
    SourceLoc Loc = consume().Loc; // 'runtimeclass'
    RuntimeClassDecl RC;
    RC.Attrs = std::move(Attrs);
    RC.Namespace = CurNamespace;
    RC.IsImported = IsImported;
    RC.Loc = Loc;

    if (!at(TokKind::Ident))
      return errorHere("expected runtimeclass name");
    RC.Name = consume().Text;

    // Optional base class / implemented interfaces in MIDL 3.0:
    // "runtimeclass Foo : Base, IBar" or "runtimeclass TaskItem : [default] IDerivedItem"
    if (match(TokKind::Colon)) {
      bool IsFirst = true;
      do {
        auto BaseAttrs = parseAttributes();
        if (!BaseAttrs)
          return BaseAttrs.takeError();
        auto RefType = parseTypeRef();
        if (!RefType)
          return RefType.takeError();
        std::string Ref = formatTypeRefForInterfaceRef(*RefType);

        StringRef Short = RefType->BaseName;
        size_t Dot = Short.rfind('.');
        if (Dot != StringRef::npos)
          Short = Short.slice(Dot + 1, Short.size());

        std::string QualName =
            (RefType->BaseName.find('.') != std::string::npos ||
             CurNamespace.empty())
                ? RefType->BaseName
                : (CurNamespace + "." + RefType->BaseName);
        bool KnownLocalClass = false;
        for (const auto &ExistingRC : unit().RuntimeClasses) {
          std::string FullRC =
              ExistingRC.Namespace.empty()
                  ? ExistingRC.Name
                  : (ExistingRC.Namespace + "." + ExistingRC.Name);
          if (ExistingRC.Name == RefType->BaseName || FullRC == QualName) {
            KnownLocalClass = true;
            break;
          }
        }

        bool LooksLikeInterface = false;
        if (!BaseAttrs->Items.empty() || !RefType->GenericArgs.empty() ||
            unit().findInterface(RefType->BaseName) != nullptr ||
            unit().findInterface(Short) != nullptr) {
          LooksLikeInterface = true;
        } else if (KnownLocalClass) {
          LooksLikeInterface = false;
        } else if (const ReferencedWinMDType *WinMDRef =
                       unit().findReferencedWinMDType(RefType->BaseName,
                                                      CurNamespace)) {
          LooksLikeInterface = (WinMDRef->Kind == WinMDTypeKind::Interface);
        } else {
          LooksLikeInterface =
              (Short.size() >= 2 && Short[0] == 'I' &&
               std::isupper(static_cast<unsigned char>(Short[1])));
        }

        if (IsFirst && !LooksLikeInterface) {
          RC.BaseName = std::move(Ref);
        } else {
          RC.ImplementedInterfaces.push_back(
              {std::move(*BaseAttrs), std::move(Ref), false});
        }
        IsFirst = false;
      } while (match(TokKind::Comma));
    }

    if (match(TokKind::Semi)) {
      RC.IsForwardDecl = true;
      unit().RuntimeClasses.push_back(std::move(RC));
      unit().Order.push_back(
          {TopLevelKind::RuntimeClass, unit().RuntimeClasses.size() - 1});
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

      // MIDL 2.0 style: "[default] interface ISampleWidget;" or parameterized
      // "[default] interface Windows.Foundation.Collections.IMap<HSTRING, HSTRING>;"
      if (matchIdent("interface")) {
        auto IType = parseTypeRef();
        if (!IType)
          return IType.takeError();
        if (Error E =
                expect(TokKind::Semi, "';' after interface in runtimeclass"))
          return E;
        RC.ImplementedInterfaces.push_back(
            {std::move(*MAttrs), formatTypeRefForInterfaceRef(*IType), false});
        continue;
      }

      // Parse optional MIDL 3.0 member modifiers ("static", "overridable",
      // "protected", "unsealed")
      bool IsStatic = false;
      bool IsOverridable = false;
      bool IsProtected = false;
      while (atIdent("static") || atIdent("overridable") ||
             atIdent("protected") || atIdent("unsealed")) {
        if (atIdent("static"))
          IsStatic = true;
        else if (atIdent("overridable"))
          IsOverridable = true;
        else if (atIdent("protected"))
          IsProtected = true;
        consume();
      }
      if (IsStatic)
        MAttrs->Items.push_back({"static", {}, cur().Loc});
      if (IsOverridable)
        MAttrs->Items.push_back({"overridable", {}, cur().Loc});
      if (IsProtected)
        MAttrs->Items.push_back({"protected", {}, cur().Loc});

      // MIDL 3.0 event: "[static] event TypedEventHandler<...> Changed;"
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
        RC.MemberOrder.push_back(
            {RuntimeClassDecl::MemberOrderItem::Event, RC.Events.size()});
        RC.Events.push_back(std::move(Ev));
        continue;
      }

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

      // MIDL 3.0 method or property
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
        RC.MemberOrder.push_back(
            {RuntimeClassDecl::MemberOrderItem::Method, RC.Methods.size()});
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
        RC.MemberOrder.push_back(
            {RuntimeClassDecl::MemberOrderItem::Property, RC.Properties.size()});
        RC.Properties.push_back(std::move(PD));
      } else if (match(TokKind::Semi)) {
        PropertyDecl PD;
        PD.Attrs = std::move(*MAttrs);
        PD.Type = std::move(*MemberType);
        PD.Name = std::move(MName);
        PD.HasGetter = true;
        PD.HasSetter = true;
        PD.Loc = MLoc;
        RC.MemberOrder.push_back(
            {RuntimeClassDecl::MemberOrderItem::Property, RC.Properties.size()});
        RC.Properties.push_back(std::move(PD));
      } else {
        return errorHere("expected '(', '{', or ';' after runtimeclass member");
      }
    }

    if (Error E = expect(TokKind::RBrace, "'}' closing runtimeclass"))
      return E;
    match(TokKind::Semi);

    unit().RuntimeClasses.push_back(std::move(RC));
    unit().Order.push_back(
        {TopLevelKind::RuntimeClass, unit().RuntimeClasses.size() - 1});
    return Error::success();
  }

  Error parseDelegate(AttributeList Attrs) {
    SourceLoc Loc = consume().Loc; // 'delegate'
    auto RetType = parseTypeRef();
    if (!RetType)
      return RetType.takeError();
    // Forward delegate declaration:
    //   `delegate AsyncActionCompletedHandler;`
    //   `delegate TypedEventHandler<TSender, TArgs>;`
    if (match(TokKind::Semi))
      return Error::success();
    while (at(TokKind::Ident) && isCallingConv(cur().Text))
      consume();
    if (!at(TokKind::Ident))
      return errorHere("expected delegate name");
    std::string Name = consume().Text;
    // Optional generic type parameters on delegate definition:
    //   `delegate HRESULT TypedEventHandler<TSender, TArgs>(...);`
    if (at(TokKind::Less)) {
      if (Error E = skipGenericParamList())
        return E;
    }
    auto Params = parseParamList();
    if (!Params)
      return Params.takeError();
    if (Error E = expect(TokKind::Semi, "';' after delegate"))
      return E;
    DelegateDecl DD;
    DD.Attrs = std::move(Attrs);
    DD.ReturnType = std::move(*RetType);
    DD.Name = std::move(Name);
    DD.Namespace = CurNamespace;
    DD.IsImported = IsImported;
    DD.Params = std::move(*Params);
    DD.Loc = Loc;
    unit().Delegates.push_back(std::move(DD));
    unit().Order.push_back(
        {TopLevelKind::Delegate, unit().Delegates.size() - 1});
    return Error::success();
  }

  Error parseApiContract(AttributeList Attrs) {
    SourceLoc Loc = consume().Loc; // 'apicontract'
    if (!at(TokKind::Ident))
      return errorHere("expected apicontract name");
    std::string Name = consume().Text;
    // Forward apicontract declaration (e.g. `apicontract UniversalApiContract;`).
    if (Attrs.Items.empty() && match(TokKind::Semi))
      return Error::success();
    if (at(TokKind::LBrace))
      skipBalanced(TokKind::LBrace, TokKind::RBrace);
    match(TokKind::Semi);
    unit().ApiContracts.push_back(
        {std::move(Attrs), std::move(Name), CurNamespace, IsImported, Loc});
    unit().Order.push_back(
        {TopLevelKind::ApiContract, unit().ApiContracts.size() - 1});
    return Error::success();
  }

  Error parseModule(AttributeList Attrs, LibraryDecl *InLib) {
    SourceLoc Loc = consume().Loc; // 'module'
    ModuleDecl Mod;
    Mod.Attrs = std::move(Attrs);
    Mod.IsImported = IsImported;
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
      if (isConstDecl()) {
        consume(); // 'const'
        auto T = parseTypeRef();
        if (!T)
          return T.takeError();
        if (!at(TokKind::Ident))
          return errorHere("expected const name in module");
        std::string N = consume().Text;
        if (Error E = expect(TokKind::Equal, "'='"))
          return E;
        std::string Val = formatConstExprTokens();
        if (Error E = expect(TokKind::Semi, "';'"))
          return E;
        Mod.Constants.push_back({std::move(*MAttrs), std::move(*T),
                                 std::move(N), std::move(Val), CurNamespace,
                                 IsImported, cur().Loc});
        continue;
      }
      auto Ret = parseTypeRef();
      if (!Ret)
        return Ret.takeError();
      while (at(TokKind::Ident) && isCallingConv(cur().Text))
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
      unit().Modules.push_back(std::move(Mod));
      unit().Order.push_back({TopLevelKind::Module, unit().Modules.size() - 1});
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

    if (!IsImported) {
      unit().Libraries.push_back(std::move(Lib));
      unit().Order.push_back(
          {TopLevelKind::Library, unit().Libraries.size() - 1});
    }
    return Error::success();
  }
};

} // namespace

static void applyInterfaceHandleAttrs(InterfaceDecl &Itf,
                                      const AttributeList &Attrs) {
  for (const auto &A : Attrs.Items) {
    StringRef N(A.Name);
    if (N.equals_insensitive("auto_handle")) {
      Itf.HandleKind = RpcHandleKind::Auto;
    } else if (N.equals_insensitive("explicit_handle")) {
      Itf.HandleKind = RpcHandleKind::Explicit;
    } else if (N.equals_insensitive("implicit_handle") && !A.Args.empty()) {
      Itf.HandleKind = RpcHandleKind::Implicit;
      StringRef Raw = StringRef(A.Args[0]).trim();
      // Format: "handle_t g" or "CustomHandleType g"
      size_t Space = Raw.rfind(' ');
      if (Space != StringRef::npos) {
        Itf.ImplicitHandleType = Raw.slice(0, Space).trim().str();
        Itf.ImplicitHandleName = Raw.slice(Space + 1, Raw.size()).trim().str();
      } else {
        Itf.ImplicitHandleType = "handle_t";
        Itf.ImplicitHandleName = Raw.str();
      }
    }
  }
}

Expected<MIDLUnit>
llvm::midl::parseIDL(StringRef SourceText, StringRef Filename,
                     const MidlOptions &Opts, ImportReaderFn ImportReader,
                     const StringMap<ReferencedWinMDType> *PreloadedWinMDTypes) {
  Lexer L(SourceText, Filename);
  auto ToksOrErr = L.tokenize();
  if (!ToksOrErr)
    return ToksOrErr.takeError();

  MIDLUnit Unit;
  Unit.SourceFile = Filename.str();
  if (PreloadedWinMDTypes) {
    for (const auto &KV : *PreloadedWinMDTypes)
      Unit.ReferencedWinMDTypes[KV.getKey()] = KV.getValue();
  }

  ImportContext Ctx{Opts, std::move(ImportReader), {}, {}, &Unit};
  Ctx.VisitedFiles.insert(canonicalizePathKey(Filename));

  Parser P(std::move(*ToksOrErr), Filename, Ctx, /*IsImported=*/false);
  if (Error E = P.parseIntoUnit())
    return std::move(E);

  for (auto &Itf : Unit.Interfaces)
    applyInterfaceHandleAttrs(Itf, Itf.Attrs);

  if (Opts.WinRT)
    lowerWinRTUnit(Unit, Opts);
  return Unit;
}

//===----------------------------------------------------------------------===//
// WinRT / MIDL 3.0 Lowering Pass
//===----------------------------------------------------------------------===//

namespace {

static bool isWinRTValueOrPrimitive(const MIDLUnit &Unit, StringRef BaseName,
                                    StringRef CurNS) {
  if (BaseName == "Boolean" || BaseName == "boolean" || BaseName == "bool" ||
      BaseName == "Int8" || BaseName == "UInt8" || BaseName == "Byte" ||
      BaseName == "BYTE" || BaseName == "Int16" || BaseName == "UInt16" ||
      BaseName == "Int32" || BaseName == "INT32" || BaseName == "UInt32" ||
      BaseName == "UINT32" || BaseName == "Int64" || BaseName == "INT64" ||
      BaseName == "UInt64" || BaseName == "UINT64" || BaseName == "Single" ||
      BaseName == "FLOAT" || BaseName == "Double" || BaseName == "DOUBLE" ||
      BaseName == "Char" || BaseName == "Char16" || BaseName == "WCHAR" ||
      BaseName == "String" || BaseName == "HSTRING" || BaseName == "Guid" ||
      BaseName == "GUID" || BaseName == "EventRegistrationToken" ||
      BaseName == "void" || BaseName == "HRESULT")
    return true;

  std::string Qual = (BaseName.contains('.') || CurNS.empty())
                         ? BaseName.str()
                         : (CurNS + "." + BaseName).str();
  for (const auto &E : Unit.Enums) {
    std::string Full = E.Namespace.empty() ? E.effectiveName()
                                           : (E.Namespace + "." + E.effectiveName());
    if (E.effectiveName() == BaseName || Full == Qual)
      return true;
  }
  for (const auto &S : Unit.Structs) {
    std::string Full = S.Namespace.empty() ? S.effectiveName()
                                           : (S.Namespace + "." + S.effectiveName());
    if (S.effectiveName() == BaseName || Full == Qual)
      return true;
  }
  if (const ReferencedWinMDType *Ref =
          Unit.findReferencedWinMDType(BaseName, CurNS))
    return Ref->isValueType();
  return false;
}

static StringRef defaultWinRTRetvalName(const TypeRef &RetType) {
  StringRef Short = RetType.BaseName;
  size_t Dot = Short.rfind('.');
  if (Dot != StringRef::npos)
    Short = Short.slice(Dot + 1, Short.size());
  if (Short.starts_with("IAsync"))
    return "operation";
  return "result";
}

static void appendSeedParam(std::string &Seed, const MIDLUnit &Unit,
                            const TypeRef &T, StringRef CurNS) {
  std::string S = T.toWinRTSeedType(CurNS);
  // Reference types (interfaces, delegates, runtimeclasses, generics) carry an
  // extra '*' in WinRT IID seeds when PointerDepth == 0 (already handled for
  // Object* in toWinRTSeedType).
  if (T.BaseName != "Object" && T.BaseName != "IInspectable" && !T.IsArray &&
      (!T.GenericArgs.empty() || !isWinRTValueOrPrimitive(Unit, T.BaseName, CurNS))) {
    S += "*";
  }
  Seed += S;
}

static void assignInterfaceUUIDv5(InterfaceDecl &Itf, const MIDLUnit &Unit) {
  if (Itf.Attrs.getUuid())
    return;
  std::string FullItfName =
      Itf.Namespace.empty() ? Itf.Name : (Itf.Namespace + "." + Itf.Name);
  std::string Seed = FullItfName + ":";
  for (const auto &M : Itf.Methods) {
    Seed += "HRESULT " + M.getEffectiveName() + "(";
    for (size_t I = 0; I < M.Params.size(); ++I) {
      if (I > 0)
        Seed += ",";
      appendSeedParam(Seed, Unit, M.Params[I].Type, Itf.Namespace);
    }
    Seed += ");";
  }
  Guid SynthUuid = computeWinRTUUIDv5(Seed);
  Itf.SeedComment = Seed;
  Itf.Attrs.Items.push_back(
      {"uuid", {SynthUuid.formatCanonical(/*Upper=*/false)}, Itf.Loc});
}

static void appendLoweredMethod(InterfaceDecl &Target, const MethodDecl &M) {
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
    RetP.Name = defaultWinRTRetvalName(M.ReturnType).str();
    ABI.Params.push_back(std::move(RetP));
  }
  Target.Methods.push_back(std::move(ABI));
}

static void appendLoweredProperty(InterfaceDecl &Target,
                                  const PropertyDecl &Prop) {
  Target.Properties.push_back(Prop);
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
    Target.Methods.push_back(std::move(GetM));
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
    Target.Methods.push_back(std::move(PutM));
  }
}

static void appendLoweredEvent(InterfaceDecl &Target, const EventDecl &Ev) {
  Target.Events.push_back(Ev);

  MethodDecl AddM;
  AddM.Attrs = Ev.Attrs;
  AddM.Attrs.Items.push_back({"eventadd", {}, Ev.Loc});
  AddM.ReturnType.BaseName = "HRESULT";
  AddM.Name = "add_" + Ev.Name;
  AddM.Loc = Ev.Loc;
  ParamDecl HandlerP;
  HandlerP.Attrs.Items.push_back({"in", {}, Ev.Loc});
  // Keep PointerDepth == 0 for the delegate handler type so .winmd emits
  // ELEMENT_TYPE_CLASS (single indirection) rather than ELEMENT_TYPE_BYREF.
  HandlerP.Type = Ev.HandlerType;
  HandlerP.Name = "handler";
  ParamDecl TokenOutP;
  TokenOutP.Attrs.Items.push_back({"out", {}, Ev.Loc});
  TokenOutP.Attrs.Items.push_back({"retval", {}, Ev.Loc});
  TokenOutP.Type.BaseName = "EventRegistrationToken";
  TokenOutP.Type.PointerDepth = 1;
  TokenOutP.Name = "token";
  AddM.Params.push_back(std::move(HandlerP));
  AddM.Params.push_back(std::move(TokenOutP));
  Target.Methods.push_back(std::move(AddM));

  MethodDecl RemM;
  RemM.Attrs = Ev.Attrs;
  RemM.Attrs.Items.push_back({"eventremove", {}, Ev.Loc});
  RemM.ReturnType.BaseName = "HRESULT";
  RemM.Name = "remove_" + Ev.Name;
  RemM.Loc = Ev.Loc;
  ParamDecl TokenInP;
  TokenInP.Attrs.Items.push_back({"in", {}, Ev.Loc});
  TokenInP.Type.BaseName = "EventRegistrationToken";
  TokenInP.Name = "token";
  RemM.Params.push_back(std::move(TokenInP));
  Target.Methods.push_back(std::move(RemM));
}

} // namespace

void llvm::midl::lowerWinRTUnit(MIDLUnit &Unit, const MidlOptions &Opts) {
  (void)Opts;

  // 1. Synthesize deterministic RFC 4122 UUIDv5 for delegates missing [uuid]
  //    and default [in] direction on unannotated delegate parameters.
  for (auto &Del : Unit.Delegates) {
    if (Del.IsImported)
      continue;
    for (auto &P : Del.Params) {
      if (!P.Attrs.has("in") && !P.Attrs.has("out"))
        P.Attrs.Items.push_back({"in", {}, P.Loc});
    }
    if (!Del.Attrs.getUuid()) {
      std::string FullDelName =
          Del.Namespace.empty() ? Del.Name : (Del.Namespace + "." + Del.Name);
      std::string Seed = FullDelName + ":HRESULT Invoke(";
      for (size_t I = 0; I < Del.Params.size(); ++I) {
        if (I > 0)
          Seed += ",";
        appendSeedParam(Seed, Unit, Del.Params[I].Type, Del.Namespace);
      }
      if (!Del.ReturnType.BaseName.empty() && Del.ReturnType.BaseName != "void" &&
          Del.ReturnType.BaseName != "HRESULT") {
        if (!Del.Params.empty())
          Seed += ",";
        TypeRef RetP = Del.ReturnType;
        RetP.PointerDepth += 1;
        appendSeedParam(Seed, Unit, RetP, Del.Namespace);
      }
      Seed += ");";
      Guid DelUuid = computeWinRTUUIDv5(Seed);
      Del.SeedComment = Seed;
      Del.Attrs.Items.push_back(
          {"uuid", {DelUuid.formatCanonical(/*Upper=*/false)}, Del.Loc});
    }
  }

  // 2. Lower MIDL 3.0 inline interface properties & events, and synthesize
  //    UUIDv5 for explicit WinRT interfaces missing [uuid].
  for (auto &Itf : Unit.Interfaces) {
    if (Itf.IsForwardDecl || Itf.IsImported)
      continue;
    if (Itf.BaseName.empty() && !Itf.IsDispInterface)
      Itf.BaseName = "IInspectable";
    if (!Itf.Attrs.has("object"))
      Itf.Attrs.Items.push_back({"object", {}, Itf.Loc});

    std::vector<PropertyDecl> OrigProps = std::move(Itf.Properties);
    Itf.Properties.clear();
    for (const auto &Prop : OrigProps)
      appendLoweredProperty(Itf, Prop);

    std::vector<EventDecl> OrigEvents = std::move(Itf.Events);
    Itf.Events.clear();
    for (const auto &Ev : OrigEvents)
      appendLoweredEvent(Itf, Ev);

    // Lower non-HRESULT return types on explicit MIDL 3.0 interface methods.
    for (auto &M : Itf.Methods) {
      if (!M.ReturnType.BaseName.empty() && M.ReturnType.BaseName != "HRESULT") {
        TypeRef OrigRet = M.ReturnType;
        M.ReturnType = TypeRef{};
        M.ReturnType.BaseName = "HRESULT";
        if (OrigRet.BaseName != "void") {
          ParamDecl RetP;
          RetP.Attrs.Items.push_back({"out", {}, M.Loc});
          RetP.Attrs.Items.push_back({"retval", {}, M.Loc});
          RetP.Type = std::move(OrigRet);
          RetP.Type.PointerDepth += 1;
          RetP.Name = defaultWinRTRetvalName(RetP.Type).str();
          M.Params.push_back(std::move(RetP));
        }
      }
    }

    assignInterfaceUUIDv5(Itf, Unit);
  }

  // 3. Synthesize exclusive default (I<Class>), statics (I<Class>Statics), and
  //    factory (I<Class>Factory) interfaces for MIDL 3.0 runtimeclasses.
  size_t NumRCs = Unit.RuntimeClasses.size();
  for (size_t RCIdx = 0; RCIdx < NumRCs; ++RCIdx) {
    // Re-fetch by index since pushing interfaces doesn't invalidate RCs,
    // keeping clean references throughout.
    auto &RC = Unit.RuntimeClasses[RCIdx];
    if (RC.IsForwardDecl || RC.IsImported)
      continue;

    if (!RC.Attrs.has("version") && !RC.Attrs.has("contract"))
      RC.Attrs.Items.push_back({"version", {"1.0"}, RC.Loc});
    if (!RC.Attrs.has("marshaling_behavior"))
      RC.Attrs.Items.push_back({"marshaling_behavior", {"agile"}, RC.Loc});
    if (!RC.Attrs.has("threading"))
      RC.Attrs.Items.push_back({"threading", {"both"}, RC.Loc});

    // Separate default (0-arg) vs parameterized constructors.
    bool HasDefaultCtor = false;
    std::vector<const MethodDecl *> FactoryCtors;
    for (const auto &Ctor : RC.Constructors) {
      if (Ctor.Params.empty())
        HasDefaultCtor = true;
      else
        FactoryCtors.push_back(&Ctor);
    }
    if (HasDefaultCtor && !RC.Attrs.has("activatable"))
      RC.Attrs.Items.push_back({"activatable", {"1.0"}, RC.Loc});

    // Build instance & static interfaces preserving member declaration order.
    InterfaceDecl InstItf;
    InstItf.Name = "I" + RC.Name;
    InstItf.BaseName = "IInspectable";
    InstItf.Namespace = RC.Namespace;
    InstItf.IsSynthesizedDefault = true;
    InstItf.SynthesizedForClass = RC.Name;
    InstItf.Loc = RC.Loc;
    InstItf.Attrs.Items.push_back({"object", {}, RC.Loc});
    InstItf.Attrs.Items.push_back({"version", {"1.0"}, RC.Loc});
    InstItf.Attrs.Items.push_back({"exclusiveto", {RC.Name}, RC.Loc});

    InterfaceDecl StaticItf;
    StaticItf.Name = "I" + RC.Name + "Statics";
    StaticItf.BaseName = "IInspectable";
    StaticItf.Namespace = RC.Namespace;
    StaticItf.IsSynthesizedStatics = true;
    StaticItf.SynthesizedForClass = RC.Name;
    StaticItf.Loc = RC.Loc;
    StaticItf.Attrs.Items.push_back({"object", {}, RC.Loc});
    StaticItf.Attrs.Items.push_back({"version", {"1.0"}, RC.Loc});
    StaticItf.Attrs.Items.push_back({"exclusiveto", {RC.Name}, RC.Loc});

    auto dispatchMember = [&](RuntimeClassDecl::MemberOrderItem::Kind K,
                              size_t Idx) {
      if (K == RuntimeClassDecl::MemberOrderItem::Method) {
        const auto &M = RC.Methods[Idx];
        appendLoweredMethod(M.Attrs.has("static") ? StaticItf : InstItf, M);
      } else if (K == RuntimeClassDecl::MemberOrderItem::Property) {
        const auto &P = RC.Properties[Idx];
        appendLoweredProperty(P.Attrs.has("static") ? StaticItf : InstItf, P);
      } else {
        const auto &E = RC.Events[Idx];
        appendLoweredEvent(E.Attrs.has("static") ? StaticItf : InstItf, E);
      }
    };

    if (!RC.MemberOrder.empty()) {
      for (const auto &Item : RC.MemberOrder)
        dispatchMember(Item.ItemKind, Item.Index);
    } else {
      for (size_t I = 0; I < RC.Properties.size(); ++I)
        dispatchMember(RuntimeClassDecl::MemberOrderItem::Property, I);
      for (size_t I = 0; I < RC.Methods.size(); ++I)
        dispatchMember(RuntimeClassDecl::MemberOrderItem::Method, I);
      for (size_t I = 0; I < RC.Events.size(); ++I)
        dispatchMember(RuntimeClassDecl::MemberOrderItem::Event, I);
    }

    if (!InstItf.Methods.empty()) {
      assignInterfaceUUIDv5(InstItf, Unit);
      Unit.Interfaces.push_back(std::move(InstItf));
      Unit.Order.push_back(
          {TopLevelKind::Interface, Unit.Interfaces.size() - 1});

      CoClassInterfaceRef Ref;
      Ref.Attrs.Items.push_back({"default", {}, RC.Loc});
      Ref.InterfaceName = "I" + RC.Name;
      RC.ImplementedInterfaces.insert(RC.ImplementedInterfaces.begin(),
                                      std::move(Ref));
    }

    if (!StaticItf.Methods.empty()) {
      assignInterfaceUUIDv5(StaticItf, Unit);
      std::string FullStatics =
          StaticItf.Namespace.empty()
              ? StaticItf.Name
              : (StaticItf.Namespace + "." + StaticItf.Name);
      Unit.Interfaces.push_back(std::move(StaticItf));
      Unit.Order.push_back(
          {TopLevelKind::Interface, Unit.Interfaces.size() - 1});
      RC.Attrs.Items.push_back({"static", {FullStatics, "1.0"}, RC.Loc});
    }

    // Synthesize I<ClassName>Factory for parameterized constructors.
    if (!FactoryCtors.empty()) {
      InterfaceDecl FactItf;
      FactItf.Name = "I" + RC.Name + "Factory";
      FactItf.BaseName = "IInspectable";
      FactItf.Namespace = RC.Namespace;
      FactItf.IsSynthesizedFactory = true;
      FactItf.SynthesizedForClass = RC.Name;
      FactItf.Loc = RC.Loc;
      FactItf.Attrs.Items.push_back({"object", {}, RC.Loc});
      FactItf.Attrs.Items.push_back({"version", {"1.0"}, RC.Loc});
      FactItf.Attrs.Items.push_back({"exclusiveto", {RC.Name}, RC.Loc});

      std::string FullRCName =
          RC.Namespace.empty() ? RC.Name : (RC.Namespace + "." + RC.Name);

      std::string DefaultItfName = "IInspectable";
      for (const auto &Impl : RC.ImplementedInterfaces) {
        if (Impl.Attrs.has("default")) {
          DefaultItfName = Impl.InterfaceName;
          break;
        }
      }
      if (DefaultItfName == "IInspectable" && !RC.ImplementedInterfaces.empty())
        DefaultItfName = RC.ImplementedInterfaces[0].InterfaceName;

      for (size_t CI = 0; CI < FactoryCtors.size(); ++CI) {
        const MethodDecl &Ctor = *FactoryCtors[CI];
        MethodDecl CreateM;
        CreateM.Attrs = Ctor.Attrs;
        CreateM.ReturnType.BaseName = "HRESULT";
        CreateM.Name =
            (CI == 0) ? "CreateInstance"
                      : ("CreateInstance" + std::to_string(CI + 1));
        CreateM.Loc = Ctor.Loc;
        for (const auto &P : Ctor.Params) {
          ParamDecl ABIP = P;
          if (!ABIP.Attrs.has("in") && !ABIP.Attrs.has("out"))
            ABIP.Attrs.Items.push_back({"in", {}, P.Loc});
          CreateM.Params.push_back(std::move(ABIP));
        }
        ParamDecl OutVal;
        OutVal.Attrs.Items.push_back({"out", {}, Ctor.Loc});
        OutVal.Attrs.Items.push_back({"retval", {}, Ctor.Loc});
        OutVal.Type.BaseName = DefaultItfName;
        OutVal.Type.WinMDOverrideBase = FullRCName;
        OutVal.Type.PointerDepth = 1; // +1 from reference type => I<Class>**
        OutVal.Name = "value";
        CreateM.Params.push_back(std::move(OutVal));
        FactItf.Methods.push_back(std::move(CreateM));
      }

      assignInterfaceUUIDv5(FactItf, Unit);
      std::string FullFactory =
          FactItf.Namespace.empty()
              ? FactItf.Name
              : (FactItf.Namespace + "." + FactItf.Name);
      Unit.Interfaces.push_back(std::move(FactItf));
      Unit.Order.push_back(
          {TopLevelKind::Interface, Unit.Interfaces.size() - 1});
      RC.Attrs.Items.push_back(
          {"activatable_factory", {FullFactory, "1.0"}, RC.Loc});
    }
  }
}


//===----------------------------------------------------------------------===//
// Application Configuration File (.acf) Parser
//===----------------------------------------------------------------------===//

namespace {

class AcfParser : protected TokenCursor {
public:
  AcfParser(std::vector<Token> Toks, MIDLUnit &Unit)
      : TokenCursor(std::move(Toks)), Unit(Unit) {}

  Error parse() {
    while (!at(TokKind::Eof)) {
      if (match(TokKind::Semi))
        continue;
      if (atIdent("include")) {
        consume();
        while (!at(TokKind::Semi) && !at(TokKind::Eof))
          consume();
        match(TokKind::Semi);
        continue;
      }
      if (atIdent("midl_pragma")) {
        consume();
        if (at(TokKind::Ident))
          consume();
        if (at(TokKind::LParen))
          skipBalanced(TokKind::LParen, TokKind::RParen);
        match(TokKind::Semi);
        continue;
      }

      auto AttrsOrErr = parseAttributes();
      if (!AttrsOrErr)
        return AttrsOrErr.takeError();
      AttributeList IfAttrs = std::move(*AttrsOrErr);

      if (at(TokKind::Eof))
        break;
      if (!matchIdent("interface"))
        return errorHere("expected 'interface' in ACF file");
      if (!at(TokKind::Ident))
        return errorHere("expected interface name in ACF file");
      std::string IfName = consume().Text;

      InterfaceDecl *TargetItf = findMutableInterface(IfName);
      if (TargetItf) {
        mergeAttrs(TargetItf->Attrs, IfAttrs);
        applyInterfaceHandleAttrs(*TargetItf, IfAttrs);
      }

      if (match(TokKind::Semi))
        continue;
      if (Error E = expect(TokKind::LBrace, "'{' in ACF interface"))
        return E;

      while (!at(TokKind::RBrace) && !at(TokKind::Eof)) {
        if (match(TokKind::Semi))
          continue;
        if (atIdent("include")) {
          consume();
          while (!at(TokKind::Semi) && !at(TokKind::Eof))
            consume();
          match(TokKind::Semi);
          continue;
        }
        if (atIdent("typedef")) {
          if (Error E = parseAcfTypedef())
            return E;
          continue;
        }
        auto MemAttrsOrErr = parseAttributes();
        if (!MemAttrsOrErr)
          return MemAttrsOrErr.takeError();
        AttributeList MemAttrs = std::move(*MemAttrsOrErr);
        if (atIdent("typedef")) {
          if (Error E = parseAcfTypedef(std::move(MemAttrs)))
            return E;
          continue;
        }
        if (!at(TokKind::Ident))
          return errorHere("expected method name or 'typedef' in ACF body");
        std::string MName = consume().Text;

        MethodDecl *TargetMethod = nullptr;
        if (TargetItf) {
          for (auto &M : TargetItf->Methods) {
            if (M.Name == MName) {
              TargetMethod = &M;
              break;
            }
          }
        }
        if (TargetMethod)
          mergeAttrs(TargetMethod->Attrs, MemAttrs);

        if (match(TokKind::LParen)) {
          size_t ParamIdx = 0;
          while (!at(TokKind::RParen) && !at(TokKind::Eof)) {
            auto PAttrsOrErr = parseAttributes();
            if (!PAttrsOrErr)
              return PAttrsOrErr.takeError();
            AttributeList PAttrs = std::move(*PAttrsOrErr);
            std::string PName;
            if (at(TokKind::Ident))
              PName = consume().Text;
            if (TargetMethod && !PAttrs.Items.empty()) {
              ParamDecl *TargetP = nullptr;
              if (!PName.empty()) {
                for (auto &P : TargetMethod->Params) {
                  if (P.Name == PName) {
                    TargetP = &P;
                    break;
                  }
                }
              }
              if (!TargetP && ParamIdx < TargetMethod->Params.size())
                TargetP = &TargetMethod->Params[ParamIdx];
              if (TargetP)
                mergeAttrs(TargetP->Attrs, PAttrs);
            }
            ++ParamIdx;
            if (!match(TokKind::Comma))
              break;
          }
          if (Error E = expect(TokKind::RParen, "')' in ACF method"))
            return E;
        }
        match(TokKind::Semi);
      }

      if (Error E = expect(TokKind::RBrace, "'}' closing ACF interface"))
        return E;
      match(TokKind::Semi);
    }
    return Error::success();
  }

private:
  MIDLUnit &Unit;

  static void mergeAttrs(AttributeList &Dst, const AttributeList &Src) {
    for (const auto &A : Src.Items)
      Dst.Items.push_back(A);
  }

  InterfaceDecl *findMutableInterface(StringRef Name) {
    for (auto &I : Unit.Interfaces)
      if (!I.IsForwardDecl && I.Name == Name)
        return &I;
    for (auto &L : Unit.Libraries)
      for (auto &I : L.Interfaces)
        if (!I.IsForwardDecl && I.Name == Name)
          return &I;
    return nullptr;
  }

  Error parseAcfTypedef(AttributeList Leading = {}) {
    consume(); // 'typedef'
    auto ExtraOrErr = parseAttributes();
    if (!ExtraOrErr)
      return ExtraOrErr.takeError();
    mergeAttrs(Leading, *ExtraOrErr);

    do {
      if (!at(TokKind::Ident))
        return errorHere("expected type name in ACF typedef");
      std::string TypeName = consume().Text;
      bool Found = false;
      for (auto &TD : Unit.Typedefs) {
        if (TD.Name == TypeName) {
          mergeAttrs(TD.Attrs, Leading);
          Found = true;
        }
      }
      for (auto &L : Unit.Libraries) {
        for (auto &TD : L.Typedefs) {
          if (TD.Name == TypeName) {
            mergeAttrs(TD.Attrs, Leading);
            Found = true;
          }
        }
      }
      if (!Found) {
        for (auto &SD : Unit.Structs) {
          if (SD.effectiveName() == TypeName || SD.Name == TypeName) {
            mergeAttrs(SD.Attrs, Leading);
            Found = true;
          }
        }
      }
    } while (match(TokKind::Comma));

    return expect(TokKind::Semi, "';' after ACF typedef");
  }
};

} // namespace

Error llvm::midl::parseACF(StringRef AcfText, StringRef Filename,
                           MIDLUnit &Unit) {
  Lexer L(AcfText, Filename);
  auto ToksOrErr = L.tokenize();
  if (!ToksOrErr)
    return ToksOrErr.takeError();
  AcfParser P(std::move(*ToksOrErr), Unit);
  return P.parse();
}

//===----------------------------------------------------------------------===//
// Semantic Validation
//===----------------------------------------------------------------------===//

namespace {

static bool isDefiniteNonPointerPrimitive(StringRef B) {
  return B == "void" || B == "boolean" || B == "byte" || B == "char" ||
         B == "small" || B == "short" || B == "int" || B == "long" ||
         B == "hyper" || B == "float" || B == "double" || B == "wchar_t" ||
         B == "long long" || B == "long int" || B == "short int" ||
         B == "BYTE" || B == "CHAR" || B == "WCHAR" || B == "SHORT" ||
         B == "USHORT" || B == "WORD" || B == "INT" || B == "UINT" ||
         B == "LONG" || B == "ULONG" || B == "DWORD" || B == "INT8" ||
         B == "UINT8" || B == "INT16" || B == "UINT16" || B == "INT32" ||
         B == "UINT32" || B == "INT64" || B == "UINT64" || B == "FLOAT" ||
         B == "DOUBLE" || B == "HRESULT" || B == "SCODE" ||
         B == "VARIANT_BOOL" || B == "DATE" || B == "CY" || B == "CURRENCY" ||
         B == "DECIMAL" || B == "VARIANT" || B == "GUID" || B == "IID" ||
         B == "CLSID" || B == "DISPID" || B == "LCID" || B == "BOOL" ||
         B == "error_status_t" || B == "handle_t";
}

} // namespace

std::vector<SemanticDiag>
llvm::midl::validateMIDLUnit(const MIDLUnit &Unit, const MidlOptions &Opts) {
  std::vector<SemanticDiag> Diags;

  auto addErr = [&](StringRef Code, const SourceLoc &Loc, const Twine &Msg) {
    Diags.push_back({/*IsError=*/true, Code.str(), Loc, Msg.str()});
  };
  auto addWarn = [&](StringRef Code, const SourceLoc &Loc, const Twine &Msg) {
    Diags.push_back({/*IsError=*/false, Code.str(), Loc, Msg.str()});
  };

  auto checkUuidAttr = [&](const AttributeList &Attrs, StringRef DeclName) {
    if (const Attribute *U = Attrs.find("uuid")) {
      if (U->Args.empty() || !parseMidlGuid(U->Args[0])) {
        addErr("MIDL2025", U->Loc,
               "malformed [uuid(...)] attribute on '" + DeclName + "'");
      }
    }
    if (const Attribute *AU = Attrs.find("async_uuid")) {
      if (AU->Args.empty() || !parseMidlGuid(AU->Args[0])) {
        addErr("MIDL2025", AU->Loc,
               "malformed [async_uuid(...)] attribute on '" + DeclName + "'");
      }
    }
    for (const auto &A : Attrs.Items) {
      if (StringRef(A.Name).equals_insensitive("custom")) {
        if (A.Args.empty() || !parseMidlGuid(A.Args[0])) {
          addErr("MIDL2025", A.Loc,
                 "malformed [custom(...)] GUID attribute on '" + DeclName +
                     "'");
        }
      }
    }
  };

  // Collect known enum, struct, and typedef declarations for definite
  // non-pointer [out] check (MIDL2042).
  StringSet<> KnownValueDecls;
  StringMap<const TypedefDecl *> KnownTypedefs;
  for (const auto &E : Unit.Enums) {
    if (!E.Name.empty())
      KnownValueDecls.insert(E.Name);
    if (!E.TypedefName.empty())
      KnownValueDecls.insert(E.TypedefName);
  }
  for (const auto &S : Unit.Structs) {
    if (!S.Name.empty())
      KnownValueDecls.insert(S.Name);
    if (!S.TypedefName.empty())
      KnownValueDecls.insert(S.TypedefName);
  }
  for (const auto &TD : Unit.Typedefs)
    if (!TD.Name.empty())
      KnownTypedefs[TD.Name] = &TD;
  for (const auto &L : Unit.Libraries) {
    for (const auto &E : L.Enums) {
      if (!E.Name.empty())
        KnownValueDecls.insert(E.Name);
      if (!E.TypedefName.empty())
        KnownValueDecls.insert(E.TypedefName);
    }
    for (const auto &S : L.Structs) {
      if (!S.Name.empty())
        KnownValueDecls.insert(S.Name);
      if (!S.TypedefName.empty())
        KnownValueDecls.insert(S.TypedefName);
    }
    for (const auto &TD : L.Typedefs)
      if (!TD.Name.empty())
        KnownTypedefs[TD.Name] = &TD;
  }

  auto isDefiniteNonPointerType = [&](const TypeRef &Raw) -> bool {
    TypeRef Cur = Raw;
    std::set<std::string> Visited;
    while (Cur.PointerDepth == 0 && !Cur.IsArray && !Cur.IsSafeArray) {
      if (isDefiniteNonPointerPrimitive(Cur.BaseName) ||
          KnownValueDecls.count(Cur.BaseName))
        return true;
      auto It = KnownTypedefs.find(Cur.BaseName);
      if (It == KnownTypedefs.end() || !Visited.insert(Cur.BaseName).second)
        return false;
      const TypedefDecl *TD = It->second;
      if (TD->Attrs.has("context_handle") || TD->IsFuncPtr)
        return false;
      Cur = TD->Underlying;
    }
    return false;
  };

  auto validateInterface = [&](const InterfaceDecl &Itf) {
    if (Itf.IsImported)
      return;
    checkUuidAttr(Itf.Attrs, Itf.Name);
    if (Itf.IsForwardDecl)
      return;

    // Rule 5: Missing [uuid] on non-imported, non-forward, non-[local],
    // non-WinRT [object] interface.
    if (!Opts.WinRT && Itf.isObjectInterface() && !Itf.Attrs.has("local") &&
        !Itf.Attrs.has("uuid")) {
      addErr("MIDL2079", Itf.Loc,
             "missing [uuid] attribute on object interface '" + Itf.Name + "'");
    }

    // Rule 1: Duplicate [id(N)] keyed by (DispId, InvokeKind).
    std::set<std::pair<int64_t, uint32_t>> SeenMethodIds;
    std::set<int64_t> SeenPropIds;

    for (const auto &Prop : Itf.DispProperties) {
      checkUuidAttr(Prop.Attrs, Prop.Name);
      if (const Attribute *IdA = Prop.Attrs.find("id")) {
        if (!IdA->Args.empty()) {
          int64_t IdVal = 0;
          if (!StringRef(IdA->Args[0]).trim().getAsInteger(0, IdVal)) {
            if (!SeenPropIds.insert(IdVal).second) {
              addErr("MIDL2021", IdA->Loc,
                     "duplicate [id(" + std::to_string(IdVal) +
                         ")] on dispinterface property '" + Prop.Name + "'");
            }
          }
        }
      }
    }

    for (const auto &M : Itf.Methods) {
      checkUuidAttr(M.Attrs, M.Name);
      if (M.Attrs.has("call_as"))
        continue;

      if (const Attribute *IdA = M.Attrs.find("id")) {
        if (!IdA->Args.empty()) {
          int64_t IdVal = 0;
          if (!StringRef(IdA->Args[0]).trim().getAsInteger(0, IdVal)) {
            uint32_t InvKind = 1;
            if (M.Attrs.has("propget"))
              InvKind = 2;
            else if (M.Attrs.has("propput"))
              InvKind = 4;
            else if (M.Attrs.has("propputref"))
              InvKind = 8;

            if (SeenPropIds.count(IdVal) ||
                !SeenMethodIds.insert({IdVal, InvKind}).second) {
              addErr("MIDL2021", IdA->Loc,
                     "duplicate [id(" + std::to_string(IdVal) +
                         ")] on method '" + M.Name + "'");
            }
          }
        }
      }

      for (size_t PI = 0; PI < M.Params.size(); ++PI) {
        const auto &P = M.Params[PI];
        if (P.IsVariadic)
          continue;
        checkUuidAttr(P.Attrs, P.Name);

        // Rule 7: Method-only attributes on a parameter -> warning MIDL2461.
        for (StringRef BadAttr : {"propget", "propput", "propputref"}) {
          if (const Attribute *BA = P.Attrs.find(BadAttr)) {
            addWarn("MIDL2461", BA->Loc,
                    "method attribute [" + BadAttr +
                        "] applied to parameter '" + P.Name + "'");
          }
        }

        // Rule 3: [retval] must be last parameter and must also have [out].
        if (const Attribute *RetA = P.Attrs.find("retval")) {
          if (PI + 1 != M.Params.size()) {
            addErr("MIDL2281", RetA->Loc,
                   "[retval] parameter '" + P.Name +
                       "' must be the last parameter of '" + M.Name + "'");
          }
          if (!P.Attrs.has("out")) {
            addErr("MIDL2281", RetA->Loc,
                   "[retval] parameter '" + P.Name +
                       "' must also have the [out] attribute");
          }
        }

        // Rule 4: [out]/[retval] on definite non-pointer primitive/struct/enum
        // (including typedef aliases to non-pointer types).
        if (!Opts.WinRT && !Itf.Attrs.has("local") && !M.Attrs.has("local") &&
            (P.Attrs.has("out") || P.Attrs.has("retval")) &&
            isDefiniteNonPointerType(P.Type)) {
          addErr("MIDL2042", P.Loc,
                 "[out] parameter '" + P.Name + "' of non-pointer type '" +
                     P.Type.BaseName + "' must be a pointer");
        }
      }
    }
  };

  for (const auto &E : Unit.Enums)
    if (!E.IsImported)
      checkUuidAttr(E.Attrs, E.effectiveName());
  for (const auto &S : Unit.Structs)
    if (!S.IsImported)
      checkUuidAttr(S.Attrs, S.effectiveName());
  for (const auto &TD : Unit.Typedefs)
    if (!TD.IsImported)
      checkUuidAttr(TD.Attrs, TD.Name);
  for (const auto &I : Unit.Interfaces)
    validateInterface(I);
  for (const auto &CC : Unit.CoClasses)
    if (!CC.IsImported)
      checkUuidAttr(CC.Attrs, CC.Name);
  for (const auto &RC : Unit.RuntimeClasses)
    if (!RC.IsImported)
      checkUuidAttr(RC.Attrs, RC.Name);
  for (const auto &D : Unit.Delegates)
    if (!D.IsImported)
      checkUuidAttr(D.Attrs, D.Name);
  for (const auto &M : Unit.Modules)
    if (!M.IsImported)
      checkUuidAttr(M.Attrs, M.Name);

  for (const auto &Lib : Unit.Libraries) {
    checkUuidAttr(Lib.Attrs, Lib.Name);

    // Rule 2: [id]/[propget]/[propput]/[propputref]/[retval] on library.
    for (const auto &A : Lib.Attrs.Items) {
      StringRef N(A.Name);
      if (N.equals_insensitive("id") || N.equals_insensitive("propget") ||
          N.equals_insensitive("propput") ||
          N.equals_insensitive("propputref") ||
          N.equals_insensitive("retval")) {
        addErr("MIDL2072", A.Loc,
               "attribute [" + N + "] is not valid on library '" + Lib.Name +
                   "'");
      }
    }

    for (const auto &E : Lib.Enums)
      checkUuidAttr(E.Attrs, E.effectiveName());
    for (const auto &S : Lib.Structs)
      checkUuidAttr(S.Attrs, S.effectiveName());
    for (const auto &TD : Lib.Typedefs)
      checkUuidAttr(TD.Attrs, TD.Name);
    for (const auto &I : Lib.Interfaces)
      validateInterface(I);
    for (const auto &CC : Lib.CoClasses)
      checkUuidAttr(CC.Attrs, CC.Name);
    for (const auto &M : Lib.Modules)
      checkUuidAttr(M.Attrs, M.Name);
  }

  return Diags;
}
