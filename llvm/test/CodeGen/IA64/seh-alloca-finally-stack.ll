; RUN: llc -mtriple=ia64-pc-windows-msvc -mcpu=itanium2 -O2 -verify-machineinstrs < %s -o %t.s
; RUN: FileCheck %s --check-prefix=ASM < %t.s
; RUN: llvm-mc -triple=ia64-pc-windows-msvc -filetype=obj %t.s -o %t.obj
; RUN: llvm-readobj --unwind %t.obj | FileCheck %s --check-prefix=UNWIND

; Verify that an outlined Windows IA-64 SEH __finally funclet inside a parent
; function using dynamic alloca reserves its call frame statically inside its
; fixed stack frame (P7: mem_stack_f) and emits ZERO unrecorded dynamic
; `adds r12` adjustments inside the funclet body.

declare i32 @__C_specific_handler(...)
declare void @ext_cleanup(i32, ptr)

define i32 @seh_alloca_with_finally(i32 %n, ptr %sink) personality ptr @__C_specific_handler {
; ASM-LABEL: .proc .seh_alloca_with_finally
; ASM:       .vframe
; ASM:       .endp .seh_alloca_with_finally
;
; ASM-LABEL: .proc "?dtor$2@?0?seh_alloca_with_finally@4HA"
; ASM:       .fframe
; ASM:       adds r12 = -
; ASM:       .body
; ASM-NOT:   adds r12 = -
; ASM:       br.call.sptk.many b0 = .ext_cleanup
; ASM:       .restore sp
; ASM:       adds r12 =
; ASM:       br.ret.sptk.many b0
; ASM:       .endp "?dtor$2@?0?seh_alloca_with_finally@4HA"

; UNWIND:    RuntimeFunction {
; UNWIND:      P7: mem_stack_v(
; UNWIND:      P3: psp_gr(
; UNWIND:    RuntimeFunction {
; UNWIND:      P7: mem_stack_f(
; UNWIND:      P7: spill_base(
; UNWIND:      P6: gr_mem(grmask=[r7])
entry:
  %sz = zext i32 %n to i64
  %buf = alloca i32, i64 %sz, align 16
  store i32 %n, ptr %buf, align 4
  invoke void @ext_cleanup(i32 1, ptr %buf)
          to label %cont unwind label %ehcleanup

cont:
  call void @ext_cleanup(i32 2, ptr %buf)
  %v = load i32, ptr %sink, align 4
  ret i32 %v

ehcleanup:
  %cp = cleanuppad within none []
  call void @ext_cleanup(i32 2, ptr %buf) [ "funclet"(token %cp) ]
  cleanupret from %cp unwind to caller
}
