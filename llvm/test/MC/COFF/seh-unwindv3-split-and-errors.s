// RUN: rm -rf %t && split-file %s %t
// RUN: llvm-mc -triple x86_64-pc-win32 -filetype=obj %t/ok.s -o %t/ok.obj
// RUN: llvm-readobj --unwind %t/ok.obj | FileCheck %s --check-prefix=OK
// RUN: not llvm-mc -triple x86_64-pc-win32 -filetype=obj %t/err.s -o /dev/null 2>&1 | FileCheck %s --check-prefix=ERR

//--- ok.s
.text
.seh_unwindversion 3

// Matching ops with different IpOffsetOfLastInstruction must not inherit.
diff_lastinst:
    .seh_proc diff_lastinst
    .seh_pushreg %rbx
    pushq %rbx
    .seh_endprologue
    testl %ecx, %ecx
    je .Lshort
    .seh_startepilogue
    .seh_pushreg %rbx
    popq %rbx
    nop
    nop
    nop
    .seh_endepilogue
    retq
.Lshort:
    .seh_startepilogue
    .seh_pushreg %rbx
    popq %rbx
    .seh_endepilogue
    retq
    .seh_endproc

// OK-LABEL: StartAddress: diff_lastinst
// OK:       Version: 3
// OK:       NumberOfEpilogs: 2
// OK:       Epilog [0] {
// OK:         NumberOfOps: 1
// OK:         IpOffsetOfLastInstruction: 0x1
// OK:       Epilog [1] {
// OK:         NumberOfOps: 1
// OK:         IpOffsetOfLastInstruction: 0x4

// >7 epilogs automatically split into chained RUNTIME_FUNCTIONs.
ep9:
    .seh_proc ep9
    .seh_pushreg %rbx
    pushq %rbx
    .seh_endprologue
    .rept 8
    .seh_startepilogue
    .seh_pushreg %rbx
    popq %rbx
    .seh_endepilogue
    retq
    .endr
    .seh_startepilogue
    .seh_pushreg %rbx
    popq %rbx
    .seh_endepilogue
    retq
    .seh_endproc

// OK-LABEL: StartAddress: ep9
// OK:       Version: 3
// OK:       Flags [ (0x0)
// OK:       NumberOfEpilogs: 7
// OK:       RuntimeFunction {
// OK:         StartAddress: ep9 +0x
// OK:         Version: 3
// OK:         Flags [ (0x4)
// OK:           ChainInfo (0x4)
// OK:         ]
// OK:         NumberOfEpilogs: 2
// OK:         Chained {
// OK:           StartAddress: ep9

// SAVE_XMM128 boundary at 1048560 (0xFFFF0) vs 1048576 (0x100000).
savexmm_boundary:
    .seh_proc savexmm_boundary
    .seh_stackalloc 1048576
    subq $1048576, %rsp
    .seh_savexmm %xmm8, 1048560
    .seh_savexmm %xmm9, 1048576
    .seh_endprologue
    addq $1048576, %rsp
    retq
    .seh_endproc

// OK-LABEL: StartAddress: savexmm_boundary
// OK:       Prolog [3 ops]:
// OK-NEXT:    [0] IP +0x0007: SAVE_XMM128_FAR Reg=XMM9, Disp=0x100000
// OK-NEXT:    [1] IP +0x0007: SAVE_XMM128 Reg=XMM8, Disp=0xFFFF0
// OK-NEXT:    [2] IP +0x0000: ALLOC_HUGE Size=0x100000

// Splitting across a zero-padding .p2align must not overlap the next epilog.
.p2align 1
split_align_no_overlap:
    .seh_proc split_align_no_overlap
    .seh_pushreg %rbx
    pushq %rbx
    .seh_endprologue
    .rept 7
    .seh_startepilogue
    .seh_pushreg %rbx
    popq %rbx
    .seh_endepilogue
    .endr
    .p2align 1
    .seh_startepilogue
    .seh_pushreg %rbx
    popq %rbx
    .seh_endepilogue
    retq
    .seh_endproc

// OK-LABEL: StartAddress: split_align_no_overlap
// OK-NEXT:  EndAddress: split_align_no_overlap +0x8
// OK:       RuntimeFunction {
// OK-NEXT:    StartAddress: split_align_no_overlap +0x8
// OK-NEXT:    EndAddress: split_align_no_overlap +0xA
// OK:         NumberOfEpilogs: 1
// OK:         EpilogOffset: -0x2

// Frames with .seh_handlerdata also auto-split on >7 epilogs, with Fragment 0
// carrying the prolog, handler, and inline handler data and continuation
// fragments chaining back to Fragment 0.
hd_ep9:
    .seh_proc hd_ep9
    .seh_handler __C_specific_handler, @unwind, @except
    .seh_pushreg %rbx
    pushq %rbx
    .seh_endprologue
.Lhd_ep9_try_start:
    .rept 9
    .seh_startepilogue
    .seh_pushreg %rbx
    popq %rbx
    .seh_endepilogue
    retq
    .endr
