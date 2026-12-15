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

// [[msvc::intrinsic]] forces inlining of test_intrinsic into use_intrinsic even at -O0.
[[msvc::intrinsic]] inline int test_intrinsic(int x) {
  return x + 1;
}

// CHECK-LABEL: define dso_local noundef i32 @"?use_intrinsic@@YAHH@Z"
// CHECK-NOT: call {{.*}}test_intrinsic
// CHECK: add {{(nsw )?}}i32 {{.*}}, 1
int use_intrinsic(int x) { return test_intrinsic(x); }

const int &test_lifetimebound(const int &x [[msvc::lifetimebound]]) {
  return x;
}

struct DynInit {
  DynInit();
  int v;
};

[[msvc::no_tls_guard]] thread_local DynInit tl_no_guard;
thread_local DynInit tl_with_guard;

// CHECK-LABEL: define dso_local noundef i32 @"?read_no_tls_guard@@YAHXZ"
// CHECK-NOT: __tls_guard
// CHECK-NOT: __dyn_tls_on_demand_init
// CHECK: ret i32
int read_no_tls_guard() {
  return tl_no_guard.v;
}

// CHECK-LABEL: define dso_local noundef i32 @"?read_with_tls_guard@@YAHXZ"
// CHECK: __tls_guard
// CHECK: __dyn_tls_on_demand_init
int read_with_tls_guard() {
  return tl_with_guard.v;
}

// CHECK: define dso_local noundef i32 @"?test_enable_apx@@YAHHH@Z"{{.*}}#[[APX_EN:[0-9]+]]
[[msvc::enable(feature:APX)]] int test_enable_apx(int a, int b) {
  return a + b;
}

// CHECK: define dso_local noundef i32 @"?test_disable_apx@@YAHHH@Z"{{.*}}#[[APX_DIS:[0-9]+]]
[[msvc::disable(feature:APX)]] int test_disable_apx(int a, int b) {
  return a + b;
}

// Combining [[msvc::enable/disable]] with target(...) in any order preserves
// both sets of target features.
// CHECK: define dso_local noundef i32 @"?test_enable_apx_target1@@YAHH@Z"{{.*}}#[[APX_AVX2:[0-9]+]]
[[msvc::enable(feature:APX)]] __attribute__((target("avx2"))) int test_enable_apx_target1(int a) {
  return a;
}

// CHECK: define dso_local noundef i32 @"?test_enable_apx_target2@@YAHH@Z"{{.*}}#[[APX_AVX2]]
__attribute__((target("avx2"))) [[msvc::enable(feature:APX)]] int test_enable_apx_target2(int a) {
  return a;
}

// CHECK: define dso_local noundef i32 @"?test_enable_apx_target3@@YAHH@Z"{{.*}}#[[APX_AVX2]]
[[msvc::enable(feature:APX), gnu::target("avx2")]] int test_enable_apx_target3(int a) {
  return a;
}

// CHECK: define dso_local noundef i32 @"?test_enable_apx_target4@@YAHH@Z"{{.*}}#[[APX_AVX2]]
[[gnu::target("avx2"), msvc::enable(feature:APX)]] int test_enable_apx_target4(int a) {
  return a;
}

// CHECK-DAG: attributes #[[FLATTEN_CALL]] = {{.*}}alwaysinline
// CHECK-DAG: attributes #[[APX_EN]] = {{.*}}"target-features"="{{.*}}+egpr{{.*}}"
// CHECK-DAG: attributes #[[APX_DIS]] = {{.*}}"target-features"="{{.*}}-egpr{{.*}}"
// CHECK-DAG: attributes #[[APX_AVX2]] = {{.*}}"target-features"="{{[^"]*}}+avx2{{[^"]*}}+egpr{{[^"]*}}"
