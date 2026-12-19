// RUN: %clang_cc1 -triple x86_64-pc-windows-msvc -fms-extensions -fexceptions -emit-llvm -o - %s | FileCheck %s

// SEHFinallyReturnScope must NOT destroy the outer pending
// ReturnValue BEFORE evaluating the inner return expression (`may_fault()`).
// If `may_fault()` faults and is caught by `__except (1)`, the outer __finally
// finishes normally and the caller receives the outer NonTrivial(1) — which
// was already destroyed prematurely!

struct NonTrivial {
  int id;
  NonTrivial(int i) noexcept;
  NonTrivial(const NonTrivial &o) noexcept;
  ~NonTrivial() noexcept;
};

int may_fault();

NonTrivial inner_return_except_preserves_outer() {
  __try {
    return NonTrivial(1);
  } __finally {
    __try {
      return NonTrivial(may_fault());
    } __except (1) {
    }
  }
}

// In ?fin$0, `may_fault()` MUST be invoked BEFORE destroying %agg.result!
// CHECK-LABEL: define internal void @"?fin$0@0@inner_return_except_preserves_outer@@"
// CHECK-NOT: @"??1NonTrivial@@QEAA@XZ"
// CHECK: invoke noundef i32 @"?may_fault@@YAHXZ"
