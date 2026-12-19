// RUN: %clang_cc1 -triple x86_64-pc-windows-msvc -fms-extensions -emit-llvm -o - %s | FileCheck %s
// RUN: %clang_cc1 -triple i686-pc-windows-msvc -fms-extensions -emit-llvm -o - %s | FileCheck %s
// RUN: %clang_cc1 -triple aarch64-pc-windows-msvc -fms-extensions -emit-llvm -o - %s | FileCheck %s
// RUN: %clang_cc1 -triple thumbv7-pc-windows-msvc -fms-extensions -emit-llvm -o - %s | FileCheck %s

// _exception_info() inside a __finally nested inside an
// __except filter (via GNU statement expression) passes Sema and must capture
// SEHInfo from the enclosing filter frame instead of emitting `poison`.

void fault(void);

void test_exc_info_in_filter_finally(void **out) {
  __try {
    fault();
  } __except (({
    __try {
      fault();
    } __finally {
      *out = _exception_info();
    }
    1;
  })) {
  }
}

// CHECK-LABEL: define internal {{(arm_aapcs_vfpcc )?}}void @"?fin$0@0@test_exc_info_in_filter_finally@@"
// CHECK-NOT: store ptr poison
// CHECK: %seh.excinfo = load ptr, ptr %{{.*}}
// CHECK: store ptr %seh.excinfo, ptr %{{.*}}
// CHECK: ret void
