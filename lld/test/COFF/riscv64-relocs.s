# REQUIRES: riscv
# RUN: rm -rf %t && split-file %s %t
# RUN: llvm-mc -filetype=obj -triple=riscv64-pc-windows-msvc %t/main.s -o %t/main.obj
# RUN: llvm-mc -filetype=obj -triple=riscv64-pc-windows-msvc %t/defs.s -o %t/defs.obj
# RUN: lld-link /machine:riscv64 /entry:main /subsystem:console /opt:noref /out:%t/main.exe %t/main.obj %t/defs.obj
# RUN: llvm-readobj --file-headers --coff-basereloc %t/main.exe | FileCheck %s --check-prefix=HDR
# RUN: llvm-objdump --no-print-imm-hex -d %t/main.exe | FileCheck %s --check-prefix=DISASM
# RUN: llvm-objdump -s -j .rdata %t/main.exe | FileCheck %s --check-prefix=RDATA

# Test IMAGE_REL_RISCV64_ADDR32 rejection in relocatable LAA/HIGH_ENTROPY_VA
# images, acceptance with /largeaddressaware:no or /fixed at 32-bit ImageBase,
# and overflow diagnostic with default 64-bit ImageBase.
# RUN: llvm-mc -filetype=obj -triple=riscv64-pc-windows-msvc %t/addr32.s -o %t/addr32.obj
# RUN: not lld-link /machine:riscv64 /entry:main /subsystem:console /base:0x10000000 /out:%t/addr32-laa.exe %t/addr32.obj 2>&1 | FileCheck %s --check-prefix=ADDR32-LAA
# RUN: not lld-link /machine:riscv64 /entry:main /subsystem:console /base:0x10000000 /largeaddressaware:no /highentropyva /out:%t/addr32-heva.exe %t/addr32.obj 2>&1 | FileCheck %s --check-prefix=ADDR32-LAA
# RUN: lld-link /machine:riscv64 /entry:main /subsystem:console /base:0x10000000 /largeaddressaware:no /out:%t/addr32.exe %t/addr32.obj
# RUN: llvm-readobj --coff-basereloc %t/addr32.exe | FileCheck %s --check-prefix=ADDR32-BR
# RUN: lld-link /machine:riscv64 /entry:main /subsystem:console /base:0x10000000 /fixed /out:%t/addr32-fixed.exe %t/addr32.obj
# RUN: llvm-readobj --coff-basereloc %t/addr32-fixed.exe | FileCheck %s --check-prefix=ADDR32-FIXED
# RUN: not lld-link /machine:riscv64 /entry:main /subsystem:console /fixed /out:%t/addr32-err.exe %t/addr32.obj 2>&1 | FileCheck %s --check-prefix=ADDR32-ERR

# Test /opt:icf with split PCREL_HI20+ADDEND and PCREL_LO12I+PAIR metadata records.
# RUN: llvm-mc -filetype=obj -triple=riscv64-pc-windows-msvc %t/icf.s -o %t/icf.obj
# RUN: lld-link /machine:riscv64 /entry:main /subsystem:console /opt:ref /opt:icf /verbose /out:%t/icf.exe %t/icf.obj 2>&1 | FileCheck %s --check-prefix=ICF

# HDR:      Machine: IMAGE_FILE_MACHINE_RISCV64 (0x5064)
# HDR:      Magic: 0x20B
# HDR:      ImageBase: 0x140000000
# HDR-NEXT: SectionAlignment: 4096
# HDR-NEXT: FileAlignment: 512
# HDR-NEXT: MajorOperatingSystemVersion: 10
# HDR-NEXT: MinorOperatingSystemVersion: 0
# HDR:      MajorSubsystemVersion: 10
# HDR-NEXT: MinorSubsystemVersion: 0
# HDR:      Characteristics [
# HDR-DAG:    IMAGE_DLL_CHARACTERISTICS_DYNAMIC_BASE
# HDR-DAG:    IMAGE_DLL_CHARACTERISTICS_HIGH_ENTROPY_VA
# HDR-DAG:    IMAGE_DLL_CHARACTERISTICS_NX_COMPAT
# HDR-DAG:    IMAGE_DLL_CHARACTERISTICS_TERMINAL_SERVER_AWARE
# HDR:      ]
# Verify DIR64-only base relocations in .data and ZERO base relocations in .text (0x1000).
# HDR:      BaseReloc [
# HDR-NOT:    Page RVA: 0x1000
# HDR:        Entry {
# HDR-NEXT:     Type: DIR64
# HDR-NEXT:     Address: 0x3000
# HDR-NEXT:   }
# HDR-NOT:    Type: HIGHLOW
# HDR:      ]

