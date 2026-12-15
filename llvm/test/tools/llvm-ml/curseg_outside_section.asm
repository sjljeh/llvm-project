; RUN: llvm-ml64 -filetype=s -output-att-asm %s /Fo - | FileCheck %s

; EQU % and % statement expansion before any section directive must not crash
; when @CurSeg is evaluated outside an active section.
X EQU %1 + 2

myseg SEGMENT 'CODE'
    mov eax, X
myseg ENDS

; Also verify after ENDS pops back to no active section.
Y EQU %X + 4

.code
test_curseg PROC
    mov eax, Y
    ret
test_curseg ENDP

; CHECK: movl $3, %eax
; CHECK: movl $7, %eax

END
