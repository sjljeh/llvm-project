// RUN: %clang_cc1 %s -triple x86_64-pc-windows-msvc -fms-extensions -emit-llvm -o - | FileCheck %s
// RUN: %clang_cc1 %s -triple i686-pc-windows-msvc -fms-extensions -emit-llvm -o - | FileCheck %s
// RUN: %clang_cc1 %s -triple aarch64-pc-windows-msvc -fms-extensions -emit-llvm -o - | FileCheck %s
// RUN: %clang_cc1 %s -triple thumbv7a-pc-windows-msvc -fms-extensions -emit-llvm -o - | FileCheck %s

// Verify that __abnormal_termination() inside an __except filter nested in a
// __finally block recovers the enclosing __finally helper's spilled
// abnormal_termination parameter instead of misinterpreting the filter's own
// argument list.

void may_fault(void);

int test_abn_in_filter_in_finally(void) {
  int r = -1;
  __try {
  } __finally {
    __try {
      may_fault();
    } __except (__abnormal_termination() ? 1 : 1) {
      r = __abnormal_termination();
    }
  }
  return r;
}

// CHECK-LABEL: define internal {{.*}}i32 @"?filt$0@0@test_abn_in_filter_in_finally@@"(
// CHECK:       %[[FIN_FP:.*]] = call ptr @llvm.eh.recoverfp(ptr @"?fin$0@0@test_abn_in_filter_in_finally@@", ptr %{{.*}})
// CHECK:       %abnormal_termination.addr = call ptr @llvm.localrecover(ptr @"?fin$0@0@test_abn_in_filter_in_finally@@", ptr %[[FIN_FP]], i32 {{[01]}})
// CHECK:       %[[ABN_I8:.*]] = load i8, ptr %abnormal_termination.addr, align 1
// CHECK:       %[[ABN_I32:.*]] = zext i8 %[[ABN_I8]] to i32
// CHECK:       icmp ne i32 %[[ABN_I32]], 0

// Verify that nesting a __try/__finally inside an __except filter via a GNU
// statement expression does not mistakenly treat the enclosing __except filter
// as a __finally helper when searching for abnormal_termination.
int test_abn_in_nested_filter_stmt_expr(void) {
  int r = 0;
  __try {
    may_fault();
  } __except (({
    int x = 0;
    __try {
      may_fault();
    } __except (({
      int y = 0;
      __try {
        may_fault();
      } __finally {
        y = __abnormal_termination();
      }
      y;
    })) {
      x = 1;
    }
    x;
  })) {
    r = 1;
  }
  return r;
}

// CHECK-LABEL: define internal {{.*}}i32 @"?filt$1@0@test_abn_in_nested_filter_stmt_expr@@"(
// CHECK-NOT:   %abnormal_termination.addr = call ptr @llvm.localrecover
// CHECK:       ret i32
// CHECK-LABEL: define internal {{.*}}void @"?fin$0@0@test_abn_in_nested_filter_stmt_expr@@"(
// CHECK:       zext i8 %abnormal_termination to i32
