//===- BuiltinsAlpha.td - Alpha Builtin function database --*- tablegen -*-===//
//
// Part of the LLVM Project, under the Apache License v2.0 with LLVM Exceptions.
// See https://llvm.org/LICENSE.txt for license information.
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
//
//===----------------------------------------------------------------------===//
//
// This file defines the Alpha-specific builtin function database.
//
//===----------------------------------------------------------------------===//

include "clang/Basic/BuiltinsBase.td"

class AlphaBuiltin<string prototype, string features = ""> : TargetBuiltin {
  let Spellings = ["__builtin_alpha_" # NAME];
  let Prototype = prototype;
  let Features = features;
}

class AlphaNoPrefixBuiltin<string prototype, string features = "">
    : TargetBuiltin {
  let Spellings = [NAME];
  let Prototype = prototype;
  let Features = features;
}

class AlphaMSLibBuiltin<string prototype> : TargetLibBuiltin {
  let Spellings = [NAME];
  let Prototype = prototype;
  let Header = "intrin.h";
  let Languages = "ALL_MS_LANGUAGES";
}

//===----------------------------------------------------------------------===//
// Alpha PALcode, Barrier, and System Builtins
//===----------------------------------------------------------------------===//

// Read Thread Environment Block (PALcode rdteb64 = 0xAE, result in $0).
// IgnoreSignature permits headers declaring void *, struct _TEB *, etc.
let Attributes = [NoThrow, IgnoreSignature] in {
  def _rdteb : AlphaNoPrefixBuiltin<"void *()">;
  def __pal_rdteb : AlphaNoPrefixBuiltin<"void *()">;
}

// Memory, trap, and exception barriers, cycle counter, and PALcode calls.
let Attributes = [NoThrow] in {
  def __MB : AlphaNoPrefixBuiltin<"void()">;
  def __WMB : AlphaNoPrefixBuiltin<"void()">;
  def __TRAPB : AlphaNoPrefixBuiltin<"void()">;
  def __EXCB : AlphaNoPrefixBuiltin<"void()">;
  def __RPCC : AlphaNoPrefixBuiltin<"uint64_t()">;
  def __PAL_IMB : AlphaNoPrefixBuiltin<"void()">;
  def __PAL_BPT : AlphaNoPrefixBuiltin<"void()">;
  def __PAL_BUGCHK : AlphaNoPrefixBuiltin<"void()">;
  def __PAL_GENTRAP : AlphaNoPrefixBuiltin<"void(int)">;
  def __pal_imb : AlphaNoPrefixBuiltin<"void()">;
  def __pal_bpt : AlphaNoPrefixBuiltin<"void()">;
  def __pal_bugchk : AlphaNoPrefixBuiltin<"void()">;
  def __pal_gentrap : AlphaNoPrefixBuiltin<"void(int)">;

  def mb : AlphaBuiltin<"void()">;
  def wmb : AlphaBuiltin<"void()">;
  def trapb : AlphaBuiltin<"void()">;
  def excb : AlphaBuiltin<"void()">;
  def rpcc : AlphaBuiltin<"uint64_t()">;
  def imb : AlphaBuiltin<"void()">;
  def bpt : AlphaBuiltin<"void()">;
  def bugchk : AlphaBuiltin<"void()">;
  def gentrap : AlphaBuiltin<"void(int)">;
  def call_pal : AlphaBuiltin<"void(_Constant unsigned int)">;
}

//===----------------------------------------------------------------------===//
// Alpha Architectural Arithmetic, Byte-Manipulation, and Feature Builtins
//===----------------------------------------------------------------------===//

let Attributes = [NoThrow, Const] in {
  def umulh : AlphaBuiltin<"uint64_t(uint64_t, uint64_t)">;
  def __umulh : AlphaNoPrefixBuiltin<"uint64_t(uint64_t, uint64_t)">;
  def __UMULH : AlphaNoPrefixBuiltin<"uint64_t(uint64_t, uint64_t)">;
  def amask : AlphaBuiltin<"uint64_t(uint64_t)">;
  def implver : AlphaBuiltin<"uint64_t()">;
  def cmpbge : AlphaBuiltin<"uint64_t(uint64_t, uint64_t)">;
  def zap : AlphaBuiltin<"uint64_t(uint64_t, uint64_t)">;
  def zapnot : AlphaBuiltin<"uint64_t(uint64_t, uint64_t)">;
}

//===----------------------------------------------------------------------===//
// Motion Video Instructions (MVI / MAX extension)
//===----------------------------------------------------------------------===//

let Attributes = [NoThrow, Const] in {
  def minub8 : AlphaBuiltin<"uint64_t(uint64_t, uint64_t)", "max">;
  def minsb8 : AlphaBuiltin<"uint64_t(uint64_t, uint64_t)", "max">;
  def minuw4 : AlphaBuiltin<"uint64_t(uint64_t, uint64_t)", "max">;
  def minsw4 : AlphaBuiltin<"uint64_t(uint64_t, uint64_t)", "max">;
  def maxub8 : AlphaBuiltin<"uint64_t(uint64_t, uint64_t)", "max">;
  def maxsb8 : AlphaBuiltin<"uint64_t(uint64_t, uint64_t)", "max">;
  def maxuw4 : AlphaBuiltin<"uint64_t(uint64_t, uint64_t)", "max">;
  def maxsw4 : AlphaBuiltin<"uint64_t(uint64_t, uint64_t)", "max">;
  def perr : AlphaBuiltin<"uint64_t(uint64_t, uint64_t)", "max">;
  def pklb : AlphaBuiltin<"uint64_t(uint64_t)", "max">;
  def pkwb : AlphaBuiltin<"uint64_t(uint64_t)", "max">;
  def unpkbl : AlphaBuiltin<"uint64_t(uint64_t)", "max">;
  def unpkbw : AlphaBuiltin<"uint64_t(uint64_t)", "max">;
}

//===----------------------------------------------------------------------===//
// Microsoft 64-bit Interlocked Intrinsics for Alpha
//===----------------------------------------------------------------------===//

let Attributes = [NoThrow, RequireDeclaration] in {
  def _InterlockedAdd : AlphaMSLibBuiltin<"msint32_t(msint32_t volatile *, msint32_t)">;
  def _InterlockedAdd64 : AlphaMSLibBuiltin<"long long int(long long int volatile *, long long int)">;
  def _InterlockedAnd64 : AlphaMSLibBuiltin<"long long int(long long int volatile *, long long int)">;
  def _InterlockedDecrement64 : AlphaMSLibBuiltin<"long long int(long long int volatile *)">;
  def _InterlockedExchange64 : AlphaMSLibBuiltin<"long long int(long long int volatile *, long long int)">;
  def _InterlockedExchangeAdd64 : AlphaMSLibBuiltin<"long long int(long long int volatile *, long long int)">;
  def _InterlockedExchangeSub64 : AlphaMSLibBuiltin<"long long int(long long int volatile *, long long int)">;
  def _InterlockedIncrement64 : AlphaMSLibBuiltin<"long long int(long long int volatile *)">;
  def _InterlockedOr64 : AlphaMSLibBuiltin<"long long int(long long int volatile *, long long int)">;
  def _InterlockedXor64 : AlphaMSLibBuiltin<"long long int(long long int volatile *, long long int)">;
}
