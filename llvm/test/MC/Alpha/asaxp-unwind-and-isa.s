# REQUIRES: alpha-registered-target
# RUN: split-file %s %t

# Alpha32 (TASO): verify 20-byte IMAGE_ALPHA_RUNTIME_FUNCTION_ENTRY .pdata
# records, REFLONG relocations, and IMAGE_SYM_DTYPE_FUNCTION symbol types.
# RUN: llvm-mc -triple=alpha-pc-windows-msvc -mattr=+taso -filetype=obj \
# RUN:   %t/unwind.s -o %t/unwind32.obj
# RUN: llvm-readobj --file-headers --sections --relocations --symbols \
# RUN:   %t/unwind32.obj | FileCheck %s --check-prefix=UNWIND32

# Alpha64: verify 40-byte IMAGE_ALPHA64_RUNTIME_FUNCTION_ENTRY .pdata records
# with 8-byte REFQUAD relocations.
# RUN: llvm-mc -triple=alpha-pc-windows-msvc -filetype=obj \
# RUN:   %t/unwind.s -o %t/unwind64.obj
# RUN: llvm-readobj --file-headers --sections --relocations --symbols \
# RUN:   %t/unwind64.obj | FileCheck %s --check-prefix=UNWIND64

# Verify FP, unaligned/byte, scaled, system, jump, macro, and symbolic call_pal
# encodings on COFF.
# RUN: llvm-mc -triple=alpha-pc-windows-msvc -mattr=+taso -filetype=obj \
# RUN:   %t/isa.s -o %t/isa.obj
# RUN: llvm-readobj --hex-dump=.text %t/isa.obj | FileCheck %s --check-prefix=ISA

# UNWIND32:      Machine: IMAGE_FILE_MACHINE_ALPHA (0x184)
# UNWIND32:      Name: .pdata
# UNWIND32-NEXT: VirtualSize: 0x0
# UNWIND32-NEXT: VirtualAddress: 0x0
# UNWIND32-NEXT: RawDataSize: 0x28
# UNWIND32:      Section ({{[0-9]+}}) .pdata {
# UNWIND32-NEXT:   0x0 IMAGE_REL_ALPHA_REFLONG leaf_fn
# UNWIND32-NEXT:   0x4 IMAGE_REL_ALPHA_REFLONG .text
# UNWIND32-NEXT:   0x10 IMAGE_REL_ALPHA_REFLONG leaf_fn
# UNWIND32-NEXT:   0x14 IMAGE_REL_ALPHA_REFLONG nested_fn
# UNWIND32-NEXT:   0x18 IMAGE_REL_ALPHA_REFLONG .text
# UNWIND32-NEXT:   0x1C IMAGE_REL_ALPHA_REFLONG my_handler
# UNWIND32-NEXT:   0x20 IMAGE_REL_ALPHA_REFLONG my_scope
# UNWIND32-NEXT:   0x24 IMAGE_REL_ALPHA_REFLONG .text
# UNWIND32-NEXT: }
# UNWIND32:      Name: leaf_fn
# UNWIND32:      ComplexType: Function (0x2)
# UNWIND32:      Name: nested_fn
# UNWIND32:      ComplexType: Function (0x2)
# UNWIND32:      Name: nested_alt
# UNWIND32:      ComplexType: Function (0x2)

# UNWIND64:      Machine: IMAGE_FILE_MACHINE_ALPHA64 (0x284)
# UNWIND64:      Name: .pdata
# UNWIND64-NEXT: VirtualSize: 0x0
# UNWIND64-NEXT: VirtualAddress: 0x0
# UNWIND64-NEXT: RawDataSize: 0x50
# UNWIND64:      Section ({{[0-9]+}}) .pdata {
# UNWIND64-NEXT:   0x0 IMAGE_REL_ALPHA_REFQUAD leaf_fn
# UNWIND64-NEXT:   0x8 IMAGE_REL_ALPHA_REFQUAD .text
# UNWIND64-NEXT:   0x20 IMAGE_REL_ALPHA_REFQUAD leaf_fn
# UNWIND64-NEXT:   0x28 IMAGE_REL_ALPHA_REFQUAD nested_fn
# UNWIND64-NEXT:   0x30 IMAGE_REL_ALPHA_REFQUAD .text
# UNWIND64-NEXT:   0x38 IMAGE_REL_ALPHA_REFQUAD my_handler
# UNWIND64-NEXT:   0x40 IMAGE_REL_ALPHA_REFQUAD my_scope
# UNWIND64-NEXT:   0x48 IMAGE_REL_ALPHA_REFQUAD .text
# UNWIND64-NEXT: }

