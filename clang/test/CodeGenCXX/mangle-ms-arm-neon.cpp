// RUN: %clang_cc1 -triple thumbv7-windows-msvc -emit-llvm -o - %s | FileCheck %s
// RUN: %clang_cc1 -triple thumbv7-windows-msvc -fclang-abi-compat=23 -emit-llvm -o - %s | FileCheck %s --check-prefix=ABI23

typedef __attribute__((neon_vector_type(8))) signed char int8x8_t;
typedef __attribute__((neon_vector_type(2))) int int32x2_t;
typedef __attribute__((neon_vector_type(4))) float float32x4_t;
typedef __attribute__((neon_vector_type(2))) unsigned long long uint64x2_t;
typedef __attribute__((neon_polyvector_type(8))) signed char poly8x8_t;
typedef __attribute__((neon_polyvector_type(8))) short poly16x8_t;
typedef __attribute__((neon_polyvector_type(2))) long long poly64x2_t;

void f_i8x8(int8x8_t) {}
// CHECK: define dso_local arm_aapcs_vfpcc void @"?f_i8x8@@YAXT__n64@@@Z"(
// ABI23: define dso_local arm_aapcs_vfpcc void @"?f_i8x8@@YAXT?$__vector@C$07@__clang@@@Z"(

void f_i32x2(int32x2_t) {}
// CHECK: define dso_local arm_aapcs_vfpcc void @"?f_i32x2@@YAXT__n64@@@Z"(

void f_f32x4(float32x4_t) {}
// CHECK: define dso_local arm_aapcs_vfpcc void @"?f_f32x4@@YAXT__n128@@@Z"(

void f_u64x2(uint64x2_t) {}
// CHECK: define dso_local arm_aapcs_vfpcc void @"?f_u64x2@@YAXT__n128@@@Z"(

void f_p8x8(poly8x8_t) {}
// CHECK: define dso_local arm_aapcs_vfpcc void @"?f_p8x8@@YAXT__n64@@@Z"(

void f_p16x8(poly16x8_t) {}
// CHECK: define dso_local arm_aapcs_vfpcc void @"?f_p16x8@@YAXT__n128@@@Z"(

void f_p64x2(poly64x2_t) {}
// CHECK: define dso_local arm_aapcs_vfpcc void @"?f_p64x2@@YAXT__n128@@@Z"(
