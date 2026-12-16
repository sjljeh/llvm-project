; RUN: llvm-ml -m32 /Fo %t.obj %s
; RUN: llvm-readobj --symbols %t.obj | FileCheck %s
; RUN: llvm-objdump -d -r --x86-asm-syntax=intel %t.obj | FileCheck %s --check-prefix=CHECK-DIS

.386
.model flat, C

MyStruct STRUCT
  x DWORD ?
  y DWORD ?
MyStruct ENDS

EXTERN ExtStruct:MyStruct
EXTERNDEF DefVar:DWORD
EXTERNDEF RefExt:DWORD
EXTERNDEF UnusedExt:DWORD
COMM CommScalar:DWORD
COMM CommArr:BYTE:16
COMM C CommStruct:MyStruct:2

.data
DefVar DD 42

.code
TestProc PROC
    mov eax, ExtStruct.y
    mov ebx, DefVar
    mov ecx, RefExt
    mov edx, CommScalar
    mov esi, OFFSET CommArr
    mov edi, CommStruct.x
    ret
TestProc ENDP

END

; CHECK-NOT: UnusedExt
; CHECK:      Name: _ExtStruct
; CHECK-NEXT: Value: 0
; CHECK-NEXT: Section: IMAGE_SYM_UNDEFINED
; CHECK:      StorageClass: External
; CHECK:      Name: _CommScalar
; CHECK-NEXT: Value: 4
; CHECK-NEXT: Section: IMAGE_SYM_UNDEFINED
; CHECK:      StorageClass: External
; CHECK:      Name: _CommArr
; CHECK-NEXT: Value: 16
; CHECK-NEXT: Section: IMAGE_SYM_UNDEFINED
; CHECK:      StorageClass: External
; CHECK:      Name: _CommStruct
; CHECK-NEXT: Value: 16
; CHECK-NEXT: Section: IMAGE_SYM_UNDEFINED
; CHECK:      StorageClass: External
; CHECK:      Name: _DefVar
; CHECK-NEXT: Value: 0
; CHECK-NEXT: Section: .data
; CHECK:      StorageClass: External
; CHECK:      Name: _TestProc
; CHECK:      Name: _RefExt
; CHECK-NEXT: Value: 0
; CHECK-NEXT: Section: IMAGE_SYM_UNDEFINED
; CHECK:      StorageClass: External
; CHECK-NOT: UnusedExt

; CHECK-DIS: <_TestProc>:
; CHECK-DIS: IMAGE_REL_I386_DIR32 _ExtStruct
; CHECK-DIS: IMAGE_REL_I386_DIR32 _DefVar
; CHECK-DIS: IMAGE_REL_I386_DIR32 _RefExt
; CHECK-DIS: IMAGE_REL_I386_DIR32 _CommScalar
; CHECK-DIS: IMAGE_REL_I386_DIR32 _CommArr
; CHECK-DIS: IMAGE_REL_I386_DIR32 _CommStruct
