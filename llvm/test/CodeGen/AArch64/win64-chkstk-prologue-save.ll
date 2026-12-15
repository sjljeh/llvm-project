; RUN: llc -mtriple=aarch64-windows-msvc < %s | FileCheck %s
; RUN: llc -mtriple=aarch64-windows-msvc -filetype=obj -o /dev/null %s
; RUN: llc -mtriple=arm64ec-windows-msvc -filetype=obj -o /dev/null %s

declare void @callee()
declare i32 @bar_val(i32)

; Never emit bl __chkstk before saving LR (x30) in the prologue (even under
; /Gs0): ARM64 .xdata has no opcode to restore x30 from a scratch register, so
; clobbering x30 before stp x29, x30 breaks unwinding on STATUS_STACK_OVERFLOW.
; Matching MSVC ARM64, CSR-only saves use normal pre-decrement saves and only
; local stack allocations after CSR saves invoke __chkstk.
define dso_local void @probe_prologue_save() "stack-probe-size"="0" {
; CHECK-LABEL: probe_prologue_save:
; CHECK-NOT:   bl __chkstk
; CHECK:       stp x29, x30, [sp, #-16]!
; CHECK:       .seh_endprologue
; CHECK:       bl callee
  call void @callee()
  ret void
}

; When local stack space exceeds the probe threshold (e.g. /Gs0 with locals),
; save CSRs (including x30) first and then call __chkstk before allocating
; local stack space.
define dso_local void @probe_after_csr_save() "stack-probe-size"="0" {
; CHECK-LABEL: probe_after_csr_save:
; CHECK:       stp x29, x30, [sp, #-16]!
; CHECK:       .seh_save_fplr_x 16
; CHECK:       mov x15, #2
; CHECK:       bl __chkstk
; CHECK:       sub sp, sp, x15, lsl #4
; CHECK:       .seh_endprologue
; CHECK:       bl callee
  %buf = alloca [32 x i8], align 8
  call void @callee()
  store volatile i8 1, ptr %buf
  ret void
}

; preserve_most / preserve_all functions with /Gs0 also save CSRs before any
; probing and never clobber live-ins or LR prior to saving x30.
define dso_local preserve_mostcc i32 @probe_preserve_most(i32 %a, i32 %b) "stack-probe-size"="0" {
; CHECK-LABEL: probe_preserve_most:
; CHECK-NEXT:  .seh_proc probe_preserve_most
; CHECK-NOT:   bl __chkstk
; CHECK:       stp x29, x30, [sp
; CHECK:       .seh_endprologue
  %r1 = call i32 @bar_val(i32 %a)
  %r2 = call i32 @bar_val(i32 %b)
  %sum = add i32 %r1, %r2
  ret i32 %sum
}

define dso_local preserve_allcc i32 @probe_preserve_all(i32 %a, i32 %b) "stack-probe-size"="0" {
; CHECK-LABEL: probe_preserve_all:
; CHECK-NEXT:  .seh_proc probe_preserve_all
; CHECK-NOT:   bl __chkstk
; CHECK:       stp x29, x30, [sp
; CHECK:       .seh_endprologue
  %r1 = call i32 @bar_val(i32 %a)
  %r2 = call i32 @bar_val(i32 %b)
  %sum = add i32 %r1, %r2
  ret i32 %sum
}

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
