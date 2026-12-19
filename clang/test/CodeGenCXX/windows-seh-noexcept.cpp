// RUN: %clang_cc1 -triple x86_64-pc-windows-msvc -fms-extensions -fms-compatibility-version=19.33 -fexceptions -fcxx-exceptions -emit-llvm -o - %s | FileCheck %s --check-prefix=WIN64
// RUN: %clang_cc1 -triple x86_64-pc-windows-msvc -fms-extensions -fms-compatibility-version=19.33 -fexceptions -fcxx-exceptions -fasync-exceptions -emit-llvm -o - %s | FileCheck %s --check-prefix=WIN64
// RUN: %clang_cc1 -triple aarch64-pc-windows-msvc -fms-extensions -fms-compatibility-version=19.33 -fexceptions -fcxx-exceptions -emit-llvm -o - %s | FileCheck %s --check-prefix=WIN64
// RUN: %clang_cc1 -triple thumbv7-pc-windows-msvc -fms-extensions -fms-compatibility-version=19.33 -fexceptions -fcxx-exceptions -emit-llvm -o - %s | FileCheck %s --check-prefix=WIN64
// RUN: %clang_cc1 -triple i686-pc-windows-msvc -fms-extensions -fms-compatibility-version=19.33 -fexceptions -fcxx-exceptions -emit-llvm -o - %s | FileCheck %s --check-prefix=WIN32
// RUN: %clang_cc1 -triple i686-pc-windows-msvc -fms-extensions -fms-compatibility-version=19.33 -fexceptions -fcxx-exceptions -fasync-exceptions -emit-llvm -o - %s | FileCheck %s --check-prefix=WIN32
// RUN: %clang_cc1 -triple x86_64-pc-windows-msvc -fms-extensions -fms-compatibility-version=19.00 -fexceptions -fcxx-exceptions -emit-llvm -o - %s | FileCheck %s --check-prefix=MSVC2015

extern void may_fault(int *);
extern void do_cleanup();

int seh_noexcept_except(int *p) noexcept {
  __try {
    may_fault(p);
    return *p;
  } __except (1) {
    return -1;
  }
}

int seh_noexcept_finally(int *p) noexcept {
  int r = 0;
  __try {
    may_fault(p);
    r = *p;
  } __finally {
    do_cleanup();
  }
  return r;
}

__declspec(nothrow) int seh_declspec_nothrow(int *p) {
  __try {
    may_fault(p);
    return *p;
  } __except (1) {
    return -2;
  }
}

// WIN64-LABEL: define dso_local {{.*}}i32 @"?seh_noexcept_except@@YAHP{{E?}}AH@Z"(
// WIN64-SAME: #[[NOEXC:[0-9]+]] personality ptr @__C_specific_handler_noexcept
// WIN64-NOT: __std_terminate
// WIN64: ret i32

// WIN64-LABEL: define dso_local {{.*}}i32 @"?seh_noexcept_finally@@YAHP{{E?}}AH@Z"(
// WIN64-SAME: #[[NOEXC]] personality ptr @__C_specific_handler_noexcept
// WIN64: ret i32
// WIN64: cleanuppad within none []
// WIN64: call {{.*}}void @"?fin$0@0@seh_noexcept_finally@@"(
// WIN64-NOT: __std_terminate
// WIN64: cleanupret from

// WIN64-LABEL: define dso_local {{.*}}i32 @"?seh_declspec_nothrow@@YAHP{{E?}}AH@Z"(
// WIN64-SAME: personality ptr @__C_specific_handler
// WIN64-NOT: __C_specific_handler_noexcept
// WIN64-NOT: __std_terminate
// WIN64: ret i32

// WIN64: attributes #[[NOEXC]] = { {{.*}}nounwind{{.*}}"msvc-cxx-eh-noexcept"

// WIN32-LABEL: define dso_local noundef i32 @"?seh_noexcept_except@@YAHPAH@Z"(
// WIN32-SAME: #[[NOEXC32:[0-9]+]] personality ptr @_except_handler3_noexcept
// WIN32-NOT: __std_terminate
// WIN32: ret i32

// WIN32-LABEL: define dso_local noundef i32 @"?seh_noexcept_finally@@YAHPAH@Z"(
// WIN32-SAME: #[[NOEXC32]] personality ptr @_except_handler3_noexcept
// WIN32: ret i32
// WIN32: cleanuppad within none []
// WIN32: call void @"?fin$0@0@seh_noexcept_finally@@"(
// WIN32-NOT: __std_terminate
// WIN32: cleanupret from

// WIN32-LABEL: define dso_local noundef i32 @"?seh_declspec_nothrow@@YAHPAH@Z"(
// WIN32-SAME: personality ptr @_except_handler3
// WIN32-NOT: _except_handler3_noexcept
// WIN32-NOT: __std_terminate
// WIN32: ret i32

// WIN32: attributes #[[NOEXC32]] = { {{.*}}nounwind{{.*}}"msvc-cxx-eh-noexcept"

// MSVC2015-LABEL: define dso_local noundef i32 @"?seh_noexcept_except@@YAHPEAH@Z"(
// MSVC2015-SAME: personality ptr @__C_specific_handler
// MSVC2015: call void @__std_terminate()
