//===- llvm-mofcomp.cpp - Windows WMI Managed Object Format Compiler ------===//
//
// Part of the LLVM Project, under the Apache License v2.0 with LLVM Exceptions.
// See https://llvm.org/LICENSE.txt for license information.
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
//
//===----------------------------------------------------------------------===//
//
// Compiles Windows WMI Managed Object Format (.mof) files into:
//   - Binary MOF (.bmf) files wrapped in the FOMB comp_type=1 / DS\x00\x01
//     MRCF framing required by Windows WDK wmimofck.exe,
//   - Split language-neutral (.mof) and localized amended (.mfl) files via
//     -Amendment:<locale> -MOF:<out.mof> -MFL:<out.mfl>,
//   - Offline syntax (-check) and WDK WMI (-WMI) validation.
//
//===----------------------------------------------------------------------===//

#include "llvm/ADT/ArrayRef.h"
#include "llvm/ADT/SmallString.h"
#include "llvm/ADT/SmallVector.h"
#include "llvm/ADT/StringExtras.h"
#include "llvm/ADT/StringMap.h"
#include "llvm/ADT/StringRef.h"
#include "llvm/ADT/Twine.h"
#include "llvm/Object/Binary.h"
#include "llvm/Object/COFF.h"
#include "llvm/Option/Arg.h"
#include "llvm/Option/ArgList.h"
#include "llvm/Option/OptTable.h"
#include "llvm/Option/Option.h"
#include "llvm/Support/Allocator.h"
#include "llvm/Support/CommandLine.h"
#include "llvm/Support/ConvertUTF.h"
#include "llvm/Support/Driver.h"
#include "llvm/Support/Endian.h"
#include "llvm/Support/Error.h"
#include "llvm/Support/FileSystem.h"
#include "llvm/Support/Format.h"
#include "llvm/Support/MemoryBuffer.h"
#include "llvm/Support/Path.h"
#include "llvm/Support/Process.h"
#include "llvm/Support/StringSaver.h"
#include "llvm/Support/SwapByteOrder.h"
#include "llvm/Support/WindowsGUID.h"
#include "llvm/Support/WithColor.h"
#include "llvm/Support/raw_ostream.h"

#include <algorithm>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <optional>
#include <set>
#include <string>
#include <utility>
#include <vector>

using namespace llvm;
using namespace llvm::opt;

namespace {

//===----------------------------------------------------------------------===//
// CLI Option Table
//===----------------------------------------------------------------------===//

enum ID {
  OPT_INVALID = 0,
#define OPTION(...) LLVM_MAKE_OPT_ID(__VA_ARGS__),
#include "Opts.inc"
#undef OPTION
};

#define OPTTABLE_CODE
#include "Opts.inc"

class MofcompOptTable : public opt::OptTable {
public:
  MofcompOptTable() : OptTable(optionTables(), /*IgnoreCase=*/true) {}
};

[[noreturn]] static void reportFatal(const Twine &Msg) {
  WithColor::error(errs(), "llvm-mofcomp") << Msg << '\n';
  std::exit(1);
}

static void reportError(StringRef File, unsigned Line, unsigned Col,
                        const Twine &Msg) {
  if (!File.empty() && Line > 0) {
    errs() << File << ':' << Line << ':' << Col << ": ";
    WithColor::error(errs()) << Msg << '\n';
  } else {
    WithColor::error(errs(), "llvm-mofcomp") << Msg << '\n';
  }
}

//===----------------------------------------------------------------------===//
// UTF-8 / UTF-16LE Conversion Utilities
//===----------------------------------------------------------------------===//

static void appendUTF8CodePoint(std::string &Out, uint32_t CP) {
  char Buf[UNI_MAX_UTF8_BYTES_PER_CODE_POINT];
  char *End = Buf;
  if (ConvertCodePointToUTF8(CP, End))
    Out.append(Buf, End - Buf);
  else
    Out.push_back('?');
}

static Expected<std::string> decodeSourceToUTF8(StringRef Raw) {
  const auto *Bytes = reinterpret_cast<const uint8_t *>(Raw.data());
  size_t Len = Raw.size();

  // UTF-8 BOM
  if (Len >= 3 && Bytes[0] == 0xEF && Bytes[1] == 0xBB && Bytes[2] == 0xBF)
    return Raw.drop_front(3).str();

  // UTF-16LE or UTF-16BE BOM
  ArrayRef<char> RawChars(Raw.data(), Raw.size());
  if (hasUTF16ByteOrderMark(RawChars)) {
    if (Len % 2 != 0)
      return createStringError(inconvertibleErrorCode(),
                               "UTF-16 input has odd byte length");
    std::string Out;
    if (!convertUTF16ToUTF8String(RawChars, Out))
      return createStringError(inconvertibleErrorCode(),
                               "invalid UTF-16 sequence in input");
    return Out;
  }

  return Raw.str();
}

static SmallVector<UTF16, 64> encodeUTF8ToUTF16(StringRef S) {
  SmallVector<UTF16, 64> Out;
  if (!convertUTF8ToUTF16String(S, Out)) {
    Out.clear();
    Out.reserve(S.size() + 1);
    for (unsigned char B : S)
      Out.push_back(B);
  }
  Out.push_back(0);
  return Out;
}

//===----------------------------------------------------------------------===//
// MOF AST
//===----------------------------------------------------------------------===//

// WBEM_FLAVOR_TYPE bitmask constants (verified against real WDK BMOF files).
constexpr uint32_t FLAVOR_TO_INSTANCE = 0x01;
constexpr uint32_t FLAVOR_TO_SUBCLASS = 0x02;
constexpr uint32_t FLAVOR_DISABLE_OVERRIDE = 0x10;
constexpr uint32_t FLAVOR_AMENDED = 0x80;

struct MofValue {
  enum class Kind { Null, Bool, Int, Real, String, Char16, Alias, Array };
  Kind K = Kind::Null;
  bool BoolVal = false;
  int64_t IntVal = 0;
  double RealVal = 0.0;
  std::string StrVal;
  uint16_t CharVal = 0;
  std::vector<MofValue> ArrayElems;

  static MofValue makeNull() { return MofValue{}; }
  static MofValue makeBool(bool V) {
    MofValue R;
    R.K = Kind::Bool;
    R.BoolVal = V;
    return R;
  }
  static MofValue makeInt(int64_t V) {
    MofValue R;
    R.K = Kind::Int;
    R.IntVal = V;
    return R;
  }
  static MofValue makeReal(double V) {
    MofValue R;
    R.K = Kind::Real;
    R.RealVal = V;
    return R;
  }
  static MofValue makeString(std::string S) {
    MofValue R;
    R.K = Kind::String;
    R.StrVal = std::move(S);
    return R;
  }
  static MofValue makeChar16(uint16_t C) {
    MofValue R;
    R.K = Kind::Char16;
    R.CharVal = C;
    return R;
  }
  static MofValue makeAlias(std::string A) {
    MofValue R;
    R.K = Kind::Alias;
    R.StrVal = std::move(A);
    return R;
  }
  static MofValue makeArray(std::vector<MofValue> Elems) {
    MofValue R;
    R.K = Kind::Array;
    R.ArrayElems = std::move(Elems);
    return R;
  }
};

struct MofQualifier {
  std::string Name;
  MofValue Value;
  uint32_t Flavor = 0;
  bool ImplicitTrue = false;
  unsigned Line = 0;
};

struct MofType {
  std::string BaseName;
  bool IsRef = false;
  bool IsArray = false;
  std::optional<uint32_t> FixedArraySize;
};

struct MofProperty {
  std::string Name;
  MofType Type;
  std::vector<MofQualifier> Qualifiers;
  std::optional<MofValue> DefaultValue;
  unsigned Line = 0;
};

struct MofParam {
  std::string Name;
  MofType Type;
  std::vector<MofQualifier> Qualifiers;
  std::optional<MofValue> DefaultValue;
  unsigned Line = 0;
};

struct MofMethod {
  std::string Name;
  MofType ReturnType;
  std::vector<MofQualifier> Qualifiers;
  std::vector<MofParam> Params;
  unsigned Line = 0;
};

struct MofObject {
  bool IsInstance = false;
  std::string Name;
  std::string SuperClass;
  std::string Alias;
  std::string Namespace;
  std::vector<MofQualifier> Qualifiers;
  std::vector<MofProperty> Properties;
  std::vector<MofMethod> Methods;
  unsigned Line = 0;
  std::string SourceFile;
};

struct MofQualifierDecl {
  std::string Name;
  MofType Type;
  std::optional<MofValue> DefaultValue;
  uint32_t DefaultFlavor = 0;
};

struct MofUnit {
  bool HasAutoRecover = false;
  bool HasExplicitNamespacePragma = false;
  std::vector<std::string> ClassFlags;
  StringMap<MofQualifierDecl> QualifierDecls;
  std::vector<MofObject> Objects;
  std::string CurrentNamespace = "root\\default";
  std::string CurrentLocale;
  std::string PragmaAmendment;
};

//===----------------------------------------------------------------------===//
// MOF Lexer
//===----------------------------------------------------------------------===//

enum class TokKind {
  Eof,
  Ident,
  String,
  Char,
  Int,
  Real,
  Alias,
  Pragma,
  LBracket,
  RBracket,
  LBrace,
  RBrace,
  LParen,
  RParen,
  Semi,
  Comma,
  Colon,
  Equals,
  Plus,
  Minus,
};

struct Token {
  TokKind Kind = TokKind::Eof;
  std::string Text;
  int64_t IntVal = 0;
  double RealVal = 0.0;
  uint16_t CharVal = 0;
  unsigned Line = 1;
  unsigned Col = 1;
};

static bool isIdentStart(char C) {
  return isAlpha(C) || C == '_';
}

static bool isIdentContinue(char C) {
  return isAlnum(C) || C == '_';
}

static int hexDigitValue(char C) {
  if (C >= '0' && C <= '9')
    return C - '0';
  if (C >= 'a' && C <= 'f')
    return 10 + (C - 'a');
  if (C >= 'A' && C <= 'F')
    return 10 + (C - 'A');
  return -1;
}

class MofLexer {
public:
  MofLexer(StringRef File, StringRef Src) : File(File), Src(Src) {}

  bool lexAll(std::vector<Token> &Out) {
    while (true) {
      skipWhitespaceAndComments();
      if (HadError)
        return false;

      Token T;
      T.Line = Line;
      T.Col = Col;

      if (Pos >= Src.size()) {
        T.Kind = TokKind::Eof;
        Out.push_back(std::move(T));
        return true;
      }

      char C = Src[Pos];

      if (C == '#') {
        if (!lexDirective(Out, T.Line, T.Col))
          return false;
        continue;
      }

      if (C == '"') {
        bool RawIncludePath = false;
        if (Out.size() >= 3 && Out[Out.size() - 1].Kind == TokKind::LParen &&
            Out[Out.size() - 2].Kind == TokKind::Ident &&
            StringRef(Out[Out.size() - 2].Text).equals_insensitive("include") &&
            Out[Out.size() - 3].Kind == TokKind::Pragma)
          RawIncludePath = true;
        if (RawIncludePath ? !lexIncludeString(T) : !lexString(T))
          return false;
        Out.push_back(std::move(T));
        continue;
      }

      if (C == '\'') {
        if (!lexChar(T))
          return false;
        Out.push_back(std::move(T));
        continue;
      }

      if (C == '$') {
        advance();
        size_t Start = Pos;
        while (Pos < Src.size() && isIdentContinue(Src[Pos]))
          advance();
        if (Pos == Start) {
          error(T.Line, T.Col, "expected alias identifier after '$'");
          return false;
        }
        T.Kind = TokKind::Alias;
        T.Text = Src.slice(Start, Pos).str();
        Out.push_back(std::move(T));
        continue;
      }

      if (isIdentStart(C)) {
        size_t Start = Pos;
        while (Pos < Src.size() && isIdentContinue(Src[Pos]))
          advance();
        T.Kind = TokKind::Ident;
        T.Text = Src.slice(Start, Pos).str();
        Out.push_back(std::move(T));
        continue;
      }

      if (isDigit(C) || (C == '.' && Pos + 1 < Src.size() && isDigit(Src[Pos + 1]))) {
        if (!lexNumber(T))
          return false;
        Out.push_back(std::move(T));
        continue;
      }

      advance();
      T.Text.assign(1, C);
      switch (C) {
      case '[':
        T.Kind = TokKind::LBracket;
        break;
      case ']':
        T.Kind = TokKind::RBracket;
        break;
      case '{':
        T.Kind = TokKind::LBrace;
        break;
      case '}':
        T.Kind = TokKind::RBrace;
        break;
      case '(':
        T.Kind = TokKind::LParen;
        break;
      case ')':
        T.Kind = TokKind::RParen;
        break;
      case ';':
        T.Kind = TokKind::Semi;
        break;
      case ',':
        T.Kind = TokKind::Comma;
        break;
      case ':':
        T.Kind = TokKind::Colon;
        break;
      case '=':
        T.Kind = TokKind::Equals;
        break;
      case '+':
        T.Kind = TokKind::Plus;
        break;
      case '-':
        T.Kind = TokKind::Minus;
        break;
      default:
        error(T.Line, T.Col, Twine("unexpected character '") + T.Text + "'");
        return false;
      }
      Out.push_back(std::move(T));
    }
  }

private:
  StringRef File;
  StringRef Src;
  size_t Pos = 0;
  unsigned Line = 1;
  unsigned Col = 1;
  bool HadError = false;

  void error(unsigned L, unsigned C, const Twine &Msg) {
    reportError(File, L, C, Msg);
    HadError = true;
  }

  char peek(size_t Offset = 0) const {
    return (Pos + Offset < Src.size()) ? Src[Pos + Offset] : '\0';
  }

  char advance() {
    char C = Src[Pos++];
    if (C == '\n') {
      ++Line;
      Col = 1;
    } else {
      ++Col;
    }
    return C;
  }

  void skipWhitespaceAndComments() {
    while (Pos < Src.size()) {
      char C = Src[Pos];
      if (C == ' ' || C == '\t' || C == '\r' || C == '\n' || C == '\f' ||
          C == '\v') {
        advance();
        continue;
      }
      if (C == '\\' && peek(1) == '\n') {
        advance();
        advance();
        continue;
      }
      if (C == '\\' && peek(1) == '\r' && peek(2) == '\n') {
        advance();
        advance();
        advance();
        continue;
      }
      if (C == '/' && peek(1) == '/') {
        while (Pos < Src.size() && Src[Pos] != '\n')
          advance();
        continue;
      }
      if (C == '/' && peek(1) == '*') {
        unsigned StartLine = Line;
        unsigned StartCol = Col;
        advance();
        advance();
        bool Closed = false;
        while (Pos < Src.size()) {
          if (Src[Pos] == '*' && peek(1) == '/') {
            advance();
            advance();
            Closed = true;
            break;
          }
          advance();
        }
        if (!Closed) {
          error(StartLine, StartCol, "unterminated block comment");
          return;
        }
        continue;
      }
      break;
    }
  }

