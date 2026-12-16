//===- AsmLexerArmAsmTest.cpp - Unit tests for AsmLexer ARMASM mode -------===//
//
// Part of the LLVM Project, under the Apache License v2.0 with LLVM Exceptions.
// See https://llvm.org/LICENSE.txt for license information.
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
//
//===----------------------------------------------------------------------===//

#include "llvm/MC/MCAsmInfo.h"
#include "llvm/MC/MCParser/AsmLexer.h"
#include "llvm/MC/MCTargetOptions.h"
#include "gtest/gtest.h"

#include <string>
#include <vector>

using namespace llvm;

namespace {

class TestArmAsmMCAsmInfo : public MCAsmInfo {
public:
  explicit TestArmAsmMCAsmInfo(const MCTargetOptions &Opts)
      : MCAsmInfo(Opts) {
    CommentString = "//";
    SeparatorString = ";";
    AllowDollarAtStartOfIdentifier = true;
    AllowAdditionalComments = true;
  }
};

std::vector<AsmToken> lexAll(StringRef Input, bool ArmAsmMode = true) {
  MCTargetOptions Opts;
  TestArmAsmMCAsmInfo MAI(Opts);
  AsmLexer Lexer(MAI);
  Lexer.setLexArmAsm(ArmAsmMode);
  std::string Buf = Input.str();
  Lexer.setBuffer(Buf);
  std::vector<AsmToken> Tokens;
  while (true) {
    AsmToken Tok = Lexer.Lex();
    Tokens.push_back(Tok);
    if (Tok.is(AsmToken::Eof))
      break;
  }
  return Tokens;
}

TEST(AsmLexerArmAsmTest, SemicolonCommentsAndNoCComments) {
  auto Toks = lexAll("mov r0, #1 ; trailing comment\n// not comment");
  ASSERT_GE(Toks.size(), 9u);
  EXPECT_EQ(Toks[0].getKind(), AsmToken::Identifier);
  EXPECT_EQ(Toks[0].getString(), "mov");
  EXPECT_EQ(Toks[1].getKind(), AsmToken::Identifier);
  EXPECT_EQ(Toks[1].getString(), "r0");
  EXPECT_EQ(Toks[2].getKind(), AsmToken::Comma);
  EXPECT_EQ(Toks[3].getKind(), AsmToken::Hash);
  EXPECT_EQ(Toks[4].getKind(), AsmToken::Integer);
  EXPECT_EQ(Toks[4].getIntVal(), 1);
  EXPECT_EQ(Toks[5].getKind(), AsmToken::EndOfStatement);
  // '//' is two Slash tokens, not a comment.
  EXPECT_EQ(Toks[6].getKind(), AsmToken::Slash);
  EXPECT_EQ(Toks[7].getKind(), AsmToken::Slash);
  EXPECT_EQ(Toks[8].getKind(), AsmToken::Identifier);
  EXPECT_EQ(Toks[8].getString(), "not");
}

TEST(AsmLexerArmAsmTest, BarQuotedIdentifiers) {
  auto Toks = lexAll("|foo@4| |.text$mn| |a b| |foo;bar|");
  ASSERT_GE(Toks.size(), 4u);
  EXPECT_EQ(Toks[0].getKind(), AsmToken::Identifier);
  EXPECT_EQ(Toks[0].getString(), "|foo@4|");
  EXPECT_EQ(Toks[1].getKind(), AsmToken::Identifier);
  EXPECT_EQ(Toks[1].getString(), "|.text$mn|");
  EXPECT_EQ(Toks[2].getKind(), AsmToken::Identifier);
  EXPECT_EQ(Toks[2].getString(), "|a b|");
  EXPECT_EQ(Toks[3].getKind(), AsmToken::Identifier);
  EXPECT_EQ(Toks[3].getString(), "|foo;bar|");
}

TEST(AsmLexerArmAsmTest, PipeOperatorsVsBarQuoted) {
  auto SinglePipe = lexAll("1 | 2");
  ASSERT_GE(SinglePipe.size(), 3u);
  EXPECT_EQ(SinglePipe[0].getKind(), AsmToken::Integer);
  EXPECT_EQ(SinglePipe[1].getKind(), AsmToken::Pipe);
  EXPECT_EQ(SinglePipe[2].getKind(), AsmToken::Integer);

  auto LogicalOr = lexAll("a || b");
  ASSERT_GE(LogicalOr.size(), 3u);
  EXPECT_EQ(LogicalOr[0].getKind(), AsmToken::Identifier);
  EXPECT_EQ(LogicalOr[1].getKind(), AsmToken::PipePipe);
  EXPECT_EQ(LogicalOr[2].getKind(), AsmToken::Identifier);

  // Adjacent pair of pipes on the same line quotes everything between them.
  auto QuotedMiddle = lexAll("1 | 2 | 3");
  ASSERT_GE(QuotedMiddle.size(), 3u);
  EXPECT_EQ(QuotedMiddle[0].getKind(), AsmToken::Integer);
  EXPECT_EQ(QuotedMiddle[1].getKind(), AsmToken::Identifier);
  EXPECT_EQ(QuotedMiddle[1].getString(), "| 2 |");
  EXPECT_EQ(QuotedMiddle[2].getKind(), AsmToken::Integer);
}

TEST(AsmLexerArmAsmTest, NamedOperatorTokens) {
  auto Toks = lexAll("1 :SHL: 4 :AND: :NOT: 0 :DEF:foo [r0:128]");
  ASSERT_GE(Toks.size(), 13u);
  EXPECT_EQ(Toks[0].getKind(), AsmToken::Integer);
  EXPECT_EQ(Toks[1].getKind(), AsmToken::Identifier);
  EXPECT_EQ(Toks[1].getString(), ":SHL:");
  EXPECT_EQ(Toks[2].getKind(), AsmToken::Integer);
  EXPECT_EQ(Toks[3].getKind(), AsmToken::Identifier);
  EXPECT_EQ(Toks[3].getString(), ":AND:");
  EXPECT_EQ(Toks[4].getKind(), AsmToken::Identifier);
  EXPECT_EQ(Toks[4].getString(), ":NOT:");
  EXPECT_EQ(Toks[5].getKind(), AsmToken::Integer);
  EXPECT_EQ(Toks[6].getKind(), AsmToken::Identifier);
  EXPECT_EQ(Toks[6].getString(), ":DEF:");
  EXPECT_EQ(Toks[7].getKind(), AsmToken::Identifier);
  EXPECT_EQ(Toks[7].getString(), "foo");
  // Colon followed by digits is still Colon + Integer (e.g., alignment hint).
  EXPECT_EQ(Toks[8].getKind(), AsmToken::LBrac);
  EXPECT_EQ(Toks[9].getKind(), AsmToken::Identifier);
  EXPECT_EQ(Toks[10].getKind(), AsmToken::Colon);
  EXPECT_EQ(Toks[11].getKind(), AsmToken::Integer);
  EXPECT_EQ(Toks[11].getIntVal(), 128);
}

TEST(AsmLexerArmAsmTest, NumericLiteralsAndBaseLiterals) {
  auto Toks = lexAll("010 08 09 0xFF 0X10 &FF &deadBEEF 2_1010 8_77 9_88 01.5");
  ASSERT_GE(Toks.size(), 11u);
  // Leading zero is decimal, NOT octal.
  EXPECT_EQ(Toks[0].getKind(), AsmToken::Integer);
  EXPECT_EQ(Toks[0].getIntVal(), 10);
  EXPECT_EQ(Toks[1].getKind(), AsmToken::Integer);
  EXPECT_EQ(Toks[1].getIntVal(), 8);
  EXPECT_EQ(Toks[2].getKind(), AsmToken::Integer);
  EXPECT_EQ(Toks[2].getIntVal(), 9);
  // Hex literals: 0x and &.
  EXPECT_EQ(Toks[3].getKind(), AsmToken::Integer);
  EXPECT_EQ(Toks[3].getIntVal(), 0xFF);
  EXPECT_EQ(Toks[4].getKind(), AsmToken::Integer);
  EXPECT_EQ(Toks[4].getIntVal(), 0x10);
  EXPECT_EQ(Toks[5].getKind(), AsmToken::Integer);
  EXPECT_EQ(Toks[5].getIntVal(), 0xFF);
  EXPECT_EQ(Toks[6].getKind(), AsmToken::Integer);
  EXPECT_EQ(Toks[6].getIntVal(), 0xdeadBEEF);
  // Base-N literals (2..9).
  EXPECT_EQ(Toks[7].getKind(), AsmToken::Integer);
  EXPECT_EQ(Toks[7].getIntVal(), 10);
  EXPECT_EQ(Toks[8].getKind(), AsmToken::Integer);
  EXPECT_EQ(Toks[8].getIntVal(), 63);
  EXPECT_EQ(Toks[9].getKind(), AsmToken::Integer);
  EXPECT_EQ(Toks[9].getIntVal(), 80);
  // Leading-zero float literal.
  EXPECT_EQ(Toks[10].getKind(), AsmToken::Real);
  EXPECT_EQ(Toks[10].getString(), "01.5");
}

TEST(AsmLexerArmAsmTest, InvalidBaseLiteralsRejected) {
  EXPECT_EQ(lexAll("16_FF")[0].getKind(), AsmToken::Error);
  EXPECT_EQ(lexAll("10_9")[0].getKind(), AsmToken::Error);
  EXPECT_EQ(lexAll("1_0")[0].getKind(), AsmToken::Error);
  EXPECT_EQ(lexAll("0_0")[0].getKind(), AsmToken::Error);
  EXPECT_EQ(lexAll("2_102")[0].getKind(), AsmToken::Error);
  EXPECT_EQ(lexAll("2_")[0].getKind(), AsmToken::Error);
}

TEST(AsmLexerArmAsmTest, AmpersandOperatorsVsHex) {
  auto Toks = lexAll("3 & 1 && &10");
  ASSERT_GE(Toks.size(), 5u);
  EXPECT_EQ(Toks[0].getKind(), AsmToken::Integer);
  EXPECT_EQ(Toks[1].getKind(), AsmToken::Amp);
  EXPECT_EQ(Toks[2].getKind(), AsmToken::Integer);
  EXPECT_EQ(Toks[3].getKind(), AsmToken::AmpAmp);
  EXPECT_EQ(Toks[4].getKind(), AsmToken::Integer);
  EXPECT_EQ(Toks[4].getIntVal(), 0x10);
}

TEST(AsmLexerArmAsmTest, DollarTokenBoundaries) {
  auto Toks = lexAll("x$reg $var $$");
  ASSERT_GE(Toks.size(), 7u);
  EXPECT_EQ(Toks[0].getKind(), AsmToken::Identifier);
  EXPECT_EQ(Toks[0].getString(), "x");
  EXPECT_EQ(Toks[1].getKind(), AsmToken::Dollar);
  EXPECT_EQ(Toks[2].getKind(), AsmToken::Identifier);
  EXPECT_EQ(Toks[2].getString(), "reg");
  EXPECT_EQ(Toks[3].getKind(), AsmToken::Dollar);
  EXPECT_EQ(Toks[4].getKind(), AsmToken::Identifier);
  EXPECT_EQ(Toks[4].getString(), "var");
  EXPECT_EQ(Toks[5].getKind(), AsmToken::Dollar);
  EXPECT_EQ(Toks[6].getKind(), AsmToken::Dollar);
}

} // namespace
