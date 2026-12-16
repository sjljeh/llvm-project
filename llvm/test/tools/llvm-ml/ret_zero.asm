; RUN: llvm-ml -m32 -filetype=obj %s /Fo %t32.obj
; RUN: llvm-objdump -d --x86-asm-syntax=intel %t32.obj | FileCheck %s --check-prefix=X86
; RUN: llvm-ml64 -filetype=obj %s /Fo %t64.obj
; RUN: llvm-objdump -d --x86-asm-syntax=intel %t64.obj | FileCheck %s --check-prefix=X64

.code
foo PROC
; X86-LABEL: <foo>:
; X86:      c3        ret
; X86-NEXT: c2 04 00  ret 0x4
; X86-NEXT: cb        retf
; X86-NEXT: ca 04 00  retf 0x4
; X64-LABEL: <foo>:
; X64:      c3        ret
; X64-NEXT: c2 04 00  ret 0x4
; X64-NEXT: cb        retf
; X64-NEXT: ca 04 00  retf 0x4
    ret 0
    ret 4
    retf 0
    retf 4
foo ENDP
END
