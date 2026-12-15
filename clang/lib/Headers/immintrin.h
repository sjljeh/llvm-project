/*===---- immintrin.h - Intel intrinsics -----------------------------------===
 *
 * Part of the LLVM Project, under the Apache License v2.0 with LLVM Exceptions.
 * See https://llvm.org/LICENSE.txt for license information.
 * SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
 *
 *===-----------------------------------------------------------------------===
 */

#if defined(__arm64ec__) && defined(_MSC_VER)
#if __has_include_next(<immintrin.h>)
#include_next <immintrin.h>
#endif
#else
#ifndef __IMMINTRIN_H
#define __IMMINTRIN_H

#if !defined(__i386__) && !defined(__x86_64__)
#error "This header is only meant to be used on x86 and x64 architecture"
#endif

#include <x86gprintrin.h>

#include <mmintrin.h>

#include <xmmintrin.h>

#include <emmintrin.h>

#include <pmmintrin.h>

#include <tmmintrin.h>

#include <smmintrin.h>

#include <wmmintrin.h>

#include <clflushoptintrin.h>

#include <clwbintrin.h>

#include <avxintrin.h>

#include <avx2intrin.h>

#include <f16cintrin.h>

#include <bmiintrin.h>

#include <bmi2intrin.h>

#include <lzcntintrin.h>

#include <popcntintrin.h>

#include <fmaintrin.h>

#include <avx512fintrin.h>

#include <avx512vlintrin.h>

#include <avx512bwintrin.h>

#include <avx512bitalgintrin.h>

#include <avx512bmmintrin.h>

#include <avx512bmmvlintrin.h>

#include <avx512cdintrin.h>

#include <avx512vpopcntdqintrin.h>

#include <avx512vpopcntdqvlintrin.h>

#include <avx512vnniintrin.h>

#include <avx512vlvnniintrin.h>

#include <avxvnniintrin.h>

#include <avx512dqintrin.h>

#include <avx512vlbitalgintrin.h>

#include <avx512vlbwintrin.h>

#include <avx512vlcdintrin.h>

#include <avx512vldqintrin.h>

#include <avx512ifmaintrin.h>

#include <avx512ifmavlintrin.h>

#include <avxifmaintrin.h>

#include <avx512vbmiintrin.h>

#include <avx512vbmivlintrin.h>

#include <avx512vbmi2intrin.h>

#include <avx512vlvbmi2intrin.h>

#include <avx512fp16intrin.h>

#include <avx512vlfp16intrin.h>

#include <avx512bf16intrin.h>

#include <avx512vlbf16intrin.h>

#include <pkuintrin.h>

#include <vpclmulqdqintrin.h>

#include <vaesintrin.h>

#include <gfniintrin.h>

#include <avxvnniint8intrin.h>

#include <avxneconvertintrin.h>

#include <sha512intrin.h>

#include <sm3intrin.h>

#include <sm4intrin.h>

#include <avxvnniint16intrin.h>

/// Reads the value of the IA32_TSC_AUX MSR (0xc0000103).
///
/// \headerfile <immintrin.h>
///
/// This intrinsic corresponds to the <c> RDPID </c> instruction.
///
/// \returns The 32-bit contents of the MSR.
static __inline__ unsigned int __attribute__((__always_inline__, __nodebug__, __target__("rdpid")))
_rdpid_u32(void) {
  return __builtin_ia32_rdpid();
}

/// Returns a 16-bit hardware-generated random value.
///
/// \headerfile <immintrin.h>
///
/// This intrinsic corresponds to the <c> RDRAND </c> instruction.
///
/// \param __p
///    A pointer to a 16-bit memory location to place the random value.
/// \returns 1 if the value was successfully generated, 0 otherwise.
#if defined(_MSC_VER) && __has_builtin(_rdrand16_step)
#ifdef __cplusplus
extern "C" {
#endif
int __cdecl _rdrand16_step(unsigned short *__p);
#ifdef __cplusplus
}
#endif
#else
static __inline__ int __attribute__((__always_inline__, __nodebug__, __target__("rdrnd")))
_rdrand16_step(unsigned short *__p)
{
  return (int)__builtin_ia32_rdrand16_step(__p);
}
#endif

