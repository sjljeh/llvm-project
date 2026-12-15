// RUN: %clang_cc1 -triple aarch64-pc-windows-msvc -fms-extensions -fms-compatibility \
// RUN:   -fms-compatibility-version=19.53 -std=c++20 -Werror=unknown-attributes \
// RUN:   -emit-llvm %s -o - | FileCheck %s
// RUN: %clang_cc1 -triple aarch64-pc-windows-msvc -fms-extensions -fms-compatibility \
// RUN:   -fms-compatibility-version=19.53 -std=c++20 -DCHECK_ERRORS \
// RUN:   -fsyntax-only -verify %s

// CHECK: define dso_local noundef i32 @"?test_en_sme@@YAHHH@Z"{{.*}}#[[SME_EN:[0-9]+]]
[[msvc::enable(feature:sme)]] int test_en_sme(int a, int b) { return a + b; }

// CHECK: define dso_local noundef i32 @"?test_en_cssc@@YAHHH@Z"{{.*}}#[[CSSC_EN:[0-9]+]]
[[msvc::enable(feature:cssc)]] int test_en_cssc(int a, int b) { return a + b; }

// CHECK: define dso_local noundef i32 @"?test_en_faminmax@@YAHHH@Z"{{.*}}#[[FAMINMAX_EN:[0-9]+]]
[[msvc::enable(feature:faminmax)]] int test_en_faminmax(int a, int b) { return a + b; }

// CHECK: define dso_local noundef i32 @"?test_en_lse@@YAHHH@Z"{{.*}}#[[LSE_EN:[0-9]+]]
[[msvc::enable(feature:lse)]] int test_en_lse(int a, int b) { return a + b; }

// CHECK: define dso_local noundef i32 @"?test_en_rcpc@@YAHHH@Z"{{.*}}#[[RCPC_EN:[0-9]+]]
[[msvc::enable(feature:rcpc)]] int test_en_rcpc(int a, int b) { return a + b; }

// CHECK: define dso_local noundef i32 @"?test_en_rcpc2@@YAHHH@Z"{{.*}}#[[RCPC2_EN:[0-9]+]]
[[msvc::enable(feature:rcpc2)]] int test_en_rcpc2(int a, int b) { return a + b; }

// CHECK: define dso_local noundef i32 @"?test_dis_rcpc2@@YAHHH@Z"{{.*}}#[[RCPC2_DIS:[0-9]+]]
[[msvc::disable(feature:rcpc2)]] int test_dis_rcpc2(int a, int b) { return a + b; }

// Combining [[msvc::enable/disable]] with target(...) in any order preserves
// both sets of target features.
// CHECK: define dso_local noundef i32 @"?test_lse_crc1@@YAHH@Z"{{.*}}#[[LSE_CRC:[0-9]+]]
[[msvc::enable(feature:lse)]] __attribute__((target("+crc"))) int test_lse_crc1(int a) { return a; }

// CHECK: define dso_local noundef i32 @"?test_lse_crc2@@YAHH@Z"{{.*}}#[[LSE_CRC]]
__attribute__((target("+crc"))) [[msvc::enable(feature:lse)]] int test_lse_crc2(int a) { return a; }

// CHECK: define dso_local noundef i32 @"?test_lse_crc3@@YAHH@Z"{{.*}}#[[LSE_CRC]]
[[msvc::enable(feature:lse), gnu::target("+crc")]] int test_lse_crc3(int a) { return a; }

// CHECK: define dso_local noundef i32 @"?test_lse_crc4@@YAHH@Z"{{.*}}#[[LSE_CRC]]
[[gnu::target("+crc"), msvc::enable(feature:lse)]] int test_lse_crc4(int a) { return a; }

// CHECK-DAG: attributes #[[SME_EN]] = {{.*}}"target-features"="{{[^"]*}}+sme{{[^"]*}}"
// CHECK-DAG: attributes #[[CSSC_EN]] = {{.*}}"target-features"="{{[^"]*}}+cssc{{[^"]*}}"
// CHECK-DAG: attributes #[[FAMINMAX_EN]] = {{.*}}"target-features"="{{[^"]*}}+faminmax{{[^"]*}}"
// CHECK-DAG: attributes #[[LSE_EN]] = {{.*}}"target-features"="{{[^"]*}}+lse{{[^"]*}}"
// CHECK-DAG: attributes #[[RCPC_EN]] = {{.*}}"target-features"="{{[^"]*}}+rcpc{{[^"]*}}"
// CHECK-DAG: attributes #[[RCPC2_EN]] = {{.*}}"target-features"="{{[^"]*}}+rcpc,+rcpc-immo{{[^"]*}}"
// Verify disable(feature:rcpc2) emits only -rcpc-immo (not -rcpc).
// CHECK-DAG: attributes #[[RCPC2_DIS]] = {{.*}}"target-features"="{{([^"]*,)?}}-rcpc-immo{{(,[^"]*)?}}"
// CHECK-DAG: attributes #[[LSE_CRC]] = {{.*}}"target-features"="{{[^"]*}}+crc{{[^"]*}}+lse{{[^"]*}}"

#ifdef CHECK_ERRORS
[[msvc::enable()]] void f_empty() {} // expected-error {{expected identifier}}
[[msvc::enable(feature)]] void f_nocolon() {} // expected-error {{expected ':'}}
[[msvc::enable(feature:)]] void f_nofeat() {} // expected-error {{expected identifier}}
[[msvc::enable(unknown:lse)]] void f_unkkind() {} // expected-warning {{'msvc::enable' attribute argument not supported: 'unknown'}}
[[msvc::enable(feature:UNKNOWN)]] void f_unkfeat() {} // expected-warning {{'msvc::enable' attribute argument not supported: 'UNKNOWN'}}
[[msvc::disable(feature:lse extra)]] void f_extra() {} // expected-error {{expected ')'}} expected-note {{to match this '('}}
#endif
