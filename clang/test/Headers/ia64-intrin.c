// REQUIRES: ia64-registered-target

// RUN: %clang_cc1 -triple ia64-pc-windows-msvc -O1 \
// RUN:   -isystem %S/Inputs/include \
// RUN:   -fms-extensions -fms-compatibility -fms-compatibility-version=16.00 \
// RUN:   -Werror -emit-llvm -o - %s | FileCheck %s
// RUN: %clang_cc1 -triple ia64-pc-windows-msvc -x c++ -O1 \
// RUN:   -isystem %S/Inputs/include \
// RUN:   -fms-extensions -fms-compatibility -fms-compatibility-version=16.00 \
// RUN:   -Werror -emit-llvm -o - %s | FileCheck %s

typedef __SIZE_TYPE__ size_t;

#include <intrin.h>

#ifdef __cplusplus
extern "C" {
#endif

// Verify explicit MSVC-style redeclarations of IgnoreSignature intrinsics
// (__m64_popcnt with aggregate __m64, __fci with void *, NtCurrentTeb with
// struct _TEB *) compile with zero conflicting-types errors and still lower as
// target builtins.
typedef union __m64 {
  unsigned __int64 m64_u64;
} __m64;
struct _TEB;

__m64 __m64_popcnt(__m64);
void __fci(void *);
struct _TEB *NtCurrentTeb(void);

// CHECK-LABEL: define dso_local {{.*}}i8 @test_bitscan64(
// CHECK: call {{.*}}i64 @llvm.cttz.i64(
// CHECK: call {{.*}}i64 @llvm.ctlz.i64(
unsigned char test_bitscan64(unsigned long *idx1, unsigned long *idx2,
                             unsigned __int64 mask) {
  unsigned char a = _BitScanForward64(idx1, mask);
  unsigned char b = _BitScanReverse64(idx2, mask);
  return (unsigned char)(a + b);
}

// CHECK-LABEL: define dso_local {{.*}}i64 @test_interlocked64(
// CHECK: atomicrmw add ptr
// CHECK: atomicrmw add ptr
__int64 test_interlocked64(__int64 volatile *p, __int64 v) {
  __int64 a = _InterlockedExchangeAdd64(p, v);
  __int64 b = _InterlockedIncrement64_acq(p);
  return a + b;
}

// CHECK-LABEL: define dso_local {{.*}}i64 @test_mul128(
// CHECK: mul {{.*}}i128
// CHECK: mul {{.*}}i128
__int64 test_mul128(__int64 a, __int64 b, __int64 *hi,
                    unsigned __int64 ua, unsigned __int64 ub,
                    unsigned __int64 *uhi) {
  __int64 s = _mul128(a, b, hi);
  unsigned __int64 u = _umul128(ua, ub, uhi);
  return s + (__int64)u;
}

// CHECK-LABEL: define dso_local {{.*}}i64 @test_system_and_redecl(
// CHECK: call void @llvm.ia64.mf()
// CHECK: call void @llvm.ia64.fci(ptr
// CHECK: call {{.*}}i64 @llvm.ia64.popcnt(
// CHECK: call {{.*}}ptr @llvm.ia64.ntcurrentteb()
// CHECK: call {{.*}}i64 @llvm.bswap.i64(
// CHECK: call {{.*}}i64 @llvm.ia64.umulh(
unsigned __int64 test_system_and_redecl(void *p, __m64 v,
                                        unsigned __int64 x,
                                        unsigned __int64 y) {
  __mf();
  __fci(p);
  __m64 pc = __m64_popcnt(v);
  struct _TEB *teb = NtCurrentTeb();
  return pc.m64_u64 + _byteswap_uint64(x) + __umulh(x, y) +
         (unsigned __int64)teb;
}

#ifdef __cplusplus
}
#endif
