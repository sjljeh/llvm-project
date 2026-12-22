; RUN: llvm-armasm -nologo %s %t.obj
; RUN: llvm-objdump -s -j .text %t.obj | FileCheck %s
; RUN: not llvm-armasm -nologo %S/Inputs/win-trap-arm-only-err.asm %t.err.obj 2>&1 | FileCheck %s --check-prefix=ERR-ARM
; RUN: not llvm-armasm -nologo %S/Inputs/win-trap-operand-err.asm %t.err2.obj 2>&1 | FileCheck %s --check-prefix=ERR-OP

    AREA |.text|, CODE, READONLY
    THUMB
lbl_t0 __debugbreak
lbl_t1 __DEBUGSERVICE
lbl_t2 __assertfail
lbl_t3 __fastfail
lbl_t4 __rdpmccntr64
lbl_t5 __brkdiv0
    DCD ?lbl_t0, ?lbl_t1, ?lbl_t2, ?lbl_t3, ?lbl_t4, ?lbl_t5

    ALIGN 4
    ARM
lbl_a0 __debugbreak
lbl_a1 __debugservice
lbl_a2 __assertfail
    DCD ?lbl_a0, ?lbl_a1, ?lbl_a2
    END

; Thumb: DEFE DEFD DEFC DEFB DEFA DEF9, each size 2
; ARM:   E7F000F1 E7F000F2 E7F000F3, each size 4
; CHECK: Contents of section .text:
; CHECK-NEXT: 0000 fedefdde fcdefbde fadef9de 02000000
; CHECK-NEXT: 0010 02000000 02000000 02000000 02000000
; CHECK-NEXT: 0020 02000000 f100f0e7 f200f0e7 f300f0e7
; CHECK-NEXT: 0030 04000000 04000000 04000000

; ERR-ARM: error A2502: __fastfail is only supported in Thumb mode
; ERR-OP: error A2075: unexpected operand for __debugbreak