  bool lexDirective(std::vector<Token> &Out, unsigned StartLine,
                    unsigned StartCol) {
    advance(); // '#'
    while (Pos < Src.size() && (Src[Pos] == ' ' || Src[Pos] == '\t'))
      advance();
    size_t Start = Pos;
    while (Pos < Src.size() && isIdentContinue(Src[Pos]))
      advance();
    StringRef Dir = Src.slice(Start, Pos);
    if (Dir.equals_insensitive("pragma")) {
      Token T;
      T.Kind = TokKind::Pragma;
      T.Text = "#pragma";
      T.Line = StartLine;
      T.Col = StartCol;
      Out.push_back(std::move(T));
      return true;
    }
    if (Dir.equals_insensitive("include")) {
      Token P;
      P.Kind = TokKind::Pragma;
      P.Text = "#pragma";
      P.Line = StartLine;
      P.Col = StartCol;
      Out.push_back(std::move(P));
      Token Inc;
      Inc.Kind = TokKind::Ident;
      Inc.Text = "include";
      Inc.Line = StartLine;
      Inc.Col = StartCol;
      Out.push_back(std::move(Inc));
      return true;
    }
    if (Dir.equals_insensitive("line")) {
      // Skip preprocessor #line directive to end of line.
      while (Pos < Src.size() && Src[Pos] != '\n')
        advance();
      return true;
    }
    error(StartLine, StartCol,
          Twine("unsupported preprocessor directive '#") + Dir + "'");
    return false;
  }

  bool readEscape(uint32_t &CP, unsigned EscLine, unsigned EscCol) {
    if (Pos >= Src.size()) {
      error(EscLine, EscCol, "unterminated escape sequence");
      return false;
    }
    char E = advance();
    switch (E) {
    case '"':
      CP = '"';
      return true;
    case '\'':
      CP = '\'';
      return true;
    case '\\':
      CP = '\\';
      return true;
    case 'n':
      CP = '\n';
      return true;
    case 'r':
      CP = '\r';
      return true;
    case 't':
      CP = '\t';
      return true;
    case 'b':
      CP = '\b';
      return true;
    case 'f':
      CP = '\f';
      return true;
    case 'x':
    case 'X': {
      uint32_t Val = 0;
      unsigned Count = 0;
      while (Count < 4 && Pos < Src.size()) {
        int D = hexDigitValue(Src[Pos]);
        if (D < 0)
          break;
        Val = (Val << 4) | static_cast<uint32_t>(D);
        advance();
        ++Count;
      }
      if (Count == 0) {
        error(EscLine, EscCol, "expected hex digit in \\x escape sequence");
        return false;
      }
      CP = Val;
      return true;
    }
    case 'u':
    case 'U': {
      uint32_t Val = 0;
      for (unsigned I = 0; I < 4; ++I) {
        if (Pos >= Src.size()) {
          error(EscLine, EscCol, "incomplete \\u escape sequence");
          return false;
        }
        int D = hexDigitValue(Src[Pos]);
        if (D < 0) {
          error(EscLine, EscCol, "invalid hex digit in \\u escape sequence");
          return false;
        }
        Val = (Val << 4) | static_cast<uint32_t>(D);
        advance();
      }
      CP = Val;
      return true;
    }
    default:
      if (E >= '0' && E <= '7') {
        uint32_t Val = static_cast<uint32_t>(E - '0');
        for (unsigned I = 0; I < 2 && Pos < Src.size(); ++I) {
          if (Src[Pos] >= '0' && Src[Pos] <= '7') {
            Val = (Val << 3) | static_cast<uint32_t>(advance() - '0');
          } else {
            break;
          }
        }
        CP = Val;
        return true;
      }
      CP = static_cast<unsigned char>(E);
      return true;
    }
  }

  bool lexString(Token &T) {
    unsigned StartLine = Line;
    unsigned StartCol = Col;
    advance(); // '"'
    std::string Val;
    while (Pos < Src.size()) {
      char C = Src[Pos];
      if (C == '"') {
        advance();
        T.Kind = TokKind::String;
        T.Text = std::move(Val);
        return true;
      }
      if (C == '\n') {
        error(StartLine, StartCol, "unterminated string literal");
        return false;
      }
      if (C == '\\') {
        if (peek(1) == '\n') {
          advance();
          advance();
          continue;
        }
        if (peek(1) == '\r' && peek(2) == '\n') {
          advance();
          advance();
          advance();
          continue;
        }
        unsigned EL = Line, EC = Col;
        advance();
        uint32_t CP = 0;
        if (!readEscape(CP, EL, EC))
          return false;
        appendUTF8CodePoint(Val, CP);
      } else {
        Val.push_back(advance());
      }
    }
    error(StartLine, StartCol, "unterminated string literal");
    return false;
  }

  bool lexIncludeString(Token &T) {
    unsigned StartLine = Line;
    unsigned StartCol = Col;
    advance(); // '"'
    std::string Val;
    while (Pos < Src.size()) {
      char C = Src[Pos];
      if (C == '"') {
        advance();
        T.Kind = TokKind::String;
        T.Text = std::move(Val);
        return true;
      }
      if (C == '\n') {
        error(StartLine, StartCol, "unterminated include path literal");
        return false;
      }
      if (C == '\\') {
        if (peek(1) == '\n') {
          advance();
          advance();
          continue;
        }
        if (peek(1) == '\r' && peek(2) == '\n') {
          advance();
          advance();
          advance();
          continue;
        }
        if (peek(1) == '\\') {
          advance();
          advance();
          Val.push_back('\\');
          continue;
        }
        if (peek(1) == '"') {
          advance();
          advance();
          Val.push_back('"');
          continue;
        }
        // Preserve single backslash (e.g. %SYSTEMROOT%\system32\wbem\...) verbatim.
        Val.push_back(advance());
      } else {
        Val.push_back(advance());
      }
    }
    error(StartLine, StartCol, "unterminated include path literal");
    return false;
  }

  bool lexChar(Token &T) {
    unsigned StartLine = Line;
    unsigned StartCol = Col;
    advance(); // '\''
    if (Pos >= Src.size() || Src[Pos] == '\n') {
      error(StartLine, StartCol, "unterminated character literal");
      return false;
    }
    uint32_t CP = 0;
    if (Src[Pos] == '\\') {
      unsigned EL = Line, EC = Col;
      advance();
      if (!readEscape(CP, EL, EC))
        return false;
    } else {
      CP = static_cast<unsigned char>(advance());
    }
    if (Pos >= Src.size() || Src[Pos] != '\'') {
      error(StartLine, StartCol, "unterminated character literal");
      return false;
    }
    advance(); // '\''
    T.Kind = TokKind::Char;
    T.CharVal = static_cast<uint16_t>(CP & 0xFFFFu);
    return true;
  }

  bool lexNumber(Token &T) {
    unsigned StartLine = Line;
    unsigned StartCol = Col;
    size_t Start = Pos;

    // Hex: 0x...
    if (Src[Pos] == '0' && (peek(1) == 'x' || peek(1) == 'X')) {
      advance();
      advance();
      size_t DigitsStart = Pos;
      while (Pos < Src.size() && isHexDigit(Src[Pos]))
        advance();
      if (Pos == DigitsStart) {
        error(StartLine, StartCol, "invalid hexadecimal literal");
        return false;
      }
      StringRef HexStr = Src.slice(DigitsStart, Pos);
      uint64_t UVal = 0;
      if (HexStr.getAsInteger(16, UVal)) {
        error(StartLine, StartCol, "hexadecimal literal out of range");
        return false;
      }
      T.Kind = TokKind::Int;
      T.IntVal = static_cast<int64_t>(UVal);
      T.Text = Src.slice(Start, Pos).str();
      return true;
    }

    // Binary prefix: 0b...
    if (Src[Pos] == '0' && (peek(1) == 'b' || peek(1) == 'B') &&
        (peek(2) == '0' || peek(2) == '1')) {
      advance();
      advance();
      size_t DigitsStart = Pos;
      while (Pos < Src.size() && (Src[Pos] == '0' || Src[Pos] == '1'))
        advance();
      StringRef BinStr = Src.slice(DigitsStart, Pos);
      uint64_t UVal = 0;
      if (BinStr.getAsInteger(2, UVal)) {
        error(StartLine, StartCol, "binary literal out of range");
        return false;
      }
      T.Kind = TokKind::Int;
      T.IntVal = static_cast<int64_t>(UVal);
      T.Text = Src.slice(Start, Pos).str();
      return true;
    }

    bool IsFloat = false;
    while (Pos < Src.size() && isDigit(Src[Pos]))
      advance();

    // CIM MOF trailing binary suffix: e.g. 10110b
    if (Pos > Start && Pos < Src.size() && (Src[Pos] == 'b' || Src[Pos] == 'B') &&
        !isIdentContinue(peek(1))) {
      StringRef Digits = Src.slice(Start, Pos);
      bool AllBin = true;
      for (char D : Digits) {
        if (D != '0' && D != '1') {
          AllBin = false;
          break;
        }
      }
      if (AllBin) {
        advance(); // 'b'/'B'
        uint64_t UVal = 0;
        if (Digits.getAsInteger(2, UVal)) {
          error(StartLine, StartCol, "binary literal out of range");
          return false;
        }
        T.Kind = TokKind::Int;
        T.IntVal = static_cast<int64_t>(UVal);
        T.Text = Src.slice(Start, Pos).str();
        return true;
      }
    }

    if (Pos < Src.size() && Src[Pos] == '.') {
      IsFloat = true;
      advance();
      while (Pos < Src.size() && isDigit(Src[Pos]))
        advance();
    }

    if (Pos < Src.size() && (Src[Pos] == 'e' || Src[Pos] == 'E')) {
      IsFloat = true;
      advance();
      if (Pos < Src.size() && (Src[Pos] == '+' || Src[Pos] == '-'))
        advance();
      size_t ExpStart = Pos;
      while (Pos < Src.size() && isDigit(Src[Pos]))
        advance();
      if (Pos == ExpStart) {
        error(StartLine, StartCol, "invalid floating-point exponent");
        return false;
      }
    }

    StringRef NumStr = Src.slice(Start, Pos);
    if (IsFloat) {
      std::string Tmp = NumStr.str();
      char *EndPtr = nullptr;
      double Val = std::strtod(Tmp.c_str(), &EndPtr);
      if (!EndPtr || EndPtr != Tmp.c_str() + Tmp.size()) {
        error(StartLine, StartCol, "invalid floating-point literal");
        return false;
      }
      T.Kind = TokKind::Real;
      T.RealVal = Val;
      T.Text = std::move(Tmp);
      return true;
    }

    // Octal (leading '0' with more digits) vs decimal.
    uint64_t UVal = 0;
    if (NumStr.size() > 1 && NumStr[0] == '0') {
      if (NumStr.getAsInteger(8, UVal)) {
        error(StartLine, StartCol, "invalid octal literal '" + NumStr + "'");
        return false;
      }
    } else {
      if (NumStr.getAsInteger(10, UVal)) {
        error(StartLine, StartCol, "integer literal out of range");
        return false;
      }
    }
    T.Kind = TokKind::Int;
    T.IntVal = static_cast<int64_t>(UVal);
    T.Text = NumStr.str();
    return true;
  }
};

//===----------------------------------------------------------------------===//
// MOF Parser
//===----------------------------------------------------------------------===//

class MofParser {
public:
  MofParser(StringRef File, const std::vector<Token> &Tokens, MofUnit &Unit,
            ArrayRef<std::string> IncludeDirs, unsigned IncludeDepth = 0)
      : File(File), Tokens(Tokens), Unit(Unit), IncludeDirs(IncludeDirs),
        IncludeDepth(IncludeDepth) {}

  bool parse() {
    while (!at(TokKind::Eof)) {
      if (at(TokKind::Pragma)) {
        if (!parsePragma())
          return false;
        continue;
      }

      std::vector<MofQualifier> Quals;
      if (at(TokKind::LBracket)) {
        if (!parseQualifierList(Quals))
          return false;
      }

      if (atKeyword("qualifier")) {
        if (!Quals.empty()) {
          error(cur(), "qualifiers are not allowed before 'qualifier' declaration");
          return false;
        }
        if (!parseQualifierDecl())
          return false;
      } else if (atKeyword("class")) {
        if (!parseClass(std::move(Quals)))
          return false;
      } else if (atKeyword("instance")) {
        if (!parseInstance(std::move(Quals)))
          return false;
      } else {
        error(cur(), "expected 'class', 'instance', 'qualifier', or '#pragma'");
        return false;
      }
    }
    return true;
  }

private:
  StringRef File;
  const std::vector<Token> &Tokens;
  MofUnit &Unit;
  ArrayRef<std::string> IncludeDirs;
  unsigned IncludeDepth;
  size_t Idx = 0;

  const Token &cur() const {
    return (Idx < Tokens.size()) ? Tokens[Idx] : Tokens.back();
  }

  bool at(TokKind K) const { return cur().Kind == K; }

  bool atKeyword(StringRef KW) const {
    return at(TokKind::Ident) && StringRef(cur().Text).equals_insensitive(KW);
  }

  const Token &consume() {
    const Token &T = cur();
    if (Idx + 1 < Tokens.size())
      ++Idx;
    return T;
  }

  bool expect(TokKind K, StringRef What) {
    if (!at(K)) {
      error(cur(), Twine("expected ") + What);
      return false;
    }
    consume();
    return true;
  }

  void error(const Token &T, const Twine &Msg) {
    reportError(File, T.Line, T.Col, Msg);
  }

  bool parseStringConcat(std::string &Out) {
    if (!at(TokKind::String)) {
      error(cur(), "expected string literal");
      return false;
    }
    Out.clear();
    while (at(TokKind::String))
      Out += consume().Text;
    return true;
  }

  static std::string expandEnvVars(StringRef Input) {
    std::string Out;
    Out.reserve(Input.size());
    size_t I = 0;
    while (I < Input.size()) {
      if (Input[I] == '%') {
        size_t Close = Input.find('%', I + 1);
        if (Close != StringRef::npos && Close > I + 1) {
          StringRef VarName = Input.slice(I + 1, Close);
          if (std::optional<std::string> Val = sys::Process::GetEnv(VarName)) {
            Out += *Val;
            I = Close + 1;
            continue;
          }
        }
      }
      Out.push_back(Input[I++]);
    }
    return Out;
  }

