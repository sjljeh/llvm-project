// RUN: %clang_cc1 -triple x86_64-pc-windows-msvc -fms-extensions -fexceptions -emit-llvm -o - %s | FileCheck %s
// RUN: %clang_cc1 -triple i686-pc-windows-msvc -fms-extensions -fexceptions -emit-llvm -o - %s | FileCheck %s
// RUN: %clang_cc1 -triple aarch64-pc-windows-msvc -fms-extensions -fexceptions -emit-llvm -o - %s | FileCheck %s
// RUN: %clang_cc1 -triple thumbv7a-pc-windows-msvc -fms-extensions -fexceptions -emit-llvm -o - %s | FileCheck %s

// Verify that functions using SEH __try bound EH cleanups (such as
// __attribute__((cleanup))) with llvm.seh.scope.begin/end even without
// -fasync-exceptions (/EHa), so hardware faults inside __try unwind active
// cleanups before entering __except.

void do_clean(int *p);

// CHECK-LABEL: define dso_local {{.*}}i32 @test_seh_hwav_clean(
// CHECK: invoke void @llvm.seh.try.begin()
// CHECK: invoke void @llvm.seh.scope.begin()
// CHECK-NEXT: to label %{{.*}} unwind label %[[EHCLEANUP:ehcleanup[0-9]*]]
// CHECK: store volatile i32 1, ptr
// CHECK: invoke void @llvm.seh.scope.end()
// CHECK-NEXT: to label %{{.*}} unwind label %[[EHCLEANUP]]
// CHECK: invoke {{.*}}void @do_clean(
// CHECK: [[EHCLEANUP]]:
// CHECK: %[[CP:.*]] = cleanuppad within none []
// CHECK: invoke void @llvm.seh.scope.end()
// CHECK: invoke {{.*}}void @do_clean(
// CHECK: cleanupret from %[[CP]] unwind label %[[CATCH:.*]]
int test_seh_hwav_clean(int a) {
  volatile int *p = 0;
  __try {
    int y __attribute__((cleanup(do_clean))) = a * 10;
    *p = 1;
  } __except (1) {
    return 100;
  }
  return 0;
}
