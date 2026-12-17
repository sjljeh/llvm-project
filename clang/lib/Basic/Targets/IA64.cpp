//===--- IA64.cpp - Implement IA-64 target feature support ----------------===//
//
// Part of the LLVM Project, under the Apache License v2.0 with LLVM Exceptions.
// See https://llvm.org/LICENSE.txt for license information.
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
//
//===----------------------------------------------------------------------===//

#include "IA64.h"
#include "clang/Basic/LangOptions.h"
#include "clang/Basic/MacroBuilder.h"
#include "clang/Basic/TargetBuiltins.h"
#include "llvm/ADT/StringSwitch.h"

using namespace clang;
using namespace clang::targets;

static constexpr int NumBuiltins =
    clang::IA64::LastTSBuiltin - Builtin::FirstTSBuiltin;

#define GET_BUILTIN_STR_TABLE
#include "clang/Basic/BuiltinsIA64.inc"
#undef GET_BUILTIN_STR_TABLE

static constexpr Builtin::Info BuiltinInfos[] = {
#define GET_BUILTIN_INFOS
#include "clang/Basic/BuiltinsIA64.inc"
#undef GET_BUILTIN_INFOS
};
static_assert(std::size(BuiltinInfos) == NumBuiltins);

const char *const IA64TargetInfo::GCCRegNames[] = {
    // General registers r0..r127
    "r0",   "r1",   "r2",   "r3",   "r4",   "r5",   "r6",   "r7",
    "r8",   "r9",   "r10",  "r11",  "r12",  "r13",  "r14",  "r15",
    "r16",  "r17",  "r18",  "r19",  "r20",  "r21",  "r22",  "r23",
    "r24",  "r25",  "r26",  "r27",  "r28",  "r29",  "r30",  "r31",
    "r32",  "r33",  "r34",  "r35",  "r36",  "r37",  "r38",  "r39",
    "r40",  "r41",  "r42",  "r43",  "r44",  "r45",  "r46",  "r47",
    "r48",  "r49",  "r50",  "r51",  "r52",  "r53",  "r54",  "r55",
    "r56",  "r57",  "r58",  "r59",  "r60",  "r61",  "r62",  "r63",
    "r64",  "r65",  "r66",  "r67",  "r68",  "r69",  "r70",  "r71",
    "r72",  "r73",  "r74",  "r75",  "r76",  "r77",  "r78",  "r79",
    "r80",  "r81",  "r82",  "r83",  "r84",  "r85",  "r86",  "r87",
    "r88",  "r89",  "r90",  "r91",  "r92",  "r93",  "r94",  "r95",
    "r96",  "r97",  "r98",  "r99",  "r100", "r101", "r102", "r103",
    "r104", "r105", "r106", "r107", "r108", "r109", "r110", "r111",
    "r112", "r113", "r114", "r115", "r116", "r117", "r118", "r119",
    "r120", "r121", "r122", "r123", "r124", "r125", "r126", "r127",
    // Floating-point registers f0..f127
    "f0",   "f1",   "f2",   "f3",   "f4",   "f5",   "f6",   "f7",
    "f8",   "f9",   "f10",  "f11",  "f12",  "f13",  "f14",  "f15",
    "f16",  "f17",  "f18",  "f19",  "f20",  "f21",  "f22",  "f23",
    "f24",  "f25",  "f26",  "f27",  "f28",  "f29",  "f30",  "f31",
    "f32",  "f33",  "f34",  "f35",  "f36",  "f37",  "f38",  "f39",
    "f40",  "f41",  "f42",  "f43",  "f44",  "f45",  "f46",  "f47",
    "f48",  "f49",  "f50",  "f51",  "f52",  "f53",  "f54",  "f55",
    "f56",  "f57",  "f58",  "f59",  "f60",  "f61",  "f62",  "f63",
    "f64",  "f65",  "f66",  "f67",  "f68",  "f69",  "f70",  "f71",
    "f72",  "f73",  "f74",  "f75",  "f76",  "f77",  "f78",  "f79",
    "f80",  "f81",  "f82",  "f83",  "f84",  "f85",  "f86",  "f87",
    "f88",  "f89",  "f90",  "f91",  "f92",  "f93",  "f94",  "f95",
    "f96",  "f97",  "f98",  "f99",  "f100", "f101", "f102", "f103",
    "f104", "f105", "f106", "f107", "f108", "f109", "f110", "f111",
    "f112", "f113", "f114", "f115", "f116", "f117", "f118", "f119",
    "f120", "f121", "f122", "f123", "f124", "f125", "f126", "f127",
    // Predicate registers p0..p63
    "p0",   "p1",   "p2",   "p3",   "p4",   "p5",   "p6",   "p7",
    "p8",   "p9",   "p10",  "p11",  "p12",  "p13",  "p14",  "p15",
    "p16",  "p17",  "p18",  "p19",  "p20",  "p21",  "p22",  "p23",
    "p24",  "p25",  "p26",  "p27",  "p28",  "p29",  "p30",  "p31",
    "p32",  "p33",  "p34",  "p35",  "p36",  "p37",  "p38",  "p39",
    "p40",  "p41",  "p42",  "p43",  "p44",  "p45",  "p46",  "p47",
    "p48",  "p49",  "p50",  "p51",  "p52",  "p53",  "p54",  "p55",
    "p56",  "p57",  "p58",  "p59",  "p60",  "p61",  "p62",  "p63",
    // Branch registers b0..b7
    "b0",   "b1",   "b2",   "b3",   "b4",   "b5",   "b6",   "b7",
    // Application registers ar0..ar127
    "ar0",   "ar1",   "ar2",   "ar3",   "ar4",   "ar5",   "ar6",   "ar7",
    "ar8",   "ar9",   "ar10",  "ar11",  "ar12",  "ar13",  "ar14",  "ar15",
    "ar16",  "ar17",  "ar18",  "ar19",  "ar20",  "ar21",  "ar22",  "ar23",
    "ar24",  "ar25",  "ar26",  "ar27",  "ar28",  "ar29",  "ar30",  "ar31",
    "ar32",  "ar33",  "ar34",  "ar35",  "ar36",  "ar37",  "ar38",  "ar39",
    "ar40",  "ar41",  "ar42",  "ar43",  "ar44",  "ar45",  "ar46",  "ar47",
    "ar48",  "ar49",  "ar50",  "ar51",  "ar52",  "ar53",  "ar54",  "ar55",
    "ar56",  "ar57",  "ar58",  "ar59",  "ar60",  "ar61",  "ar62",  "ar63",
    "ar64",  "ar65",  "ar66",  "ar67",  "ar68",  "ar69",  "ar70",  "ar71",
    "ar72",  "ar73",  "ar74",  "ar75",  "ar76",  "ar77",  "ar78",  "ar79",
    "ar80",  "ar81",  "ar82",  "ar83",  "ar84",  "ar85",  "ar86",  "ar87",
    "ar88",  "ar89",  "ar90",  "ar91",  "ar92",  "ar93",  "ar94",  "ar95",
    "ar96",  "ar97",  "ar98",  "ar99",  "ar100", "ar101", "ar102", "ar103",
    "ar104", "ar105", "ar106", "ar107", "ar108", "ar109", "ar110", "ar111",
    "ar112", "ar113", "ar114", "ar115", "ar116", "ar117", "ar118", "ar119",
    "ar120", "ar121", "ar122", "ar123", "ar124", "ar125", "ar126", "ar127"};

