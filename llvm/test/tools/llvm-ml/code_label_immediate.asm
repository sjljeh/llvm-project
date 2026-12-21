; RUN: split-file %s %t.dir
; RUN: llvm-ml -m32 -filetype=obj %t.dir/m32.asm /Fo %t.32.obj
; RUN: llvm-objdump -d --section=_T16 --triple=i386-unknown-code16 %t.32.obj | FileCheck %s --check-prefix=CHECK16
; RUN: llvm-objdump -d --section=.text %t.32.obj | FileCheck %s --check-prefix=CHECK32
; RUN: llvm-ml -m64 -filetype=obj %t.dir/m64.asm /Fo %t.64.obj
; RUN: llvm-objdump -d -r %t.64.obj | FileCheck %s --check-prefix=CHECK64

;--- m32.asm
.686p
.MODEL FLAT
EXTERN ext_proc:PROC
EXTERN ext_near:NEAR
EXTERN ext_dw:DWORD

.data
var_w dw 1
var_d dd 2
lbl_near LABEL NEAR
lbl_byte LABEL BYTE

.code
myproc PROC
  ret
myproc ENDP

back_lbl:
  db "hello", 0
back_dbl::
  db "world", 0

PUBLIC test32
test32:
  mov eax, back_lbl
  mov eax, back_dbl
  mov eax, fwd_lbl
  mov eax, fwd_dbl
  mov eax, back_lbl + 4
  mov eax, dword ptr back_lbl
  mov al, byte ptr [back_lbl]
  mov eax, [ebx + back_lbl]
  push back_lbl
  push fwd_lbl
  push var_d
  push ext_dw
  mov dword ptr [ebx], back_lbl
  mov dword ptr [ebx], fwd_lbl
  cmp eax, back_lbl
  add eax, fwd_lbl
  mov eax, myproc
  push myproc
  mov eax, ext_proc
  push ext_proc
  mov eax, ext_near
  mov eax, lbl_near
  mov al, lbl_byte
  mov ax, var_w
  mov eax, var_d
  lea eax, back_lbl
  lea eax, fwd_lbl
  call back_lbl
  jmp fwd_lbl
fwd_lbl:
  db "fwd", 0
fwd_dbl::
  db "fwd2", 0

; CHECK32-LABEL: <test32>:
; CHECK32-NEXT:  b8 {{.*}}           movl $0x{{.*}}, %eax
; CHECK32-NEXT:  b8 {{.*}}           movl $0x{{.*}}, %eax
; CHECK32-NEXT:  b8 {{.*}}           movl $0x{{.*}}, %eax
; CHECK32-NEXT:  b8 {{.*}}           movl $0x{{.*}}, %eax
; CHECK32-NEXT:  b8 {{.*}}           movl $0x{{.*}}, %eax
; CHECK32-NEXT:  a1 {{.*}}           movl 0x{{.*}}, %eax
; CHECK32-NEXT:  a0 {{.*}}           movb 0x{{.*}}, %al
; CHECK32-NEXT:  8b 83 {{.*}}        movl {{.*}}(%ebx), %eax
; CHECK32-NEXT:  68 {{.*}}           pushl $0x
; CHECK32-NEXT:  68 {{.*}}           pushl $0x
; CHECK32-NEXT:  ff 35 {{.*}}        pushl 0x
; CHECK32-NEXT:  ff 35 {{.*}}        pushl 0x
; CHECK32-NEXT:  c7 03 {{.*}}        movl $0x{{.*}}, (%ebx)
; CHECK32-NEXT:  c7 03 {{.*}}        movl $0x{{.*}}, (%ebx)
; CHECK32-NEXT:  {{3d|81 f8}} {{.*}} cmpl $0x{{.*}}, %eax
; CHECK32-NEXT:  {{05|81 c0}} {{.*}} addl $0x{{.*}}, %eax
; CHECK32-NEXT:  b8 {{.*}}           movl $0x{{.*}}, %eax
; CHECK32-NEXT:  68 {{.*}}           pushl $0x
; CHECK32-NEXT:  b8 {{.*}}           movl $0x{{.*}}, %eax
; CHECK32-NEXT:  68 {{.*}}           pushl $0x
; CHECK32-NEXT:  b8 {{.*}}           movl $0x{{.*}}, %eax
; CHECK32-NEXT:  b8 {{.*}}           movl $0x{{.*}}, %eax
; CHECK32-NEXT:  a0 {{.*}}           movb 0x{{.*}}, %al
; CHECK32-NEXT:  66 a1 {{.*}}        movw 0x{{.*}}, %ax
; CHECK32-NEXT:  a1 {{.*}}           movl 0x{{.*}}, %eax
; CHECK32-NEXT:  8d 05 {{.*}}        leal 0x{{.*}}, %eax
; CHECK32-NEXT:  8d 05 {{.*}}        leal 0x{{.*}}, %eax
; CHECK32-NEXT:  e8 {{.*}}           calll
; CHECK32-NEXT:  eb {{.*}}           jmp

