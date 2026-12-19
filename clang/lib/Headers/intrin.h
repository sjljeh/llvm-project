/* ===-------- intrin.h ---------------------------------------------------===
 *
 * Part of the LLVM Project, under the Apache License v2.0 with LLVM Exceptions.
 * See https://llvm.org/LICENSE.txt for license information.
 * SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
 *
 *===-----------------------------------------------------------------------===
 */

/* Only include this if we're compiling for the windows platform. */
#ifndef _MSC_VER
#include_next <intrin.h>
#else

#ifndef __INTRIN_H
#define __INTRIN_H
#ifndef __INTRIN_H_
#define __INTRIN_H_
#endif

#include <intrin0.h>

/* First include the standard intrinsics. */
#if defined(__i386__) || (defined(__x86_64__) && !defined(__arm64ec__))
#include <x86intrin.h>
#elif defined(__arm64ec__) && !defined(_DISABLE_SOFTINTRIN_)
#if __has_include(<immintrin.h>)
#include <immintrin.h>
#endif
#endif

#if defined(__arm__)
#include <armintr.h>
#endif

#if defined(__aarch64__) || defined(__arm64ec__)
#include <arm64intr.h>
#endif

#if defined(__ARM_ACLE)
#include <arm_acle.h>
#endif

/* For the definition of jmp_buf. */
#if __STDC_HOSTED__
#include <setjmp.h>
#endif

/* Define the default attributes for the functions in this file. */
#define __DEFAULT_FN_ATTRS __attribute__((__always_inline__, __nodebug__))

#if __x86_64__
#define __LPTRINT_TYPE__ __int64
#define __IPTRINT_TYPE__ __int64
#else
#define __LPTRINT_TYPE__ long
#define __IPTRINT_TYPE__ int
#endif

