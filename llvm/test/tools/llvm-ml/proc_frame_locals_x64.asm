; RUN: llvm-ml64 /Fo %t.obj %s
; RUN: llvm-objdump -d --x86-asm-syntax=intel %t.obj | FileCheck %s --check-prefix=CHECK-DIS
; RUN: llvm-readobj --unwind %t.obj | FileCheck %s --check-prefix=CHECK-UNWIND

; On x64, PROC FRAME suppresses automatic x86-32-style prologue/epilogue
; generation so the user's manual prologue, epilogue, and SEH unwind directives
; match 1:1. Plain non-FRAME PROC retains automatic prologue/epilogue matching
; ml64.exe.

.code
f_frame_loc PROC FRAME
    LOCAL x:QWORD
    push rbp
    .pushreg rbp
    mov rbp, rsp
    .setframe rbp, 0
    sub rsp, 32
    .allocstack 32
    .endprolog
    mov x, rcx
    mov rax, x
    add rsp, 32
    pop rbp
    ret
f_frame_loc ENDP

f_plain_loc PROC
    LOCAL x:QWORD
    mov x, rcx
    mov rax, x
    ret
f_plain_loc ENDP
END

; CHECK-DIS-LABEL: <f_frame_loc>:
; CHECK-DIS-NEXT:  push rbp
; CHECK-DIS-NEXT:  mov rbp, rsp
; CHECK-DIS-NEXT:  sub rsp, 0x20
; CHECK-DIS-NEXT:  mov qword ptr [rbp - 0x8], rcx
; CHECK-DIS-NEXT:  mov rax, qword ptr [rbp - 0x8]
; CHECK-DIS-NEXT:  add rsp, 0x20
; CHECK-DIS-NEXT:  pop rbp
; CHECK-DIS-NEXT:  ret

; CHECK-DIS-LABEL: <f_plain_loc>:
; CHECK-DIS-NEXT:  push rbp
; CHECK-DIS-NEXT:  mov rbp, rsp
; CHECK-DIS-NEXT:  sub rsp, 0x8
; CHECK-DIS-NEXT:  mov qword ptr [rbp - 0x8], rcx
; CHECK-DIS-NEXT:  mov rax, qword ptr [rbp - 0x8]
; CHECK-DIS-NEXT:  leave
; CHECK-DIS-NEXT:  ret

; CHECK-UNWIND: StartAddress: f_frame_loc
; CHECK-UNWIND: PrologSize: 8
; CHECK-UNWIND: FrameRegister: RBP
; CHECK-UNWIND: UnwindCodeCount: 3
; CHECK-UNWIND: 0x08: ALLOC_SMALL size=32
; CHECK-UNWIND: 0x04: SET_FPREG reg=RBP, offset=0x0
; CHECK-UNWIND: 0x01: PUSH_NONVOL reg=RBP
