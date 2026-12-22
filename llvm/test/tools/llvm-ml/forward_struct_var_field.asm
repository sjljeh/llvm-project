; RUN: llvm-ml -m32 /c /Fo %t32.obj %s
; RUN: llvm-objdump -d --x86-asm-syntax=intel %t32.obj | FileCheck %s --check-prefix=X86
; RUN: llvm-ml -m64 /c /Fo %t64.obj %s
; RUN: llvm-objdump -d --x86-asm-syntax=intel %t64.obj | FileCheck %s --check-prefix=X64

ifdef RAX
else
.model flat
endif

COMMENT *
  this struct comment must not corrupt StructDepth in forward scanning
*

INNER STRUCT
    x WORD ?
    y WORD ?
INNER ENDS

OUTER STRUCT
    a DWORD ?
    b INNER <>
    c BYTE ?
OUTER ENDS

STRUCT_64 STRUCT
    pad QWORD ?
    field DWORD ?
STRUCT_64 ENDS

STRUCT_32 STRUCT
    pad DWORD ?
    field DWORD ?
STRUCT_32 ENDS

.code
test_fwd PROC
    mov eax, DWORD PTR [g_outer.a]
    mov ax, WORD PTR [g_outer.b.y]
    mov al, BYTE PTR [g_outer.c]
    mov ecx, SIZEOF g_outer
    mov edx, OFFSET g_outer.b.y
    mov ecx, SIZEOF g_arr
    mov edx, LENGTHOF g_arr
    mov eax, TYPE g_arr
    mov eax, g_cond1.field
    mov ecx, g_cond2.field
    ret
test_fwd ENDP

.data
g_outer OUTER <1, <2, 3>, 4>
g_arr OUTER 4 DUP (<>)

IF 0
g_cond1 STRUCT_64 <>
ELSE
g_cond1 STRUCT_32 <>
ENDIF

IFDEF RAX
g_cond2 STRUCT_64 <>
ELSE
g_cond2 STRUCT_32 <>
ENDIF
END

; X86: <test_fwd>:
; X86: mov eax, dword ptr [0x0]
; X86: mov ax, word ptr [0x6]
; X86: mov al, byte ptr [0x8]
; X86: mov ecx, 0x9
; X86: mov edx, 0x6
; X86: mov ecx, 0x24
; X86: mov edx, 0x4
; X86: mov eax, 0x9
; X86: mov eax, dword ptr [0x31]
; X86: mov ecx, dword ptr [0x39]
; X86: ret

; X64: <test_fwd>:
; X64: mov eax, dword ptr [rip]
; X64: mov ax, word ptr [rip + 0x6]
; X64: mov al, byte ptr [rip + 0x8]
; X64: mov ecx, 0x9
; X64: mov edx, 0x6
; X64: mov ecx, 0x24
; X64: mov edx, 0x4
; X64: mov eax, 0x9
; X64: mov eax, dword ptr [rip + 0x31]
; X64: mov ecx, dword ptr [rip + 0x3d]
; X64: ret