#ifdef __cplusplus
extern "C" {
#endif

#if defined(__MMX__)
/* And the random ones that aren't in those files. */
__m64 _m_from_float(float);
float _m_to_float(__m64);
#endif

/* Other assorted instruction intrinsics. */
void __cdecl __addfsbyte(unsigned long, unsigned char);
void __cdecl __addfsdword(unsigned long, unsigned long);
void __cdecl __addfsword(unsigned long, unsigned short);
void __cdecl __code_seg(const char *);
#if !defined(__arm64ec__) || defined(_DISABLE_SOFTINTRIN_) ||                    \
    !__has_include(<softintrin.h>)
void __cdecl __cpuid(int[4], int);
void __cdecl __cpuidex(int[4], int, int);
#endif
__int64 __cdecl __emul(int, int);
unsigned __int64 __cdecl __emulu(unsigned int, unsigned int);
unsigned int __cdecl __getcallerseflags(void);
void __cdecl __halt(void);
unsigned char __cdecl __inbyte(unsigned short);
void __cdecl __inbytestring(unsigned short, unsigned char *, unsigned long);
void __cdecl __incfsbyte(unsigned long);
void __cdecl __incfsdword(unsigned long);
void __cdecl __incfsword(unsigned long);
unsigned long __cdecl __indword(unsigned short);
void __cdecl __indwordstring(unsigned short, unsigned long *, unsigned long);
void __cdecl __int2c(void);
void __cdecl __invlpg(void *);
unsigned short __cdecl __inword(unsigned short);
void __cdecl __inwordstring(unsigned short, unsigned short *, unsigned long);
void __cdecl __lidt(void *);
unsigned __int64 __cdecl __ll_lshift(unsigned __int64, int);
__int64 __cdecl __ll_rshift(__int64, int);
#if !defined(__arm64ec__) || defined(_DISABLE_SOFTINTRIN_) ||                    \
    !__has_include(<softintrin.h>)
void __cdecl __movsb(unsigned char *, unsigned char const *, size_t);
void __cdecl __movsd(unsigned long *, unsigned long const *, size_t);
void __cdecl __movsw(unsigned short *, unsigned short const *, size_t);
#endif
void __cdecl __nop(void);
void __cdecl __nvreg_restore_fence(void);
void __cdecl __nvreg_save_fence(void);
void __cdecl __outbyte(unsigned short, unsigned char);
void __cdecl __outbytestring(unsigned short, unsigned char *, unsigned long);
void __cdecl __outdword(unsigned short, unsigned long);
void __cdecl __outdwordstring(unsigned short, unsigned long *, unsigned long);
void __cdecl __outword(unsigned short, unsigned short);
void __cdecl __outwordstring(unsigned short, unsigned short *, unsigned long);
unsigned __LPTRINT_TYPE__ __cdecl __readcr0(void);
unsigned __LPTRINT_TYPE__ __cdecl __readcr2(void);
unsigned __LPTRINT_TYPE__ __cdecl __readcr3(void);
unsigned __LPTRINT_TYPE__ __cdecl __readcr4(void);
unsigned __LPTRINT_TYPE__ __cdecl __readcr8(void);
unsigned __IPTRINT_TYPE__ __cdecl __readdr(unsigned int);
#ifdef __i386__
unsigned char __cdecl __readfsbyte(unsigned long);
unsigned short __cdecl __readfsword(unsigned long);
unsigned long __cdecl __readfsdword(unsigned long);
unsigned __int64 __cdecl __readfsqword(unsigned long);
#endif
unsigned __int64 __cdecl __readmsr(unsigned long);
unsigned __int64 __cdecl __readpmc(unsigned long);
unsigned long __cdecl __segmentlimit(unsigned long);
void __cdecl __sidt(void *);
#if !defined(__arm64ec__) || defined(_DISABLE_SOFTINTRIN_) ||                    \
    !__has_include(<softintrin.h>)
void __cdecl __stosb(unsigned char *, unsigned char, size_t);
void __cdecl __stosd(unsigned long *, unsigned long, size_t);
void __cdecl __stosw(unsigned short *, unsigned short, size_t);
#endif
void __cdecl __svm_clgi(void);
void __cdecl __svm_invlpga(void *, int);
void __cdecl __svm_skinit(int);
void __cdecl __svm_stgi(void);
void __cdecl __svm_vmload(size_t);
void __cdecl __svm_vmrun(size_t);
void __cdecl __svm_vmsave(size_t);
void __cdecl __ud2(void);
unsigned __int64 __cdecl __ull_rshift(unsigned __int64, int);
void __cdecl __vmx_off(void);
void __cdecl __vmx_vmptrst(unsigned __int64 *);
void __cdecl __wbinvd(void);
void __cdecl __writecr0(unsigned __IPTRINT_TYPE__);
void __cdecl __writecr2(unsigned __IPTRINT_TYPE__);
void __cdecl __writecr3(unsigned __IPTRINT_TYPE__);
void __cdecl __writecr4(unsigned __IPTRINT_TYPE__);
void __cdecl __writecr8(unsigned __IPTRINT_TYPE__);
void __cdecl __writedr(unsigned int, unsigned __IPTRINT_TYPE__);
void __cdecl __writefsbyte(unsigned long, unsigned char);
void __cdecl __writefsdword(unsigned long, unsigned long);
void __cdecl __writefsqword(unsigned long, unsigned __int64);
void __cdecl __writefsword(unsigned long, unsigned short);
void __cdecl __writemsr(unsigned long, unsigned __int64);
void *__cdecl _AddressOfReturnAddress(void);
unsigned char __cdecl _bittest(long const *, long);
unsigned char __cdecl _bittestandcomplement(long *, long);
unsigned char __cdecl _bittestandreset(long *, long);
unsigned char __cdecl _bittestandset(long *, long);
void __cdecl _disable(void);
void __cdecl _enable(void);
#ifdef __i386__
long __cdecl _InterlockedAddLargeStatistic(__int64 volatile *_Addend,
                                           long _Value);
#endif
unsigned char __cdecl _interlockedbittestandreset(long volatile *, long);
unsigned char __cdecl _interlockedbittestandset(long volatile *, long);
void *__cdecl _InterlockedCompareExchangePointer_HLEAcquire(void *volatile *,
                                                            void *, void *);
void *__cdecl _InterlockedCompareExchangePointer_HLERelease(void *volatile *,
                                                            void *, void *);
long __cdecl _InterlockedExchangeAdd_HLEAcquire(long volatile *, long);
long __cdecl _InterlockedExchangeAdd_HLERelease(long volatile *, long);
__int64 __cdecl _InterlockedExchangeAdd64_HLEAcquire(__int64 volatile *,
                                                     __int64);
__int64 __cdecl _InterlockedExchangeAdd64_HLERelease(__int64 volatile *,
                                                     __int64);
void __cdecl _ReadBarrier(void);
unsigned int __cdecl _rorx_u32(unsigned int, const unsigned int);
int __cdecl _sarx_i32(int, unsigned int);
#if __STDC_HOSTED__
int __cdecl _setjmp(jmp_buf);
#endif
unsigned int __cdecl _shlx_u32(unsigned int, unsigned int);
unsigned int __cdecl _shrx_u32(unsigned int, unsigned int);
void __cdecl _Store_HLERelease(long volatile *, long);
void __cdecl _Store64_HLERelease(__int64 volatile *, __int64);
void __cdecl _StorePointer_HLERelease(void *volatile *, void *);
void __cdecl _WriteBarrier(void);

/* These additional intrinsics are turned on in x64/amd64/x86_64 mode. */
#if defined(__x86_64__) && !defined(__arm64ec__)
void __cdecl __addgsbyte(unsigned long, unsigned char);
void __cdecl __addgsdword(unsigned long, unsigned long);
void __cdecl __addgsqword(unsigned long, unsigned __int64);
void __cdecl __addgsword(unsigned long, unsigned short);
void __cdecl __faststorefence(void);
void __cdecl __incgsbyte(unsigned long);
void __cdecl __incgsdword(unsigned long);
void __cdecl __incgsqword(unsigned long);
void __cdecl __incgsword(unsigned long);
void __cdecl __movsq(unsigned long long *, unsigned long long const *, size_t);
unsigned char __cdecl __readgsbyte(unsigned long);
unsigned long __cdecl __readgsdword(unsigned long);
unsigned __int64 __cdecl __readgsqword(unsigned long);
unsigned short __cdecl __readgsword(unsigned long);
void __cdecl __stosq(unsigned __int64 *, unsigned __int64, size_t);
unsigned char __cdecl __vmx_on(unsigned __int64 *);
unsigned char __cdecl __vmx_vmclear(unsigned __int64 *);
unsigned char __cdecl __vmx_vmlaunch(void);
unsigned char __cdecl __vmx_vmptrld(unsigned __int64 *);
unsigned char __cdecl __vmx_vmread(size_t, size_t *);
unsigned char __cdecl __vmx_vmresume(void);
unsigned char __cdecl __vmx_vmwrite(size_t, size_t);
void __cdecl __writegsbyte(unsigned long, unsigned char);
void __cdecl __writegsdword(unsigned long, unsigned long);
void __cdecl __writegsqword(unsigned long, unsigned __int64);
void __cdecl __writegsword(unsigned long, unsigned short);
unsigned char __cdecl _bittest16(short const *, short);
unsigned char __cdecl _bittest64(__int64 const *, __int64);
unsigned char __cdecl _bittestandcomplement16(short *, short);
unsigned char __cdecl _bittestandcomplement64(__int64 *, __int64);
unsigned char __cdecl _bittestandreset16(short *, short);
unsigned char __cdecl _bittestandreset64(__int64 *, __int64);
unsigned char __cdecl _bittestandset16(short *, short);
unsigned char __cdecl _bittestandset64(__int64 *, __int64);
long __cdecl _InterlockedAnd_np(long volatile *_Value, long _Mask);
short __cdecl _InterlockedAnd16_np(short volatile *_Value, short _Mask);
__int64 __cdecl _InterlockedAnd64_np(__int64 volatile *_Value, __int64 _Mask);
char __cdecl _InterlockedAnd8_np(char volatile *_Value, char _Mask);
unsigned char __cdecl _interlockedbittestandreset16(short volatile *, short);
unsigned char __cdecl _interlockedbittestandreset64(__int64 volatile *,
                                                    __int64);
unsigned char __cdecl _interlockedbittestandset16(short volatile *, short);
unsigned char __cdecl _interlockedbittestandset64(__int64 volatile *, __int64);
long __cdecl _InterlockedCompareExchange_np(long volatile *_Destination,
                                            long _Exchange, long _Comparand);
unsigned char __cdecl _InterlockedCompareExchange128_np(
    __int64 volatile *_Destination, __int64 _ExchangeHigh, __int64 _ExchangeLow,
    __int64 *_ComparandResult);
short __cdecl _InterlockedCompareExchange16_np(short volatile *_Destination,
                                               short _Exchange,
                                               short _Comparand);
__int64 __cdecl _InterlockedCompareExchange64_np(__int64 volatile *_Destination,
                                                 __int64 _Exchange,
                                                 __int64 _Comparand);
void *__cdecl _InterlockedCompareExchangePointer_np(void *volatile *_Destination,
                                                    void *_Exchange,
                                                    void *_Comparand);
long __cdecl _InterlockedOr_np(long volatile *_Value, long _Mask);
short __cdecl _InterlockedOr16_np(short volatile *_Value, short _Mask);
__int64 __cdecl _InterlockedOr64_np(__int64 volatile *_Value, __int64 _Mask);
char __cdecl _InterlockedOr8_np(char volatile *_Value, char _Mask);
long __cdecl _InterlockedXor_np(long volatile *_Value, long _Mask);
short __cdecl _InterlockedXor16_np(short volatile *_Value, short _Mask);
__int64 __cdecl _InterlockedXor64_np(__int64 volatile *_Value, __int64 _Mask);
char __cdecl _InterlockedXor8_np(char volatile *_Value, char _Mask);
unsigned __int64 __cdecl _rorx_u64(unsigned __int64, const unsigned int);
__int64 __cdecl _sarx_i64(__int64, unsigned int);
unsigned __int64 __cdecl _shlx_u64(unsigned __int64, unsigned int);
unsigned __int64 __cdecl _shrx_u64(unsigned __int64, unsigned int);
__int64 __cdecl __mulh(__int64, __int64);
unsigned __int64 __cdecl __umulh(unsigned __int64, unsigned __int64);
__int64 __cdecl _mul128(__int64, __int64, __int64 *);

#endif /* __x86_64__ */

/*----------------------------------------------------------------------------*\
|* movs, stos
\*----------------------------------------------------------------------------*/

#if defined(__i386__) || (defined(__x86_64__) && !defined(__arm64ec__))
#if !__has_builtin(__movsb)
static __inline__ void __DEFAULT_FN_ATTRS __movsb(unsigned char *__dst,
                                                  unsigned char const *__src,
                                                  size_t __n) {
#if defined(__x86_64__)
  __asm__ __volatile__("rep movsb"
                       : "+D"(__dst), "+S"(__src), "+c"(__n)
                       :
                       : "memory");
#else
  __asm__ __volatile__("xchg {%%esi, %1|%1, esi}\n"
                       "rep movsb\n"
                       "xchg {%%esi, %1|%1, esi}"
                       : "+D"(__dst), "+r"(__src), "+c"(__n)
                       :
                       : "memory");
#endif
}
static __inline__ void __DEFAULT_FN_ATTRS __movsd(unsigned long *__dst,
                                                  unsigned long const *__src,
                                                  size_t __n) {
#if defined(__x86_64__)
  __asm__ __volatile__("rep movs{l|d}"
                       : "+D"(__dst), "+S"(__src), "+c"(__n)
                       :
                       : "memory");
#else
  __asm__ __volatile__("xchg {%%esi, %1|%1, esi}\n"
                       "rep movs{l|d}\n"
                       "xchg {%%esi, %1|%1, esi}"
                       : "+D"(__dst), "+r"(__src), "+c"(__n)
                       :
                       : "memory");
#endif
}
static __inline__ void __DEFAULT_FN_ATTRS __movsw(unsigned short *__dst,
                                                  unsigned short const *__src,
                                                  size_t __n) {
#if defined(__x86_64__)
  __asm__ __volatile__("rep movsw"
                       : "+D"(__dst), "+S"(__src), "+c"(__n)
                       :
                       : "memory");
#else
  __asm__ __volatile__("xchg {%%esi, %1|%1, esi}\n"
                       "rep movsw\n"
                       "xchg {%%esi, %1|%1, esi}"
                       : "+D"(__dst), "+r"(__src), "+c"(__n)
                       :
                       : "memory");
#endif
}
static __inline__ void __DEFAULT_FN_ATTRS __stosd(unsigned long *__dst,
                                                  unsigned long __x,
                                                  size_t __n) {
  __asm__ __volatile__("rep stos{l|d}"
                       : "+D"(__dst), "+c"(__n)
                       : "a"(__x)
                       : "memory");
}
static __inline__ void __DEFAULT_FN_ATTRS __stosw(unsigned short *__dst,
                                                  unsigned short __x,
                                                  size_t __n) {
  __asm__ __volatile__("rep stosw"
                       : "+D"(__dst), "+c"(__n)
                       : "a"(__x)
                       : "memory");
}
#endif
#endif
#if defined(__x86_64__) && !defined(__arm64ec__)
#if !__has_builtin(__movsq)
static __inline__ void __DEFAULT_FN_ATTRS __movsq(
    unsigned long long *__dst, unsigned long long const *__src, size_t __n) {
  __asm__ __volatile__("rep movsq"
                       : "+D"(__dst), "+S"(__src), "+c"(__n)
                       :
                       : "memory");
}
static __inline__ void __DEFAULT_FN_ATTRS __stosq(unsigned __int64 *__dst,
                                                  unsigned __int64 __x,
                                                  size_t __n) {
  __asm__ __volatile__("rep stosq" : "+D"(__dst), "+c"(__n) : "a"(__x)
                       : "memory");
}
#endif
#endif

/*----------------------------------------------------------------------------*\
|* Misc
\*----------------------------------------------------------------------------*/
#if defined(__i386__) || (defined(__x86_64__) && !defined(__arm64ec__))
#if !__has_builtin(__halt)
static __inline__ void __DEFAULT_FN_ATTRS __halt(void) {
  __asm__ volatile("hlt");
}
#endif

#if !__has_builtin(__inbyte)
static __inline__ unsigned char __inbyte(unsigned short port) {
  unsigned char ret;
  __asm__ __volatile__("inb %w1, %b0" : "=a"(ret) : "Nd"(port));
  return ret;
}

static __inline__ unsigned short __inword(unsigned short port) {
  unsigned short ret;
  __asm__ __volatile__("inw %w1, %w0" : "=a"(ret) : "Nd"(port));
  return ret;
}

static __inline__ unsigned long __indword(unsigned short port) {
  unsigned long ret;
  __asm__ __volatile__("inl %w1, %k0" : "=a"(ret) : "Nd"(port));
  return ret;
}

static __inline__ void __outbyte(unsigned short port, unsigned char data) {
  __asm__ __volatile__("outb %b0, %w1" : : "a"(data), "Nd"(port));
}

static __inline__ void __outword(unsigned short port, unsigned short data) {
  __asm__ __volatile__("outw %w0, %w1" : : "a"(data), "Nd"(port));
}

static __inline__ void __outdword(unsigned short port, unsigned long data) {
  __asm__ __volatile__("outl %k0, %w1" : : "a"(data), "Nd"(port));
}
#endif
#endif

#if (defined(__i386__) || defined(__x86_64__) || defined(__aarch64__) ||       \
     defined(_M_RISCV64)) &&                                                   \
    (!__has_builtin(__nop))
