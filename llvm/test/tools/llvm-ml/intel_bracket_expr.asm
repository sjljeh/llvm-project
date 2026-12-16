; RUN: llvm-ml -m32 /Fo %t.obj %s
; RUN: llvm-objdump -d --x86-asm-syntax=intel %t.obj | FileCheck %s

.386
.model flat

LOWORD EQU [0]
HIWORD EQU [4]

.code
TestBracketExpr PROC
A EQU [esp + 4]
    lea ecx, [esp] + 8
    mov eax, HIWORD(A)
    mov edx, LOWORD(A)
    mul dword ptr HIWORD(A)
    ret
TestBracketExpr ENDP

END

; CHECK-LABEL: <TestBracketExpr>:
; CHECK-NEXT:  lea ecx, [esp + 0x8]
; CHECK-NEXT:  mov eax, dword ptr [esp + 0x8]
; CHECK-NEXT:  mov edx, dword ptr [esp + 0x4]
; CHECK-NEXT:  mul dword ptr [esp + 0x8]
; CHECK-NEXT:  ret
