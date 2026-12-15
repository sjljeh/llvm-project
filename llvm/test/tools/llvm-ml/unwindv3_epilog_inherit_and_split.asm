; RUN: llvm-ml64 /unwindv3 %s /Fo %t.obj
; RUN: llvm-readobj --unwind %t.obj | FileCheck %s

.code

; SAVE_XMM128 uses 16-byte scaling up to 1048560 (0xFFFF0) and only
; switches to SAVE_XMM128_FAR at 1048576 (0x100000).
savexmm_bounds PROC FRAME
    sub rsp, 1048576
    .allocstack 1048576
    .savexmm128 xmm6, 524272
    .savexmm128 xmm7, 524288
    .savexmm128 xmm8, 1048560
    .savexmm128 xmm9, 1048576
    .endprolog
    add rsp, 1048576
    ret
savexmm_bounds ENDP

; CHECK-LABEL: StartAddress: savexmm_bounds
; CHECK:       Version: 3
; CHECK:       Prolog [5 ops]:
; CHECK-NEXT:    [0] IP +0x0007: SAVE_XMM128_FAR Reg=XMM9, Disp=0x100000
; CHECK-NEXT:    [1] IP +0x0007: SAVE_XMM128 Reg=XMM8, Disp=0xFFFF0
; CHECK-NEXT:    [2] IP +0x0007: SAVE_XMM128 Reg=XMM7, Disp=0x80000
; CHECK-NEXT:    [3] IP +0x0007: SAVE_XMM128 Reg=XMM6, Disp=0x7FFF0
; CHECK-NEXT:    [4] IP +0x0007: ALLOC_HUGE Size=0x100000

END
