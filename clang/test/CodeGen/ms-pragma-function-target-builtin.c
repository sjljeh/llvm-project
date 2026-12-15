// RUN: %clang_cc1 -triple x86_64-pc-windows-msvc -fms-extensions -emit-llvm -o - %s | FileCheck %s
// RUN: %clang_cc1 -triple aarch64-pc-windows-msvc -fms-extensions -emit-llvm -o - %s | FileCheck %s

unsigned int _rotl(unsigned int, int);
long _InterlockedCompareExchange(long volatile *, long, long);

// CHECK-LABEL: define dso_local i32 @use_builtins(
// CHECK: call i32 @llvm.fshl.i32(
// CHECK: cmpxchg volatile ptr
// CHECK-NOT: call i32 @_rotl(
// CHECK-NOT: call i32 @_InterlockedCompareExchange(
unsigned int use_builtins(unsigned int x, int s, long volatile *p, long exch, long comp) {
  return _rotl(x, s) + (unsigned int)_InterlockedCompareExchange(p, exch, comp);
}

#pragma function(_rotl, _InterlockedCompareExchange)

// CHECK-LABEL: define dso_local i32 @use_functions(
// CHECK: call i32 @_rotl(i32 noundef %{{.*}}, i32 noundef %{{.*}})
// CHECK: call i32 @_InterlockedCompareExchange(ptr noundef %{{.*}}, i32 noundef %{{.*}}, i32 noundef %{{.*}})
// CHECK-NOT: call i32 @llvm.fshl.i32(
// CHECK-NOT: cmpxchg
unsigned int use_functions(unsigned int x, int s, long volatile *p, long exch, long comp) {
  return _rotl(x, s) + (unsigned int)_InterlockedCompareExchange(p, exch, comp);
}

// CHECK: declare dso_local i32 @_rotl(i32 noundef, i32 noundef)
// CHECK: declare dso_local i32 @_InterlockedCompareExchange(ptr noundef, i32 noundef, i32 noundef)
