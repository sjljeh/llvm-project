; RUN: llvm-ml -filetype=s -output-att-asm %s /Fo - | FileCheck %s

.code

text16 SEGMENT use16 PUBLIC 'CODE'
base:
mov word ptr cs:[target - base], ax
mov si, offset target - base
mov di, offset target - offset base
target:
text16 ENDS

mov eax, eax

; CHECK: .code16
; CHECK: movw %ax, %cs:target-base
; CHECK: movw $target-base, %si
; CHECK: movw $target-base, %di
; CHECK: .code32
; CHECK: movl %eax, %eax

END
