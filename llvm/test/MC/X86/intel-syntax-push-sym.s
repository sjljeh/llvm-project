# RUN: llvm-mc -triple i386-pc-windows-msvc -x86-asm-syntax=intel -filetype=obj %s -o %t32.o
# RUN: llvm-readobj --relocations %t32.o | FileCheck %s --check-prefix=RELOC32
# RUN: llvm-mc -triple x86_64-pc-windows-msvc -x86-asm-syntax=intel -filetype=obj %s -o %t64.o
# RUN: llvm-readobj --relocations %t64.o | FileCheck %s --check-prefix=RELOC64

.intel_syntax noprefix
.text
target:
  push offset target

# RELOC32: IMAGE_REL_I386_DIR32
# RELOC64: IMAGE_REL_AMD64_ADDR32
