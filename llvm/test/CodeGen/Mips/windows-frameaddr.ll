; REQUIRES: mips-registered-target
; RUN: llc -mtriple=mipsel-pc-windows-msvc -O2 -verify-machineinstrs < %s | FileCheck %s

; On Windows NT MIPS, llvm.frameaddress(0) (used by _setjmp/_setjmpex) must
; return the NT establisher frame (incoming $sp in single-step frames) rather
; than $fp at the bottom of the allocated stack frame.

declare ptr @llvm.frameaddress.p0(i32 immarg)
declare void @use_ptr(ptr)

define ptr @frameaddr_single_step() {
; CHECK-LABEL: frameaddr_single_step:
; CHECK:       addiu $sp, $sp, -[[SIZE:[0-9]+]]
; CHECK:       addiu $2, ${{fp|sp}}, [[SIZE]]
; CHECK:       jr $ra
  %slot = alloca i32, align 4
  call void @use_ptr(ptr %slot)
  %fp = call ptr @llvm.frameaddress.p0(i32 0)
  ret ptr %fp
}
