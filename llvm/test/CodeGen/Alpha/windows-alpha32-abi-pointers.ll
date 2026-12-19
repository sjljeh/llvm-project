; RUN: llc -mtriple=alpha-pc-windows-msvc -O2 -verify-machineinstrs < %s | FileCheck %s

target datalayout = "e-m:w-p:32:32-p270:32:32-p271:32:32-p272:64:64-i64:64-f64:64-n64-S128"
target triple = "alpha-pc-windows-msvc"

@tls_var = thread_local global i32 7, align 4
@global_val = external global i32, align 4

; Loading a 32-bit pointer from memory uses ldl (sign-extending to 64 bits)
; with no redundant zapnot.
define ptr @load_ptr(ptr %pp) {
; CHECK-LABEL: load_ptr:
; CHECK:       ldl $0,0($16)
; CHECK-NOT:   zapnot
; CHECK:       ret
  %p = load ptr, ptr %pp, align 4
  ret ptr %p
}

; Converting an integer to a 32-bit pointer sign-extends canonically with addl.
define ptr @int_to_ptr(i64 %x) {
; CHECK-LABEL: int_to_ptr:
; CHECK:       addl $16,0,$0
; CHECK-NOT:   zapnot
; CHECK:       ret
  %t = trunc i64 %x to i32
  %p = inttoptr i32 %t to ptr
  ret ptr %p
}

; ptrtoint to i64 preserves unsigned 32-bit LLVM IR semantics via zapnot.
define i64 @ptr_to_i64(ptr %p) {
; CHECK-LABEL: ptr_to_i64:
; CHECK:       zapnot $16,15,$0
; CHECK:       ret
  %v = ptrtoint ptr %p to i64
  ret i64 %v
}

; Indexed 32-bit pointer arithmetic uses s4addl without extra zero-extension.
define i32 @indexed_load(ptr %base, i32 signext %idx) {
; CHECK-LABEL: indexed_load:
; CHECK:       s4addl $17,$16,$0
; CHECK:       ldl $0,0($0)
; CHECK:       ret
  %gep = getelementptr i32, ptr %base, i32 %idx
  %v = load i32, ptr %gep, align 4
  ret i32 %v
}

; Kernel-space 32-bit constant address (bit 31 set) is materialized canonically
; sign-extended via ldah/lda so 64-bit load addresses 0xFFFFFFFF80001200.
define i32 @load_kernel_mmio() {
; CHECK-LABEL: load_kernel_mmio:
; CHECK:       ldah $0,-32768($31)
; CHECK:       lda $0,4608($0)
; CHECK:       ldl $0,0($0)
; CHECK:       ret
  %p = inttoptr i32 -2147479040 to ptr ; 0x80001200
  %v = load volatile i32, ptr %p, align 4
  ret i32 %v
}

; Explicit __ptr64 (address space 272) bypasses 32-bit pointer canonicalization.
define i64 @load_ptr64(ptr addrspace(272) %p) {
; CHECK-LABEL: load_ptr64:
; CHECK:       ldq $0,0($16)
; CHECK:       ret
  %v = load i64, ptr addrspace(272) %p, align 8
  ret i64 %v
}

; Alpha32 global address materialization uses 2-instruction ldah/lda (REFHI/REFLO).
define i32 @load_global() {
; CHECK-LABEL: load_global:
; CHECK:       ldah $0,global_val($31) !gprelhigh
; CHECK:       ldl $0,global_val($0) !gprellow
; CHECK:       ret
  %v = load i32, ptr @global_val, align 4
  ret i32 %v
}

; Alpha32 Windows TLS uses call_pal 0xab (rdteb32), TEB+0x2c (ldl), 4-byte
; slot indexing, and ldl to load the module TLS block pointer.
define i32 @read_tls() {
; CHECK-LABEL: read_tls:
; CHECK:       call_pal 0xab
; CHECK:       ldah $1,_tls_index($31) !gprelhigh
; CHECK:       lda $1,_tls_index($1) !gprellow
; CHECK:       ldl $1,0($1)
; CHECK:       ldl $0,44($0)
; CHECK:       s4addl $1,$0,$0
; CHECK:       ldl $0,0($0)
; CHECK:       ldah $0,tls_var($0) !secrelhi
; CHECK:       lda $0,tls_var($0) !secrello
; CHECK:       ldl $0,0($0)
; CHECK:       ret
  %v = load i32, ptr @tls_var, align 4
  ret i32 %v
}
