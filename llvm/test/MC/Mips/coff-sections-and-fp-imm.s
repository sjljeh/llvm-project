# Verify .rdata, .sdata, .sbss, li.s, and li.d emit proper COFF sections and
# characteristics instead of calling getELFSection().
# RUN: llvm-mc -triple=mipsel-pc-windows-msvc -filetype=obj %s -o %t.obj
# RUN: llvm-readobj --sections %t.obj | FileCheck %s

    .text
    .globl fp_imm
fp_imm:
    li.s $f0, 1.5
    li.d $f2, 3.141592653589793
    li.d $4, 3.141592653589793
    jr $ra
    nop

    .rdata
    .long 1

    .sdata
    .long 2

    .sbss
    .space 4

# CHECK-NOT: Name: .rodata
# CHECK:      Name: .rdata
# CHECK:      Characteristics [
# CHECK:        IMAGE_SCN_CNT_INITIALIZED_DATA (0x40)
# CHECK:        IMAGE_SCN_MEM_READ (0x40000000)
# CHECK:      ]

# CHECK:      Name: .sdata
# CHECK:      Characteristics [
# CHECK:        IMAGE_SCN_CNT_INITIALIZED_DATA (0x40)
# CHECK:        IMAGE_SCN_GPREL (0x8000)
# CHECK:        IMAGE_SCN_MEM_READ (0x40000000)
# CHECK:        IMAGE_SCN_MEM_WRITE (0x80000000)
# CHECK:      ]

# CHECK:      Name: .sbss
# CHECK:      Characteristics [
# CHECK:        IMAGE_SCN_CNT_UNINITIALIZED_DATA (0x80)
# CHECK:        IMAGE_SCN_GPREL (0x8000)
# CHECK:        IMAGE_SCN_MEM_READ (0x40000000)
# CHECK:        IMAGE_SCN_MEM_WRITE (0x80000000)
# CHECK:      ]
