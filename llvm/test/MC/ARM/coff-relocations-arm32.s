// RUN: llvm-mc -triple armv7-windows-msvc -mattr=-noarm -filetype=obj %s -o %t.obj
// RUN: llvm-readobj -r %t.obj | FileCheck %s
// RUN: llvm-objdump -d --triple=armv7-windows-msvc %t.obj | FileCheck %s --check-prefix=DISASM

  .text
  .arm
  .global arm32_relocs
arm32_relocs:
  movw r0, :lower16:ext_sym
  movt r0, :upper16:ext_sym
  b ext_sym
  bl ext_sym
  blx ext_sym
  .reloc 0, IMAGE_REL_ARM_BRANCH11, ext_sym
  .reloc 4, IMAGE_REL_ARM_BLX11, ext_sym
  .reloc 8, IMAGE_REL_ARM_MOV32A, ext_sym
  .reloc 12, IMAGE_REL_ARM_BRANCH24, ext_sym
  .reloc 16, IMAGE_REL_ARM_BLX24, ext_sym
  bx lr

// CHECK:      Relocations [
// CHECK-NEXT:   Section (1) .text {
// CHECK-NEXT:     0x0 IMAGE_REL_ARM_BRANCH11 ext_sym
// CHECK-NEXT:     0x4 IMAGE_REL_ARM_BLX11 ext_sym
// CHECK-NEXT:     0x8 IMAGE_REL_ARM_MOV32A ext_sym
// CHECK-NEXT:     0xC IMAGE_REL_ARM_BRANCH24 ext_sym
// CHECK-NEXT:     0x10 IMAGE_REL_ARM_BLX24 ext_sym
// CHECK-NEXT:     0x0 IMAGE_REL_ARM_MOV32A ext_sym
// CHECK-NEXT:     0x8 IMAGE_REL_ARM_BRANCH24 ext_sym
// CHECK-NEXT:     0xC IMAGE_REL_ARM_BRANCH24 ext_sym
// CHECK-NEXT:     0x10 IMAGE_REL_ARM_BLX24 ext_sym
// CHECK-NEXT:   }
// CHECK-NEXT: ]

// DISASM:      0: e3000000 movw r0, #0
// DISASM-NEXT: 4: e3400000 movt r0, #0
// DISASM-NEXT: 8: ea000000 b
// DISASM-NEXT: c: eb000000 bl
// DISASM-NEXT: 10: fa000000 blx
