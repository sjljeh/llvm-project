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

static __inline__ void __DEFAULT_FN_ATTRS __sb(void) {
  __asm__ __volatile__(".inst 0xd50330ff" ::: "memory");
}

static __inline__ unsigned __int8 __DEFAULT_FN_ATTRS
__ldar8(const volatile unsigned __int8 *__target) {
  unsigned __int32 __res;
  __asm__ __volatile__("ldarb %w0, [%1]" : "=r"(__res) : "r"(__target) : "memory");
  return (unsigned __int8)__res;
}

static __inline__ unsigned __int16 __DEFAULT_FN_ATTRS
__ldar16(const volatile unsigned __int16 *__target) {
  unsigned __int32 __res;
  __asm__ __volatile__("ldarh %w0, [%1]" : "=r"(__res) : "r"(__target) : "memory");
  return (unsigned __int16)__res;
}

static __inline__ unsigned __int32 __DEFAULT_FN_ATTRS
__ldar32(const volatile unsigned __int32 *__target) {
  unsigned __int32 __res;
  __asm__ __volatile__("ldar %w0, [%1]" : "=r"(__res) : "r"(__target) : "memory");
  return __res;
}

static __inline__ unsigned __int64 __DEFAULT_FN_ATTRS
__ldar64(const volatile unsigned __int64 *__target) {
  unsigned __int64 __res;
  __asm__ __volatile__("ldar %0, [%1]" : "=r"(__res) : "r"(__target) : "memory");
  return __res;
}

#if defined(__ARM_FEATURE_RCPC)
#define __ARM64INTR_RCPC_ASM(INSN) INSN
#else
#define __ARM64INTR_RCPC_ASM(INSN)                                             \
  ".arch_extension rcpc\n\t" INSN "\n\t.arch_extension norcpc"
#endif

static __inline__ unsigned __int8 __DEFAULT_FN_ATTRS
__ldapr8(const volatile unsigned __int8 *__target) {
  unsigned __int32 __res;
  __asm__ __volatile__(__ARM64INTR_RCPC_ASM("ldaprb %w0, [%1]")
                       : "=r"(__res)
                       : "r"(__target)
                       : "memory");
  return (unsigned __int8)__res;
}

static __inline__ unsigned __int16 __DEFAULT_FN_ATTRS
__ldapr16(const volatile unsigned __int16 *__target) {
  unsigned __int32 __res;
  __asm__ __volatile__(__ARM64INTR_RCPC_ASM("ldaprh %w0, [%1]")
                       : "=r"(__res)
                       : "r"(__target)
                       : "memory");
  return (unsigned __int16)__res;
}

static __inline__ unsigned __int32 __DEFAULT_FN_ATTRS
__ldapr32(const volatile unsigned __int32 *__target) {
  unsigned __int32 __res;
  __asm__ __volatile__(__ARM64INTR_RCPC_ASM("ldapr %w0, [%1]")
                       : "=r"(__res)
                       : "r"(__target)
                       : "memory");
  return __res;
}

static __inline__ unsigned __int64 __DEFAULT_FN_ATTRS
__ldapr64(const volatile unsigned __int64 *__target) {
  unsigned __int64 __res;
  __asm__ __volatile__(__ARM64INTR_RCPC_ASM("ldapr %0, [%1]")
                       : "=r"(__res)
                       : "r"(__target)
                       : "memory");
  return __res;
}
#undef __ARM64INTR_RCPC_ASM

static __inline__ unsigned __int8 __DEFAULT_FN_ATTRS
__load_acquire8(const volatile unsigned __int8 *__target) {
#if defined(__ARM_FEATURE_RCPC)
  return __ldapr8(__target);
#else
  return __ldar8(__target);
#endif
}

static __inline__ unsigned __int16 __DEFAULT_FN_ATTRS
__load_acquire16(const volatile unsigned __int16 *__target) {
#if defined(__ARM_FEATURE_RCPC)
  return __ldapr16(__target);
#else
  return __ldar16(__target);
#endif
}

static __inline__ unsigned __int32 __DEFAULT_FN_ATTRS
__load_acquire32(const volatile unsigned __int32 *__target) {
#if defined(__ARM_FEATURE_RCPC)
  return __ldapr32(__target);
#else
  return __ldar32(__target);
#endif
}