static __inline__ void __DEFAULT_FN_ATTRS __nop(void) {
  __asm__ volatile("nop");
}
#endif

/*----------------------------------------------------------------------------*\
|* MS ARM and AArch64 specific
\*----------------------------------------------------------------------------*/
#if defined(__arm__) || defined(__aarch64__) || defined(__arm64ec__)
long _InterlockedAdd(long volatile *, long);
long _InterlockedAdd_acq(long volatile *, long);
long _InterlockedAdd_nf(long volatile *, long);
long _InterlockedAdd_rel(long volatile *, long);
__int64 _InterlockedAdd64(__int64 volatile *, __int64);
__int64 _InterlockedAdd64_acq(__int64 volatile *, __int64);
__int64 _InterlockedAdd64_nf(__int64 volatile *, __int64);
__int64 _InterlockedAdd64_rel(__int64 volatile *, __int64);

double _CopyDoubleFromInt64(__int64);
float _CopyFloatFromInt32(__int32);
__int32 _CopyInt32FromFloat(float);
__int64 _CopyInt64FromDouble(double);

unsigned int _CountLeadingOnes(unsigned long);
unsigned int _CountLeadingOnes64(unsigned __int64);
unsigned int _CountLeadingSigns(long);
unsigned int _CountLeadingSigns64(__int64);
unsigned int _CountOneBits(unsigned long);
unsigned int _CountOneBits64(unsigned __int64);