/// Returns a 32-bit hardware-generated random value.
///
/// \headerfile <immintrin.h>
///
/// This intrinsic corresponds to the <c> RDRAND </c> instruction.
///
/// \param __p
///    A pointer to a 32-bit memory location to place the random value.
/// \returns 1 if the value was successfully generated, 0 otherwise.
#if defined(_MSC_VER) && __has_builtin(_rdrand32_step)
#ifdef __cplusplus
extern "C" {
#endif
int __cdecl _rdrand32_step(unsigned int *__p);
#ifdef __cplusplus
}
#endif
#else
static __inline__ int __attribute__((__always_inline__, __nodebug__, __target__("rdrnd")))
_rdrand32_step(unsigned int *__p)
{
  return (int)__builtin_ia32_rdrand32_step(__p);
}
#endif

/// Returns a 64-bit hardware-generated random value.
///
/// \headerfile <immintrin.h>
///
/// This intrinsic corresponds to the <c> RDRAND </c> instruction.
///
/// \param __p
///    A pointer to a 64-bit memory location to place the random value.
/// \returns 1 if the value was successfully generated, 0 otherwise.
#if defined(_MSC_VER) && defined(__x86_64__) && \
    __has_builtin(_rdrand64_step)
#ifdef __cplusplus
extern "C" {
#endif
int __cdecl _rdrand64_step(unsigned long long *__p);
#ifdef __cplusplus
}
#endif
#else
static __inline__ int __attribute__((__always_inline__, __nodebug__, __target__("rdrnd")))
_rdrand64_step(unsigned long long *__p)
{
#ifdef __x86_64__
  return (int)__builtin_ia32_rdrand64_step(__p);
#else
  // We need to emulate the functionality of 64-bit rdrand with 2 32-bit
  // rdrand instructions.
  unsigned int __lo, __hi;
  unsigned int __res_lo = __builtin_ia32_rdrand32_step(&__lo);
  unsigned int __res_hi = __builtin_ia32_rdrand32_step(&__hi);
  if (__res_lo && __res_hi) {
    *__p = ((unsigned long long)__hi << 32) | (unsigned long long)__lo;
    return 1;
  } else {
    *__p = 0;
    return 0;
  }
#endif
}
#endif

#ifdef __x86_64__
/// Reads the FS base register.
///
/// \headerfile <immintrin.h>
///
/// This intrinsic corresponds to the <c> RDFSBASE </c> instruction.
///
/// \returns The lower 32 bits of the FS base register.
static __inline__ unsigned int __attribute__((__always_inline__, __nodebug__, __target__("fsgsbase")))
_readfsbase_u32(void)
{
  return __builtin_ia32_rdfsbase32();
}

/// Reads the FS base register.
///
/// \headerfile <immintrin.h>
///
/// This intrinsic corresponds to the <c> RDFSBASE </c> instruction.
///
/// \returns The contents of the FS base register.
static __inline__ unsigned long long __attribute__((__always_inline__, __nodebug__, __target__("fsgsbase")))
_readfsbase_u64(void)
{
  return __builtin_ia32_rdfsbase64();
}

/// Reads the GS base register.
///
/// \headerfile <immintrin.h>
///
/// This intrinsic corresponds to the <c> RDGSBASE </c> instruction.
///
/// \returns The lower 32 bits of the GS base register.
static __inline__ unsigned int __attribute__((__always_inline__, __nodebug__, __target__("fsgsbase")))
_readgsbase_u32(void)
{
  return __builtin_ia32_rdgsbase32();
}

/// Reads the GS base register.
///
/// \headerfile <immintrin.h>
///
/// This intrinsic corresponds to the <c> RDGSBASE </c> instruction.
///
/// \returns The contents of the GS base register.
static __inline__ unsigned long long __attribute__((__always_inline__, __nodebug__, __target__("fsgsbase")))
_readgsbase_u64(void)
{
  return __builtin_ia32_rdgsbase64();
}

