// RUN: %clang_cc1 -triple alpha64-pc-windows-msvc -fms-extensions -emit-llvm -o - %s | FileCheck %s

// Verify Alpha64 Windows DataLayout includes p270:32:32-p271:32:32-p272:64:64
// so __ptr32/__sptr/__uptr are genuine 4-byte pointers (struct size 8, not 16).

// CHECK: target datalayout = "e-m:w-p:64:64-p270:32:32-p271:32:32-p272:64:64-i64:64-i128:128-f64:64-n64-S128"

struct S {
  int *__ptr32 __sptr sp;
  int *__ptr32 __uptr up;
};

_Static_assert(sizeof(int *__ptr32) == 4, "__ptr32 must be 4 bytes on Alpha64");
_Static_assert(sizeof(struct S) == 8, "struct of two __ptr32 must be 8 bytes");
_Static_assert(sizeof(int *__ptr64) == 8, "__ptr64 must be 8 bytes on Alpha64");

// CHECK-LABEL: define dso_local ptr @load_sptr(
// CHECK:         load ptr addrspace(270), ptr
// CHECK:         addrspacecast ptr addrspace(270) %{{.*}} to ptr
int *load_sptr(struct S *s) { return s->sp; }

// CHECK-LABEL: define dso_local ptr @load_uptr(
// CHECK:         load ptr addrspace(271), ptr
// CHECK:         addrspacecast ptr addrspace(271) %{{.*}} to ptr
int *load_uptr(struct S *s) { return s->up; }