  bool resolveIncludePath(StringRef RawIncPath, std::string &Resolved) const {
    std::string Expanded = expandEnvVars(RawIncPath);
#ifndef _WIN32
    std::replace(Expanded.begin(), Expanded.end(), '\\', '/');
#endif
    StringRef IncPath = Expanded;
    if (sys::path::is_absolute(IncPath)) {
      if (sys::fs::exists(IncPath)) {
        Resolved = IncPath.str();
        return true;
      }
      return false;
    }

    // 1. Relative to current file's directory.
    SmallString<256> Cand(sys::path::parent_path(File));
    if (!Cand.empty()) {
      sys::path::append(Cand, IncPath);
      if (sys::fs::exists(Cand)) {
        Resolved = Cand.str().str();
        return true;
      }
    }

    // 2. Search -I directories in order.
    for (const std::string &Dir : IncludeDirs) {
      SmallString<256> DirCand(Dir);
      sys::path::append(DirCand, IncPath);
      if (sys::fs::exists(DirCand)) {
        Resolved = DirCand.str().str();
        return true;
      }
    }

    // 3. Relative to current working directory.
    if (sys::fs::exists(IncPath)) {
      Resolved = IncPath.str();
      return true;
    }
    return false;
  }

  bool parsePragma() {
    consume(); // #pragma
    if (!at(TokKind::Ident)) {
      error(cur(), "expected pragma directive name");
      return false;
    }
    Token NameTok = consume();
    StringRef Name = NameTok.Text;

    if (Name.equals_insensitive("autorecover")) {
      Unit.HasAutoRecover = true;
      return true;
    }

    if (Name.equals_insensitive("namespace")) {
      if (!expect(TokKind::LParen, "'('"))
        return false;
      std::string NS;
      if (!parseStringConcat(NS))
        return false;
      if (!expect(TokKind::RParen, "')'"))
        return false;
      Unit.CurrentNamespace = std::move(NS);
      Unit.HasExplicitNamespacePragma = true;
      return true;
    }

    if (Name.equals_insensitive("include")) {
      if (!expect(TokKind::LParen, "'('"))
        return false;
      std::string IncFile;
      if (!parseStringConcat(IncFile))
        return false;
      if (!expect(TokKind::RParen, "')'"))
        return false;

      if (IncludeDepth >= 32) {
        error(NameTok, "#pragma include nesting depth exceeded (cycle?)");
        return false;
      }
      std::string Resolved;
      if (!resolveIncludePath(IncFile, Resolved)) {
        error(NameTok, "cannot locate #pragma include file '" + IncFile + "'");
        return false;
      }
      auto BufOrErr = MemoryBuffer::getFile(Resolved);
      if (!BufOrErr) {
        error(NameTok, "cannot open #pragma include file '" + Resolved +
                           "': " + BufOrErr.getError().message());
        return false;
      }
      Expected<std::string> DecodedOrErr =
          decodeSourceToUTF8((*BufOrErr)->getBuffer());
      if (!DecodedOrErr) {
        error(NameTok, "cannot decode #pragma include file '" + Resolved +
                           "': " + toString(DecodedOrErr.takeError()));
        return false;
      }
      MofLexer SubLex(Resolved, *DecodedOrErr);
      std::vector<Token> SubToks;
      if (!SubLex.lexAll(SubToks))
        return false;
      MofParser SubParser(Resolved, SubToks, Unit, IncludeDirs,
                          IncludeDepth + 1);
      return SubParser.parse();
    }

    if (Name.equals_insensitive("classflags")) {
      if (!expect(TokKind::LParen, "'('"))
        return false;
      while (!at(TokKind::RParen) && !at(TokKind::Eof)) {
        if (at(TokKind::String)) {
          std::string Flag;
          if (!parseStringConcat(Flag))
            return false;
          Unit.ClassFlags.push_back(std::move(Flag));
        } else if (at(TokKind::Int)) {
          Unit.ClassFlags.push_back(consume().Text);
        } else {
          error(cur(), "expected string or integer flag in #pragma classflags");
          return false;
        }
        if (at(TokKind::Comma))
          consume();
        else
          break;
      }
      return expect(TokKind::RParen, "')'");
    }

    if (Name.equals_insensitive("deleteclass") ||
        Name.equals_insensitive("deleteinstance")) {
      if (!expect(TokKind::LParen, "'('"))
        return false;
      std::string Target;
      if (!parseStringConcat(Target))
        return false;
      if (at(TokKind::Comma)) {
        consume();
        if (!at(TokKind::Ident)) {
          error(cur(), "expected FAIL or NOFAIL in #pragma " + Name);
          return false;
        }
        consume();
      }
      return expect(TokKind::RParen, "')'");
    }

    if (Name.equals_insensitive("locale") ||
        Name.equals_insensitive("instancelocale")) {
      if (!expect(TokKind::LParen, "'('"))
        return false;
      std::string Loc;
      if (!parseStringConcat(Loc))
        return false;
      if (!expect(TokKind::RParen, "')'"))
        return false;
      if (Name.equals_insensitive("locale"))
        Unit.CurrentLocale = std::move(Loc);
      return true;
    }

    if (Name.equals_insensitive("amendment")) {
      if (!expect(TokKind::LParen, "'('"))
        return false;
      std::string Am;
      if (!parseStringConcat(Am))
        return false;
      if (!expect(TokKind::RParen, "')'"))
        return false;
      Unit.PragmaAmendment = std::move(Am);
      return true;
    }

    // Unknown/other pragma: skip optional parenthesized arguments cleanly.
    if (at(TokKind::LParen)) {
      unsigned Depth = 0;
      do {
        if (at(TokKind::LParen))
          ++Depth;
        else if (at(TokKind::RParen))
          --Depth;
        consume();
      } while (Depth > 0 && !at(TokKind::Eof));
    }
    return true;
  }

  static bool applyFlavorKeyword(StringRef F, uint32_t &Flavor) {
    if (F.equals_insensitive("toinstance")) {
      Flavor |= FLAVOR_TO_INSTANCE;
      return true;
    }
    if (F.equals_insensitive("nottoinstance")) {
      Flavor &= ~FLAVOR_TO_INSTANCE;
      return true;
    }
    if (F.equals_insensitive("tosubclass")) {
      Flavor |= FLAVOR_TO_SUBCLASS;
      return true;
    }
    if (F.equals_insensitive("nottosubclass")) {
      Flavor &= ~FLAVOR_TO_SUBCLASS;
      return true;
    }
    if (F.equals_insensitive("disableoverride")) {
      Flavor |= FLAVOR_DISABLE_OVERRIDE;
      return true;
    }
    if (F.equals_insensitive("enableoverride")) {
      Flavor &= ~FLAVOR_DISABLE_OVERRIDE;
      return true;
    }
    if (F.equals_insensitive("restricted")) {
      Flavor &= ~(FLAVOR_TO_INSTANCE | FLAVOR_TO_SUBCLASS);
      return true;
    }
    if (F.equals_insensitive("amended")) {
      Flavor |= FLAVOR_AMENDED;
      return true;
    }
    if (F.equals_insensitive("notamended")) {
      Flavor &= ~FLAVOR_AMENDED;
      return true;
    }
    if (F.equals_insensitive("translatable")) {
      return true;
    }
    return false;
  }

  bool parseFlavorKeyword(const Token &T, uint32_t &Flavor) {
    if (applyFlavorKeyword(T.Text, Flavor))
      return true;
    error(T, "unknown qualifier flavor '" + T.Text + "'");
    return false;
  }

  bool parseQualifierList(std::vector<MofQualifier> &Out) {
    if (!expect(TokKind::LBracket, "'['"))
      return false;
    while (!at(TokKind::RBracket) && !at(TokKind::Eof)) {
      if (!at(TokKind::Ident)) {
        error(cur(), "expected qualifier name");
        return false;
      }
      Token NameTok = consume();
      MofQualifier Q;
      Q.Name = NameTok.Text;
      Q.Line = NameTok.Line;

      // Inherit default flavor from any prior `qualifier` declaration.
      auto DeclIt = Unit.QualifierDecls.find(StringRef(Q.Name).lower());
      if (DeclIt != Unit.QualifierDecls.end())
        Q.Flavor = DeclIt->second.DefaultFlavor;

      if (at(TokKind::LParen)) {
        consume();
        if (!parseValue(Q.Value))
          return false;
        if (!expect(TokKind::RParen, "')'"))
          return false;
      } else if (at(TokKind::LBrace)) {
        if (!parseArrayValue(Q.Value))
          return false;
      } else {
        Q.Value = MofValue::makeBool(true);
        Q.ImplicitTrue = true;
      }

      if (at(TokKind::Colon)) {
        consume();
        if (!at(TokKind::Ident)) {
          error(cur(), "expected qualifier flavor after ':'");
          return false;
        }
        while (at(TokKind::Ident)) {
          Token FTok = consume();
          if (!parseFlavorKeyword(FTok, Q.Flavor))
            return false;
        }
      }

      Out.push_back(std::move(Q));
      if (at(TokKind::Comma)) {
        consume();
      } else {
        break;
      }
    }
    return expect(TokKind::RBracket, "']'");
  }

  bool parseArrayValue(MofValue &Out) {
    if (!expect(TokKind::LBrace, "'{'"))
      return false;
    std::vector<MofValue> Elems;
    while (!at(TokKind::RBrace) && !at(TokKind::Eof)) {
      MofValue Elem;
      if (!parseValue(Elem))
        return false;
      Elems.push_back(std::move(Elem));
      if (at(TokKind::Comma))
        consume();
      else
        break;
    }
    if (!expect(TokKind::RBrace, "'}'"))
      return false;
    Out = MofValue::makeArray(std::move(Elems));
    return true;
  }

  bool parseValue(MofValue &Out) {
    if (at(TokKind::LBrace))
      return parseArrayValue(Out);

    if (at(TokKind::String)) {
      std::string S;
      if (!parseStringConcat(S))
        return false;
      Out = MofValue::makeString(std::move(S));
      return true;
    }

    if (at(TokKind::Char)) {
      Out = MofValue::makeChar16(consume().CharVal);
      return true;
    }

    if (at(TokKind::Int)) {
      Out = MofValue::makeInt(consume().IntVal);
      return true;
    }

    if (at(TokKind::Real)) {
      Out = MofValue::makeReal(consume().RealVal);
      return true;
    }

    if (at(TokKind::Plus) || at(TokKind::Minus)) {
      bool Neg = at(TokKind::Minus);
      consume();
      if (at(TokKind::Int)) {
        int64_t V = consume().IntVal;
        Out = MofValue::makeInt(Neg ? -V : V);
        return true;
      }
      if (at(TokKind::Real)) {
        double V = consume().RealVal;
        Out = MofValue::makeReal(Neg ? -V : V);
        return true;
      }
      error(cur(), "expected numeric literal after unary sign");
      return false;
    }

    if (at(TokKind::Alias)) {
      Out = MofValue::makeAlias(consume().Text);
      return true;
    }

    if (at(TokKind::Ident)) {
      Token T = consume();
      StringRef Ident = T.Text;
      if (Ident.equals_insensitive("true")) {
        Out = MofValue::makeBool(true);
        return true;
      }
      if (Ident.equals_insensitive("false")) {
        Out = MofValue::makeBool(false);
        return true;
      }
      if (Ident.equals_insensitive("null")) {
        Out = MofValue::makeNull();
        return true;
      }
      error(T, "unexpected identifier '" + T.Text + "' in value expression");
      return false;
    }

    error(cur(), "expected value expression");
    return false;
  }

  bool parseTypeBase(MofType &Type) {
    if (!at(TokKind::Ident)) {
      error(cur(), "expected type name");
      return false;
    }
    Type.BaseName = consume().Text;

    // Handle `object:ClassName` syntax.
    if (StringRef(Type.BaseName).equals_insensitive("object") &&
        at(TokKind::Colon)) {
      consume();
      if (!at(TokKind::Ident)) {
        error(cur(), "expected class name after 'object:'");
        return false;
      }
      Type.BaseName = "object:" + consume().Text;
    }

    // Handle `<ClassName> ref` syntax.
    if (atKeyword("ref")) {
      consume();
      Type.IsRef = true;
    }
    return true;
  }

  bool parseOptionalArraySuffix(MofType &Type) {
    if (!at(TokKind::LBracket))
      return true;
    consume();
    Type.IsArray = true;
    if (!at(TokKind::RBracket)) {
      if (!at(TokKind::Int) || cur().IntVal < 0) {
        error(cur(), "expected non-negative integer array size");
        return false;
      }
      Type.FixedArraySize = static_cast<uint32_t>(consume().IntVal);
    }
    return expect(TokKind::RBracket, "']'");
  }

  bool parseQualifierDecl() {
    consume(); // 'qualifier'
    if (!at(TokKind::Ident)) {
      error(cur(), "expected qualifier name");
      return false;
    }
    MofQualifierDecl Decl;
    Decl.Name = consume().Text;
    if (!expect(TokKind::Colon, "':'"))
      return false;

    // Support WMI shorthand `Qualifier Name : ToSubClass Amended;` (space-
    // separated flavor keywords without an explicit type).
    auto isFlavorStart = [&](const Token &T) {
      if (T.Kind != TokKind::Ident)
        return false;
      uint32_t Dummy = 0;
      return applyFlavorKeyword(T.Text, Dummy);
    };
    if (isFlavorStart(cur())) {
      while (at(TokKind::Ident) && !at(TokKind::Semi) && !at(TokKind::Eof)) {
        Token FTok = consume();
        if (!parseFlavorKeyword(FTok, Decl.DefaultFlavor))
          return false;
        if (at(TokKind::Comma))
          consume();
      }
      if (!expect(TokKind::Semi, "';'"))
        return false;
      Unit.QualifierDecls[StringRef(Decl.Name).lower()] = std::move(Decl);
      return true;
    }

    if (!parseTypeBase(Decl.Type))
      return false;
    if (!parseOptionalArraySuffix(Decl.Type))
      return false;

    if (at(TokKind::Equals)) {
      consume();
      MofValue Val;
      if (!parseValue(Val))
        return false;
      Decl.DefaultValue = std::move(Val);
    }

    while (at(TokKind::Comma)) {
      consume();
      if (!at(TokKind::Ident)) {
        error(cur(), "expected 'Scope' or 'Flavor' in qualifier declaration");
        return false;
      }
      Token ClauseTok = consume();
      if (!expect(TokKind::LParen, "'('"))
        return false;
      StringRef Clause = ClauseTok.Text;
      if (Clause.equals_insensitive("scope")) {
        while (!at(TokKind::RParen) && !at(TokKind::Eof)) {
          if (!at(TokKind::Ident)) {
            error(cur(), "expected scope identifier");
            return false;
          }
          consume();
          if (at(TokKind::Comma))
            consume();
          else
            break;
        }
      } else if (Clause.equals_insensitive("flavor")) {
        while (!at(TokKind::RParen) && !at(TokKind::Eof)) {
          if (!at(TokKind::Ident)) {
            error(cur(), "expected flavor identifier");
            return false;
          }
          Token FTok = consume();
          if (!parseFlavorKeyword(FTok, Decl.DefaultFlavor))
            return false;
          if (at(TokKind::Comma))
            consume();
          else
            break;
        }
      } else {
        error(ClauseTok,
              "unknown qualifier clause '" + ClauseTok.Text + "'");
        return false;
      }
      if (!expect(TokKind::RParen, "')'"))
        return false;
    }

    if (!expect(TokKind::Semi, "';'"))
      return false;
    Unit.QualifierDecls[StringRef(Decl.Name).lower()] = std::move(Decl);
    return true;
  }

