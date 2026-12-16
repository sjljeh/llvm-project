//===- MsftTypeLib.cpp - MSFT v2 binary TypeLib (.tlb) reader -------------===//
//
// Part of the LLVM Project, under the Apache License v2.0 with LLVM Exceptions.
// See https://llvm.org/LICENSE.txt for license information.
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
//
//===----------------------------------------------------------------------===//

#include "llvm/Object/MsftTypeLib.h"
#include "llvm/Support/Endian.h"

using namespace llvm;
using namespace llvm::support::endian;

namespace llvm {
namespace object {
namespace msft {

static std::string sanitizeLatin1ToUTF8(StringRef Raw) {
  Raw = Raw.rtrim('\0');
  std::string Out;
  Out.reserve(Raw.size());
  for (unsigned char C : Raw) {
    if (C < 0x80u) {
      if (C >= 0x20u || C == '\t' || C == '\n' || C == '\r')
        Out.push_back(static_cast<char>(C));
    } else {
      Out.push_back(static_cast<char>(0xC0u | (C >> 6)));
      Out.push_back(static_cast<char>(0x80u | (C & 0x3Fu)));
    }
  }
  return Out;
}

Expected<TypeLibFile> parseMsftTypeLib(ArrayRef<uint8_t> Data,
                                       StringRef SourceName) {
  if (Data.size() < 0x54u || read32le(Data.data()) != MsftMagic)
    return createStringError(inconvertibleErrorCode(),
                             "%s: not a valid MSFT v2 type library",
                             SourceName.str().c_str());

  uint32_t LibGuidOff = read32le(Data.data() + 0x08);
  uint32_t Lcid = read32le(Data.data() + 0x0C);
  uint32_t Lcid2 = read32le(Data.data() + 0x10);
  uint32_t VarFlags = read32le(Data.data() + 0x14);
  uint32_t Version = read32le(Data.data() + 0x18);
  uint32_t LibFlags = read32le(Data.data() + 0x1C);
  uint32_t NrTypeInfos = read32le(Data.data() + 0x20);
  uint32_t LibNameOff = read32le(Data.data() + 0x30);

  // Header is 0x54 bytes, plus an optional 4-byte helpstringdll offset when
  // varflags bit 0x100 is set. Use uint64_t to prevent 32-bit overflow.
  uint64_t HeaderSize = 0x54ull + ((VarFlags & 0x100u) ? 4ull : 0ull);
  uint64_t SegDirOff = HeaderSize + static_cast<uint64_t>(NrTypeInfos) * 4ull;
  if (SegDirOff > Data.size() || 15ull * 16ull > Data.size() - SegDirOff)
    return createStringError(inconvertibleErrorCode(),
                             "%s: truncated MSFT header or segment directory",
                             SourceName.str().c_str());

  struct SegDesc {
    uint32_t Offset = 0xFFFFFFFFu;
    uint32_t Length = 0;
  };
  SegDesc Segs[15];
  for (size_t S = 0; S < 15; ++S) {
    const uint8_t *P = Data.data() + SegDirOff + S * 16u;
    Segs[S].Offset = read32le(P);
    Segs[S].Length = read32le(P + 4);
    if (Segs[S].Length > 0 &&
        (Segs[S].Offset == 0xFFFFFFFFu || Segs[S].Offset > Data.size() ||
         Segs[S].Length > Data.size() - Segs[S].Offset))
      return createStringError(inconvertibleErrorCode(),
                               "%s: out-of-bounds MSFT segment %zu",
                               SourceName.str().c_str(), S);
  }

  auto getSegSlice = [&](size_t Idx) -> ArrayRef<uint8_t> {
    if (Segs[Idx].Length == 0 || Segs[Idx].Offset == 0xFFFFFFFFu)
      return {};
    return Data.slice(Segs[Idx].Offset, Segs[Idx].Length);
  };

  ArrayRef<uint8_t> TypeInfoTab = getSegSlice(0);
  ArrayRef<uint8_t> GuidTab = getSegSlice(5);
  ArrayRef<uint8_t> NameTab = getSegSlice(7);
  ArrayRef<uint8_t> StringTab = getSegSlice(8);

  auto readGuid = [&](uint32_t Off) -> std::optional<WindowsGUID> {
    if (Off == 0xFFFFFFFFu || Off > GuidTab.size() || 16u > GuidTab.size() - Off)
      return std::nullopt;
    return WindowsGUID::fromWindowsBytes(GuidTab.slice(Off, 16));
  };

  auto readName = [&](uint32_t Off) -> std::string {
    if (Off == 0xFFFFFFFFu || Off > NameTab.size() || 12u > NameTab.size() - Off)
      return "";
    uint32_t Len = read16le(NameTab.data() + Off + 8) & 0xFFu;
    if (Len > NameTab.size() - Off - 12u)
      return "";
    return std::string(reinterpret_cast<const char *>(NameTab.data() + Off + 12),
                       Len);
  };

  auto readString = [&](uint32_t Off) -> std::string {
    if (Off == 0xFFFFFFFFu || Off > StringTab.size() ||
        2u > StringTab.size() - Off)
      return "";
    uint16_t Len = read16le(StringTab.data() + Off);
    if (Len > StringTab.size() - Off - 2u)
      return "";
    return sanitizeLatin1ToUTF8(StringRef(
        reinterpret_cast<const char *>(StringTab.data() + Off + 2), Len));
  };

  TypeLibFile Out;
  Out.MajorVersion = static_cast<uint16_t>(Version & 0xFFFFu);
  Out.MinorVersion = static_cast<uint16_t>((Version >> 16) & 0xFFFFu);
  Out.Lcid = Lcid;
  Out.Lcid2 = Lcid2;
  Out.VarFlags = VarFlags;
  Out.LibFlags = LibFlags;
  Out.Name = readName(LibNameOff);
  if (auto LG = readGuid(LibGuidOff)) {
    Out.LibGuid = *LG;
    Out.HasLibGuid = true;
  }

  uint64_t MaxEntries = TypeInfoTab.size() / 0x64u;
  uint64_t Count = std::min<uint64_t>(NrTypeInfos, MaxEntries);
  Out.TypeInfos.reserve(static_cast<size_t>(Count));
  for (uint64_t I = 0; I < Count; ++I) {
    const uint8_t *Rec = TypeInfoTab.data() + I * 0x64u;
    TypeInfoSummary TI;
    TI.Kind = static_cast<TypeKind>(read32le(Rec + 0x00) & 0xFu);
    uint32_t GuidOff = read32le(Rec + 0x2C);    // Word 11: oGuid
    TI.Flags = read32le(Rec + 0x30);            // Word 12: TypeFlags
    uint32_t NameOff = read32le(Rec + 0x34);    // Word 13: oName
    uint32_t HelpStrOff = read32le(Rec + 0x3C); // Word 15: oHelpString
    TI.Guid = readGuid(GuidOff);
    TI.Name = readName(NameOff);
    TI.HelpString = readString(HelpStrOff);
    Out.TypeInfos.push_back(std::move(TI));
  }

  return Out;
}

} // end namespace msft
} // end namespace object
} // end namespace llvm
