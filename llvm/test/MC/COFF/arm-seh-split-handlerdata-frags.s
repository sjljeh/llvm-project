@ RUN: llvm-mc -triple=thumbv7-pc-windows-msvc -filetype=obj %s -o %t.obj
@ RUN: llvm-readobj --hex-dump=.xdata %t.obj | FileCheck %s

@ Verify that non-FT_Data fragments (.zero, .p2align, .uleb128) inside
@ .seh_handlerdata are preserved when replicated across >512KB ARMNT segments.
        .syntax unified
        .thumb
        .text
        .p2align 2
        .globl func_arm_hd_frags
        .thumb_func
func_arm_hd_frags:
        .seh_proc func_arm_hd_frags
        push.w {r4, lr}
        .seh_save_regs_w {r4, lr}
        .seh_endprologue
.L1:
        .space 530000, 0
.L2:
        .seh_startepilogue
        pop.w {r4, pc}
        .seh_save_regs_w {r4, lr}
        .seh_endepilogue
        .seh_handler __C_specific_handler, %except
        .seh_handlerdata
        .long 0xAAAAAAAA
        .zero 16
        .uleb128 .L2 - .L1
        .p2align 2
        .long 0xBBBBBBBB
        .seh_endproc

@ 530000 = 0x81650 => uleb128 is d0 ac 20, aligned to 4 bytes => d0ac2000.
@ CHECK:      aaaaaaaa
@ CHECK-NEXT: 00000000 00000000 00000000 00000000
@ CHECK-NEXT: d0ac2000 bbbbbbbb
@ CHECK:      aaaaaaaa
@ CHECK-NEXT: 00000000 00000000 00000000 00000000
@ CHECK-NEXT: d0ac2000 bbbbbbbb
