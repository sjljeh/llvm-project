// RUN: llvm-mc -triple=ia64-unknown-linux-gnu -filetype=obj %s -o %t.elf.o
// RUN: llvm-objdump -d %t.elf.o | FileCheck --check-prefix=DISASM %s
// RUN: llvm-ias -N so -F COFF32_PLUS -o %t.coff.obj %s
// RUN: llvm-objdump -d %t.coff.obj | FileCheck --check-prefix=DISASM %s
// RUN: llvm-ias -N so -F ELF64 -o %t.ias.o %s
// RUN: cmp %t.elf.o %t.ias.o

// Verify exact Form I12 (dep.z r1 = r2, pos6, len6) raw 16-byte bundle
// encoding, disassembly, and ELF/COFF llvm-ias round-tripping.
//
// Intel Itanium Architecture SDM Vol. 3:
//   Form I12: op=5 [40:37], 0 [36], x2=1 [35:34], x=1 [33],
//             len6d=(len-1) [32:27], y=0 [26], cpos6c=(63-pos) [25:20],
//             r2 [19:13], r1 [12:6], qp [5:0]
//   dep.z r15 = r32, 3, 3 => 0x0a613c403c0

// DISASM: 03 00 00 00 01 00 f0 00 f1 84 29 c0 f1 f8 01 53
// DISASM: dep.z r15 = r32, 0x3, 0x3
// DISASM: dep.z r14 = r15, 0x0, 0x1
// DISASM: 03 00 00 00 01 00 e0 78 00 80 29 c0 f1 f8 fd 53
// DISASM: dep.z r14 = r15, 0x3f, 0x1
// DISASM: dep.z r14 = r15, 0x0, 0x40
// DISASM: 09 00 00 00 01 00 00 00 00 02 00 c3 f1 e0 09 53
// DISASM: (p6) dep.z r14 = r15, 0x3, 0x3

    .text
    .align 16
    .proc test_depz_reg#
    .global test_depz_reg#
test_depz_reg:
    dep.z r15 = r32, 3, 3 ;;
    dep.z r14 = r15, 0, 1 ;;
    dep.z r14 = r15, 63, 1 ;;
    dep.z r14 = r15, 0, 64 ;;
    (p6) dep.z r14 = r15, 3, 3 ;;
    br.ret.sptk.many b0 ;;
    .endp test_depz_reg#
