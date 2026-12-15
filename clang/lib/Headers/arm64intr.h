/*===---- arm64intr.h - ARM64 Windows intrinsics -------------------------------===
 *
 * Part of the LLVM Project, under the Apache License v2.0 with LLVM Exceptions.
 * See https://llvm.org/LICENSE.txt for license information.
 * SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
 *
 *===-----------------------------------------------------------------------===
 */

/* Only include this if we're compiling for the windows platform. */
#ifndef _MSC_VER
#include_next <arm64intr.h>
#else

#ifndef __ARM64INTR_H
#define __ARM64INTR_H

#if defined(__ARM_ACLE)
#include <arm_acle.h>
#endif

/* Encode an AArch64 system register for use with
   _ReadStatusReg/_WriteStatusReg. op0 must be 2 or 3; only the low bit is
   stored. */
#define ARM64_SYSREG(op0, op1, CRn, CRm, op2)                                  \
  ((((op0) & 0x1) << 14) | (((op1) & 0x7) << 11) | (((CRn) & 0xF) << 7) |      \
   (((CRm) & 0xF) << 3) | ((op2) & 0x7))

#define ARM64_FPCR ARM64_SYSREG(3, 3, 4, 4, 0)
#define ARM64_FPSR ARM64_SYSREG(3, 3, 4, 4, 1)
#define ARM64_FPMR ARM64_SYSREG(3, 3, 4, 4, 2)

typedef enum _tag_ARM64INTR_BARRIER_TYPE
{
  _ARM64_BARRIER_SYNXS  = 0x13,
  _ARM64_BARRIER_ISHNXS = 0x12,
  _ARM64_BARRIER_NSHNXS = 0x11,
  _ARM64_BARRIER_OSHNXS = 0x10,
  _ARM64_BARRIER_SY     = 0xF,
  _ARM64_BARRIER_ST    = 0xE,
  _ARM64_BARRIER_LD    = 0xD,
  _ARM64_BARRIER_ISH   = 0xB,
  _ARM64_BARRIER_ISHST = 0xA,
  _ARM64_BARRIER_ISHLD = 0x9,
  _ARM64_BARRIER_NSH   = 0x7,
  _ARM64_BARRIER_NSHST = 0x6,
  _ARM64_BARRIER_NSHLD = 0x5,
  _ARM64_BARRIER_OSH   = 0x3,
  _ARM64_BARRIER_OSHST = 0x2,
  _ARM64_BARRIER_OSHLD = 0x1
} _ARM64INTR_BARRIER_TYPE;

#if !defined(__ARM_ACLE) || !(defined(__ARM_64BIT_STATE) && __ARM_64BIT_STATE)
typedef struct {
  unsigned __int64 val[8];
} data512_t;
#endif

#if defined(__aarch64__) || defined(__arm64ec__)
#define __DEFAULT_FN_ATTRS __attribute__((__always_inline__, __nodebug__))

