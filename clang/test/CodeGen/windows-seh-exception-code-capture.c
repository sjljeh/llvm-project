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

// __exception_code() inside an inner __try (or a __finally nested inside that
// inner __try) within an outer __except must read the outer __except's code
// slot, not the inner __try's uninitialized slot.
void test_code_in_inner_try_within_except(void) {
  __try {
    may_fault();
  } __except (1) {
    sink(__exception_code());
    __try {
      sink(__exception_code());
      __try {
        may_fault();
      } __finally {
        sink(__exception_code());
      }
    } __except (1) {
      sink(__exception_code());
    }
    sink(__exception_code());
  }
}

// CHECK-LABEL: define dso_local {{.*}}void @test_code_in_inner_try_within_except(
// CHECK:       %[[OUTER_SLOT:__exception_code[0-9]*]] = alloca i32
// CHECK:       %[[INNER_SLOT:__exception_code[0-9]+]] = alloca i32
// CHECK:       __except{{[0-9]*}}:
// CHECK:       %[[BEFORE:[0-9]+]] = load i32, ptr %[[OUTER_SLOT]],
// CHECK-NEXT:  call {{.*}}void @sink(i32 noundef %[[BEFORE]])
// CHECK:       %[[INSIDE:[0-9]+]] = load volatile i32, ptr %[[OUTER_SLOT]],
// CHECK-NEXT:  invoke {{.*}}void @sink(i32 noundef %[[INSIDE]])
// CHECK:       %[[INNER_EXC:[0-9]+]] = load i32, ptr %[[INNER_SLOT]],
// CHECK-NEXT:  call {{.*}}void @sink(i32 noundef %[[INNER_EXC]])
// CHECK:       %[[AFTER:[0-9]+]] = load i32, ptr %[[OUTER_SLOT]],
// CHECK-NEXT:  call {{.*}}void @sink(i32 noundef %[[AFTER]])

// CHECK-LABEL: define internal {{.*}}void @"?fin$0@0@test_code_in_inner_try_within_except@@"(
// CHECK:       %[[FIN_SLOT:__exception_code[0-9]*]] = call ptr @llvm.localrecover(ptr @test_code_in_inner_try_within_except, ptr %frame_pointer, i32 0)
// CHECK:       %[[FIN_CODE:[0-9]+]] = load i32, ptr %[[FIN_SLOT]]
// CHECK-NEXT:  call {{.*}}void @sink(i32 noundef %[[FIN_CODE]])
