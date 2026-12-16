; RUN: split-file %s %t
; RUN: llvm-ml64 -filetype=obj %t/v2.asm /Fo %t/v2.obj
; RUN: llvm-readobj --unwind %t/v2.obj | FileCheck %s --check-prefix=UNWIND
; RUN: not llvm-ml64 -filetype=s %t/endepilog_no_v3.asm /Fo /dev/null 2>&1 | FileCheck %s --check-prefix=ERR

;--- v2.asm
.code
f1 PROC FRAME
    push rsi
    .pushreg rsi
    push rdi
    .pushreg rdi
    .endprolog
    mov rax, rcx
    .beginepilog
    pop rdi
    pop rsi
    ret
f1 ENDP

f2 PROC FRAME
    push rbx
    .pushreg rbx
    sub rsp, 20h
    .allocstack 20h
    .endprolog
    test rcx, rcx
    jz done
    mov rax, 1
    .beginepilog
    add rsp, 20h
    pop rbx
    ret
done:
    xor eax, eax
    .beginepilog
    add rsp, 20h
    pop rbx
    ret
f2 ENDP
END

; UNWIND: StartAddress: f1 (0x0)
; UNWIND: EndAddress: f1 +0x8 (0x4)
; UNWIND: Version: 2
; UNWIND: PrologSize: 2
; UNWIND: UnwindCodeCount: 4
; UNWIND: 0x03: EPILOG atend=yes, length=0x3
; UNWIND: 0x00: EPILOG padding
; UNWIND: 0x02: PUSH_NONVOL reg=RDI
; UNWIND: 0x01: PUSH_NONVOL reg=RSI

; UNWIND: StartAddress: f2 (0xC)
; UNWIND: EndAddress: f2 +0x1F (0x10)
; UNWIND: Version: 2
; UNWIND: PrologSize: 5
; UNWIND: UnwindCodeCount: 4
; UNWIND: 0x06: EPILOG atend=yes, length=0x6
; UNWIND: 0x0E: EPILOG offset=0xE
; UNWIND: 0x05: ALLOC_SMALL size=32
; UNWIND: 0x01: PUSH_NONVOL reg=RBX

;--- endepilog_no_v3.asm
.code
f3 PROC FRAME
    push rbx
    .pushreg rbx
    .endprolog
    .beginepilog
    pop rbx
; ERR: error: directive '.endepilog' requires /unwindv3
    .endepilog
    ret
f3 ENDP
END
