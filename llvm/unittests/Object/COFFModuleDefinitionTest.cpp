//===- COFFModuleDefinitionTest.cpp - Tests for COFFModuleDefinition ------===//
//
// Part of the LLVM Project, under the Apache License v2.0 with LLVM Exceptions.
// See https://llvm.org/LICENSE.txt for license information.
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
//
//===----------------------------------------------------------------------===//

#include "llvm/Object/COFFModuleDefinition.h"
#include "llvm/Support/MemoryBufferRef.h"
#include "llvm/Testing/Support/Error.h"
#include "gtest/gtest.h"
#include <string>

using namespace llvm;
using namespace llvm::object;

namespace {

Expected<COFFModuleDefinition> parseDef(StringRef Content) {
  return parseCOFFModuleDefinition(MemoryBufferRef(Content, "test.def"),
                                   COFF::IMAGE_FILE_MACHINE_AMD64,
                                   /*MingwDef=*/false,
                                   /*AddUnderscores=*/false);
}

std::string toUTF16(StringRef ASCII, bool BigEndian) {
  std::string Out;
  if (BigEndian) {
    Out.push_back('\xFE');
    Out.push_back('\xFF');
  } else {
    Out.push_back('\xFF');
    Out.push_back('\xFE');
  }
  for (unsigned char C : ASCII) {
    if (BigEndian) {
      Out.push_back('\0');
      Out.push_back(static_cast<char>(C));
    } else {
      Out.push_back(static_cast<char>(C));
      Out.push_back('\0');
    }
  }
  return Out;
}

TEST(COFFModuleDefinitionTest, UTF8BOM) {
  std::string Def = "\xEF\xBB\xBF"
                    "LIBRARY foo.dll\n"
                    "EXPORTS\n"
                    "  bar @1\n";
  Expected<COFFModuleDefinition> Res = parseDef(Def);
  ASSERT_THAT_EXPECTED(Res, Succeeded());
  EXPECT_EQ(Res->OutputFile, "foo.dll");
  ASSERT_EQ(Res->Exports.size(), 1u);
  EXPECT_EQ(Res->Exports[0].Name, "bar");
  EXPECT_EQ(Res->Exports[0].Ordinal, 1u);
}

TEST(COFFModuleDefinitionTest, UTF16LEBOM) {
  std::string Def = toUTF16("LIBRARY foo.dll\nEXPORTS\n  bar @2\n",
                            /*BigEndian=*/false);
  Expected<COFFModuleDefinition> Res = parseDef(Def);
  ASSERT_THAT_EXPECTED(Res, Succeeded());
  EXPECT_EQ(Res->OutputFile, "foo.dll");
  ASSERT_EQ(Res->Exports.size(), 1u);
  EXPECT_EQ(Res->Exports[0].Name, "bar");
  EXPECT_EQ(Res->Exports[0].Ordinal, 2u);
}

TEST(COFFModuleDefinitionTest, UTF16BEBOM) {
  std::string Def = toUTF16("LIBRARY foo.dll\nEXPORTS\n  baz @3\n",
                            /*BigEndian=*/true);
  Expected<COFFModuleDefinition> Res = parseDef(Def);
  ASSERT_THAT_EXPECTED(Res, Succeeded());
  EXPECT_EQ(Res->OutputFile, "foo.dll");
  ASSERT_EQ(Res->Exports.size(), 1u);
  EXPECT_EQ(Res->Exports[0].Name, "baz");
  EXPECT_EQ(Res->Exports[0].Ordinal, 3u);
}

TEST(COFFModuleDefinitionTest, InvalidUTF16) {
  // UTF-16LE BOM followed by an odd number of bytes.
  std::string OddLen("\xFF\xFE\x41", 3);
  EXPECT_THAT_EXPECTED(
      parseDef(OddLen),
      FailedWithMessage("invalid UTF-16 module-definition file"));

  // UTF-16LE BOM followed by an unpaired high surrogate (0xD800).
  std::string UnpairedSurrogate("\xFF\xFE\x00\xD8", 4);
  EXPECT_THAT_EXPECTED(
      parseDef(UnpairedSurrogate),
      FailedWithMessage("invalid UTF-16 module-definition file"));
}

TEST(COFFModuleDefinitionTest, SingleQuotedAndDescriptionWarning) {
  Expected<COFFModuleDefinition> Res = parseDef("LIBRARY 'my lib.dll'\n"
                                                "DESCRIPTION 'My Library'\n"
                                                "DESCRIPTION \"Second desc\"\n"
                                                "DESCRIPTION hello world\n"
                                                "EXPORTS\n"
                                                "  'exported_sym'\n");
  ASSERT_THAT_EXPECTED(Res, Succeeded());
  EXPECT_EQ(Res->OutputFile, "my lib.dll");
  ASSERT_EQ(Res->Exports.size(), 1u);
  EXPECT_EQ(Res->Exports[0].Name, "exported_sym");
  ASSERT_EQ(Res->Warnings.size(), 3u);
  EXPECT_NE(Res->Warnings[0].find("LNK4017"), std::string::npos);
  EXPECT_NE(Res->Warnings[1].find("LNK4017"), std::string::npos);
  EXPECT_NE(Res->Warnings[2].find("LNK4017"), std::string::npos);
}

TEST(COFFModuleDefinitionTest, SectionsAndSegments) {
  Expected<COFFModuleDefinition> Res =
      parseDef("SECTIONS\n"
               "  .shared READ WRITE SHARED\n"
               "  .code execute discardable\n"
               "  .flags SHARED NONSHARED\n"
               "  .rw READWRITE\n"
               "SEGMENTS\n"
               "  .seg SHARED\n"
               "EXPORTS\n"
               "  foo\n");
  ASSERT_THAT_EXPECTED(Res, Succeeded());
  ASSERT_EQ(Res->Exports.size(), 1u);
  EXPECT_EQ(Res->Exports[0].Name, "foo");
  ASSERT_EQ(Res->Sections.size(), 5u);

  EXPECT_EQ(Res->Sections[0].Name, ".shared");
  EXPECT_EQ(Res->Sections[0].Set, COFF::IMAGE_SCN_MEM_READ |
                                      COFF::IMAGE_SCN_MEM_WRITE |
                                      COFF::IMAGE_SCN_MEM_SHARED);
  EXPECT_EQ(Res->Sections[0].Clear, COFF::IMAGE_SCN_MEM_EXECUTE);

  EXPECT_EQ(Res->Sections[1].Name, ".code");
  EXPECT_EQ(Res->Sections[1].Set,
            COFF::IMAGE_SCN_MEM_EXECUTE | COFF::IMAGE_SCN_MEM_DISCARDABLE);
  EXPECT_EQ(Res->Sections[1].Clear,
            COFF::IMAGE_SCN_MEM_READ | COFF::IMAGE_SCN_MEM_WRITE);

  EXPECT_EQ(Res->Sections[2].Name, ".flags");
  EXPECT_EQ(Res->Sections[2].Set, 0u);
  EXPECT_EQ(Res->Sections[2].Clear, COFF::IMAGE_SCN_MEM_SHARED);

  EXPECT_EQ(Res->Sections[3].Name, ".rw");
  EXPECT_EQ(Res->Sections[3].Set,
            COFF::IMAGE_SCN_MEM_READ | COFF::IMAGE_SCN_MEM_WRITE);
  EXPECT_EQ(Res->Sections[3].Clear, COFF::IMAGE_SCN_MEM_EXECUTE);

  // Non-RWX attributes must not clear RWX bits.
  EXPECT_EQ(Res->Sections[4].Name, ".seg");
  EXPECT_EQ(Res->Sections[4].Set, COFF::IMAGE_SCN_MEM_SHARED);
  EXPECT_EQ(Res->Sections[4].Clear, 0u);

  // Unknown and non-MSVC section attributes on the same line must be rejected.
  EXPECT_THAT_EXPECTED(
      parseDef("SECTIONS\n  .mysec READ BOGUS\nEXPORTS\n  bar\n"),
      FailedWithMessage("unknown section attribute: BOGUS"));
  for (StringRef BadAttr :
       {"NOT_PAGED", "NOPAGE", "PAGED", "PAGE", "NOCACHE", "NOT_CACHED",
        "CACHE"}) {
    std::string Def =
        ("SECTIONS\n  .mysec " + BadAttr + "\nEXPORTS\n  bar\n").str();
    EXPECT_THAT_EXPECTED(
        parseDef(Def),
        FailedWithMessage(("unknown section attribute: " + BadAttr).str()));
  }
}

TEST(COFFModuleDefinitionTest, EmptyQuotedExportRejected) {
  EXPECT_THAT_EXPECTED(parseDef("LIBRARY foo.dll\nEXPORTS\n  bar ''\n"),
                       FailedWithMessage("empty export name"));
  EXPECT_THAT_EXPECTED(parseDef("LIBRARY foo.dll\nEXPORTS\n  bar \"\"\n"),
                       FailedWithMessage("empty export name"));
  EXPECT_THAT_EXPECTED(parseDef("LIBRARY foo.dll\nEXPORTS\n  ''\n"),
                       FailedWithMessage("empty export name"));
}

TEST(COFFModuleDefinitionTest, OrdinalRangeValidation) {
  EXPECT_THAT_EXPECTED(parseDef("EXPORTS\n  foo @0\n"),
                       FailedWithMessage("invalid ordinal: 0"));
  EXPECT_THAT_EXPECTED(parseDef("EXPORTS\n  foo @ 0\n"),
                       FailedWithMessage("invalid ordinal: 0"));
  EXPECT_THAT_EXPECTED(parseDef("EXPORTS\n  foo @-1\n"),
                       FailedWithMessage("invalid ordinal: -1"));
  EXPECT_THAT_EXPECTED(parseDef("EXPORTS\n  foo @ -1\n"),
                       FailedWithMessage("invalid ordinal: -1"));
  EXPECT_THAT_EXPECTED(parseDef("EXPORTS\n  foo @65536\n"),
                       FailedWithMessage("invalid ordinal: 65536"));
  EXPECT_THAT_EXPECTED(parseDef("EXPORTS\n  foo @ 65536\n"),
                       FailedWithMessage("invalid ordinal: 65536"));

  // Valid boundary ordinals and following fastcall symbol (@bar@4).
  Expected<COFFModuleDefinition> Res = parseDef("EXPORTS\n"
                                                "  foo @1\n"
                                                "  bar @ 65535\n"
                                                "  baz\n"
                                                "  @fast@4\n");
  ASSERT_THAT_EXPECTED(Res, Succeeded());
  ASSERT_EQ(Res->Exports.size(), 4u);
  EXPECT_EQ(Res->Exports[0].Ordinal, 1u);
  EXPECT_EQ(Res->Exports[1].Ordinal, 65535u);
  EXPECT_EQ(Res->Exports[2].Name, "baz");
  EXPECT_EQ(Res->Exports[3].Name, "@fast@4");
}

} // namespace
