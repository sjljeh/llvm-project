; RUN: llc < %s -mtriple=arm64-eabi | FileCheck %s

define void @foo() nounwind {
; CHECK-LABEL: foo
; CHECK: hlt #0x2
  tail call void @llvm.aarch64.hlt(i32 2)
  ret void
}

define i32 @resumable(i32 %x) nounwind {
; CHECK-LABEL: resumable:
; CHECK: hlt #0x1
; CHECK: add w0, w0, #1
; CHECK: ret
  call void @llvm.aarch64.hlt(i32 1)
  %y = add i32 %x, 1
  ret i32 %y
}

declare void @llvm.aarch64.hlt(i32 immarg) nounwind