  bool parseClass(std::vector<MofQualifier> ClassQuals) {
    Token ClassTok = consume(); // 'class'
    if (!at(TokKind::Ident)) {
      error(cur(), "expected class name");
      return false;
    }

    MofObject Obj;
    Obj.IsInstance = false;
    Obj.Name = consume().Text;
    Obj.Namespace = Unit.CurrentNamespace;
    Obj.Qualifiers = std::move(ClassQuals);
    Obj.Line = ClassTok.Line;
    Obj.SourceFile = File.str();

    if (at(TokKind::Colon)) {
      consume();
      if (!at(TokKind::Ident)) {
        error(cur(), "expected superclass name after ':'");
        return false;
      }
      Obj.SuperClass = consume().Text;
    }

    if (atKeyword("as")) {
      consume();
      if (!at(TokKind::Alias)) {
        error(cur(), "expected $Alias after 'as'");
        return false;
      }
      Obj.Alias = consume().Text;
    }

    if (!expect(TokKind::LBrace, "'{'"))
      return false;

    while (!at(TokKind::RBrace) && !at(TokKind::Eof)) {
      std::vector<MofQualifier> MemberQuals;
      if (at(TokKind::LBracket)) {
        if (!parseQualifierList(MemberQuals))
          return false;
      }

      MofType MemberType;
      if (!parseTypeBase(MemberType))
        return false;

      if (!at(TokKind::Ident)) {
        error(cur(), "expected property or method name");
        return false;
      }
      Token NameTok = consume();

      if (at(TokKind::LParen)) {
        // Method declaration
        MofMethod M;
        M.Name = NameTok.Text;
        M.ReturnType = std::move(MemberType);
        M.Qualifiers = std::move(MemberQuals);
        M.Line = NameTok.Line;

        consume(); // '('
        while (!at(TokKind::RParen) && !at(TokKind::Eof)) {
          MofParam P;
          if (at(TokKind::LBracket)) {
            if (!parseQualifierList(P.Qualifiers))
              return false;
          }
          if (!parseTypeBase(P.Type))
            return false;
          if (!at(TokKind::Ident)) {
            error(cur(), "expected parameter name");
            return false;
          }
          Token PNameTok = consume();
          P.Name = PNameTok.Text;
          P.Line = PNameTok.Line;
          if (!parseOptionalArraySuffix(P.Type))
            return false;
          if (at(TokKind::Equals)) {
            consume();
            MofValue DefVal;
            if (!parseValue(DefVal))
              return false;
            P.DefaultValue = std::move(DefVal);
          }
          M.Params.push_back(std::move(P));
          if (at(TokKind::Comma))
            consume();
          else
            break;
        }
        if (!expect(TokKind::RParen, "')'"))
          return false;
        if (!expect(TokKind::Semi, "';'"))
          return false;
        Obj.Methods.push_back(std::move(M));
      } else {
        // Property declaration
        MofProperty P;
        P.Name = NameTok.Text;
        P.Type = std::move(MemberType);
        P.Qualifiers = std::move(MemberQuals);
        P.Line = NameTok.Line;
        if (!parseOptionalArraySuffix(P.Type))
          return false;
        if (at(TokKind::Equals)) {
          consume();
          MofValue DefVal;
          if (!parseValue(DefVal))
            return false;
          P.DefaultValue = std::move(DefVal);
        }
        if (!expect(TokKind::Semi, "';'"))
          return false;
        Obj.Properties.push_back(std::move(P));
      }
    }

    if (!expect(TokKind::RBrace, "'}'"))
      return false;
    if (!expect(TokKind::Semi, "';' after class definition"))
      return false;

    Unit.Objects.push_back(std::move(Obj));
    return true;
  }

  bool parseInstance(std::vector<MofQualifier> InstQuals) {
    Token InstTok = consume(); // 'instance'
    if (!atKeyword("of")) {
      error(cur(), "expected 'of' after 'instance'");
      return false;
    }
    consume(); // 'of'
    if (!at(TokKind::Ident)) {
      error(cur(), "expected class name after 'instance of'");
      return false;
    }

    MofObject Obj;
    Obj.IsInstance = true;
    Obj.Name = consume().Text;
    Obj.Namespace = Unit.CurrentNamespace;
    Obj.Qualifiers = std::move(InstQuals);
    Obj.Line = InstTok.Line;
    Obj.SourceFile = File.str();

    if (atKeyword("as")) {
      consume();
      if (!at(TokKind::Alias)) {
        error(cur(), "expected $Alias after 'as'");
        return false;
      }
      Obj.Alias = consume().Text;
    }

    if (!expect(TokKind::LBrace, "'{'"))
      return false;

    while (!at(TokKind::RBrace) && !at(TokKind::Eof)) {
      MofProperty P;
      if (at(TokKind::LBracket)) {
        if (!parseQualifierList(P.Qualifiers))
          return false;
      }
      if (!at(TokKind::Ident)) {
        error(cur(), "expected property name in instance");
        return false;
      }
      Token PTok = consume();
      P.Name = PTok.Text;
      P.Line = PTok.Line;
      if (at(TokKind::Equals)) {
        consume();
        MofValue Val;
        if (!parseValue(Val))
          return false;
        P.DefaultValue = std::move(Val);
      }
      if (!expect(TokKind::Semi, "';'"))
        return false;
      Obj.Properties.push_back(std::move(P));
    }

    if (!expect(TokKind::RBrace, "'}'"))
      return false;
    if (!expect(TokKind::Semi, "';' after instance definition"))
      return false;

    Unit.Objects.push_back(std::move(Obj));
    return true;
  }
};

//===----------------------------------------------------------------------===//
// WMI Validation (-WMI)
//===----------------------------------------------------------------------===//

static const MofQualifier *findQualifier(ArrayRef<MofQualifier> Quals,
                                         StringRef Name) {
  for (const MofQualifier &Q : Quals) {
    if (StringRef(Q.Name).equals_insensitive(Name))
      return &Q;
  }
  return nullptr;
}

static bool validateWMI(const MofUnit &Unit) {
  bool OK = true;
  for (const MofObject &Obj : Unit.Objects) {
    if (Obj.IsInstance)
      continue;
    const MofQualifier *WmiQ = findQualifier(Obj.Qualifiers, "WMI");
    if (!WmiQ)
      continue;

    const MofQualifier *GuidQ = findQualifier(Obj.Qualifiers, "guid");
    if (!GuidQ || GuidQ->Value.K != MofValue::Kind::String) {
      reportError(Obj.SourceFile, Obj.Line, 1,
                  "WMI class '" + Obj.Name + "' is missing required guid(...) qualifier");
      OK = false;
    } else if (!WindowsGUID::isValid(GuidQ->Value.StrVal)) {
      reportError(Obj.SourceFile, GuidQ->Line, 1,
                  "WMI class '" + Obj.Name + "' has malformed guid '" +
                      GuidQ->Value.StrVal + "'");
      OK = false;
    }

    std::set<int64_t> SeenDataIds;
    std::set<std::string> PropNamesLower;
    for (const MofProperty &P : Obj.Properties)
      PropNamesLower.insert(StringRef(P.Name).lower());

    for (const MofProperty &P : Obj.Properties) {
      if (const MofQualifier *IdQ = findQualifier(P.Qualifiers, "WmiDataId")) {
        if (IdQ->Value.K != MofValue::Kind::Int || IdQ->Value.IntVal <= 0) {
          reportError(Obj.SourceFile, P.Line, 1,
                      "property '" + P.Name + "' in class '" + Obj.Name +
                          "' has invalid WmiDataId (must be positive integer)");
          OK = false;
        } else if (!SeenDataIds.insert(IdQ->Value.IntVal).second) {
          reportError(Obj.SourceFile, P.Line, 1,
                      "duplicate WmiDataId(" + Twine(IdQ->Value.IntVal) +
                          ") in class '" + Obj.Name + "'");
          OK = false;
        }
      }
      if (const MofQualifier *SizeQ = findQualifier(P.Qualifiers, "WmiSizeIs")) {
        if (SizeQ->Value.K != MofValue::Kind::String ||
            !PropNamesLower.count(StringRef(SizeQ->Value.StrVal).lower())) {
          reportError(Obj.SourceFile, P.Line, 1,
                      "WmiSizeIs references unknown property '" +
                          SizeQ->Value.StrVal + "' in class '" + Obj.Name + "'");
          OK = false;
        }
      }
    }

    std::set<int64_t> SeenMethodIds;
    for (const MofMethod &M : Obj.Methods) {
      if (const MofQualifier *IdQ = findQualifier(M.Qualifiers, "WmiMethodId")) {
        if (IdQ->Value.K != MofValue::Kind::Int || IdQ->Value.IntVal <= 0) {
          reportError(Obj.SourceFile, M.Line, 1,
                      "method '" + M.Name + "' in class '" + Obj.Name +
                          "' has invalid WmiMethodId (must be positive integer)");
          OK = false;
        } else if (!SeenMethodIds.insert(IdQ->Value.IntVal).second) {
          reportError(Obj.SourceFile, M.Line, 1,
                      "duplicate WmiMethodId(" + Twine(IdQ->Value.IntVal) +
                          ") in class '" + Obj.Name + "'");
          OK = false;
        }
      }
    }
  }
  return OK;
}

//===----------------------------------------------------------------------===//
// Binary MOF (.bmf) Emitter (wmimofck.exe-Compatible FOMB + DS\x00\x01)
//===----------------------------------------------------------------------===//

// BMOF / CIM Variant Type (VT) codes verified against real WDK .bmf files.
constexpr uint32_t VT_EMPTY_CODE = 0x0000;
constexpr uint32_t VT_I2_CODE = 0x0002;
constexpr uint32_t VT_I4_CODE = 0x0003;
constexpr uint32_t VT_R4_CODE = 0x0004;
constexpr uint32_t VT_R8_CODE = 0x0005;
constexpr uint32_t VT_BSTR_CODE = 0x0008;
constexpr uint32_t VT_BOOL_CODE = 0x000B;
constexpr uint32_t VT_UNKNOWN_CODE = 0x000D;
constexpr uint32_t VT_I1_CODE = 0x0010;
constexpr uint32_t VT_UI1_CODE = 0x0011;
constexpr uint32_t VT_UI2_CODE = 0x0012;
constexpr uint32_t VT_UI4_CODE = 0x0013;
constexpr uint32_t VT_I8_CODE = 0x0014;
constexpr uint32_t VT_UI8_CODE = 0x0015;
constexpr uint32_t CIM_DATETIME_CODE = 0x0065;
constexpr uint32_t CIM_REFERENCE_CODE = 0x0066;
constexpr uint32_t CIM_CHAR16_CODE = 0x0067;
constexpr uint32_t VT_ARRAY_FLAG = 0x2000;

struct ResolvedCimType {
  uint32_t VT = VT_BSTR_CODE;
  std::string CimTypeName;
};

static ResolvedCimType resolveCimType(const MofType &T) {
  ResolvedCimType R;
  StringRef Base = T.BaseName;
  uint32_t ScalarVT = VT_UNKNOWN_CODE;

  if (T.IsRef) {
    ScalarVT = CIM_REFERENCE_CODE;
    R.CimTypeName = "ref:" + Base.str();
  } else if (Base.equals_insensitive("boolean")) {
    ScalarVT = VT_BOOL_CODE;
    R.CimTypeName = "boolean";
  } else if (Base.equals_insensitive("sint8")) {
    ScalarVT = VT_I1_CODE;
    R.CimTypeName = "sint8";
  } else if (Base.equals_insensitive("uint8")) {
    ScalarVT = VT_UI1_CODE;
    R.CimTypeName = "uint8";
  } else if (Base.equals_insensitive("sint16")) {
    ScalarVT = VT_I2_CODE;
    R.CimTypeName = "sint16";
  } else if (Base.equals_insensitive("uint16")) {
    ScalarVT = VT_UI2_CODE;
    R.CimTypeName = "uint16";
  } else if (Base.equals_insensitive("sint32")) {
    ScalarVT = VT_I4_CODE;
    R.CimTypeName = "sint32";
  } else if (Base.equals_insensitive("uint32")) {
    ScalarVT = VT_UI4_CODE;
    R.CimTypeName = "uint32";
  } else if (Base.equals_insensitive("sint64")) {
    ScalarVT = VT_I8_CODE;
    R.CimTypeName = "sint64";
  } else if (Base.equals_insensitive("uint64")) {
    ScalarVT = VT_UI8_CODE;
    R.CimTypeName = "uint64";
  } else if (Base.equals_insensitive("real32")) {
    ScalarVT = VT_R4_CODE;
    R.CimTypeName = "real32";
  } else if (Base.equals_insensitive("real64")) {
    ScalarVT = VT_R8_CODE;
    R.CimTypeName = "real64";
  } else if (Base.equals_insensitive("string")) {
    ScalarVT = VT_BSTR_CODE;
    R.CimTypeName = "string";
  } else if (Base.equals_insensitive("char16")) {
    ScalarVT = CIM_CHAR16_CODE;
    R.CimTypeName = "char16";
  } else if (Base.equals_insensitive("datetime")) {
    ScalarVT = CIM_DATETIME_CODE;
    R.CimTypeName = "datetime";
  } else if (Base.equals_insensitive("object")) {
    ScalarVT = VT_UNKNOWN_CODE;
    R.CimTypeName = "object";
  } else if (Base.size() > 7 && Base.substr(0, 7).equals_insensitive("object:")) {
    ScalarVT = VT_UNKNOWN_CODE;
    R.CimTypeName = "object:" + Base.substr(7).str();
  } else {
    ScalarVT = VT_UNKNOWN_CODE;
    R.CimTypeName = "object:" + Base.str();
  }

  R.VT = T.IsArray ? (ScalarVT | VT_ARRAY_FLAG) : ScalarVT;
  return R;
}

static MofType inferTypeFromValue(const MofValue &V) {
  MofType T;
  switch (V.K) {
  case MofValue::Kind::Bool:
    T.BaseName = "boolean";
    break;
  case MofValue::Kind::Int:
    T.BaseName = "sint32";
    break;
  case MofValue::Kind::Real:
    T.BaseName = "real64";
    break;
  case MofValue::Kind::Char16:
    T.BaseName = "char16";
    break;
  case MofValue::Kind::Array:
    T.IsArray = true;
    if (!V.ArrayElems.empty())
      T.BaseName = inferTypeFromValue(V.ArrayElems.front()).BaseName;
    else
      T.BaseName = "string";
    break;
  case MofValue::Kind::Null:
  case MofValue::Kind::String:
  case MofValue::Kind::Alias:
    T.BaseName = "string";
    break;
  }
  return T;
}

static uint32_t qualifierValueVT(const MofValue &V) {
  switch (V.K) {
  case MofValue::Kind::Bool:
    return VT_BOOL_CODE;
  case MofValue::Kind::Int:
    return VT_I4_CODE;
  case MofValue::Kind::Real:
    return VT_R8_CODE;
  case MofValue::Kind::Char16:
    return VT_I4_CODE;
  case MofValue::Kind::String:
  case MofValue::Kind::Alias:
    return VT_BSTR_CODE;
  case MofValue::Kind::Array:
    if (V.ArrayElems.empty())
      return VT_ARRAY_FLAG | VT_BSTR_CODE;
    return VT_ARRAY_FLAG | (qualifierValueVT(V.ArrayElems.front()) & 0x1FFFu);
  case MofValue::Kind::Null:
    return VT_BSTR_CODE;
  }
  llvm_unreachable("unhandled MofValue::Kind");
}

class BMOFEmitter {
public:
  explicit BMOFEmitter(const MofUnit &Unit) : Unit(Unit) {}

