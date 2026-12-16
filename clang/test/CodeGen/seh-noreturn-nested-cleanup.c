// RUN: %clang_cc1 -triple x86_64-pc-windows-msvc -fms-extensions -fexceptions -emit-llvm -o - %s | FileCheck %s

extern void never_returns(void) __attribute__((noreturn));

// CHECK-LABEL: define dso_local i32 @nested_cleanup(
// CHECK-SAME: personality ptr @__C_specific_handler
// CHECK: invoke void @llvm.seh.try.begin()
// CHECK: invoke void @llvm.seh.try.begin()
// CHECK: invoke void @llvm.seh.try.begin()
// CHECK: store volatile i32 1, ptr
// CHECK: invoke void @llvm.seh.try.end()
// CHECK: invoke void @"?fin$1@0@nested_cleanup@@"(i8 noundef 0, ptr noundef %{{.*}})
// CHECK: invoke void @llvm.seh.try.end()
// CHECK: invoke void @"?fin$0@0@nested_cleanup@@"(i8 noundef 0, ptr noundef %{{.*}})
// CHECK: invoke void @llvm.seh.try.end()
// CHECK: [[CATCH:catch\.dispatch]]:
// CHECK: catchswitch within none [label %{{.*}}] unwind to caller
// CHECK: cleanuppad within none []
// CHECK: invoke void @"?fin$1@0@nested_cleanup@@"(i8 noundef 1, ptr noundef %{{.*}})
// CHECK: cleanupret from %{{.*}} unwind label %[[OUTER_FIN:.*]]
// CHECK: [[OUTER_FIN]]:
// CHECK: cleanuppad within none []
// CHECK: invoke void @"?fin$0@0@nested_cleanup@@"(i8 noundef 1, ptr noundef %{{.*}})
// CHECK: cleanupret from %{{.*}} unwind label %[[CATCH]]
int nested_cleanup(volatile int *fault) {
  volatile int flags = 0;
  __try {
    __try {
      __try {
        *fault = 1;
      } __finally {
        never_returns();
      }
    } __finally {
      flags |= 8;
    }
  } __except (1) {
    flags |= 16;
  }
  return flags;
}
