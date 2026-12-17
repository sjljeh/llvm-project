# REQUIRES: powerpc-registered-target
# RUN: split-file %s %t
# RUN: llvm-mc -triple=powerpcle-pc-windows -filetype=obj %t/valid.s -o %t.obj
# RUN: llvm-readobj --relocations --expand-relocs --hex-dump=.text --hex-dump=.data %t.obj | \
# RUN:   FileCheck %s --check-prefix=COFF
# RUN: not llvm-mc -triple=powerpcle-pc-windows -filetype=obj %t/parse-errors.s \
# RUN:   -o /dev/null 2>&1 | FileCheck %s --check-prefix=PERR
# RUN: not llvm-mc -triple=powerpcle-pc-windows -filetype=obj %t/obj-errors.s \
# RUN:   -o /dev/null 2>&1 | FileCheck %s --check-prefix=OERR

#--- valid.s
        .extern ext_sym
        .extern ext_fn
        .text

# H14: xer is SPR 1 (0x7c6102a6 -> a6 02 61 7c), not SPR 0 (MQ).
# H14: forward label named v4 must resolve as a branch label, not immediate 4.
# H15: 0xffff@l must sign-extend in addi (0x3864ffff -> ff ff 64 38).
# M9:  .set sp, 14 overrides sp in D-form memory base (0x806e0000 -> 00 00 6e 80).
        mfspr r.3, xer
        b v4
        addi r.3, r.4, 0xffff@l
v4:
        .set sp, 14
        lwz r.3, 0(sp)

# C11 & H9: bt+ forward/backward use 601-era BO (13/12, never ISA 2.00 15/14);
# $+12 is forward (BO=13 -> 0c 00 b8 41); unresolved beq+/beq- emit BRTAKEN/BRNTAKEN.
back_bt:
        bt+ 2, fwd_bt
fwd_bt:
        bt+ 2, back_bt
        blt+ cr.6, $+12
        nop
        nop
        beq+ ext_fn
        beq- ext_fn

# H17: .znop on local temporary symbol keeps nop (0x60000000) intact.
.Llocal_fn:
        nop
        .znop .Llocal_fn

# C9 & H10: .big_endian branch and immediate fixups apply in big-endian byte
# order, and .long L2 - L1 / .long ext@IMGREL resolve cleanly.
        .big_endian
be_start:
        b be_target
        addi r.3, r.3, be_end - be_start
be_target:
        nop
be_end:
        .little_endian

        .data
        .big_endian
        .long be_end - be_start
        .long ext_sym@IMGREL
        .little_endian

# COFF:      Section ({{[0-9]+}}) .text {
# COFF:        Offset: 0x24
# COFF-NEXT:   Type: IMAGE_REL_PPC_REL14 (519)
# COFF-NEXT:   Symbol: ext_fn
# COFF:        Offset: 0x28
# COFF-NEXT:   Type: IMAGE_REL_PPC_REL14 (1031)
# COFF-NEXT:   Symbol: ext_fn
# COFF:        Offset: 0x30
# COFF-NEXT:   Type: IMAGE_REL_PPC_IFGLUE (13)
# COFF-NEXT:   Symbol: .text
# COFF:      Section ({{[0-9]+}}) .data {
# COFF:        Offset: 0x4
# COFF-NEXT:   Type: IMAGE_REL_PPC_ADDR32NB (10)
# COFF-NEXT:   Symbol: ext_sym
# COFF:      Hex dump of section '.text':
# COFF-NEXT: 0x00000000 a602617c 08000048 ffff6438 00006e80
# COFF-NEXT: 0x00000010 0400a241 fcff8241 0c00b841 00000060
# COFF-NEXT: 0x00000020 00000060 {{.*}} {{.*}} 00000060
# COFF-NEXT: 0x00000030 00000060 48000008 3863000c 60000000
# COFF:      Hex dump of section '.data':
# COFF-NEXT: 0x00000000 0000000c 00000000

#--- parse-errors.s
        .text
local_lbl:
        # M9: non-GPR register name as D-form base must be rejected.
        lwz r.3, 0(lr)
        # H16: ELF-only directives must not crash on COFF.
        .abiversion 2
        .localentry local_lbl, 0

# PERR: error: invalid memory operand
# PERR: error: unknown directive
# PERR: error: unknown directive

#--- obj-errors.s
        .extern ext_sym
        .text
local_lbl:
        # M11: invalid relocation specifier on branch fixup.
        bl ext_sym@ha
        .data
        # H12: cross-section symbol difference must be diagnosed.
        .long ext_sym - local_lbl

# OERR: error: relocation specifier unsupported on branch fixup
# OERR: error: cross-section symbol difference unsupported on PowerPC COFF