void __cdecl __prefetch(const void *);
#endif

/*----------------------------------------------------------------------------*\
|* MS ARM specific
\*----------------------------------------------------------------------------*/
#if defined(__arm__)
unsigned short __cdecl _byteswap_ushort(unsigned short val);
unsigned long __cdecl _byteswap_ulong(unsigned long val);
unsigned __int64 __cdecl _byteswap_uint64(unsigned __int64 val);

long _MulHigh(long, long);
unsigned long _MulUnsignedHigh(unsigned long, unsigned long);
int _ReadStatusReg(int);
void _WriteStatusReg(int, int, int);
void __cdecl __prefetchw(const void *);
unsigned __int64 __rdpmccntr64(void);
unsigned int __swi(unsigned int, ...);
unsigned int __svc(unsigned int, ...);
unsigned int __hvc(unsigned int, ...);
int __trap(int, ...);
int _AddSatInt(int, int);
int _SubSatInt(int, int);
int _DAddSatInt(int, int);
int _DSubSatInt(int, int);
int _isunordered(double, double);
int _isunorderedf(float, float);
#endif

/*----------------------------------------------------------------------------*\
|* MS AArch64 specific
\*----------------------------------------------------------------------------*/
#if defined(__aarch64__) || defined(__arm64ec__)
unsigned __int64 __getReg(int);
double __getRegFp(int _Reg);
void __setReg(int, unsigned __int64);
void __setRegFp(int, double);
unsigned char _bittest16(short const *, short);
unsigned char _bittestandcomplement16(short *, short);
unsigned char _bittestandreset16(short *, short);
unsigned char _bittestandset16(short *, short);
unsigned char _interlockedbittestandreset16(short volatile *, short);
unsigned char _interlockedbittestandreset16_acq(short volatile *, short);
unsigned char _interlockedbittestandreset16_nf(short volatile *, short);
unsigned char _interlockedbittestandreset16_rel(short volatile *, short);
unsigned char _interlockedbittestandreset_acq(long volatile *, long);
unsigned char _interlockedbittestandreset_nf(long volatile *, long);
unsigned char _interlockedbittestandreset_rel(long volatile *, long);
unsigned char _interlockedbittestandreset64_acq(__int64 volatile *, __int64);
unsigned char _interlockedbittestandreset64_nf(__int64 volatile *, __int64);
unsigned char _interlockedbittestandreset64_rel(__int64 volatile *, __int64);
unsigned char _interlockedbittestandset16(short volatile *, short);
unsigned char _interlockedbittestandset16_acq(short volatile *, short);
unsigned char _interlockedbittestandset16_nf(short volatile *, short);
unsigned char _interlockedbittestandset16_rel(short volatile *, short);
unsigned char _interlockedbittestandset_acq(long volatile *, long);
unsigned char _interlockedbittestandset_nf(long volatile *, long);
unsigned char _interlockedbittestandset_rel(long volatile *, long);
unsigned char _interlockedbittestandset64_acq(__int64 volatile *, __int64);
unsigned char _interlockedbittestandset64_nf(__int64 volatile *, __int64);
unsigned char _interlockedbittestandset64_rel(__int64 volatile *, __int64);
__int64 _ReadStatusReg(int);
void _WriteStatusReg(int, __int64);
unsigned int __sys(int, __int64);