static __inline__ unsigned __int64 __DEFAULT_FN_ATTRS
__load_acquire64(const volatile unsigned __int64 *__target) {
#if defined(__ARM_FEATURE_RCPC)
  return __ldapr64(__target);
#else
  return __ldar64(__target);
#endif
}

static __inline__ unsigned __int8 __DEFAULT_FN_ATTRS
__ldxr8(const volatile unsigned __int8 *__target) {
  unsigned __int32 __res;
  __asm__ __volatile__("ldxrb %w0, [%1]" : "=r"(__res) : "r"(__target) : "memory");
  return (unsigned __int8)__res;
}

static __inline__ unsigned __int16 __DEFAULT_FN_ATTRS
__ldxr16(const volatile unsigned __int16 *__target) {
  unsigned __int32 __res;
  __asm__ __volatile__("ldxrh %w0, [%1]" : "=r"(__res) : "r"(__target) : "memory");
  return (unsigned __int16)__res;
}

static __inline__ unsigned __int32 __DEFAULT_FN_ATTRS
__ldxr32(const volatile unsigned __int32 *__target) {
  unsigned __int32 __res;
  __asm__ __volatile__("ldxr %w0, [%1]" : "=r"(__res) : "r"(__target) : "memory");
  return __res;
}

static __inline__ unsigned __int64 __DEFAULT_FN_ATTRS
__ldxr64(const volatile unsigned __int64 *__target) {
  unsigned __int64 __res;
  __asm__ __volatile__("ldxr %0, [%1]" : "=r"(__res) : "r"(__target) : "memory");
  return __res;
}

static __inline__ unsigned __int8 __DEFAULT_FN_ATTRS
__ldaxr8(const volatile unsigned __int8 *__target) {
  unsigned __int32 __res;
  __asm__ __volatile__("ldaxrb %w0, [%1]" : "=r"(__res) : "r"(__target) : "memory");
  return (unsigned __int8)__res;
}

static __inline__ unsigned __int16 __DEFAULT_FN_ATTRS
__ldaxr16(const volatile unsigned __int16 *__target) {
  unsigned __int32 __res;
  __asm__ __volatile__("ldaxrh %w0, [%1]" : "=r"(__res) : "r"(__target) : "memory");
  return (unsigned __int16)__res;
}

static __inline__ unsigned __int32 __DEFAULT_FN_ATTRS
__ldaxr32(const volatile unsigned __int32 *__target) {
  unsigned __int32 __res;
  __asm__ __volatile__("ldaxr %w0, [%1]" : "=r"(__res) : "r"(__target) : "memory");
  return __res;
}

static __inline__ unsigned __int64 __DEFAULT_FN_ATTRS
__ldaxr64(const volatile unsigned __int64 *__target) {
  unsigned __int64 __res;
  __asm__ __volatile__("ldaxr %0, [%1]" : "=r"(__res) : "r"(__target) : "memory");
  return __res;
}

static __inline__ unsigned __int8 __DEFAULT_FN_ATTRS
__stxr8(volatile unsigned __int8 *__target, unsigned __int8 __value) {
  unsigned __int32 __res;
  __asm__ __volatile__("stxrb %w0, %w1, [%2]"
                       : "=&r"(__res)
                       : "r"((unsigned __int32)__value), "r"(__target)
                       : "memory");
  return (unsigned __int8)__res;
}

static __inline__ unsigned __int8 __DEFAULT_FN_ATTRS
__stxr16(volatile unsigned __int16 *__target, unsigned __int16 __value) {
  unsigned __int32 __res;
  __asm__ __volatile__("stxrh %w0, %w1, [%2]"
                       : "=&r"(__res)
                       : "r"((unsigned __int32)__value), "r"(__target)
                       : "memory");
  return (unsigned __int8)__res;
}

static __inline__ unsigned __int8 __DEFAULT_FN_ATTRS
__stxr32(volatile unsigned __int32 *__target, unsigned __int32 __value) {
  unsigned __int32 __res;
  __asm__ __volatile__("stxr %w0, %w1, [%2]"
                       : "=&r"(__res)
                       : "r"(__value), "r"(__target)
                       : "memory");
  return (unsigned __int8)__res;
}

