//===- ArmAsmExprTest.cpp - Unit tests for ARMASM expression evaluator ----===//
//
// Part of the LLVM Project, under the Apache License v2.0 with LLVM Exceptions.
// See https://llvm.org/LICENSE.txt for license information.
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
//
//===----------------------------------------------------------------------===//

#include "ArmAsmExpr.h"
#include "gtest/gtest.h"

using namespace llvm;

namespace {

ArmAsmValue evalOk(StringRef Expr, const ArmAsmExprContext &Ctx = {}) {
  ArmAsmValue Res;
  ArmAsmDiag Diag;
  bool Ok = evaluateArmAsmExpr(Expr, Ctx, Res, Diag);
  EXPECT_TRUE(Ok) << "Failed on '" << Expr.str() << "': A" << Diag.Code << " "
                  << Diag.Message;
  return Res;
}

unsigned evalErr(StringRef Expr, const ArmAsmExprContext &Ctx = {}) {
  ArmAsmValue Res;
  ArmAsmDiag Diag;
  bool Ok = evaluateArmAsmExpr(Expr, Ctx, Res, Diag);
  EXPECT_FALSE(Ok) << "Expected failure on '" << Expr.str() << "'";
  return Diag.Code;
}

TEST(ArmAsmExprTest, NumericAndCharLiterals) {
  EXPECT_EQ(evalOk("010").getArithmetic(), 10);
  EXPECT_EQ(evalOk("2_1010").getArithmetic(), 10);
  EXPECT_EQ(evalOk("8_77").getArithmetic(), 63);
  EXPECT_EQ(evalOk("9_88").getArithmetic(), 80);
  EXPECT_EQ(evalOk("&FF").getArithmetic(), 255);
  EXPECT_EQ(evalOk("0x100").getArithmetic(), 256);
  EXPECT_EQ(evalOk("'A'").getArithmetic(), 65);
  EXPECT_EQ(evalOk("'\\n'").getArithmetic(), '\n');

  EXPECT_EQ(evalErr("16_FF"), 2173u);
  EXPECT_EQ(evalErr("1_0"), 2173u);
  EXPECT_EQ(evalErr("0b1010"), 2173u);
  EXPECT_EQ(evalErr("2_102"), 2173u);
}

TEST(ArmAsmExprTest, PrecedenceMatchesMicrosoftArmAsm64) {
  // Multiplicative > Shift > Additive & Bitwise > Relational > Logical.
  EXPECT_EQ(evalOk("1 + 2 * 3").getArithmetic(), 7);
  EXPECT_EQ(evalOk("2 * 3 :SHL: 1").getArithmetic(), 12);
  EXPECT_EQ(evalOk("1 :SHL: 2 * 3").getArithmetic(), 64);
  EXPECT_EQ(evalOk("8 :SHR: 1 * 2").getArithmetic(), 2);
  EXPECT_EQ(evalOk("1 + 2 :SHL: 3").getArithmetic(), 17);
  EXPECT_EQ(evalOk("1 :SHL: 2 + 3").getArithmetic(), 7);
  EXPECT_EQ(evalOk("1 :OR: 2 :SHL: 1").getArithmetic(), 5);
  EXPECT_EQ(evalOk("3 :AND: 1 :SHL: 1").getArithmetic(), 2);

  // Additive and bitwise operators share one precedence level (left-to-right).
  EXPECT_EQ(evalOk("1 :OR: 2 + 1").getArithmetic(), 4);
  EXPECT_EQ(evalOk("1 + 2 :OR: 4").getArithmetic(), 7);
  EXPECT_EQ(evalOk("1 :OR: 2 :AND: 0").getArithmetic(), 0);
  EXPECT_EQ(evalOk("0 :AND: 2 :OR: 1").getArithmetic(), 1);
  EXPECT_EQ(evalOk("1 :OR: 2 :EOR: 3").getArithmetic(), 0);
  EXPECT_EQ(evalOk("3 :EOR: 2 :OR: 1").getArithmetic(), 1);
  EXPECT_EQ(evalOk("3 :AND: 1 + 1").getArithmetic(), 2);
  EXPECT_EQ(evalOk("1 + 2 :AND: 1").getArithmetic(), 1);

  // Logical operators share one precedence level (left-to-right).
  EXPECT_TRUE(evalOk("{FALSE} :LAND: {TRUE} :LOR: {TRUE}").getLogical());
  EXPECT_FALSE(evalOk("{TRUE} :LOR: {FALSE} :LAND: {FALSE}").getLogical());
  EXPECT_FALSE(evalOk("{TRUE} || {FALSE} && {FALSE}").getLogical());
  EXPECT_TRUE(evalOk("1 = 1 :LAND: 2 = 2").getLogical());
  EXPECT_FALSE(evalOk("{TRUE} :LOR: {TRUE} :LEOR: {TRUE}").getLogical());
}

TEST(ArmAsmExprTest, ShiftsRotatesAndArithmetic) {
  EXPECT_EQ(evalOk("(-1) :SHR: 1").getArithmetic(),
            static_cast<int64_t>(0x7FFFFFFFFFFFFFFFULL));
  EXPECT_EQ(evalOk("1 :SHL: 32").getArithmetic(),
            static_cast<int64_t>(0x100000000ULL));
  // 32-bit rotate semantics matching real armasm64.
  EXPECT_EQ(evalOk("1 :ROR: 1").getArithmetic(),
            static_cast<int64_t>(0x80000000ULL));
  EXPECT_EQ(evalOk("0x80000000 :ROL: 1").getArithmetic(), 1);
  EXPECT_EQ(evalOk(":NOT: 0").getArithmetic(), -1);
  EXPECT_EQ(evalOk("-7 / 2").getArithmetic(), -3);
  EXPECT_EQ(evalOk("-1 :MOD: 3").getArithmetic(), -1);
  EXPECT_EQ(evalErr("10 / 0"), 2107u);
  EXPECT_EQ(evalErr("10 :MOD: 0"), 2107u);

  // C-style aliases also accepted by MS armasm64.
  EXPECT_EQ(evalOk("3 & 1").getArithmetic(), 1);
  EXPECT_EQ(evalOk("1 | 2").getArithmetic(), 3);
  EXPECT_EQ(evalOk("3 ^ 1").getArithmetic(), 2);
  EXPECT_EQ(evalOk("~0").getArithmetic(), -1);
  EXPECT_EQ(evalOk("1 << 4").getArithmetic(), 16);
  EXPECT_EQ(evalOk("16 >> 2").getArithmetic(), 4);
  EXPECT_EQ(evalOk("7 % 3").getArithmetic(), 1);
  EXPECT_TRUE(evalOk("!{FALSE}").getLogical());
}

TEST(ArmAsmExprTest, StringAndFormattingOperators) {
  EXPECT_EQ(evalOk("\"a\" :CC: \"bc\" :LEFT: 2").getString(), "ab");
  EXPECT_EQ(evalOk("\"ab\" :LEFT: 1 :CC: \"c\"").getString(), "ac");
  EXPECT_EQ(evalOk("\"abcdef\" :LEFT: 0").getString(), "");
  EXPECT_EQ(evalOk("\"abcdef\" :LEFT: 99").getString(), "abcdef");
  EXPECT_EQ(evalOk("\"abcdef\" :RIGHT: 2").getString(), "ef");
  EXPECT_EQ(evalOk("\"abcdef\" :RIGHT: 0").getString(), "");
  EXPECT_EQ(evalOk("\"abcdef\" :RIGHT: 99").getString(), "abcdef");
  EXPECT_EQ(evalOk(":LEN: \"hello\"").getArithmetic(), 5);
  EXPECT_EQ(evalOk(":CHR: 65").getString(), "A");
  EXPECT_EQ(evalOk(":STR: 255").getString(), "000000FF");
  EXPECT_EQ(evalOk(":STR: (:NOT: 0)").getString(), "FFFFFFFF");
  EXPECT_EQ(evalOk(":STR: {TRUE}").getString(), "T");
  EXPECT_EQ(evalOk(":STR: {FALSE}").getString(), "F");
  EXPECT_EQ(evalErr(":STR: 0x100000000"), 2209u);

  // Doubled quotes & C escapes vs -noesc.
  EXPECT_EQ(evalOk("\"a\"\"b\"").getString(), "a\"b");
  EXPECT_EQ(evalOk("\"a\\nb\"").getString(), "a\nb");
  ArmAsmExprContext NoEscCtx;
  NoEscCtx.NoEsc = true;
  EXPECT_EQ(evalOk("\"a\\nb\"", NoEscCtx).getString(), "a\\nb");

  // String comparisons.
  EXPECT_TRUE(evalOk("\"abc\" = \"abc\"").getLogical());
  EXPECT_TRUE(evalOk("\"abc\" /= \"abd\"").getLogical());
  EXPECT_TRUE(evalOk("\"abc\" <> \"abd\"").getLogical());
  EXPECT_TRUE(evalOk("\"abc\" != \"abd\"").getLogical());
  EXPECT_TRUE(evalOk("\"abc\" < \"abd\"").getLogical());
}

TEST(ArmAsmExprTest, LogicalTypeCheckingAndRvctRejection) {
  // :LAND: / :LOR: require Logical operands (A2007 on integers).
  EXPECT_EQ(evalErr("0 :LAND: 1"), 2007u);
  EXPECT_EQ(evalErr("1 :LOR: 0"), 2007u);
  EXPECT_EQ(evalErr(":LNOT: 0"), 2007u);

  // RVCT-only operators explicitly rejected with A2173.
  EXPECT_EQ(evalErr(":LOWERCASE: \"ABC\""), 2173u);
  EXPECT_EQ(evalErr(":UPPERCASE: \"abc\""), 2173u);
  EXPECT_EQ(evalErr(":REVERSE_CC: \"eq\""), 2173u);
  EXPECT_EQ(evalErr(":CC_ENCODING: \"eq\""), 2173u);
}

TEST(ArmAsmExprTest, BuiltinsRconstBaseIndexAndSymbolSize) {
  ArmAsmExprContext Ctx;
  Ctx.Is64Bit = true;
  Ctx.ArmAsmVersion = 144000000;
  Ctx.CodeSize = 32;
  Ctx.Config = 32;
  Ctx.AreaName = ".text";
  Ctx.LineNum = 42;
  Ctx.LookupSymbol = [](StringRef Name) -> std::optional<ArmAsmValue> {
    if (Name == "fld2")
      return ArmAsmValue::makeRegisterRelative("x19", 24, 19);
    if (Name == "foo@4")
      return ArmAsmValue::makeArithmetic(77);
    return std::nullopt;
  };
  Ctx.IsDefined = [](StringRef Name) { return Name == "fld2"; };
  Ctx.LookupSymbolSize = [](StringRef Name) -> std::optional<int64_t> {
    if (Name == "dat1")
      return 12;
    return std::nullopt;
  };

  EXPECT_EQ(evalOk("{ARMASM_VERSION}", Ctx).getArithmetic(), 144000000);
  EXPECT_EQ(evalOk("{CODESIZE}", Ctx).getArithmetic(), 32);
  EXPECT_EQ(evalOk("{AREANAME}", Ctx).getString(), ".text");
  EXPECT_EQ(evalOk("{LINENUM}", Ctx).getArithmetic(), 42);
  EXPECT_EQ(evalOk("|foo@4|", Ctx).getArithmetic(), 77);
  EXPECT_TRUE(evalOk(":DEF: fld2", Ctx).getLogical());
  EXPECT_FALSE(evalOk(":DEF: missing", Ctx).getLogical());
  EXPECT_EQ(evalOk(":BASE: fld2", Ctx).getArithmetic(), 19);
  EXPECT_EQ(evalOk(":INDEX: fld2", Ctx).getArithmetic(), 24);
  EXPECT_EQ(evalOk("?dat1", Ctx).getArithmetic(), 12);
  EXPECT_EQ(evalErr("?fld2", Ctx), 2007u);

  // :RCONST: on AArch64 (including xzr=32, sp=31, lr=30, fp=29).
  EXPECT_EQ(evalOk(":RCONST: x0", Ctx).getArithmetic(), 0);
  EXPECT_EQ(evalOk(":RCONST: fp", Ctx).getArithmetic(), 29);
  EXPECT_EQ(evalOk(":RCONST: lr", Ctx).getArithmetic(), 30);
  EXPECT_EQ(evalOk(":RCONST: sp", Ctx).getArithmetic(), 31);
  EXPECT_EQ(evalOk(":RCONST: xzr", Ctx).getArithmetic(), 32);
  EXPECT_EQ(evalOk(":RCONST: wzr", Ctx).getArithmetic(), 32);
  EXPECT_EQ(evalOk(":RCONST: d5", Ctx).getArithmetic(), 5);
  EXPECT_EQ(evalErr(":RCONST: v0", Ctx), 2005u);
  EXPECT_EQ(evalErr(":RCONST: b1", Ctx), 2005u);

  // :RCONST: on ARM32.
  ArmAsmExprContext Ctx32;
  Ctx32.Is64Bit = false;
  EXPECT_EQ(evalOk(":RCONST: r0", Ctx32).getArithmetic(), 0);
  EXPECT_EQ(evalOk(":RCONST: sp", Ctx32).getArithmetic(), 13);
  EXPECT_EQ(evalOk(":RCONST: lr", Ctx32).getArithmetic(), 14);
  EXPECT_EQ(evalOk(":RCONST: pc", Ctx32).getArithmetic(), 15);
  EXPECT_EQ(evalOk(":RCONST: q15", Ctx32).getArithmetic(), 15);
}

TEST(ArmAsmExprTest, VariableTableAndDollarExpansion) {
  ArmAsmVarTable Vars;
  ASSERT_TRUE(Vars.declareGlobal("ga", ArmAsmValue::Kind::Arithmetic));
  ASSERT_TRUE(Vars.declareGlobal("gs", ArmAsmValue::Kind::String));
  ASSERT_TRUE(Vars.declareGlobal("gl", ArmAsmValue::Kind::Logical));
  ASSERT_TRUE(Vars.setVar("ga", ArmAsmValue::makeArithmetic(15)));
  ASSERT_TRUE(Vars.setVar("gs", ArmAsmValue::makeString("hi")));
  ASSERT_TRUE(Vars.setVar("gl", ArmAsmValue::makeLogical(true)));

  // Re-declaring a global resets it to its default value (0).
  ASSERT_TRUE(Vars.declareGlobal("resetme", ArmAsmValue::Kind::Arithmetic));
  ASSERT_TRUE(Vars.setVar("resetme", ArmAsmValue::makeArithmetic(42)));
  ASSERT_TRUE(Vars.declareGlobal("resetme", ArmAsmValue::Kind::Arithmetic));
  EXPECT_EQ(Vars.lookupVar("resetme")->getArithmetic(), 0);

  // Nested local scopes do not see outer macro locals.
  Vars.pushScope();
  ASSERT_TRUE(Vars.declareLocal("outer_lcl", ArmAsmValue::Kind::Arithmetic));
  ASSERT_TRUE(Vars.setVar("outer_lcl", ArmAsmValue::makeArithmetic(7)));
  EXPECT_EQ(Vars.lookupVar("outer_lcl")->getArithmetic(), 7);
  Vars.pushScope();
  EXPECT_FALSE(Vars.lookupVar("outer_lcl").has_value());
  EXPECT_EQ(Vars.lookupVar("ga")->getArithmetic(), 15);
  Vars.popScope();
  EXPECT_EQ(Vars.lookupVar("outer_lcl")->getArithmetic(), 7);
  Vars.popScope();

  // $var expansion inside "..." and bare tokens, untouched in |...| and ;
  std::string Out;
  ArmAsmDiag Diag;
  StringMap<std::string> Params;
  Params["reg"] = "x0";
  ASSERT_TRUE(expandArmAsmVariables(
      "    mov $reg, #0 ; $undef_in_comment", Vars, &Params, Out, Diag));
  EXPECT_EQ(Out, "    mov x0, #0 ; $undef_in_comment");

  ASSERT_TRUE(expandArmAsmVariables(
      "    INFO 0, \"in_str=$ga.$gs.$gl.$$\"", Vars, nullptr, Out, Diag));
  EXPECT_EQ(Out, "    INFO 0, \"in_str=0000000FhiT$\"");

  // Bar-quoted identifiers do NOT undergo $var substitution.
  ASSERT_TRUE(expandArmAsmVariables("    AREA |.text$ga|, CODE", Vars, nullptr,
                                    Out, Diag));
  EXPECT_EQ(Out, "    AREA |.text$ga|, CODE");

  // Undefined $var in string -> A2134; outside string -> A2013.
  EXPECT_FALSE(
      expandArmAsmVariables("    INFO 0, \"$nope\"", Vars, nullptr, Out, Diag));
  EXPECT_EQ(Diag.Code, 2134u);

  EXPECT_FALSE(
      expandArmAsmVariables("    DCD $nope", Vars, nullptr, Out, Diag));
  EXPECT_EQ(Diag.Code, 2013u);

  // Macro parameter substitution happens before $$ unescaping inside quotes.
  Params["AreaName"] = "|.text$$mn$$21|";
  ASSERT_TRUE(expandArmAsmVariables("A   SETS \"$AreaName\"", Vars, &Params,
                                    Out, Diag));
  EXPECT_EQ(Out, "A   SETS \"|.text$mn$21|\"");
  // Literal $$ in macro body is preserved across param substitution, then
  // collapsed to a single $.
  ASSERT_TRUE(expandArmAsmVariables("B   SETS \"$$AreaName\"", Vars, &Params,
                                    Out, Diag));
  EXPECT_EQ(Out, "B   SETS \"$AreaName\"");
  // Unquoted bar-protected macro argument preserves $$ for nested macro calls.
  ASSERT_TRUE(expandArmAsmVariables("    INNER $AreaName", Vars, &Params, Out,
                                    Diag));
  EXPECT_EQ(Out, "    INNER |.text$$mn$$21|");
  // Single $ inside substituted parameter inside quotes fails with A2134.
  Params["BadArea"] = "|.text$mn$21|";
  EXPECT_FALSE(expandArmAsmVariables("A   SETS \"$BadArea\"", Vars, &Params,
                                     Out, Diag));
  EXPECT_EQ(Diag.Code, 2134u);
}

TEST(ArmAsmExprTest, UnsignedRelationalDepthGuardEscapesAndRconst) {
  // Arithmetic relational comparisons are unsigned (uint64_t).
  EXPECT_FALSE(evalOk("-1 < 1").getLogical());
  EXPECT_TRUE(evalOk("-1 > 1").getLogical());
  EXPECT_FALSE(evalOk("0xFFFFFFFFFFFFFFFF < 0").getLogical());
  EXPECT_TRUE(evalOk("0xFFFFFFFFFFFFFFFF >= 0").getLogical());

  // Logical operands only support '=' / '==', not '/=', '!=', '<>'.
  EXPECT_FALSE(evalOk("{TRUE} = {FALSE}").getLogical());
  EXPECT_EQ(evalErr("{TRUE} /= {FALSE}"), 2007u);
  EXPECT_EQ(evalErr("{TRUE} != {FALSE}"), 2007u);
  EXPECT_EQ(evalErr("{TRUE} <> {FALSE}"), 2007u);

  // Recursion depth guard prevents stack overflow on deeply nested expressions.
  std::string Deep(600, '(');
  Deep += "1";
  Deep.append(600, ')');
  EXPECT_EQ(evalErr(Deep), 2173u);

  // Octal and greedy hex C-style escapes.
  EXPECT_EQ(evalOk("\"a\\012c\"").getString(), "a\nc");
  EXPECT_EQ(evalOk("'\\012'").getArithmetic(), 10);
  EXPECT_EQ(evalOk("\"a\\x42g\"").getString(), "aBg");
  EXPECT_EQ(evalErr("\"a\\x42c\""), 2167u);
  EXPECT_EQ(evalErr("\"a\\x0042\""), 2167u);

  // :RCONST: wsp/x31/w31 and :CHR: truncation warning A4001.
  ArmAsmExprContext Ctx;
  Ctx.Is64Bit = true;
  unsigned WarnCode = 0;
  Ctx.EmitWarning = [&](unsigned Code, StringRef) { WarnCode = Code; };
  EXPECT_EQ(evalOk(":RCONST: wsp", Ctx).getArithmetic(), 31);
  EXPECT_EQ(evalOk(":RCONST: x31", Ctx).getArithmetic(), 33);
  EXPECT_EQ(evalOk(":RCONST: w31", Ctx).getArithmetic(), 33);
  EXPECT_EQ(evalOk(":CHR: (-1)", Ctx).getString(), std::string(1, '\xFF'));
  EXPECT_EQ(WarnCode, 0u);
  EXPECT_EQ(evalOk(":CHR: 256", Ctx).getString(), std::string(1, '\0'));
  EXPECT_EQ(WarnCode, 4001u);
}

} // namespace
