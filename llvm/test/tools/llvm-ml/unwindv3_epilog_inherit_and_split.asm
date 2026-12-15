; RUN: llvm-ml64 /unwindv3 %s /Fo %t.obj
; RUN: llvm-readobj --unwind %t.obj | FileCheck %s

.code

; Two epilogs with identical unwind ops but different
; IpOffsetOfLastInstruction must NOT inherit from each other.
diff_lastinst PROC FRAME
    push rbx
    .pushreg rbx
    .endprolog
    test ecx, ecx
    jz short_ep
    .beginepilog
    pop rbx
    .popreg rbx
    verw word ptr [rsp]
    swapgs
    .endepilog
    ret
short_ep:
    .beginepilog
    pop rbx
    .popreg rbx
    .endepilog
    ret
diff_lastinst ENDP

; CHECK-LABEL: StartAddress: diff_lastinst (0x0)
; CHECK:       Version: 3
; CHECK:       NumberOfEpilogs: 2
; CHECK:       Epilog [0] {
; CHECK:         Flags [ (0x0)
; CHECK:         NumberOfOps: 1
; CHECK:         IpOffsetOfLastInstruction: 0x1
; CHECK:       Epilog [1] {
; CHECK:         Flags [ (0x0)
; CHECK:         NumberOfOps: 1
; CHECK:         IpOffsetOfLastInstruction: 0x8

; Epilog with EPILOG_INFO_LARGE (>255B) followed by normal epilog must
; NOT inherit (and must not assert on NeedsLarge mismatch).
large_mismatch PROC FRAME
    push rbx
    .pushreg rbx
    .endprolog
    test ecx, ecx
    jz large_ep
    .beginepilog
    pop rbx
    .popreg rbx
    .endepilog
    ret
large_ep:
    .beginepilog
    pop rbx
    .popreg rbx
    db 260 dup (90h)
    .endepilog
    ret
large_mismatch ENDP

; CHECK-LABEL: StartAddress: large_mismatch
; CHECK:       Version: 3
; CHECK:       NumberOfEpilogs: 2
; CHECK:       Epilog [0] {
; CHECK:         Flags [ (0x2)
; CHECK:           Large (0x2)
; CHECK:         ]
; CHECK:         NumberOfOps: 1
; CHECK:         IpOffsetOfLastInstruction: 0x105
; CHECK:       Epilog [1] {
; CHECK:         Flags [ (0x0)
; CHECK:         NumberOfOps: 1
; CHECK:         IpOffsetOfLastInstruction: 0x1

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
