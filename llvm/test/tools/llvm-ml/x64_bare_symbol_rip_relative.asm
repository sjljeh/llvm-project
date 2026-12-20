; RUN: llvm-ml -m64 /c /Fo %t.obj %s
; RUN: llvm-readobj --relocations %t.obj | FileCheck %s

EXTERN ext_abs:ABS
EXTERN ext_fn:PROC

.code
test_rip PROC
    mulsd xmm0, fwd_const
    mov rax, fwd_qword
    lea rcx, fwd_const
    mov edx, ext_abs
    call ext_fn
    ret
test_rip ENDP

.const
ALIGN 8
fwd_const DQ 3ff0000000000000r
fwd_qword DQ 123456789abcdef0h
END

; CHECK: Relocations [
; CHECK-NOT: IMAGE_REL_AMD64_ADDR32 .rdata
; CHECK:   IMAGE_REL_AMD64_REL32 .rdata
; CHECK:   IMAGE_REL_AMD64_REL32 .rdata
; CHECK:   IMAGE_REL_AMD64_REL32 .rdata
; CHECK:   IMAGE_REL_AMD64_ADDR32 ext_abs
; CHECK:   IMAGE_REL_AMD64_REL32 ext_fn
; CHECK: ]