static __inline__ unsigned __int8 __DEFAULT_FN_ATTRS
__stxr64(volatile unsigned __int64 *__target, unsigned __int64 __value) {
  unsigned __int32 __res;
  __asm__ __volatile__("stxr %w0, %1, [%2]"
                       : "=&r"(__res)
                       : "r"(__value), "r"(__target)
                       : "memory");
  return (unsigned __int8)__res;
}

static __inline__ unsigned __int8 __DEFAULT_FN_ATTRS
__stlxr8(volatile unsigned __int8 *__target, unsigned __int8 __value) {
  unsigned __int32 __res;
  __asm__ __volatile__("stlxrb %w0, %w1, [%2]"
                       : "=&r"(__res)
                       : "r"((unsigned __int32)__value), "r"(__target)
                       : "memory");
  return (unsigned __int8)__res;
}

static __inline__ unsigned __int8 __DEFAULT_FN_ATTRS
__stlxr16(volatile unsigned __int16 *__target, unsigned __int16 __value) {
  unsigned __int32 __res;
  __asm__ __volatile__("stlxrh %w0, %w1, [%2]"
                       : "=&r"(__res)
                       : "r"((unsigned __int32)__value), "r"(__target)
                       : "memory");
  return (unsigned __int8)__res;
}

static __inline__ unsigned __int8 __DEFAULT_FN_ATTRS
__stlxr32(volatile unsigned __int32 *__target, unsigned __int32 __value) {
  unsigned __int32 __res;
  __asm__ __volatile__("stlxr %w0, %w1, [%2]"
                       : "=&r"(__res)
                       : "r"(__value), "r"(__target)
                       : "memory");
  return (unsigned __int8)__res;
}

static __inline__ unsigned __int8 __DEFAULT_FN_ATTRS
__stlxr64(volatile unsigned __int64 *__target, unsigned __int64 __value) {
  unsigned __int32 __res;
  __asm__ __volatile__("stlxr %w0, %1, [%2]"
                       : "=&r"(__res)
                       : "r"(__value), "r"(__target)
                       : "memory");
  return (unsigned __int8)__res;
}

static __inline__ void __DEFAULT_FN_ATTRS __clrex(unsigned __int8 __crm) {
  (void)__crm;
  __asm__ __volatile__("clrex" ::: "memory");
}

static __inline__ void __DEFAULT_FN_ATTRS
__stlr8(volatile unsigned __int8 *__target, unsigned __int8 __value) {
  __asm__ __volatile__("stlrb %w0, [%1]"
                       :
                       : "r"((unsigned __int32)__value), "r"(__target)
                       : "memory");
}

static __inline__ void __DEFAULT_FN_ATTRS
__stlr16(volatile unsigned __int16 *__target, unsigned __int16 __value) {
  __asm__ __volatile__("stlrh %w0, [%1]"
                       :
                       : "r"((unsigned __int32)__value), "r"(__target)
                       : "memory");
}

static __inline__ void __DEFAULT_FN_ATTRS
__stlr32(volatile unsigned __int32 *__target, unsigned __int32 __value) {
  __asm__ __volatile__("stlr %w0, [%1]" : : "r"(__value), "r"(__target) : "memory");
}

static __inline__ void __DEFAULT_FN_ATTRS
__stlr64(volatile unsigned __int64 *__target, unsigned __int64 __value) {
  __asm__ __volatile__("stlr %0, [%1]" : : "r"(__value), "r"(__target) : "memory");
}

static __inline__ unsigned __int8 __DEFAULT_FN_ATTRS
__ldtr8(const volatile unsigned __int8 *__target) {
  unsigned __int32 __res;
  __asm__ __volatile__("ldtrb %w0, [%1]" : "=r"(__res) : "r"(__target) : "memory");
  return (unsigned __int8)__res;
}

static __inline__ unsigned __int16 __DEFAULT_FN_ATTRS
__ldtr16(const volatile unsigned __int16 *__target) {
  unsigned __int32 __res;
  __asm__ __volatile__("ldtrh %w0, [%1]" : "=r"(__res) : "r"(__target) : "memory");
  return (unsigned __int16)__res;
}

static __inline__ unsigned __int32 __DEFAULT_FN_ATTRS
__ldtr32(const volatile unsigned __int32 *__target) {
  unsigned __int32 __res;
  __asm__ __volatile__("ldtr %w0, [%1]" : "=r"(__res) : "r"(__target) : "memory");
  return __res;
}