unsigned short __cdecl _byteswap_ushort(unsigned short val);
unsigned long __cdecl _byteswap_ulong (unsigned long val);
unsigned __int64 __cdecl _byteswap_uint64(unsigned __int64 val);

__int64 __mulh(__int64 __a, __int64 __b);
unsigned __int64 __umulh(unsigned __int64 __a, unsigned __int64 __b);

void __break(int);

#if defined(__arm64ec__)
void _Arm64XGenerateThunk(unsigned int);
#endif

void __writex18byte(unsigned long offset, unsigned char data);
void __writex18word(unsigned long offset, unsigned short data);
void __writex18dword(unsigned long offset, unsigned long data);
void __writex18qword(unsigned long offset, unsigned __int64 data);

unsigned char __readx18byte(unsigned long offset);
unsigned short __readx18word(unsigned long offset);
unsigned long __readx18dword(unsigned long offset);
unsigned __int64 __readx18qword(unsigned long offset);

void __addx18byte(unsigned long offset, unsigned char data);
void __addx18word(unsigned long offset, unsigned short data);
void __addx18dword(unsigned long offset, unsigned long data);
void __addx18qword(unsigned long offset, unsigned __int64 data);

void __incx18byte(unsigned long offset);
void __incx18word(unsigned long offset);
void __incx18dword(unsigned long offset);
void __incx18qword(unsigned long offset);

