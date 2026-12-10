//===--- Alpha.cpp - Implement Alpha target feature support ---------------===//
//
// Part of the LLVM Project, under the Apache License v2.0 with LLVM Exceptions.
// See https://llvm.org/LICENSE.txt for license information.
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
//
//===----------------------------------------------------------------------===//

#include "Alpha.h"
#include "clang/Basic/LangOptions.h"
#include "clang/Basic/MacroBuilder.h"
#include "clang/Basic/TargetBuiltins.h"
#include "llvm/ADT/StringSwitch.h"

using namespace clang;
using namespace clang::targets;

static constexpr int NumBuiltins =
    clang::Alpha::LastTSBuiltin - Builtin::FirstTSBuiltin;

#define GET_BUILTIN_STR_TABLE
#include "clang/Basic/BuiltinsAlpha.inc"
#undef GET_BUILTIN_STR_TABLE

static constexpr Builtin::Info BuiltinInfos[] = {
#define GET_BUILTIN_INFOS
#include "clang/Basic/BuiltinsAlpha.inc"
#undef GET_BUILTIN_INFOS
};
static_assert(std::size(BuiltinInfos) == NumBuiltins);

const char *const AlphaTargetInfo::GCCRegNames[] = {
    "$0",   "$1",   "$2",   "$3",   "$4",   "$5",   "$6",   "$7",
    "$8",   "$9",   "$10",  "$11",  "$12",  "$13",  "$14",  "$15",
    "$16",  "$17",  "$18",  "$19",  "$20",  "$21",  "$22",  "$23",
    "$24",  "$25",  "$26",  "$27",  "$28",  "$29",  "$30",  "$31",
    "$f0",  "$f1",  "$f2",  "$f3",  "$f4",  "$f5",  "$f6",  "$f7",
    "$f8",  "$f9",  "$f10", "$f11", "$f12", "$f13", "$f14", "$f15",
    "$f16", "$f17", "$f18", "$f19", "$f20", "$f21", "$f22", "$f23",
    "$f24", "$f25", "$f26", "$f27", "$f28", "$f29", "$f30", "$f31"};

const TargetInfo::GCCRegAlias AlphaTargetInfo::GCCRegAliases[] = {
    {{"v0", "$v0"}, "$0"},
    {{"t0", "$t0"}, "$1"},
    {{"t1", "$t1"}, "$2"},
    {{"t2", "$t2"}, "$3"},
    {{"t3", "$t3"}, "$4"},
    {{"t4", "$t4"}, "$5"},
    {{"t5", "$t5"}, "$6"},
    {{"t6", "$t6"}, "$7"},
    {{"t7", "$t7"}, "$8"},
    {{"s0", "$s0"}, "$9"},
    {{"s1", "$s1"}, "$10"},
    {{"s2", "$s2"}, "$11"},
    {{"s3", "$s3"}, "$12"},
    {{"s4", "$s4"}, "$13"},
    {{"s5", "$s5"}, "$14"},
    {{"fp", "$fp", "s6", "$s6"}, "$15"},
    {{"a0", "$a0"}, "$16"},
    {{"a1", "$a1"}, "$17"},
    {{"a2", "$a2"}, "$18"},
    {{"a3", "$a3"}, "$19"},
    {{"a4", "$a4"}, "$20"},
    {{"a5", "$a5"}, "$21"},
    {{"t8", "$t8"}, "$22"},
    {{"t9", "$t9"}, "$23"},
    {{"t10", "$t10"}, "$24"},
    {{"t11", "$t11"}, "$25"},
    {{"ra", "$ra"}, "$26"},
    {{"pv", "$pv", "t12", "$t12"}, "$27"},
    {{"at", "$at", "AT", "$AT"}, "$28"},
    {{"gp", "$gp"}, "$29"},
    {{"sp", "$sp"}, "$30"},
    {{"zero", "$zero"}, "$31"}};

ArrayRef<const char *> AlphaTargetInfo::getGCCRegNames() const {
  return llvm::ArrayRef(GCCRegNames);
}