const TargetInfo::GCCRegAlias IA64TargetInfo::GCCRegAliases[] = {
    {{"gp"}, "r1"},
    {{"ret0"}, "r8"},
    {{"ret1"}, "r9"},
    {{"ret2"}, "r10"},
    {{"ret3"}, "r11"},
    {{"sp"}, "r12"},
    {{"tp"}, "r13"},
    {{"in0"}, "r32"},
    {{"in1"}, "r33"},
    {{"in2"}, "r34"},
    {{"in3"}, "r35"},
    {{"in4"}, "r36"},
    {{"in5"}, "r37"},
    {{"in6"}, "r38"},
    {{"in7"}, "r39"},
    {{"farg0", "fret0"}, "f8"},
    {{"farg1", "fret1"}, "f9"},
    {{"farg2", "fret2"}, "f10"},
    {{"farg3", "fret3"}, "f11"},
    {{"farg4", "fret4"}, "f12"},
    {{"farg5", "fret5"}, "f13"},
    {{"farg6", "fret6"}, "f14"},
    {{"farg7", "fret7"}, "f15"},
    {{"rp"}, "b0"},
    {{"ar.k0"}, "ar0"},
    {{"ar.k1"}, "ar1"},
    {{"ar.k2"}, "ar2"},
    {{"ar.k3"}, "ar3"},
    {{"ar.k4"}, "ar4"},
    {{"ar.k5"}, "ar5"},
    {{"ar.k6"}, "ar6"},
    {{"ar.k7"}, "ar7"},
    {{"ar.rsc"}, "ar16"},
    {{"ar.bsp"}, "ar17"},
    {{"ar.bspstore"}, "ar18"},
    {{"ar.rnat"}, "ar19"},
    {{"ar.fcr"}, "ar21"},
    {{"ar.eflag"}, "ar24"},
    {{"ar.csd"}, "ar25"},
    {{"ar.ssd"}, "ar26"},
    {{"ar.cflg"}, "ar27"},
    {{"ar.fsr"}, "ar28"},
    {{"ar.fir"}, "ar29"},
    {{"ar.fdr"}, "ar30"},
    {{"ar.ccv"}, "ar32"},
    {{"ar.unat"}, "ar36"},
    {{"ar.fpsr"}, "ar40"},
    {{"ar.itc"}, "ar44"},
    {{"ar.ruc"}, "ar45"},
    {{"ar.pfs"}, "ar64"},
    {{"ar.lc"}, "ar65"},
    {{"ar.ec"}, "ar66"}};

