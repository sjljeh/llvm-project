// RUN: %clang_cc1 %s -triple=i686-pc-win32 -fms-extensions -emit-llvm -o - | FileCheck %s --check-prefix=CHECK
// RUN: %clang_cc1 %s -triple=i686-pc-win32 -fms-extensions -emit-llvm -o - | FileCheck %s --check-prefix=NOTCHECK

int __cdecl myexit(void (__cdecl *pf)(void));

struct S {
  S();
  ~S();
};

#pragma init_seg(".myseg", myexit)

S s;

#pragma init_seg(".CRT$XCU", myexit)

S s_xcu;

// CHECK: @__cxx_init_fn_ptr = private constant ptr @"??__Es@@YAXXZ", section ".myseg"
// CHECK: @__cxx_init_fn_ptr.1 = private constant ptr @"??__Es_xcu@@YAXXZ", section ".CRT$XCU"
// CHECK-LABEL: define {{.*}} @"??__Es@@YAXXZ"
// CHECK: call i32 @"?myexit
// CHECK: ret void
// CHECK-LABEL: define {{.*}} @"??__Es_xcu@@YAXXZ"
// CHECK: call i32 @"?myexit
// CHECK: ret void

// NOTCHECK-LABEL: define {{.*}} @"??__Es@@YAXXZ"
// NOTCHECK-NOT: call {{.*}} @atexit
// NOTCHECK: ret void
// NOTCHECK-LABEL: define {{.*}} @"??__Es_xcu@@YAXXZ"
// NOTCHECK-NOT: call {{.*}} @atexit
// NOTCHECK: ret void