# ISA:      Hex dump of section '.text':
# ISA-NEXT: 0x00000000 02b00158 04b44358 26048558 481cc758
# ISA-NEXT: 0x00000010 6ab40959 0204015c 2204015c 4204015c
# ISA-NEXT: 0x00000020 a2b40158 c2140158 4205015c 6505645c
# ISA-NEXT: 0x00000030 0202e15f 0306e25f c417e35b e5a5e45b
# ISA-NEXT: 0x00000040 86d5e55b 87b5e65b 62b1e153 63b5e253
# ISA-NEXT: 0x00000050 82003f50 82043f50 010f5f70 010e5f70
# ISA-NEXT: 0x00000060 0800303c c3002248 439f2048 63012248
# ISA-NEXT: 0x00000070 e39e2048 43002248 439e2048 02f62148
# ISA-NEXT: 0x00000080 43042240 63932040 0200e173 2200e173
# ISA-NEXT: 0x00000090 00000060 00040060 0000fb6b 0040fb6a
# ISA-NEXT: 0x000000a0 0180f46b 00c05b6b 1f04ff47 1f04ff5f
# ISA-NEXT: 0x000000b0 0004ff47 0004f047 0154e547 0005f047
# ISA-NEXT: 0x000000c0 2001f043 2005f043 0004105e 0004f05f
# ISA-NEXT: 0x000000d0 2004105e 34123f24 78562120 00000000
# ISA-NEXT: 0x000000e0 02000000 06000000 10000000 12000000
# ISA-NEXT: 0x000000f0 13000000 14000000 15000000 18000000
# ISA-NEXT: 0x00000100 80000000 83000000 86000000 aa000000
# ISA-NEXT: 0x00000110 ab000000 ac000000 ad000000 01003f20
# ISA-NEXT: 0x00000120 21172448 78562120

#--- unwind.s
        .set noreorder
        .set noat
        .text
        .globl leaf_fn
        .ent leaf_fn, 0
leaf_fn:
        .frame $sp, 0, $ra
        .prologue 0
        clr $v0
        ret $zero, ($ra), 1
        .end leaf_fn

        .edata 1, my_handler, my_scope
        .globl nested_fn
        .ent nested_fn, 0
nested_fn:
        .frame $sp, 32, $ra, 0
        .mask 0x04000000, -16
        .fmask 0x00000004, -32
        .eflag 0
        lda $sp, -32($sp)
        stq $ra, 16($sp)
        .prologue 1
        .aent nested_alt, 0
nested_alt:
        ldq $ra, 16($sp)
        lda $sp, 32($sp)
        ret $zero, ($ra), 1
        .end nested_fn

#--- isa.s
        .text
        .globl isa_test
isa_test:
        adds/su $f0, $f1, $f2
        addt/su $f2, $f3, $f4
        subt/c $f4, $f5, $f6
        mult/d $f6, $f7, $f8
        divt/su $f8, $f9, $f10
        cpys $f0, $f1, $f2
        cpysn $f0, $f1, $f2
        cpyse $f0, $f1, $f2
        cmpteq/su $f0, $f1, $f2
        cmptlt $f0, $f1, $f2
        fcmoveq $f0, $f1, $f2
        fcmovne $f3, $f4, $f5
        cvtlq $f1, $f2
        cvtql $f2, $f3
        cvtqt/sui $f3, $f4
        cvttq/svc $f4, $f5
        cvtst/s $f5, $f6
        cvtts/sui $f6, $f7
        sqrts/su $f1, $f2
        sqrtt/su $f2, $f3
        itofs $1, $f2
        itoft $1, $f2
        ftois $f2, $1
        ftoit $f2, $1
        stq_u $1, 8($16)
        extbl $1, $2, $3
        extqh $1, 4, $3
        insbl $1, $2, $3
        insqh $1, 4, $3
        mskbl $1, $2, $3
        mskqh $1, 4, $3
        zap $1, 15, $2
        s4addq $1, $2, $3
        s8subl $1, 4, $3
        sextb $1, $2
        sextw $1, $2
        trapb
        excb
        jmp $31, ($27), 0
        jsr $23, ($27), 0
        ret $31, ($20), 1
        jsr_coroutine $26, ($27), 0
        nop
        fnop
        clr $v0
        mov $a0, $v0
        mov 42, $t0
        not $a0, $v0
        negl $a0, $v0
        negq $a0, $v0
        fmov $f16, $f0
        fabs $f16, $f0
        fneg $f16, $f0
        ldil $t0, 0x12345678
        call_pal halt
        call_pal draina
        call_pal swpirql
        call_pal swpctx
        call_pal rdmces
        call_pal wrmces
        call_pal tbia
        call_pal tbis
        call_pal rdksp
        call_pal bpt
        call_pal callsys
        call_pal imb
        call_pal gentrap
        call_pal rdteb
        call_pal kbpt
        call_pal callkd
        ldiq $t0, 0x0000000100005678