/// Modifies the FS base register.
///
/// \headerfile <immintrin.h>
///
/// This intrinsic corresponds to the <c> WRFSBASE </c> instruction.
///
/// \param __V
///    Value to use for the lower 32 bits of the FS base register.
static __inline__ void __attribute__((__always_inline__, __nodebug__, __target__("fsgsbase")))
_writefsbase_u32(unsigned int __V)
{
  __builtin_ia32_wrfsbase32(__V);
}

/// Modifies the FS base register.
///
/// \headerfile <immintrin.h>
///
/// This intrinsic corresponds to the <c> WRFSBASE </c> instruction.
///
/// \param __V
///    Value to use for the FS base register.
static __inline__ void __attribute__((__always_inline__, __nodebug__, __target__("fsgsbase")))
_writefsbase_u64(unsigned long long __V)
{
  __builtin_ia32_wrfsbase64(__V);
}

/// Modifies the GS base register.
///
/// \headerfile <immintrin.h>
///
/// This intrinsic corresponds to the <c> WRGSBASE </c> instruction.
///
/// \param __V
///    Value to use for the lower 32 bits of the GS base register.
static __inline__ void __attribute__((__always_inline__, __nodebug__, __target__("fsgsbase")))
_writegsbase_u32(unsigned int __V)
{
  __builtin_ia32_wrgsbase32(__V);
}

/// Modifies the GS base register.
///
/// \headerfile <immintrin.h>
///
/// This intrinsic corresponds to the <c> WRFSBASE </c> instruction.
///
/// \param __V
///    Value to use for GS base register.
static __inline__ void __attribute__((__always_inline__, __nodebug__, __target__("fsgsbase")))
_writegsbase_u64(unsigned long long __V)
{
  __builtin_ia32_wrgsbase64(__V);
}

#endif

/* The structs used below are to force the load/store to be unaligned. This
 * is accomplished with the __packed__ attribute. The __may_alias__ prevents
 * tbaa metadata from being generated based on the struct and the type of the
 * field inside of it.
 */

/// Load a 16-bit value from memory and swap its bytes.
///
/// \headerfile <x86intrin.h>
///
/// This intrinsic corresponds to the MOVBE instruction.
///
/// \param __P
///    A pointer to the 16-bit value to load.
/// \returns The byte-swapped value.
static __inline__ short __attribute__((__always_inline__, __nodebug__, __target__("movbe")))
_loadbe_i16(void const * __P) {
  struct __loadu_i16 {
    unsigned short __v;
  } __attribute__((__packed__, __may_alias__));
  return (short)__builtin_bswap16(((const struct __loadu_i16*)__P)->__v);
}

/// Swap the bytes of a 16-bit value and store it to memory.
///
/// \headerfile <x86intrin.h>
///
/// This intrinsic corresponds to the MOVBE instruction.
///
/// \param __P
///    A pointer to the memory for storing the swapped value.
/// \param __D
///    The 16-bit value to be byte-swapped.
static __inline__ void __attribute__((__always_inline__, __nodebug__, __target__("movbe")))
_storebe_i16(void * __P, short __D) {
  struct __storeu_i16 {
    unsigned short __v;
  } __attribute__((__packed__, __may_alias__));
  ((struct __storeu_i16*)__P)->__v = __builtin_bswap16((unsigned short)__D);
}

/// Load a 32-bit value from memory and swap its bytes.
///
/// \headerfile <x86intrin.h>
///
/// This intrinsic corresponds to the MOVBE instruction.
///
/// \param __P
///    A pointer to the 32-bit value to load.
/// \returns The byte-swapped value.
static __inline__ int __attribute__((__always_inline__, __nodebug__, __target__("movbe")))
_loadbe_i32(void const * __P) {
  struct __loadu_i32 {
    unsigned int __v;
  } __attribute__((__packed__, __may_alias__));
  return (int)__builtin_bswap32(((const struct __loadu_i32*)__P)->__v);
}

