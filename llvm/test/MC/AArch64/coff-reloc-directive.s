// RUN: llvm-mc -triple=aarch64-pc-windows-msvc -filetype=obj %s -o %t.obj
// RUN: llvm-readobj -r %t.obj | FileCheck %s

.text
.globl target
target:
  nop

.section .pdata,"dr"
  .long 0
  .reloc 0, IMAGE_REL_ARM64_ADDR32NB, target
  .long 4
  .reloc 4, IMAGE_REL_ARM64_SECREL, target
  .quad 0
  .reloc 8, IMAGE_REL_ARM64_ADDR64, target

// CHECK:      Relocations [
// CHECK-NEXT:   Section (4) .pdata {
// CHECK-NEXT:     0x0 IMAGE_REL_ARM64_ADDR32NB target
// CHECK-NEXT:     0x4 IMAGE_REL_ARM64_SECREL target
// CHECK-NEXT:     0x8 IMAGE_REL_ARM64_ADDR64 target
// CHECK-NEXT:   }
// CHECK-NEXT: ]
