// RUN: %clang_cc1 -triple x86_64-pc-windows-msvc -fms-extensions -fms-compatibility -fsanitize=address -verify -emit-llvm -o - %s | FileCheck %s
// expected-no-diagnostics

// CHECK-LABEL: define dso_local noundef i32 @"?fwd_fn@@YAHH@Z"(
// CHECK-SAME: #[[NOASAN:[0-9]+]]
__declspec(no_sanitize_address) int fwd_fn(int x);
int fwd_fn(int x) { return x + 1; }

// CHECK-LABEL: define dso_local noundef i32 @"?use_lam@@YAHH@Z"(
// CHECK-SAME: #[[ASAN:[0-9]+]]
int use_lam(int x) {
  auto lam = [](int y) __declspec(no_sanitize_address) { return y + 2; };
  return lam(x) + fwd_fn(x);
}

// CHECK-LABEL: define internal noundef i32 @"??R<lambda_0>@?0??use_lam@@YAHH@Z@QEBA?A?<auto>@@H@Z"(
// CHECK-SAME: #[[NOASAN]]

// CHECK: attributes #[[NOASAN]] = {
// CHECK-NOT: sanitize_address
// CHECK-SAME: }
// CHECK: attributes #[[ASAN]] = { {{.*}}sanitize_address{{.*}} }
