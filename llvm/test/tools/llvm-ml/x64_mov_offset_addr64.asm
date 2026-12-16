; RUN: llvm-ml64 -filetype=obj %s /Fo %t.obj
; RUN: llvm-objdump -d -r --x86-asm-syntax=intel %t.obj | FileCheck %s

.data
sym DQ 1234h

.code
foo PROC
; CHECK-LABEL: <foo>:
; CHECK:      48 b8 00 00 00 00 00 00 00 00  movabs rax, 0x0
; CHECK-NEXT: IMAGE_REL_AMD64_ADDR64 sym
    mov rax, OFFSET sym
; CHECK:      49 b8 00 00 00 00 00 00 00 00  movabs r8, 0x0
; CHECK-NEXT: IMAGE_REL_AMD64_ADDR64 sym
    mov r8, OFFSET sym
; CHECK:      49 b9 08 00 00 00 00 00 00 00  movabs r9, 0x8
; CHECK-NEXT: IMAGE_REL_AMD64_ADDR64 sym
    mov r9, OFFSET sym + 8
; CHECK:      b8 00 00 00 00                 mov eax, 0x0
; CHECK-NEXT: IMAGE_REL_AMD64_ADDR32 sym
    mov eax, OFFSET sym
    ret
foo ENDP
END
