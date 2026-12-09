// RUN: %clang_cc1 -triple x86_64-pc-windows-msvc -fms-extensions -fms-compatibility \
// RUN:   -fms-compatibility-version=19.53 -ffreestanding -O2 -Wall -Wextra -Werror \
// RUN:   -emit-llvm %s -o - | FileCheck %s --check-prefixes=CHECK
// RUN: %clang_cc1 -x c -std=c11 -triple x86_64-pc-windows-msvc -fms-extensions \
// RUN:   -fms-compatibility -fms-compatibility-version=19.53 -ffreestanding -O2 \
// RUN:   -Wall -Wextra -Werror -emit-llvm %s -o - | FileCheck %s --check-prefixes=CHECK
// RUN: %clang_cc1 -triple aarch64-pc-windows-msvc -fms-extensions -fms-compatibility \
// RUN:   -fms-compatibility-version=19.53 -ffreestanding -O2 -Wall -Wextra -Werror \
// RUN:   -emit-llvm %s -o - | FileCheck %s --check-prefixes=CHECK
// RUN: %clang_cc1 -triple arm64ec-pc-windows-msvc -fms-extensions -fms-compatibility \
// RUN:   -fms-compatibility-version=19.53 -ffreestanding -O2 -Wall -Wextra -Werror \
// RUN:   -emit-llvm %s -o - | FileCheck %s --check-prefixes=CHECK,ARM64EC

typedef __SIZE_TYPE__ size_t;
#include <intrin.h>

#ifdef __cplusplus
#define EXTERN_C extern "C"
#else
#define EXTERN_C
#endif

// Constant-folded boundary tests verifying exact signed/unsigned saturation.

// CHECK-LABEL: define dso_local {{.*}}@const_add_i8_pos(
// CHECK: ret i32 127
EXTERN_C int const_add_i8_pos(void) { return (int)_sat_add_i8(100, 50); }

// CHECK-LABEL: define dso_local {{.*}}@const_add_i8_neg(
// CHECK: ret i32 -128
EXTERN_C int const_add_i8_neg(void) { return (int)_sat_add_i8(-100, -50); }

// CHECK-LABEL: define dso_local {{.*}}@const_add_i16_pos(
// CHECK: ret i32 32767
EXTERN_C int const_add_i16_pos(void) { return (int)_sat_add_i16(30000, 10000); }

// CHECK-LABEL: define dso_local {{.*}}@const_add_i16_neg(
// CHECK: ret i32 -32768
EXTERN_C int const_add_i16_neg(void) { return (int)_sat_add_i16(-30000, -10000); }

// CHECK-LABEL: define dso_local {{.*}}@const_add_i32_pos(
// CHECK: ret i32 2147483647
EXTERN_C int const_add_i32_pos(void) { return _sat_add_i32(2000000000, 2000000000); }

// CHECK-LABEL: define dso_local {{.*}}@const_add_i32_neg(
// CHECK: ret i32 -2147483648
EXTERN_C int const_add_i32_neg(void) { return _sat_add_i32(-2000000000, -2000000000); }

// CHECK-LABEL: define dso_local {{.*}}@const_add_i64_pos(
// CHECK: ret i64 9223372036854775807
EXTERN_C signed __int64 const_add_i64_pos(void) {
  return _sat_add_i64(9000000000000000000LL, 9000000000000000000LL);
}

// CHECK-LABEL: define dso_local {{.*}}@const_add_i64_neg(
// CHECK: ret i64 -9223372036854775808
EXTERN_C signed __int64 const_add_i64_neg(void) {
  return _sat_add_i64(-9000000000000000000LL, -9000000000000000000LL);
}

// CHECK-LABEL: define dso_local {{.*}}@const_add_u8(
// CHECK: ret i32 255
EXTERN_C unsigned const_add_u8(void) { return (unsigned)_sat_add_u8(200, 100); }

// CHECK-LABEL: define dso_local {{.*}}@const_add_u16(
// CHECK: ret i32 65535
EXTERN_C unsigned const_add_u16(void) { return (unsigned)_sat_add_u16(60000, 10000); }

// CHECK-LABEL: define dso_local {{.*}}@const_add_u32(
// CHECK: ret i32 -1
EXTERN_C unsigned const_add_u32(void) { return _sat_add_u32(4000000000U, 4000000000U); }