unsigned int __hlt(unsigned int, ...);
unsigned int __hvc(unsigned int, ...);
unsigned int __svc(unsigned int, ...);

void __cdecl __prefetch2(const void *, unsigned char);

#define __emit(__opcode)                                                       \
  __asm__ __volatile__(".inst %c0"                                             \
                       :                                                       \
                       : "i"((unsigned __int64)(unsigned __int32)(__opcode)))

#endif

/*----------------------------------------------------------------------------*\
|* MS RISC-V 64-bit specific
\*----------------------------------------------------------------------------*/
#if defined(_M_RISCV64)
long _InterlockedAdd(long volatile *, long);
long _InterlockedAdd_acq(long volatile *, long);
long _InterlockedAdd_nf(long volatile *, long);
long _InterlockedAdd_rel(long volatile *, long);
__int64 _InterlockedAdd64(__int64 volatile *, __int64);
__int64 _InterlockedAdd64_acq(__int64 volatile *, __int64);
__int64 _InterlockedAdd64_nf(__int64 volatile *, __int64);
__int64 _InterlockedAdd64_rel(__int64 volatile *, __int64);

unsigned char _bittest16(short const *, short);
unsigned char _bittest64(__int64 const *, __int64);
unsigned char _bittestandcomplement16(short *, short);
unsigned char _bittestandcomplement64(__int64 *, __int64);
unsigned char _bittestandreset16(short *, short);
unsigned char _bittestandreset64(__int64 *, __int64);
unsigned char _bittestandset16(short *, short);
unsigned char _bittestandset64(__int64 *, __int64);
unsigned char _interlockedbittestandreset16(short volatile *, short);
unsigned char _interlockedbittestandreset16_acq(short volatile *, short);
unsigned char _interlockedbittestandreset16_nf(short volatile *, short);
unsigned char _interlockedbittestandreset16_rel(short volatile *, short);
unsigned char _interlockedbittestandreset64(__int64 volatile *, __int64);
unsigned char _interlockedbittestandreset64_acq(__int64 volatile *, __int64);
unsigned char _interlockedbittestandreset64_nf(__int64 volatile *, __int64);
unsigned char _interlockedbittestandreset64_rel(__int64 volatile *, __int64);
unsigned char _interlockedbittestandset16(short volatile *, short);
unsigned char _interlockedbittestandset16_acq(short volatile *, short);
unsigned char _interlockedbittestandset16_nf(short volatile *, short);
unsigned char _interlockedbittestandset16_rel(short volatile *, short);
unsigned char _interlockedbittestandset64(__int64 volatile *, __int64);
unsigned char _interlockedbittestandset64_acq(__int64 volatile *, __int64);
unsigned char _interlockedbittestandset64_nf(__int64 volatile *, __int64);
unsigned char _interlockedbittestandset64_rel(__int64 volatile *, __int64);

__int64 __mulh(__int64 __a, __int64 __b);
unsigned __int64 __umulh(unsigned __int64 __a, unsigned __int64 __b);
void __yield(void);

#ifndef _MM_HINT_NTA
#define _MM_HINT_NTA 0
#endif
#ifndef _MM_HINT_T2
#define _MM_HINT_T2 1
#endif
#ifndef _MM_HINT_T1
#define _MM_HINT_T1 2
#endif
#ifndef _MM_HINT_T0
#define _MM_HINT_T0 3
#endif
#ifndef _MM_HINT_ET1
#define _MM_HINT_ET1 6
#endif
#ifndef _MM_HINT_ET0
#define _MM_HINT_ET0 7
#endif
#endif

