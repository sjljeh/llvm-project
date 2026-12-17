; RUN: llc -mtriple=powerpcle-pc-windows-msvc -O2 -verify-machineinstrs < %s | \
; RUN:   FileCheck %s --check-prefix=ASM
; RUN: llc -mtriple=powerpcle-pc-windows-msvc -O2 -filetype=obj < %s -o %t.obj
; RUN: llvm-objdump -d %t.obj | FileCheck %s --check-prefix=OBJ

declare void @llvm.debugtrap()
declare void @llvm.trap()

; ASM-LABEL: ..test_debugtrap:
; ASM:       twi 31, 0, 22
; ASM:       blr
;
; OBJ-LABEL: <..test_debugtrap>:
; OBJ:       16 00 e0 0f
; OBJ-NEXT:  20 00 80 4e
define void @test_debugtrap() {
  call void @llvm.debugtrap()
  ret void
}

; ASM-LABEL: ..test_trap:
; ASM:       trap
;
; OBJ-LABEL: <..test_trap>:
; OBJ:       08 00 e0 7f
define void @test_trap() {
  call void @llvm.trap()
  unreachable
}
