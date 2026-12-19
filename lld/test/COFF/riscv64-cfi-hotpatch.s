# REQUIRES: riscv
# RUN: llvm-mc -filetype=obj -triple=riscv64-pc-windows-msvc -mattr=+c %s -o %t.obj

# Verify /forwardcficompat emits IMAGE_DLL_CHARACTERISTICS_EX_FORWARD_CFI_COMPAT (0x40).
# RUN: lld-link /machine:riscv64 /entry:main /subsystem:console /forwardcficompat /out:%t.fwd.exe %t.obj
# RUN: llvm-readobj --coff-debug-directory %t.fwd.exe | FileCheck %s --check-prefix=FWD-ONLY

# Verify /forwardcficompat:no disables EX_FORWARD_CFI_COMPAT.
# RUN: lld-link /machine:riscv64 /entry:main /subsystem:console /forwardcficompat /forwardcficompat:no /out:%t.nofwd.exe %t.obj
# RUN: llvm-readobj --coff-debug-directory %t.nofwd.exe | FileCheck %s --check-prefix=NO-FWD

# Verify bare /functionpadmin defaults to 8 bytes on RISCV64, combines with
# /hotpatchcompatible + /cetcompat + /forwardcficompat (0xC1), and fills
# pre-entry hotpatch slots and code gaps with nop (0x00000013) / c.nop (0x0001).
# RUN: lld-link /machine:riscv64 /entry:main /subsystem:console /opt:noref /cetcompat /forwardcficompat /hotpatchcompatible /functionpadmin /out:%t.hp.exe %t.obj
# RUN: llvm-readobj --coff-debug-directory %t.hp.exe | FileCheck %s --check-prefix=ALL-EX
# RUN: llvm-objdump -s -j .text %t.hp.exe | FileCheck %s --check-prefix=HP-BYTES
# RUN: llvm-objdump --no-print-imm-hex -d %t.hp.exe | FileCheck %s --check-prefix=HP-DISASM

# Verify /hotpatchcompatible rejects /functionpadmin:6 on RISCV64 (requires >= 8).
# RUN: not lld-link /machine:riscv64 /entry:main /subsystem:console /hotpatchcompatible /functionpadmin:6 /out:%t.err.exe %t.obj 2>&1 | FileCheck %s --check-prefix=HP-ERR

# FWD-ONLY:      Type: ExtendedDLLCharacteristics (0x14)
# FWD-ONLY:      ExtendedCharacteristics [ (0x40)
# FWD-ONLY-NEXT:   IMAGE_DLL_CHARACTERISTICS_EX_FORWARD_CFI_COMPAT (0x40)
# FWD-ONLY-NEXT: ]

# NO-FWD-NOT: IMAGE_DLL_CHARACTERISTICS_EX_FORWARD_CFI_COMPAT

# ALL-EX:      Type: ExtendedDLLCharacteristics (0x14)
# ALL-EX:      ExtendedCharacteristics [ (0xC1)
# ALL-EX-NEXT:   IMAGE_DLL_CHARACTERISTICS_EX_CET_COMPAT (0x1)
# ALL-EX-NEXT:   IMAGE_DLL_CHARACTERISTICS_EX_FORWARD_CFI_COMPAT (0x40)
# ALL-EX-NEXT:   IMAGE_DLL_CHARACTERISTICS_EX_HOTPATCH_COMPATIBLE (0x80)
# ALL-EX-NEXT: ]

# First chunk (main, 2-byte c.jr ra = 0x8082) starts at +0x08 after 8-byte
# nop; nop pre-entry slot (13000000 13000000). Following 2-byte gap gets c.nop
# (0100) then 8-byte nop; nop pre-entry slot before helper (4-byte aligned at +0x14).
# HP-BYTES:      Contents of section .text:
# HP-BYTES-NEXT: 140001000 13000000 13000000 82800100 13000000
# HP-BYTES-NEXT: 140001010 13000000 8280

# HP-DISASM:      140001000: {{.*}} nop
# HP-DISASM-NEXT: 140001004: {{.*}} nop
# HP-DISASM-NEXT: 140001008: {{.*}} ret
# HP-DISASM-NEXT: 14000100a: {{.*}} nop
# HP-DISASM-NEXT: 14000100c: {{.*}} nop
# HP-DISASM-NEXT: 140001010: {{.*}} nop
# HP-DISASM-NEXT: 140001014: {{.*}} ret

# HP-ERR: error: /hotpatchcompatible: requires at least 8 bytes of /functionpadmin

  .section .text$1,"xr"
  .p2align 2
  .globl main
main:
  c.jr ra

  .section .text$2,"xr"
  .p2align 2
  .globl helper
helper:
  c.jr ra
