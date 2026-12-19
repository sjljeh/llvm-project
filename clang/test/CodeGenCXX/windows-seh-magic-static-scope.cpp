// RUN: %clang_cc1 -triple x86_64-pc-windows-msvc -fms-extensions -fexceptions -fcxx-exceptions -emit-llvm -o - %s | FileCheck %s
// RUN: %clang_cc1 -triple i686-pc-windows-msvc -fms-extensions -fexceptions -fcxx-exceptions -emit-llvm -o - %s | FileCheck %s
// RUN: %clang_cc1 -triple aarch64-pc-windows-msvc -fms-extensions -fexceptions -fcxx-exceptions -emit-llvm -o - %s | FileCheck %s
// RUN: %clang_cc1 -triple thumbv7a-pc-windows-msvc -fms-extensions -fexceptions -fcxx-exceptions -emit-llvm -o - %s | FileCheck %s

// Verify that thread-safe local static initialization inside SEH __try emits
// llvm.seh.scope.begin/end and preserves the _Init_thread_abort EH cleanup
// even without -fasync-exceptions (/EHa), preventing a permanent lock deadlock
// if a hardware fault occurs during initialization.

// CHECK-LABEL: define dso_local {{.*}}i32 @"?test_magic_hwav@@
// CHECK: call {{.*}}void @_Init_thread_header(
// CHECK: invoke void @llvm.seh.scope.begin()
// CHECK-NEXT: to label %{{.*}} unwind label %[[EHCLEANUP:ehcleanup[0-9]*]]
// CHECK: store volatile i32 1, ptr
// CHECK: invoke void @llvm.seh.scope.end()
// CHECK-NEXT: to label %{{.*}} unwind label %[[EHCLEANUP]]
// CHECK: call {{.*}}void @_Init_thread_footer(
// CHECK: [[EHCLEANUP]]:
// CHECK: %[[CP:.*]] = cleanuppad within none []
// CHECK: invoke void @llvm.seh.scope.end()
// CHECK: call {{.*}}void @_Init_thread_abort(
// CHECK-SAME: [ "funclet"(token %[[CP]]) ]
// CHECK: cleanupret from %[[CP]] unwind label %[[CATCH:.*]]
int test_magic_hwav(int fail) {
  volatile int *p = 0;
  __try {
    static int s = (fail ? (*p = 1, 0) : 777);
    return s;
  } __except (1) {
    return -2;
  }
}
