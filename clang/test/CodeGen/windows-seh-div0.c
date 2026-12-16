// RUN: %clang_cc1 -triple x86_64-pc-windows-msvc -fms-extensions -O2 -emit-llvm -o - %s | FileCheck %s
// RUN: %clang_cc1 -triple i686-pc-windows-msvc -fms-extensions -O2 -emit-llvm -o - %s | FileCheck %s
// RUN: %clang_cc1 -triple aarch64-pc-windows-msvc -fms-extensions -O2 -emit-llvm -o - %s | FileCheck %s --check-prefix=AARCH64

// Under Windows SEH __try (even without -fasync-exceptions / /EHa), integer
// division/remainder by zero and INT_MIN / -1 raise hardware traps on x86/x64
// that can be caught by __except. Verify that the divisor is guarded so -O2
// does not fold the operation to poison/unreachable.

// CHECK-LABEL: define dso_local {{.*}}i32 @seh_div_zero(
// CHECK:       call i32 asm sideeffect "", "=r,0"(i32 0) #[[NW:[0-9]+]]
// CHECK:       sdiv i32
// CHECK-NOT:   unreachable
int seh_div_zero(int a) {
  int r = -1;
  __try {
    r = a / 0;
  } __except (1) {
    r = 42;
  }
  return r;
}

// CHECK-LABEL: define dso_local {{.*}}i32 @seh_rem_zero(
// CHECK:       call i32 asm sideeffect "", "=r,0"(i32 0) #[[NW]]
// CHECK:       srem i32
// CHECK-NOT:   unreachable
int seh_rem_zero(int a) {
  int r = -1;
  __try {
    r = a % 0;
  } __except (1) {
    r = 43;
  }
  return r;
}

// CHECK-LABEL: define dso_local {{.*}}i32 @seh_intmin_overflow(
// CHECK:       call i32 asm sideeffect "", "=r,0"(i32 -1) #[[NW]]
// CHECK:       sdiv i32 -2147483648,
// CHECK-NOT:   unreachable
int seh_intmin_overflow(void) {
  int r = -1;
  __try {
    r = (-2147483647 - 1) / -1;
  } __except (1) {
    r = 44;
  }
  return r;
}

// Outlined __finally and __except filter helpers nested inside an outer __try
// must also guard integer divisors and carry null_pointer_is_valid so -O2 does
// not fold division by zero or null dereferences to poison/trap.
// CHECK-LABEL: define internal {{.*}}void @"?fin$0@0@seh_div_zero_in_nested_finally@@"(
// CHECK-SAME: #[[OUTLINED_TRY:[0-9]+]]
// CHECK:       call i32 asm sideeffect "", "=r,0"(i32 0) #[[NW]]
// CHECK:       sdiv i32
// CHECK-NOT:   unreachable
int seh_div_zero_in_nested_finally(int a) {
  volatile int r = 0;
  __try {
    __try {
      r = 1;
    } __finally {
      r = a / 0;
    }
  } __except (1) {
    r = 45;
  }
  return r;
}

// CHECK:       define internal {{.*}}i32 @"?filt${{[01]}}@0@seh_div_zero_in_nested_filter@@"({{.*}}) #[[OUTLINED_TRY]]
// CHECK:       call i32 asm sideeffect "", "=r,0"(i32 0) #[[NW]]
// CHECK:       sdiv i32
// CHECK-NOT:   unreachable
extern void may_fault(void);
int seh_div_zero_in_nested_filter(int a) {
  volatile int r = 0;
  __try {
    __try {
      may_fault();
    } __except ((r = a / 0), 1) {
      r = 46;
    }
  } __except (1) {
    r = 47;
  }
  return r;
}

// CHECK-LABEL: define internal {{.*}}void @"?fin$0@0@seh_null_in_nested_finally@@"(
// CHECK-SAME: #[[OUTLINED_NULL:[0-9]+]]
// CHECK:       store i32 1, ptr null
// CHECK-NOT:   unreachable
int seh_null_in_nested_finally(void) {
  __try {
    __try {
    } __finally {
      *(int *)0 = 1;
    }
  } __except (1) {
    return 48;
  }
  return 0;
}

// Outside any __try scope (and without -fasync-exceptions), division is not
// guarded.
// CHECK-LABEL: define dso_local {{.*}}i32 @plain_div(
// CHECK-NOT:   asm
// CHECK:       sdiv i32 %a, %b
int plain_div(int a, int b) {
  return a / b;
}

// On AArch64, hardware SDIV never traps, so no divisor guard is emitted.
// AARCH64-LABEL: define dso_local {{.*}}i32 @seh_div_zero(
// AARCH64-NOT:   asm
// AARCH64-NOT:   eha.div.rhs

// CHECK-DAG: attributes #[[OUTLINED_TRY]] = { {{.*}}null_pointer_is_valid{{.*}} }
// CHECK-DAG: attributes #[[OUTLINED_NULL]] = { {{.*}}null_pointer_is_valid{{.*}} }
// CHECK-DAG: attributes #[[NW]] = { {{.*}}nounwind{{.*}} }
