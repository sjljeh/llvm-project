// RUN: %clang_cc1 -std=c++20 -triple x86_64-pc-windows-msvc -fms-extensions -emit-llvm -o - %s | FileCheck %s
// RUN: %clang_cc1 -std=c++20 -triple i686-pc-windows-msvc -fms-extensions -emit-llvm -o - %s | FileCheck %s
// RUN: %clang_cc1 -std=c++20 -triple aarch64-pc-windows-msvc -fms-extensions -emit-llvm -o - %s | FileCheck %s
// RUN: %clang_cc1 -std=c++20 -triple thumbv7-pc-windows-msvc -fms-extensions -emit-llvm -o - %s | FileCheck %s

// C++17 structured bindings (struct, array reference, and tuple-like) used
// inside SEH __finally or __except filters must capture their underlying
// DecompositionDecl and tuple HoldingVar via llvm.localescape /
// llvm.localrecover rather than synthesizing bogus zero-initialized globals.

// CHECK-NOT: internal global

struct Pair {
  int x;
  int y;
};

struct CustomTuple {
  int a;
  int b;
};

namespace std {
template <typename T> struct tuple_size;
template <unsigned long long I, typename T> struct tuple_element;
template <> struct tuple_size<CustomTuple> {
  static constexpr unsigned long long value = 2;
};
template <> struct tuple_element<0, CustomTuple> { using type = int; };
template <> struct tuple_element<1, CustomTuple> { using type = int; };
} // namespace std

template <unsigned long long I> int get(const CustomTuple &t) {
  return I == 0 ? t.a : t.b;
}

// CHECK-LABEL: define dso_local {{.*}}i32 @"?sb_struct_finally@@YAHXZ"()
// CHECK: call void (...) @llvm.localescape(ptr %out, ptr %0)
// CHECK-LABEL: define internal {{.*}}void @"?fin$0@0@sb_struct_finally@@"
// CHECK: call ptr @llvm.localrecover(ptr @"?sb_struct_finally@@YAHXZ", ptr %{{.*}}, i32 0)
// CHECK: call ptr @llvm.localrecover(ptr @"?sb_struct_finally@@YAHXZ", ptr %{{.*}}, i32 1)
int sb_struct_finally() {
  auto [a, b] = Pair{100, 23};
  volatile int out = 0;
  __try {
    out = 1;
  } __finally {
    out += a + b;
  }
  return out;
}

// CHECK-LABEL: define dso_local {{.*}}i32 @"?sb_array_filter@@
// CHECK: call void (...) @llvm.localescape(ptr %0{{.*}})
// CHECK-LABEL: define internal {{.*}}i32 @"?filt$0@0@sb_array_filter@@"
// CHECK: call ptr @llvm.localrecover(ptr @"?sb_array_filter@@{{.*}}", ptr %{{.*}}, i32 0)
int sb_array_filter(volatile int *p) {
  int arr[2] = {50, 7};
  auto &[u, v] = arr;
  volatile int out = 0;
  __try {
    out = *p;
  } __except (u == 50 && v == 7 ? 1 : 0) {
    out = u + v;
  }
  return out;
}

// CHECK-LABEL: define dso_local {{.*}}i32 @"?sb_tuple_finally@@YAHXZ"()
// CHECK: call void (...) @llvm.localescape(ptr %out, ptr %0, ptr %x, ptr %y)
// CHECK-LABEL: define internal {{.*}}void @"?fin$0@0@sb_tuple_finally@@"
// CHECK: call ptr @llvm.localrecover(ptr @"?sb_tuple_finally@@YAHXZ", ptr %{{.*}}, i32 0)
// CHECK: call ptr @llvm.localrecover(ptr @"?sb_tuple_finally@@YAHXZ", ptr %{{.*}}, i32 2)
// CHECK: call ptr @llvm.localrecover(ptr @"?sb_tuple_finally@@YAHXZ", ptr %{{.*}}, i32 3)
int sb_tuple_finally() {
  auto [x, y] = CustomTuple{30, 40};
  volatile int out = 0;
  __try {
    out = 1;
  } __finally {
    out += x + y;
  }
  return out;
}
