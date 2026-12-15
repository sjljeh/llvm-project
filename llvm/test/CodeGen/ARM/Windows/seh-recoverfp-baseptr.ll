; RUN: llc -mtriple=thumbv7-pc-windows-msvc -O2 < %s | FileCheck %s

declare ptr @llvm.eh.recoverfp(ptr, ptr)
declare void @use(ptr, ptr)
declare void @parent()

; When an outlined SEH filter calls llvm.eh.recoverfp and also needs its own
; base pointer (r6, e.g., due to a dynamic alloca / stack realignment), the
; prologue must spill the incoming parent base pointer r6 BEFORE `mov r6, sp`
; overwrites it.
; CHECK-LABEL: seh_filter:
; CHECK:       str{{(\.w)?}} r6, [sp, #[[SLOT:[0-9]+]]]
; CHECK:       mov r6, sp
; CHECK:       ldr{{(\.w)?}} r{{[0-9]+}}, [r6, #[[SLOT]]]
; CHECK:       bl use
define void @seh_filter(ptr %exc, ptr %fp, i32 %n) {
entry:
  %parent_fp = call ptr @llvm.eh.recoverfp(ptr @parent, ptr %fp)
  %dyn = alloca i8, i32 %n, align 16
  call void @use(ptr %parent_fp, ptr %dyn)
  ret void
}
