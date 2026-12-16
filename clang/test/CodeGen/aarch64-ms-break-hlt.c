// RUN: %clang_cc1 -triple aarch64-windows-msvc -fms-extensions -O2 -emit-llvm -o - %s | FileCheck %s

// Verify that MSVC __break and __hlt are resumable (code after them is
// retained under -O2), while __builtin_arm_trap keeps noreturn and cold.

void __break(int);
unsigned int __hlt(unsigned int, ...);

int test_break(int x) {
  __break(1);
  return x + 1;
}

// CHECK-LABEL: define dso_local {{.*}}i32 @test_break(i32 noundef %x)
// CHECK:       tail call void @llvm.aarch64.break(i32 1)
// CHECK-NEXT:  %add = add nsw i32 %x, 1
// CHECK-NEXT:  ret i32 %add
// CHECK:       declare void @llvm.aarch64.break(i32 immarg) #[[INTR_ATTR:[0-9]+]]

int test_hlt(int x) {
  __hlt(2);
  return x + 2;
}

// CHECK-LABEL: define dso_local {{.*}}i32 @test_hlt(i32 noundef %x)
// CHECK:       tail call void @llvm.aarch64.hlt(i32 2)
// CHECK-NEXT:  %add = add nsw i32 %x, 2
// CHECK-NEXT:  ret i32 %add
// CHECK:       declare void @llvm.aarch64.hlt(i32 immarg) #[[INTR_ATTR]]

int test_trap(int x) {
  __builtin_arm_trap(3);
  return x + 3;
}

// CHECK-LABEL: define dso_local {{.*}}i32 @test_trap(i32 noundef %x)
// CHECK:       tail call void @llvm.aarch64.break(i32 3) #[[TRAP_ATTR:[0-9]+]]
// CHECK-NEXT:  unreachable

// CHECK-NOT: attributes #[[INTR_ATTR]] = {{.*}}noreturn
// CHECK: attributes #[[TRAP_ATTR]] = { cold noreturn }