  std::vector<uint8_t> emitInnerBMOF() {
    Buf.clear();
    Flavors.clear();

    // 20-byte inner FOMB root header.
    appendU32(0x424D4F46u); // "FOMB"
    size_t MainLenPos = Buf.size();
    appendU32(0); // MainLength (patched below)
    appendU32(1); // Version = 1
    appendU32(1); // Flags/Encoding = 1
    appendU32(static_cast<uint32_t>(Unit.Objects.size())); // NumObjects

    for (const MofObject &Obj : Unit.Objects)
      emitObject(Obj, /*IsEmbeddedParams=*/false);

    uint32_t MainLength = static_cast<uint32_t>(Buf.size());
    patchU32(MainLenPos, MainLength);

    // Emit BMOFQUALFLAVOR11 qualifier flavor footer.
    static constexpr char Magic[16] = {'B', 'M', 'O', 'F', 'Q', 'U', 'A', 'L',
                                       'F', 'L', 'A', 'V', 'O', 'R', '1', '1'};
    Buf.insert(Buf.end(), Magic, Magic + 16);
    appendU32(static_cast<uint32_t>(Flavors.size()));
    for (const auto &Entry : Flavors) {
      appendU32(Entry.first);
      appendU32(Entry.second);
    }

    return Buf;
  }

  static std::vector<uint8_t> wrapAndCompressDS001(ArrayRef<uint8_t> Inner) {
    std::vector<uint8_t> Comp = compressDS001Literals(Inner);
    std::vector<uint8_t> Out(16 + Comp.size());

    support::endian::write32le(Out.data() + 0, 0x424D4F46u); // "FOMB"
    support::endian::write32le(Out.data() + 4, 1u); // CompressionType = 1 (DS001 / MRCF)
    support::endian::write32le(Out.data() + 8,
                               static_cast<uint32_t>(Comp.size()));
    support::endian::write32le(Out.data() + 12,
                               static_cast<uint32_t>(Inner.size()));
    if (!Comp.empty())
      std::memcpy(Out.data() + 16, Comp.data(), Comp.size());
    return Out;
  }

private:
  const MofUnit &Unit;
  std::vector<uint8_t> Buf;
  std::vector<std::pair<uint32_t, uint32_t>> Flavors;

  void appendU8(uint8_t V) { Buf.push_back(V); }

  void appendU16(uint16_t V) {
    size_t Off = Buf.size();
    Buf.resize(Off + 2);
    support::endian::write16le(Buf.data() + Off, V);
  }

  void appendU32(uint32_t V) {
    size_t Off = Buf.size();
    Buf.resize(Off + 4);
    support::endian::write32le(Buf.data() + Off, V);
  }

  void patchU32(size_t Offset, uint32_t V) {
    support::endian::write32le(Buf.data() + Offset, V);
  }

  void appendF32(float V) {
    uint32_t Bits = 0;
    std::memcpy(&Bits, &V, sizeof(Bits));
    appendU32(Bits);
  }

  void appendF64(double V) {
    uint64_t Bits = 0;
    std::memcpy(&Bits, &V, sizeof(Bits));
    size_t Off = Buf.size();
    Buf.resize(Off + 8);
    support::endian::write64le(Buf.data() + Off, Bits);
  }

  void appendUTF16String(StringRef S, bool PadTo4) {
    SmallVector<UTF16, 64> W = encodeUTF8ToUTF16(S);
    for (uint16_t C : W)
      appendU16(C);
    if (PadTo4 && ((W.size() * 2) % 4 != 0))
      appendU16(0);
  }

  void emitScalarValue(const MofValue &V, uint32_t VT, bool PadTo4) {
    switch (VT) {
    case VT_BOOL_CODE:
      appendU16(V.BoolVal ? 0xFFFFu : 0x0000u);
      if (PadTo4)
        appendU16(0);
      break;
    case VT_I1_CODE:
    case VT_UI1_CODE:
      appendU8(static_cast<uint8_t>(V.IntVal & 0xFF));
      if (PadTo4) {
        appendU8(0);
        appendU16(0);
      }
      break;
    case VT_I2_CODE:
    case VT_UI2_CODE:
      appendU16(static_cast<uint16_t>(V.IntVal & 0xFFFF));
      if (PadTo4)
        appendU16(0);
      break;
    case CIM_CHAR16_CODE:
      appendU16(V.K == MofValue::Kind::Char16
                    ? V.CharVal
                    : static_cast<uint16_t>(V.IntVal & 0xFFFF));
      if (PadTo4)
        appendU16(0);
      break;
    case VT_I4_CODE:
    case VT_UI4_CODE:
      appendU32(static_cast<uint32_t>(
          V.K == MofValue::Kind::Char16 ? V.CharVal : V.IntVal));
      break;
    case VT_R4_CODE:
      appendF32(static_cast<float>(
          V.K == MofValue::Kind::Int ? static_cast<double>(V.IntVal) : V.RealVal));
      break;
    case VT_R8_CODE:
      appendF64(V.K == MofValue::Kind::Int ? static_cast<double>(V.IntVal)
                                           : V.RealVal);
      break;
    case VT_I8_CODE:
      appendUTF16String(std::to_string(V.IntVal), PadTo4);
      break;
    case VT_UI8_CODE:
      appendUTF16String(std::to_string(static_cast<uint64_t>(V.IntVal)), PadTo4);
      break;
    case VT_BSTR_CODE:
    case CIM_DATETIME_CODE:
    case CIM_REFERENCE_CODE:
    default:
      appendUTF16String(V.StrVal, PadTo4);
      break;
    }
  }

  void emitValue(const MofValue &V, uint32_t VT) {
    if (VT & VT_ARRAY_FLAG) {
      uint32_t ElemVT = VT & 0x1FFFu;
      size_t ArrStart = Buf.size();
      appendU32(0); // TotalArraySize (patched)
      appendU32(1); // NumDims = 1
      appendU32(static_cast<uint32_t>(V.ArrayElems.size())); // ElemCount
      size_t RowSizePos = Buf.size();
      appendU32(0); // RowSize = 4 + payload bytes (patched)
      for (const MofValue &Elem : V.ArrayElems)
        emitScalarValue(Elem, ElemVT, /*PadTo4=*/false);
      uint32_t ArrSize = static_cast<uint32_t>(Buf.size() - ArrStart);
      patchU32(ArrStart, ArrSize);
      patchU32(RowSizePos, ArrSize - 12u);
      return;
    }
    emitScalarValue(V, VT, /*PadTo4=*/true);
  }

  void emitQualifier(const MofQualifier &Q) {
    size_t QualStart = Buf.size();
    if (Q.Flavor != 0)
      Flavors.emplace_back(static_cast<uint32_t>(QualStart), Q.Flavor);

    uint32_t VT = qualifierValueVT(Q.Value);
    bool HasValue = (Q.Value.K != MofValue::Kind::Null);

    appendU32(0); // TotalSize (patched)
    appendU32(VT);
    appendU32(0); // NameOffset relative to QualStart + 16
    size_t ValOffPos = Buf.size();
    appendU32(0xFFFFFFFFu); // ValueOffset (patched if HasValue)

    size_t PayloadBase = Buf.size(); // QualStart + 16
    appendUTF16String(Q.Name, /*PadTo4=*/true);

    if (HasValue) {
      patchU32(ValOffPos, static_cast<uint32_t>(Buf.size() - PayloadBase));
      emitValue(Q.Value, VT);
    }

    patchU32(QualStart, static_cast<uint32_t>(Buf.size() - QualStart));
  }

  void emitQualifierList(ArrayRef<MofQualifier> Quals) {
    size_t ListStart = Buf.size();
    appendU32(0); // TotalSize (patched)
    appendU32(static_cast<uint32_t>(Quals.size()));
    for (const MofQualifier &Q : Quals)
      emitQualifier(Q);
    patchU32(ListStart, static_cast<uint32_t>(Buf.size() - ListStart));
  }

  void emitSystemProperty(StringRef Name, StringRef Value) {
    size_t PropStart = Buf.size();
    appendU32(0); // TotalSize (patched)
    appendU32(VT_BSTR_CODE);
    appendU32(0); // NameOffset
    size_t ValOffPos = Buf.size();
    appendU32(0);          // ValueOffset (patched)
    appendU32(0xFFFFFFFFu); // QualListOffset (none)

    size_t PayloadBase = Buf.size(); // PropStart + 20
    appendUTF16String(Name, /*PadTo4=*/true);
    patchU32(ValOffPos, static_cast<uint32_t>(Buf.size() - PayloadBase));
    appendUTF16String(Value, /*PadTo4=*/true);
    patchU32(PropStart, static_cast<uint32_t>(Buf.size() - PropStart));
  }

  const MofProperty *findDeclaredClassProperty(StringRef ClassName,
                                               StringRef PropName) const {
    for (const MofObject &Obj : Unit.Objects) {
      if (!Obj.IsInstance && StringRef(Obj.Name).equals_insensitive(ClassName)) {
        for (const MofProperty &P : Obj.Properties) {
          if (StringRef(P.Name).equals_insensitive(PropName))
            return &P;
        }
      }
    }
    return nullptr;
  }

  void emitProperty(const MofProperty &P, bool ParentIsInstance,
                    StringRef ParentClassName) {
    MofType EffType = P.Type;
    if (ParentIsInstance && EffType.BaseName.empty()) {
      if (const MofProperty *Decl =
              findDeclaredClassProperty(ParentClassName, P.Name)) {
        EffType = Decl->Type;
      } else if (P.DefaultValue) {
        EffType = inferTypeFromValue(*P.DefaultValue);
      } else {
        EffType.BaseName = "string";
      }
    }

    ResolvedCimType RT = resolveCimType(EffType);

    // Build effective qualifier list: user qualifiers + implicit MAX(N) + CIMTYPE.
    std::vector<MofQualifier> EffQuals = P.Qualifiers;
    if (EffType.FixedArraySize && !findQualifier(EffQuals, "MAX")) {
      MofQualifier MaxQ;
      MaxQ.Name = "MAX";
      MaxQ.Value = MofValue::makeInt(*EffType.FixedArraySize);
      MaxQ.Flavor = 0;
      EffQuals.push_back(std::move(MaxQ));
    }
    if (!findQualifier(EffQuals, "CIMTYPE")) {
      MofQualifier CimQ;
      CimQ.Name = "CIMTYPE";
      CimQ.Value = MofValue::makeString(RT.CimTypeName);
      CimQ.Flavor = FLAVOR_TO_INSTANCE | FLAVOR_TO_SUBCLASS; // 0x03
      EffQuals.push_back(std::move(CimQ));
    }

    bool HasDefault = false;
    if (P.DefaultValue && P.DefaultValue->K != MofValue::Kind::Null) {
      if (!(P.DefaultValue->K == MofValue::Kind::Array &&
            P.DefaultValue->ArrayElems.empty()))
        HasDefault = true;
    }

    size_t PropStart = Buf.size();
    appendU32(0); // TotalSize (patched)
    appendU32(RT.VT);
    appendU32(0); // NameOffset
    size_t ValOffPos = Buf.size();
    appendU32(0xFFFFFFFFu); // ValueOffset
    size_t QualOffPos = Buf.size();
    appendU32(0xFFFFFFFFu); // QualListOffset

    size_t PayloadBase = Buf.size(); // PropStart + 20
    appendUTF16String(P.Name, /*PadTo4=*/true);

    if (HasDefault) {
      patchU32(ValOffPos, static_cast<uint32_t>(Buf.size() - PayloadBase));
      emitValue(*P.DefaultValue, RT.VT);
    }

    if (!EffQuals.empty()) {
      patchU32(QualOffPos, static_cast<uint32_t>(Buf.size() - PayloadBase));
      emitQualifierList(EffQuals);
    }

    patchU32(PropStart, static_cast<uint32_t>(Buf.size() - PropStart));
  }