static __inline__ unsigned __int64 __DEFAULT_FN_ATTRS
__ldtr64(const volatile unsigned __int64 *__target) {
  unsigned __int64 __res;
  __asm__ __volatile__("ldtr %0, [%1]" : "=r"(__res) : "r"(__target) : "memory");
  return __res;
}

static __inline__ signed __int8 __DEFAULT_FN_ATTRS
__ldtrs8(const volatile __int8 *__target) {
  signed __int32 __res;
  __asm__ __volatile__("ldtrsb %w0, [%1]" : "=r"(__res) : "r"(__target) : "memory");
  return (signed __int8)__res;
}

static __inline__ signed __int16 __DEFAULT_FN_ATTRS
__ldtrs16(const volatile __int16 *__target) {
  signed __int32 __res;
  __asm__ __volatile__("ldtrsh %w0, [%1]" : "=r"(__res) : "r"(__target) : "memory");
  return (signed __int16)__res;
}

static __inline__ signed __int32 __DEFAULT_FN_ATTRS
__ldtrs32(const volatile __int32 *__target) {
  signed __int32 __res;
  __asm__ __volatile__("ldtrsw %0, [%1]" : "=r"(__res) : "r"(__target) : "memory");
  return __res;
}

static __inline__ void __DEFAULT_FN_ATTRS
__sttr8(volatile unsigned __int8 *__target, unsigned __int8 __value) {
  __asm__ __volatile__("sttrb %w0, [%1]"
                       :
                       : "r"((unsigned __int32)__value), "r"(__target)
                       : "memory");
}

static __inline__ void __DEFAULT_FN_ATTRS
__sttr16(volatile unsigned __int16 *__target, unsigned __int16 __value) {
  __asm__ __volatile__("sttrh %w0, [%1]"
                       :
                       : "r"((unsigned __int32)__value), "r"(__target)
                       : "memory");
}

static __inline__ void __DEFAULT_FN_ATTRS
__sttr32(volatile unsigned __int32 *__target, unsigned __int32 __value) {
  __asm__ __volatile__("sttr %w0, [%1]" : : "r"(__value), "r"(__target) : "memory");
}

static __inline__ void __DEFAULT_FN_ATTRS
__sttr64(volatile unsigned __int64 *__target, unsigned __int64 __value) {
  __asm__ __volatile__("sttr %0, [%1]" : : "r"(__value), "r"(__target) : "memory");
}

#if defined(__ARM_FEATURE_ATOMICS)
#define __ARM64INTR_LSE_ASM(INSN) INSN
#else
#define __ARM64INTR_LSE_ASM(INSN)                                              \
  ".arch_extension lse\n\t" INSN "\n\t.arch_extension nolse"
#endif

#define __ARM64INTR_DEF_SWP(NAME, MNEM)                                        \
  static __inline__ unsigned __int8 __DEFAULT_FN_ATTRS NAME##8(                \
      unsigned __int8 volatile *__target, unsigned __int8 __value) {           \
    unsigned __int32 __res;                                                    \
    __asm__ __volatile__(__ARM64INTR_LSE_ASM(MNEM "b %w1, %w0, [%2]")          \
                         : "=r"(__res)                                         \
                         : "r"((unsigned __int32)__value), "r"(__target)       \
                         : "memory");                                          \
    return (unsigned __int8)__res;                                             \
  }                                                                            \
  static __inline__ unsigned __int16 __DEFAULT_FN_ATTRS NAME##16(              \
      unsigned __int16 volatile *__target, unsigned __int16 __value) {         \
    unsigned __int32 __res;                                                    \
    __asm__ __volatile__(__ARM64INTR_LSE_ASM(MNEM "h %w1, %w0, [%2]")          \
                         : "=r"(__res)                                         \
                         : "r"((unsigned __int32)__value), "r"(__target)       \
                         : "memory");                                          \
    return (unsigned __int16)__res;                                            \
  }                                                                            \
  static __inline__ unsigned __int32 __DEFAULT_FN_ATTRS NAME##32(              \
      unsigned __int32 volatile *__target, unsigned __int32 __value) {         \
    unsigned __int32 __res;                                                    \
    __asm__ __volatile__(__ARM64INTR_LSE_ASM(MNEM " %w1, %w0, [%2]")           \
                         : "=r"(__res)                                         \
                         : "r"(__value), "r"(__target)                         \
                         : "memory");                                          \
    return __res;                                                              \
  }                                                                            \
  static __inline__ unsigned __int64 __DEFAULT_FN_ATTRS NAME##64(              \
      unsigned __int64 volatile *__target, unsigned __int64 __value) {         \
    unsigned __int64 __res;                                                    \
    __asm__ __volatile__(__ARM64INTR_LSE_ASM(MNEM " %1, %0, [%2]")             \
                         : "=r"(__res)                                         \
                         : "r"(__value), "r"(__target)                         \
                         : "memory");                                          \
    return __res;                                                              \
  }

