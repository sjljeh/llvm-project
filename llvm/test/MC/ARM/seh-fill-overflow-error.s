// RUN: not llvm-mc -triple=thumbv7-pc-windows-msvc -filetype=obj %s -o %t.obj 2>&1 | FileCheck %s

// MCWin64EH::emitScaledWordWithFlags must diagnose an error
// when a non-exact .fill exceeds the 18-bit scaled FunctionLength limit
// (> 512 KiB on ARM32), instead of silently OR-ing overflow bits into the
// .xdata header Version/X/E/F fields.

// CHECK: error:

.syntax unified
.thumb
.text
.seh_proc big
    push.w {r11, lr}
    .seh_save_regs_w {r11, lr}
    .seh_endprologue
    .fill (L2 - L1), 2, 0xbf00
    .seh_startepilogue
    pop.w {r11, pc}
    .seh_save_regs_w {r11, lr}
    .seh_endepilogue
.seh_endproc
L1: .space 0x40001
L2:
