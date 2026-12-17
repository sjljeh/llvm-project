# REQUIRES: alpha-registered-target
# RUN: llvm-mc -triple=alpha64-pc-windows-msvc -filetype=obj %s -o - | llvm-readobj --file-headers - | FileCheck %s --check-prefix=ALPHA64
# RUN: llvm-mc -triple=alpha-pc-windows-msvc -filetype=obj %s -o - | llvm-readobj --file-headers - | FileCheck %s --check-prefix=ALPHA32

.text
.globl start
start:
  ret

# ALPHA64: Format: COFF-Alpha64
# ALPHA64: Arch: alpha
# ALPHA64: AddressSize: 64bit
# ALPHA64: Machine: IMAGE_FILE_MACHINE_ALPHA64 (0x284)

# ALPHA32: Format: COFF-Alpha
# ALPHA32: Arch: alpha32
# ALPHA32: AddressSize: 32bit
# ALPHA32: Machine: IMAGE_FILE_MACHINE_ALPHA (0x184)
