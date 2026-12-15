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

} // namespace
