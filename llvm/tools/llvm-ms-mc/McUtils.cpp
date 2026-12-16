//===-- McUtils.cpp - Shared utilities for llvm-ms-mc ---------------------===//
//
// Part of the LLVM Project, under the Apache License v2.0 with LLVM Exceptions.
// See https://llvm.org/LICENSE.txt for license information.
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
//
//===----------------------------------------------------------------------===//

#include "McUtils.h"

#include "llvm/ADT/SmallVector.h"
#include "llvm/Support/Endian.h"
#include "llvm/Support/FileSystem.h"
#include "llvm/Support/MathExtras.h"
#include "llvm/Support/Path.h"
#include "llvm/Support/WithColor.h"
#include "llvm/Support/raw_ostream.h"

#ifdef _WIN32
#include "llvm/Support/Windows/WindowsSupport.h"
#endif

#include <climits>
#include <cstdlib>

using namespace llvm;
using namespace llvm::msmc;

namespace {

static void append16(std::vector<uint8_t> &Out, uint16_t Val) {
  uint8_t Bytes[2];
  support::endian::write16le(Bytes, Val);
  Out.insert(Out.end(), Bytes, Bytes + sizeof(Bytes));
}

static void append32(std::vector<uint8_t> &Out, uint32_t Val) {
  uint8_t Bytes[4];
  support::endian::write32le(Bytes, Val);
  Out.insert(Out.end(), Bytes, Bytes + sizeof(Bytes));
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

} // namespace

[[noreturn]] void llvm::msmc::reportError(const Twine &Message) {
  WithColor::error(errs(), "llvm-ms-mc") << Message << '\n';
  std::exit(1);
}

void llvm::msmc::reportWarning(const Twine &Message) {
  WithColor::warning(errs(), "llvm-ms-mc") << Message << '\n';
}

UTF16 llvm::msmc::cp1252ToUnicode(uint8_t C) {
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

std::string llvm::msmc::encodeAnsi(StringRef Input, uint32_t CodePage) {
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

std::string llvm::msmc::withCRLF(StringRef Input) {
  std::string Output;
  Output.reserve(Input.size() + Input.count('\n'));
  for (size_t I = 0, E = Input.size(); I < E; ++I) {
    if (Input[I] == '\n' && (I == 0 || Input[I - 1] != '\r'))
      Output.push_back('\r');
    Output.push_back(Input[I]);
  }
  return Output;
}

std::string llvm::msmc::escapeRCString(StringRef Input) {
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

void llvm::msmc::writeBinaryFile(StringRef Path, ArrayRef<uint8_t> Bytes) {
  StringRef Parent = sys::path::parent_path(Path);
  if (!Parent.empty()) {
    if (std::error_code EC = sys::fs::create_directories(Parent))
      reportError("cannot create directory '" + Parent + "': " + EC.message());
  }
  std::error_code EC;
  raw_fd_ostream OS(Path, EC, sys::fs::OF_None);
  if (EC)
    reportError(Path + ": " + EC.message());
  OS.write(reinterpret_cast<const char *>(Bytes.data()), Bytes.size());
  OS.flush();
  if (OS.has_error()) {
    std::error_code WriteEC = OS.error();
    OS.clear_error();
    reportError(Path + ": " + WriteEC.message());
  }
}

void llvm::msmc::writeFile(StringRef Path, StringRef Contents) {
  writeBinaryFile(Path, arrayRefFromStringRef(Contents));
}

void llvm::msmc::writeTextFile(StringRef Path, StringRef Contents,
                               StringRef Encoding) {
  if (Encoding.equals_insensitive("utf-8")) {
    std::string Output;
    Output.reserve(3 + Contents.size());
    Output.append("\xef\xbb\xbf", 3);
    Output.append(Contents.data(), Contents.size());
    writeFile(Path, Output);
    return;
  }
  if (Encoding.equals_insensitive("utf-16")) {
    SmallVector<UTF16, 0> UTF16Text;
    if (!convertUTF8ToUTF16String(Contents, UTF16Text))
      reportError("unable to encode generated text");
    std::vector<uint8_t> Bytes;
    Bytes.reserve(2 + UTF16Text.size() * 2);
    append16(Bytes, UNI_UTF16_BYTE_ORDER_MARK_NATIVE);
    for (UTF16 C : UTF16Text)
      append16(Bytes, C);
    writeBinaryFile(Path, Bytes);
    return;
  }
  if (Encoding.equals_insensitive("ansi")) {
    writeFile(Path, encodeAnsi(Contents));
    return;
  }
  reportError("unsupported output code page '" + Encoding + "'");
}

std::vector<uint8_t>
llvm::msmc::buildMessageResourceTable(ArrayRef<MessageResourceInput> Entries,
                                      MessageOutputFormat Format) {
  struct Block {
    uint32_t LowId;
    uint32_t HighId;
    std::vector<uint8_t> Data;
  };
  std::vector<Block> Blocks;
  for (const MessageResourceInput &Item : Entries) {
    if (Blocks.empty() || Item.Id != Blocks.back().HighId + 1)
      Blocks.push_back({Item.Id, Item.Id, {}});
    else
      Blocks.back().HighId = Item.Id;

    std::vector<uint8_t> EncodedText;
    uint16_t Flags = 0;
    size_t TerminatorSize = 1;
    switch (Format) {
    case MessageOutputFormat::Unicode: {
      Flags = 1;
      TerminatorSize = 2;
      SmallVector<UTF16, 64> UTF16Text;
      if (!convertUTF8ToUTF16String(Item.Text, UTF16Text))
        reportError("unable to encode message text");
      EncodedText.reserve(UTF16Text.size() * 2);
      for (UTF16 C : UTF16Text)
        append16(EncodedText, C);
      break;
    }
    case MessageOutputFormat::Utf8:
      Flags = 2;
      TerminatorSize = 1;
      EncodedText.insert(EncodedText.end(), Item.Text.bytes_begin(),
                         Item.Text.bytes_end());
      break;
    case MessageOutputFormat::Ansi: {
      Flags = 0;
      TerminatorSize = 1;
      std::string Ansi = encodeAnsi(Item.Text, Item.CodePage);
      EncodedText.insert(EncodedText.end(), Ansi.begin(), Ansi.end());
      break;
    }
    }

    size_t Length = alignTo(4 + EncodedText.size() + TerminatorSize, 4);
    if (Length > UINT16_MAX)
      reportError("message text is too long");

    auto &Out = Blocks.back().Data;
    size_t Start = Out.size();
    append16(Out, static_cast<uint16_t>(Length));
    append16(Out, Flags);
    Out.insert(Out.end(), EncodedText.begin(), EncodedText.end());
    Out.resize(Start + Length, 0);
  }

  std::vector<uint8_t> Binary;
  append32(Binary, static_cast<uint32_t>(Blocks.size()));
  uint32_t Offset = 4u + static_cast<uint32_t>(Blocks.size()) * 12u;
  for (const Block &B : Blocks) {
    append32(Binary, B.LowId);
    append32(Binary, B.HighId);
    append32(Binary, Offset);
    Offset += static_cast<uint32_t>(B.Data.size());
  }
  for (const Block &B : Blocks)
    Binary.insert(Binary.end(), B.Data.begin(), B.Data.end());
  return Binary;
}
