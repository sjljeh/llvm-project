// RUN: %clang_cc1 -std=c11 -ffreestanding -triple x86_64-pc-windows-msvc -fms-compatibility -fms-compatibility-version=19.35 -target-feature +cx16 -emit-llvm -o - %s | FileCheck %s --check-prefix=MSVC
// RUN: %clang_cc1 -std=c11 -ffreestanding -triple x86_64-pc-windows-msvc -fms-compatibility -fms-compatibility-version=19.35 -target-feature +cx16 -fclang-abi-compat=23 -emit-llvm -o - %s | FileCheck %s --check-prefix=LEGACY
// RUN: %clang_cc1 -std=c11 -ffreestanding -triple x86_64-pc-windows-msvc -fms-compatibility -fms-compatibility-version=19.29 -target-feature +cx16 -emit-llvm -o - %s | FileCheck %s --check-prefix=LEGACY

#include <stdatomic.h>

typedef struct { char a[3]; } S3;
typedef struct { long long a, b; } S16;

// MSVC-LABEL: define dso_local i32 @lf_s3(
// MSVC: ret i32 0
// LEGACY-LABEL: define dso_local i32 @lf_s3(
// LEGACY-NOT: __atomic_is_lock_free
// LEGACY: ret i32 1
int lf_s3(_Atomic(S3) *p) {
  return atomic_is_lock_free(p);
}

// MSVC-LABEL: define dso_local i32 @lf_s16(
// MSVC: ret i32 0
// LEGACY-LABEL: define dso_local i32 @lf_s16(
// LEGACY-NOT: __atomic_is_lock_free
// LEGACY: ret i32 1
int lf_s16(_Atomic(S16) *p) {
  return atomic_is_lock_free(p);
}

// MSVC-LABEL: define dso_local i32 @lf_int(
// MSVC: ret i32 1
// LEGACY-LABEL: define dso_local i32 @lf_int(
// LEGACY: ret i32 1
int lf_int(_Atomic(int) *p) {
  return atomic_is_lock_free(p);
}