// CHECK-LABEL: define dso_local {{.*}}@const_add_u64(
// CHECK: ret i64 -1
EXTERN_C unsigned __int64 const_add_u64(void) {
  return _sat_add_u64(18000000000000000000ULL, 18000000000000000000ULL);
}

// CHECK-LABEL: define dso_local {{.*}}@const_sub_i8_neg(
// CHECK: ret i32 -128
EXTERN_C int const_sub_i8_neg(void) { return (int)_sat_sub_i8(-100, 50); }

// CHECK-LABEL: define dso_local {{.*}}@const_sub_i8_pos(
// CHECK: ret i32 127
EXTERN_C int const_sub_i8_pos(void) { return (int)_sat_sub_i8(0, (signed char)(-127 - 1)); }

// CHECK-LABEL: define dso_local {{.*}}@const_sub_i16_neg(
// CHECK: ret i32 -32768
EXTERN_C int const_sub_i16_neg(void) { return (int)_sat_sub_i16(-30000, 10000); }

// CHECK-LABEL: define dso_local {{.*}}@const_sub_i16_pos(
// CHECK: ret i32 32767
EXTERN_C int const_sub_i16_pos(void) { return (int)_sat_sub_i16(0, (signed short)(-32767 - 1)); }

// CHECK-LABEL: define dso_local {{.*}}@const_sub_i32_neg(
// CHECK: ret i32 -2147483648
EXTERN_C int const_sub_i32_neg(void) { return _sat_sub_i32(-2000000000, 2000000000); }

// CHECK-LABEL: define dso_local {{.*}}@const_sub_i64_neg(
// CHECK: ret i64 -9223372036854775808
EXTERN_C signed __int64 const_sub_i64_neg(void) {
  return _sat_sub_i64(-9000000000000000000LL, 9000000000000000000LL);
}

// CHECK-LABEL: define dso_local {{.*}}@const_sub_u8(
// CHECK: ret i32 0
EXTERN_C unsigned const_sub_u8(void) { return (unsigned)_sat_sub_u8(10, 50); }

// CHECK-LABEL: define dso_local {{.*}}@const_sub_u16(
// CHECK: ret i32 0
EXTERN_C unsigned const_sub_u16(void) { return (unsigned)_sat_sub_u16(10, 50); }

// CHECK-LABEL: define dso_local {{.*}}@const_sub_u32(
// CHECK: ret i32 0
EXTERN_C unsigned const_sub_u32(void) { return _sat_sub_u32(10U, 50U); }

// CHECK-LABEL: define dso_local {{.*}}@const_sub_u64(
// CHECK: ret i64 0
EXTERN_C unsigned __int64 const_sub_u64(void) { return _sat_sub_u64(10ULL, 50ULL); }

// Runtime argument lowering tests.

// CHECK-LABEL: define dso_local {{.*}}@rt_add_i32(
// CHECK: call {{.*}}@llvm.sadd.{{(sat|with\.overflow)}}.i32
EXTERN_C signed int rt_add_i32(signed int a, signed int b) {
  return _sat_add_i32(a, b);
}

// CHECK-LABEL: define dso_local {{.*}}@rt_add_u64(
// CHECK: call {{.*}}@llvm.uadd.{{(sat|with\.overflow)}}.i64
EXTERN_C unsigned __int64 rt_add_u64(unsigned __int64 a, unsigned __int64 b) {
  return _sat_add_u64(a, b);
}

// CHECK-LABEL: define dso_local {{.*}}@rt_sub_i64(
// CHECK: call {{.*}}@llvm.ssub.{{(sat|with\.overflow)}}.i64
EXTERN_C signed __int64 rt_sub_i64(signed __int64 a, signed __int64 b) {
  return _sat_sub_i64(a, b);
}

// CHECK-LABEL: define dso_local {{.*}}@rt_sub_u32(
// CHECK: call {{.*}}@llvm.usub.{{(sat|with\.overflow)}}.i32
EXTERN_C unsigned int rt_sub_u32(unsigned int a, unsigned int b) {
  return _sat_sub_u32(a, b);
}

#ifdef _M_ARM64EC
// ARM64EC-LABEL: define dso_local void @test_arm64x_thunk(
// ARM64EC: ret void
EXTERN_C void test_arm64x_thunk(void) {
  _Arm64XGenerateThunk(1);
}
#endif
