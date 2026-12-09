// RUN: %clang_cc1 -triple aarch64-pc-windows-msvc -fms-extensions -fms-compatibility \
// RUN:   -fms-compatibility-version=19.53 -ffreestanding -Wall -Wextra -Werror \
// RUN:   -emit-llvm %s -o - | FileCheck %s --check-prefixes=CHECK,DEFAULT,WITH_INTRIN
// RUN: %clang_cc1 -triple aarch64-pc-windows-msvc -fms-extensions -fms-compatibility \
// RUN:   -fms-compatibility-version=19.53 -ffreestanding -DONLY_ARM64INTR \
// RUN:   -Wall -Wextra -Werror -emit-llvm %s -o - | FileCheck %s --check-prefixes=CHECK,DEFAULT
// RUN: %clang_cc1 -triple aarch64-pc-windows-msvc -target-feature +rand -target-feature +ls64 \
// RUN:   -fms-extensions -fms-compatibility -fms-compatibility-version=19.53 \
// RUN:   -ffreestanding -Wall -Wextra -Werror \
// RUN:   -emit-llvm %s -o - | FileCheck %s --check-prefixes=CHECK,FEAT,WITH_INTRIN
// RUN: %clang_cc1 -triple arm64ec-pc-windows-msvc -fms-extensions -fms-compatibility \
// RUN:   -fms-compatibility-version=19.53 -ffreestanding -Wall -Wextra -Werror \
// RUN:   -emit-llvm %s -o - | FileCheck %s --check-prefixes=CHECK,DEFAULT,WITH_INTRIN
// RUN: %clang_cc1 -x c -std=c11 -triple aarch64-pc-windows-msvc -fms-extensions \
// RUN:   -fms-compatibility -fms-compatibility-version=19.53 -ffreestanding \
// RUN:   -Wall -Wextra -Werror -emit-llvm %s -o - | FileCheck %s --check-prefixes=CHECK,DEFAULT,WITH_INTRIN

#ifndef ONLY_ARM64INTR
typedef __SIZE_TYPE__ size_t;
#include <intrin.h>
#endif
#include <arm64intr.h>

#ifdef __cplusplus
#define EXTERN_C extern "C"
#else
#define EXTERN_C
#endif

// CHECK-LABEL: define dso_local {{.*}}@test_rndr(
// DEFAULT: call { i64, i32 } asm sideeffect "mrs $0, s3_3_c2_c4_0\0A\09cset ${1:w}, eq", "=r,=r,~{cc}"()
// DEFAULT: call { i64, i32 } asm sideeffect "mrs $0, s3_3_c2_c4_1\0A\09cset ${1:w}, eq", "=r,=r,~{cc}"()
// FEAT: call { i64, i1 } @llvm.aarch64.rndr()
// FEAT: call { i64, i1 } @llvm.aarch64.rndrrs()
EXTERN_C int test_rndr(unsigned __int64 *p) {
  return __rndr(p) + __rndrrs(p);
}

// CHECK-LABEL: define dso_local void @test_ls64_raw(
// DEFAULT: call void asm sideeffect {{.*}}.inst 0xf83fd002
// DEFAULT: call void asm sideeffect {{.*}}.inst 0xf83f9002
// FEAT: call { i64, i64, i64, i64, i64, i64, i64, i64 } @llvm.aarch64.ld64b(
// FEAT: call void @llvm.aarch64.st64b(
EXTERN_C void test_ls64_raw(const void *a, void *b, unsigned __int64 v[8]) {
  __ld64b(a, v);
  __st64b(b, v);
}

// CHECK-LABEL: define dso_local {{.*}}@test_ls64_raw_bv(
// DEFAULT: call i64 asm sideeffect {{.*}}.inst 0xf820b022
// DEFAULT: call i64 asm sideeffect {{.*}}.inst 0xf820a022
// FEAT: call {{.*}}i64 @llvm.aarch64.st64bv(
// FEAT: call {{.*}}i64 @llvm.aarch64.st64bv0(
EXTERN_C unsigned __int64 test_ls64_raw_bv(void *b, unsigned __int64 v[8]) {
  return __st64bv(b, v) + __st64bv0(b, v);
}

// CHECK-LABEL: define dso_local {{.*}}@test_ls64_arm(
// DEFAULT: call void asm sideeffect {{.*}}.inst 0xf83fd002
// DEFAULT: call void asm sideeffect {{.*}}.inst 0xf83f9002
// FEAT: call { i64, i64, i64, i64, i64, i64, i64, i64 } @llvm.aarch64.ld64b(
// FEAT: call void @llvm.aarch64.st64b(
EXTERN_C data512_t test_ls64_arm(const void *a, void *b) {
  data512_t v = __arm_ld64b(a);
  __arm_st64b(b, v);
  return v;
}

// CHECK-LABEL: define dso_local {{.*}}@test_ls64_arm_bv(
// DEFAULT: call i64 asm sideeffect {{.*}}.inst 0xf820b022
// DEFAULT: call i64 asm sideeffect {{.*}}.inst 0xf820a022
// FEAT: call {{.*}}i64 @llvm.aarch64.st64bv(
// FEAT: call {{.*}}i64 @llvm.aarch64.st64bv0(
EXTERN_C unsigned __int64 test_ls64_arm_bv(void *b, data512_t v) {
  return __arm_st64bv(b, v) + __arm_st64bv0(b, v);
}

#ifndef ONLY_ARM64INTR
// WITH_INTRIN-LABEL: define dso_local void @test_emit(
// WITH_INTRIN: call void asm sideeffect ".inst ${0:c}", "i"(i64 3573751839)
EXTERN_C void test_emit(void) {
  __emit(0xD503201F);
}
#endif
