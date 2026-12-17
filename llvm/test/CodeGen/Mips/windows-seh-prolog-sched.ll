; RUN: llc -mtriple=mipsel-pc-windows-msvc -O2 < %s | FileCheck %s

; Verify that the post-RA scheduler treats SEH_PrologEnd as a scheduling
; boundary so body instructions (moves, loads, address materialization) are not
; hoisted into the Windows NT reverse-executed prologue region.

declare void @callee(i32, i32)

; CHECK-LABEL: hoist_callee_move:
; CHECK:       .seh_proc hoist_callee_move
; CHECK:       addiu $sp, $sp, -{{[0-9]+}}
; CHECK-NEXT:  sw $ra, {{[0-9]+}}($sp)
; CHECK-NEXT:  sw $18, {{[0-9]+}}($sp)
; CHECK-NEXT:  sw $17, {{[0-9]+}}($sp)
; CHECK-NEXT:  sw $16, {{[0-9]+}}($sp)
; CHECK-NEXT:  .seh_endprologue
define i32 @hoist_callee_move(i32 %a, i32 %b, i32 %c) {
  call void @callee(i32 %a, i32 %b)
  %s1 = add i32 %a, %b
  %s2 = add i32 %s1, %c
  ret i32 %s2
}

; CHECK-LABEL: hoist_faulting_load:
; CHECK:       .seh_proc hoist_faulting_load
; CHECK:       addiu $sp, $sp, -{{[0-9]+}}
; CHECK-NEXT:  sw $ra, {{[0-9]+}}($sp)
; CHECK-NEXT:  sw $16, {{[0-9]+}}($sp)
; CHECK-NEXT:  .seh_endprologue
; CHECK:       lw
define i32 @hoist_faulting_load(ptr %p, i32 %a) {
  %v = load i32, ptr %p, align 4
  call void @callee(i32 %a, i32 %v)
  %r = add i32 %v, 1
  ret i32 %r
}
