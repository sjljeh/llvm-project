; RUN: llvm-ml -m32 /Fo %t.obj %s
; RUN: llvm-objdump -d -r --x86-asm-syntax=intel %t.obj | FileCheck %s --check-prefix=CHECK-DIS
; RUN: llvm-readobj --symbols %t.obj | FileCheck %s --check-prefix=CHECK-SYM

.386
.model flat, C

S STRUCT
  a DWORD ?
  b WORD ?
S ENDS

.data
PUBLIC MyByteLabel
MyByteLabel LABEL BYTE
MyDwordLabel LABEL DWORD
MyStructLabel LABEL S
    dd 12345678h
    dw 9ABCh

.code
TestProc PROC
    mov al, MyByteLabel
    mov eax, MyDwordLabel
    mov ebx, MyStructLabel.a
    jmp TargetLbl
TargetLbl LABEL NEAR
    ret
TestProc ENDP

END

; CHECK-DIS: <_TestProc>:
; CHECK-DIS: mov al, byte ptr [0x0]
; CHECK-DIS: IMAGE_REL_I386_DIR32 _MyByteLabel
; CHECK-DIS: mov eax, dword ptr [0x0]
; CHECK-DIS: IMAGE_REL_I386_DIR32 MyDwordLabel
; CHECK-DIS: mov ebx, dword ptr [0x0]
; CHECK-DIS: IMAGE_REL_I386_DIR32 MyStructLabel
; CHECK-DIS: jmp
; CHECK-DIS: ret

; CHECK-SYM-DAG: Name: _MyByteLabel
; CHECK-SYM-DAG: Name: MyDwordLabel
; CHECK-SYM-DAG: Name: MyStructLabel
; CHECK-SYM-DAG: Name: _TestProc
