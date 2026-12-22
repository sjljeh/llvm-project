// RUN: %clang_cc1 -triple x86_64-pc-windows-msvc -fms-extensions -emit-llvm -o - %s | FileCheck %s
// RUN: %clang_cc1 -triple x86_64-pc-windows-msvc -fms-extensions -stack-protector 1 -emit-llvm -o - %s | FileCheck --check-prefix=GS %s

void normal_fn(void) {}
__declspec(safebuffers) void safe_fn(void) {}
__attribute__((no_stack_protector)) void attr_nosp_fn(void) {}
__attribute__((no_stack_protector)) void combined_fn(void);
__declspec(safebuffers) void combined_fn(void) {}

// CHECK: define dso_local void @normal_fn() #[[NORM:[0-9]+]]
// CHECK: define dso_local void @safe_fn() #[[SAFE:[0-9]+]]
// CHECK: define dso_local void @attr_nosp_fn() #[[NORM]]
// CHECK: define dso_local void @combined_fn() #[[SAFE]]
// CHECK-NOT: attributes #[[NORM]] = {{{.*}}"safebuffers"
// CHECK: attributes #[[SAFE]] = {{{.*}}"safebuffers"{{.*}}}

// GS: define dso_local void @normal_fn() #[[GS_NORM:[0-9]+]]
// GS: define dso_local void @safe_fn() #[[GS_SAFE:[0-9]+]]
// GS: define dso_local void @attr_nosp_fn() #[[GS_NOSP:[0-9]+]]
// GS: define dso_local void @combined_fn() #[[GS_SAFE]]
// GS-NOT: attributes #[[GS_NORM]] = {{{.*}}"safebuffers"
// GS-NOT: attributes #[[GS_SAFE]] = {{{.*}}ssp
// GS-NOT: attributes #[[GS_NOSP]] = {{{.*}}"safebuffers"
// GS-DAG: attributes #[[GS_NORM]] = {{{.*}}ssp{{.*}}}
// GS-DAG: attributes #[[GS_SAFE]] = {{{.*}}"safebuffers"{{.*}}}