/// Swap the bytes of a 32-bit value and store it to memory.
///
/// \headerfile <x86intrin.h>
///
/// This intrinsic corresponds to the MOVBE instruction.
///
/// \param __P
///    A pointer to the memory for storing the swapped value.
/// \param __D
///    The 32-bit value to be byte-swapped.
static __inline__ void __attribute__((__always_inline__, __nodebug__, __target__("movbe")))
_storebe_i32(void * __P, int __D) {
  struct __storeu_i32 {
    unsigned int __v;
  } __attribute__((__packed__, __may_alias__));
  ((struct __storeu_i32*)__P)->__v = __builtin_bswap32((unsigned int)__D);
}

#ifdef __x86_64__
/// Load a 64-bit value from memory and swap its bytes.
///
/// \headerfile <x86intrin.h>
///
/// This intrinsic corresponds to the MOVBE instruction.
///
/// \param __P
///    A pointer to the 64-bit value to load.
/// \returns The byte-swapped value.
static __inline__ long long __attribute__((__always_inline__, __nodebug__, __target__("movbe")))
_loadbe_i64(void const * __P) {
  struct __loadu_i64 {
    unsigned long long __v;
  } __attribute__((__packed__, __may_alias__));
  return (long long)__builtin_bswap64(((const struct __loadu_i64*)__P)->__v);
}

/// Swap the bytes of a 64-bit value and store it to memory.
///
/// \headerfile <x86intrin.h>
///
/// This intrinsic corresponds to the MOVBE instruction.
///
/// \param __P
///    A pointer to the memory for storing the swapped value.
/// \param __D
///    The 64-bit value to be byte-swapped.
static __inline__ void __attribute__((__always_inline__, __nodebug__, __target__("movbe")))
_storebe_i64(void * __P, long long __D) {
  struct __storeu_i64 {
    unsigned long long __v;
  } __attribute__((__packed__, __may_alias__));
  ((struct __storeu_i64*)__P)->__v = __builtin_bswap64((unsigned long long)__D);
}
#endif

#include <rtmintrin.h>
#include <xtestintrin.h>

#include <shaintrin.h>

#include <fxsrintrin.h>

/* No feature check desired due to internal MSC_VER checks */
#include <xsaveintrin.h>

#include <xsaveoptintrin.h>

#include <xsavecintrin.h>

#include <xsavesintrin.h>

#include <cetintrin.h>

/* Intrinsics inside adcintrin.h are available at all times. */
#include <adcintrin.h>

#include <adxintrin.h>

#include <rdseedintrin.h>

#include <wbnoinvdintrin.h>

#include <cldemoteintrin.h>

#include <waitpkgintrin.h>

#include <movdirintrin.h>

#include <movrsintrin.h>

#include <movrs_avx10_2intrin.h>

#include <movrs_avx10_2_512intrin.h>

#include <pconfigintrin.h>

#include <sgxintrin.h>

#include <ptwriteintrin.h>

#include <invpcidintrin.h>

#include <keylockerintrin.h>

#include <amxintrin.h>

#include <amxfp16intrin.h>

#include <amxcomplexintrin.h>

#include <amxfp8intrin.h>

#include <amxmovrsintrin.h>

#include <amxavx512intrin.h>

#include <acev1intrin.h>

#include <avx512vp2intersectintrin.h>

#include <avx512vlvp2intersectintrin.h>

#include <avx10_2bf16intrin.h>
#include <avx10_2convertintrin.h>
#include <avx10_2copyintrin.h>
#include <avx10_2minmaxintrin.h>
#include <avx10_2niintrin.h>
#include <avx10_2satcvtdsintrin.h>
#include <avx10_2satcvtintrin.h>

#include <avx10_2_512bf16intrin.h>
#include <avx10_2_512convertintrin.h>
#include <avx10_2_512minmaxintrin.h>
#include <avx10_2_512niintrin.h>
#include <avx10_2_512satcvtdsintrin.h>
#include <avx10_2_512satcvtintrin.h>

#include <avx10v2aux_512intrin.h>
#include <avx10v2auxintrin.h>

#include <sm4evexintrin.h>

#include <enqcmdintrin.h>

