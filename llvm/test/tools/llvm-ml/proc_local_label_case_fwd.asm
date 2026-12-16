; RUN: llvm-ml64 %s /Fo %t_nocp.obj
; RUN: llvm-readobj --relocations --symbols %t_nocp.obj | FileCheck %s --check-prefix=NOCP
; RUN: llvm-ml64 /Cp %s /Fo %t_cp.obj
; RUN: llvm-readobj --relocations --expand-relocs --symbols %t_cp.obj | FileCheck %s --check-prefix=CP

; Without /Cp, a forward reference inside PROC to a post-ENDP :: global label
; with different casing must resolve directly with no undefined relocation.
; With /Cp, the mismatched case stays an unresolved external reference.

.code
p1 PROC
  jmp LATER_GLOBAL
p1 ENDP

later_global::
  ret

; NOCP:      Relocations [
; NOCP-NEXT: ]
; NOCP-NOT:  Name: LATER_GLOBAL
; NOCP:      Name: later_global

; CP:        Relocations [
; CP:          Symbol: LATER_GLOBAL
; CP:        Name: later_global
; CP:        Name: LATER_GLOBAL
; CP-NEXT:   Value: 0
; CP-NEXT:   Section: IMAGE_SYM_UNDEFINED

END
