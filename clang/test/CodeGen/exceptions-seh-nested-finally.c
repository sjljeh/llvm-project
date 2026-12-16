// RUN: %clang_cc1 %s -triple x86_64-pc-win32 -fms-extensions -emit-llvm -o - \
// RUN:         | FileCheck %s
// RUN: %clang_cc1 %s -triple i686-pc-win32 -fms-extensions -emit-llvm -o - \
// RUN:         | FileCheck %s
// RUN: %clang_cc1 %s -triple aarch64-windows -fms-extensions -emit-llvm -o - \
// RUN:         | FileCheck %s
// RUN: %clang_cc1 %s -triple thumbv7-windows -fms-extensions -emit-llvm -o - \
// RUN:         | FileCheck %s

// Check that the first finally block passes its own frame pointer via
// llvm.localaddress() to the second finally block, and that the second finally
// block chains through the spilled frame_pointer to recover the host's local.

// CHECK-LABEL: define internal {{.*}}void @"?fin$0@0@main@@"({{i8 noundef( zeroext)?}} %abnormal_termination, ptr noundef %frame_pointer)
// CHECK: %[[FP:.*]] = call ptr @llvm.localaddress()
// CHECK: call {{.*}}void @"?fin$1@0@main@@"({{i8 noundef( zeroext)?}} 0, ptr noundef %[[FP]])
// CHECK-LABEL: define internal {{.*}}void @"?fin$1@0@main@@"({{i8 noundef( zeroext)?}} %abnormal_termination, ptr noundef %frame_pointer)
// CHECK: %[[FP_SLOT:.*]] = call ptr @llvm.localrecover(ptr @"?fin$0@0@main@@", ptr %frame_pointer, i32 0)
// CHECK: %[[HOST_FP:.*]] = load ptr, ptr %[[FP_SLOT]]
// CHECK: call ptr @llvm.localrecover(ptr @main, ptr %[[HOST_FP]], i32 0)
int
main(void) {
  int Check = 0;
  __try {
    Check = 3;
  } __finally {
    __try {
      Check += 2;
    } __finally {
      Check += 4;
    }
  }
  return Check;
}
