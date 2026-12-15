// RUN: %clang_cc1 -triple x86_64-pc-windows-msvc -fms-extensions -fms-compatibility \
// RUN:   -fms-compatibility-version=19.53 -ffreestanding -O2 -Wall -Wextra -Werror \
// RUN:   -emit-llvm %s -o - | FileCheck %s --check-prefixes=CHECK,SSE2
// RUN: %clang_cc1 -triple x86_64-pc-windows-msvc -target-feature +avx2 \
// RUN:   -fms-extensions -fms-compatibility -fms-compatibility-version=19.53 \
// RUN:   -ffreestanding -O2 -Wall -Wextra -Werror \
// RUN:   -emit-llvm %s -o - | FileCheck %s --check-prefixes=CHECK,AVX2
// RUN: %clang_cc1 -triple x86_64-pc-windows-msvc -target-feature +avx2 \
// RUN:   -target-feature +avx512f -target-feature +avx512fp16 -target-feature +avx10.2 \
// RUN:   -target-feature +egpr -target-feature +push2pop2 -target-feature +ppx \
// RUN:   -target-feature +ndd -target-feature +ccmp -target-feature +nf \
// RUN:   -target-feature +cf -target-feature +zu -target-feature +jmpabs \
// RUN:   -fms-extensions -fms-compatibility -fms-compatibility-version=19.53 \
// RUN:   -ffreestanding -O2 -Wall -Wextra -Werror \
// RUN:   -emit-llvm %s -o - | FileCheck %s --check-prefixes=CHECK,AVX10_2_APX
// RUN: %clang_cc1 -triple i386-pc-windows-msvc -target-cpu i386 \
// RUN:   -fms-extensions -fms-compatibility -fms-compatibility-version=19.53 \
// RUN:   -ffreestanding -O2 -Wall -Wextra -Werror \
// RUN:   -emit-llvm %s -o - | FileCheck %s --check-prefixes=CHECK,IA32
// RUN: %clang_cc1 -x c -std=c11 -triple x86_64-pc-windows-msvc \
// RUN:   -fms-extensions -fms-compatibility -fms-compatibility-version=19.53 \
// RUN:   -ffreestanding -O2 -Wall -Wextra -Werror \
// RUN:   -emit-llvm %s -o - | FileCheck %s --check-prefixes=CHECK,SSE2

#include <immintrin.h>

/* Verify identical macro redefinition compatibility with <isa_availability.h>. */
#define __IA_SUPPORT_VECTOR128 0x00000001
#define __IA_SUPPORT_VECTOR256 0x00000002
#define __IA_SUPPORT_VECTOR512 0x00000004
#define __IA_SUPPORT_AVX10     0x00000008
#define __IA_SUPPORT_SSE42     0x00000010
#define __IA_SUPPORT_SV128X    0x00000020
#define __IA_SUPPORT_AVX10_2   0x00000040
#define __IA_SUPPORT_APX       0x00000080
#define __IA_SUPPORT_FP16      0x01000000

#ifdef __cplusplus
#define EXTERN_C extern "C"
#define BOOL_T bool
#else
#define EXTERN_C
#define BOOL_T _Bool
#endif

// CHECK-LABEL: define dso_local {{.*}}@test_isa_256(
// CHECK: load {{i64|i32|i8}}, ptr @__isa_inverted
EXTERN_C BOOL_T test_isa_256(void) {
#ifdef __cplusplus
  return __check_isa_support(__IA_SUPPORT_VECTOR256);
#else
  return __check_isa_support(__IA_SUPPORT_VECTOR256, 0);
#endif
}

// CHECK-LABEL: define dso_local {{.*}}@test_isa_avx10(
// CHECK-DAG: load {{i64|i32|i8}}, ptr @__isa_inverted
// CHECK-DAG: load i32, ptr @__avx10_version
EXTERN_C BOOL_T test_isa_avx10(void) {
  return __check_isa_support(__IA_SUPPORT_AVX10, 1);
}

// CHECK-LABEL: define dso_local {{.*}}@test_arch_128(
// SSE2: ret i1 true
// AVX2: ret i1 true
// AVX10_2_APX: ret i1 true
// IA32: ret i1 false
EXTERN_C BOOL_T test_arch_128(void) {
#ifdef __cplusplus
  return __check_arch_support(__IA_SUPPORT_VECTOR128);
#else
  return __check_arch_support(__IA_SUPPORT_VECTOR128, 0);
#endif
}

// CHECK-LABEL: define dso_local {{.*}}@test_arch_256(
// SSE2: ret i1 false
// AVX2: ret i1 true
// AVX10_2_APX: ret i1 true
// IA32: ret i1 false
EXTERN_C BOOL_T test_arch_256(void) {
#ifdef __cplusplus
  return __check_arch_support(__IA_SUPPORT_VECTOR256);
#else
  return __check_arch_support(__IA_SUPPORT_VECTOR256, 0);
#endif
}

// CHECK-LABEL: define dso_local {{.*}}@test_arch_512(
// SSE2: ret i1 false
// AVX2: ret i1 false
// AVX10_2_APX: ret i1 true
// IA32: ret i1 false
EXTERN_C BOOL_T test_arch_512(void) {
#ifdef __cplusplus
  return __check_arch_support(__IA_SUPPORT_VECTOR512);
#else
  return __check_arch_support(__IA_SUPPORT_VECTOR512, 0);
#endif
}

// CHECK-LABEL: define dso_local {{.*}}@test_arch_avx10_2(
// SSE2: ret i1 false
// AVX2: ret i1 false
// AVX10_2_APX: ret i1 true
// IA32: ret i1 false
EXTERN_C BOOL_T test_arch_avx10_2(void) {
  return __check_arch_support(__IA_SUPPORT_AVX10 | __IA_SUPPORT_AVX10_2 |
                              __IA_SUPPORT_APX | __IA_SUPPORT_FP16, 2);
}

// CHECK-LABEL: define dso_local {{.*}}@test_arch_avx10_3(
// SSE2: ret i1 false
// AVX2: ret i1 false
// AVX10_2_APX: ret i1 false
// IA32: ret i1 false
EXTERN_C BOOL_T test_arch_avx10_3(void) {
  return __check_arch_support(__IA_SUPPORT_AVX10, 3);
}

// CHECK-LABEL: define dso_local {{.*}}@test_vlen(
// SSE2: ret i32 128
// AVX2: ret i32 256
// AVX10_2_APX: ret i32 512
// IA32: ret i32 0
EXTERN_C unsigned test_vlen(void) {
  return _get_vlen();
}