ArrayRef<TargetInfo::GCCRegAlias> AlphaTargetInfo::getGCCRegAliases() const {
  return llvm::ArrayRef(GCCRegAliases);
}

static constexpr llvm::StringLiteral ValidCPUNames[] = {
    {"generic"}, {"ev4"},     {"21064"},  {"21066"},  {"21068"},
    {"ev45"},    {"21064a"},  {"21066a"}, {"21068a"}, {"ev5"},
    {"21164"},   {"ev56"},    {"21164a"}, {"pca56"},  {"21164pc"},
    {"pca57"},   {"ev6"},     {"21264"},  {"ev67"},   {"21264a"},
    {"ev68"},    {"21264b"},  {"21264c"}, {"21264d"}, {"ev68a"},
    {"ev68al"},  {"ev68cb"},  {"ev68dc"}, {"ev7"},    {"21364"},
    {"ev79"},    {"ev8"},     {"21464"}};

static StringRef canonicalizeAlphaCPU(StringRef Name) {
  return llvm::StringSwitch<StringRef>(Name)
      .Case("generic", "generic")
      .Cases({"ev4", "21064", "21066", "21068"}, "ev4")
      .Cases({"ev45", "21064a", "21066a", "21068a"}, "ev45")
      .Cases({"ev5", "21164"}, "ev5")
      .Cases({"ev56", "21164a"}, "ev56")
      .Cases({"pca56", "21164pc", "pca57"}, "pca56")
      .Cases({"ev6", "21264"}, "ev6")
      .Cases({"ev67", "21264a"}, "ev67")
      .Cases({"ev68", "21264b", "21264c", "21264d", "ev68a", "ev68al",
              "ev68cb", "ev68dc"},
             "ev68")
      .Cases({"ev7", "21364", "ev79"}, "ev7")
      .Cases({"ev8", "21464"}, "ev8")
      .Default("");
}

bool AlphaTargetInfo::isValidCPUName(StringRef Name) const {
  return llvm::is_contained(ValidCPUNames, Name);
}

void AlphaTargetInfo::fillValidCPUList(SmallVectorImpl<StringRef> &Values) const {
  Values.append(std::begin(ValidCPUNames), std::end(ValidCPUNames));
}

llvm::SmallVector<Builtin::InfosShard>
AlphaTargetInfo::getTargetBuiltins() const {
  return {{&BuiltinStrings, BuiltinInfos}};
}

bool AlphaTargetInfo::initFeatureMap(
    llvm::StringMap<bool> &Features, DiagnosticsEngine &Diags, StringRef CPU,
    const std::vector<std::string> &FeaturesVec) const {
  StringRef Canon = canonicalizeAlphaCPU(CPU);
  if (Canon == "ev56" || Canon == "pca56" || Canon == "ev6" ||
      Canon == "ev67" || Canon == "ev68" || Canon == "ev7" || Canon == "ev8")
    Features["bwx"] = true;
  if (Canon == "pca56" || Canon == "ev6" || Canon == "ev67" ||
      Canon == "ev68" || Canon == "ev7" || Canon == "ev8")
    Features["max"] = true;
  if (Canon == "ev6" || Canon == "ev67" || Canon == "ev68" || Canon == "ev7" ||
      Canon == "ev8")
    Features["fix"] = true;
  if (Canon == "ev67" || Canon == "ev68" || Canon == "ev7" || Canon == "ev8")
    Features["cix"] = true;
  return TargetInfo::initFeatureMap(Features, Diags, CPU, FeaturesVec);
}