#include <serializeintrin.h>

#include <tsxldtrkintrin.h>

#if defined(_MSC_VER) && __has_extension(gnu_asm)
/* Define the default attributes for these intrinsics */
#define __DEFAULT_FN_ATTRS __attribute__((__always_inline__, __nodebug__))
#ifdef __cplusplus
extern "C" {
#endif
/*----------------------------------------------------------------------------*\
|* Interlocked Exchange HLE
\*----------------------------------------------------------------------------*/
#if defined(__i386__) || defined(__x86_64__)
static __inline__ long __DEFAULT_FN_ATTRS
_InterlockedExchange_HLEAcquire(long volatile *_Target, long _Value) {
  __asm__ __volatile__(".byte 0xf2 ; lock ; xchg {%0, %1|%1, %0}"
                       : "+r" (_Value), "+m" (*_Target) :: "memory");
  return _Value;
}
static __inline__ long __DEFAULT_FN_ATTRS
_InterlockedExchange_HLERelease(long volatile *_Target, long _Value) {
  __asm__ __volatile__(".byte 0xf3 ; lock ; xchg {%0, %1|%1, %0}"
                       : "+r" (_Value), "+m" (*_Target) :: "memory");
  return _Value;
}
#endif
#if defined(__x86_64__)
static __inline__ __int64 __DEFAULT_FN_ATTRS
_InterlockedExchange64_HLEAcquire(__int64 volatile *_Target, __int64 _Value) {
  __asm__ __volatile__(".byte 0xf2 ; lock ; xchg {%0, %1|%1, %0}"
                       : "+r" (_Value), "+m" (*_Target) :: "memory");
  return _Value;
}
static __inline__ __int64 __DEFAULT_FN_ATTRS
_InterlockedExchange64_HLERelease(__int64 volatile *_Target, __int64 _Value) {
  __asm__ __volatile__(".byte 0xf3 ; lock ; xchg {%0, %1|%1, %0}"
                       : "+r" (_Value), "+m" (*_Target) :: "memory");
  return _Value;
}
#endif
/*----------------------------------------------------------------------------*\
|* Interlocked Compare Exchange HLE
\*----------------------------------------------------------------------------*/
#if defined(__i386__) || defined(__x86_64__)
static __inline__ long __DEFAULT_FN_ATTRS
_InterlockedCompareExchange_HLEAcquire(long volatile *_Destination,
                              long _Exchange, long _Comparand) {
  __asm__ __volatile__(".byte 0xf2 ; lock ; cmpxchg {%2, %1|%1, %2}"
                       : "+a" (_Comparand), "+m" (*_Destination)
                       : "r" (_Exchange) : "memory");
  return _Comparand;
}
static __inline__ long __DEFAULT_FN_ATTRS
_InterlockedCompareExchange_HLERelease(long volatile *_Destination,
                              long _Exchange, long _Comparand) {
  __asm__ __volatile__(".byte 0xf3 ; lock ; cmpxchg {%2, %1|%1, %2}"
                       : "+a" (_Comparand), "+m" (*_Destination)
                       : "r" (_Exchange) : "memory");
  return _Comparand;
}
#endif
#if defined(__x86_64__)
static __inline__ __int64 __DEFAULT_FN_ATTRS
_InterlockedCompareExchange64_HLEAcquire(__int64 volatile *_Destination,
                              __int64 _Exchange, __int64 _Comparand) {
  __asm__ __volatile__(".byte 0xf2 ; lock ; cmpxchg {%2, %1|%1, %2}"
                       : "+a" (_Comparand), "+m" (*_Destination)
                       : "r" (_Exchange) : "memory");
  return _Comparand;
}
static __inline__ __int64 __DEFAULT_FN_ATTRS
_InterlockedCompareExchange64_HLERelease(__int64 volatile *_Destination,
                              __int64 _Exchange, __int64 _Comparand) {
  __asm__ __volatile__(".byte 0xf3 ; lock ; cmpxchg {%2, %1|%1, %2}"
                       : "+a" (_Comparand), "+m" (*_Destination)
                       : "r" (_Exchange) : "memory");
  return _Comparand;
}
#endif
#if defined(__i386__) || defined(__x86_64__)
/*----------------------------------------------------------------------------*\
|* Interlocked Bit Test and Set/Reset 16-bit HLE
\*----------------------------------------------------------------------------*/
static __inline__ unsigned char __DEFAULT_FN_ATTRS
_interlockedbittestandset16_HLEAcquire(short *_BitBase, short _BitPos) {
  unsigned char _Res;
  __asm__ __volatile__(".byte 0xf2 ; lock ; {btsw %2, (%1)|bts word ptr [%1], %2}"
                       : "=@ccc" (_Res)
                       : "r" (_BitBase), "r" (_BitPos)
                       : "cc", "memory");
  return _Res;
}
static __inline__ unsigned char __DEFAULT_FN_ATTRS
_interlockedbittestandset16_HLERelease(short *_BitBase, short _BitPos) {
  unsigned char _Res;
  __asm__ __volatile__(".byte 0xf3 ; lock ; {btsw %2, (%1)|bts word ptr [%1], %2}"
                       : "=@ccc" (_Res)
                       : "r" (_BitBase), "r" (_BitPos)
                       : "cc", "memory");
  return _Res;
}
static __inline__ unsigned char __DEFAULT_FN_ATTRS
_interlockedbittestandreset16_HLEAcquire(short *_BitBase, short _BitPos) {
  unsigned char _Res;
  __asm__ __volatile__(".byte 0xf2 ; lock ; {btrw %2, (%1)|btr word ptr [%1], %2}"
                       : "=@ccc" (_Res)
                       : "r" (_BitBase), "r" (_BitPos)
                       : "cc", "memory");
  return _Res;
}
static __inline__ unsigned char __DEFAULT_FN_ATTRS
_interlockedbittestandreset16_HLERelease(short *_BitBase, short _BitPos) {
  unsigned char _Res;
  __asm__ __volatile__(".byte 0xf3 ; lock ; {btrw %2, (%1)|btr word ptr [%1], %2}"
                       : "=@ccc" (_Res)
                       : "r" (_BitBase), "r" (_BitPos)
                       : "cc", "memory");
  return _Res;
}
#endif
#if defined(__x86_64__) && !defined(__arm64ec__)
/*----------------------------------------------------------------------------*\
|* 128-bit by 64-bit integer division
\*----------------------------------------------------------------------------*/
static __inline__ unsigned __int64 __DEFAULT_FN_ATTRS
_udiv128(unsigned __int64 _HighDividend, unsigned __int64 _LowDividend,
         unsigned __int64 _Divisor, unsigned __int64 *_Remainder) {
  __asm__ __volatile__("{divq %2|div %2}"
                       : "+a"(_LowDividend), "+d"(_HighDividend)
                       : "r"(_Divisor)
                       : "cc");
  *_Remainder = _HighDividend;
  return _LowDividend;
}
static __inline__ __int64 __DEFAULT_FN_ATTRS
_div128(__int64 _HighDividend, __int64 _LowDividend, __int64 _Divisor,
        __int64 *_Remainder) {
  __asm__ __volatile__("{idivq %2|idiv %2}"
                       : "+a"(_LowDividend), "+d"(_HighDividend)
                       : "r"(_Divisor)
                       : "cc");
  *_Remainder = _HighDividend;
  return _LowDividend;
}
#endif
#ifdef __cplusplus
}
#endif

#undef __DEFAULT_FN_ATTRS

#endif /* defined(_MSC_VER) && __has_extension(gnu_asm) */

#if defined(_MSC_VER) && (defined(__i386__) || defined(__x86_64__)) &&         \
    !defined(__arm64ec__)
#define __DEFAULT_FN_ATTRS __attribute__((__always_inline__, __nodebug__))
#ifdef __cplusplus
extern "C" {
#endif

/* MSVC runtime and compile-time ISA dispatch helpers (feature bits are defined
 * in <isa_availability.h>). __isa_inverted and __arch_inverted() use cleared
 * bits (0) to signal ISA support. */
extern unsigned long long __isa_inverted;
extern unsigned __avx10_version;

#ifdef __cplusplus
static __inline__ bool __DEFAULT_FN_ATTRS
__check_isa_support(unsigned __x, unsigned __v = 0)
#else
static __inline__ _Bool __DEFAULT_FN_ATTRS
__check_isa_support(unsigned __x, unsigned __v)
#endif
{
  return ((__x & __isa_inverted) == 0) && (__avx10_version >= __v);
}

static __inline__ unsigned __DEFAULT_FN_ATTRS __arch_inverted(void) {
  unsigned __inv = ~0u;
#if defined(__SSE2__)
  __inv &= ~0x00000001u; /* __IA_SUPPORT_VECTOR128 */
#endif
#if defined(__AVX2__)
  __inv &= ~0x00000002u; /* __IA_SUPPORT_VECTOR256 */
#endif
#if defined(__AVX512F__) || defined(__AVX10_1_512__) || defined(__AVX10_2_512__)
  __inv &= ~0x00000004u; /* __IA_SUPPORT_VECTOR512 */
#endif
#if defined(__AVX10_1__) || defined(__AVX10_2__) || defined(__AVX10_VER__)
  __inv &= ~0x00000008u; /* __IA_SUPPORT_AVX10 */
#endif
#if defined(__SSE4_2__)
  __inv &= ~0x00000010u; /* __IA_SUPPORT_SSE42 */
#endif
#if defined(__AVX512F__) || defined(__AVX10_1__) || defined(__AVX10_2__)
  __inv &= ~0x00000020u; /* __IA_SUPPORT_SV128X */
#endif
#if defined(__AVX10_2__) || (defined(__AVX10_VER__) && __AVX10_VER__ >= 2)
  __inv &= ~0x00000040u; /* __IA_SUPPORT_AVX10_2 */
#endif
#if defined(__APX_F__)
  __inv &= ~0x00000080u; /* __IA_SUPPORT_APX */
#endif
#if defined(__AVX512FP16__) || defined(__AVX10_1__) || defined(__AVX10_2__)
  __inv &= ~0x01000000u; /* __IA_SUPPORT_FP16 */
#endif
  return __inv;
}

static __inline__ unsigned __DEFAULT_FN_ATTRS __arch_avx10ver(void) {
#if defined(__AVX10_VER__)
  return __AVX10_VER__;
#elif defined(__AVX10_2__)
  return 2u;
#elif defined(__AVX10_1__)
  return 1u;
#else
  return 0u;
#endif
}

#ifdef __cplusplus
static __inline__ bool __DEFAULT_FN_ATTRS
__check_arch_support(unsigned __x, unsigned __v = 0)
#else
static __inline__ _Bool __DEFAULT_FN_ATTRS
__check_arch_support(unsigned __x, unsigned __v)
#endif
{
  return ((__x & __arch_inverted()) == 0) && (__arch_avx10ver() >= __v);
}

#if !defined(__IA_SUPPORT_VECTOR128)
#define __IA_SUPPORT_VECTOR128 0x00000001
#define __IA_SUPPORT_VECTOR256 0x00000002
#define __IA_SUPPORT_VECTOR512 0x00000004
#endif

static __inline__ unsigned __DEFAULT_FN_ATTRS _get_vlen(void) {
  unsigned __arch_inv = __arch_inverted();
  if ((__arch_inv & __IA_SUPPORT_VECTOR512) == 0)
    return 512u;
  else if ((__arch_inv & __IA_SUPPORT_VECTOR256) == 0)
    return 256u;
  else if ((__arch_inv & __IA_SUPPORT_VECTOR128) == 0)
    return 128u;
  else
    return 0u;
}

#ifdef __cplusplus
}
#endif
#undef __DEFAULT_FN_ATTRS
#endif /* defined(_MSC_VER) && (defined(__i386__) || defined(__x86_64__)) && !defined(__arm64ec__) */

#endif /* __IMMINTRIN_H */

#endif /* !(defined(__arm64ec__) && defined(_MSC_VER)) */
