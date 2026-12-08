; RUN: llvm-ml64 /Zi /I %S %s /Fo %t.obj
; RUN: llvm-readobj --codeview %t.obj | FileCheck %s --implicit-check-not="<instantiation>" --implicit-check-not="<expansion>"

OP TEXTEQU <mov>
INST TEXTEQU <nop>

.code

LocalProc PROC PRIVATE
  OP eax, ebx
  INST
INCLUDE Inputs/debug_info_nop.inc
INCLUDE Inputs/debug_info_nop.inc
  ret
LocalProc ENDP

CrossSectionProc PROC
  nop
.data
  DWORD 1
CrossSectionProc ENDP

.code

UnclosedProc PROC
  ret

; CHECK:      SubSectionType: FileChecksums
; CHECK:      Filename: {{.*}}debug_info_macros.asm
; CHECK:      Filename: {{.*}}debug_info_nop.inc
; CHECK-NOT:  Filename: {{.*}}debug_info_nop.inc
; CHECK:      SubSectionType: Symbols
; CHECK:      ProcSym {
; CHECK-NEXT:   Kind: S_LPROC32 (0x110F)
; CHECK:        DisplayName: LocalProc
; CHECK:      GlobalProcSym {
; CHECK-NEXT:   Kind: S_GPROC32 (0x1110)
; CHECK:        DisplayName: CrossSectionProc
; CHECK:      GlobalProcSym {
; CHECK-NEXT:   Kind: S_GPROC32 (0x1110)
; CHECK:        DisplayName: UnclosedProc

END
