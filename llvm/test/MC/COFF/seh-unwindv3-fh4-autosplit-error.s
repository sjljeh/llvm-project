// RUN: not llvm-mc -triple x86_64-pc-windows-msvc -filetype=obj %s -o /dev/null 2>&1 | FileCheck %s

// Verify that an MC-only Unwind v3 auto-split (not created in MachineIR via
// .seh_splitchained) is diagnosed as an error on __CxxFrameHandler4 and
// __GSHandlerCheck_EH4 functions, because FH4 SeparatedIPToStateMap cannot be
// synthesized retroactively at MC emission time.

    .text

    .globl fh4_autosplit
    .def fh4_autosplit; .scl 2; .type 32; .endef
fh4_autosplit:
    .seh_proc fh4_autosplit
    .seh_handler __CxxFrameHandler4, @unwind, @except
    .seh_unwindversion 3
    subq $40, %rsp
    .seh_stackalloc 40
    .seh_endprologue
    .seh_startepilogue
    addq $40, %rsp
    .seh_stackalloc 40
    .seh_endepilogue
    retq
    .space 40000, 0x90
    .seh_startepilogue
    addq $40, %rsp
    .seh_stackalloc 40
    .seh_endepilogue
    retq
    .seh_handlerdata
    .long 0
    .text
    .seh_endproc

    .globl gs_fh4_autosplit
    .def gs_fh4_autosplit; .scl 2; .type 32; .endef
gs_fh4_autosplit:
    .seh_proc gs_fh4_autosplit
    .seh_handler __GSHandlerCheck_EH4, @unwind, @except
    .seh_unwindversion 3
    subq $40, %rsp
    .seh_stackalloc 40
    .seh_endprologue
    .seh_startepilogue
    addq $40, %rsp
    .seh_stackalloc 40
    .seh_endepilogue
    retq
    .space 40000, 0x90
    .seh_startepilogue
    addq $40, %rsp
    .seh_stackalloc 40
    .seh_endepilogue
    retq
    .seh_handlerdata
    .long 0
    .text
    .seh_endproc

    .globl chained_fh4_autosplit
    .def chained_fh4_autosplit; .scl 2; .type 32; .endef
chained_fh4_autosplit:
    .seh_proc chained_fh4_autosplit
    .seh_handler __CxxFrameHandler4, @unwind, @except
    .seh_unwindversion 3
    subq $40, %rsp
    .seh_stackalloc 40
    .seh_endprologue
    .seh_splitchained
    .seh_startepilogue
    addq $40, %rsp
    .seh_stackalloc 40
    .seh_endepilogue
    retq
    .space 40000, 0x90
    .seh_startepilogue
    addq $40, %rsp
    .seh_stackalloc 40
    .seh_endepilogue
    retq
    .seh_handlerdata
    .long 0
    .text
    .seh_endproc

    .globl early_hd_fh4_autosplit
    .def early_hd_fh4_autosplit; .scl 2; .type 32; .endef
early_hd_fh4_autosplit:
    .seh_proc early_hd_fh4_autosplit
    .seh_handler __CxxFrameHandler4, @unwind, @except
    .seh_unwindversion 3
    subq $40, %rsp
    .seh_stackalloc 40
    .seh_endprologue
    .seh_startepilogue
    addq $40, %rsp
    .seh_stackalloc 40
    .seh_endepilogue
    retq
    .seh_handlerdata
    .long 0
    .text
    .space 40000, 0x90
    .seh_endproc

// CHECK: error: Unwind v3 MC-level chained split is incompatible with __CxxFrameHandler4 metadata in fh4_autosplit
// CHECK: error: Unwind v3 MC-level chained split is incompatible with __CxxFrameHandler4 metadata in gs_fh4_autosplit
// CHECK: error: Unwind v3 MC-level chained split is incompatible with __CxxFrameHandler4 metadata in chained_fh4_autosplit
// CHECK: error: Unwind v3 MC-level chained split is incompatible with __CxxFrameHandler4 metadata in early_hd_fh4_autosplit
