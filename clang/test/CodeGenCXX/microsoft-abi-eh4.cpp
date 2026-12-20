// RUN: %clang_cc1 -triple x86_64-pc-windows-msvc -fms-extensions \
// RUN:   -fcxx-exceptions -fexceptions -emit-llvm -o - %s \
// RUN:   | FileCheck %s --check-prefix=FH4
// RUN: %clang_cc1 -triple x86_64-pc-windows-msvc -fms-extensions \
// RUN:   -fms-compatibility-version=19.23 -fcxx-exceptions -fexceptions \
// RUN:   -emit-llvm -o - %s | FileCheck %s --check-prefix=FH4
// RUN: %clang_cc1 -triple x86_64-pc-windows-msvc -fms-extensions \
// RUN:   -fms-compatibility-version=19.16 -fcxx-exceptions -fexceptions \
// RUN:   -emit-llvm -o - %s | FileCheck %s --check-prefix=FH3
// RUN: %clang_cc1 -triple x86_64-pc-windows-msvc -fms-extensions \
// RUN:   -fcxx-exceptions -fexceptions -fms-cxx-eh4 -emit-llvm -o - %s \
// RUN:   | FileCheck %s --check-prefix=FH4
// RUN: %clang_cc1 -triple x86_64-pc-windows-msvc -fms-extensions \
// RUN:   -fcxx-exceptions -fexceptions -fms-cxx-eh4 -fno-ms-cxx-eh4 \
// RUN:   -emit-llvm -o - %s | FileCheck %s --check-prefix=FH3
// RUN: %clang_cc1 -triple i686-pc-windows-msvc -fms-extensions \
// RUN:   -fcxx-exceptions -fexceptions -fms-cxx-eh4 -emit-llvm -o - %s \
// RUN:   | FileCheck %s --check-prefix=FH3

extern void may_throw();
extern int may_throw_value(int);
extern int cannot_throw_value(int) noexcept;

void use_exception() {
  try {
    may_throw();
  } catch (...) {
  }
}

void pure_noexcept() noexcept { may_throw(); }
void empty_noexcept() noexcept {}
__declspec(nothrow) void declspec_nothrow() { may_throw(); }

int noexcept_to_throwing(int x) noexcept { return may_throw_value(x); }
int noexcept_to_nothrow(int x) noexcept { return cannot_throw_value(x); }
int mixed_noexcept(int x) noexcept {
  if (x)
    may_throw();
  return cannot_throw_value(x);
}
int musttail_noexcept(int x) noexcept {
  [[clang::musttail]] return cannot_throw_value(x);
}

// FH4: personality ptr @__CxxFrameHandler4
// FH4: declare{{.*}} i32 @__CxxFrameHandler4(...)
// FH4-LABEL: define{{.*}} void @"?pure_noexcept@@YAXXZ"
// FH4-SAME: () #[[NOEXCEPT:[0-9]+]] personality ptr @__CxxFrameHandler4
// FH4: notail call void @"?may_throw@@YAXXZ"()
// FH4-NOT: __std_terminate
// FH4-LABEL: define{{.*}} void @"?empty_noexcept@@YAXXZ"()
// FH4-NOT: personality
// FH4-NEXT: entry:
// FH4-LABEL: define{{.*}} void @"?declspec_nothrow@@YAXXZ"()
// FH4-NOT: personality
// FH4: call void @"?may_throw@@YAXXZ"()
// FH4-NOT: terminate
// FH4: ret void
// FH4-LABEL: define{{.*}} i32 @"?noexcept_to_throwing@@YAHH@Z"
// FH4-SAME: personality ptr @__CxxFrameHandler4
// FH4: notail call noundef i32 @"?may_throw_value@@YAHH@Z"
// FH4-LABEL: define{{.*}} i32 @"?noexcept_to_nothrow@@YAHH@Z"
// FH4-NOT: personality
// FH4: call noundef i32 @"?cannot_throw_value@@YAHH@Z"
// FH4-LABEL: define{{.*}} i32 @"?mixed_noexcept@@YAHH@Z"
// FH4-SAME: personality ptr @__CxxFrameHandler4
// FH4: notail call void @"?may_throw@@YAXXZ"()
// FH4: call noundef i32 @"?cannot_throw_value@@YAHH@Z"
// FH4-LABEL: define{{.*}} i32 @"?musttail_noexcept@@YAHH@Z"
// FH4: musttail call{{.*}} @"?cannot_throw_value@@YAHH@Z"
// FH4-NEXT: ret i32
// FH4: attributes #[[NOEXCEPT]] = { {{.*}}nounwind{{.*}}"msvc-cxx-eh-noexcept"
// FH3: personality ptr @__CxxFrameHandler3
// FH3: declare{{.*}} i32 @__CxxFrameHandler3(...)
