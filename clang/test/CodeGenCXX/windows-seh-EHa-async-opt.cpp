// RUN: %clang_cc1 -triple x86_64-pc-windows-msvc -fms-extensions -fexceptions -fcxx-exceptions -fasync-exceptions -O2 -emit-llvm -o - %s | FileCheck %s
// RUN: %clang_cc1 -triple i686-pc-windows-msvc -fms-extensions -fexceptions -fcxx-exceptions -fasync-exceptions -O2 -emit-llvm -o - %s | FileCheck %s

// Verify that under /EHa (-fasync-exceptions) at -O2, potentially faulting
// operations lower to explicit @llvm.trapping.* intrinsics and handler-observed
// local updates are pinned volatile so SROA/DSE/LICM preserve their state on
// unwind, while non-handler-observed locals/parameters remain in registers.

// CHECK-LABEL: define dso_local noundef i32 @"?test_store_state@@YAHP{{E?}}AH@Z"(
// CHECK:       store volatile i32 1, ptr %state
// CHECK:       call void @llvm.trapping.store.i32.p0(i32 42, ptr align 4 %p)
// CHECK:       store volatile i32 2, ptr %state
// CHECK-LABEL: catch:
// CHECK:       load volatile i32, ptr %state
int test_store_state(int *p) {
  int state = 0;
  try {
    state = 1;
    *p = 42;
    state = 2;
  } catch (...) {
    return state;
  }
  return state + 10;
}

// CHECK-LABEL: define dso_local noundef i32 @"?test_div_state@@YAHHH@Z"(
// CHECK:       store volatile i32 1, ptr %state
// CHECK:       call i32 @llvm.trapping.sdiv.i32(i32 %a, i32 %b)
// CHECK:       store volatile i32 2, ptr %state
int test_div_state(int a, int b) {
  int state = 0;
  int q = 0;
  try {
    state = 1;
    q = a / b;
    state = 2;
  } catch (...) {
    return state;
  }
  return state + q;
}

static inline int loop_step(const int *p, int &counter, int i) {
  counter = i + 1;
  return p[i];
}

// Loop updates to a handler-observable alloca must not be sunk past faulting
// loads by LICM store promotion.
// CHECK-LABEL: define dso_local noundef i32 @"?test_loop_counter@@YAHP{{E?}}BH@Z"(
// CHECK:       invoke void @llvm.trapping.store.i32.p0(i32 %{{.*}}, ptr {{.*}}%counter)
// CHECK:       invoke {{.*}}i32 @llvm.trapping.load.i32.p0(ptr {{.*}}%arrayidx
// CHECK-LABEL: catch:
// CHECK:       load volatile i32, ptr %counter
int test_loop_counter(const int *p) {
  int counter = 0;
  try {
    int sum = 0;
    for (int i = 0; i < 4; ++i)
      sum += loop_step(p, counter, i);
    return sum;
  } catch (...) {
    return counter;
  }
}

// Non-handler-observed locals inside try are promoted cleanly to registers.
// CHECK-LABEL: define dso_local noundef {{.*}}i32 @"?test_reg_local@@YAHP{{E?}}BH@Z"(
// CHECK-NOT:   alloca
// CHECK-NOT:   volatile
// CHECK:       call i32 @llvm.trapping.load.i32.p0(ptr align 4 %p)
int test_reg_local(const int *p) {
  try {
    int x = *p;
    int y = x + 1;
    return y * 2;
  } catch (...) {
    return -1;
  }
}
