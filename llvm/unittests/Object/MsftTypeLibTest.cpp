//===- MsftTypeLibTest.cpp - Tests for MsftTypeLib, PEChecksum, WindowsGUID ==//
//
// Part of the LLVM Project, under the Apache License v2.0 with LLVM Exceptions.
// See https://llvm.org/LICENSE.txt for license information.
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
//
//===----------------------------------------------------------------------===//

#include "llvm/Object/COFF.h"
#include "llvm/Object/MsftTypeLib.h"
#include "llvm/Support/Endian.h"
#include "llvm/Support/WindowsGUID.h"
#include "llvm/Testing/Support/Error.h"
#include "gtest/gtest.h"

using namespace llvm;
using namespace llvm::object;
using namespace llvm::support::endian;

namespace {

TEST(WindowsGUIDTest, ParseFormatAndRejectPrefixes) {
  auto G = WindowsGUID::parse("{12345678-9abc-def0-1234-56789abcdef0}");
  ASSERT_TRUE(G.has_value());
  EXPECT_EQ(G->formatCanonical(true, false),
            "12345678-9ABC-DEF0-1234-56789ABCDEF0");
  EXPECT_EQ(G->formatCanonical(true, true),
            "{12345678-9ABC-DEF0-1234-56789ABCDEF0}");
  EXPECT_EQ(G->formatCanonical(false, false),
            "12345678-9abc-def0-1234-56789abcdef0");

  auto Bytes = G->toWindowsBytes();
  EXPECT_EQ(WindowsGUID::fromWindowsBytes(Bytes), *G);

  // Reject 0x / + prefixes that StringRef::getAsInteger(16) would accept.
  EXPECT_FALSE(
      WindowsGUID::parse("0x123456-9abc-def0-1234-56789abcdef0").has_value());
  EXPECT_FALSE(
      WindowsGUID::parse("+1234567-9abc-def0-1234-56789abcdef0").has_value());
  EXPECT_FALSE(WindowsGUID::isValid("12345678-9abc-def0-1234-56789abcdef0",
                                    /*RequireBraces=*/true));
  EXPECT_TRUE(WindowsGUID::isValid("{12345678-9abc-def0-1234-56789abcdef0}",
                                   /*RequireBraces=*/true));
}

TEST(WindowsGUIDTest, ComputeUUIDv5Deterministic) {
  static const uint8_t Ns[16] = {0x11, 0xf4, 0x7a, 0xd5, 0x7b, 0x73, 0x42, 0xc0,
                                 0xab, 0xae, 0x87, 0x8b, 0x1e, 0x16, 0xad, 0xee};
  WindowsGUID G = WindowsGUID::computeUUIDv5(Ns, "pinterface({00000000-0000-0000-0000-000000000000};i4)");
  EXPECT_EQ((G.Data3 >> 12) & 0xFu, 5u);
  EXPECT_EQ(G.Data4[0] & 0xC0u, 0x80u);
  EXPECT_EQ(G, WindowsGUID::computeUUIDv5(
                   Ns, "pinterface({00000000-0000-0000-0000-000000000000};i4)"));
}

TEST(PEChecksumTest, BasicAndSkipCheckSumField) {
  std::vector<uint8_t> Buf = {0x01, 0x02, 0x03, 0x04, 0xFF, 0xEE, 0xDD, 0xCC,
                              0x05};
  uint32_t CSWithSkip = computePEChecksum(Buf, /*CheckSumFieldOffset=*/4);
  Buf[4] = Buf[5] = Buf[6] = Buf[7] = 0;
  uint32_t CSZeroed = computePEChecksum(Buf);
  EXPECT_EQ(CSWithSkip, CSZeroed);
  EXPECT_EQ(CSZeroed, static_cast<uint32_t>(0x0201u + 0x0403u + 0x05u + 9u));
}

TEST(MsftTypeLibTest, ParsesHelpStringDllExtensionAndRejectsOverflow) {
  // Build a minimal MSFT v2 TLB with VarFlags = 0x100 (4-byte helpstringdll
  // header extension) and 1 interface TypeInfo.
  std::vector<uint8_t> Buf(0x54 + 4 + 4 + 15 * 16, 0);
  write32le(Buf.data() + 0x00, msft::MsftMagic);
  write32le(Buf.data() + 0x08, 0u);     // LibGuidOff = 0
  write32le(Buf.data() + 0x14, 0x100u); // VarFlags: has helpstringdll
  write32le(Buf.data() + 0x18, (2u << 16) | 1u); // v1.2
  write32le(Buf.data() + 0x20, 1u);     // NrTypeInfos = 1
  write32le(Buf.data() + 0x30, 0u);     // LibNameOff = 0

  uint32_t SegDirOff = 0x54 + 4 + 4;
  auto setSeg = [&](unsigned Idx, uint32_t Off, uint32_t Len) {
    write32le(Buf.data() + SegDirOff + Idx * 16, Off);
    write32le(Buf.data() + SegDirOff + Idx * 16 + 4, Len);
  };
  for (unsigned S = 0; S < 15; ++S)
    setSeg(S, 0xFFFFFFFFu, 0);

  // Seg 0: 1 TypeInfo record (0x64 bytes)
  uint32_t Seg0Off = Buf.size();
  Buf.resize(Seg0Off + 0x64, 0);
  write32le(Buf.data() + Seg0Off + 0x00, msft::TKIND_INTERFACE);
  write32le(Buf.data() + Seg0Off + 0x2C, 16u); // oGuid = 16
  write32le(Buf.data() + Seg0Off + 0x30, msft::TYPEFLAG_FOLEAUTOMATION);
  write32le(Buf.data() + Seg0Off + 0x34, 20u); // oName = 20
  write32le(Buf.data() + Seg0Off + 0x3C, 0xFFFFFFFFu);
  setSeg(0, Seg0Off, 0x64);

  // Seg 5: 2 GUIDs (LibGuid at 0, ItfGuid at 16)
  uint32_t Seg5Off = Buf.size();
  auto LibG = *WindowsGUID::parse("11111111-2222-3333-4444-555555555555");
  auto ItfG = *WindowsGUID::parse("AAAAAAAA-BBBB-CCCC-DDDD-EEEEEEEEEEEE");
  auto LB = LibG.toWindowsBytes();
  auto IB = ItfG.toWindowsBytes();
  Buf.insert(Buf.end(), LB.begin(), LB.end());
  Buf.insert(Buf.end(), IB.begin(), IB.end());
  setSeg(5, Seg5Off, 32);

  // Seg 7: 2 Names ("MyLib" at 0, "IFoo" at 20)
  uint32_t Seg7Off = Buf.size();
  Buf.resize(Seg7Off + 20 + 16, 0);
  write16le(Buf.data() + Seg7Off + 8, 5);
  std::memcpy(Buf.data() + Seg7Off + 12, "MyLib", 5);
  write16le(Buf.data() + Seg7Off + 20 + 8, 4);
  std::memcpy(Buf.data() + Seg7Off + 20 + 12, "IFoo", 4);
  setSeg(7, Seg7Off, 36);

  auto TLOrErr = msft::parseMsftTypeLib(Buf, "test.tlb");
  ASSERT_THAT_EXPECTED(TLOrErr, Succeeded());
  EXPECT_TRUE(TLOrErr->HasLibGuid);
  EXPECT_EQ(TLOrErr->LibGuid, LibG);
  EXPECT_EQ(TLOrErr->Name, "MyLib");
  EXPECT_EQ(TLOrErr->MajorVersion, 1u);
  EXPECT_EQ(TLOrErr->MinorVersion, 2u);
  ASSERT_EQ(TLOrErr->TypeInfos.size(), 1u);
  EXPECT_EQ(TLOrErr->TypeInfos[0].Name, "IFoo");
  EXPECT_EQ(TLOrErr->TypeInfos[0].Kind, msft::TKIND_INTERFACE);
  ASSERT_TRUE(TLOrErr->TypeInfos[0].Guid.has_value());
  EXPECT_EQ(*TLOrErr->TypeInfos[0].Guid, ItfG);

  // Crafted NrTypeInfos that would overflow 32-bit multiplication must fail cleanly.
  write32le(Buf.data() + 0x20, 0x40000001u);
  auto Bad = msft::parseMsftTypeLib(Buf, "overflow.tlb");
  EXPECT_THAT_EXPECTED(Bad, Failed());
}

} // namespace
