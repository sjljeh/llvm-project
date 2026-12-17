# RUN: llvm-mc -triple=alpha64-pc-windows-msvc -filetype=obj %s -o - | llvm-readobj --file-headers - | FileCheck %s

.text
.globl start
start:
  .byte 0

# CHECK: Format: COFF-Alpha64
# CHECK: Arch: alpha
# CHECK: Machine: IMAGE_FILE_MACHINE_ALPHA64 (0x284)
