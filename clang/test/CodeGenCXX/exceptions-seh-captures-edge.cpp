// RUN: %clang_cc1 %s -triple x86_64-pc-windows-msvc -fms-extensions -std=c++20 \
// RUN:   -fexceptions -fcxx-exceptions -fasync-exceptions -fblocks \
// RUN:   -Wno-vla-cxx-extension -emit-llvm -O0 -o - | FileCheck %s --check-prefix=CHECK-O0
// RUN: %clang_cc1 %s -triple x86_64-pc-windows-msvc -fms-extensions -std=c++20 \
// RUN:   -fexceptions -fcxx-exceptions -fasync-exceptions -fblocks \
// RUN:   -Wno-vla-cxx-extension -emit-llvm -O2 -o - | FileCheck %s --check-prefix=CHECK-O2

// CHECK-O0-NOT: @"?block_capture_in_finally{{.*}}internal global
// CHECK-O2-NOT: @"?block_capture_in_finally{{.*}}internal global

// 1. C++20 lambda capturing a structured binding referenced inside __finally.
struct Pair {
  int a, b;
};

int lambda_structured_binding_seh(Pair p) {
  auto [a, b] = p;
  auto lam = [=]() {
    int r = 0;
    __try {
      r = 1;
    } __finally {
      r = a + b;
    }
    return r;
  };
  return lam();
}

// 2. Lambda inside __finally capturing a VLA typedef.
int lambda_vla_in_finally(int n) {
  typedef int V[n];
  int r = 0;
  __try {
    r = 1;
  } __finally {
    auto g = [&]() { r = (int)sizeof(V); };
    g();
  }
  return r;
}

// CHECK-O0-LABEL: define internal void @"?fin$0@0@lambda_vla_in_finally@@"(
// CHECK-O0: call ptr @llvm.localrecover(ptr @"?lambda_vla_in_finally@@YAHH@Z", ptr %frame_pointer, i32 0)
// CHECK-O0: call ptr @llvm.localrecover(ptr @"?lambda_vla_in_finally@@YAHH@Z", ptr %frame_pointer, i32 1)

// 3. BlockExpr (-fblocks) inside __finally captures parent local properly
//    without synthesizing a zero-initialized internal global.
int block_capture_in_finally(int x) {
  int r = 0;
  __try {
    r = 1;
  } __finally {
    int (^b)(void) = ^{ return x; };
    r = b();
  }
  return r;
}

// CHECK-O0-LABEL: define internal void @"?fin$0@0@block_capture_in_finally@@"(
// CHECK-O0: call ptr @llvm.localrecover(ptr @"?block_capture_in_finally@@YAHH@Z", ptr %frame_pointer, i32 0)
// CHECK-O0: call ptr @llvm.localrecover(ptr @"?block_capture_in_finally@@YAHH@Z", ptr %frame_pointer, i32 1)

// 4. Vector integer divide-by-zero under /EHa must guard the divisor so
//    optimizers do not fold it to poison.
typedef int v4i __attribute__((vector_size(16)));
v4i vec_div_zero_eha(v4i a) {
  try {
    return a / (v4i){0, 0, 0, 0};
  } catch (...) {
    return (v4i){1, 1, 1, 1};
  }
}

// CHECK-O0-LABEL: define internal void @"?fin$0@0@?R<lambda_0>@?0??lambda_structured_binding_seh@@YAHUPair@@@Z@"(
// CHECK-O0: call ptr @llvm.localrecover(ptr @"??R<lambda_0>@?0??lambda_structured_binding_seh@@YAHUPair@@@Z@QEBA?A?<auto>@@XZ", ptr %frame_pointer, i32 0)
// CHECK-O0: call ptr @llvm.localrecover(ptr @"??R<lambda_0>@?0??lambda_structured_binding_seh@@YAHUPair@@@Z@QEBA?A?<auto>@@XZ", ptr %frame_pointer, i32 1)

// CHECK-O2-LABEL: define dso_local noundef <4 x i32> @"?vec_div_zero_eha@@YA
// CHECK-O2: call <4 x i32> @llvm.trapping.sdiv.v4i32(
