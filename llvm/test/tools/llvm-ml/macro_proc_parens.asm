; RUN: llvm-ml -m32 -filetype=obj %s /Fo %t.obj
; RUN: llvm-objdump -d %t.obj | FileCheck %s

.686p
.model flat

KiEnterTrap MACRO Flags
  if (Flags AND 00008h)
    mov eax, 0DEADh
  else
    mov eax, Flags
  endif
ENDM

EarlyExitProc MACRO Flags
  if (Flags AND 00008h)
    mov eax, 0BEEFh
    EXITM
  endif
  mov eax, Flags
ENDM

TwoArgProc MACRO A, B
  mov eax, A
  mov edx, B
ENDM

MyFunc MACRO A, B
  EXITM <(A + B)>
ENDM

.code
PUBLIC test_m
test_m:
  KiEnterTrap (00001h OR 00004h OR 00100h)
  KiEnterTrap (00001h OR 00008h)
  EarlyExitProc (00001h OR 00004h OR 00100h)
  EarlyExitProc (00001h OR 00008h)
  TwoArgProc (1 + 2) * 3, (4 + 5)
  mov ecx, MyFunc(10, 20)
  mov ebx, MyFunc((1 OR 4), 2)

; CHECK-LABEL: <test_m>:
; CHECK-NEXT:  b8 05 01 00 00  movl $0x105, %eax
; CHECK-NEXT:  b8 ad de 00 00  movl $0xdead, %eax
; CHECK-NEXT:  b8 05 01 00 00  movl $0x105, %eax
; CHECK-NEXT:  b8 ef be 00 00  movl $0xbeef, %eax
; CHECK-NEXT:  b8 09 00 00 00  movl $0x9, %eax
; CHECK-NEXT:  ba 09 00 00 00  movl $0x9, %edx
; CHECK-NEXT:  b9 1e 00 00 00  movl $0x1e, %ecx
; CHECK-NEXT:  bb 07 00 00 00  movl $0x7, %ebx

END
