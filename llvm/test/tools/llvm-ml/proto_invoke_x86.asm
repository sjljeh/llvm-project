; RUN: llvm-ml -m32 /c /Fo %t.obj %s
; RUN: llvm-objdump -d -r --x86-asm-syntax=intel %t.obj | FileCheck %s --check-prefix=CHECK-DIS
; RUN: llvm-readobj --symbols %t.obj | FileCheck %s --check-prefix=CHECK-SYM

.386
.model flat, stdcall

Bar PROTO :DWORD, :DWORD
MyPrintf PROTO C :PTR BYTE, :VARARG
FastHelper PROTO FASTCALL :DWORD, :DWORD, :DWORD

.data
fmt BYTE "hi", 0

.code
Caller PROC
    LOCAL x:DWORD
    INVOKE Bar, ADDR x, 42
    INVOKE MyPrintf, ADDR fmt, 1, 2
    INVOKE FastHelper, 10, 20, 30
    INVOKE FastHelper, [edx+4], 99, 1
    INVOKE FastHelper, edx, ecx, 2
    INVOKE FastHelper, [edx+4], [ecx+8], 3
    ret
Caller ENDP

END

; CHECK-SYM-DAG: Name: _Bar@8
; CHECK-SYM-DAG: Name: _MyPrintf
; CHECK-SYM-DAG: Name: @FastHelper@12
; CHECK-SYM-DAG: Name: _Caller@0

; CHECK-DIS-LABEL: <_Caller@0>:
; CHECK-DIS:       push ebp
; CHECK-DIS-NEXT:  mov ebp, esp
; CHECK-DIS-NEXT:  sub esp, 0x4
; CHECK-DIS-NEXT:  push 0x2a
; CHECK-DIS-NEXT:  lea eax, [ebp - 0x4]
; CHECK-DIS-NEXT:  push eax
; CHECK-DIS-NEXT:  call
; CHECK-DIS-NEXT:  IMAGE_REL_I386_REL32 _Bar@8
; CHECK-DIS-NEXT:  push 0x2
; CHECK-DIS-NEXT:  push 0x1
; CHECK-DIS-NEXT:  push 0x0
; CHECK-DIS-NEXT:  IMAGE_REL_I386_DIR32 fmt
; CHECK-DIS-NEXT:  call
; CHECK-DIS-NEXT:  IMAGE_REL_I386_REL32 _MyPrintf
; CHECK-DIS-NEXT:  add esp, 0xc
; CHECK-DIS-NEXT:  push 0x1e
; CHECK-DIS-NEXT:  mov edx, 0x14
; CHECK-DIS-NEXT:  mov ecx, 0xa
; CHECK-DIS-NEXT:  call
; CHECK-DIS-NEXT:  IMAGE_REL_I386_REL32 @FastHelper@12
; CHECK-DIS-NEXT:  push 0x1
; CHECK-DIS-NEXT:  mov ecx, dword ptr [edx + 0x4]
; CHECK-DIS-NEXT:  mov edx, 0x63
; CHECK-DIS-NEXT:  call
; CHECK-DIS-NEXT:  IMAGE_REL_I386_REL32 @FastHelper@12
; CHECK-DIS-NEXT:  push 0x2
; CHECK-DIS-NEXT:  xchg ecx, edx
; CHECK-DIS-NEXT:  call
; CHECK-DIS-NEXT:  IMAGE_REL_I386_REL32 @FastHelper@12
; CHECK-DIS-NEXT:  push 0x3
; CHECK-DIS-NEXT:  mov eax, dword ptr [edx + 0x4]
; CHECK-DIS-NEXT:  mov edx, dword ptr [ecx + 0x8]
; CHECK-DIS-NEXT:  mov ecx, eax
; CHECK-DIS-NEXT:  call
; CHECK-DIS-NEXT:  IMAGE_REL_I386_REL32 @FastHelper@12
; CHECK-DIS-NEXT:  leave
; CHECK-DIS-NEXT:  ret
