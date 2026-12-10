// RUN: not llvm-mc -triple=ia64-unknown-linux-gnu -filetype=null %s 2>&1 | FileCheck %s

// Verify explicit-mode architectural dependency violation (DV) diagnostics.
    .explicit
    .text
    .align 16
dv_test:
{ .mii
    // cmp p1 == p2 is always an architectural fault (even p0, p0).
    cmp.eq p0, p0 = r8, r9
    nop.i 0
    nop.i 0 ;;
}
{ .mmi
    // RAW violation on r14 without stop bit.
    add r14 = r8, r9
    add r15 = r14, r10
    nop.i 0 ;;
}
{ .mfb
    // FP compare -> branch requires stop bit (IMPLIEDF).
    nop.m 0
    fcmp.eq.s0 p6, p7 = f8, f9
    (p6) br.cond.sptk.few dv_test ;;
}

// CHECK: error: compare target predicates p0 and p0 must be distinct
// CHECK: warning: RAW dependency violation on r14
// CHECK: warning: RAW dependency violation on p6 (FP compare/class/frcpa to branch requires ';;')