#ifdef __cplusplus
extern "C" {
#endif

/* FEAT_LS64 64-byte atomic load/store intrinsics. Use builtins when FEAT_LS64
 * is enabled on the target; otherwise emit the exact instruction encodings so
 * runtime-dispatched code compiles under default /arch just like MSVC. */
static __inline__ void __DEFAULT_FN_ATTRS
__ld64b(const void *__addr, unsigned __int64 __value[8]) {
#if defined(__ARM_FEATURE_LS64)
  __builtin_arm_ld64b(__addr, __value);
#else
  __asm__ __volatile__(
      "mov x0, %0\n\t"
      ".inst 0xf83fd002\n\t" /* ld64b x2, [x0] */
      "stp x2, x3, [%1, #0]\n\t"
      "stp x4, x5, [%1, #16]\n\t"
      "stp x6, x7, [%1, #32]\n\t"
      "stp x8, x9, [%1, #48]"
      :
      : "r"(__addr), "r"(__value)
      : "x0", "x2", "x3", "x4", "x5", "x6", "x7", "x8", "x9", "memory");
#endif
}

static __inline__ void __DEFAULT_FN_ATTRS
__st64b(void *__addr, unsigned __int64 __value[8]) {
#if defined(__ARM_FEATURE_LS64)
  __builtin_arm_st64b(__addr, __value);
#else
  __asm__ __volatile__(
      "mov x0, %0\n\t"
      "ldp x2, x3, [%1, #0]\n\t"
      "ldp x4, x5, [%1, #16]\n\t"
      "ldp x6, x7, [%1, #32]\n\t"
      "ldp x8, x9, [%1, #48]\n\t"
      ".inst 0xf83f9002" /* st64b x2, [x0] */
      :
      : "r"(__addr), "r"(__value)
      : "x0", "x2", "x3", "x4", "x5", "x6", "x7", "x8", "x9", "memory");
#endif
}

static __inline__ unsigned __int64 __DEFAULT_FN_ATTRS
__st64bv(void *__addr, unsigned __int64 __value[8]) {
#if defined(__ARM_FEATURE_LS64)
  return __builtin_arm_st64bv(__addr, __value);
#else
  unsigned __int64 __res;
  __asm__ __volatile__(
      "mov x1, %1\n\t"
      "ldp x2, x3, [%2, #0]\n\t"
      "ldp x4, x5, [%2, #16]\n\t"
      "ldp x6, x7, [%2, #32]\n\t"
      "ldp x8, x9, [%2, #48]\n\t"
      ".inst 0xf820b022\n\t" /* st64bv x0, x2, [x1] */
      "mov %0, x0"
      : "=r"(__res)
      : "r"(__addr), "r"(__value)
      : "x0", "x1", "x2", "x3", "x4", "x5", "x6", "x7", "x8", "x9", "memory");
  return __res;
#endif
}

static __inline__ unsigned __int64 __DEFAULT_FN_ATTRS
__st64bv0(void *__addr, unsigned __int64 __value[8]) {
#if defined(__ARM_FEATURE_LS64)
  return __builtin_arm_st64bv0(__addr, __value);
#else
  unsigned __int64 __res;
  __asm__ __volatile__(
      "mov x1, %1\n\t"
      "ldp x2, x3, [%2, #0]\n\t"
      "ldp x4, x5, [%2, #16]\n\t"
      "ldp x6, x7, [%2, #32]\n\t"
      "ldp x8, x9, [%2, #48]\n\t"
      ".inst 0xf820a022\n\t" /* st64bv0 x0, x2, [x1] */
      "mov %0, x0"
      : "=r"(__res)
      : "r"(__addr), "r"(__value)
      : "x0", "x1", "x2", "x3", "x4", "x5", "x6", "x7", "x8", "x9", "memory");
  return __res;
#endif
}

static __inline__ data512_t __DEFAULT_FN_ATTRS
__ms_arm_ld64b(const void *__addr) {
  data512_t __value;
  __ld64b(__addr, __value.val);
  return __value;
}

static __inline__ void __DEFAULT_FN_ATTRS
__ms_arm_st64b(void *__addr, data512_t __value) {
  __st64b(__addr, __value.val);
}

static __inline__ unsigned __int64 __DEFAULT_FN_ATTRS
__ms_arm_st64bv(void *__addr, data512_t __value) {
  return __st64bv(__addr, __value.val);
}

static __inline__ unsigned __int64 __DEFAULT_FN_ATTRS
__ms_arm_st64bv0(void *__addr, data512_t __value) {
  return __st64bv0(__addr, __value.val);
}

/* FEAT_RNG random number generation intrinsics. Returns 0 on success (Z==0)
 * and 1 on failure (Z==1), matching ACLE and MSVC semantics without requiring
 * /arch:armv8.5+rng. */
static __inline__ int __DEFAULT_FN_ATTRS __ms_rndr(unsigned __int64 *__adr) {
  unsigned __int64 __val;
  int __res;
  __asm__ __volatile__("mrs %0, s3_3_c2_c4_0\n\t"
                       "cset %w1, eq"
                       : "=r"(__val), "=r"(__res)
                       :
                       : "cc");
  *__adr = __val;
  return __res;
}

static __inline__ int __DEFAULT_FN_ATTRS __ms_rndrrs(unsigned __int64 *__adr) {
  unsigned __int64 __val;
  int __res;
  __asm__ __volatile__("mrs %0, s3_3_c2_c4_1\n\t"
                       "cset %w1, eq"
                       : "=r"(__val), "=r"(__res)
                       :
                       : "cc");
  *__adr = __val;
  return __res;
}

#ifdef __cplusplus
}
#endif

#undef __DEFAULT_FN_ATTRS

#ifndef __ARM_FEATURE_LS64
#define __arm_ld64b(__addr) __ms_arm_ld64b(__addr)
#define __arm_st64b(__addr, __val) __ms_arm_st64b(__addr, __val)
#define __arm_st64bv(__addr, __val) __ms_arm_st64bv(__addr, __val)
#define __arm_st64bv0(__addr, __val) __ms_arm_st64bv0(__addr, __val)
#endif

#ifndef __ARM_FEATURE_RNG
#define __rndr(__adr) __ms_rndr(__adr)
#define __rndrrs(__adr) __ms_rndrrs(__adr)
#endif

#endif /* defined(__aarch64__) || defined(__arm64ec__) */

#endif /* __ARM64INTR_H */
#endif /* _MSC_VER */
