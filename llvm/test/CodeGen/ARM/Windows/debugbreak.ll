; RUN: llc -mtriple=thumbv7-pc-windows-msvc -filetype=obj -o %t.obj %s
; RUN: llvm-objdump -d %t.obj | FileCheck %s

; Windows ARM32 __debugbreak() / llvm.debugtrap must emit 0xDEFE (udf #254),
; not 0xBE00 (bkpt #0).
; CHECK-LABEL: <test_debugbreak>:
; CHECK:       defe
; CHECK-NOT:   be00
; CHECK:       bx lr

declare void @llvm.debugtrap()

define void @test_debugbreak() {
  call void @llvm.debugtrap()
  ret void
}
