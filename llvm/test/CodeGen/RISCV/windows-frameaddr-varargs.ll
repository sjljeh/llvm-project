; REQUIRES: riscv-registered-target
; RUN: llc -mtriple=riscv64-pc-windows-msvc -O2 -verify-machineinstrs < %s | FileCheck %s

; In Windows RISC-V variadic functions, s0 is set to incoming_sp - VarArgsSaveSize
; (RVUW UOP_SetCFA(s0, VarArgsSaveSize)). llvm.frameaddress(0) must add
; VarArgsSaveSize back to return the establisher CFA (sp_on_entry).

declare ptr @llvm.frameaddress.p0(i32 immarg)
declare void @llvm.va_start.p0(ptr)

define ptr @frameaddr_varargs(i32 %a, ...) {
; CHECK-LABEL: frameaddr_varargs:
; CHECK:       addi s0, sp,
; CHECK:       .seh_set_cfa x8, [[OFF:[0-9]+]]
; CHECK:       addi a0, s0, [[OFF]]
; CHECK:       ret
  %ap = alloca ptr, align 8
  call void @llvm.va_start.p0(ptr %ap)
  %fa = call ptr @llvm.frameaddress.p0(i32 0)
  ret ptr %fa
}
