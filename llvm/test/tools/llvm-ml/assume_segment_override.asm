; RUN: llvm-ml -m32 -filetype=obj %s /Fo %t.obj
; RUN: llvm-objdump -d --section=_T1 --triple=i386-unknown-code16 %t.obj | FileCheck %s --check-prefix=T1
; RUN: llvm-objdump -d --section=_T2 --triple=i386-unknown-code16 %t.obj | FileCheck %s --check-prefix=T2
; RUN: llvm-objdump -d --section=_T3 --triple=i386-unknown-code16 %t.obj | FileCheck %s --check-prefix=T3
; RUN: llvm-objdump -d --section=_T4 --triple=i386-unknown-code16 %t.obj | FileCheck %s --check-prefix=T4
; RUN: llvm-objdump -d --section=_T32 %t.obj | FileCheck %s --check-prefix=T32

.686p
MY_ABS EQU 7C00h

; Case 1: .MODEL FLAT followed by ASSUME nothing + USE16 CODE segment
; (ReactOS .code16 pattern). CS is assumed to _T1, DS/ES/SS are NOTHING.
.MODEL FLAT
ASSUME nothing
_T1 SEGMENT USE16 PUBLIC 'CODE'
var1 db 1
var1_w dw 2
var1_d dd 3
gdt1 df 0
PUBLIC c1_start
c1_start:
  mov byte ptr [var1], al
  mov al, [var1]
  mov ax, var1_w
  mov byte ptr [fwd1], al
  mov al, [bx + var1]
  mov al, [si + fwd1]
  mov al, [bp + var1]
  lgdt fword ptr [gdt1]
  mov al, ds:[var1]
  mov al, es:[var1]
  mov al, ss:[var1]
  mov al, cs:[var1]
  mov byte ptr [bp-4], al
  mov al, [bx]
  mov al, [1234h]
  mov al, [MY_ABS]
  mov al, [bx + (c1_end - c1_start)]
  lea si, [var1]
  lea si, [fwd1]
  lea si, [bx + var1]
  call word ptr [var1_w]
  call dword ptr [var1_d]
  je c1_end
  call c1_end
  jmp c1_end
c1_end:
fwd1 db 4

; T1-LABEL: <c1_start>:
; T1-NEXT:  2e a2 00 00        movb %al, %cs:0x0
; T1-NEXT:  2e a0 00 00        movb %cs:0x0, %al
; T1-NEXT:  2e a1 00 00        movw %cs:0x0, %ax
; T1-NEXT:  2e a2 00 00        movb %al, %cs:0x0
; T1-NEXT:  2e 8a 87 00 00     movb %cs:(%bx), %al
; T1-NEXT:  2e 8a 84 00 00     movb %cs:(%si), %al
; T1-NEXT:  2e 8a 86 00 00     movb %cs:(%bp), %al
; T1-NEXT:  2e 0f 01 16 00 00  lgdtw %cs:0x0
; T1-NEXT:  a0 00 00           movb 0x0, %al
; T1-NEXT:  26 a0 00 00        movb %es:0x0, %al
; T1-NEXT:  36 a0 00 00        movb %ss:0x0, %al
; T1-NEXT:  2e a0 00 00        movb %cs:0x0, %al
; T1-NEXT:  88 46 fc           movb %al, -0x4(%bp)
; T1-NEXT:  8a 07              movb (%bx), %al
; T1-NEXT:  a0 34 12           movb 0x1234, %al
; T1-NEXT:  a0 00 7c           movb 0x7c00, %al
; T1-NEXT:  8a {{.*}}          movb {{.*}}(%bx), %al
; T1-NEXT:  8d 36 00 00        leaw 0x0, %si
; T1-NEXT:  8d 36 00 00        leaw 0x0, %si
; T1-NEXT:  8d b7 00 00        leaw (%bx), %si
; T1-NEXT:  2e ff 16 00 00     callw *%cs:0x0
; T1-NEXT:  2e ff 1e 00 00     lcallw *%cs:0x0
; T1-NEXT:  74 {{.*}}          je
; T1-NEXT:  e8 {{.*}}          callw
; T1-NEXT:  eb {{.*}}          jmp
_T1 ENDS

; Case 2: ASSUME CS:_T2, DS:_T2 -> DS covers non-BP accesses (no 2E),
; BP accesses emit 3E (DS:) since SS is NOTHING.
_T2 SEGMENT USE16 PUBLIC 'CODE'
ASSUME CS:_T2, DS:_T2
var2 db 1
PUBLIC c2_start
c2_start:
  mov byte ptr [var2], al
  mov byte ptr [fwd2], al
  mov al, [bx + var2]
  mov al, [bp + var2]
fwd2 db 2

; T2-LABEL: <c2_start>:
; T2-NEXT:  a2 00 00           movb %al, 0x0
; T2-NEXT:  a2 00 00           movb %al, 0x0
; T2-NEXT:  8a 87 00 00        movb (%bx), %al
; T2-NEXT:  3e 8a 86 00 00     movb %ds:(%bp), %al
_T2 ENDS

; Case 3: ASSUME ES:_T3 (DS=NOTHING, CS=_T3, ES=_T3) -> ES (26:) beats CS.
ASSUME nothing
_T3 SEGMENT USE16 PUBLIC 'CODE'
ASSUME ES:_T3
var3 db 1
PUBLIC c3_start
c3_start:
  mov byte ptr [var3], al
  mov al, [bx + var3]
  mov al, [bp + var3]

; T3-LABEL: <c3_start>:
; T3-NEXT:  26 a2 00 00        movb %al, %es:0x0
; T3-NEXT:  26 8a 87 00 00     movb %es:(%bx), %al
; T3-NEXT:  26 8a 86 00 00     movb %es:(%bp), %al
_T3 ENDS

; Case 4: ASSUME SS:_T4 (DS=NOTHING, CS=_T4, SS=_T4) -> SS (36:) for non-BP,
; no prefix for BP.
ASSUME nothing
_T4 SEGMENT USE16 PUBLIC 'CODE'
ASSUME SS:_T4
var4 db 1
PUBLIC c4_start
c4_start:
  mov byte ptr [var4], al
  mov al, [bx + var4]
  mov al, [bp + var4]

; T4-LABEL: <c4_start>:
; T4-NEXT:  36 a2 00 00        movb %al, %ss:0x0
; T4-NEXT:  36 8a 87 00 00     movb %ss:(%bx), %al
; T4-NEXT:  8a 86 00 00        movb (%bp), %al
_T4 ENDS

; Case 5: USE32 CODE segment under ASSUME nothing also emits CS (2E:).
ASSUME nothing
_T32 SEGMENT USE32 PUBLIC 'CODE'
var32 db 1
PUBLIC c32_start
c32_start:
  mov byte ptr [var32], al
  mov byte ptr [fwd32], al
fwd32 db 2

; T32-LABEL: <c32_start>:
; T32-NEXT:  2e a2 00 00 00 00  movb %al, %cs:0x0
; T32-NEXT:  2e a2 00 00 00 00  movb %al, %cs:0x0
_T32 ENDS

END
