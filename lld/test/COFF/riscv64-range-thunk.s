# REQUIRES: riscv
# RUN: rm -rf %t && split-file %s %t
# RUN: llvm-mc -filetype=obj -triple=riscv64-pc-windows-msvc %t/valid.s -o %t/valid.obj
# RUN: lld-link /machine:riscv64 /entry:main /subsystem:console /verbose /out:%t/valid.exe %t/valid.obj 2>&1 | FileCheck %s --check-prefix=VERBOSE
# RUN: llvm-objdump --no-print-imm-hex -d %t/valid.exe | FileCheck %s --check-prefix=DISASM
# RUN: llvm-readobj --coff-basereloc %t/valid.exe | FileCheck %s --check-prefix=BASEREL

# Verify odd-aligned JAL20 target > 1 MiB away is never hidden behind a range
# extension thunk and cleanly reports an alignment error.
# RUN: llvm-mc -filetype=obj -triple=riscv64-pc-windows-msvc %t/odd_far.s -o %t/odd_far.obj
# RUN: not lld-link /machine:riscv64 /entry:main /subsystem:console /out:%t/odd_far.exe %t/odd_far.obj 2>&1 | FileCheck %s --check-prefix=ODD-ERR

# VERBOSE: Added 2 thunks with margin {{.*}} in 1 passes

# Verify JAL20 (> +/-1 MiB) is redirected to RangeExtensionThunkRISCV64:
#   auipc t2, %pcrel_hi(Target)
#   addi  t2, t2, %pcrel_lo(Target)
#   jr    t2
# DISASM:      0000000140001000 <.text>:
# DISASM-NEXT: 140001000: {{.*}} jal 0x14000100c
# DISASM-NEXT: 140001004: {{.*}} j 0x140001018
# DISASM-NEXT: 140001008: {{.*}} ret
# Thunk 1 -> far_func at 0x140141024 (delta = 0x140018 => hi20=0x140=320, lo12=24):
# DISASM-NEXT: 14000100c: {{.*}} auipc t2, 320
# DISASM-NEXT: 140001010: {{.*}} addi t2, t2, 24
# DISASM-NEXT: 140001014: {{.*}} jr t2
# Thunk 2 -> far_func2 at 0x140141028 (delta = 0x140010 => hi20=0x140=320, lo12=16):
# DISASM-NEXT: 140001018: {{.*}} auipc t2, 320
# DISASM-NEXT: 14000101c: {{.*}} addi t2, t2, 16
# DISASM-NEXT: 140001020: {{.*}} jr t2
# DISASM:      140141024: {{.*}} ret
# DISASM-NEXT: 140141028: {{.*}} ret

# Zero base relocations in .text (HVCI invariant).
# BASEREL:      BaseReloc [
# BASEREL-NEXT: ]

# ODD-ERR: error: RISC-V JAL20 relocation is not 2-byte aligned

#--- valid.s
  .option norvc
  .text
  .globl main
main:
  jal ra, far_func
  jal zero, far_func2
  ret

  .section .text$a,"xr"
  .space 0x140000

  .section .text$b,"xr"
  .globl far_func
far_func:
  ret
  .globl far_func2
far_func2:
  ret

#--- odd_far.s
  .option norvc
  .section .text$1,"xr"
  .globl main
main:
  jal ra, valid_far
  jal ra, odd_far_target
  ret
  .space 0x140000

  .section .text$2,"xr"
  .globl valid_far
valid_far:
  ret
  .byte 0
  .globl odd_far_target
odd_far_target:
  ret
