; RUN: llvm-ml -m32 /Fo %t.obj %s
; RUN: llvm-objdump -d --x86-asm-syntax=intel %t.obj | FileCheck %s --check-prefix=CHECK-DIS
; RUN: llvm-readobj --sections --section-data %t.obj | FileCheck %s --check-prefix=CHECK-DATA

.386
.model flat

MYVAL EQU \ ; comment after backslash
    10h + \
    20h

.data
arr DD \ ; first line
    1, \
    2, \ ; second line
    MYVAL

.code
ContProc \ ; proc continuation
    PROC
    mov \ ; instruction continuation
        eax, \
        MYVAL
    ret
ContProc ENDP

END

; CHECK-DIS: <ContProc>:
; CHECK-DIS: mov eax, 0x30
; CHECK-DIS: ret

; CHECK-DATA: Name: .data
; CHECK-DATA: SectionData (
; CHECK-DATA-NEXT: 0000: 01000000 02000000 30000000