/*----------------------------------------------------------------------------*\
|* MS IA-64 specific
\*----------------------------------------------------------------------------*/
#if defined(__ia64__)
unsigned short __cdecl _byteswap_ushort(unsigned short _Val);
unsigned long __cdecl _byteswap_ulong(unsigned long _Val);
unsigned __int64 __cdecl _byteswap_uint64(unsigned __int64 _Val);

__int64 __mulh(__int64 _Multiplier, __int64 _Multiplicand);
unsigned __int64 __umulh(unsigned __int64 _Multiplier,
                         unsigned __int64 _Multiplicand);
__int64 __MULH(__int64 _Multiplier, __int64 _Multiplicand);
unsigned __int64 __UMULH(unsigned __int64 _Multiplier,
                         unsigned __int64 _Multiplicand);

unsigned __int64 __getReg(int _Reg);
void __setReg(int _Reg, unsigned __int64 _Value);
void __mf(void);
void __mfa(void);
void __synci(void);
void __isrlz(void);
void __dsrlz(void);
void __invalat(void);
void __fwb(void);
void __flushrs(void);
void __yield(void);
void __break(int _Imm);
void __rsm(int _Mask);
void __ssm(int _Mask);
void __rum(int _Mask);
void __sum(int _Mask);

void *_rdteb(void);
void *_rdtebex(void);
void __fc(__int64 _Addr);
void __fci(void *_Addr);
void __lfetch(int _Level, void const volatile *_Addr);
void __lfetchfault(int _Level, void const volatile *_Addr);
void __lfetch_excl(int _Level, void const volatile *_Addr);
void __lfetchfault_excl(int _Level, void const volatile *_Addr);
void _ReleaseSpinLock(unsigned __int64 *_Lock);

__int64 __thash(__int64 _Addr);
__int64 __ttag(__int64 _Addr);
__int64 __tpa(__int64 _Addr);
__int64 __tak(__int64 _Addr);
void __ptce(__int64 _Addr);
void __ptcl(__int64 _Addr, __int64 _Size);
void __ptcg(__int64 _Addr, __int64 _Size);
void __ptcga(__int64 _Addr, __int64 _Size);
void __ptri(__int64 _Addr, __int64 _Size);
void __ptrd(__int64 _Addr, __int64 _Size);
void __itcd(__int64 _Addr);
void __itci(__int64 _Addr);
void __itrd(__int64 _Slot, __int64 _Addr);
void __itri(__int64 _Slot, __int64 _Addr);
void __loadrs(void);
void __copy_br(void);
#endif

/*----------------------------------------------------------------------------*\
|* Saturating arithmetic intrinsics (MSVC 17.11+)
\*----------------------------------------------------------------------------*/
static __inline__ signed char __DEFAULT_FN_ATTRS
_sat_add_i8(signed char __a, signed char __b) {
  signed char __res;
  if (__builtin_add_overflow(__a, __b, &__res)) {
    if (__a < 0)
      return (signed char)(-127 - 1);
    return (signed char)127;
  }
  return __res;
}

static __inline__ signed short __DEFAULT_FN_ATTRS
_sat_add_i16(signed short __a, signed short __b) {
  signed short __res;
  if (__builtin_add_overflow(__a, __b, &__res)) {
    if (__a < 0)
      return (signed short)(-32767 - 1);
    return (signed short)32767;
  }
  return __res;
}

static __inline__ signed int __DEFAULT_FN_ATTRS
_sat_add_i32(signed int __a, signed int __b) {
  signed int __res;
  if (__builtin_add_overflow(__a, __b, &__res)) {
    if (__a < 0)
      return -2147483647 - 1;
    return 2147483647;
  }
  return __res;
}

static __inline__ signed __int64 __DEFAULT_FN_ATTRS
_sat_add_i64(signed __int64 __a, signed __int64 __b) {
  signed __int64 __res;
  if (__builtin_add_overflow(__a, __b, &__res)) {
    signed __int64 __max = (signed __int64)(~((unsigned __int64)0) >> 1);
    if (__a < 0)
      return -__max - 1;
    return __max;
  }
  return __res;
}

static __inline__ unsigned char __DEFAULT_FN_ATTRS
_sat_add_u8(unsigned char __a, unsigned char __b) {
  unsigned char __res;
  if (__builtin_add_overflow(__a, __b, &__res))
    return (unsigned char)0xFFu;
  return __res;
}

static __inline__ unsigned short __DEFAULT_FN_ATTRS
_sat_add_u16(unsigned short __a, unsigned short __b) {
  unsigned short __res;
  if (__builtin_add_overflow(__a, __b, &__res))
    return (unsigned short)0xFFFFu;
  return __res;
}

static __inline__ unsigned int __DEFAULT_FN_ATTRS
_sat_add_u32(unsigned int __a, unsigned int __b) {
  unsigned int __res;
  if (__builtin_add_overflow(__a, __b, &__res))
    return ~0u;
  return __res;
}

