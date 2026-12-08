# REQUIRES: powerpc-registered-target
# RUN: llvm-mc -triple=powerpcle-pc-windows -filetype=obj %s -o %t.obj
# RUN: llvm-readobj --sections %t.obj | FileCheck %s

# Explicit '0' alignment in .new_section selects 1-byte alignment instead of
# omitting alignment bits.
        .new_section .foo, "d0"
        .byte 1

        .new_section .bar, "d"
        .byte 2

# CHECK-LABEL: Name: .foo
# CHECK:       Characteristics [
# CHECK-NEXT:    IMAGE_SCN_ALIGN_1BYTES
# CHECK-NEXT:    IMAGE_SCN_CNT_INITIALIZED_DATA
# CHECK-NEXT:    IMAGE_SCN_MEM_READ
# CHECK-NEXT:    IMAGE_SCN_MEM_WRITE
# CHECK-NEXT:  ]

# CHECK-LABEL: Name: .bar
# CHECK:       Characteristics [
# CHECK-NOT:     IMAGE_SCN_ALIGN_
# CHECK:         IMAGE_SCN_CNT_INITIALIZED_DATA
# CHECK-NEXT:    IMAGE_SCN_MEM_READ
# CHECK-NEXT:    IMAGE_SCN_MEM_WRITE
# CHECK-NEXT:  ]
