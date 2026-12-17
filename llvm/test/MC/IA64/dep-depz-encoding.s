// RUN: llvm-mc -triple=ia64-unknown-linux-gnu -filetype=obj %s -o %t.elf.o
// RUN: llvm-objdump -d %t.elf.o | FileCheck --check-prefix=DISASM %s
// RUN: llvm-ias -N so -F COFF32_PLUS -o %t.coff.obj %s
// RUN: llvm-objdump -d %t.coff.obj | FileCheck --check-prefix=DISASM %s
// RUN: llvm-ias -N so -F ELF64 -o %t.ias.o %s
// RUN: cmp %t.elf.o %t.ias.o

// Verify exact Form I13 (dep.z imm8) and Form I14 (dep imm1) encoding,
// disassembly, and ELF/COFF assembler round-tripping across boundary operands.
//
// Intel Itanium Architecture SDM Vol. 3:
//   Form I13: op=5 [40:37], s=imm8{7} [36], x2=1 [35:34], x=1 [33],
//             len6d=(len-1) [32:27], y=1 [26], cpos6c=(63-pos) [25:20],
//             imm7b=imm8{6:0} [19:13], r1 [12:6], qp [5:0]
//   Form I14: op=5 [40:37], s=imm1 [36], x2=3 [35:34], x=1 [33],
//             len6d=(len-1) [32:27], r3 [26:20], cpos6b=(63-pos) [19:14],
//             0 [13], r1 [12:6], qp [5:0]

// DISASM: 03 00 00 00 01 00 e0 f8 ff bf 2d c0 f1 ff ff 5b
// DISASM: dep.z r14 = -0x1, 0x0, 0x20
// DISASM: dep.z r14 = -0x1, 0x0, 0x40
// DISASM: 03 00 00 00 01 00 e0 08 00 81 29 c0 01 f8 7f 5b
// DISASM: dep.z r14 = 0x1, 0x3f, 0x1
// DISASM: dep.z r14 = -0x80, 0x0, 0x20
// DISASM: 03 00 00 00 01 00 e0 f8 7f bf 29 c0 f1 f7 7b 5b
// DISASM: dep.z r14 = 0x7f, 0x20, 0x20
// DISASM: dep.z r14 = -0x1, 0x1, 0x1f
// DISASM: 03 00 00 00 01 80 e1 f8 f3 b9 2d c0 e1 7f 00 57
// DISASM: (p6) dep.z r14 = -0x1, 0x3, 0x1d
// DISASM: dep r14 = 0x0, r15, 0x0, 0x1
// DISASM: 03 00 00 00 01 00 e0 00 3c 80 2f c0 e1 7f fc 57
// DISASM: dep r14 = -0x1, r15, 0x3f, 0x1
// DISASM: dep r14 = 0x0, r15, 0x0, 0x40
// DISASM: 03 00 00 00 01 00 e0 f0 3d be af c3 e1 7e 3c 57
// DISASM: dep r14 = -0x1, r15, 0x20, 0x20
// DISASM: (p7) dep r14 = 0x0, r15, 0x8, 0x10

    .text
    .align 16
    .proc test_dep_depz_encodings#
    .global test_dep_depz_encodings#
test_dep_depz_encodings:
    dep.z r14 = -1, 0, 32 ;;
    dep.z r14 = -1, 0, 64 ;;
    dep.z r14 = 1, 63, 1 ;;
    dep.z r14 = -128, 0, 32 ;;
    dep.z r14 = 127, 32, 32 ;;
    dep.z r14 = -1, 1, 31 ;;
    (p6) dep.z r14 = -1, 3, 29 ;;
    dep r14 = 0, r15, 0, 1 ;;
    dep r14 = -1, r15, 63, 1 ;;
    dep r14 = 0, r15, 0, 64 ;;
    dep r14 = -1, r15, 32, 32 ;;
    (p7) dep r14 = 0, r15, 8, 16 ;;
    br.ret.sptk.many b0 ;;
    .endp test_dep_depz_encodings#
