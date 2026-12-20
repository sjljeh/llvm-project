// RUN: %clang_cc1 -triple x86_64-pc-windows-msvc -fms-compatibility -O0 -emit-llvm %s -o - | FileCheck %s --check-prefix=MSVC
// RUN: %clang_cc1 -triple i686-pc-windows-msvc -fms-compatibility -O0 -emit-llvm %s -o - | FileCheck %s --check-prefix=MSVC
// RUN: %clang_cc1 -triple x86_64-pc-windows-msvc -O0 -emit-llvm %s -o - | FileCheck %s --check-prefix=NOMS

extern int __globallocalestatus;
extern volatile int vol_sym;
extern int *ptr_sym;
extern int call_sym(void);

// MSVC-NOT: __globallocalestatus
// NOMS: @__globallocalestatus = external dso_local global i32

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
