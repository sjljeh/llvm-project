// RUN: %clang_cc1 -triple x86_64-pc-windows-msvc -fms-extensions -fexceptions -fcxx-exceptions -fasync-exceptions -O2 -emit-llvm -o - %s | FileCheck %s
// RUN: %clang_cc1 -triple i686-pc-windows-msvc -fms-extensions -fexceptions -fcxx-exceptions -fasync-exceptions -O2 -emit-llvm -o - %s | FileCheck %s

// Verify that under /EHa (-fasync-exceptions) at -O2, handler-observable local
// variable updates before a direct or inlined hardware fault are preserved by
// LLVM's async-EH IR passes (SROA/DSE/EarlyCSE/GVN/LICM) WITHOUT frontend
// volatilization, while non-handler-observed locals/parameters remain in
// registers.

// CHECK-LABEL: define dso_local noundef i32 @"?test_store_state@@YAHP{{E?}}AH@Z"(
// CHECK-NOT:   volatile
// CHECK:       store i32 1, ptr %state
// CHECK:       store i32 42, ptr %p
// CHECK:       store i32 2, ptr %state
// CHECK-LABEL: catch:
// CHECK:       load i32, ptr %state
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
// CHECK-NOT:   volatile
// CHECK:       store i32 1, ptr %state
// CHECK:       sdiv i32
// CHECK:       store i32 2, ptr %state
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
// CHECK-NOT:   volatile
// CHECK:       store i32 1, ptr %counter
// CHECK:       load i32, ptr %p
// CHECK:       store i32 2, ptr %counter
// CHECK-LABEL: catch:
// CHECK:       load i32, ptr %counter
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
// CHECK:       load i32, ptr %p
int test_reg_local(const int *p) {
  try {
    int x = *p;
    int y = x + 1;
    return y * 2;
  } catch (...) {
    return -1;
  }
}
