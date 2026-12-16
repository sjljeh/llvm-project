; RUN: llvm-ml64 /c /Fo %t.obj %s
; RUN: llvm-readobj --sections --section-data %t.obj | FileCheck %s

AddOne MACRO x
    EXITM <(x) + 1>
ENDM

MyM MACRO n
    IF n EQ 0
        GOTO done
    ENDIF
    dd n
:done
ENDM

Foo MACRO
    dd 1
ENDM

.data
    dd AddOne(41)
    MyM 0
    MyM 7
    Foo
    PURGE Foo
Foo MACRO
    dd 2
ENDM
    Foo
END

; CHECK: Name: .data
; CHECK: SectionData (
; CHECK-NEXT: 0000: 2A000000 07000000 01000000 02000000
