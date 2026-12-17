; RUN: llc -mtriple=alpha64-pc-windows-msvc -O2 -verify-machineinstrs < %s | FileCheck %s

target datalayout = "e-m:w-p:64:64-p270:32:32-p271:32:32-p272:64:64-i64:64-i128:128-f64:64-n64-S128"
target triple = "alpha64-pc-windows-msvc"

; Dereferencing a loaded __ptr32 __sptr (addrspace 270) must sign-extend via
; ldl without a zero-extending zapnot.
define i32 @deref_loaded_sptr(ptr %pp) {
; CHECK-LABEL: deref_loaded_sptr:
; CHECK:       ldl $0,0($16)
; CHECK-NOT:   zapnot
; CHECK:       ldl $0,0($0)
; CHECK:       ret
  %p = load ptr addrspace(270), ptr %pp, align 4
  %v = load i32, ptr addrspace(270) %p, align 4
  ret i32 %v
}

; Dereferencing a __ptr32 __sptr parameter relies on canonical sign-extension
; and must not zero-extend.
define i32 @deref_param_sptr(ptr addrspace(270) %p) {
; CHECK-LABEL: deref_param_sptr:
; CHECK-NOT:   zapnot
; CHECK:       ldl $0,0($16)
; CHECK:       ret
  %v = load i32, ptr addrspace(270) %p, align 4
  ret i32 %v
}

; Storing through a loaded __ptr32 __sptr must sign-extend the base address.
define void @store_loaded_sptr(ptr %pp, i32 %v) {
; CHECK-LABEL: store_loaded_sptr:
; CHECK:       ldl $0,0($16)
; CHECK-NOT:   zapnot
; CHECK:       stl $17,0($0)
; CHECK:       ret
  %p = load ptr addrspace(270), ptr %pp, align 4
  store i32 %v, ptr addrspace(270) %p, align 4
  ret void
}

; Dereferencing a loaded __ptr32 __uptr (addrspace 271) must zero-extend via
; zapnot 15 before the memory access.
define i32 @deref_loaded_uptr(ptr %pp) {
; CHECK-LABEL: deref_loaded_uptr:
; CHECK:       ldl $0,0($16)
; CHECK:       zapnot $0,15,$0
; CHECK:       ldl $0,0($0)
; CHECK:       ret
  %p = load ptr addrspace(271), ptr %pp, align 4
  %v = load i32, ptr addrspace(271) %p, align 4
  ret i32 %v
}

; Dereferencing a __ptr32 __uptr parameter must zero-extend before deref.
define i32 @deref_param_uptr(ptr addrspace(271) %p) {
; CHECK-LABEL: deref_param_uptr:
; CHECK:       zapnot $16,15,$0
; CHECK:       ldl $0,0($0)
; CHECK:       ret
  %v = load i32, ptr addrspace(271) %p, align 4
  ret i32 %v
}

; Pointer arithmetic returning __ptr32 __sptr must re-sign-extend the 32-bit
; result (s4addl rather than s4addq) to preserve the ABI sign-extension invariant.
define ptr addrspace(270) @arith_sptr(ptr addrspace(270) %p, i32 %n) {
; CHECK-LABEL: arith_sptr:
; CHECK:       s4addl $17,$16,$0
; CHECK-NOT:   s4addq
; CHECK:       ret
  %q = getelementptr inbounds i32, ptr addrspace(270) %p, i32 %n
  ret ptr addrspace(270) %q
}
