// RUN: %clang_cc1 -triple x86_64-pc-windows-msvc -fms-extensions -emit-llvm -o - %s | FileCheck %s
// RUN: %clang_cc1 -triple i686-pc-windows-msvc -fms-extensions -emit-llvm -o - %s | FileCheck %s

// When an inner __finally executes `return 88;` inside an outer
// __finally that also has its own `return 42;` (creating outer
// seh.finally.retval.tmp staging), forwarding the child's return bailout
// through the outer __finally must NOT set CopiesReturnValue = true and
// overwrite the host's retval with outer's stale/uninitialized staging slot.

int forwarded_child_return(int cond) {
  int r = 0;
  __try {
    r = 1;
  } __finally {
    __try {
      if (cond)
        return 42;
    } __finally {
      return 88;
    }
  }
  return r;
}

// In the outer __finally (?fin$0), forwarding the child __finally (?fin$1)
// return bailout must NOT copy outer's seh.finally.retval.tmp into retval.
// Check that only ONE copy from seh.finally.retval.tmp exists in ?fin$0 (for
// outer's own `return 42`), NOT a second copy on the forwarded child bailout
// path.
// CHECK-LABEL: define internal void @"?fin$0@0@forwarded_child_return@@"
// CHECK: %seh.finally.retval.tmp = alloca i32
// CHECK: load i32, ptr %seh.finally.retval.tmp
// CHECK-NOT: load i32, ptr %seh.finally.retval.tmp
// CHECK: ret void
