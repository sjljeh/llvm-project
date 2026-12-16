; RUN: llvm-ml -m32 /Fo %t.obj %s
; RUN: llvm-objdump -d --x86-asm-syntax=intel %t.obj | FileCheck %s

.386
.model flat

PCR EQU fs:
USERDATA EQU ds:[0FFDF0000H]
MYMEM EQU DWORD PTR [ebp+8]
NUMVAL EQU 10h + 20h

.code
TestEqu PROC
    mov eax, PCR [18h]
    mov edx, USERDATA
    mov ecx, MYMEM
    mov ebx, NUMVAL
    ret
TestEqu ENDP

END

; CHECK: <TestEqu>:
; CHECK: mov eax, dword ptr fs:[0x18]
; CHECK: 3e 8b 15 00 00 df ff
; CHECK: mov ecx, dword ptr [ebp + 0x8]
; CHECK: mov ebx, 0x30
; CHECK: ret
