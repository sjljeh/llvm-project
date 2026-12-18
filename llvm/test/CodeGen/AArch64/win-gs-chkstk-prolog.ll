; RUN: llc -mtriple=aarch64-pc-windows-msvc < %s | FileCheck %s --check-prefix=ARM64
; RUN: llc -mtriple=arm64ec-pc-windows-msvc < %s | FileCheck %s --check-prefix=ARM64EC
; RUN: llc -mtriple=aarch64-pc-windows-msvc -filetype=obj -o %t.a64.obj %s
; RUN: llvm-readobj --unwind %t.a64.obj | FileCheck %s --check-prefix=UNWIND
; RUN: llc -mtriple=arm64ec-pc-windows-msvc -filetype=obj -o %t.ec.obj %s
; RUN: llvm-readobj --unwind %t.ec.obj | FileCheck %s --check-prefix=UNWIND-EC

; Functions with an FP frame and a >= 4KB stack probe under /GS must keep
; mov x15 / bl __chkstk / sub sp inside the SEH prologue (before
; .seh_endprologue) with matching .seh_nop opcodes so STATUS_STACK_OVERFLOW
; inside __chkstk unwinds without invoking __GSHandlerCheck on an uninitialized
; or unprobed cookie slot.

declare void @touch(ptr)

define dso_local i32 @plain_big_gs(i32 %n) sspstrong {
entry:
  %buf = alloca [8192 x i8], align 1
  call void @touch(ptr %buf)
  %idx = and i32 %n, 8191
  %gep = getelementptr inbounds [8192 x i8], ptr %buf, i32 0, i32 %idx
  %v = load i8, ptr %gep, align 1
  %r = sext i8 %v to i32
  ret i32 %r
}

; ARM64-LABEL: plain_big_gs:
; ARM64:       .seh_handler __GSHandlerCheck, @unwind, @except
; ARM64:       .seh_add_fp
; ARM64-NEXT:  mov x15, #
; ARM64-NEXT:  .seh_nop
; ARM64-NEXT:  bl __chkstk
; ARM64-NEXT:  .seh_nop
; ARM64-NEXT:  sub sp, sp, x15, lsl #4
; ARM64-NEXT:  .seh_nop
; ARM64-NEXT:  .seh_endprologue

; ARM64EC-LABEL: "#plain_big_gs":
; ARM64EC:       .seh_handler "#__GSHandlerCheck", @unwind, @except
; ARM64EC:       .seh_add_fp
; ARM64EC-NEXT:  mov x15, #
; ARM64EC-NEXT:  .seh_nop
; ARM64EC-NEXT:  bl "#__chkstk_arm64ec"
; ARM64EC-NEXT:  .seh_nop
; ARM64EC-NEXT:  sub sp, sp, x15, lsl #4
; ARM64EC-NEXT:  .seh_nop
; ARM64EC-NEXT:  .seh_endprologue

; UNWIND: Function: plain_big_gs
; UNWIND: Prologue [
; UNWIND-NEXT: 0xe3 ; nop
; UNWIND-NEXT: 0xe3 ; nop
; UNWIND-NEXT: 0xe3 ; nop
; UNWIND-NEXT: {{.*}} ; add fp, sp, #
; UNWIND: Routine: __GSHandlerCheck

; UNWIND-EC: Function: #plain_big_gs
; UNWIND-EC: Prologue [
; UNWIND-EC-NEXT: 0xe3 ; nop
; UNWIND-EC-NEXT: 0xe3 ; nop
; UNWIND-EC-NEXT: 0xe3 ; nop
; UNWIND-EC-NEXT: {{.*}} ; add fp, sp, #
; UNWIND-EC: Routine: #__GSHandlerCheck
