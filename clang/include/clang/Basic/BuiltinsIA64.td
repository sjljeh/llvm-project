//===- BuiltinsIA64.td - IA-64 Builtin function database ---*- tablegen -*-===//
//
// Part of the LLVM Project, under the Apache License v2.0 with LLVM Exceptions.
// See https://llvm.org/LICENSE.txt for license information.
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
//
//===----------------------------------------------------------------------===//
//
// This file defines the IA-64 (Intel Itanium) specific builtin function
// database for both GNU/ELF and Windows MSVC (<intrin.h>) targets.
//
//===----------------------------------------------------------------------===//

include "clang/Basic/BuiltinsBase.td"

class IA64Builtin<string prototype, string features = ""> : TargetBuiltin {
  let Spellings = ["__builtin_ia64_" # NAME];
  let Prototype = prototype;
  let Features = features;
}

class IA64MSBuiltin<string prototype> : TargetLibBuiltin {
  let Spellings = [NAME];
  let Prototype = prototype;
  let Header = "intrin.h";
  let Languages = "ALL_MS_LANGUAGES";
}

//===----------------------------------------------------------------------===//
// GNU / Clang __builtin_ia64_* Builtins
//===----------------------------------------------------------------------===//

let Attributes = [NoThrow] in {
  def bsp : IA64Builtin<"void *()">;
  def flushrs : IA64Builtin<"void()">;
  def mf : IA64Builtin<"void()">;
  def mfa : IA64Builtin<"void()">;
  def synci : IA64Builtin<"void()">;
  def isrlz : IA64Builtin<"void()">;
  def dsrlz : IA64Builtin<"void()">;
  def invala : IA64Builtin<"void()">;
  def fwb : IA64Builtin<"void()">;
  def fc : IA64Builtin<"void(void const *)">;
  def fetchadd4_acq : IA64Builtin<"int(int volatile *, int)">;
  def fetchadd4_rel : IA64Builtin<"int(int volatile *, int)">;
  def fetchadd8_acq : IA64Builtin<"int64_t(int64_t volatile *, int64_t)">;
  def fetchadd8_rel : IA64Builtin<"int64_t(int64_t volatile *, int64_t)">;
}

let Attributes = [NoThrow, Const] in {
  def popcnt : IA64Builtin<"uint64_t(uint64_t)">;
  def umulh : IA64Builtin<"uint64_t(uint64_t, uint64_t)">;
  def mulh : IA64Builtin<"int64_t(int64_t, int64_t)">;
}

//===----------------------------------------------------------------------===//
// Microsoft _M_IA64 System, Register, Barrier, and Arithmetic Intrinsics
//===----------------------------------------------------------------------===//

// Read Thread Environment Block (r13). IgnoreSignature allows headers declaring
// struct _TEB * NtCurrentTeb(void) or void * _rdteb(void).
let Attributes = [NoThrow, IgnoreSignature] in {
  def NtCurrentTeb : IA64MSBuiltin<"void *()">;
  def _rdteb : IA64MSBuiltin<"void *()">;
  def _rdtebex : IA64MSBuiltin<"void *()">;
  // MSVC <intrin.h> declares void __fc(__int64) and void __fci(void *), while
  // standalone code may pass either pointers or integers; IgnoreSignature
  // permits both forms cleanly.
  def __fc : IA64MSBuiltin<"void(long long int)">;
  def __fci : IA64MSBuiltin<"void(long long int)">;
  // VS 2010 <intrin.h> declares void __lfetch*(int, volatile void const *).
  def __lfetch : IA64MSBuiltin<"void(int, void const volatile *)">;
  def __lfetchfault : IA64MSBuiltin<"void(int, void const volatile *)">;
  def __lfetch_excl : IA64MSBuiltin<"void(int, void const volatile *)">;
  def __lfetchfault_excl : IA64MSBuiltin<"void(int, void const volatile *)">;
  // Spinlock release (st8.rel [ptr] = r0).
  def _ReleaseSpinLock : IA64MSBuiltin<"void(unsigned long long int *)">;
  // Kernel TLB/VHPT translation and RSE management intrinsics (Intel SDM Vol. 3).
  def __thash : IA64MSBuiltin<"long long int(long long int)">;
  def __ttag : IA64MSBuiltin<"long long int(long long int)">;
  def __tpa : IA64MSBuiltin<"long long int(long long int)">;
  def __tak : IA64MSBuiltin<"long long int(long long int)">;
  def __ptce : IA64MSBuiltin<"void(long long int)">;
  def __ptcl : IA64MSBuiltin<"void(long long int, long long int)">;
  def __ptcg : IA64MSBuiltin<"void(long long int, long long int)">;
  def __ptcga : IA64MSBuiltin<"void(long long int, long long int)">;
  def __ptri : IA64MSBuiltin<"void(long long int, long long int)">;
  def __ptrd : IA64MSBuiltin<"void(long long int, long long int)">;
  def __itcd : IA64MSBuiltin<"void(long long int)">;
  def __itci : IA64MSBuiltin<"void(long long int)">;
  def __itrd : IA64MSBuiltin<"void(long long int, long long int)">;
  def __itri : IA64MSBuiltin<"void(long long int, long long int)">;
  def __loadrs : IA64MSBuiltin<"void()">;
  def __copy_br : IA64MSBuiltin<"void()">;
}

// __m64_popcnt takes and returns __m64 in VS 2010 <intrin.h>, or uint64_t in
// standalone code.
let Attributes = [NoThrow, Const, IgnoreSignature] in {
  def __m64_popcnt : IA64MSBuiltin<"uint64_t(uint64_t)">;
}

let Attributes = [NoThrow] in {
  def __getReg : IA64MSBuiltin<"unsigned long long int(int)">;
  def __setReg : IA64MSBuiltin<"void(int, unsigned long long int)">;
  def __mf : IA64MSBuiltin<"void()">;
  def __mfa : IA64MSBuiltin<"void()">;
  def __synci : IA64MSBuiltin<"void()">;
  def __isrlz : IA64MSBuiltin<"void()">;
  def __dsrlz : IA64MSBuiltin<"void()">;
  def __invalat : IA64MSBuiltin<"void()">;
  def __fwb : IA64MSBuiltin<"void()">;
  def __flushrs : IA64MSBuiltin<"void()">;
  def __yield : IA64MSBuiltin<"void()">;
  def __break : IA64MSBuiltin<"void(int)">;
  def __rsm : IA64MSBuiltin<"void(int)">;
  def __ssm : IA64MSBuiltin<"void(int)">;
  def __rum : IA64MSBuiltin<"void(int)">;
  def __sum : IA64MSBuiltin<"void(int)">;
}

let Attributes = [NoThrow, Const] in {
  def __UMULH : IA64MSBuiltin<"unsigned long long int(unsigned long long int, unsigned long long int)">;
  def __MULH : IA64MSBuiltin<"signed long long int(signed long long int, signed long long int)">;
  def __umulh : IA64MSBuiltin<"unsigned long long int(unsigned long long int, unsigned long long int)">;
  def __mulh : IA64MSBuiltin<"signed long long int(signed long long int, signed long long int)">;
}

//===----------------------------------------------------------------------===//
// Microsoft _M_IA64 <intrin.h> Barriers, BitScan, and Interlocked Intrinsics
//===----------------------------------------------------------------------===//
// Note: Generic unsuffixed 8/16/32-bit _Interlocked* builtins and
// _InterlockedCompareExchange64 / _Interlocked{Compare,}ExchangePointer are
// already declared in Builtins.td and must not be duplicated here.

let Attributes = [NoThrow, RequireDeclaration] in {
  def _ReadWriteBarrier : IA64MSBuiltin<"void()">;
  def _ReadBarrier : IA64MSBuiltin<"void()">;
  def _WriteBarrier : IA64MSBuiltin<"void()">;

  def _BitScanForward : IA64MSBuiltin<"unsigned char(msuint32_t *, msuint32_t)">;
  def _BitScanReverse : IA64MSBuiltin<"unsigned char(msuint32_t *, msuint32_t)">;
  def _BitScanForward64 : IA64MSBuiltin<"unsigned char(msuint32_t *, unsigned long long int)">;
  def _BitScanReverse64 : IA64MSBuiltin<"unsigned char(msuint32_t *, unsigned long long int)">;

  // 64x64 -> 128-bit integer multiply intrinsics.
  def _mul128 : IA64MSBuiltin<"long long int(long long int, long long int, long long int *)">;
  def _umul128 : IA64MSBuiltin<"unsigned long long int(unsigned long long int, unsigned long long int, unsigned long long int *)">;

  // 16-byte atomic compare-8-exchange-16 intrinsics (cmp8xchg16).
  def _InterlockedCompare64Exchange128 : IA64MSBuiltin<"long long int(long long int volatile *, long long int, long long int, long long int)">;
  def _InterlockedCompare64Exchange128_acq : IA64MSBuiltin<"long long int(long long int volatile *, long long int, long long int, long long int)">;
  def _InterlockedCompare64Exchange128_rel : IA64MSBuiltin<"long long int(long long int volatile *, long long int, long long int, long long int)">;

  // Full-barrier 32-bit _InterlockedAdd and 64-bit _Interlocked* not in Builtins.td.
  def _InterlockedAdd : IA64MSBuiltin<"msint32_t(msint32_t volatile *, msint32_t)">;
  def _InterlockedAdd64 : IA64MSBuiltin<"long long int(long long int volatile *, long long int)">;
  def _InterlockedAnd64 : IA64MSBuiltin<"long long int(long long int volatile *, long long int)">;
  def _InterlockedDecrement64 : IA64MSBuiltin<"long long int(long long int volatile *)">;
  def _InterlockedExchange64 : IA64MSBuiltin<"long long int(long long int volatile *, long long int)">;
  def _InterlockedExchangeAdd64 : IA64MSBuiltin<"long long int(long long int volatile *, long long int)">;
  def _InterlockedExchangeSub64 : IA64MSBuiltin<"long long int(long long int volatile *, long long int)">;
  def _InterlockedIncrement64 : IA64MSBuiltin<"long long int(long long int volatile *)">;
  def _InterlockedOr64 : IA64MSBuiltin<"long long int(long long int volatile *, long long int)">;
  def _InterlockedXor64 : IA64MSBuiltin<"long long int(long long int volatile *, long long int)">;

  // Acquire / Release variants for IA-64.
  def _InterlockedAdd_acq : IA64MSBuiltin<"msint32_t(msint32_t volatile *, msint32_t)">;
  def _InterlockedAdd_rel : IA64MSBuiltin<"msint32_t(msint32_t volatile *, msint32_t)">;
  def _InterlockedAdd64_acq : IA64MSBuiltin<"long long int(long long int volatile *, long long int)">;
  def _InterlockedAdd64_rel : IA64MSBuiltin<"long long int(long long int volatile *, long long int)">;

  def _InterlockedExchange_acq : IA64MSBuiltin<"msint32_t(msint32_t volatile *, msint32_t)">;
  def _InterlockedExchange_rel : IA64MSBuiltin<"msint32_t(msint32_t volatile *, msint32_t)">;
  def _InterlockedExchange64_acq : IA64MSBuiltin<"long long int(long long int volatile *, long long int)">;
  def _InterlockedExchange64_rel : IA64MSBuiltin<"long long int(long long int volatile *, long long int)">;
  def _InterlockedExchangePointer_acq : IA64MSBuiltin<"void *(void * volatile *, void *)">;
  def _InterlockedExchangePointer_rel : IA64MSBuiltin<"void *(void * volatile *, void *)">;

  def _InterlockedCompareExchange16_acq : IA64MSBuiltin<"short(short volatile *, short, short)">;
  def _InterlockedCompareExchange16_rel : IA64MSBuiltin<"short(short volatile *, short, short)">;
  def _InterlockedCompareExchange_acq : IA64MSBuiltin<"msint32_t(msint32_t volatile *, msint32_t, msint32_t)">;
  def _InterlockedCompareExchange_rel : IA64MSBuiltin<"msint32_t(msint32_t volatile *, msint32_t, msint32_t)">;
  def _InterlockedCompareExchange64_acq : IA64MSBuiltin<"long long int(long long int volatile *, long long int, long long int)">;
  def _InterlockedCompareExchange64_rel : IA64MSBuiltin<"long long int(long long int volatile *, long long int, long long int)">;
  def _InterlockedCompareExchangePointer_acq : IA64MSBuiltin<"void *(void * volatile *, void *, void *)">;
  def _InterlockedCompareExchangePointer_rel : IA64MSBuiltin<"void *(void * volatile *, void *, void *)">;

  def _InterlockedExchangeAdd_acq : IA64MSBuiltin<"msint32_t(msint32_t volatile *, msint32_t)">;
  def _InterlockedExchangeAdd_rel : IA64MSBuiltin<"msint32_t(msint32_t volatile *, msint32_t)">;
  def _InterlockedExchangeAdd64_acq : IA64MSBuiltin<"long long int(long long int volatile *, long long int)">;
  def _InterlockedExchangeAdd64_rel : IA64MSBuiltin<"long long int(long long int volatile *, long long int)">;

  def _InterlockedIncrement16_acq : IA64MSBuiltin<"short(short volatile *)">;
  def _InterlockedIncrement16_rel : IA64MSBuiltin<"short(short volatile *)">;
  def _InterlockedIncrement_acq : IA64MSBuiltin<"msint32_t(msint32_t volatile *)">;
  def _InterlockedIncrement_rel : IA64MSBuiltin<"msint32_t(msint32_t volatile *)">;
  def _InterlockedIncrement64_acq : IA64MSBuiltin<"long long int(long long int volatile *)">;
  def _InterlockedIncrement64_rel : IA64MSBuiltin<"long long int(long long int volatile *)">;

  def _InterlockedDecrement16_acq : IA64MSBuiltin<"short(short volatile *)">;
  def _InterlockedDecrement16_rel : IA64MSBuiltin<"short(short volatile *)">;
  def _InterlockedDecrement_acq : IA64MSBuiltin<"msint32_t(msint32_t volatile *)">;
  def _InterlockedDecrement_rel : IA64MSBuiltin<"msint32_t(msint32_t volatile *)">;
  def _InterlockedDecrement64_acq : IA64MSBuiltin<"long long int(long long int volatile *)">;
  def _InterlockedDecrement64_rel : IA64MSBuiltin<"long long int(long long int volatile *)">;

  def _InterlockedAnd8_acq : IA64MSBuiltin<"char(char volatile *, char)">;
  def _InterlockedAnd8_rel : IA64MSBuiltin<"char(char volatile *, char)">;
  def _InterlockedAnd16_acq : IA64MSBuiltin<"short(short volatile *, short)">;
  def _InterlockedAnd16_rel : IA64MSBuiltin<"short(short volatile *, short)">;
  def _InterlockedAnd_acq : IA64MSBuiltin<"msint32_t(msint32_t volatile *, msint32_t)">;
  def _InterlockedAnd_rel : IA64MSBuiltin<"msint32_t(msint32_t volatile *, msint32_t)">;
  def _InterlockedAnd64_acq : IA64MSBuiltin<"long long int(long long int volatile *, long long int)">;
  def _InterlockedAnd64_rel : IA64MSBuiltin<"long long int(long long int volatile *, long long int)">;

  def _InterlockedOr8_acq : IA64MSBuiltin<"char(char volatile *, char)">;
  def _InterlockedOr8_rel : IA64MSBuiltin<"char(char volatile *, char)">;
  def _InterlockedOr16_acq : IA64MSBuiltin<"short(short volatile *, short)">;
  def _InterlockedOr16_rel : IA64MSBuiltin<"short(short volatile *, short)">;
  def _InterlockedOr_acq : IA64MSBuiltin<"msint32_t(msint32_t volatile *, msint32_t)">;
  def _InterlockedOr_rel : IA64MSBuiltin<"msint32_t(msint32_t volatile *, msint32_t)">;
  def _InterlockedOr64_acq : IA64MSBuiltin<"long long int(long long int volatile *, long long int)">;
  def _InterlockedOr64_rel : IA64MSBuiltin<"long long int(long long int volatile *, long long int)">;

  def _InterlockedXor8_acq : IA64MSBuiltin<"char(char volatile *, char)">;
  def _InterlockedXor8_rel : IA64MSBuiltin<"char(char volatile *, char)">;
  def _InterlockedXor16_acq : IA64MSBuiltin<"short(short volatile *, short)">;
  def _InterlockedXor16_rel : IA64MSBuiltin<"short(short volatile *, short)">;
  def _InterlockedXor_acq : IA64MSBuiltin<"msint32_t(msint32_t volatile *, msint32_t)">;
  def _InterlockedXor_rel : IA64MSBuiltin<"msint32_t(msint32_t volatile *, msint32_t)">;
  def _InterlockedXor64_acq : IA64MSBuiltin<"long long int(long long int volatile *, long long int)">;
  def _InterlockedXor64_rel : IA64MSBuiltin<"long long int(long long int volatile *, long long int)">;
}