ASSUME nothing
_T16 SEGMENT USE16 PUBLIC 'CODE'
PUBLIC test16
test16:
  mov si, msg_fwd
  mov byte ptr [var16_fwd], al
  lea si, [msg_fwd]
msg_fwd:
  db "err", 0
var16_fwd:
  db 0

; CHECK16-LABEL: <test16>:
; CHECK16-NEXT:  be 00 00            movw $0x0, %si
; CHECK16-NEXT:  2e a2 00 00         movb %al, %cs:0x0
; CHECK16-NEXT:  8d 36 00 00         leaw 0x0, %si
_T16 ENDS

END

;--- m64.asm
EXTERN ext_proc:PROC
EXTERN ext_qw:QWORD

.data
var_q dq 1

.code
myproc PROC
  ret
myproc ENDP

back_lbl:
  db "hello", 0

PUBLIC test64
test64:
  mov rax, back_lbl
  mov eax, back_lbl
  mov rax, fwd_lbl
  mov eax, dword ptr back_lbl
  mov rax, myproc
  mov rax, ext_proc
  mov rax, var_q
  mov rax, ext_qw
  lea rax, back_lbl
  lea rax, fwd_lbl
fwd_lbl:
  db "fwd", 0

; CHECK64-LABEL: <test64>:
; CHECK64-NEXT:  48 b8 {{.*}}        movabsq $0x0, %rax
; CHECK64-NEXT:  IMAGE_REL_AMD64_ADDR64 back_lbl
; CHECK64-NEXT:  b8 {{.*}}           movl $0x0, %eax
; CHECK64-NEXT:  IMAGE_REL_AMD64_ADDR32 back_lbl
; CHECK64-NEXT:  48 b8 {{.*}}        movabsq $0x0, %rax
; CHECK64-NEXT:  IMAGE_REL_AMD64_ADDR64 fwd_lbl
; CHECK64-NEXT:  8b 05 {{.*}}        movl {{.*}}(%rip), %eax
; CHECK64-NEXT:  48 b8 {{.*}}        movabsq $0x0, %rax
; CHECK64-NEXT:  IMAGE_REL_AMD64_ADDR64 myproc
; CHECK64-NEXT:  48 b8 {{.*}}        movabsq $0x0, %rax
; CHECK64-NEXT:  IMAGE_REL_AMD64_ADDR64 ext_proc
; CHECK64-NEXT:  48 8b 05 {{.*}}     movq (%rip), %rax
; CHECK64-NEXT:  IMAGE_REL_AMD64_REL32 var_q
; CHECK64-NEXT:  48 8b 05 {{.*}}     movq (%rip), %rax
; CHECK64-NEXT:  IMAGE_REL_AMD64_REL32 ext_qw
; CHECK64-NEXT:  48 8d 05 {{.*}}     leaq {{.*}}(%rip), %rax
; CHECK64-NEXT:  48 8d 05 {{.*}}     leaq (%rip), %rax
END