ArrayRef<const char *> IA64TargetInfo::getGCCRegNames() const {
  return llvm::ArrayRef(GCCRegNames);
}

ArrayRef<TargetInfo::GCCRegAlias> IA64TargetInfo::getGCCRegAliases() const {
  return llvm::ArrayRef(GCCRegAliases);
}

static constexpr llvm::StringLiteral ValidCPUNames[] = {
    {"generic"},        {"itanium"},   {"itanium1"}, {"merced"},
    {"itanium2"},       {"mckinley"},  {"madison"},  {"montecito"},
    {"montvale"},       {"itanium2-p9000"}, {"tukwila"}, {"poulson"},
    {"kittson"}};

StringRef IA64TargetInfo::canonicalizeCPU(StringRef Name) {
  return llvm::StringSwitch<StringRef>(Name.lower())
      .Cases({"itanium", "itanium1", "merced"}, "itanium1")
      .Cases({"", "generic", "itanium2", "mckinley", "madison"}, "itanium2")
      .Cases({"montecito", "montvale", "itanium2-p9000"}, "montecito")
      .Case("tukwila", "tukwila")
      .Cases({"poulson", "kittson"}, "poulson")
      .Default("");
}

bool IA64TargetInfo::isValidCPUName(StringRef Name) const {
  return !Name.empty() && !canonicalizeCPU(Name).empty();
}

void IA64TargetInfo::fillValidCPUList(SmallVectorImpl<StringRef> &Values) const {
  Values.append(std::begin(ValidCPUNames), std::end(ValidCPUNames));
}

llvm::SmallVector<Builtin::InfosShard>
IA64TargetInfo::getTargetBuiltins() const {
  return {{&BuiltinStrings, BuiltinInfos}};
}

bool IA64TargetInfo::initFeatureMap(
    llvm::StringMap<bool> &Features, DiagnosticsEngine &Diags, StringRef CPU,
    const std::vector<std::string> &FeaturesVec) const {
  StringRef Canon = canonicalizeCPU(CPU);
  Features["volatile-asm-stop"] = true;
  if (Canon == "itanium2" || Canon == "montecito" || Canon == "tukwila" ||
      Canon == "poulson")
    Features["brlong"] = true;
  if (Canon == "montecito" || Canon == "tukwila" || Canon == "poulson") {
    Features["cmp8xchg16"] = true;
    Features["hint-pause"] = true;
  }
  if (Canon == "poulson")
    Features["poulson"] = true;

  return TargetInfo::initFeatureMap(Features, Diags, CPU, FeaturesVec);
}

