// RUN: %clang_cc1 -triple aarch64-pc-windows-msvc -fms-extensions -emit-llvm -o - %s | FileCheck %s --check-prefix=ALIASED
// RUN: %clang_cc1 -triple aarch64-pc-windows-msvc -fms-extensions -fno-arm64-aliased-neon-types -emit-llvm -o - %s | FileCheck %s --check-prefix=DISTINCT
// RUN: %clang_cc1 -triple aarch64-pc-windows-msvc -fms-extensions -fclang-abi-compat=23 -emit-llvm -o - %s | FileCheck %s --check-prefix=ABI23

typedef __attribute__((neon_vector_type(4))) float float32x4_t;
typedef __attribute__((neon_vector_type(2))) double float64x2_t;
typedef __attribute__((neon_vector_type(2))) long long int64x2_t;
typedef __attribute__((neon_vector_type(2))) int int32x2_t;
typedef __attribute__((neon_vector_type(16))) unsigned char uint8x16_t;
typedef __attribute__((neon_polyvector_type(16))) unsigned char poly8x16_t;
typedef __attribute__((neon_polyvector_type(2))) unsigned long long poly64x2_t;

// ALIASED-DAG: define dso_local {{.*}}@"?f_f32x4@@YA?AT__n128@@T1@@Z"
// DISTINCT-DAG: define dso_local {{.*}}@"?f_f32x4@@YA?AT__Float32x4_t@@T1@@Z"
// ABI23-DAG: define dso_local {{.*}}@"?f_f32x4@@YA?AT?$__vector@M$03@__clang@@T12@@Z"
float32x4_t f_f32x4(float32x4_t x) { return x; }

// ALIASED-DAG: define dso_local {{.*}}@"?f_f64x2@@YA?AT__n128@@T1@@Z"
// DISTINCT-DAG: define dso_local {{.*}}@"?f_f64x2@@YA?AT__Float64x2_t@@T1@@Z"
float64x2_t f_f64x2(float64x2_t x) { return x; }

// ALIASED-DAG: define dso_local {{.*}}@"?f_i64x2@@YA?AT__n128@@T1@@Z"
// DISTINCT-DAG: define dso_local {{.*}}@"?f_i64x2@@YA?AT__Int64x2_t@@T1@@Z"
int64x2_t f_i64x2(int64x2_t x) { return x; }

// ALIASED-DAG: define dso_local {{.*}}@"?f_i32x2@@YA?AT__n64@@T1@@Z"
// DISTINCT-DAG: define dso_local {{.*}}@"?f_i32x2@@YA?AT__Int32x2_t@@T1@@Z"
int32x2_t f_i32x2(int32x2_t x) { return x; }

// ALIASED-DAG: define dso_local {{.*}}@"?f_u8x16@@YA?AT__n128@@T1@@Z"
// DISTINCT-DAG: define dso_local {{.*}}@"?f_u8x16@@YA?AT__Uint8x16_t@@T1@@Z"
uint8x16_t f_u8x16(uint8x16_t x) { return x; }

// ALIASED-DAG: define dso_local {{.*}}@"?f_p8x16@@YA?AT__n128@@T1@@Z"
// DISTINCT-DAG: define dso_local {{.*}}@"?f_p8x16@@YA?AT__Poly8x16_t@@T1@@Z"
poly8x16_t f_p8x16(poly8x16_t x) { return x; }

// ALIASED-DAG: define dso_local {{.*}}@"?f_p64x2@@YA?AT__n128@@T1@@Z"
// DISTINCT-DAG: define dso_local {{.*}}@"?f_p64x2@@YA?AT__Poly64x2_t@@T1@@Z"
poly64x2_t f_p64x2(poly64x2_t x) { return x; }