bool AlphaTargetInfo::handleTargetFeatures(std::vector<std::string> &Features,
                                           DiagnosticsEngine &Diags) {
  StringRef Canon = canonicalizeAlphaCPU(CPU);
  HasBWX = (Canon == "ev56" || Canon == "pca56" || Canon == "ev6" ||
            Canon == "ev67" || Canon == "ev68" || Canon == "ev7" ||
            Canon == "ev8");
  HasMAX = (Canon == "pca56" || Canon == "ev6" || Canon == "ev67" ||
            Canon == "ev68" || Canon == "ev7" || Canon == "ev8");
  HasFIX = (Canon == "ev6" || Canon == "ev67" || Canon == "ev68" ||
            Canon == "ev7" || Canon == "ev8");
  HasCIX =
      (Canon == "ev67" || Canon == "ev68" || Canon == "ev7" || Canon == "ev8");
  IsTASO = false;

  for (const auto &Feature : Features) {
    if (Feature == "+bwx")
      HasBWX = true;
    else if (Feature == "-bwx")
      HasBWX = false;
    else if (Feature == "+cix")
      HasCIX = true;
    else if (Feature == "-cix")
      HasCIX = false;
    else if (Feature == "+fix")
      HasFIX = true;
    else if (Feature == "-fix")
      HasFIX = false;
    else if (Feature == "+max" || Feature == "+mvi")
      HasMAX = true;
    else if (Feature == "-max" || Feature == "-mvi")
      HasMAX = false;
    else if (Feature == "+taso")
      IsTASO = true;
    else if (Feature == "-taso")
      IsTASO = false;
  }
  return true;
}

bool AlphaTargetInfo::hasFeature(StringRef Feature) const {
  return llvm::StringSwitch<bool>(Feature)
      .Case("alpha", true)
      .Case("bwx", HasBWX)
      .Case("cix", HasCIX)
      .Case("fix", HasFIX)
      .Cases({"max", "mvi"}, HasMAX)
      .Case("taso", IsTASO)
      .Default(false);
}

bool AlphaTargetInfo::validateAsmConstraint(
    const char *&Name, TargetInfo::ConstraintInfo &Info) const {
  switch (*Name) {
  default:
    return false;
  case 'r': // General-purpose integer register
  case 'f': // Floating-point register
    Info.setAllowsRegister();
    return true;
  case 'I': // 8-bit unsigned integer constant [0, 255]
  case 'N': // 8-bit unsigned integer constant [0, 255] (inverted ops)
    Info.setRequiresImmediate(0, 255);
    return true;
  case 'J': // Integer constant zero
    Info.setRequiresImmediate(0);
    return true;
  case 'K': // 16-bit signed integer constant [-32768, 32767]
    Info.setRequiresImmediate(-32768, 32767);
    return true;
  case 'L': // 32-bit signed constant with low 16 bits zero (ldah)
  case 'M': // Constant valid for zap/zapnot mask
    Info.setRequiresImmediate();
    return true;
  case 'O': // Negated 8-bit unsigned constant [-255, 0]
    Info.setRequiresImmediate(-255, 0);
    return true;
  }
}

void AlphaTargetInfo::getTargetDefines(const LangOptions &Opts,
                                       MacroBuilder &Builder) const {
  Builder.defineMacro("__alpha");
  Builder.defineMacro("__alpha__");

  StringRef Canon = canonicalizeAlphaCPU(CPU);
  if (Canon == "ev4" || Canon == "ev45") {
    Builder.defineMacro("__alpha_ev4__");
  } else if (Canon == "ev5" || Canon == "ev56" || Canon == "pca56") {
    Builder.defineMacro("__alpha_ev5__");
  } else if (Canon == "ev6" || Canon == "ev67" || Canon == "ev68") {
    Builder.defineMacro("__alpha_ev6__");
  } else if (Canon == "ev7") {
    Builder.defineMacro("__alpha_ev6__");
    Builder.defineMacro("__alpha_ev7__");
  } else if (Canon == "ev8") {
    Builder.defineMacro("__alpha_ev6__");
    Builder.defineMacro("__alpha_ev7__");
    Builder.defineMacro("__alpha_ev8__");
  }

  if (HasBWX)
    Builder.defineMacro("__alpha_bwx__");
  if (HasCIX)
    Builder.defineMacro("__alpha_cix__");
  if (HasFIX)
    Builder.defineMacro("__alpha_fix__");
  if (HasMAX)
    Builder.defineMacro("__alpha_max__");

  if (Opts.AlphaXTasoShort)
    Builder.defineMacro("__INITIAL_POINTER_SIZE", "32");
  else if (Opts.AlphaXTaso)
    Builder.defineMacro("__INITIAL_POINTER_SIZE", "64");
}
