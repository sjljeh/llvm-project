; RUN: split-file %s %t.dir
; RUN: llvm-ml -m32 -filetype=obj %t.dir/m32.asm /Fo %t.32.obj
; RUN: llvm-objdump -d --section=_T16 --triple=i386-unknown-code16 %t.32.obj | FileCheck %s --check-prefix=CHECK16
; RUN: llvm-objdump -d --section=_T32 %t.32.obj | FileCheck %s --check-prefix=CHECK32
; RUN: llvm-ml -m64 -filetype=obj %t.dir/m64.asm /Fo %t.64.obj
; RUN: llvm-objdump -d %t.64.obj | FileCheck %s --check-prefix=CHECK64

;--- m32.asm
.686p

_T16 SEGMENT USE16 PUBLIC 'CODE'
PUBLIC t16
t16:
  mov ax, cs
  mov eax, cs
  mov bp, cs
  mov ebp, cs
  mov ds, ax
  mov ds, eax

; CHECK16-LABEL: <t16>:
; CHECK16-NEXT:  8c c8     movw %cs, %ax
; CHECK16-NEXT:  66 8c c8  movl %cs, %eax
; CHECK16-NEXT:  8c cd     movw %cs, %bp
; CHECK16-NEXT:  66 8c cd  movl %cs, %ebp
; CHECK16-NEXT:  8e d8     movw %ax, %ds
; CHECK16-NEXT:  66 8e d8  movl %eax, %ds
_T16 ENDS

_T32 SEGMENT USE32 PUBLIC 'CODE'
PUBLIC t32
t32:
  mov ax, cs
  mov eax, cs
  mov bp, cs
  mov ebp, cs
  mov ds, ax
  mov ds, eax

; CHECK32-LABEL: <t32>:
; CHECK32-NEXT:  66 8c c8  movw %cs, %ax
; CHECK32-NEXT:  8c c8     movl %cs, %eax
; CHECK32-NEXT:  66 8c cd  movw %cs, %bp
; CHECK32-NEXT:  8c cd     movl %cs, %ebp
; CHECK32-NEXT:  66 8e d8  movw %ax, %ds
; CHECK32-NEXT:  8e d8     movl %eax, %ds
_T32 ENDS

END

;--- m64.asm
.code
PUBLIC t64
t64:
  mov ax, cs
  mov eax, cs
  mov rax, cs
  mov ds, ax
  mov ds, eax
  mov ds, rax

; CHECK64-LABEL: <t64>:
; CHECK64-NEXT:  66 8c c8  movw %cs, %ax
; CHECK64-NEXT:  8c c8     movl %cs, %eax
; CHECK64-NEXT:  48 8c c8  movq %cs, %rax
; CHECK64-NEXT:  66 8e d8  movw %ax, %ds
; CHECK64-NEXT:  8e d8     movl %eax, %ds
; CHECK64-NEXT:  48 8e d8  movq %rax, %ds
END
