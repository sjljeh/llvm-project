// RUN: %clang_cc1 -triple x86_64-pc-windows-msvc -fms-extensions -emit-llvm -o - %s | FileCheck %s
// RUN: %clang_cc1 -triple x86_64-pc-windows-msvc -fms-extensions -stack-protector 1 -emit-llvm -o - %s | FileCheck --check-prefix=GS %s

void normal_fn(void) {}
__declspec(safebuffers) void safe_fn(void) {}

// CHECK: define dso_local void @normal_fn() #[[NORM:[0-9]+]]
// CHECK: define dso_local void @safe_fn() #[[SAFE:[0-9]+]]
// CHECK-NOT: attributes #[[NORM]] = {{{.*}}"safebuffers"
// CHECK: attributes #[[SAFE]] = {{{.*}}"safebuffers"{{.*}}}

// GS: define dso_local void @normal_fn() #[[GS_NORM:[0-9]+]]
// GS: define dso_local void @safe_fn() #[[GS_SAFE:[0-9]+]]
// GS: attributes #[[GS_NORM]] = {{{.*}}ssp{{.*}}}
// GS: attributes #[[GS_SAFE]] = {{{.*}}"safebuffers"{{.*}}}