  void emitMethod(const MofMethod &M) {
    MofObject InParamsObj;
    InParamsObj.IsInstance = true;
    InParamsObj.Name = "__PARAMETERS";

    MofObject OutParamsObj;
    OutParamsObj.IsInstance = true;
    OutParamsObj.Name = "__PARAMETERS";

    for (size_t I = 0; I < M.Params.size(); ++I) {
      const MofParam &P = M.Params[I];
      const MofQualifier *InQ = findQualifier(P.Qualifiers, "in");
      const MofQualifier *OutQ = findQualifier(P.Qualifiers, "out");
      bool IsIn = (InQ && (InQ->Value.K != MofValue::Kind::Bool || InQ->Value.BoolVal));
      bool IsOut = (OutQ && (OutQ->Value.K != MofValue::Kind::Bool || OutQ->Value.BoolVal));
      if (!InQ && !OutQ)
        IsIn = true;

      auto BuildParamProp = [&](bool ForceIn) -> MofProperty {
        MofProperty Prop;
        Prop.Name = P.Name;
        Prop.Type = P.Type;
        Prop.DefaultValue = P.DefaultValue;
        Prop.Qualifiers = P.Qualifiers;

        if (ForceIn && !findQualifier(Prop.Qualifiers, "in")) {
          MofQualifier Q;
          Q.Name = "in";
          Q.Value = MofValue::makeBool(true);
          Prop.Qualifiers.insert(Prop.Qualifiers.begin(), std::move(Q));
        }

        // Ensure ID(paramIndex) with flavor 0x11 (ToInstance | DisableOverride).
        bool FoundID = false;
        for (MofQualifier &Q : Prop.Qualifiers) {
          if (StringRef(Q.Name).equals_insensitive("ID")) {
            Q.Flavor |= (FLAVOR_TO_INSTANCE | FLAVOR_DISABLE_OVERRIDE);
            FoundID = true;
            break;
          }
        }
        if (!FoundID) {
          MofQualifier IdQ;
          IdQ.Name = "ID";
          IdQ.Value = MofValue::makeInt(static_cast<int64_t>(I));
          IdQ.Flavor = FLAVOR_TO_INSTANCE | FLAVOR_DISABLE_OVERRIDE; // 0x11
          Prop.Qualifiers.push_back(std::move(IdQ));
        }
        return Prop;
      };

      if (IsIn)
        InParamsObj.Properties.push_back(BuildParamProp(/*ForceIn=*/!InQ));
      if (IsOut)
        OutParamsObj.Properties.push_back(BuildParamProp(/*ForceIn=*/false));
    }

    // Non-void return type becomes a ReturnValue [out] property in OutParamsObj.
    if (!M.ReturnType.BaseName.empty() &&
        !StringRef(M.ReturnType.BaseName).equals_insensitive("void")) {
      MofProperty RetProp;
      RetProp.Name = "ReturnValue";
      RetProp.Type = M.ReturnType;
      MofQualifier OutQ;
      OutQ.Name = "out";
      OutQ.Value = MofValue::makeBool(true);
      RetProp.Qualifiers.push_back(std::move(OutQ));
      OutParamsObj.Properties.push_back(std::move(RetProp));
    }

    bool HasIn = !InParamsObj.Properties.empty();
    bool HasOut = !OutParamsObj.Properties.empty();
    bool HasParams = HasIn || HasOut;

    size_t MethStart = Buf.size();
    appendU32(0); // TotalSize (patched)
    appendU32(HasParams ? (VT_ARRAY_FLAG | VT_UNKNOWN_CODE) : VT_EMPTY_CODE);
    appendU32(0); // NameOffset
    size_t ValOffPos = Buf.size();
    appendU32(0xFFFFFFFFu); // ValueOffset
    size_t QualOffPos = Buf.size();
    appendU32(0xFFFFFFFFu); // QualListOffset

    size_t PayloadBase = Buf.size(); // MethStart + 20
    appendUTF16String(M.Name, /*PadTo4=*/true);

    if (HasParams) {
      patchU32(ValOffPos, static_cast<uint32_t>(Buf.size() - PayloadBase));
      size_t ArrStart = Buf.size();
      appendU32(0); // TotalArraySize (patched)
      appendU32(1); // NumDims = 1
      appendU32((HasIn ? 1u : 0u) + (HasOut ? 1u : 0u)); // ElemCount
      size_t RowSizePos = Buf.size();
      appendU32(0); // RowSize = ArrSize - 12 (patched)

      if (HasIn)
        emitObject(InParamsObj, /*IsEmbeddedParams=*/true);
      if (HasOut)
        emitObject(OutParamsObj, /*IsEmbeddedParams=*/true);

      uint32_t ArrSize = static_cast<uint32_t>(Buf.size() - ArrStart);
      patchU32(ArrStart, ArrSize);
      patchU32(RowSizePos, ArrSize - 12u);
    }

    if (!M.Qualifiers.empty()) {
      patchU32(QualOffPos, static_cast<uint32_t>(Buf.size() - PayloadBase));
      emitQualifierList(M.Qualifiers);
    }

    patchU32(MethStart, static_cast<uint32_t>(Buf.size() - MethStart));
  }

  void emitObject(const MofObject &Obj, bool IsEmbeddedParams) {
    size_t ObjStart = Buf.size();
    appendU32(0);                                  // TotalSize (patched)
    appendU32(IsEmbeddedParams ? 0xFFFFFFFFu : 0u); // Flags
    size_t QualSizePos = Buf.size();
    appendU32(0); // QualListSize (patched)
    size_t MethOffPos = Buf.size();
    appendU32(0); // MethodListOffset relative to ObjStart + 20 (patched)
    appendU32((IsEmbeddedParams || Obj.IsInstance) ? 1u : 0u); // ObjectType

    size_t BodyStart = Buf.size(); // ObjStart + 20

    // Top-level objects always emit a QualifierList (even if empty: 8 bytes).
    // Embedded __PARAMETERS objects omit it (QualListSize = 0).
    if (!IsEmbeddedParams) {
      size_t QStart = Buf.size();
      emitQualifierList(Obj.Qualifiers);
      patchU32(QualSizePos, static_cast<uint32_t>(Buf.size() - QStart));
    }

    // PropertyList: user properties + system properties.
    uint32_t SysPropCount = 1u; // __CLASS
    if (!IsEmbeddedParams) {
      ++SysPropCount; // __NAMESPACE
      if (!Obj.SuperClass.empty())
        ++SysPropCount; // __SUPERCLASS
    }

    size_t PropListStart = Buf.size();
    appendU32(0); // PropList TotalSize (patched)
    appendU32(static_cast<uint32_t>(Obj.Properties.size()) + SysPropCount);

    for (const MofProperty &P : Obj.Properties)
      emitProperty(P, Obj.IsInstance && !IsEmbeddedParams, Obj.Name);

    emitSystemProperty("__CLASS", IsEmbeddedParams ? "__PARAMETERS" : Obj.Name);
    if (!IsEmbeddedParams) {
      emitSystemProperty("__NAMESPACE",
                         Obj.Namespace.empty() ? "root\\default" : Obj.Namespace);
      if (!Obj.SuperClass.empty())
        emitSystemProperty("__SUPERCLASS", Obj.SuperClass);
    }
    patchU32(PropListStart, static_cast<uint32_t>(Buf.size() - PropListStart));

    // MethodList
    patchU32(MethOffPos, static_cast<uint32_t>(Buf.size() - BodyStart));
    size_t MethListStart = Buf.size();
    appendU32(0); // MethList TotalSize (patched)
    appendU32(static_cast<uint32_t>(Obj.Methods.size()));
    for (const MofMethod &M : Obj.Methods)
      emitMethod(M);
    patchU32(MethListStart, static_cast<uint32_t>(Buf.size() - MethListStart));

    patchU32(ObjStart, static_cast<uint32_t>(Buf.size() - ObjStart));
  }

