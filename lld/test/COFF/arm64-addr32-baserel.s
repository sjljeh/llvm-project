# REQUIRES: aarch64
# RUN: split-file %s %t.dir

# 1. Verify IMAGE_REL_ARM64_ADDR32 emits a HIGHLOW base relocation.
# RUN: llvm-mc -triple=aarch64-windows-msvc -filetype=obj -o %t.addr32.obj %t.dir/addr32.s
# RUN: lld-link /machine:arm64 /dll /noentry /nodefaultlib /out:%t.addr32.dll %t.addr32.obj
# RUN: llvm-readobj --coff-basereloc %t.addr32.dll | FileCheck --check-prefix=BASEREL %s

# BASEREL: BaseReloc [
# BASEREL:   Entry {
# BASEREL:     Type: HIGHLOW
# BASEREL:   }
# BASEREL: ]

# 2. Verify misaligned ARM64 branch targets are rejected for BRANCH26/19/14.
# RUN: llvm-mc -triple=aarch64-windows-msvc -filetype=obj -o %t.br26.obj %t.dir/br26.s
# RUN: not lld-link /machine:arm64 /dll /noentry /nodefaultlib /out:%t.br26.dll %t.br26.obj 2>&1 \
# RUN:   | FileCheck --check-prefix=MISALIGNED %s

# RUN: llvm-mc -triple=aarch64-windows-msvc -filetype=obj -o %t.br19.obj %t.dir/br19.s
# RUN: not lld-link /machine:arm64 /dll /noentry /nodefaultlib /out:%t.br19.dll %t.br19.obj 2>&1 \
# RUN:   | FileCheck --check-prefix=MISALIGNED %s

# RUN: llvm-mc -triple=aarch64-windows-msvc -filetype=obj -o %t.br14.obj %t.dir/br14.s
# RUN: not lld-link /machine:arm64 /dll /noentry /nodefaultlib /out:%t.br14.dll %t.br14.obj 2>&1 \
# RUN:   | FileCheck --check-prefix=MISALIGNED %s

# MISALIGNED: branch relocation target at 0x{{[0-9a-f]+}} is not 4-byte aligned

#--- addr32.s
.text
.globl target
target:
  ret

.section .rdata,"dr"
.globl ptr32
ptr32:
  .long target

#--- br26.s
.text
.globl main
main:
  b unaligned_sym

.data
  .byte 0
.globl unaligned_sym
unaligned_sym:
  .byte 0

#--- br19.s
.text
.globl main
main:
  b.eq unaligned_sym

.data
  .byte 0
.globl unaligned_sym
unaligned_sym:
  .byte 0

#--- br14.s
.text
.globl main
main:
  tbz x0, #0, unaligned_sym

.data
  .byte 0
.globl unaligned_sym
unaligned_sym:
  .byte 0