static __inline__ unsigned __int64 __DEFAULT_FN_ATTRS
_sat_add_u64(unsigned __int64 __a, unsigned __int64 __b) {
  unsigned __int64 __res;
  if (__builtin_add_overflow(__a, __b, &__res))
    return ~((unsigned __int64)0);
  return __res;
}

static __inline__ signed char __DEFAULT_FN_ATTRS
_sat_sub_i8(signed char __a, signed char __b) {
  signed char __res;
  if (__builtin_sub_overflow(__a, __b, &__res)) {
    if (__a < 0)
      return (signed char)(-127 - 1);
    return (signed char)127;
  }
  return __res;
}

static __inline__ signed short __DEFAULT_FN_ATTRS
_sat_sub_i16(signed short __a, signed short __b) {
  signed short __res;
  if (__builtin_sub_overflow(__a, __b, &__res)) {
    if (__a < 0)
      return (signed short)(-32767 - 1);
    return (signed short)32767;
  }
  return __res;
}

static __inline__ signed int __DEFAULT_FN_ATTRS
_sat_sub_i32(signed int __a, signed int __b) {
  signed int __res;
  if (__builtin_sub_overflow(__a, __b, &__res)) {
    if (__a < 0)
      return -2147483647 - 1;
    return 2147483647;
  }
  return __res;
}

static __inline__ signed __int64 __DEFAULT_FN_ATTRS
_sat_sub_i64(signed __int64 __a, signed __int64 __b) {
  signed __int64 __res;
  if (__builtin_sub_overflow(__a, __b, &__res)) {
    signed __int64 __max = (signed __int64)(~((unsigned __int64)0) >> 1);
    if (__a < 0)
      return -__max - 1;
    return __max;
  }
  return __res;
}

static __inline__ unsigned char __DEFAULT_FN_ATTRS
_sat_sub_u8(unsigned char __a, unsigned char __b) {
  unsigned char __res;
  if (__builtin_sub_overflow(__a, __b, &__res))
    return 0;
  return __res;
}

static __inline__ unsigned short __DEFAULT_FN_ATTRS
_sat_sub_u16(unsigned short __a, unsigned short __b) {
  unsigned short __res;
  if (__builtin_sub_overflow(__a, __b, &__res))
    return 0;
  return __res;
}

static __inline__ unsigned int __DEFAULT_FN_ATTRS
_sat_sub_u32(unsigned int __a, unsigned int __b) {
  unsigned int __res;
  if (__builtin_sub_overflow(__a, __b, &__res))
    return 0;
  return __res;
}

static __inline__ unsigned __int64 __DEFAULT_FN_ATTRS
_sat_sub_u64(unsigned __int64 __a, unsigned __int64 __b) {
  unsigned __int64 __res;
  if (__builtin_sub_overflow(__a, __b, &__res))
    return 0;
  return __res;
}

/*----------------------------------------------------------------------------*\
|* Privileged intrinsics
\*----------------------------------------------------------------------------*/
#if defined(__i386__) || (defined(__x86_64__) && !defined(__arm64ec__))
#if !__has_builtin(__readmsr)
static __inline__ unsigned __int64 __DEFAULT_FN_ATTRS
__readmsr(unsigned long __register) {
  // Loads the contents of a 64-bit model specific register (MSR) specified in
  // the ECX register into registers EDX:EAX. The EDX register is loaded with
  // the high-order 32 bits of the MSR and the EAX register is loaded with the
  // low-order 32 bits. If less than 64 bits are implemented in the MSR being
  // read, the values returned to EDX:EAX in unimplemented bit locations are
  // undefined.
  unsigned long __edx;
  unsigned long __eax;
  __asm__ ("rdmsr" : "=d"(__edx), "=a"(__eax) : "c"(__register));
  return (((unsigned __int64)__edx) << 32) | (unsigned __int64)__eax;
}

static __inline__ unsigned __LPTRINT_TYPE__ __DEFAULT_FN_ATTRS __readcr3(void) {
  unsigned __LPTRINT_TYPE__ __cr3_val;
  __asm__ __volatile__(
                       "mov {%%cr3, %0|%0, cr3}"
                       : "=r"(__cr3_val)
                       :
                       : "memory");
  return __cr3_val;
}

static __inline__ void __DEFAULT_FN_ATTRS
__writecr3(unsigned __IPTRINT_TYPE__ __cr3_val) {
  __asm__ ("mov {%0, %%cr3|cr3, %0}" : : "r"(__cr3_val) : "memory");
}
#endif
#endif

#ifdef __cplusplus
}
#endif

#if (defined(__arm64ec__) ||                                                   \
     (defined(__aarch64__) && defined(USE_SOFT_INTRINSICS))) &&                \
    !defined(_DISABLE_SOFTINTRIN_)
#if __has_include(<softintrin.h>)
#include <softintrin.h>
#endif
#endif

#undef __LPTRINT_TYPE__
#undef __IPTRINT_TYPE__

#undef __DEFAULT_FN_ATTRS

#endif /* __INTRIN_H */
#endif /* _MSC_VER */
