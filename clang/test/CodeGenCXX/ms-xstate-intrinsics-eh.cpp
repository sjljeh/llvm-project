// RUN: %clang_cc1 -triple x86_64-pc-windows-msvc -fms-extensions -fexceptions -fcxx-exceptions -emit-llvm -o - %s | FileCheck %s
// RUN: %clang_cc1 -triple x86_64-pc-windows-msvc -fms-extensions -fexceptions -fcxx-exceptions -S -o /dev/null %s

// Verify that calling an outlined MSVC intrinsic thunk inside a Windows C++
// catch(...) funclet attaches the required funclet operand bundle.

extern "C" int _rdrand32_step(unsigned int *);
extern void may_throw();

// CHECK-LABEL: define dso_local noundef i32 @"?test_rdrand_in_catch@@YAHPEAI@Z"(ptr noundef %out)
// CHECK: %[[PAD:.*]] = catchpad within %{{.*}} [ptr null, i32 64, ptr null]
// CHECK: call i32 @__clang_msvc_intrin_thunk_rdrand32_step{{.*}}(ptr %{{.*}}) #{{[0-9]+}} [ "funclet"(token %[[PAD]]) ]
int test_rdrand_in_catch(unsigned int *out) {
  try {
    may_throw();
  } catch (...) {
    return _rdrand32_step(out);
  }
  return 0;
}
