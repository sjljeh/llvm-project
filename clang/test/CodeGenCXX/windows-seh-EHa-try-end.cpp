// RUN: %clang_cc1 -triple x86_64-pc-windows-msvc -fms-extensions -fexceptions -fcxx-exceptions -fasync-exceptions -emit-llvm -o - %s | FileCheck %s
// RUN: %clang_cc1 -triple i686-pc-windows-msvc -fms-extensions -fexceptions -fcxx-exceptions -fasync-exceptions -emit-llvm -o - %s | FileCheck %s --check-prefix=X86

int get_zero();
int *get_null();

// Normal fallthrough out of try { ... } catch (...) must emit llvm.seh.try.end()
// before leaving the try block so post-try faults are not spuriously caught.
// CHECK-LABEL: define dso_local noundef i32 @"?post_try_fault@@YAHXZ"()
// CHECK: invoke void @llvm.seh.try.begin()
// CHECK: invoke noundef i32 @"?get_zero@@YAHXZ"()
// CHECK: invoke void @llvm.seh.try.end()
// CHECK: br label %try.cont
// CHECK: try.cont:
// CHECK: call noundef ptr @"?get_null@@YAPEAHXZ"()
int post_try_fault() {
  int r = 0;
  try {
    r = get_zero() + 1;
  } catch (...) {
    return -99;
  }
  return *get_null() + r;
}

// Side exits (return / break / goto) out of try { ... } catch (...) must also
// emit llvm.seh.try.end().
// CHECK-LABEL: define dso_local noundef i32 @"?side_exit_return@@YAHH@Z"(
// CHECK: invoke void @llvm.seh.try.begin()
// CHECK: invoke void @llvm.seh.try.end()
int side_exit_return(int cond) {
  try {
    if (cond)
      return 42;
    return get_zero();
  } catch (...) {
    return -1;
  }
}

// guardAsyncEHDivisor inline asm call must be marked nounwind at -O0 so x86-32
// WinEH state tracking does not reset the EH state to -1 before idiv.
// CHECK-LABEL: define dso_local noundef i32 @"?div_in_try@@YAHH@Z"(
// CHECK: call i32 asm sideeffect "", "=r,0"(i32 {{.*}}) #[[ASM_ATTR:[0-9]+]]
// X86-LABEL: define dso_local noundef i32 @"?div_in_try@@YAHH@Z"(
// X86: call i32 asm sideeffect "", "=r,0"(i32 {{.*}}) #[[X86_ASM_ATTR:[0-9]+]]
int div_in_try(int x) {
  try {
    return 100 / x;
  } catch (...) {
    return -2;
  }
}

// Under /EHa, typed catch handlers (without catch(...)) must also emit
// seh.try.begin/end so _set_se_translator callbacks can translate hardware
// faults into typed C++ exceptions.
// CHECK-LABEL: define dso_local noundef i32 @"?typed_catch_only@@YAHPEAH@Z"(
// CHECK-NOT: nonnull
// CHECK-NOT: dereferenceable
// CHECK: invoke void @llvm.seh.try.begin()
// CHECK: load i32, ptr
// CHECK: invoke void @llvm.seh.try.end()
// CHECK: catchpad within
int typed_catch_only(int *p) {
  try {
    return *p;
  } catch (int e) {
    return e;
  }
}

// Under /EHa, reference and `this` parameters must not receive `nonnull` or
// `dereferenceable` attributes so null/bad-pointer dereferences are not
// speculated out of loops or folded to UB.
// CHECK-LABEL: define dso_local noundef i32 @"?ref_param@@YAHAEBH@Z"(ptr noundef align 4 %r)
struct RefObj {
  int val;
  int read() const;
};
int ref_param(const int &r) { return r; }
// CHECK-LABEL: define dso_local noundef i32 @"?read@RefObj@@QEBAHXZ"(ptr noundef align 4 %this)
int RefObj::read() const { return val; }

// CHECK: attributes #[[ASM_ATTR]] = { nounwind }
// X86: attributes #[[X86_ASM_ATTR]] = { nounwind }
