; RUN: llvm-ml64 -filetype=obj %s /Fo %t.obj
; RUN: llvm-objdump -d -r --x86-asm-syntax=intel %t.obj | FileCheck %s

.code
tbl DD 0

foo PROC
; CHECK-LABEL: <foo>:
; CHECK:      47 8b 8c 82 00 00 00 00  mov r9d, dword ptr [r10 + 4*r8]
; CHECK-NEXT: IMAGE_REL_AMD64_ADDR32NB tbl
    mov r9d, [(IMAGEREL tbl) + r10 + r8*4]
; CHECK:      b8 00 00 00 00           mov eax, 0x0
; CHECK-NEXT: IMAGE_REL_AMD64_ADDR32NB tbl
    mov eax, (IMAGEREL tbl)
; CHECK:      b9 04 00 00 00           mov ecx, 0x4
; CHECK-NEXT: IMAGE_REL_AMD64_ADDR32NB tbl
    mov ecx, (IMAGEREL tbl) + 4
    ret
foo ENDP
END
