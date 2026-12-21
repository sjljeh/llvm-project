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
  push cs
  push ss
  push ds
  push es
  push fs
  push gs
  pop ss
  pop ds
  pop es
  pop fs
  pop gs

; CHECK16-LABEL: <t16>:
; CHECK16-NEXT:  0e       pushw %cs
; CHECK16-NEXT:  16       pushw %ss
; CHECK16-NEXT:  1e       pushw %ds
; CHECK16-NEXT:  06       pushw %es
; CHECK16-NEXT:  0f a0    pushw %fs
; CHECK16-NEXT:  0f a8    pushw %gs
; CHECK16-NEXT:  17       popw %ss
; CHECK16-NEXT:  1f       popw %ds
; CHECK16-NEXT:  07       popw %es
; CHECK16-NEXT:  0f a1    popw %fs
; CHECK16-NEXT:  0f a9    popw %gs
_T16 ENDS

_T32 SEGMENT USE32 PUBLIC 'CODE'
PUBLIC t32
t32:
  push cs
  push ss
  push ds
  push es
  push fs
  push gs
  pop ss
  pop ds
  pop es
  pop fs
  pop gs

; CHECK32-LABEL: <t32>:
; CHECK32-NEXT:  0e       pushl %cs
; CHECK32-NEXT:  16       pushl %ss
; CHECK32-NEXT:  1e       pushl %ds
; CHECK32-NEXT:  06       pushl %es
; CHECK32-NEXT:  0f a0    pushl %fs
; CHECK32-NEXT:  0f a8    pushl %gs
; CHECK32-NEXT:  17       popl %ss
; CHECK32-NEXT:  1f       popl %ds
; CHECK32-NEXT:  07       popl %es
; CHECK32-NEXT:  0f a1    popl %fs
; CHECK32-NEXT:  0f a9    popl %gs
_T32 ENDS

END

;--- m64.asm
.code
PUBLIC t64
t64:
  push fs
  push gs
  pop fs
  pop gs

; CHECK64-LABEL: <t64>:
; CHECK64-NEXT:  0f a0    pushq %fs
; CHECK64-NEXT:  0f a8    pushq %gs
; CHECK64-NEXT:  0f a1    popq %fs
; CHECK64-NEXT:  0f a9    popq %gs
END
