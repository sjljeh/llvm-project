# RUN: rm -rf %t && split-file %s %t
# RUN: llvm-mc -triple=riscv64-pc-windows-msvc -mattr=+c -filetype=obj %t/valid.s -o %t/valid.obj
# RUN: llvm-readobj --file-headers --relocs %t/valid.obj | FileCheck %s --check-prefix=RELOCS
# RUN: llvm-objdump -dr --no-show-raw-insn %t/valid.obj | FileCheck %s --check-prefix=DISASM

# Verify +relax never emits byte-deleting R_RISCV_RELAX or R_RISCV_ALIGN on COFF.
# RUN: llvm-mc -triple=riscv64-pc-windows-msvc -mattr=+c,+relax -filetype=obj %t/valid.s -o %t/relax.obj
# RUN: llvm-readobj --file-headers --relocs %t/relax.obj | FileCheck %s --check-prefix=RELOCS

# Verify obj2yaml <-> yaml2obj round-trip preserves PAIR and ADDEND metadata.
# RUN: obj2yaml %t/valid.obj > %t/valid.yaml
# RUN: yaml2obj %t/valid.yaml -o %t/roundtrip.obj
# RUN: llvm-readobj --file-headers --relocs %t/roundtrip.obj | FileCheck %s --check-prefix=RELOCS

# Verify diagnostics for prohibited cross-section RVC relocations, addend
# overflow, and cross-section %pcrel_lo.
# RUN: not llvm-mc -triple=riscv64-pc-windows-msvc -mattr=+c -filetype=obj %t/err_rvc.s -o /dev/null 2>&1 \
# RUN:   | FileCheck %s --check-prefix=ERR-RVC
# RUN: not llvm-mc -triple=riscv64-pc-windows-msvc -mattr=+c -filetype=obj %t/err_addend.s -o /dev/null 2>&1 \
# RUN:   | FileCheck %s --check-prefix=ERR-ADDEND
# RUN: not llvm-mc -triple=riscv64-pc-windows-msvc -mattr=+c -filetype=obj %t/err_xsec_pair.s -o /dev/null 2>&1 \
# RUN:   | FileCheck %s --check-prefix=ERR-XSEC-PAIR

# Verify quoted MSVC C++ and __vectorcall mangled symbols assemble cleanly in
# call, tail, and bare-symbol pseudo instructions.
# RUN: llvm-mc -triple=riscv64-pc-windows-msvc -mattr=+c -filetype=obj %t/quoted_syms.s -o %t/quoted_syms.obj
# RUN: llvm-readobj --relocs %t/quoted_syms.obj | FileCheck %s --check-prefix=QUOTED

# RELOCS:      Format: COFF-riscv64
# RELOCS-NEXT: Arch: riscv64
# RELOCS-NEXT: AddressSize: 64bit
# RELOCS:      Machine: IMAGE_FILE_MACHINE_RISCV64 (0x5064)

# RELOCS:      Section (1) .text {
# RELOCS-NEXT:   0x0 IMAGE_REL_RISCV64_ABSOLUTE ext_sym
# RELOCS-NEXT:   0x0 IMAGE_REL_RISCV64_TOKEN ext_sym
# RELOCS-NEXT:   0x0 IMAGE_REL_RISCV64_CALL ext_func
# RELOCS-NEXT:   0x8 IMAGE_REL_RISCV64_CALL ext_tail
# RELOCS-NEXT:   0x10 IMAGE_REL_RISCV64_PCREL32_I ext_sym
# RELOCS-NEXT:   0x18 IMAGE_REL_RISCV64_PCREL32_I ext_data
# RELOCS-NEXT:   0x20 IMAGE_REL_RISCV64_PCREL32_S ext_store
# RELOCS-NEXT:   0x28 IMAGE_REL_RISCV64_PCREL32_S ext_store_add
# RELOCS-NEXT:   0x30 IMAGE_REL_RISCV64_PCREL_HI20 ext_split
# RELOCS-NEXT:   0x36 IMAGE_REL_RISCV64_PCREL_LO12I ext_split
# RELOCS-NEXT:   0x36 IMAGE_REL_RISCV64_PAIR - (-6)
# RELOCS-NEXT:   0x3A IMAGE_REL_RISCV64_PCREL_HI20 ext_split_add
# RELOCS-NEXT:   0x3A IMAGE_REL_RISCV64_ADDEND - (2048)
# RELOCS-NEXT:   0x40 IMAGE_REL_RISCV64_PCREL_LO12I ext_split_add
# RELOCS-NEXT:   0x40 IMAGE_REL_RISCV64_PAIR - (-6)
# RELOCS-NEXT:   0x44 IMAGE_REL_RISCV64_PCREL_HI20 ext_split_s
# RELOCS-NEXT:   0x44 IMAGE_REL_RISCV64_ADDEND - (-4)
# RELOCS-NEXT:   0x4A IMAGE_REL_RISCV64_PCREL_LO12S ext_split_s
# RELOCS-NEXT:   0x4A IMAGE_REL_RISCV64_PAIR - (-6)
# RELOCS-NEXT:   0x4E IMAGE_REL_RISCV64_SECREL_HI20 tls_var
# RELOCS-NEXT:   0x52 IMAGE_REL_RISCV64_SECREL_HI20 tls_var
# RELOCS-NEXT:   0x52 IMAGE_REL_RISCV64_ADDEND - (2048)
# RELOCS-NEXT:   0x56 IMAGE_REL_RISCV64_SECREL_LO12I tls_var
# RELOCS-NEXT:   0x5A IMAGE_REL_RISCV64_SECREL_LO12S tls_var
# RELOCS-NEXT:   0x5E IMAGE_REL_RISCV64_JAL20 ext_jal
# RELOCS-NEXT:   0x62 IMAGE_REL_RISCV64_JAL20 ext_cj
# RELOCS-NEXT:   0x68 IMAGE_REL_RISCV64_JAL20 ext_cb
# RELOCS-NEXT:   0x6C IMAGE_REL_RISCV64_BRANCH12 ext_br
# RELOCS-NEXT: }