# Verify exact patched instructions in .text (starting at 0x140001000).
# DISASM:      0000000140001000 <.text>:
# CALL / tail CALL to callee_func (0x140001080):
# DISASM:      140001000: {{.*}} auipc ra, 0
# DISASM-NEXT: 140001004: {{.*}} jalr {{.*}}128(ra)
# PCREL32_I lla a0, target_data + 0 (data at 0x140003010 => delta = 0x2008 => hi20=2, lo12=8):
# DISASM-NEXT: 140001008: {{.*}} auipc a0, 2
# DISASM-NEXT: 14000100c: {{.*}} addi a0, a0, 8
# PCREL32_I lla a1, target_data + 2048 (0x140003810 => delta = 0x2800 => hi20=3, lo12=-2048):
# DISASM-NEXT: 140001010: {{.*}} auipc a1, 3
# DISASM-NEXT: 140001014: {{.*}} addi a1, a1, -2048
# PCREL32_S sd a0, target_data + 2048, t0 (0x140003810, P=0x140001018 => delta = 0x27f8 => hi20=2, lo12=2040):
# DISASM-NEXT: 140001018: {{.*}} auipc t0, 2
# DISASM-NEXT: 14000101c: {{.*}} sd a0, 2040(t0)
# Split PCREL_HI20+ADDEND(2048) + nop + PCREL_LO12I+PAIR(-8) (P_hi=0x140001020, target=0x140003810 => delta=0x27f0 => hi20=2, lo12=2032):
# DISASM-NEXT: 140001020: {{.*}} auipc t1, 2
# DISASM-NEXT: 140001024: {{.*}} nop
# DISASM-NEXT: 140001028: {{.*}} addi t1, t1, 2032
# Split PCREL_HI20+ADDEND(2048) + nop + PCREL_LO12S+PAIR(-8) (P_hi=0x14000102c, target=0x140003810 => delta=0x27e4 => hi20=2, lo12=2020):
# DISASM-NEXT: 14000102c: {{.*}} auipc t2, 2
# DISASM-NEXT: 140001030: {{.*}} nop
# DISASM-NEXT: 140001034: {{.*}} sd a1, 2020(t2)
# SECREL_HI20 + SECREL_LO12I for tls_var (offset 0x10 in .tls):
# DISASM-NEXT: 140001038: {{.*}} lui t3, 0
# DISASM-NEXT: 14000103c: {{.*}} addi t3, t3, 16
# SECREL_HI20+ADDEND(2048) + SECREL_LO12S for tls_var + 2048 (offset 0x810 => hi20=1, lo12=-2032):
# DISASM-NEXT: 140001040: {{.*}} lui t4, 1
# DISASM-NEXT: 140001044: {{.*}} sd a0, -2032(t4)
# BRANCH12 to callee_func (0x140001080):
# DISASM-NEXT: 140001048: {{.*}} beq a0, a1, 0x140001080
# JAL20 to callee_func (0x140001080):
# DISASM-NEXT: 14000104c: {{.*}} j 0x140001080

# RDATA: Contents of section .rdata:
# ADDR32NB (target_data RVA = 0x3010), REL32 (0x3010 - 0x2004 = 0x100c), SECTION (.data = 3) + pad, SECREL (0x10), TOKEN (0x06000001)
# RDATA-NEXT: 140002000 10300000 0c100000 03000000 10000000
# RDATA-NEXT: 140002010 01000006

