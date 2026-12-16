; RUN: llvm-ml64 -filetype=obj %s /Fo %t64.obj
; RUN: llvm-objdump -d -r --x86-asm-syntax=intel %t64.obj | FileCheck %s --check-prefix=X64
; RUN: llvm-ml -m32 -filetype=obj %s /Fo %t32.obj
; RUN: llvm-objdump -d -r --x86-asm-syntax=intel %t32.obj | FileCheck %s --check-prefix=X86

EXTERN __ImageBase:BYTE

.data
sym DQ 0

.code
foo PROC
; X64-LABEL: <foo>:
; X64:      48 8d 05 00 00 00 00  lea rax, [rip]
; X64-NEXT: IMAGE_REL_AMD64_REL32 __ImageBase
; X64:      48 8d 0d 00 00 00 00  lea rcx, [rip]
; X64-NEXT: IMAGE_REL_AMD64_REL32 sym
; X64:      48 8d 15 08 00 00 00  lea rdx, [rip + 0x8]
; X64-NEXT: IMAGE_REL_AMD64_REL32 sym
; X86-LABEL: <foo>:
; X86:      8d 05 00 00 00 00  lea eax, [0x0]
; X86-NEXT: IMAGE_REL_I386_DIR32 __ImageBase
; X86:      8d 0d 00 00 00 00  lea ecx, [0x0]
; X86-NEXT: IMAGE_REL_I386_DIR32 sym
; X86:      8d 15 08 00 00 00  lea edx, [0x8]
; X86-NEXT: IMAGE_REL_I386_DIR32 sym
IFDEF RAX
    lea rax, OFFSET __ImageBase
    lea rcx, OFFSET sym
    lea rdx, OFFSET sym + 8
ELSE
    lea eax, OFFSET __ImageBase
    lea ecx, OFFSET sym
    lea edx, OFFSET sym + 8
ENDIF
    ret
foo ENDP
END
