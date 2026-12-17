; RUN: opt -mtriple=riscv64-pc-windows-msvc -passes=cfguard -S < %s | FileCheck %s --check-prefix=IR
; RUN: llc -mtriple=riscv64-pc-windows-msvc -verify-machineinstrs < %s | FileCheck %s --check-prefix=DISPATCH
; RUN: llc -mtriple=riscv64-pc-windows-msvc -filetype=obj < %s | llvm-readobj --relocs - | FileCheck %s --check-prefix=OBJ

; Verify Control Flow Guard on Windows RISC-V64:
; - Default mode is Dispatch (__guard_dispatch_icall_fptr):
;     target VA in t1 (x6), dispatcher loaded into t3 (x28), jalr t3 (or jr t3 for tail call).
; - Check-mode fallback (cfguard_checkcc / __guard_check_icall_fptr):
;     target VA in t1 (x6), check helper loaded into t3 (x28), jalr t3, then jalr t1.

declare i32 @target_fn(i32)

; IR-LABEL: define i32 @test_cfg_dispatch(
; IR:         %[[FPTR:.*]] = load ptr, ptr @__guard_dispatch_icall_fptr
; IR:         %[[RES:.*]] = call i32 %[[FPTR]](i32 %x) [ "cfguardtarget"(ptr %fn) ]
; IR:         ret i32 %[[RES]]

define i32 @test_cfg_dispatch(ptr %fn, i32 %x) {
; DISPATCH-LABEL: test_cfg_dispatch:
; DISPATCH:         auipc [[BASE:a[0-7]|t[0-6]]], %pcrel_hi(__guard_dispatch_icall_fptr)
; DISPATCH:         ld t3, %pcrel_lo({{.*}})([[BASE]])
; DISPATCH-DAG:     mv t1, a0
; DISPATCH-DAG:     mv a0, a1
; DISPATCH:         jalr t3
; DISPATCH:         ret
  %r = call i32 %fn(i32 %x)
  ret i32 %r
}

define i32 @test_cfg_dispatch_tail(ptr %fn, i32 %x) {
; DISPATCH-LABEL: test_cfg_dispatch_tail:
; DISPATCH:         auipc [[BASE:a[0-7]|t[0-6]]], %pcrel_hi(__guard_dispatch_icall_fptr)
; DISPATCH:         ld t3, %pcrel_lo({{.*}})([[BASE]])
; DISPATCH-DAG:     mv t1, a0
; DISPATCH-DAG:     mv a0, a1
; DISPATCH:         jr t3
  %r = tail call i32 %fn(i32 %x)
  ret i32 %r
}

; guard_nocf suppresses CFG instrumentation.
define i32 @test_cfg_nocf(ptr %fn, i32 %x) {
; DISPATCH-LABEL: test_cfg_nocf:
; DISPATCH-NOT:     __guard_dispatch_icall_fptr
; DISPATCH:         jr
  %r = tail call i32 %fn(i32 %x) #0
  ret i32 %r
}

; Explicit Check-mode fallback via CallingConv::CFGuard_Check (guard_nocf on the
; final indirect call so the pass does not double-instrument it).
@__guard_check_icall_fptr = external dso_local global ptr

define i32 @test_cfg_check_fallback(ptr %fn, i32 %x) {
; DISPATCH-LABEL: test_cfg_check_fallback:
; DISPATCH:         auipc [[BASE:a[0-7]|t[0-6]]], %pcrel_hi(__guard_check_icall_fptr)
; DISPATCH:         ld t3, %pcrel_lo({{.*}})([[BASE]])
; DISPATCH:         mv t1, a0
; DISPATCH:         jalr t3
; DISPATCH:         jalr t1
  %chk = load ptr, ptr @__guard_check_icall_fptr, align 8
  call cfguard_checkcc void %chk(ptr %fn) #0
  %r = call i32 %fn(i32 %x) #0
  ret i32 %r
}

attributes #0 = { "guard_nocf" }

; OBJ: IMAGE_REL_RISCV64_PCREL32_I __guard_dispatch_icall_fptr
; OBJ: IMAGE_REL_RISCV64_PCREL32_I __guard_check_icall_fptr

!llvm.module.flags = !{!0}
!0 = !{i32 2, !"cfguard", i32 2}
