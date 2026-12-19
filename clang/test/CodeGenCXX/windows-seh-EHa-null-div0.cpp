// RUN: %clang_cc1 -triple x86_64-pc-windows-msvc -fms-extensions -fexceptions -fcxx-exceptions -fasync-exceptions -O2 -emit-llvm -o - %s | FileCheck %s
// RUN: %clang_cc1 -triple aarch64-pc-windows-msvc -fms-extensions -fexceptions -fcxx-exceptions -fasync-exceptions -emit-llvm -o - %s | FileCheck %s --check-prefix=AARCH64

struct Guard {
  int id;
  ~Guard();
};

void sink(int);

__declspec(noinline) int *get_null() { return nullptr; }
__declspec(noinline) int get_zero() { return 0; }

// Under /EHa (-fasync-exceptions) at -O2, null dereferences must not be folded
// to unreachable (which would skip destructors and catch handlers).
// CHECK-LABEL: define dso_local void @"?test_null_deref@@YAXXZ"()
// CHECK-SAME: #[[EHA_ATTR:[0-9]+]]
// CHECK-NOT: volatile
// CHECK: store i32 123, ptr null
// CHECK-NOT: unreachable
// CHECK: ret void
void test_null_deref() {
  try {
    Guard g{10};
    int *p = get_null();
    *p = 123;
    sink(*p);
  } catch (...) {
  }
}

// Under /EHa at -O2, provable divide-by-zero must not be folded to poison, and
// the divisor inline-asm barrier is marked nounwind.
// CHECK-LABEL: define dso_local void @"?test_div_zero@@YAXXZ"()
// CHECK: call i32 asm sideeffect "", "=r,0"(i32 {{.*}}) #[[NOUNWIND_ATTR:[0-9]+]]
// CHECK: sdiv i32 100,
// CHECK-NOT: @"?sink@@YAXH@Z"(i32 noundef poison)
// CHECK: ret void
void test_div_zero() {
  try {
    Guard g{20};
    int r = 100 / get_zero();
    sink(r);
  } catch (...) {
  }
}

// Non-zero constant divisions do not need an inline asm barrier.
// CHECK-LABEL: define dso_local noundef {{.*}}i32 @"?test_const_div@@YAHH@Z"(
// CHECK-NOT: asm
// CHECK: ret i32
int test_const_div(int x) {
  return x / 4;
}

// On AArch64, hardware SDIV/UDIV never traps on divide-by-zero or INT_MIN / -1,
// so do not emit pointless volatile stack spills for the divisor under /EHa.
// AARCH64-LABEL: define dso_local noundef i32 @"?test_nonconst_div@@YAHHH@Z"(
// AARCH64-NOT: eha.div.rhs
// AARCH64-NOT: store volatile
// AARCH64-NOT: load volatile
// AARCH64: sdiv i32
// AARCH64: ret i32
int test_nonconst_div(int x, int y) {
  return x / y;
}

// CHECK: attributes #[[EHA_ATTR]] = { {{.*}}null_pointer_is_valid{{.*}}"async-exceptions"{{.*}} }
// CHECK: attributes #[[NOUNWIND_ATTR]] = { {{.*}}nounwind{{.*}} }
