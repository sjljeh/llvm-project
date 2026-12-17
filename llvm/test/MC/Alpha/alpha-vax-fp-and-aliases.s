# REQUIRES: alpha-registered-target
# RUN: split-file %s %t

# Verify VAX FP memory instructions (ldf/ldg/stf/stg) and slash-less integer
# overflow trap mnemonics (addlv/addqv/sublv/subqv/mullv/mulqv) assemble and
# disassemble cleanly.
# RUN: llvm-mc -triple=alpha64-pc-windows-msvc --show-encoding %t/isa.s \
# RUN:   | FileCheck %s --check-prefix=ENC
# RUN: llvm-mc -triple=alpha64-pc-windows-msvc -filetype=obj %t/isa.s -o %t/isa.obj
# RUN: llvm-objdump -d %t/isa.obj | FileCheck %s --check-prefix=DIS

# Verify 32-bit COFF .ent/.end emits 20-byte .pdata with REFLONG relocations,
# while 64-bit COFF emits 40-byte .pdata with REFQUAD relocations.
# RUN: llvm-mc -triple=alpha-pc-windows-msvc -filetype=obj %t/pdata.s -o %t/pdata32.obj
# RUN: llvm-readobj --file-headers --sections --relocations %t/pdata32.obj \
# RUN:   | FileCheck %s --check-prefix=PDATA32
# RUN: llvm-mc -triple=alpha64-pc-windows-msvc -filetype=obj %t/pdata.s -o %t/pdata64.obj
# RUN: llvm-readobj --file-headers --sections --relocations %t/pdata64.obj \
# RUN:   | FileCheck %s --check-prefix=PDATA64

# ENC: ldf $f0,16($16)   # encoding: [0x10,0x00,0x10,0x80]
# ENC: ldg $f1,24($17)   # encoding: [0x18,0x00,0x31,0x84]
# ENC: stf $f2,32($18)   # encoding: [0x20,0x00,0x52,0x90]
# ENC: stg $f3,40($19)   # encoding: [0x28,0x00,0x73,0x94]
# ENC: ldf $f4,0($20)    # encoding: [0x00,0x00,0x94,0x80]
# ENC: ldg $f5,0($21)    # encoding: [0x00,0x00,0xb5,0x84]
# ENC: stf $f6,0($22)    # encoding: [0x00,0x00,0xd6,0x90]
# ENC: stg $f7,0($23)    # encoding: [0x00,0x00,0xf7,0x94]
# ENC: addl/v $16,$17,$0 # encoding: [0x00,0x08,0x11,0x42]
# ENC: addl/v $16,5,$0   # encoding: [0x00,0xb8,0x00,0x42]
# ENC: addq/v $16,$17,$0 # encoding: [0x00,0x0c,0x11,0x42]
# ENC: addq/v $16,5,$0   # encoding: [0x00,0xbc,0x00,0x42]
# ENC: subl/v $16,$17,$0 # encoding: [0x20,0x09,0x11,0x42]
# ENC: subl/v $16,5,$0   # encoding: [0x20,0xb9,0x00,0x42]
# ENC: subq/v $31,$16,$0 # encoding: [0x20,0x0d,0xf0,0x43]
# ENC: subq/v $16,5,$0   # encoding: [0x20,0xbd,0x00,0x42]
# ENC: mull/v $16,$17,$0 # encoding: [0x00,0x08,0x11,0x4e]
# ENC: mull/v $16,5,$0   # encoding: [0x00,0xb8,0x00,0x4e]
# ENC: mulq/v $16,$17,$0 # encoding: [0x00,0x0c,0x11,0x4e]
# ENC: mulq/v $16,5,$0   # encoding: [0x00,0xbc,0x00,0x4e]

# DIS: ldf $f0,0x10($16)
# DIS: ldg $f1,0x18($17)
# DIS: stf $f2,0x20($18)
# DIS: stg $f3,0x28($19)
# DIS: ldf $f4,0x0($20)
# DIS: ldg $f5,0x0($21)
# DIS: stf $f6,0x0($22)
# DIS: stg $f7,0x0($23)
# DIS: addl/v $16,$17,$0
# DIS: addl/v $16,0x5,$0
# DIS: addq/v $16,$17,$0
# DIS: addq/v $16,0x5,$0
# DIS: subl/v $16,$17,$0
# DIS: subl/v $16,0x5,$0
# DIS: subq/v $31,$16,$0
# DIS: subq/v $16,0x5,$0
# DIS: mull/v $16,$17,$0
# DIS: mull/v $16,0x5,$0
# DIS: mulq/v $16,$17,$0
# DIS: mulq/v $16,0x5,$0

# PDATA32:      Machine: IMAGE_FILE_MACHINE_ALPHA (0x184)
# PDATA32:      Name: .pdata
# PDATA32-NEXT: VirtualSize: 0x0
# PDATA32-NEXT: VirtualAddress: 0x0
# PDATA32-NEXT: RawDataSize: 0x14
# PDATA32:      Section ({{[0-9]+}}) .pdata {
# PDATA32-NEXT:   0x0 IMAGE_REL_ALPHA_REFLONG sample_fn
# PDATA32-NEXT:   0x4 IMAGE_REL_ALPHA_REFLONG .text
# PDATA32-NEXT:   0x10 IMAGE_REL_ALPHA_REFLONG sample_fn
# PDATA32-NEXT: }

# PDATA64:      Machine: IMAGE_FILE_MACHINE_ALPHA64 (0x284)
# PDATA64:      Name: .pdata
# PDATA64-NEXT: VirtualSize: 0x0
# PDATA64-NEXT: VirtualAddress: 0x0
# PDATA64-NEXT: RawDataSize: 0x28
# PDATA64:      Section ({{[0-9]+}}) .pdata {
# PDATA64-NEXT:   0x0 IMAGE_REL_ALPHA_REFQUAD sample_fn
# PDATA64-NEXT:   0x8 IMAGE_REL_ALPHA_REFQUAD .text
# PDATA64-NEXT:   0x20 IMAGE_REL_ALPHA_REFQUAD sample_fn
# PDATA64-NEXT: }

#--- isa.s
        .text
        .globl test_vax_and_ovf
test_vax_and_ovf:
        ldf $f0, 16($16)
        ldg $f1, 24($17)
        stf $f2, 32($18)
        stg $f3, 40($19)
        ldf $f4, ($20)
        ldg $f5, ($21)
        stf $f6, ($22)
        stg $f7, ($23)
        addlv $16, $17, $0
        addlv $16, 5, $0
        addqv $16, $17, $0
        addqv $16, 5, $0
        sublv $16, $17, $0
        sublv $16, 5, $0
        subqv $31, $16, $0
        subqv $16, 5, $0
        mullv $16, $17, $0
        mullv $16, 5, $0
        mulqv $16, $17, $0
        mulqv $16, 5, $0

#--- pdata.s
        .text
        .globl sample_fn
        .ent sample_fn, 0
sample_fn:
        .frame $sp, 0, $ra
        .prologue 0
        clr $v0
        ret $zero, ($ra), 1
        .end sample_fn
