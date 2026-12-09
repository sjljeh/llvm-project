// RUN: %clang_cc1 -triple x86_64-pc-windows-msvc -fms-extensions -fexceptions -fcxx-exceptions -fasync-exceptions -O2 -emit-llvm -o - %s | FileCheck %s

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

// Under /EHa at -O2, provable divide-by-zero must not be folded to poison.
// CHECK-LABEL: define dso_local void @"?test_div_zero@@YAXXZ"()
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

// CHECK: attributes #[[EHA_ATTR]] = { {{.*}}null_pointer_is_valid{{.*}} }
