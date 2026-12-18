// RUN: llvm-mc -triple x86_64-pc-windows-msvc -filetype=obj %s | llvm-readobj --unwind - | FileCheck %s

// Verify that V1 and V2 chained unwind fragments inherit FrameRegister and
// FrameOffset from their ChainedParent ancestor chain, matching Windows
// ntdll!RtlVirtualUnwind and CRT __GSHandlerCheckCommon expectations.

    .text

    .globl v2_chained_fp
    .def v2_chained_fp; .scl 2; .type 32; .endef
v2_chained_fp:
    .seh_proc v2_chained_fp
    .seh_handler __GSHandlerCheck_SEH, @unwind, @except
    .seh_unwindversion 2
    pushq %rbp
    .seh_pushreg %rbp
    subq $64, %rsp
    .seh_stackalloc 64
    leaq 64(%rsp), %rbp
    .seh_setframe %rbp, 64
    .seh_endprologue
    .seh_startepilogue
    leaq (%rbp), %rsp
    .seh_unwindv2start
    popq %rbp
    .seh_endepilogue
    retq
    .seh_splitchained
    .seh_endprologue
    nop
    .seh_startepilogue
    leaq (%rbp), %rsp
    .seh_unwindv2start
    popq %rbp
    .seh_endepilogue
    retq
    .seh_splitchained
    .seh_endprologue
    nop
    .seh_startepilogue
    leaq (%rbp), %rsp
    .seh_unwindv2start
    popq %rbp
    .seh_endepilogue
    retq
    .seh_handlerdata
    .long 0
    .long 0x28
    .text
    .seh_endproc

    .globl v2_chained_nofp
    .def v2_chained_nofp; .scl 2; .type 32; .endef
v2_chained_nofp:
    .seh_proc v2_chained_nofp
    .seh_unwindversion 2
    subq $40, %rsp
    .seh_stackalloc 40
    .seh_endprologue
    .seh_startepilogue
    addq $40, %rsp
    .seh_unwindv2start
    .seh_endepilogue
    retq
    .seh_splitchained
    .seh_endprologue
    nop
    .seh_startepilogue
    addq $40, %rsp
    .seh_unwindv2start
    .seh_endepilogue
    retq
    .seh_endproc

// CHECK-LABEL: StartAddress: v2_chained_fp (0x0)
// CHECK:         Version: 2
// CHECK:         FrameRegister: RBP (0x5)
// CHECK-NEXT:    FrameOffset: 0x4
// CHECK:       StartAddress: v2_chained_fp +0x{{[0-9A-F]+}}
// CHECK:         Version: 2
// CHECK:         ChainInfo (0x4)
// CHECK:         FrameRegister: RBP (0x5)
// CHECK-NEXT:    FrameOffset: 0x4
// CHECK:       StartAddress: v2_chained_fp +0x{{[0-9A-F]+}}
// CHECK:         Version: 2
// CHECK:         ChainInfo (0x4)
// CHECK:         FrameRegister: RBP (0x5)
// CHECK-NEXT:    FrameOffset: 0x4

// CHECK-LABEL: StartAddress: v2_chained_nofp (0x{{[0-9A-F]+}})
// CHECK:         Version: 2
// CHECK:         FrameRegister: -
// CHECK-NEXT:    FrameOffset: -
// CHECK:       StartAddress: v2_chained_nofp +0x{{[0-9A-F]+}}
// CHECK:         Version: 2
// CHECK:         ChainInfo (0x4)
// CHECK:         FrameRegister: -
// CHECK-NEXT:    FrameOffset: -
