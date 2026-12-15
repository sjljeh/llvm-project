; RUN: llc -mtriple=aarch64-windows-msvc < %s | FileCheck %s
; RUN: llc -mtriple=aarch64-windows-msvc -filetype=obj -o /dev/null %s
; RUN: llc -mtriple=arm64ec-windows-msvc -filetype=obj -o /dev/null %s

declare void @callee()
declare i32 @bar_val(i32)

; When PrologueSaveSize itself exceeds the stack probe threshold (e.g. /Gs0
; with CSR saves and no separate local stack allocation), emit __chkstk before
; spilling callee-saved registers while preserving incoming LR in a scratch
; register across the call to __chkstk.
define dso_local void @probe_prologue_save() "stack-probe-size"="0" {
; CHECK-LABEL: probe_prologue_save:
; CHECK:       mov [[LRSCRATCH:x[0-9]+]], x30
; CHECK:       .seh_nop
; CHECK:       mov x15, #1
; CHECK:       .seh_nop
; CHECK:       bl __chkstk
; CHECK:       .seh_nop
; CHECK:       mov x30, [[LRSCRATCH]]
; CHECK:       .seh_nop
; CHECK:       sub sp, sp, x15, lsl #4
; CHECK:       .seh_stackalloc 16
; CHECK:       stp x29, x30, [sp]
; CHECK:       .seh_endprologue
; CHECK:       bl callee
  call void @callee()
  ret void
}

; preserve_most treats X9-X15 as callee-saved; probing before CSR saves must
; pick caller-saved scratch registers (not X9/X10) and emit valid SEH unwind
; directives starting at .seh_proc.
define dso_local preserve_mostcc i32 @probe_preserve_most(i32 %a, i32 %b) "stack-probe-size"="0" {
; CHECK-LABEL: probe_preserve_most:
; CHECK-NEXT:  .seh_proc probe_preserve_most
; CHECK:       mov [[X15SCRATCH:x[2-8]]], x15
; CHECK-NEXT:  .seh_nop
; CHECK-NEXT:  mov [[LRSCRATCH:x[2-8]]], x30
; CHECK-NEXT:  .seh_nop
; CHECK:       bl __chkstk
; CHECK:       mov x30, [[LRSCRATCH]]
; CHECK:       mov x15, [[X15SCRATCH]]
; CHECK:       stp x9, x10, [sp, #32]
; CHECK:       .seh_endprologue
  %r1 = call i32 @bar_val(i32 %a)
  %r2 = call i32 @bar_val(i32 %b)
  %sum = add i32 %r1, %r2
  ret i32 %sum
}

; preserve_all also treats X9-X15 as callee-saved; with free caller-saved
; argument registers (X2-X8), it probes safely without clobbering CSRs.
define dso_local preserve_allcc i32 @probe_preserve_all(i32 %a, i32 %b) "stack-probe-size"="0" {
; CHECK-LABEL: probe_preserve_all:
; CHECK-NEXT:  .seh_proc probe_preserve_all
; CHECK:       mov [[X15SCRATCH:x[2-8]]], x15
; CHECK-NEXT:  .seh_nop
; CHECK-NEXT:  mov [[LRSCRATCH:x[2-8]]], x30
; CHECK-NEXT:  .seh_nop
; CHECK:       bl __chkstk
; CHECK:       mov x30, [[LRSCRATCH]]
; CHECK:       mov x15, [[X15SCRATCH]]
; CHECK:       .seh_endprologue
  %r1 = call i32 @bar_val(i32 %a)
  %r2 = call i32 @bar_val(i32 %b)
  %sum = add i32 %r1, %r2
  ret i32 %sum
}

; When all caller-saved GPRs (X0-X8) are live-in and X9-X15 are callee-saved,
; fall back to pre-decrement CSR saves instead of clobbering CSRs or live-ins.
define dso_local preserve_mostcc void @probe_preserve_most_all_live(ptr sret([8 x i64]) %out, i64 %a0, i64 %a1, i64 %a2, i64 %a3, i64 %a4, i64 %a5, i64 %a6, i64 %a7) "stack-probe-size"="0" {
; CHECK-LABEL: probe_preserve_most_all_live:
; CHECK-NEXT:  .seh_proc probe_preserve_most_all_live
; CHECK-NOT:   bl __chkstk
; CHECK:       .seh_endprologue
  %r = call i32 @bar_val(i32 1)
  %ext = sext i32 %r to i64
  %s0 = add i64 %a0, %a1
  %s1 = add i64 %a2, %a3
  %s2 = add i64 %a4, %a5
  %s3 = add i64 %a6, %a7
  %s4 = add i64 %s0, %s1
  %s5 = add i64 %s2, %s3
  %s6 = add i64 %s4, %s5
  %s7 = add i64 %s6, %ext
  store i64 %s7, ptr %out
  ret void
}

; Ordinary function compiled for ARM64EC with a small stack-probe-size
; synthesizes an entry thunk with live-in X9; probing must not clobber X9.
define dso_local i32 @add_arm64ec(i32 %a, i32 %b) "stack-probe-size"="64" {
  %s = add i32 %a, %b
  ret i32 %s
}
