// RUN: %clang_cc1 -triple x86_64-pc-windows-msvc -fms-extensions -fms-compatibility -fms-compatibility-version=19 -ffreestanding -emit-llvm -o - %s | FileCheck %s

#include <immintrin.h>

// CHECK-LABEL: define dso_local i64 @test_udiv128(
// CHECK: call { i64, i64 } asm sideeffect "$(divq $2$|div $2$)", "={ax},={dx},r,0,1,~{cc},~{dirflag},~{fpsr},~{flags}"(i64 {{.*}}, i64 {{.*}}, i64 {{.*}})
unsigned __int64 test_udiv128(unsigned __int64 hi, unsigned __int64 lo,
                              unsigned __int64 divisor, unsigned __int64 *rem) {
  return _udiv128(hi, lo, divisor, rem);
}

// CHECK-LABEL: define dso_local i64 @test_div128(
// CHECK: call { i64, i64 } asm sideeffect "$(idivq $2$|idiv $2$)", "={ax},={dx},r,0,1,~{cc},~{dirflag},~{fpsr},~{flags}"(i64 {{.*}}, i64 {{.*}}, i64 {{.*}})
__int64 test_div128(__int64 hi, __int64 lo, __int64 divisor, __int64 *rem) {
  return _div128(hi, lo, divisor, rem);
}