  static std::vector<uint8_t> compressDS001Literals(ArrayRef<uint8_t> Raw) {
    std::vector<uint8_t> Out;
    Out.reserve(4 + (Raw.size() * 9) / 8 + (Raw.size() / 512 + 2) * 2 + 4);
    Out.push_back('D');
    Out.push_back('S');
    Out.push_back(0x00);
    Out.push_back(0x01);

    uint8_t CurByte = 0;
    unsigned BitPos = 0;
    auto PutBits = [&](uint32_t Val, unsigned NumBits) {
      for (unsigned I = 0; I < NumBits; ++I) {
        if ((Val >> I) & 1u)
          CurByte |= static_cast<uint8_t>(1u << BitPos);
        ++BitPos;
        if (BitPos == 8) {
          Out.push_back(CurByte);
          CurByte = 0;
          BitPos = 0;
        }
      }
    };

    for (size_t I = 0; I < Raw.size(); ++I) {
      uint8_t B = Raw[I];
      if (B < 0x80u) {
        PutBits(0u, 1);
        PutBits(1u, 1);
        PutBits(B, 7);
      } else {
        PutBits(1u, 1);
        PutBits(0u, 1);
        PutBits(B & 0x7Fu, 7);
      }
      // Emit end-of-512-byte-chunk marker required by MS DS001/MRCF decoder.
      if (((I + 1) % 512) == 0 && (I + 1) < Raw.size()) {
        PutBits(1u, 1);
        PutBits(1u, 1);
        PutBits(1u, 1);
        PutBits(0xFFFu, 12);
      }
    }

    // Emit end-of-stream marker.
    PutBits(1u, 1);
    PutBits(1u, 1);
    PutBits(1u, 1);
    PutBits(0xFFFu, 12);

    if (BitPos != 0)
      Out.push_back(CurByte);
    return Out;
  }
};

//===----------------------------------------------------------------------===//
// Amendment Split Emitter (-Amendment:<locale> -MOF:<out> -MFL:<out>)
//===----------------------------------------------------------------------===//

static void writeEscapedMofString(raw_ostream &OS, StringRef S) {
  OS << '"';
  for (char C : S) {
    switch (C) {
    case '\\':
      OS << "\\\\";
      break;
    case '"':
      OS << "\\\"";
      break;
    case '\n':
      OS << "\\n";
      break;
    case '\r':
      OS << "\\r";
      break;
    case '\t':
      OS << "\\t";
      break;
    default:
      OS << C;
      break;
    }
  }
  OS << '"';
}

static void writeMofValue(raw_ostream &OS, const MofValue &V) {
  switch (V.K) {
  case MofValue::Kind::Null:
    OS << "NULL";
    break;
  case MofValue::Kind::Bool:
    OS << (V.BoolVal ? "TRUE" : "FALSE");
    break;
  case MofValue::Kind::Int:
    OS << V.IntVal;
    break;
  case MofValue::Kind::Real:
    OS << format("%g", V.RealVal);
    break;
  case MofValue::Kind::String:
    writeEscapedMofString(OS, V.StrVal);
    break;
  case MofValue::Kind::Char16:
    OS << "'\\x" << format("%04x", V.CharVal) << "'";
    break;
  case MofValue::Kind::Alias:
    OS << '$' << V.StrVal;
    break;
  case MofValue::Kind::Array:
    OS << '{';
    for (size_t I = 0; I < V.ArrayElems.size(); ++I) {
      if (I > 0)
        OS << ", ";
      writeMofValue(OS, V.ArrayElems[I]);
    }
    OS << '}';
    break;
  }
}

static void writeMofQualifiers(raw_ostream &OS, ArrayRef<MofQualifier> Quals,
                               bool EmitFlavors) {
  if (Quals.empty())
    return;
  OS << '[';
  for (size_t I = 0; I < Quals.size(); ++I) {
    if (I > 0)
      OS << ", ";
    const MofQualifier &Q = Quals[I];
    OS << Q.Name;
    if (!Q.ImplicitTrue) {
      if (Q.Value.K == MofValue::Kind::Array) {
        writeMofValue(OS, Q.Value);
      } else {
        OS << '(';
        writeMofValue(OS, Q.Value);
        OS << ')';
      }
    }
    if (EmitFlavors && Q.Flavor != 0) {
      OS << " :";
      if (Q.Flavor & FLAVOR_TO_INSTANCE)
        OS << " ToInstance";
      if (Q.Flavor & FLAVOR_TO_SUBCLASS)
        OS << " ToSubclass";
      if (Q.Flavor & FLAVOR_DISABLE_OVERRIDE)
        OS << " DisableOverride";
      if (Q.Flavor & FLAVOR_AMENDED)
        OS << " Amended";
    }
  }
  OS << ']';
}

static void writeMofType(raw_ostream &OS, const MofType &T) {
  OS << T.BaseName;
  if (T.IsRef)
    OS << " ref";
}

static bool isAmendedQualifier(const MofQualifier &Q) {
  return (Q.Flavor & FLAVOR_AMENDED) != 0;
}

static std::vector<MofQualifier> filterQualifiers(ArrayRef<MofQualifier> Quals,
                                                  bool WantAmended) {
  std::vector<MofQualifier> Out;
  for (const MofQualifier &Q : Quals) {
    if (isAmendedQualifier(Q) == WantAmended)
      Out.push_back(Q);
  }
  return Out;
}

static bool objectHasAmendedQualifiers(const MofObject &Obj) {
  for (const MofQualifier &Q : Obj.Qualifiers)
    if (isAmendedQualifier(Q))
      return true;
  for (const MofProperty &P : Obj.Properties)
    for (const MofQualifier &Q : P.Qualifiers)
      if (isAmendedQualifier(Q))
        return true;
  for (const MofMethod &M : Obj.Methods) {
    for (const MofQualifier &Q : M.Qualifiers)
      if (isAmendedQualifier(Q))
        return true;
    for (const MofParam &P : M.Params)
      for (const MofQualifier &Q : P.Qualifiers)
        if (isAmendedQualifier(Q))
          return true;
  }
  return false;
}

static uint32_t parseLocaleId(StringRef LocaleStr) {
  StringRef S = LocaleStr;
  if (S.size() > 3 && S.substr(0, 3).equals_insensitive("ms_"))
    S = S.drop_front(3);
  if (S.size() > 2 && S.substr(0, 2).equals_insensitive("0x"))
    S = S.drop_front(2);
  uint32_t Id = 0x409;
  if (!S.empty()) {
    uint32_t Parsed = 0;
    if (!S.getAsInteger(16, Parsed))
      Id = Parsed;
  }
  return Id;
}

static std::string normalizeNamespaceForPragma(StringRef NS) {
  if (NS.empty())
    return "\\\\.\\root\\default";
  if (NS.starts_with("\\\\"))
    return NS.str();
  return ("\\\\.\\" + NS).str();
}

static std::string emitLanguageNeutralMOF(const MofUnit &Unit) {
  std::string OutStr;
  raw_string_ostream OS(OutStr);

  if (Unit.HasAutoRecover)
    OS << "#pragma autorecover\n";
  if (!Unit.ClassFlags.empty()) {
    OS << "#pragma classflags(";
    for (size_t I = 0; I < Unit.ClassFlags.size(); ++I) {
      if (I > 0)
        OS << ", ";
      writeEscapedMofString(OS, Unit.ClassFlags[I]);
    }
    OS << ")\n";
  }

  std::string LastNS;
  for (const MofObject &Obj : Unit.Objects) {
    if (Unit.HasExplicitNamespacePragma && Obj.Namespace != LastNS &&
        !Obj.Namespace.empty()) {
      OS << "#pragma namespace(";
      writeEscapedMofString(OS, Obj.Namespace);
      OS << ")\n";
      LastNS = Obj.Namespace;
    }

    OS << '\n';
    auto BaseQuals = filterQualifiers(Obj.Qualifiers, /*WantAmended=*/false);
    if (!BaseQuals.empty()) {
      writeMofQualifiers(OS, BaseQuals, /*EmitFlavors=*/true);
      OS << '\n';
    }

    if (Obj.IsInstance) {
      OS << "instance of " << Obj.Name;
      if (!Obj.Alias.empty())
        OS << " as $" << Obj.Alias;
      OS << "\n{\n";
      for (const MofProperty &P : Obj.Properties) {
        OS << "  ";
        auto PQuals = filterQualifiers(P.Qualifiers, /*WantAmended=*/false);
        if (!PQuals.empty()) {
          writeMofQualifiers(OS, PQuals, /*EmitFlavors=*/true);
          OS << ' ';
        }
        OS << P.Name << " = ";
        if (P.DefaultValue)
          writeMofValue(OS, *P.DefaultValue);
        else
          OS << "NULL";
        OS << ";\n";
      }
      OS << "};\n";
      continue;
    }

    OS << "class " << Obj.Name;
    if (!Obj.SuperClass.empty())
      OS << " : " << Obj.SuperClass;
    if (!Obj.Alias.empty())
      OS << " as $" << Obj.Alias;
    OS << "\n{\n";

    for (const MofProperty &P : Obj.Properties) {
      auto PQuals = filterQualifiers(P.Qualifiers, /*WantAmended=*/false);
      if (P.Type.FixedArraySize && !findQualifier(PQuals, "MAX")) {
        MofQualifier MaxQ;
        MaxQ.Name = "MAX";
        MaxQ.Value = MofValue::makeInt(*P.Type.FixedArraySize);
        PQuals.push_back(std::move(MaxQ));
      }
      OS << "  ";
      if (!PQuals.empty()) {
        writeMofQualifiers(OS, PQuals, /*EmitFlavors=*/true);
        OS << ' ';
      }
      writeMofType(OS, P.Type);
      OS << ' ' << P.Name;
      if (P.Type.IsArray)
        OS << "[]";
      if (P.DefaultValue) {
        OS << " = ";
        writeMofValue(OS, *P.DefaultValue);
      }
      OS << ";\n";
    }

    for (const MofMethod &M : Obj.Methods) {
      auto MQuals = filterQualifiers(M.Qualifiers, /*WantAmended=*/false);
      OS << "  ";
      if (!MQuals.empty()) {
        writeMofQualifiers(OS, MQuals, /*EmitFlavors=*/true);
        OS << ' ';
      }
      writeMofType(OS, M.ReturnType);
      OS << ' ' << M.Name << '(';
      for (size_t I = 0; I < M.Params.size(); ++I) {
        if (I > 0)
          OS << ", ";
        const MofParam &P = M.Params[I];
        auto PQuals = filterQualifiers(P.Qualifiers, /*WantAmended=*/false);
        if (P.Type.FixedArraySize && !findQualifier(PQuals, "MAX")) {
          MofQualifier MaxQ;
          MaxQ.Name = "MAX";
          MaxQ.Value = MofValue::makeInt(*P.Type.FixedArraySize);
          PQuals.push_back(std::move(MaxQ));
        }
        if (!PQuals.empty()) {
          writeMofQualifiers(OS, PQuals, /*EmitFlavors=*/true);
          OS << ' ';
        }
        writeMofType(OS, P.Type);
        OS << ' ' << P.Name;
        if (P.Type.IsArray)
          OS << "[]";
      }
      OS << ");\n";
    }

    OS << "};\n";
  }

  OS.flush();
  return OutStr;
}

static std::string emitAmendedMFL(const MofUnit &Unit, StringRef AmendmentLocale) {
  std::string OutStr;
  raw_string_ostream OS(OutStr);

  if (Unit.HasAutoRecover)
    OS << "#pragma autorecover\n";

  bool AnyAmended = false;
  for (const MofObject &Obj : Unit.Objects) {
    if (!Obj.IsInstance && objectHasAmendedQualifiers(Obj)) {
      AnyAmended = true;
      break;
    }
  }
  if (!AnyAmended) {
    OS.flush();
    return OutStr;
  }

  uint32_t LocaleId = parseLocaleId(AmendmentLocale);
  std::string SubNs =
      AmendmentLocale.empty() ? "ms_409" : AmendmentLocale.str();

  std::string LastNS;
  for (const MofObject &Obj : Unit.Objects) {
    if (Obj.IsInstance || !objectHasAmendedQualifiers(Obj))
      continue;

    std::string BaseNS = normalizeNamespaceForPragma(Obj.Namespace);
    if (BaseNS != LastNS) {
      OS << "#pragma namespace(";
      writeEscapedMofString(OS, BaseNS);
      OS << ")\n";
      OS << "instance of __namespace{ name=";
      writeEscapedMofString(OS, SubNs);
      OS << ";};\n";
      OS << "#pragma namespace(";
      writeEscapedMofString(OS, BaseNS + "\\" + SubNs);
      OS << ")\n";
      LastNS = BaseNS;
    }

    OS << '\n';
    auto AmendedClassQuals =
        filterQualifiers(Obj.Qualifiers, /*WantAmended=*/true);

    // Emit class qualifiers with AMENDMENT and hex LOCALE(0x...).
    OS << "[AMENDMENT, LOCALE(0x" << format("%x", LocaleId) << ")";
    for (const MofQualifier &Q : AmendedClassQuals) {
      OS << ", " << Q.Name;
      if (!Q.ImplicitTrue) {
        if (Q.Value.K == MofValue::Kind::Array) {
          writeMofValue(OS, Q.Value);
        } else {
          OS << '(';
          writeMofValue(OS, Q.Value);
          OS << ')';
        }
      }
      if (Q.Flavor != 0) {
        OS << " :";
        if (Q.Flavor & FLAVOR_TO_INSTANCE)
          OS << " ToInstance";
        if (Q.Flavor & FLAVOR_TO_SUBCLASS)
          OS << " ToSubclass";
        if (Q.Flavor & FLAVOR_DISABLE_OVERRIDE)
          OS << " DisableOverride";
        if (Q.Flavor & FLAVOR_AMENDED)
          OS << " Amended";
      }
    }
    OS << "]\n";

    OS << "class " << Obj.Name;
    if (!Obj.SuperClass.empty())
      OS << " : " << Obj.SuperClass;
    OS << "\n{\n";

    for (const MofProperty &P : Obj.Properties) {
      auto AQuals = filterQualifiers(P.Qualifiers, /*WantAmended=*/true);
      if (AQuals.empty())
        continue;
      OS << "  ";
      writeMofQualifiers(OS, AQuals, /*EmitFlavors=*/true);
      OS << ' ';
      writeMofType(OS, P.Type);
      OS << ' ' << P.Name;
      if (P.Type.IsArray)
        OS << "[]";
      OS << ";\n";
    }

    for (const MofMethod &M : Obj.Methods) {
      auto AQuals = filterQualifiers(M.Qualifiers, /*WantAmended=*/true);
      bool AnyParamAmended = false;
      for (const MofParam &P : M.Params) {
        if (!filterQualifiers(P.Qualifiers, /*WantAmended=*/true).empty()) {
          AnyParamAmended = true;
          break;
        }
      }
      if (AQuals.empty() && !AnyParamAmended)
        continue;

      OS << "  ";
      if (!AQuals.empty()) {
        writeMofQualifiers(OS, AQuals, /*EmitFlavors=*/true);
        OS << ' ';
      }
      writeMofType(OS, M.ReturnType);
      OS << ' ' << M.Name << '(';
      for (size_t I = 0; I < M.Params.size(); ++I) {
        if (I > 0)
          OS << ", ";
        const MofParam &P = M.Params[I];
        auto PAQuals = filterQualifiers(P.Qualifiers, /*WantAmended=*/true);
        if (!PAQuals.empty()) {
          writeMofQualifiers(OS, PAQuals, /*EmitFlavors=*/true);
          OS << ' ';
        }
        writeMofType(OS, P.Type);
        OS << ' ' << P.Name;
        if (P.Type.IsArray)
          OS << "[]";
      }
      OS << ");\n";
    }

    OS << "};\n";
  }

  OS.flush();
  return OutStr;
}

//===----------------------------------------------------------------------===//
// File Output Helper
//===----------------------------------------------------------------------===//

static void writeOutputBytes(StringRef Path, ArrayRef<uint8_t> Bytes) {
  StringRef Parent = sys::path::parent_path(Path);
  if (!Parent.empty()) {
    if (std::error_code EC = sys::fs::create_directories(Parent))
      reportFatal("cannot create directory '" + Parent + "': " + EC.message());
  }
  std::error_code EC;
  raw_fd_ostream OS(Path, EC, sys::fs::OF_None);
  if (EC)
    reportFatal(Path + ": " + EC.message());
  OS.write(reinterpret_cast<const char *>(Bytes.data()), Bytes.size());
  OS.flush();
  if (OS.has_error()) {
    std::error_code WEC = OS.error();
    OS.clear_error();
    reportFatal(Path + ": " + WEC.message());
  }
}

static void writeOutputText(StringRef Path, StringRef Text) {
  writeOutputBytes(Path, arrayRefFromStringRef(Text));
}

//===----------------------------------------------------------------------===//
// PE MOFDATA Resource Extraction (-ER:<ResourceName>) + DS001/MRCF Decompressor
//===----------------------------------------------------------------------===//

static bool decompressDS001(ArrayRef<uint8_t> Comp, uint32_t ExpectedSize,
                            std::vector<uint8_t> &Out, std::string &ErrMsg) {
  if (Comp.size() < 4 || Comp[0] != 'D' || Comp[1] != 'S' || Comp[2] != 0x00 ||
      Comp[3] != 0x01) {
    ErrMsg = "invalid DS001/MRCF compression header (expected 'DS\\x00\\x01')";
    return false;
  }
  if (ExpectedSize > 64u * 1024u * 1024u) {
    ErrMsg = "uncompressed BMOF size exceeds safety limit";
    return false;
  }

  size_t Pos = 4;
  uint64_t BitBuf = 0;
  unsigned BitCnt = 0;
  auto GetBits = [&](unsigned N, uint32_t &Val) -> bool {
    while (BitCnt < N) {
      if (Pos >= Comp.size()) {
        ErrMsg = "unexpected end of DS001/MRCF compressed bitstream";
        return false;
      }
      BitBuf |= static_cast<uint64_t>(Comp[Pos++]) << BitCnt;
      BitCnt += 8;
    }
    Val = static_cast<uint32_t>(BitBuf & ((1ULL << N) - 1ULL));
    BitBuf >>= N;
    BitCnt -= N;
    return true;
  };

  Out.clear();
  Out.reserve(
      std::min<size_t>(ExpectedSize, std::max<size_t>(Comp.size() * 4, 4096)));

  while (true) {
    uint32_t B0 = 0, B1 = 0;
    if (!GetBits(1, B0) || !GetBits(1, B1))
      return false;

    if (B0 == 0 && B1 == 1) {
      uint32_t Lit = 0;
      if (!GetBits(7, Lit))
        return false;
      if (Out.size() >= ExpectedSize) {
        ErrMsg = "DS001/MRCF stream exceeded declared uncompressed size";
        return false;
      }
      Out.push_back(static_cast<uint8_t>(Lit));
      continue;
    }
    if (B0 == 1 && B1 == 0) {
      uint32_t Lit = 0;
      if (!GetBits(7, Lit))
        return false;
      if (Out.size() >= ExpectedSize) {
        ErrMsg = "DS001/MRCF stream exceeded declared uncompressed size";
        return false;
      }
      Out.push_back(static_cast<uint8_t>(0x80u | Lit));
      continue;
    }

    uint32_t Offset = 0;
    if (B0 == 0 && B1 == 0) {
      if (!GetBits(6, Offset))
        return false;
    } else {
      uint32_t B2 = 0;
      if (!GetBits(1, B2))
        return false;
      if (B2 == 0) {
        uint32_t Raw = 0;
        if (!GetBits(8, Raw))
          return false;
        Offset = Raw + 64u;
      } else {
        uint32_t Raw = 0;
        if (!GetBits(12, Raw))
          return false;
        if (Raw == 0xFFFu) {
          if (Out.size() >= ExpectedSize)
            break;
          continue;
        }
        Offset = Raw + 320u;
      }
    }

    unsigned K = 0;
    while (true) {
      uint32_t Bit = 0;
      if (!GetBits(1, Bit))
        return false;
      if (Bit == 1)
        break;
      ++K;
      if (K > 16) {
        ErrMsg = "invalid DS001/MRCF match length encoding";
        return false;
      }
    }

    uint32_t Length = 2;
    if (K > 0) {
      uint32_t Rem = 0;
      if (!GetBits(K, Rem))
        return false;
      Length = 1u + (1u << K) + Rem;
    }

    if (Offset == 0 || Offset > Out.size()) {
      ErrMsg = "DS001/MRCF match offset out of range";
      return false;
    }
    if (Out.size() + Length > ExpectedSize) {
      ErrMsg = "DS001/MRCF match exceeded declared uncompressed size";
      return false;
    }
    for (uint32_t I = 0; I < Length; ++I)
      Out.push_back(Out[Out.size() - Offset]);
  }

  if (Out.size() != ExpectedSize) {
    ErrMsg = "DS001/MRCF decompressed size mismatch";
    return false;
  }
  return true;
}

static bool validateInnerBMOF(ArrayRef<uint8_t> Inner, std::string &ErrMsg) {
  if (Inner.size() < 20) {
    ErrMsg = "inner BMOF payload is truncated (< 20 bytes)";
    return false;
  }
  uint32_t Magic = support::endian::read32le(Inner.data());
  if (Magic != 0x424D4F46u) {
    ErrMsg = "inner BMOF header missing 'FOMB' signature";
    return false;
  }
  uint32_t MainLen = support::endian::read32le(Inner.data() + 4);
  uint32_t Version = support::endian::read32le(Inner.data() + 8);
  if (MainLen < 20 || MainLen > Inner.size()) {
    ErrMsg = "inner BMOF MainLength out of bounds";
    return false;
  }
  if (Version != 1) {
    ErrMsg = "unsupported inner BMOF version";
    return false;
  }
  return true;
}

static bool extractAndValidatePEResource(StringRef InputPath,
                                         StringRef ResourceName,
                                         StringRef LocaleStr,
                                         StringRef BinaryOutPath,
                                         bool CheckOnly) {
  auto BufOrErr = MemoryBuffer::getFile(InputPath, /*IsText=*/false);
  if (!BufOrErr) {
    reportError(InputPath, 0, 0,
                "cannot open PE image: " + BufOrErr.getError().message());
    return false;
  }

  Expected<std::unique_ptr<object::COFFObjectFile>> ObjOrErr =
      object::ObjectFile::createCOFFObjectFile((*BufOrErr)->getMemBufferRef());
  if (!ObjOrErr) {
    reportError(InputPath, 0, 0,
                "not a valid PE/COFF image: " + toString(ObjOrErr.takeError()));
    return false;
  }
  object::COFFObjectFile *COFFObj = ObjOrErr->get();
  if (COFFObj->isRelocatableObject() || !COFFObj->getDOSHeader()) {
    reportError(InputPath, 0, 0,
                "input file is not a PE executable/driver image");
    return false;
  }

  object::ResourceSectionRef RSF;
  if (Error E = RSF.load(COFFObj)) {
    reportError(InputPath, 0, 0,
                "failed to load PE resource section: " +
                    toString(std::move(E)));
    return false;
  }

  auto BaseTableOrErr = RSF.getBaseTable();
  if (!BaseTableOrErr) {
    reportError(InputPath, 0, 0,
                "failed to read PE resource directory: " +
                    toString(BaseTableOrErr.takeError()));
    return false;
  }

  auto readEntryNameUTF8 =
      [&](const object::coff_resource_dir_entry &E) -> std::optional<std::string> {
    Expected<ArrayRef<UTF16>> NameOrErr = RSF.getEntryNameString(E);
    if (!NameOrErr) {
      consumeError(NameOrErr.takeError());
      return std::nullopt;
    }
    std::string UTF8;
    if (sys::IsBigEndianHost) {
      SmallVector<UTF16, 32> Swapped;
      Swapped.reserve(NameOrErr->size() + 1);
      Swapped.push_back(UNI_UTF16_BYTE_ORDER_MARK_SWAPPED);
      Swapped.append(NameOrErr->begin(), NameOrErr->end());
      if (!convertUTF16ToUTF8String(Swapped, UTF8))
        return std::nullopt;
    } else {
      if (!convertUTF16ToUTF8String(*NameOrErr, UTF8))
        return std::nullopt;
    }
    return UTF8;
  };

  // Level 1: Find "MOFDATA" resource type.
  const object::coff_resource_dir_table &BaseTable = *BaseTableOrErr;
  const object::coff_resource_dir_entry *MofDataTypeEntry = nullptr;
  for (uint32_t I = 0; I < BaseTable.NumberOfNameEntries; ++I) {
    auto EntryOrErr = RSF.getTableEntry(BaseTable, I);
    if (!EntryOrErr) {
      consumeError(EntryOrErr.takeError());
      continue;
    }
    if (auto Name = readEntryNameUTF8(*EntryOrErr)) {
      if (StringRef(*Name).equals_insensitive("MOFDATA")) {
        MofDataTypeEntry = &*EntryOrErr;
        break;
      }
    }
  }
  if (!MofDataTypeEntry) {
    reportError(InputPath, 0, 0,
                "PE image does not contain a 'MOFDATA' resource type");
    return false;
  }

  auto NameTableOrErr = RSF.getEntrySubDir(*MofDataTypeEntry);
  if (!NameTableOrErr) {
    reportError(InputPath, 0, 0,
                "corrupt 'MOFDATA' resource directory: " +
                    toString(NameTableOrErr.takeError()));
    return false;
  }

  // Level 2: Find <ResourceName> (string match case-insensitive, or numeric ID).
  const object::coff_resource_dir_table &NameTable = *NameTableOrErr;
  const object::coff_resource_dir_entry *TargetNameEntry = nullptr;
  uint32_t TotalNameEntries =
      NameTable.NumberOfNameEntries + NameTable.NumberOfIDEntries;

  std::optional<uint32_t> TargetNumericId;
  {
    StringRef IdStr = ResourceName;
    IdStr.consume_front("#");
    uint32_t ParsedId = 0;
    if (!IdStr.empty() && !IdStr.getAsInteger(0, ParsedId))
      TargetNumericId = ParsedId;
  }

  for (uint32_t I = 0; I < TotalNameEntries; ++I) {
    auto EntryOrErr = RSF.getTableEntry(NameTable, I);
    if (!EntryOrErr) {
      consumeError(EntryOrErr.takeError());
      continue;
    }
    if (I < NameTable.NumberOfNameEntries) {
      if (auto Name = readEntryNameUTF8(*EntryOrErr)) {
        if (StringRef(*Name).equals_insensitive(ResourceName)) {
          TargetNameEntry = &*EntryOrErr;
          break;
        }
      }
    } else if (TargetNumericId && EntryOrErr->Identifier.ID == *TargetNumericId) {
      TargetNameEntry = &*EntryOrErr;
      break;
    }
  }
  if (!TargetNameEntry) {
    reportError(InputPath, 0, 0,
                "MOFDATA resource '" + ResourceName + "' not found");
    return false;
  }

  auto LangTableOrErr = RSF.getEntrySubDir(*TargetNameEntry);
  if (!LangTableOrErr) {
    reportError(InputPath, 0, 0,
                "corrupt language directory for MOFDATA resource '" +
                    ResourceName + "': " + toString(LangTableOrErr.takeError()));
    return false;
  }

  // Level 3: Select preferred locale (-L:<Locale>), fallback to 0x409, then first.
  const object::coff_resource_dir_table &LangTable = *LangTableOrErr;
  uint32_t TotalLangEntries =
      LangTable.NumberOfNameEntries + LangTable.NumberOfIDEntries;
  if (TotalLangEntries == 0) {
    reportError(InputPath, 0, 0,
                "MOFDATA resource '" + ResourceName + "' has no language entries");
    return false;
  }

  std::optional<uint32_t> WantHexLocale;
  std::optional<uint32_t> WantDecLocale;
  if (!LocaleStr.empty()) {
    WantHexLocale = parseLocaleId(LocaleStr);
    uint32_t DecVal = 0;
    if (!LocaleStr.getAsInteger(10, DecVal))
      WantDecLocale = DecVal;
  }

  const object::coff_resource_dir_entry *ChosenLang = nullptr;
  const object::coff_resource_dir_entry *EnglishLang = nullptr;
  const object::coff_resource_dir_entry *FirstLang = nullptr;
  for (uint32_t I = 0; I < TotalLangEntries; ++I) {
    auto EntryOrErr = RSF.getTableEntry(LangTable, I);
    if (!EntryOrErr) {
      consumeError(EntryOrErr.takeError());
      continue;
    }
    if (!FirstLang)
      FirstLang = &*EntryOrErr;
    uint32_t LangId = EntryOrErr->Identifier.ID;
    if (LangId == 0x0409u)
      EnglishLang = &*EntryOrErr;
    if ((WantHexLocale && LangId == *WantHexLocale) ||
        (WantDecLocale && LangId == *WantDecLocale)) {
      ChosenLang = &*EntryOrErr;
      break;
    }
  }
  if (!ChosenLang)
    ChosenLang = EnglishLang ? EnglishLang : FirstLang;
  if (!ChosenLang) {
    reportError(InputPath, 0, 0,
                "failed to select language entry for MOFDATA resource '" +
                    ResourceName + "'");
    return false;
  }

  auto DataEntryOrErr = RSF.getEntryData(*ChosenLang);
  if (!DataEntryOrErr) {
    reportError(InputPath, 0, 0,
                "failed to read MOFDATA resource data entry: " +
                    toString(DataEntryOrErr.takeError()));
    return false;
  }
  auto ContentsOrErr = RSF.getContents(*DataEntryOrErr);
  if (!ContentsOrErr) {
    reportError(InputPath, 0, 0,
                "failed to read MOFDATA resource payload: " +
                    toString(ContentsOrErr.takeError()));
    return false;
  }

  ArrayRef<uint8_t> Payload = arrayRefFromStringRef(*ContentsOrErr);
  if (Payload.size() < 16 ||
      support::endian::read32le(Payload.data()) != 0x424D4F46u) {
    reportError(InputPath, 0, 0,
                "MOFDATA resource '" + ResourceName +
                    "' does not contain a valid 'FOMB' binary MOF payload");
    return false;
  }

  uint32_t CompType = support::endian::read32le(Payload.data() + 4);
  std::string ErrMsg;
  if (CompType == 1u) {
    uint32_t CompSize = support::endian::read32le(Payload.data() + 8);
    uint32_t UncompSize = support::endian::read32le(Payload.data() + 12);
    if (CompSize > Payload.size() - 16) {
      reportError(InputPath, 0, 0,
                  "MOFDATA resource '" + ResourceName +
                      "' compressed size exceeds resource bounds");
      return false;
    }
    std::vector<uint8_t> Inner;
    if (!decompressDS001(Payload.slice(16, CompSize), UncompSize, Inner,
                         ErrMsg)) {
      reportError(InputPath, 0, 0,
                  "failed to decompress MOFDATA resource '" + ResourceName +
                      "': " + ErrMsg);
      return false;
    }
    if (!validateInnerBMOF(Inner, ErrMsg)) {
      reportError(InputPath, 0, 0,
                  "invalid decompressed BMOF in resource '" + ResourceName +
                      "': " + ErrMsg);
      return false;
    }
  } else if (CompType == 0u && Payload.size() >= 36 &&
             support::endian::read32le(Payload.data() + 16) == 0x424D4F46u) {
    if (!validateInnerBMOF(Payload.drop_front(16), ErrMsg)) {
      reportError(InputPath, 0, 0,
                  "invalid uncompressed BMOF in resource '" + ResourceName +
                      "': " + ErrMsg);
      return false;
    }
  } else {
    if (!validateInnerBMOF(Payload, ErrMsg)) {
      reportError(InputPath, 0, 0,
                  "unsupported or invalid FOMB payload in resource '" +
                      ResourceName + "': " + ErrMsg);
      return false;
    }
  }

  if (!CheckOnly && !BinaryOutPath.empty())
    writeOutputBytes(BinaryOutPath, Payload);

  return true;
}

} // namespace