# RELOCS:      Section (4) .rdata {
# RELOCS-NEXT:   0x0 IMAGE_REL_RISCV64_ADDR64 ext_sym
# RELOCS-NEXT:   0x8 IMAGE_REL_RISCV64_ADDR32 ext_sym
# RELOCS-NEXT:   0xC IMAGE_REL_RISCV64_ADDR32NB ext_sym
# RELOCS-NEXT:   0x10 IMAGE_REL_RISCV64_ADDR32NB ext_sym
# RELOCS-NEXT:   0x14 IMAGE_REL_RISCV64_ADDR32NB ext_sym
# RELOCS-NEXT:   0x18 IMAGE_REL_RISCV64_REL32 ext_sym
# RELOCS-NEXT:   0x1C IMAGE_REL_RISCV64_SECTION ext_sym
# RELOCS-NEXT:   0x1E IMAGE_REL_RISCV64_SECREL ext_sym
# RELOCS-NEXT: }

# Verify split 32-bit in-place addend at the 0x800 carry boundary:
#   +2048 (0x800) => Hi20 = +1 (0x1), Lo12 = -2048 (0x800) so (1<<12) + (-2048) = +2048.
# DISASM:      10: auipc a0, 0x1
# DISASM-NEXT:     0000000000000010: IMAGE_REL_RISCV64_PCREL32_I ext_sym
# DISASM-NEXT: 14: addi a0, a0, -0x800
# DISASM:      28: auipc t0, 0x1
# DISASM-NEXT:     0000000000000028: IMAGE_REL_RISCV64_PCREL32_S ext_store_add
# DISASM-NEXT: 2c: sd a1, -0x800(t0)

# Verify split PCREL_HI20 + ADDEND keeps AUIPC imm20 = 0 and LO12I has low 12 bits (-0x800).
# DISASM:      3a: auipc t1, 0x0
# DISASM-NEXT:     000000000000003a: IMAGE_REL_RISCV64_PCREL_HI20 ext_split_add
# DISASM-NEXT:     000000000000003a: IMAGE_REL_RISCV64_ADDEND
# DISASM:      40: ld a1, -0x800(t1)
# DISASM-NEXT:     0000000000000040: IMAGE_REL_RISCV64_PCREL_LO12I ext_split_add
# DISASM-NEXT:     0000000000000040: IMAGE_REL_RISCV64_PAIR

# Verify RVC cross-section branches relax to 32-bit JAL, while local RVC branches stay 16-bit.
# DISASM:      62: j 0x62
# DISASM-NEXT:     0000000000000062: IMAGE_REL_RISCV64_JAL20 ext_cj
# DISASM-NEXT: 66: bnez a0, 0x6c
# DISASM-NEXT: 68: j 0x68
# DISASM-NEXT:     0000000000000068: IMAGE_REL_RISCV64_JAL20 ext_cb
# DISASM-NEXT: 6c: beq a0, a1, 0x6c
# DISASM-NEXT:     000000000000006c: IMAGE_REL_RISCV64_BRANCH12 ext_br
# DISASM-NEXT: 70: beqz a0, 0x74 <test_relocs+0x74>
# DISASM-NEXT: 72: j 0x74 <test_relocs+0x74>

# ERR-RVC: cross-section compressed branch/jump relocations are unsupported on COFF targets
# ERR-ADDEND: RISC-V COFF relocation addend out of range
# ERR-XSEC-PAIR: %pcrel_lo must be in the same section as its paired %pcrel_hi

