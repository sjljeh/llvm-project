; RUN: llvm-ml -m32 /Fo %t.obj %s
; RUN: llvm-objdump -d --x86-asm-syntax=intel %t.obj | FileCheck %s

.386
.model flat

cByte_MyFunc EQU 8
_MyFunc EQU <_MyFunc@8>

stdRET MACRO Func
    ret cByte&Func
ENDM

.code
ALIGN DWORD
_MyFunc PROC
    mov eax, [esp+4]
    stdRET _MyFunc
_MyFunc ENDP

END

; CHECK-LABEL: <_MyFunc@8>:
; CHECK-NEXT:  mov eax, dword ptr [esp + 0x4]
; CHECK-NEXT:  ret 0x8
