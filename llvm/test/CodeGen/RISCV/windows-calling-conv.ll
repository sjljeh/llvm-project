; RUN: llc -mtriple=riscv64-pc-windows-msvc -verify-machineinstrs < %s | FileCheck %s
; RUN: llc -mtriple=riscv64-pc-windows-msvc -filetype=obj < %s | llvm-readobj --relocs - | FileCheck %s --check-prefix=OBJ

target datalayout = "e-m:w-p270:32:32-p271:32:32-p272:64:64-p:64:64-i64:64-i128:128-n32:64-S128"

@imp_global = external dllimport global i32
@exp_global = dllexport global i32 42

declare dllimport i32 @imp_func(i32)
declare void @callee_i128(i64, i128)
declare void @callee_i128_stack(i64, i64, i64, i64, i64, i64, i64, i128)
declare void @callee_vararg(i64, ...)

; Named i128 after i64 must skip odd register a1 and pass in even-odd pair a2:a3.
define i128 @recv_named_i128(i64 %x, i128 %y) {
; CHECK-LABEL: recv_named_i128:
; CHECK-DAG:     mv a0, a2
; CHECK-DAG:     mv a1, a3
; CHECK:         ret
  ret i128 %y
}

; Named i128 when only a7 remains must consume a7 and spill to 16-byte-aligned stack slot.
define i128 @recv_i128_after_7_gprs(i64 %a0, i64 %a1, i64 %a2, i64 %a3,
                                    i64 %a4, i64 %a5, i64 %a6, i128 %y) {
; CHECK-LABEL: recv_i128_after_7_gprs:
; CHECK:         ld a0, 0(sp)
; CHECK-NEXT:    ld a1, 8(sp)
; CHECK-NEXT:    ret
  ret i128 %y
}

; Variadic i128 after i64 also skips odd register a1 and passes in a2:a3.
define void @call_vararg_i128(i64 %x, i128 %y) {
; CHECK-LABEL: call_vararg_i128:
; CHECK:         call callee_vararg
  call void (i64, ...) @callee_vararg(i64 %x, i128 %y)
  ret void
}

; 4-element float HFA returns directly in fa0..fa3 on Windows.
define { float, float, float, float } @ret_hfa4(float %a, float %b, float %c, float %d) {
; CHECK-LABEL: ret_hfa4:
; CHECK-NOT:     sw
; CHECK:         ret
  %s0 = insertvalue { float, float, float, float } poison, float %a, 0
  %s1 = insertvalue { float, float, float, float } %s0, float %b, 1
  %s2 = insertvalue { float, float, float, float } %s1, float %c, 2
  %s3 = insertvalue { float, float, float, float } %s2, float %d, 3
  ret { float, float, float, float } %s3
}

; Variadic homing stores a1..a7 contiguously below sp_entry.
define ptr @vararg_homing(i64 %a0, ...) {
; CHECK-LABEL: vararg_homing:
; CHECK:         addi sp, sp, -80
; CHECK-DAG:     sd a1, 24(sp)
; CHECK-DAG:     sd a2, 32(sp)
; CHECK-DAG:     sd a3, 40(sp)
; CHECK-DAG:     sd a4, 48(sp)
; CHECK-DAG:     sd a5, 56(sp)
; CHECK-DAG:     sd a6, 64(sp)
; CHECK-DAG:     sd a7, 72(sp)
; CHECK:         ret
  %ap = alloca ptr, align 8
  call void @llvm.va_start.p0(ptr %ap)
  %res = load ptr, ptr %ap, align 8
  call void @llvm.va_end.p0(ptr %ap)
  ret ptr %res
}

