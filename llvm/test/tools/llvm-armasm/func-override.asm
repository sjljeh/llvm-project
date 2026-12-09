; REQUIRES: aarch64-registered-target
; Verify -funcOverride:<func> emits ABS External <func>_$fo_default$,
; UNDEF External <func>_$fo$, and .drectve /ALTERNATENAME entry.
; RUN: llvm-armasm64 -funcOverride:myfn %s %t.obj
; RUN: llvm-readobj --symbols --coff-directives %t.obj | FileCheck %s
; RUN: not llvm-armasm64 -funcOverride: %s %t-err.obj 2>&1 | FileCheck %s --check-prefix=ERR

        AREA |.text|, CODE, READONLY
        EXPORT myfn
myfn    PROC
        mov x0, #1
        ret
        ENDP
        END

; CHECK:      Name: myfn_$fo_default$
; CHECK-NEXT: Value: 0
; CHECK-NEXT: Section: IMAGE_SYM_ABSOLUTE (-1)
; CHECK-NEXT: BaseType: Null
; CHECK-NEXT: ComplexType: Null
; CHECK-NEXT: StorageClass: External
; CHECK:      Name: myfn_$fo$
; CHECK-NEXT: Value: 0
; CHECK-NEXT: Section: IMAGE_SYM_UNDEFINED (0)
; CHECK-NEXT: BaseType: Null
; CHECK-NEXT: ComplexType: Null
; CHECK-NEXT: StorageClass: External
; CHECK:      Directive(s):  /ALTERNATENAME:myfn_$fo$=myfn_$fo_default$
; ERR:        error: missing function name for '-funcOverride:'
