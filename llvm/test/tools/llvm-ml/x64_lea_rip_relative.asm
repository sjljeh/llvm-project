; RUN: llvm-ml64 -filetype=obj %s /Fo %t.obj
; RUN: llvm-objdump -d -r --x86-asm-syntax=intel %t.obj | FileCheck %s

EXTERN ext_fn:PROC
EXTERN ext_abs:ABS

.data
dat DQ 0

.code
lbl:
    nop

foo PROC
; CHECK-LABEL: <foo>:
; CHECK:      48 8d 05 f8 ff ff ff  lea rax, [rip - 0x8]
    lea rax, lbl
; CHECK:      48 8d 0d f1 ff ff ff  lea rcx, [rip - 0xf]
    lea rcx, [lbl]
; CHECK:      48 8d 15 00 00 00 00  lea rdx, [rip]
; CHECK-NEXT: IMAGE_REL_AMD64_REL32 foo
    lea rdx, foo
; CHECK:      4c 8d 05 00 00 00 00  lea r8, [rip]
; CHECK-NEXT: IMAGE_REL_AMD64_REL32 ext_fn
    lea r8, ext_fn
; CHECK:      4c 8d 0d 00 00 00 00  lea r9, [rip]
; CHECK-NEXT: IMAGE_REL_AMD64_REL32 dat
    lea r9, dat
; CHECK:      4c 8d 15 {{.*}}       lea r10, [rip - 0x27]
    lea r10, [lbl + 4]
; CHECK:      4c 8d 1c 25 34 12 00 00  lea r11, [0x1234]
    lea r11, [1234h]
; CHECK:      65 48 8b 04 25 30 00 00 00  mov rax, qword ptr gs:[0x30]
    mov rax, qword ptr gs:[30h]
; CHECK:      65 48 8b 05 00 00 00 00  mov rax, qword ptr gs:[rip]
; CHECK-NEXT: IMAGE_REL_AMD64_REL32 dat
    mov rax, gs:[dat]
; CHECK:      48 8b 04 cd 00 00 00 00  mov rax, qword ptr [8*rcx]
; CHECK-NEXT: IMAGE_REL_AMD64_ADDR32 dat
    mov rax, dat[rcx*8]
; CHECK:      48 8d 81 00 00 00 00  lea rax, [rcx]
; CHECK-NEXT: IMAGE_REL_AMD64_ADDR32 ext_abs
    lea rax, [rcx + ext_abs]
; CHECK:      jmp 0x0 <lbl>
    jmp lbl
; CHECK:      e8 00 00 00 00  call
; CHECK-NEXT: IMAGE_REL_AMD64_REL32 ext_fn
    call ext_fn
    ret
foo ENDP
END
