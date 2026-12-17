; RUN: llc -mtriple=mipsel-pc-windows-msvc < %s | FileCheck %s --check-prefix=WIN
; RUN: llc -mtriple=mipsel-pc-windows-msvc -filetype=obj < %s | llvm-objdump -d - | FileCheck %s --check-prefix=WINOBJ
; RUN: llc -mtriple=mipsel-unknown-linux-gnu -mcpu=mips2 < %s | FileCheck %s --check-prefix=ELF

; On Windows NT MIPS, llvm.debugtrap lowers to `break 22` (encoding 0x0016000d)
; to raise STATUS_BREAKPOINT, while llvm.trap keeps `teq $zero, $zero` and ELF
; MIPS keeps its existing behavior.

declare void @llvm.debugtrap()
declare void @llvm.trap()

define void @test_debugtrap() {
; WIN-LABEL: test_debugtrap:
; WIN:       break 22
; WIN-NEXT:  jr $ra
; WIN-NEXT:  nop
;
; WINOBJ-LABEL: <test_debugtrap>:
; WINOBJ:       0d 00 16 00   break 0x16
; WINOBJ-NEXT:  08 00 e0 03   jr $ra
; WINOBJ-NEXT:  00 00 00 00   nop
;
; ELF-LABEL: test_debugtrap:
; ELF:       teq $zero, $zero
  call void @llvm.debugtrap()
  ret void
}

define void @test_trap() {
; WIN-LABEL: test_trap:
; WIN:       teq $zero, $zero
;
; ELF-LABEL: test_trap:
; ELF:       teq $zero, $zero
  call void @llvm.trap()
  ret void
}