//===----------------------------------------------------------------------===//
// Driver Entry Point
//===----------------------------------------------------------------------===//

int llvm_mofcomp_main(int Argc, char **Argv, const ToolContext &TC) {
  (void)TC;

  BumpPtrAllocator Alloc;
  StringSaver Saver(Alloc);
  SmallVector<const char *, 64> ExpandedArgs;
  for (int I = 1; I < Argc; ++I)
    ExpandedArgs.push_back(Argv[I]);
  if (!cl::ExpandResponseFiles(Saver, cl::TokenizeWindowsCommandLine,
                               ExpandedArgs))
    reportFatal("failed to expand response file");

  MofcompOptTable Table;
  unsigned MissingArgIndex = 0, MissingArgCount = 0;
  InputArgList Args =
      Table.ParseArgs(ExpandedArgs, MissingArgIndex, MissingArgCount);

  if (MissingArgCount)
    reportFatal("missing argument to '" +
                StringRef(Args.getArgString(MissingArgIndex)) + "'");

  if (Args.hasArg(OPT_help)) {
    Table.printHelp(outs(), "llvm-mofcomp [options] <input.mof>",
                    "Windows WMI Managed Object Format (MOF) Compiler");
    return 0;
  }

  if (Arg *A = Args.getLastArg(OPT_UNKNOWN))
    reportFatal("unknown argument '" + A->getAsString(Args) + "'");

  std::vector<std::string> InputFiles;
  for (const Arg *A : Args.filtered(OPT_INPUT))
    InputFiles.push_back(A->getValue());

  if (InputFiles.empty())
    reportFatal("no input .mof file specified");
  if (InputFiles.size() > 1)
    reportFatal("only one input .mof file may be specified");

  std::string BinaryOutPath;
  if (const Arg *A = Args.getLastArg(OPT_binary_out_colon, OPT_binary_out))
    BinaryOutPath = A->getValue();

  bool CheckOnly = Args.hasArg(OPT_check);
  bool WmiMode = Args.hasArg(OPT_wmi);

  std::string AmendmentLocale;
  if (const Arg *A = Args.getLastArg(OPT_amendment_colon, OPT_amendment))
    AmendmentLocale = A->getValue();

  std::string MofOutPath;
  if (const Arg *A = Args.getLastArg(OPT_mof_out_colon, OPT_mof_out))
    MofOutPath = A->getValue();

  std::string MflOutPath;
  if (const Arg *A = Args.getLastArg(OPT_mfl_out_colon, OPT_mfl_out))
    MflOutPath = A->getValue();

  std::string DefaultNamespace = "root\\default";
  if (const Arg *A = Args.getLastArg(OPT_namespace_colon, OPT_namespace_sep))
    DefaultNamespace = A->getValue();

  std::vector<std::string> IncludeDirs;
  for (const Arg *A : Args.filtered(OPT_include_colon, OPT_include_sep))
    IncludeDirs.push_back(A->getValue());

  if (const Arg *A = Args.getLastArg(OPT_class_mode_colon)) {
    StringRef Mode = A->getValue();
    if (!Mode.equals_insensitive("createonly") &&
        !Mode.equals_insensitive("forceupdate") &&
        !Mode.equals_insensitive("safeupdate") &&
        !Mode.equals_insensitive("updateonly"))
      reportFatal("invalid -class: mode '" + Mode + "'");
  }
  if (const Arg *A = Args.getLastArg(OPT_instance_mode_colon)) {
    StringRef Mode = A->getValue();
    if (!Mode.equals_insensitive("createonly") &&
        !Mode.equals_insensitive("updateonly"))
      reportFatal("invalid -instance: mode '" + Mode + "'");
  }

  StringRef InputPath = InputFiles.front();

  // Extract & validate binary MOF from a PE resource (-ER:<ResourceName>).
  if (const Arg *A = Args.getLastArg(OPT_er_colon, OPT_er_sep)) {
    std::string LocaleStr;
    if (const Arg *LA = Args.getLastArg(OPT_locale_colon, OPT_locale_sep))
      LocaleStr = LA->getValue();
    return extractAndValidatePEResource(InputPath, A->getValue(), LocaleStr,
                                        BinaryOutPath, CheckOnly)
               ? 0
               : 1;
  }

  // Read and decode input .mof file (UTF-8 / UTF-16LE / UTF-16BE).
  auto BufOrErr = MemoryBuffer::getFileOrSTDIN(InputPath);
  if (!BufOrErr)
    reportFatal("cannot open input file '" + InputPath +
                "': " + BufOrErr.getError().message());

  Expected<std::string> SourceUTF8OrErr =
      decodeSourceToUTF8((*BufOrErr)->getBuffer());
  if (!SourceUTF8OrErr)
    reportFatal("cannot decode input file '" + InputPath +
                "': " + toString(SourceUTF8OrErr.takeError()));
  std::string SourceUTF8 = std::move(*SourceUTF8OrErr);

  // Lex
  MofLexer Lexer(InputPath, SourceUTF8);
  std::vector<Token> Tokens;
  if (!Lexer.lexAll(Tokens))
    return 1;

  // Parse
  MofUnit Unit;
  Unit.CurrentNamespace = DefaultNamespace;
  if (Args.hasArg(OPT_autorecover))
    Unit.HasAutoRecover = true;
  if (const Arg *A = Args.getLastArg(OPT_locale_colon, OPT_locale_sep))
    Unit.CurrentLocale = A->getValue();

  MofParser Parser(InputPath, Tokens, Unit, IncludeDirs);
  if (!Parser.parse())
    return 1;

  // Optional WDK WMI validation (-WMI).
  if (WmiMode && !validateWMI(Unit))
    return 1;

  if (CheckOnly)
    return 0;

  // Split language-neutral .mof / localized amended .mfl (-Amendment: / -MOF: / -MFL:).
  if (!AmendmentLocale.empty() || !MofOutPath.empty() || !MflOutPath.empty()) {
    std::string EffLocale =
        !AmendmentLocale.empty()
            ? AmendmentLocale
            : (!Unit.PragmaAmendment.empty() ? Unit.PragmaAmendment : "ms_409");
    if (!MofOutPath.empty())
      writeOutputText(MofOutPath, emitLanguageNeutralMOF(Unit));
    if (!MflOutPath.empty())
      writeOutputText(MflOutPath, emitAmendedMFL(Unit, EffLocale));
  }

  // Emit binary MOF (.bmf) if -B:<file> was specified.
  if (!BinaryOutPath.empty()) {
    BMOFEmitter Emitter(Unit);
    std::vector<uint8_t> Inner = Emitter.emitInnerBMOF();
    std::vector<uint8_t> Wrapped = BMOFEmitter::wrapAndCompressDS001(Inner);
    writeOutputBytes(BinaryOutPath, Wrapped);
  }

  return 0;
}
