// RUN: split-file %s %t
// RUN: llvm-ias -o %t/ok.obj %t/ok.s
// RUN: llvm-objdump -d %t/ok.obj | FileCheck %s
// RUN: not llvm-ias -o %t/stale.obj %t/stale.s 2>&1 | FileCheck %s --check-prefix=STALE

// Verify that `alloc dst = ar.pfs, i, l, o, r` implicitly binds `in0..in(i-1)`,
// `loc0..loc(l-1)`, and `out0..out(o-1)` (including resolving `dst` itself as
// `loc0`) without requiring a prior `.regstk`, and that `.endp` clears those
// aliases so they cannot leak into subsequent procedures.

// CHECK-LABEL: <.proc_one>:
// CHECK:       alloc r35 = ar.pfs, 0x0, 0xb, 0x4, 0x0
// CHECK:       mov r36 = b0
// CHECK:       mov{{[[:space:]]+}}r43 = r32
// CHECK:       mov{{[[:space:]]+}}r44 = r34
// CHECK:       mov.i ar.pfs = r35
// CHECK:       mov{{[[:space:]]+}}b0 = r36
// CHECK:       br.ret.sptk.many b0

// CHECK-LABEL: <.proc_two>:
// CHECK:       alloc r33 = ar.pfs, 0x0, 0x3, 0x1, 0x0
// CHECK:       mov{{[[:space:]]+}}r35 = r32
// CHECK:       br.ret.sptk.many b0

// STALE: error:

//--- ok.s
    .text
    .global proc_one
    .proc proc_one
proc_one::
    alloc loc0 = ar.pfs, 3, 8, 4, 0
    mov loc1 = b0
    mov out0 = in0
    mov out1 = in2 ;;
    mov ar.pfs = loc0
    mov b0 = loc1
    br.ret.sptk.many b0 ;;
    .endp proc_one

    .global proc_two
    .proc proc_two
proc_two::
    alloc loc0 = ar.pfs, 1, 2, 1, 0
    mov out0 = in0 ;;
    mov ar.pfs = loc0
    br.ret.sptk.many b0 ;;
    .endp proc_two

//--- stale.s
    .text
    .proc first_proc
first_proc::
    alloc loc0 = ar.pfs, 2, 2, 0, 0 ;;
    br.ret.sptk.many b0 ;;
    .endp first_proc

    .proc second_proc
second_proc::
    sub r8 = r9, loc0 ;;
    br.ret.sptk.many b0 ;;
    .endp second_proc
