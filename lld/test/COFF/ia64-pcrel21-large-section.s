// REQUIRES: ia64
// RUN: split-file %s %t
// RUN: llvm-mc -triple=ia64-pc-windows-msvc -filetype=obj %t/pre_thunk.s -o %t/pre_thunk.obj
// RUN: lld-link /machine:ia64 /subsystem:console /entry:main /nodefaultlib /opt:noref /out:%t/pre_thunk.exe %t/pre_thunk.obj
// RUN: llvm-objdump -d --start-address=0x140002000 --stop-address=0x140002030 %t/pre_thunk.exe | FileCheck %s --check-prefix=THUNK
// RUN: llvm-mc -triple=ia64-pc-windows-msvc -filetype=obj %t/unsplit.s -o %t/unsplit.obj
// RUN: not lld-link /machine:ia64 /subsystem:console /entry:main /nodefaultlib /opt:noref /out:%t/unsplit.exe %t/unsplit.obj 2>&1 | FileCheck %s --check-prefix=ERR

// Verify single-section >16 MiB PCREL21B behavior on Windows IA-64:
// 1. When a caller near the start of a >16 MiB monolithic .text section calls
//    a callee >16 MiB away, lld-link converges using a pre-chunk `brl` thunk.
// 2. When a caller lies >16 MiB from BOTH ends of a monolithic >32 MiB .text
//    section, lld-link reports `IA-64 PCREL21 relocation out of range` cleanly
//    rather than looping 10 thunk passes.

// THUNK: brl.cond.sptk.many
// THUNK: br.call.sptk.many b0 =

// ERR-NOT: hasn't converged
// ERR: IA-64 PCREL21 relocation out of range

//--- pre_thunk.s
    .section .text, "xr"
    .align 16
    .global .main
    .global main
    .proc .main
.main:
    .prologue
    .body
    br.call.sptk.many b0 = .far_callee ;;
    br.ret.sptk.many b0 ;;
    .endp .main
    .space 0x1100000
    .align 16
    .proc .far_callee
.far_callee:
    .prologue
    .body
    br.ret.sptk.many b0 ;;
    .endp .far_callee

//--- unsplit.s
    .section .text, "xr"
    .align 16
    .proc .far_target
.far_target:
    .prologue
    .body
    br.ret.sptk.many b0 ;;
    .endp .far_target
    .space 0x1100000
    .align 16
    .global .main
    .global main
    .proc .main
.main:
    .prologue
    .body
    br.call.sptk.many b0 = .far_target ;;
    br.ret.sptk.many b0 ;;
    .endp .main
    .space 0x1100000
