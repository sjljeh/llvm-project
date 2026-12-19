// RUN: %clang_cc1 -triple alpha-pc-windows-msvc -O2 -fexceptions -fcxx-exceptions -fms-extensions -emit-llvm %s -o - | FileCheck %s
// RUN: %clang --target=alpha-pc-windows-msvc -### %s 2>&1 | FileCheck %s --check-prefix=DRIVER

#include <stdarg.h>
#include <stddef.h>

static_assert(sizeof(void *) == 4, "Alpha32 pointers are 32-bit");
static_assert(sizeof(size_t) == 4, "Alpha32 size_t is 32-bit");
static_assert(sizeof(long) == 4, "Alpha32 long is 32-bit");
static_assert(sizeof(long long) == 8, "Alpha32 long long is 64-bit");
static_assert(sizeof(va_list) == 8, "Alpha32 va_list is 8 bytes");

#if !defined(_WIN32) || !defined(_M_ALPHA) || !defined(_ALPHA_) || !defined(__ALPHA) || !defined(__Alpha_AXP)
#error "Missing Alpha32 predefined macros"
#endif
#if defined(_WIN64) || defined(_M_ALPHA64) || defined(_M_AXP64) || defined(_AXP64_)
#error "Unexpected Alpha64 predefined macros on Alpha32"
#endif

// CHECK: target datalayout = "e-m:w-p:32:32-p270:32:32-p271:32:32-p272:64:64-i64:64-f64:64-n64-S128"

void *operator new(size_t n);

struct S {
  int x;
  int get() const;
  void set(int v);
};

struct SmallPod { int a, b; };
struct NonPod {
  int a;
  ~NonPod();
};

// CHECK: define dso_local i64 @"?ret_pod@@YA?AUSmallPod@@HH@Z"(i32 noundef signext %a, i32 noundef signext %b)
SmallPod ret_pod(int a, int b) { return {a, b}; }

// CHECK: define dso_local void @"?ret_nonpod@@YA?AUNonPod@@H@Z"(ptr {{.*}}sret(%struct.NonPod){{.*}}, i32 noundef signext %a)
NonPod ret_nonpod(int a) { NonPod n{a}; return n; }

// CHECK: define dso_local noundef signext i32 @"?call_members@@YAHPAUS@@PBD@Z"(ptr {{.*}}, ptr {{.*}})
// CHECK: call {{.*}}ptr @"??2@YAPAXI@Z"(i32 noundef signext 16)
// CHECK: call void @"?set@S@@QAAXH@Z"(ptr {{.*}}, i32 noundef signext {{.*}})
// CHECK: call noundef signext i32 @"?get@S@@QBAHXZ"(ptr {{.*}})
int call_members(S *s, const char *p) {
  void *m = operator new(16);
  s->set(m != nullptr && p != nullptr);
  return s->get();
}

extern "C" void may_throw();

// CHECK: define dso_local {{.*}}i32 @test_seh() {{.*}}personality ptr @__C_specific_handler
// CHECK: define internal noundef signext i32 @"?filt$0@0@test_seh@@"
extern "C" int test_seh() {
  int r = 0;
  __try {
    may_throw();
  } __except (1) {
    r = 1;
  }
  return r;
}

// CHECK: define dso_local {{.*}}i32 @test_cxx() {{.*}}personality ptr @_CxxFrameHandler
extern "C" int test_cxx() {
  try {
    may_throw();
  } catch (int e) {
    return e;
  }
  return 0;
}

// DRIVER: "-machine:alpha"
