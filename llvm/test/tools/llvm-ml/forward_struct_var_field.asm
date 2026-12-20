; RUN: llvm-ml -m32 /c /Fo %t32.obj %s
; RUN: llvm-objdump -d --x86-asm-syntax=intel %t32.obj | FileCheck %s --check-prefix=X86
; RUN: llvm-ml -m64 /c /Fo %t64.obj %s
; RUN: llvm-objdump -d --x86-asm-syntax=intel %t64.obj | FileCheck %s --check-prefix=X64

ifdef RAX
else
.model flat
endif

INNER STRUCT
    x WORD ?
    y WORD ?
INNER ENDS

OUTER STRUCT
    a DWORD ?
    b INNER <>
    c BYTE ?
OUTER ENDS

.code
test_fwd PROC
    mov eax, DWORD PTR [g_outer.a]
    mov ax, WORD PTR [g_outer.b.y]
    mov al, BYTE PTR [g_outer.c]
    mov ecx, SIZEOF g_outer
    mov edx, OFFSET g_outer.b.y
    ret
test_fwd ENDP

.data
g_outer OUTER <1, <2, 3>, 4>
END

; X86: <test_fwd>:
; X86: mov eax, dword ptr [0x0]
; X86: mov ax, word ptr [0x6]
; X86: mov al, byte ptr [0x8]
; X86: mov ecx, 0x9
; X86: mov edx, 0x6
; X86: ret

; X64: <test_fwd>:
; X64: mov eax, dword ptr [rip]
; X64: mov ax, word ptr [rip + 0x6]
; X64: mov al, byte ptr [rip + 0x8]
; X64: mov ecx, 0x9
; X64: mov edx, 0x6
; X64: ret
