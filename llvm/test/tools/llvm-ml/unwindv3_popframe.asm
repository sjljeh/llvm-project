; RUN: rm -rf %t && split-file %s %t
; RUN: llvm-ml64 /unwindv3 %t/ok.asm /Fo %t/ok.obj
; RUN: llvm-readobj --unwind %t/ok.obj | FileCheck %s --check-prefix=OK
; RUN: not llvm-ml64 /unwindv3 %t/outside.asm /Fo %t/outside.obj 2>&1 | FileCheck %s --check-prefix=OUTSIDE
; RUN: not llvm-ml64 %t/v1.asm /Fo %t/v1.obj 2>&1 | FileCheck %s --check-prefix=V1ERR

;--- ok.asm
.code

pf_nocode PROC FRAME
    .pushframe
    push rbx
    .pushreg rbx
    .endprolog
    .beginepilog
    pop rbx
    .popreg rbx
    .popframe
    .endepilog
    iretq
pf_nocode ENDP

pf_code PROC FRAME
    .pushframe code
    push rbx
    .pushreg rbx
    .endprolog
    .beginepilog
    pop rbx
    .popreg rbx
    add rsp, 8
    .popframe code
    .endepilog
    iretq
pf_code ENDP

pf_verw_swapgs PROC FRAME
    .pushframe
    push rbx
    .pushreg rbx
    .endprolog
    .beginepilog
    pop rbx
    .popreg rbx
    verw word ptr [rsp]
    swapgs
    .popframe
    .endepilog
    iretq
pf_verw_swapgs ENDP

END

; OK-LABEL: StartAddress: pf_nocode
; OK:       Version: 3
; OK:       PayloadWords: 7
; OK:       NumberOfOps: 2
; OK:       NumberOfEpilogs: 1
; OK:       Prolog [2 ops]:
; OK-NEXT:    [0] IP +0x0001: PUSH Reg=RBX
; OK-NEXT:    [1] IP +0x0000: PUSH_CANONICAL_FRAME Type=0
; OK:       Epilog [0] {
; OK:         NumberOfOps: 2
; OK:         FirstOp: 0x0
; OK:         IpOffsetOfLastInstruction: 0x1
; OK-NEXT:    [0] IP +0x0001: PUSH Reg=RBX
; OK-NEXT:    [1] IP +0x0001: PUSH_CANONICAL_FRAME Type=0

; OK-LABEL: StartAddress: pf_code
; OK:       Version: 3
; OK:       PayloadWords: 7
; OK:       NumberOfOps: 2
; OK:       NumberOfEpilogs: 1
; OK:       Prolog [2 ops]:
; OK-NEXT:    [0] IP +0x0001: PUSH Reg=RBX
; OK-NEXT:    [1] IP +0x0000: PUSH_CANONICAL_FRAME Type=1
; OK:       Epilog [0] {
; OK:         NumberOfOps: 2
; OK:         FirstOp: 0x0
; OK:         IpOffsetOfLastInstruction: 0x5
; OK-NEXT:    [0] IP +0x0001: PUSH Reg=RBX
; OK-NEXT:    [1] IP +0x0005: PUSH_CANONICAL_FRAME Type=1

; OK-LABEL: StartAddress: pf_verw_swapgs
; OK:       Version: 3
; OK:       Epilog [0] {
; OK:         IpOffsetOfLastInstruction: 0x8
; OK-NEXT:    [0] IP +0x0001: PUSH Reg=RBX
; OK-NEXT:    [1] IP +0x0008: PUSH_CANONICAL_FRAME Type=0

;--- outside.asm
.code
bad_outside PROC FRAME
    .pushframe
    .endprolog
    .popframe
    iretq
bad_outside ENDP
END
; OUTSIDE: error: epilog directive must be used inside an epilog

;--- v1.asm
.code
bad_v1 PROC FRAME
    .pushframe
    .endprolog
    .beginepilog
    .popframe
    .endepilog
    iretq
bad_v1 ENDP
END
; V1ERR: error: .seh_pushframe inside epilog requires unwind v3
