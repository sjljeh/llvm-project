; RUN: llc -mtriple=alpha64-pc-windows-msvc -filetype=asm %s -o - | FileCheck %s
; RUN: llc -mtriple=alpha64-pc-windows-msvc -filetype=obj %s -o %t.obj
; RUN: llvm-readobj --sections --relocations --hex-dump=.pdata %t.obj | FileCheck %s --check-prefix=OBJ

declare i64 @callee(i64)

define i64 @framed(i64 %x) uwtable {
; CHECK-LABEL: framed:
; CHECK-NEXT:  .seh_proc framed
; CHECK:       lda $30,-{{[0-9]+}}($30)
; CHECK-NEXT:  stq $26,8($30)
; CHECK-NEXT:  .seh_endprologue
; CHECK: bsr $26,$callee..ng
; CHECK:       .seh_endproc
entry:
  %result = call i64 @callee(i64 %x)
  ret i64 %result
}

; Alpha64 runtime-function records contain five absolute 64-bit fields (40 bytes):
; begin, end, exception handler, handler data, and prologue end.
; OBJ: Name: .pdata
; OBJ: RawDataSize: 0x28
; OBJ:      RelocationCount: 3
; OBJ:      0x0 IMAGE_REL_ALPHA_REFQUAD .text
; OBJ:      0x8 IMAGE_REL_ALPHA_REFQUAD .text
; OBJ:      0x20 IMAGE_REL_ALPHA_REFQUAD .text
; OBJ:      Hex dump of section '.pdata':
; OBJ-NEXT: 0x00000000 00000000 00000000 18000000 00000000
; OBJ-NEXT: 0x00000010 00000000 00000000 00000000 00000000
; OBJ-NEXT: 0x00000020 08000000 00000000