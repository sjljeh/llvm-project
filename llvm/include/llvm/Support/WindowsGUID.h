//===- WindowsGUID.h - Windows GUID parsing, formatting, UUIDv5 -*- C++ -*-===//
//
// Part of the LLVM Project, under the Apache License v2.0 with LLVM Exceptions.
// See https://llvm.org/LICENSE.txt for license information.
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
//
//===----------------------------------------------------------------------===//
//
// Shared Windows GUID representation, strict canonical parsing/validation,
// mixed-endian binary serialization, C/IDL formatting, and SHA-1 UUIDv5/v3
// generation for Windows toolchain utilities (llvm-midl, llvm-mt, llvm-ms-mc,
// llvm-winmdidl, llvm-mofcomp, LLVMWindowsManifest, LLVMObject).
//
//===----------------------------------------------------------------------===//

#ifndef LLVM_SUPPORT_WINDOWSGUID_H
#define LLVM_SUPPORT_WINDOWSGUID_H

#include "llvm/ADT/ArrayRef.h"
#include "llvm/ADT/StringExtras.h"
#include "llvm/ADT/StringRef.h"
#include "llvm/Support/Endian.h"
#include "llvm/Support/FormatVariadic.h"
#include "llvm/Support/SHA1.h"
#include <array>
#include <cstdint>
#include <cstring>
#include <optional>
#include <string>

namespace llvm {

struct WindowsGUID {
  uint32_t Data1 = 0;
  uint16_t Data2 = 0;
  uint16_t Data3 = 0;
  uint8_t Data4[8] = {};

  bool isZero() const {
    if (Data1 != 0 || Data2 != 0 || Data3 != 0)
      return false;
    for (uint8_t B : Data4)
      if (B != 0)
        return false;
    return true;
  }

  bool operator==(const WindowsGUID &O) const {
    return Data1 == O.Data1 && Data2 == O.Data2 && Data3 == O.Data3 &&
           std::memcmp(Data4, O.Data4, 8) == 0;
  }
  bool operator!=(const WindowsGUID &O) const { return !(*this == O); }
  bool operator<(const WindowsGUID &O) const {
    if (Data1 != O.Data1)
      return Data1 < O.Data1;
    if (Data2 != O.Data2)
      return Data2 < O.Data2;
    if (Data3 != O.Data3)
      return Data3 < O.Data3;
    return std::memcmp(Data4, O.Data4, 8) < 0;
  }

  /// Deserialize a 16-byte Windows mixed-endian GUID (LE32, LE16, LE16, 8B).
  static WindowsGUID fromWindowsBytes(ArrayRef<uint8_t> Bytes) {
    WindowsGUID G;
    if (Bytes.size() < 16)
      return G;
    G.Data1 = support::endian::read32le(Bytes.data());
    G.Data2 = support::endian::read16le(Bytes.data() + 4);
    G.Data3 = support::endian::read16le(Bytes.data() + 6);
    std::memcpy(G.Data4, Bytes.data() + 8, 8);
    return G;
  }

  /// Serialize to 16-byte Windows mixed-endian GUID layout.
  std::array<uint8_t, 16> toWindowsBytes() const {
    std::array<uint8_t, 16> Out{};
    support::endian::write32le(Out.data(), Data1);
    support::endian::write16le(Out.data() + 4, Data2);
    support::endian::write16le(Out.data() + 6, Data3);
    std::memcpy(Out.data() + 8, Data4, 8);
    return Out;
  }

  /// Strictly parse `XXXXXXXX-XXXX-XXXX-XXXX-XXXXXXXXXXXX` (optionally wrapped
  /// in `{...}`). Rejects `0x`/`+` prefixes and any non-hex characters.
  static std::optional<WindowsGUID> parse(StringRef S, bool AllowBraces = true,
                                          bool RequireBraces = false) {
    S = S.trim();
    bool HasBraces = S.size() >= 2 && S.front() == '{' && S.back() == '}';
    if (RequireBraces && !HasBraces)
      return std::nullopt;
    if (HasBraces) {
      if (!AllowBraces)
        return std::nullopt;
      S = S.drop_front().drop_back();
    }
    if (S.size() != 36 || S[8] != '-' || S[13] != '-' || S[18] != '-' ||
        S[23] != '-')
      return std::nullopt;

    auto parseHex = [](StringRef Slice, uint64_t &Out) -> bool {
      uint64_t Val = 0;
      for (char C : Slice) {
        unsigned D = hexDigitValue(C);
        if (D == ~0u)
          return false;
        Val = (Val << 4) | D;
      }
      Out = Val;
      return true;
    };

    uint64_t P1 = 0, P2 = 0, P3 = 0, P4 = 0, P5 = 0;
    if (!parseHex(S.slice(0, 8), P1) || !parseHex(S.slice(9, 13), P2) ||
        !parseHex(S.slice(14, 18), P3) || !parseHex(S.slice(19, 23), P4) ||
        !parseHex(S.slice(24, 36), P5))
      return std::nullopt;

    WindowsGUID G;
    G.Data1 = static_cast<uint32_t>(P1);
    G.Data2 = static_cast<uint16_t>(P2);
    G.Data3 = static_cast<uint16_t>(P3);
    G.Data4[0] = static_cast<uint8_t>((P4 >> 8) & 0xFF);
    G.Data4[1] = static_cast<uint8_t>(P4 & 0xFF);
    for (int I = 0; I < 6; ++I)
      G.Data4[2 + I] = static_cast<uint8_t>((P5 >> (40 - I * 8)) & 0xFF);
    return G;
  }

  static bool isValid(StringRef S, bool RequireBraces = false) {
    return parse(S, /*AllowBraces=*/true, RequireBraces).has_value();
  }

