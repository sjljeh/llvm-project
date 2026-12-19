# RUN: llvm-mc -triple=alpha-pc-windows-msvc -filetype=obj %s -o %t32.obj
# RUN: llvm-readobj --sections --section-data --relocations %t32.obj | FileCheck %s
# RUN: llvm-mc -triple=alpha64-pc-windows-msvc -filetype=obj %s -o %t64.obj
# RUN: llvm-readobj --sections --section-data --relocations %t64.obj | FileCheck %s

        .text
        .globl fn1
fn1:
        nop
        nop
        nop
        nop
.Lmid:
        nop
        ret

        .section .debug$S,"dr"
        .secrel32 .Lmid
        .secidx .Lmid
        .secrel32 fn1+0x40

# CHECK:      Name: .debug$S
# CHECK:      SectionData (
# CHECK-NEXT:   0000: 10000000 00004000 0000
# CHECK-NEXT: )
# CHECK:      Section ({{.*}}) .debug$S {
# CHECK-NEXT:   0x0 IMAGE_REL_ALPHA_SECREL .text
# CHECK-NEXT:   0x4 IMAGE_REL_ALPHA_SECTION .text
# CHECK-NEXT:   0x6 IMAGE_REL_ALPHA_SECREL fn1
# CHECK-NEXT: }