bool IA64TargetInfo::handleTargetFeatures(std::vector<std::string> &Features,
                                          DiagnosticsEngine &Diags) {
  StringRef Canon = canonicalizeCPU(CPU);
  HasBrLong = (Canon == "itanium2" || Canon == "montecito" ||
               Canon == "tukwila" || Canon == "poulson");
  HasCmp8Xchg16 =
      (Canon == "montecito" || Canon == "tukwila" || Canon == "poulson");
  HasHintPause =
      (Canon == "montecito" || Canon == "tukwila" || Canon == "poulson");
  HasPoulson = (Canon == "poulson");
  HasConstantGP = false;
  HasAutoPIC = false;
  HasVolatileAsmStop = true;
  HasReserveF32F127 = false;

  for (const auto &Feature : Features) {
    if (Feature == "+brlong" || Feature == "+br-long")
      HasBrLong = true;
    else if (Feature == "-brlong" || Feature == "-br-long")
      HasBrLong = false;
    else if (Feature == "+cmp8xchg16")
      HasCmp8Xchg16 = true;
    else if (Feature == "-cmp8xchg16")
      HasCmp8Xchg16 = false;
    else if (Feature == "+hint-pause")
      HasHintPause = true;
    else if (Feature == "-hint-pause")
      HasHintPause = false;
    else if (Feature == "+poulson")
      HasPoulson = true;
    else if (Feature == "-poulson")
      HasPoulson = false;
    else if (Feature == "+constant-gp")
      HasConstantGP = true;
    else if (Feature == "-constant-gp")
      HasConstantGP = false;
    else if (Feature == "+auto-pic")
      HasAutoPIC = true;
    else if (Feature == "-auto-pic")
      HasAutoPIC = false;
    else if (Feature == "+volatile-asm-stop")
      HasVolatileAsmStop = true;
    else if (Feature == "-volatile-asm-stop")
      HasVolatileAsmStop = false;
    else if (Feature == "+reserve-f32-f127")
      HasReserveF32F127 = true;
    else if (Feature == "-reserve-f32-f127")
      HasReserveF32F127 = false;
  }

  // Keep inline atomic width at 64 bits to match IA64ISelLowering's
  // setMaxAtomicSizeInBitsSupported(64). Note also that IA-64's cmp8xchg16
  // instruction compares only 8 bytes (against ar.ccv) while exchanging 16
  // bytes, so it cannot implement a general 128-bit compare-and-swap.
  MaxAtomicInlineWidth = 64;
  return true;
}

bool IA64TargetInfo::hasFeature(StringRef Feature) const {
  return llvm::StringSwitch<bool>(Feature)
      .Case("ia64", true)
      .Cases({"brlong", "br-long"}, HasBrLong)
      .Case("cmp8xchg16", HasCmp8Xchg16)
      .Case("hint-pause", HasHintPause)
      .Case("poulson", HasPoulson)
      .Case("constant-gp", HasConstantGP)
      .Case("auto-pic", HasAutoPIC)
      .Case("volatile-asm-stop", HasVolatileAsmStop)
      .Case("reserve-f32-f127", HasReserveF32F127)
      .Default(false);
}

bool IA64TargetInfo::validateAsmConstraint(
    const char *&Name, TargetInfo::ConstraintInfo &Info) const {
  switch (*Name) {
  default:
    return false;
  case 'r': // General register
  case 'f': // Floating-point register
  case 'x': // Floating-point register (xma)
  case 'b': // Branch register
  case 'a': // General register r0..r3 (addl)
  case 'c': // Predicate register
  case 'd': // M-unit application register
  case 'e': // I-unit application register
    Info.setAllowsRegister();
    return true;
  case 'I': // Signed 14-bit integer constant [-8192, 8191]
    Info.setRequiresImmediate(-8192, 8191);
    return true;
  case 'J': // Signed 22-bit integer constant [-2097152, 2097151]
    Info.setRequiresImmediate(-2097152, 2097151);
    return true;
  case 'K': // Signed 8-bit integer constant [-128, 127]
    Info.setRequiresImmediate(-128, 127);
    return true;
  case 'L': // Adjusted 8-bit signed constant [-127, 128]
    Info.setRequiresImmediate(-127, 128);
    return true;
  case 'M': // Unsigned 6-bit integer constant [0, 63]
    Info.setRequiresImmediate(0, 63);
    return true;
  case 'N': // Signed 9-bit integer constant [-256, 255]
    Info.setRequiresImmediate(-256, 255);
    return true;
  case 'P': // Integer constant 0 or -1
    Info.setRequiresImmediate(-1, 0);
    return true;
  case 'R': // Integer constant 1..4 (shladd count)
    Info.setRequiresImmediate(1, 4);
    return true;
  case 'O': // Integer constant zero
    Info.setRequiresImmediate(0);
    return true;
  case 'G': // Floating-point constant +0.0
  case 'H': // Floating-point constant +1.0
    return true;
  case 'Q': // Non-volatile memory operand
  case 'S': // Non-post-increment memory operand
    Info.setAllowsMemory();
    return true;
  }
}

void IA64TargetInfo::getTargetDefines(const LangOptions &Opts,
                                      MacroBuilder &Builder) const {
  Builder.defineMacro("__ia64");
  Builder.defineMacro("__ia64__");
  Builder.defineMacro("__IA64__");

  if (!getTriple().isOSWindows()) {
    Builder.defineMacro("_IA64");
    Builder.defineMacro("__itanium__");
    Builder.defineMacro("__FLOAT80__");
  }
}
