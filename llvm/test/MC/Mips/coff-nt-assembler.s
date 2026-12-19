# Verify Windows NT MIPS assembler compatibility directives, mfc1.d/mtc1.d
# macros, COFF function symbol type emission, and legacy .pdata generation.
# RUN: llvm-mc -triple=mipsel-pc-windows-msvc %s | FileCheck %s --check-prefix=ASM
# RUN: llvm-mc -triple=mipsel-pc-windows-msvc -filetype=obj %s -o %t.obj
# RUN: llvm-readobj --sections --symbols --relocations %t.obj | FileCheck %s --check-prefix=OBJ

    .verstamp 3 10
    .set volatile
    .set novolatile
    .set arch=r4400
    .set arch=r10000

    .text
    .globl leaf_fn
    .ent leaf_fn 2
leaf_fn:
    .frame $sp, 0, $ra
    .prologue 0
    .bgnb 1
    .livereg 0x00000000, 0x00000000
    mfc1.d $6, $f6
    mtc1.d $6, $f6
    .endb 1
    jr $ra
    nop
    .end

    .globl nested_fn
    .globl alt_entry
    .ent nested_fn
    .edata 1, exc_handler, exc_data
nested_fn:
    .frame $sp, 32, $ra
    .mask 0x80000000, -4
    addiu $sp, $sp, -32
    sw $ra, 28($sp)
    .prologue 1
    .aent alt_entry
alt_entry:
    lw $ra, 28($sp)
    jr $ra
    addiu $sp, $sp, 32
    .end nested_fn

    .text INIT
    .globl init_fn
    .ent init_fn
init_fn:
    .frame $sp, 0, $ra
    .prologue 0
    jr $ra
    nop
    .end init_fn

    .data .drectve
    .ascii " -defaultlib:libc.lib"

# ASM:      .ent leaf_fn
# ASM:      .prologue 0
# ASM:      mfc1 $6, $f6
# ASM-NEXT: mfc1 $7, $f7
# ASM-NEXT: mtc1 $6, $f6
# ASM-NEXT: mtc1 $7, $f7
# ASM:      .end leaf_fn
# ASM:      .ent nested_fn
# ASM:      .edata 1, exc_handler, exc_data
# ASM:      .prologue 1
# ASM:      .aent alt_entry
# ASM:      .end nested_fn

# OBJ:      Name: .pdata
# OBJ:      RawDataSize: 0x28
# OBJ:      Name: INIT
# OBJ:      IMAGE_SCN_CNT_CODE
# OBJ:      IMAGE_SCN_MEM_EXECUTE
# OBJ:      Name: .pdata
# OBJ:      RawDataSize: 0x14
# OBJ:      Name: .drectve
# OBJ:      IMAGE_SCN_LNK_INFO
# OBJ:      IMAGE_SCN_LNK_REMOVE

# OBJ:      Section ({{[0-9]+}}) .pdata {
# OBJ:        IMAGE_REL_MIPS_REFWORD exc_handler
# OBJ:        IMAGE_REL_MIPS_REFWORD exc_data
# OBJ:      }

# OBJ:      Name: leaf_fn
# OBJ:      ComplexType: Function (0x2)
# OBJ:      Name: nested_fn
# OBJ:      ComplexType: Function (0x2)
# OBJ:      Name: alt_entry
# OBJ:      ComplexType: Function (0x2)
