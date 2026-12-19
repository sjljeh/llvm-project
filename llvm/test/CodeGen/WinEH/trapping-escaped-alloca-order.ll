; REQUIRES: x86-registered-target, aarch64-registered-target
; RUN: opt -mtriple=x86_64-pc-windows-msvc -passes='lower-trapping-eh,default<O2>' -S %s | llc -mtriple=x86_64-pc-windows-msvc -O2 | FileCheck %s --check-prefix=X64
; RUN: opt -mtriple=aarch64-pc-windows-msvc -passes='lower-trapping-eh,default<O2>' -S %s | llc -mtriple=aarch64-pc-windows-msvc -O2 | FileCheck %s --check-prefix=ARM64

; Verify that stores to escaped static allocas in EHPad-free async-EH functions
; are pinned as volatile so DAGCombiner and MachineScheduler preserve pre-fault
; writes and do not merge or reorder stores across trapping loads or strict FP
; divisions.

@g = external global ptr

define i32 @escaped_alloca_overwrite_across_load(ptr %bad) "async-exceptions" {
; X64-LABEL: escaped_alloca_overwrite_across_load:
; X64: movl $1,
; X64: movl (%rcx), %eax
; X64: movl $2,
; ARM64-LABEL: escaped_alloca_overwrite_across_load:
; ARM64: mov w[[ONE:[0-9]+]], #1
; ARM64: str w[[ONE]], [sp, #[[SLOT:[0-9]+]]]
; ARM64: ldr w0, [x0]
; ARM64: str w{{[0-9]+}}, [sp, #[[SLOT]]]
  %x = alloca i32, align 4
  store ptr %x, ptr @g, align 8
  store i32 1, ptr %x, align 4
  %v = load i32, ptr %bad, align 4
  store i32 2, ptr %x, align 4
  ret i32 %v
}

define double @escaped_alloca_order_across_fdiv(double %a, double %b) "async-exceptions" {
; X64-LABEL: escaped_alloca_order_across_fdiv:
; X64: movl $1,
; X64-NOT: movl $2,
; X64: divsd %xmm1, %xmm0
; X64: movl $2,
; ARM64-LABEL: escaped_alloca_order_across_fdiv:
; ARM64: mov w[[ONE:[0-9]+]], #1
; ARM64: str w[[ONE]], [sp, #8]
; ARM64-NOT: movk
; ARM64: fdiv d0, d0, d1
; ARM64: str w{{[0-9]+}}, [sp, #12]
  %arr = alloca [2 x i32], align 4
  store ptr %arr, ptr @g, align 8
  store i32 1, ptr %arr, align 4
  %q = fdiv double %a, %b
  %p1 = getelementptr i32, ptr %arr, i64 1
  store i32 2, ptr %p1, align 4
  ret double %q
}