; Microsoft C++ unprototyped ??_9 vcall thunk: frameless musttail indirect jump
; preserving a0..a7, fa0..fa7, ra, and stack arguments.
define void @"??_9Foo@@$BA@AA"(ptr %this, ...) {
; CHECK-LABEL: "??_9Foo@@$BA@AA":
; CHECK-NOT:     addi sp,
; CHECK:         ld [[VT:t[0-6]]], 0(a0)
; CHECK-NEXT:    ld [[FN:t[13-6]]], 16([[VT]])
; CHECK-NEXT:    jr [[FN]]
  %vtable = load ptr, ptr %this, align 8
  %slot = getelementptr inbounds ptr, ptr %vtable, i64 2
  %fn = load ptr, ptr %slot, align 8
  musttail call void (ptr, ...) %fn(ptr %this, ...)
  ret void
}

; dllimport global variable loads address via __imp_imp_global (PC-relative).
define i32 @load_dllimport_global() {
; CHECK-LABEL: load_dllimport_global:
; CHECK:         auipc [[R:a[0-7]|t[0-6]]], %pcrel_hi(__imp_imp_global)
; CHECK:         ld [[R]], %pcrel_lo({{.*}})([[R]])
; CHECK:         lw a0, 0([[R]])
; CHECK:         ret
  %v = load i32, ptr @imp_global, align 4
  ret i32 %v
}

; dllimport function call loads target via __imp_imp_func and jumps indirectly.
define i32 @call_dllimport_func(i32 %x) {
; CHECK-LABEL: call_dllimport_func:
; CHECK:         auipc [[BASE:t[0-6]|a[1-7]]], %pcrel_hi(__imp_imp_func)
; CHECK:         ld [[FN:t[13-6]]], %pcrel_lo({{.*}})([[BASE]])
; CHECK:         jr [[FN]]
  %r = tail call i32 @imp_func(i32 %x)
  ret i32 %r
}

; dllexport function emits /EXPORT: in .drectve.
define dllexport i32 @exp_func(i32 %x) {
; CHECK-LABEL: exp_func:
; CHECK:         ret
  ret i32 %x
}

; __ptr32 __sptr (addrspace 270) sign-extends; __ptr32 __uptr (addrspace 271) zero-extends.
define ptr @ptr32_sptr_to_ptr64(ptr addrspace(270) %p) {
; CHECK-LABEL: ptr32_sptr_to_ptr64:
; CHECK:         sext.w a0, a0
; CHECK-NEXT:    ret
  %r = addrspacecast ptr addrspace(270) %p to ptr
  ret ptr %r
}

define ptr @ptr32_uptr_to_ptr64(ptr addrspace(271) %p) {
; CHECK-LABEL: ptr32_uptr_to_ptr64:
; CHECK:         zext.w a0, a0
; CHECK-NEXT:    ret
  %r = addrspacecast ptr addrspace(271) %p to ptr
  ret ptr %r
}

define i32 @load_through_ptr32_uptr(ptr addrspace(271) %p) {
; CHECK-LABEL: load_through_ptr32_uptr:
; CHECK:         zext.w a0, a0
; CHECK-NEXT:    lw a0, 0(a0)
; CHECK-NEXT:    ret
  %v = load i32, ptr addrspace(271) %p, align 4
  ret i32 %v
}

; RVV riscv_vector_cc preserves CSR_V (v1..v7, v24..v31) and emits no ELF .variant_cc.
define riscv_vector_cc <vscale x 2 x i64> @win_vectorcall(<vscale x 2 x i64> %a, <vscale x 2 x i64> %b) #0 {
; CHECK-NOT:     .variant_cc
; CHECK-LABEL: win_vectorcall:
; CHECK:         vadd.vv v8, v8, v10
; CHECK:         ret
  %r = add <vscale x 2 x i64> %a, %b
  ret <vscale x 2 x i64> %r
}

attributes #0 = { "target-features"="+v" }

; CHECK: .section .drectve,"yni"
; CHECK: /EXPORT:exp_func
; CHECK: /EXPORT:exp_global,DATA

; OBJ: IMAGE_REL_RISCV64_PCREL32_I __imp_imp_global
; OBJ: IMAGE_REL_RISCV64_PCREL32_I __imp_imp_func

declare void @llvm.va_start.p0(ptr)
declare void @llvm.va_end.p0(ptr)