# ADDR32-LAA: error: IMAGE_REL_RISCV64_ADDR32 relocation to 'main' in {{.*}} is invalid without /largeaddressaware:no
# ADDR32-BR: Type: HIGHLOW
# ADDR32-FIXED:      BaseReloc [
# ADDR32-FIXED-NEXT: ]
# ADDR32-ERR: error: IMAGE_REL_RISCV64_ADDR32 relocation to 'main' in {{.*}} is out of range

# ICF:      Selected icf_fn1
# ICF-NEXT:   Removed icf_fn2
# ICF-NOT:  Removed icf_fn3

#--- main.s
  .option norvc
  .text
  .globl main
main:
  # 0x00: CALL
  call callee_func
  # 0x08: PCREL32_I (+0)
  lla a0, target_data
  # 0x10: PCREL32_I (+2048 carry boundary)
  lla a1, target_data + 2048
  # 0x18: PCREL32_S (+2048)
  sd a0, target_data + 2048, t0
  # 0x20: Split PCREL_HI20 + ADDEND(2048) & PCREL_LO12I + PAIR
.Lhi1:
  auipc t1, %pcrel_hi(target_data + 2048)
  nop
  addi t1, t1, %pcrel_lo(.Lhi1)
  # 0x2c: Split PCREL_HI20 + ADDEND(2048) & PCREL_LO12S + PAIR
.Lhi2:
  auipc t2, %pcrel_hi(target_data + 2048)
  nop
  sd a1, %pcrel_lo(.Lhi2)(t2)
  # 0x38: SECREL_HI20 & SECREL_LO12I (+0)
  lui t3, %secrel_hi(tls_var)
  addi t3, t3, %secrel_lo(tls_var)
  # 0x40: SECREL_HI20 + ADDEND(2048) & SECREL_LO12S (+2048 carry boundary)
  lui t4, %secrel_hi(tls_var + 2048)
  sd a0, %secrel_lo(tls_var + 2048)(t4)
  # 0x48: BRANCH12 (use .option exact so MC emits BRANCH12 directly)
  .option push
  .option exact
  beq a0, a1, callee_func
  .option pop
  # 0x4c: JAL20
  jal zero, callee_func
  .space 0x30

  .section .rdata,"dr"
  .word %imgrel(target_data)
  .word target_data - .
  .secidx target_data
  .short 0
  .secrel32 target_data
  .reloc ., IMAGE_REL_RISCV64_TOKEN, clr_tok
  .word 0

  .section .data,"dw"
  .globl data_ptr
data_ptr:
  .quad target_data
  .quad 0

#--- defs.s
  .option norvc
  .text
  .globl callee_func
callee_func:
  ret

  .section .data,"dw"
  .globl target_data
target_data:
  .quad 0x1122334455667788

  .section .tls$,"dw"
  .space 16
  .globl tls_var
tls_var:
  .quad 0xdeadbeef

  .globl clr_tok
  clr_tok = 0x06000001

#--- addr32.s
  .option norvc
  .text
  .globl main
main:
  ret
  .section .data,"dw"
  .word main

#--- icf.s
  .option norvc
  .section .data,"dw"
  .globl shared_sym
shared_sym:
  .space 8192

  .section .text,"xr",one_only,icf_fn1
  .globl icf_fn1
icf_fn1:
.L1:
  auipc a0, %pcrel_hi(shared_sym + 2048)
  nop
  addi a0, a0, %pcrel_lo(.L1)
  ret

  .section .text,"xr",one_only,icf_fn2
  .globl icf_fn2
icf_fn2:
.L2:
  auipc a0, %pcrel_hi(shared_sym + 2048)
  nop
  addi a0, a0, %pcrel_lo(.L2)
  ret

  .section .text,"xr",one_only,icf_fn3
  .globl icf_fn3
icf_fn3:
.L3:
  auipc a0, %pcrel_hi(shared_sym + 4096)
  nop
  addi a0, a0, %pcrel_lo(.L3)
  ret

  .section .text,"xr",one_only,main
  .globl main
main:
  call icf_fn1
  call icf_fn2
  call icf_fn3
  ret
