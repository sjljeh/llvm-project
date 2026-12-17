# Verify MIPS Windows COFF relocation mappings for GPREL, LITERAL,
# SECRELHI (+ PAIR), and SECRELLO.
# RUN: llvm-mc -triple=mipsel-pc-windows-msvc -filetype=obj %s -o %t.obj
# RUN: llvm-readobj --relocations %t.obj | FileCheck %s

    .text
    .globl test_relocs
test_relocs:
    lw    $t0, %gp_rel(gp_sym)($gp)
    lw    $t1, %literal(lit_sym)($gp)
    lui   $t2, %secrel_hi(sec_sym)
    addiu $t2, $t2, %secrel_lo(sec_sym)
    jr    $ra
    nop

# CHECK:      Section ({{[0-9]+}}) .text {
# CHECK-NEXT:   0x0 IMAGE_REL_MIPS_GPREL gp_sym
# CHECK-NEXT:   0x4 IMAGE_REL_MIPS_LITERAL lit_sym
# CHECK-NEXT:   0x8 IMAGE_REL_MIPS_SECRELHI sec_sym
# CHECK-NEXT:   0x8 IMAGE_REL_MIPS_PAIR
# CHECK-NEXT:   0xC IMAGE_REL_MIPS_SECRELLO sec_sym
# CHECK-NEXT: }
