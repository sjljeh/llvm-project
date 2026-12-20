// RUN: %clang_cc1 -triple x86_64-pc-windows-msvc -fms-extensions -fms-compatibility -emit-llvm -o - %s | FileCheck %s --check-prefix=C
// RUN: %clang_cc1 -triple i386-pc-windows-msvc -fms-extensions -fms-compatibility -emit-llvm -o - %s | FileCheck %s --check-prefix=C
// RUN: %clang_cc1 -x c++ -triple x86_64-pc-windows-msvc -fms-extensions -fms-compatibility -emit-llvm -o - %s | FileCheck %s --check-prefix=CXX

// Verify that redeclaring a previously non-static file-scope function or
// variable as static under Microsoft extensions gives it internal linkage,
// matching MSVC.

// C-DAG: @gvar = internal global i32 42
// CXX-DAG: @"?gvar@@3HA" = internal global i32 42
extern int gvar;
int get_gvar_before(void) { return gvar; }
static int gvar = 42;
int get_gvar_after(void) { return gvar; }

// C-DAG: define internal i32 @foo(
// CXX-DAG: define internal noundef i32 @"?foo@@YAHH@Z"(
int foo(int x);
int caller_before(int x) { return foo(x); }
static int foo(int x) { return x + 1; }
int caller_after(int x) { return foo(x); }

// C-DAG: define internal i32 @bar(
// CXX-DAG: define internal noundef i32 @"?bar@@YAHH@Z"(
int bar(int x);
static __inline int bar(int x) { return x + 2; }
int use_bar(int x) { return bar(x); }

// C-DAG: define internal i32 @baz(
// CXX-DAG: define internal noundef i32 @"?baz@@YAHH@Z"(
int baz(int x);
static int baz(int x) { return x + 3; }
extern int baz(int x);
int use_baz(int x) { return baz(x); }
