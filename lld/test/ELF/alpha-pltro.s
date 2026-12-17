# REQUIRES: alpha
# RUN: rm -rf %t && split-file %s %t

# Build shared library and main executable for OpenBSD Alpha.
# RUN: llvm-mc -triple=alpha-unknown-openbsd -filetype=obj %t/lib.s -o %t/lib-obsd.o
# RUN: ld.lld -m elf64alpha_obsd -shared -soname=libfoo.so -o %t/libfoo-obsd.so %t/lib-obsd.o
# RUN: llvm-mc -triple=alpha-unknown-openbsd -filetype=obj %t/main.s -o %t/main-obsd.o
# RUN: ld.lld -m elf64alpha_obsd -o %t/main-obsd %t/main-obsd.o %t/libfoo-obsd.so
# RUN: llvm-readobj --sections --dynamic-table --relocations %t/main-obsd \
# RUN:   | FileCheck %s --check-prefix=META
# RUN: llvm-objdump -d --no-show-raw-insn -j .plt %t/main-obsd \
# RUN:   | FileCheck %s --check-prefix=PLT

# Build shared library and main executable for Linux Alpha.
# RUN: llvm-mc -triple=alpha-unknown-linux-gnu -filetype=obj %t/lib.s -o %t/lib-linux.o
# RUN: ld.lld -shared -soname=libfoo.so -o %t/libfoo-linux.so %t/lib-linux.o
# RUN: llvm-mc -triple=alpha-unknown-linux-gnu -filetype=obj %t/main.s -o %t/main-linux.o
# RUN: ld.lld -o %t/main-linux %t/main-linux.o %t/libfoo-linux.so
# RUN: llvm-readobj --sections --dynamic-table --relocations %t/main-linux \
# RUN:   | FileCheck %s --check-prefix=META
# RUN: llvm-objdump -d --no-show-raw-insn -j .plt %t/main-linux \
# RUN:   | FileCheck %s --check-prefix=PLT

# Verify secure read-only .plt (36-byte header + 2 * 4-byte entries = 0x2C bytes,
# SHF_ALLOC | SHF_EXECINSTR without SHF_WRITE), DT_ALPHA_PLTRO = 1, and
# .rela.plt R_ALPHA_JMP_SLOT relocations targeting .got.plt.
# META:      Name: .plt
# META-NEXT: Type: SHT_PROGBITS
# META-NEXT: Flags [
# META-NEXT:   SHF_ALLOC
# META-NEXT:   SHF_EXECINSTR
# META-NEXT: ]
# META:      Size: 44
# META:      DynamicSection [
# META-DAG:    0x0000000070000000 ALPHA_PLTRO 0x1
# META-DAG:    PLTRELSZ 48 (bytes)
# META-DAG:    PLTREL RELA
# META-DAG:    PLTGOT 0x{{[0-9a-f]+}}
# META:      Section ({{[0-9]+}}) .rela.plt {
# META-NEXT:   0x{{[0-9a-f]+}} R_ALPHA_JMP_SLOT foo 0x0
# META-NEXT:   0x{{[0-9a-f]+}} R_ALPHA_JMP_SLOT bar 0x0
# META-NEXT: }

# Verify 36-byte Alpha secure PLT header + 4-byte PLT entries:
#   +0x00: subq   $27, $28, $25
#   +0x04: ldah   $28, hi($28)
#   +0x08: s4subq $25, $25, $25
#   +0x0c: lda    $28, lo($28)
#   +0x10: ldq    $27, 0($28)
#   +0x14: addq   $25, $25, $25
#   +0x18: ldq    $28, 8($28)
#   +0x1c: jmp    $31, ($27), 0
#   +0x20: br     $28, .plt
#   +0x24: br     $31, .plt+32   (entry 0: foo)
#   +0x28: br     $31, .plt+32   (entry 1: bar)
# PLT:      Disassembly of section .plt:
# PLT:      subq $27,$28,$25
# PLT-NEXT: ldah $28,{{.*}}($28)
# PLT-NEXT: s4subq $25,$25,$25
# PLT-NEXT: lda $28,{{.*}}($28)
# PLT-NEXT: ldq $27,0x0($28)
# PLT-NEXT: addq $25,$25,$25
# PLT-NEXT: ldq $28,0x8($28)
# PLT-NEXT: jmp $31,($27),0x0
# PLT-NEXT: br $28,-0x9
# PLT-NEXT: br $31,-0x2
# PLT-NEXT: br $31,-0x3

#--- lib.s
.text
.globl foo
.type foo,@function
foo:
  lda $0, 1($31)
  ret
.size foo,.-foo

.globl bar
.type bar,@function
bar:
  lda $0, 2($31)
  ret
.size bar,.-bar

#--- main.s
.text
.globl _start
.globl __start
.type _start,@function
_start:
__start:
  ldah $29, 0($27) !gpdisp!1
  lda  $29, 0($29) !gpdisp!1
  ldq  $27, foo($29) !literal!2
  jsr  $26, ($27), 0 !lituse_jsr!2
  ldq  $27, bar($29) !literal!3
  jsr  $26, ($27), 0 !lituse_jsr!3
  ret
.size _start,.-_start