# QUOTED:      Section (1) .text {
# QUOTED-NEXT:   0x0 IMAGE_REL_RISCV64_CALL ??1BadDtor@@QEAA@XZ
# QUOTED-NEXT:   0x8 IMAGE_REL_RISCV64_CALL ext_vec_callee@@0
# QUOTED-NEXT:   0x10 IMAGE_REL_RISCV64_CALL ??0Ctor@@QEAA@XZ
# QUOTED-NEXT:   0x18 IMAGE_REL_RISCV64_PCREL32_I ??_7Foo@@6B@
# QUOTED-NEXT:   0x20 IMAGE_REL_RISCV64_PCREL32_I ?g_val@@3HA
# QUOTED-NEXT:   0x28 IMAGE_REL_RISCV64_PCREL32_S ?g_val@@3HA
# QUOTED-NEXT:   0x30 IMAGE_REL_RISCV64_CALL ??_9Foo@@$BA@AA
# QUOTED-NEXT:   0x38 IMAGE_REL_RISCV64_CALL ??0TailReg@@QEAA@XZ
# QUOTED-NEXT: }

#--- valid.s
  .text
  .globl test_relocs
test_relocs:
  # Tier 1: adjacent 8-byte compound CALL and PCREL32_I / PCREL32_S
  call ext_func
  tail ext_tail
  lla  a0, ext_sym + 2048
  ld   a1, ext_data
  sd   a1, ext_store, t0
.Ladj_s:
  auipc t0, %pcrel_hi(ext_store_add + 2048)
  sd    a1, %pcrel_lo(.Ladj_s)(t0)

  # Tier 2: split PCREL_HI20 (+ ADDEND when A != 0) & PCREL_LO12I/S + PAIR
.Lsplit0:
  auipc t0, %pcrel_hi(ext_split)
  nop
  addi  a0, t0, %pcrel_lo(.Lsplit0)

.Lsplit1:
  auipc t1, %pcrel_hi(ext_split_add + 2048)
  nop
  ld    a1, %pcrel_lo(.Lsplit1)(t1)

.Lsplit2:
  auipc t2, %pcrel_hi(ext_split_s - 4)
  nop
  sd    a1, %pcrel_lo(.Lsplit2)(t2)

  # Section-relative TLS (SECREL_HI20 + optional ADDEND, SECREL_LO12I/S)
  lui   t0, %secrel_hi(tls_var)
  lui   t1, %secrel_hi(tls_var + 2048)
  addi  a0, t0, %secrel_lo(tls_var)
  sd    a0, %secrel_lo(tls_var + 16)(t1)

  # Direct JAL20, RVC cross-section relaxation to 32-bit, exact BRANCH12, local RVC
  jal   ra, ext_jal
  c.j   ext_cj
  c.beqz a0, ext_cb
  .option exact
  beq   a0, a1, ext_br
  .option noexact
  c.beqz a0, .Llocal
  c.j   .Llocal
.Llocal:
  c.jr  ra

  # Metadata/CLR relocations via .reloc
  .reloc 0, IMAGE_REL_RISCV64_ABSOLUTE, ext_sym
  .reloc 0, IMAGE_REL_RISCV64_TOKEN, ext_sym

  .section .rdata,"dr"
  .quad ext_sym
  .word ext_sym
  .rva  ext_sym
  .word ext_sym@IMGREL
  .word %imgrel(ext_sym)
  .word ext_sym - .
  .secidx ext_sym
  .secrel32 ext_sym

#--- err_rvc.s
  .text
  .option exact
  c.j ext_undef

#--- err_addend.s
  .text
.Lbig:
  auipc t0, %pcrel_hi(ext_undef + 0x100000000)
  nop
  addi  a0, t0, %pcrel_lo(.Lbig)

#--- err_xsec_pair.s
  .section .data,"dw"
  .globl ext_var
ext_var:
  .quad 42

  .section .text$1,"xr"
  .globl fn1
fn1:
  .space 32
.Lhi_in_sec1:
  auipc a0, %pcrel_hi(ext_var)
  ret

  .section .text$2,"xr"
  .globl fn2
fn2:
  addi a0, a0, %pcrel_lo(.Lhi_in_sec1)
  ret

#--- quoted_syms.s
  .text
  .globl test_quoted
test_quoted:
  call "??1BadDtor@@QEAA@XZ"
  call "ext_vec_callee@@0"
  call t0, "??0Ctor@@QEAA@XZ"
  lla  a0, "??_7Foo@@6B@"
  ld   a1, "?g_val@@3HA"
  sd   a1, "?g_val@@3HA", t0
  tail "??_9Foo@@$BA@AA"
  tail "??0TailReg@@QEAA@XZ", t1
