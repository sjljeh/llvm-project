//===-- McUtils.h - Shared utilities for llvm-ms-mc -------------*- C++ -*-===//
//
// Part of the LLVM Project, under the Apache License v2.0 with LLVM Exceptions.
// See https://llvm.org/LICENSE.txt for license information.
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
//
//===----------------------------------------------------------------------===//

#ifndef LLVM_TOOLS_LLVM_MS_MC_MCUTILS_H
#define LLVM_TOOLS_LLVM_MS_MC_MCUTILS_H

#include "llvm/ADT/ArrayRef.h"
#include "llvm/ADT/StringRef.h"
#include "llvm/ADT/Twine.h"
#include "llvm/Support/ConvertUTF.h"

#include <cstdint>
#include <string>
#include <vector>

namespace llvm {
namespace msmc {

enum class MessageOutputFormat {
  Ansi,
  Unicode,
  Utf8,
};

struct MessageResourceInput {
  uint32_t Id = 0;
  StringRef Text;
  uint32_t CodePage = 0;
};

[[noreturn]] void reportError(const Twine &Message);
void reportWarning(const Twine &Message);

UTF16 cp1252ToUnicode(uint8_t C);
std::string encodeAnsi(StringRef Input, uint32_t CodePage = 0);

std::string withCRLF(StringRef Input);
std::string escapeRCString(StringRef Input);

void writeFile(StringRef Path, StringRef Contents);
void writeBinaryFile(StringRef Path, ArrayRef<uint8_t> Bytes);
void writeTextFile(StringRef Path, StringRef Contents, StringRef Encoding);

/// Build a Win32 RT_MESSAGETABLE binary from sorted (Id, Text) entries.
std::vector<uint8_t>
buildMessageResourceTable(ArrayRef<MessageResourceInput> Entries,
                          MessageOutputFormat Format);

} // namespace msmc
} // namespace llvm

#endif // LLVM_TOOLS_LLVM_MS_MC_MCUTILS_H
