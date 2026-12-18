// RUN: %clang_cc1 -triple x86_64-pc-windows-msvc -fcxx-exceptions -fexceptions -fms-extensions -emit-llvm -o - %s | FileCheck %s --check-prefix=X64
// RUN: %clang_cc1 -triple aarch64-pc-windows-msvc -fcxx-exceptions -fexceptions -fms-extensions -emit-llvm -o - %s | FileCheck %s --check-prefix=ARM64
// RUN: %clang_cc1 -triple thumbv7-pc-windows-msvc -fcxx-exceptions -fexceptions -fms-extensions -emit-llvm -o - %s | FileCheck %s --check-prefix=ARM32

// Verify that _setjmp inside a C++ catch block attaches the "funclet" operand
// bundle to @llvm.frameaddress / @llvm.sponentry so IR CSE / GVN cannot merge
// a parent-frame call with a catch-funclet call.

typedef void *jmp_buf[32];
extern "C" int _setjmp(jmp_buf);
void may_throw();

int test_setjmp_both(jmp_buf a, jmp_buf b) {
  int r = _setjmp(a);
  try {
    may_throw();
  } catch (int) {
    r += _setjmp(b);
  }
  return r;
}

// X64-LABEL: define dso_local noundef i32 @"?test_setjmp_both@@YAHQEAPEAX0@Z"
// X64: call ptr @llvm.frameaddress.p0(i32 0)
// X64: call i32 @_setjmp(
// X64: %[[CP:.*]] = catchpad within
// X64: call ptr @llvm.frameaddress.p0(i32 0) [ "funclet"(token %[[CP]]) ]
// X64: call i32 @_setjmp(ptr {{.*}}, ptr {{.*}}) {{.*}}[ "funclet"(token %[[CP]]) ]

// ARM64-LABEL: define dso_local noundef i32 @"?test_setjmp_both@@YAHQEAPEAX0@Z"
// ARM64: call ptr @llvm.sponentry.p0()
// ARM64: call i32 @_setjmpex(
// ARM64: %[[CP:.*]] = catchpad within
// ARM64: call ptr @llvm.sponentry.p0() [ "funclet"(token %[[CP]]) ]
// ARM64: call i32 @_setjmpex(ptr {{.*}}, ptr {{.*}}) {{.*}}[ "funclet"(token %[[CP]]) ]

// ARM32-LABEL: define dso_local {{.*}}i32 @"?test_setjmp_both@@YAHQAPAX0@Z"
// ARM32: call ptr @llvm.sponentry.p0()
// ARM32: call {{.*}}i32 @_setjmp(
// ARM32: %[[CP:.*]] = catchpad within
// ARM32: call ptr @llvm.sponentry.p0() [ "funclet"(token %[[CP]]) ]
// ARM32: call {{.*}}i32 @_setjmp(ptr {{.*}}, ptr {{.*}}) {{.*}}[ "funclet"(token %[[CP]]) ]
