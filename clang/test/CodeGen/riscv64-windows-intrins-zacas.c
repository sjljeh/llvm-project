// RUN: %clang_cc1 -ffreestanding -fms-extensions -fms-compatibility -fms-compatibility-version=19.00 \
// RUN:   -triple riscv64-pc-windows-msvc -emit-llvm %s -o - \
// RUN:   | FileCheck %s
// RUN: %clang_cc1 -ffreestanding -fms-extensions -fms-compatibility -fms-compatibility-version=19.00 \
// RUN:   -triple riscv64-pc-windows-msvc -target-feature +zacas -Werror=atomic-alignment -emit-llvm %s -o - \
// RUN:   | FileCheck %s
// RUN: %clang_cl --target=riscv64-pc-windows-msvc /c -fsyntax-only -Xclang -ffreestanding -- %s
// RUN: %clang_cl --target=riscv64-pc-windows-msvc /J /DTEST_UNSIGNED_CHAR /c -fsyntax-only -Xclang -ffreestanding -- %s

typedef __SIZE_TYPE__ size_t;
#include <intrin.h>

#ifdef TEST_UNSIGNED_CHAR
_Static_assert((char)-1 > 0, "/J must make char unsigned");
#else
_Static_assert((char)-1 < 0, "char must be signed by default on Windows RISC-V64");
#endif

#ifdef __riscv_zacas
#ifndef __GCC_HAVE_SYNC_COMPARE_AND_SWAP_16
#error "__GCC_HAVE_SYNC_COMPARE_AND_SWAP_16 must be defined with +zacas"
#endif
_Static_assert(__atomic_always_lock_free(16, 0), "16-byte atomics must be lock-free with +zacas");
#else
#ifdef __GCC_HAVE_SYNC_COMPARE_AND_SWAP_16
#error "__GCC_HAVE_SYNC_COMPARE_AND_SWAP_16 must not be defined without +zacas"
#endif
_Static_assert(!__atomic_always_lock_free(16, 0), "16-byte atomics are not lock-free without +zacas");
#endif

// CHECK-LABEL: define dso_local void @test_mm_prefetch(ptr noundef %p)
void test_mm_prefetch(const char *p) {
  // CHECK: call void @llvm.prefetch.p0(ptr {{.*}}, i32 0, i32 0, i32 1)
  _mm_prefetch(p, _MM_HINT_NTA);
  // CHECK: call void @llvm.prefetch.p0(ptr {{.*}}, i32 0, i32 3, i32 1)
  _mm_prefetch(p, _MM_HINT_T0);
  // CHECK: call void @llvm.prefetch.p0(ptr {{.*}}, i32 1, i32 3, i32 1)
  _mm_prefetch(p, _MM_HINT_ET0);
}

// CHECK-LABEL: define dso_local ptr @test_cas_ptr_nf(
void *test_cas_ptr_nf(void *volatile *dest, void *exch, void *cmp) {
  // CHECK: cmpxchg volatile ptr {{.*}} monotonic monotonic
  return _InterlockedCompareExchangePointer_nf(dest, exch, cmp);
}

// CHECK-LABEL: define dso_local zeroext i8 @test_cas128_ms(
unsigned char test_cas128_ms(__int64 volatile *dest, __int64 hi, __int64 lo,
                             __int64 *cmp) {
  // CHECK: cmpxchg volatile ptr {{.*}}, i128 {{.*}}, i128 {{.*}} seq_cst seq_cst, align 16
  return _InterlockedCompareExchange128(dest, hi, lo, cmp);
}

// CHECK-LABEL: define dso_local zeroext i1 @test_c11_cas128(
_Bool test_c11_cas128(_Atomic(__int128) *dest, __int128 *expected,
                      __int128 desired) {
  // CHECK: cmpxchg ptr {{.*}}, i128 {{.*}}, i128 {{.*}} seq_cst seq_cst, align 16
  return __c11_atomic_compare_exchange_strong(
      dest, expected, desired, __ATOMIC_SEQ_CST, __ATOMIC_SEQ_CST);
}
