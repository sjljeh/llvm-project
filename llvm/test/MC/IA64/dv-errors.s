// RUN: not llvm-mc -triple=ia64-unknown-linux-gnu -filetype=null %s 2>&1 | FileCheck %s
// RUN: not llvm-mc -triple=ia64-unknown-linux-gnu -mcpu=itanium -filetype=null %s 2>&1 | FileCheck %s --check-prefixes=CHECK,MERCED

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
{ .mmi
    // ALAT: ld.a -> ld.c on same register requires stop bit.
    ld8.a r20 = [r8]
    ld8.c.clr r20 = [r8]
    nop.i 0 ;;
}
{ .mmi
    // ALAT: ld.a -> st requires stop bit.
    ld8.a r21 = [r8]
    st8 [r9] = r10
    nop.i 0 ;;
}
{ .mmi
    // ALAT: st -> chk.a requires stop bit.
    st8 [r9] = r10
    chk.a.clr r21, dv_test
    nop.i 0 ;;
}
{ .mmi
    // ALAT: invala -> ld.c requires stop bit.
    invala
    ld8.c.nc r22 = [r8]
    nop.i 0 ;;
}
{ .mmi
    // ALAT: chk.a.nc -> ld.a on same register is an ALAT WAR DV.
    chk.a.nc r24, dv_test
    ld8.a r24 = [r8]
    nop.i 0 ;;
}
{ .mmi
    // ALAT: chk.a.nc -> chk.a.clr on same register is an ALAT WAR DV.
    chk.a.nc r25, dv_test
    chk.a.clr r25, dv_test
    nop.i 0 ;;
}
{ .mmi
    // ALAT: chk.a -> st is legal on Itanium 2+, DV on Itanium 1 (Merced).
    chk.a.nc r23, dv_test
    st8 [r9] = r10
    nop.i 0 ;;
}

// CHECK: error: compare target predicates p0 and p0 must be distinct
// CHECK: warning: RAW dependency violation on r14
// CHECK: warning: RAW dependency violation on p6 (FP compare/class/frcpa to branch requires ';;')
// CHECK: warning: ALAT RAW dependency violation (advanced load to check requires ';;')
// CHECK: warning: ALAT dependency violation (advanced load before store requires ';;')
// CHECK: warning: ALAT RAW dependency violation (store before ALAT check requires ';;')
// CHECK: warning: ALAT dependency violation with invala (requires ';;')
// CHECK: warning: ALAT entry dependency violation on same register (requires ';;')
// CHECK: warning: ALAT entry dependency violation on same register (requires ';;')
// MERCED: warning: ALAT dependency violation (Itanium 1 forbids ALAT check and store in same group)
