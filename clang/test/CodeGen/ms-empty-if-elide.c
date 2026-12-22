// RUN: %clang_cc1 -triple x86_64-pc-windows-msvc -fms-compatibility -O0 -emit-llvm %s -o - | FileCheck %s --check-prefix=MSVC
// RUN: %clang_cc1 -triple i686-pc-windows-msvc -fms-compatibility -O0 -emit-llvm %s -o - | FileCheck %s --check-prefix=MSVC
// RUN: %clang_cc1 -triple x86_64-pc-windows-msvc -O0 -emit-llvm %s -o - | FileCheck %s --check-prefix=NOMS
// RUN: %clang_cc1 -triple x86_64-pc-windows-msvc -fms-compatibility -O0 -ffp-exception-behavior=strict -emit-llvm %s -o - | FileCheck %s --check-prefix=STRICTFP
// RUN: %clang_cc1 -triple x86_64-pc-windows-msvc -fms-compatibility -O0 -fsanitize=signed-integer-overflow -emit-llvm %s -o - | FileCheck %s --check-prefix=UBSAN
// RUN: %clang_cc1 -triple x86_64-pc-windows-msvc -fms-compatibility -O0 -coverage-notes-file=%t.gcno -emit-llvm %s -o - | FileCheck %s --check-prefix=GCOV
// RUN: %clang_cc1 -triple x86_64-pc-windows-msvc -fms-compatibility -fms-compatibility-version=19 -O0 -x c++ -emit-llvm %s -o - | FileCheck %s --check-prefix=CXX

extern int __globallocalestatus;
extern volatile int vol_sym;
extern int *ptr_sym;
extern int call_sym(void);

// MSVC-NOT: __globallocalestatus
// NOMS: @__globallocalestatus = external dso_local global i32
// GCOV: @__globallocalestatus = external dso_local global i32

void test_empty_if(void) {
  if (__globallocalestatus == -1) {
  }
  if (__globallocalestatus != 0)
    ;
  if (__globallocalestatus == 1) {
    ;
  } else {
  }
}

// Strict FP exceptions must NOT be elided.
// STRICTFP-LABEL: define dso_local void @test_strict_fp(
// STRICTFP: call double @llvm.experimental.constrained.fmul.f64(
void test_strict_fp(double a) {
  if (a * a == 0.0) {
  }
}

// Sanitizer checks must NOT be elided.
// UBSAN-LABEL: define dso_local void @test_ubsan(
// UBSAN: call {{.*}} @llvm.sadd.with.overflow.i32(
void test_ubsan(int x) {
  if ((x + 1) == 0) {
  }
}

// Side-effecting or potentially trapping conditions must still be emitted.
// MSVC-LABEL: define dso_local void @test_preserved(
// MSVC: load volatile i32, ptr @vol_sym
// MSVC: load ptr, ptr @ptr_sym
// MSVC: call i32 @call_sym()
void test_preserved(void) {
  if (vol_sym == -1) {
  }
  if (*ptr_sym == -1) {
  }
  if (call_sym() == -1) {
  }
}

#ifdef __cplusplus
// Dynamic thread_local initialization must NOT be elided.
int tls_init(void);
thread_local int tl_dyn = tls_init();
// CXX-LABEL: define dso_local void @"?test_tls_dyn@@YAXXZ"(
// CXX: call align 4 ptr @llvm.threadlocal.address.p0(ptr align 4 @"?tl_dyn@@3HA")
// CXX: load i32, ptr
// CXX: br i1 %cmp, label %if.then, label %if.end
void test_tls_dyn(void) {
  if (tl_dyn == 1) {
  }
}
#endif