__ARM64INTR_DEF_SWP(__swp, "swp")
__ARM64INTR_DEF_SWP(__swpa, "swpa")
__ARM64INTR_DEF_SWP(__swpl, "swpl")
__ARM64INTR_DEF_SWP(__swpal, "swpal")
#undef __ARM64INTR_DEF_SWP

#define __ARM64INTR_DEF_CAS(NAME, MNEM)                                        \
  static __inline__ unsigned __int8 __DEFAULT_FN_ATTRS NAME##8(                \
      unsigned __int8 volatile *__target, unsigned __int8 __comp,              \
      unsigned __int8 __value) {                                               \
    unsigned __int32 __res = __comp;                                           \
    __asm__ __volatile__(__ARM64INTR_LSE_ASM(MNEM "b %w0, %w1, [%2]")          \
                         : "+r"(__res)                                         \
                         : "r"((unsigned __int32)__value), "r"(__target)       \
                         : "memory");                                          \
    return (unsigned __int8)__res;                                             \
  }                                                                            \
  static __inline__ unsigned __int16 __DEFAULT_FN_ATTRS NAME##16(              \
      unsigned __int16 volatile *__target, unsigned __int16 __comp,            \
      unsigned __int16 __value) {                                              \
    unsigned __int32 __res = __comp;                                           \
    __asm__ __volatile__(__ARM64INTR_LSE_ASM(MNEM "h %w0, %w1, [%2]")          \
                         : "+r"(__res)                                         \
                         : "r"((unsigned __int32)__value), "r"(__target)       \
                         : "memory");                                          \
    return (unsigned __int16)__res;                                            \
  }                                                                            \
  static __inline__ unsigned __int32 __DEFAULT_FN_ATTRS NAME##32(              \
      unsigned __int32 volatile *__target, unsigned __int32 __comp,            \
      unsigned __int32 __value) {                                              \
    unsigned __int32 __res = __comp;                                           \
    __asm__ __volatile__(__ARM64INTR_LSE_ASM(MNEM " %w0, %w1, [%2]")           \
                         : "+r"(__res)                                         \
                         : "r"(__value), "r"(__target)                         \
                         : "memory");                                          \
    return __res;                                                              \
  }                                                                            \
  static __inline__ unsigned __int64 __DEFAULT_FN_ATTRS NAME##64(              \
      unsigned __int64 volatile *__target, unsigned __int64 __comp,            \
      unsigned __int64 __value) {                                              \
    unsigned __int64 __res = __comp;                                           \
    __asm__ __volatile__(__ARM64INTR_LSE_ASM(MNEM " %0, %1, [%2]")             \
                         : "+r"(__res)                                         \
                         : "r"(__value), "r"(__target)                         \
                         : "memory");                                          \
    return __res;                                                              \
  }

__ARM64INTR_DEF_CAS(__cas, "cas")
__ARM64INTR_DEF_CAS(__casa, "casa")
__ARM64INTR_DEF_CAS(__casl, "casl")
__ARM64INTR_DEF_CAS(__casal, "casal")
#undef __ARM64INTR_DEF_CAS
#undef __ARM64INTR_LSE_ASM

static __inline__ void *__DEFAULT_FN_ATTRS __xpaci(void *__pointer) {
#if defined(__ARM_FEATURE_PAUTH)
  __asm__("xpaci %0" : "+r"(__pointer));
#else
  __asm__(".arch_extension pauth\n\txpaci %0\n\t.arch_extension nopauth"
          : "+r"(__pointer));
#endif
  return __pointer;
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