.Lhd_ep9_try_end:
    .seh_handlerdata
    .long 1
    .long .Lhd_ep9_try_start@IMGREL
    .long .Lhd_ep9_try_end@IMGREL
    .long 1
    .long .Lhd_ep9_try_end@IMGREL
    .text
    .seh_endproc

// OK-LABEL: StartAddress: hd_ep9
// OK:       Version: 3
// OK:       Flags [ (0x3)
// OK-NEXT:    ExceptionHandler (0x1)
// OK-NEXT:    TerminateHandler (0x2)
// OK:       NumberOfEpilogs: 7
// OK:       Handler: __C_specific_handler
// OK:       RuntimeFunction {
// OK-NEXT:    StartAddress: hd_ep9 +0x
// OK:         Version: 3
// OK:         Flags [ (0x4)
// OK-NEXT:      ChainInfo (0x4)
// OK:         NumberOfEpilogs: 2
// OK:         Chained {
// OK-NEXT:      StartAddress: hd_ep9

// Frame with .seh_handlerdata and a single epilog >32 KB before function end
// auto-splits into Fragment 0 (covering the epilog + handler) and a trailing
// 0-epilog chained continuation fragment covering the remaining >32 KB body.
hd_far_ep:
    .seh_proc hd_far_ep
    .seh_handler __C_specific_handler, @unwind, @except
    .seh_pushreg %rbx
    pushq %rbx
    .seh_endprologue
.Lhd_far_try_start:
    .seh_startepilogue
    .seh_pushreg %rbx
    popq %rbx
    .seh_endepilogue
    retq
    .space 40000, 0x90
.Lhd_far_try_end:
    .seh_handlerdata
    .long 1
    .long .Lhd_far_try_start@IMGREL
    .long .Lhd_far_try_end@IMGREL
    .long 1
    .long .Lhd_far_try_end@IMGREL
    .text
    .seh_endproc

// OK-LABEL: StartAddress: hd_far_ep
// OK:       Version: 3
// OK:       Flags [ (0x3)
// OK-NEXT:    ExceptionHandler (0x1)
// OK-NEXT:    TerminateHandler (0x2)
// OK:       NumberOfEpilogs: 1
// OK:       Handler: __C_specific_handler
// OK:       RuntimeFunction {
// OK-NEXT:    StartAddress: hd_far_ep +0x
// OK:         Version: 3
// OK:         Flags [ (0x4)
// OK-NEXT:      ChainInfo (0x4)
// OK:         NumberOfEpilogs: 0
// OK:         Chained {
// OK-NEXT:      StartAddress: hd_far_ep

// Frame with .seh_handlerdata and epilogs on both sides of a >32 KB body gap.
hd_two_far_ep:
    .seh_proc hd_two_far_ep
    .seh_handler __C_specific_handler, @unwind, @except
    .seh_pushreg %rbx
    pushq %rbx
    .seh_endprologue
.Lhd_two_try_start:
    .seh_startepilogue
    .seh_pushreg %rbx
    popq %rbx
    .seh_endepilogue
    retq
    .space 40000, 0x90
    .seh_startepilogue
    .seh_pushreg %rbx
    popq %rbx
    .seh_endepilogue
    retq
    .seh_startepilogue
    .seh_pushreg %rbx
    popq %rbx
    .seh_endepilogue
    retq
.Lhd_two_try_end:
    .seh_handlerdata
    .long 1
    .long .Lhd_two_try_start@IMGREL
    .long .Lhd_two_try_end@IMGREL
    .long 1
    .long .Lhd_two_try_end@IMGREL
    .text
    .seh_endproc

// OK-LABEL: StartAddress: hd_two_far_ep
// OK:       Version: 3
// OK:       Flags [ (0x3)
// OK-NEXT:    ExceptionHandler (0x1)
// OK-NEXT:    TerminateHandler (0x2)
// OK:       NumberOfEpilogs: 1
// OK:       Handler: __C_specific_handler
// OK:       RuntimeFunction {
// OK-NEXT:    StartAddress: hd_two_far_ep +0x
// OK:         Version: 3
// OK:         Flags [ (0x4)
// OK-NEXT:      ChainInfo (0x4)
// OK:         NumberOfEpilogs: 2
// OK:         Chained {
// OK-NEXT:      StartAddress: hd_two_far_ep

//--- err.s
.text
.seh_unwindversion 3

bad_v3_regs:
    .seh_proc bad_v3_regs
    .seh_stackalloc 32
    subq $32, %rsp
    .seh_setframe %r16, 0
    .seh_savexmm %xmm16, 0
    .seh_endprologue
    addq $32, %rsp
    retq
    .seh_endproc

// ERR: error: SET_FPREG frame register does not fit in 4 bits (R16-R31 unsupported)
// ERR: error: SAVE_XMM128 register does not fit in 4 bits (XMM16-XMM31 unsupported)
// ERR-NOT: assembler label '' can not be undefined
