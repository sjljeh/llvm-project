# REQUIRES: alpha
# RUN: split-file %s %t

# Verify sortAndRemapAlphaPdata populates ctx.pdataSortMaps so PDB [Fixup Data]
# remaps .pdata RVAs to the post-sort entry order on both Alpha32 and Alpha64.
# RUN: llvm-mc -triple=alpha-pc-windows-msvc -filetype=obj %t/a32.s -o %t/a32.obj
# RUN: lld-link /machine:alpha /base:0x400000 /entry:fn_first /subsystem:native \
# RUN:   /nodefaultlib /debug /debugtype:cv,pdata,fixup /pdb:%t/a32.pdb \
# RUN:   /out:%t/a32.exe %t/a32.obj
# RUN: llvm-pdbutil dump -fixups %t/a32.pdb | FileCheck %s --check-prefix=A32

# RUN: llvm-mc -triple=alpha64-pc-windows-msvc -filetype=obj %t/a64.s -o %t/a64.obj
# RUN: lld-link /machine:alpha64 /base:0x140000000 /entry:fn_first /subsystem:native \
# RUN:   /nodefaultlib /debug /debugtype:cv,pdata,fixup /pdb:%t/a64.pdb \
# RUN:   /out:%t/a64.exe %t/a64.obj
# RUN: llvm-pdbutil dump -fixups %t/a64.pdb | FileCheck %s --check-prefix=A64

# Input .pdata has [fn_second (0x2010), fn_first (0x2000)].
# Post-sort .pdata has [fn_first (0x2000) at 0x6000, fn_second (0x2010) at 0x6014/0x6028].
# PDB fixup entries must map .pdata entry 0 (0x6000) -> 0x2000 and entry 1 -> 0x2010.

# A32:      00006000 | .pdata | 00002000 | .text
# A32:      00006014 | .pdata | 00002010 | .text

# A64:      00006000 | .pdata | 00002000 | .text
# A64:      00006028 | .pdata | 00002010 | .text

#--- a32.s
        .text
        .p2align 4
        .globl fn_first
fn_first:
        ret
        nop
        nop
        nop
fn_first_end:
        .p2align 4
        .globl fn_second
fn_second:
        ret
        nop
        nop
        nop
fn_second_end:

        .section .pdata,"dr"
        .p2align 2
        .long fn_second
        .long fn_second_end
        .long 0
        .long 0
        .long fn_second
        .long fn_first
        .long fn_first_end
        .long 0
        .long 0
        .long fn_first

#--- a64.s
        .text
        .p2align 4
        .globl fn_first
fn_first:
        ret
        nop
        nop
        nop
fn_first_end:
        .p2align 4
        .globl fn_second
fn_second:
        ret
        nop
        nop
        nop
fn_second_end:

        .section .pdata,"dr"
        .p2align 3
        .quad fn_second
        .quad fn_second_end
        .quad 0
        .quad 0
        .quad fn_second
        .quad fn_first
        .quad fn_first_end
        .quad 0
        .quad 0
        .quad fn_first
