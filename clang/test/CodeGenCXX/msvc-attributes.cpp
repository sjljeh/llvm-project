// RUN: %clang_cc1 -triple x86_64-pc-windows-msvc -fms-extensions -fms-compatibility \
// RUN:   -fms-compatibility-version=19.53 -std=c++20 -Werror=unknown-attributes \
// RUN:   -emit-llvm %s -o - | FileCheck %s

int callee(int x);

// CHECK-LABEL: define dso_local noundef i32 @"?test_musttail@@YAHH@Z"
// CHECK: musttail call noundef i32 @"?callee@@YAHH@Z"
int test_musttail(int x) {
  [[msvc::musttail]] return callee(x);
}

// CHECK-LABEL: define dso_local noundef i32 @"?test_flatten@@YAHH@Z"
// CHECK: call noundef i32 @"?callee@@YAHH@Z"{{.*}}#[[FLATTEN_CALL:[0-9]+]]
[[msvc::flatten]] int test_flatten(int x) {
  return callee(x);
}

const int &test_lifetimebound(const int &x [[msvc::lifetimebound]]) {
  return x;
}

// CHECK-DAG: attributes #[[FLATTEN_CALL]] = {{.*}}alwaysinline