  /// Format as `XXXXXXXX-XXXX-XXXX-XXXX-XXXXXXXXXXXX` (or `{...}` when Braced).
  std::string formatCanonical(bool Upper = true, bool Braced = false) const {
    const char *Fmt =
        Upper ? (Braced ? "{{{0:X-8}-{1:X-4}-{2:X-4}-{3:X-2}{4:X-2}-{5:X-2}"
                          "{6:X-2}{7:X-2}{8:X-2}{9:X-2}{10:X-2}}"
                        : "{0:X-8}-{1:X-4}-{2:X-4}-{3:X-2}{4:X-2}-{5:X-2}"
                          "{6:X-2}{7:X-2}{8:X-2}{9:X-2}{10:X-2}")
              : (Braced ? "{{{0:x-8}-{1:x-4}-{2:x-4}-{3:x-2}{4:x-2}-{5:x-2}"
                          "{6:x-2}{7:x-2}{8:x-2}{9:x-2}{10:x-2}}"
                        : "{0:x-8}-{1:x-4}-{2:x-4}-{3:x-2}{4:x-2}-{5:x-2}"
                          "{6:x-2}{7:x-2}{8:x-2}{9:x-2}{10:x-2}");
    return formatv(Fmt, Data1, Data2, Data3, Data4[0], Data4[1], Data4[2],
                   Data4[3], Data4[4], Data4[5], Data4[6], Data4[7])
        .str();
  }

  /// Format as `{0xXXXXXXXX,0xXXXX,0xXXXX,{0xXX,0xXX,0xXX,0xXX,0xXX,0xXX,0xXX,0xXX}}`.
  std::string formatCInit(bool Upper = true, bool Spaces = false) const {
    const char *Fmt =
        Upper
            ? (Spaces ? "{{ 0x{0:X-8}, 0x{1:X-4}, 0x{2:X-4}, {{ 0x{3:X-2}, "
                        "0x{4:X-2}, 0x{5:X-2}, 0x{6:X-2}, 0x{7:X-2}, 0x{8:X-2}, "
                        "0x{9:X-2}, 0x{10:X-2} } }"
                      : "{{0x{0:X-8},0x{1:X-4},0x{2:X-4},{{0x{3:X-2},0x{4:X-2},"
                        "0x{5:X-2},0x{6:X-2},0x{7:X-2},0x{8:X-2},0x{9:X-2},"
                        "0x{10:X-2}}}")
            : (Spaces ? "{{ 0x{0:x-8}, 0x{1:x-4}, 0x{2:x-4}, {{ 0x{3:x-2}, "
                        "0x{4:x-2}, 0x{5:x-2}, 0x{6:x-2}, 0x{7:x-2}, 0x{8:x-2}, "
                        "0x{9:x-2}, 0x{10:x-2} } }"
                      : "{{0x{0:x-8},0x{1:x-4},0x{2:x-4},{{0x{3:x-2},0x{4:x-2},"
                        "0x{5:x-2},0x{6:x-2},0x{7:x-2},0x{8:x-2},0x{9:x-2},"
                        "0x{10:x-2}}}");
    return formatv(Fmt, Data1, Data2, Data3, Data4[0], Data4[1], Data4[2],
                   Data4[3], Data4[4], Data4[5], Data4[6], Data4[7])
        .str();
  }

  /// Format as comma-separated arguments for `MIDL_DEFINE_GUID` / `DEFINE_GUID`.
  std::string formatMacroArgs(bool Upper = true) const {
    const char *Fmt =
        Upper ? "0x{0:X-8},0x{1:X-4},0x{2:X-4},0x{3:X-2},0x{4:X-2},0x{5:X-2},"
                "0x{6:X-2},0x{7:X-2},0x{8:X-2},0x{9:X-2},0x{10:X-2}"
              : "0x{0:x-8},0x{1:x-4},0x{2:x-4},0x{3:x-2},0x{4:x-2},0x{5:x-2},"
                "0x{6:x-2},0x{7:x-2},0x{8:x-2},0x{9:x-2},0x{10:x-2}";
    return formatv(Fmt, Data1, Data2, Data3, Data4[0], Data4[1], Data4[2],
                   Data4[3], Data4[4], Data4[5], Data4[6], Data4[7])
        .str();
  }

  /// Compute an RFC 4122 SHA-1-based UUID (default Version=5) over Prefix+Data.
  static WindowsGUID computeSHA1UUID(ArrayRef<uint8_t> Prefix,
                                     ArrayRef<uint8_t> Data,
                                     uint8_t Version = 5) {
    SHA1 Hasher;
    if (!Prefix.empty())
      Hasher.update(Prefix);
    if (!Data.empty())
      Hasher.update(Data);
    auto Digest = Hasher.final();

    WindowsGUID G;
    G.Data1 = support::endian::read32be(Digest.data());
    G.Data2 = support::endian::read16be(Digest.data() + 4);
    G.Data3 = static_cast<uint16_t>(
        (support::endian::read16be(Digest.data() + 6) & 0x0FFFu) |
        (static_cast<uint16_t>(Version & 0x0Fu) << 12));
    std::memcpy(G.Data4, Digest.data() + 8, 8);
    G.Data4[0] = static_cast<uint8_t>((G.Data4[0] & 0x3Fu) | 0x80u);
    return G;
  }

  static WindowsGUID computeUUIDv5(const uint8_t NamespaceBE[16],
                                   StringRef Data) {
    return computeSHA1UUID(
        ArrayRef<uint8_t>(NamespaceBE, 16),
        ArrayRef<uint8_t>(reinterpret_cast<const uint8_t *>(Data.data()),
                          Data.size()),
        /*Version=*/5);
  }
};

} // end namespace llvm

#endif // LLVM_SUPPORT_WINDOWSGUID_H
