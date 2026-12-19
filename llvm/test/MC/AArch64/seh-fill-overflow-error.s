// RUN: not llvm-mc -triple=aarch64-pc-windows-msvc -filetype=obj %s -o %t.obj 2>&1 | FileCheck %s

// MCWin64EH::emitScaledWordWithFlags must diagnose an error
// when a non-exact .fill exceeds the 18-bit scaled FunctionLength limit
// (> 1 MiB on ARM64), instead of silently OR-ing overflow bits into the
// .xdata header Version/X/E/F fields.

// CHECK: error:

.text
.seh_proc big
    stp x29, x30, [sp, #-16]!
    .seh_save_fplr_x 16
    .seh_endprologue
    .fill (L2 - L1), 4, 0xd503201f
    .seh_startepilogue
    ldp x29, x30, [sp], #16
    .seh_save_fplr_x 16
    .seh_endepilogue
    ret
.seh_endproc
L1: .space 0x40001
L2:
