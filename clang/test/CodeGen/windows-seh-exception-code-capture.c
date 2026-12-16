// RUN: %clang_cc1 %s -triple x86_64-pc-windows-msvc -fms-extensions -emit-llvm -o - | FileCheck %s
// RUN: %clang_cc1 %s -triple i686-pc-windows-msvc -fms-extensions -emit-llvm -o - | FileCheck %s
// RUN: %clang_cc1 %s -triple aarch64-pc-windows-msvc -fms-extensions -emit-llvm -o - | FileCheck %s
// RUN: %clang_cc1 %s -triple thumbv7a-pc-windows-msvc -fms-extensions -emit-llvm -o - | FileCheck %s

// Verify __exception_code() capture across all Windows targets:
// 1. __finally nested inside __except captures the enclosing __except's code
//    slot on all targets (including x64/AArch64/ARM32, and at depth 2).
// 2. Nested __try/__except(__exception_code()) inside top-level __finally does
//    not try to capture from an empty ParentCGF.SEHCodeSlotStack on x86-32.

void may_fault(void);
void sink(unsigned long);

unsigned long test_code_in_finally_in_except(void) {
  unsigned long c = 0;
  __try {
    may_fault();
  } __except (1) {
    __try {
    } __finally {
      c = __exception_code();
    }
  }
  return c;
}

// CHECK-LABEL: define internal {{.*}}void @"?fin$0@0@test_code_in_finally_in_except@@"(
// CHECK:       %__exception_code = call ptr @llvm.localrecover(ptr @test_code_in_finally_in_except, ptr %frame_pointer, i32 {{[01]}})
// CHECK:       %[[CODE:.*]] = load i32, ptr %__exception_code
// CHECK:       store i32 %[[CODE]], ptr %c

unsigned long test_code_in_nested_finally_in_except(void) {
  unsigned long c = 0;
  __try {
    may_fault();
  } __except (1) {
    __try {
    } __finally {
      __try {
      } __finally {
        c = __exception_code();
      }
    }
  }
  return c;
}

// CHECK-LABEL: define internal {{.*}}void @"?fin$1@0@test_code_in_nested_finally_in_except@@"(
// CHECK:       %[[FP_SLOT:.*]] = call ptr @llvm.localrecover(ptr @"?fin$0@0@test_code_in_nested_finally_in_except@@", ptr %frame_pointer, i32 0)
// CHECK:       %[[HOST_FP:.*]] = load ptr, ptr %[[FP_SLOT]]
// CHECK:       %__exception_code = call ptr @llvm.localrecover(ptr @test_code_in_nested_finally_in_except, ptr %[[HOST_FP]], i32 {{[01]}})
// CHECK:       %[[NCODE:.*]] = load i32, ptr %__exception_code
// CHECK:       store i32 %[[NCODE]], ptr %c

void test_except_in_toplevel_finally(void) {
  __try {
  } __finally {
    __try {
      may_fault();
    } __except (__exception_code() == 0xC0000005 ? 1 : 0) {
      sink(__exception_code());
    }
  }
}

// CHECK-LABEL: define internal {{.*}}void @"?fin$0@0@test_except_in_toplevel_finally@@"(
// CHECK-NOT:   @llvm.localrecover
// CHECK:       call {{.*}}void @sink(i32
