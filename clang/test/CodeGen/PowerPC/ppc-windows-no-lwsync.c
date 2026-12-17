// REQUIRES: powerpc-registered-target

// Default Windows PowerPC targets ISA 1.x (601/603/604/750) which do not
// support ISA 2.00 lwsync. Verify clang, clang-cl, /QP*, and -mcpu=ppc never
// emit lwsync on atomic operations.

// RUN: %clang --target=powerpcle-pc-windows-msvc -O2 -S -o - %s | FileCheck %s
// RUN: %clang --target=powerpcle-pc-windows-msvc -mcpu=ppc -O2 -S -o - %s | FileCheck %s
// RUN: %clang_cl --target=powerpcle-pc-windows-msvc /O2 /GS- /FA /Fa%t.def.s /c -- %s && FileCheck %s < %t.def.s
// RUN: %clang_cl --target=powerpcle-pc-windows-msvc /QP601 /O2 /GS- /FA /Fa%t.601.s /c -- %s && FileCheck %s < %t.601.s
// RUN: %clang_cl --target=powerpcle-pc-windows-msvc /QP603 /O2 /GS- /FA /Fa%t.603.s /c -- %s && FileCheck %s < %t.603.s
// RUN: %clang_cl --target=powerpcle-pc-windows-msvc /QP604 /O2 /GS- /FA /Fa%t.604.s /c -- %s && FileCheck %s < %t.604.s
// RUN: %clang_cl --target=powerpcle-pc-windows-msvc /QP750 /O2 /GS- /FA /Fa%t.750.s /c -- %s && FileCheck %s < %t.750.s

// CHECK-LABEL: ..atomic_add32:
// CHECK-NOT:   lwsync
// CHECK:       sync
// CHECK:       lwarx
// CHECK:       stwcx.
// CHECK:       isync
// CHECK-NOT:   lwsync
// CHECK:       blr
int atomic_add32(_Atomic int *p, int v) {
  return __c11_atomic_fetch_add(p, v, __ATOMIC_SEQ_CST);
}

// CHECK-LABEL: ..atomic_fence_rel:
// CHECK-NOT:   lwsync
// CHECK:       sync
// CHECK:       blr
void atomic_fence_rel(void) {
  __c11_atomic_thread_fence(__ATOMIC_RELEASE);
}
