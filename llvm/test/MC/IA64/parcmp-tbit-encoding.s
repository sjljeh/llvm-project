// RUN: llvm-mc -triple=ia64-unknown-linux-gnu -filetype=obj %s -o %t.elf.o
// RUN: llvm-objdump -d %t.elf.o | FileCheck --check-prefix=DISASM %s
// RUN: llvm-ias -N so -F COFF32_PLUS -X explicit -o %t.coff.obj %s
// RUN: llvm-objdump -d %t.coff.obj | FileCheck --check-prefix=DISASM %s
// RUN: llvm-ias -N so -F ELF64 -X explicit -o %t.ias.o %s
// RUN: cmp %t.elf.o %t.ias.o

// Verify Intel Itanium Architecture SDM Vol. 3 encodings (Tables 4-10, 4-11,
// 4-23) and Table 5-1 parallel-compare WAW/RAW DV rules for cmp.or, cmp.and,
// Format A7 r0 parallel compares, and tbit parallel forms.

// DISASM: 01 30 38 1e 40 34 60 2c 40 80 6a c0 e8 88 00 51
// DISASM: cmp.eq.or p6, p0 = r14, r15
// DISASM: cmp.ne.or p6, p0 = 0x5, r16
// DISASM: tbit.nz.or p6, p0 = r17, 0x7 ;;
// DISASM: 01 38 38 1e 40 30 70 fc 43 80 66 e0 e0 89 00 58
// DISASM: cmp.eq.and p7, p0 = r14, r15
// DISASM: cmp.ne.and p7, p0 = -0x1, r16
// DISASM: tbit.z.and p7, p0 = r17, 0xf ;;
// DISASM: 19 30 00 1c 80 36 60 04 3c 00 6d 03 40 00 00 40
// DISASM: cmp4.gt.or p6, p0 = r0, r14
// DISASM: cmp4.le.or p6, p0 = r0, r15
// DISASM: (p6) br.cond.sptk.few
// DISASM: 19 38 00 1c c0 32 70 04 3c 80 e5 03 30 00 00 40
// DISASM: cmp4.ge.and p7, p0 = r0, r14
// DISASM: cmp4.lt.and p7, p0 = r0, r15
// DISASM: (p7) br.cond.sptk.few
// DISASM: 01 00 00 00 01 00 60 74 38 0e 28 00 e9 79 24 50
// DISASM: tbit.z.unc p6, p7 = r14, 0x7
// DISASM: tbit.z.unc p8, p9 = r15, 0xf ;;
// DISASM: 01 00 00 00 01 00 60 f0 41 8e 2c c0 e8 8f 1c 59
// DISASM: tbit.z.or.andcm p6, p7 = r16, 0x1f
// DISASM: tbit.nz.or.andcm p6, p7 = r17, 0x3f ;;

    .text
    .align 16
    .proc test_parcmp_tbit#
    .global test_parcmp_tbit#
test_parcmp_tbit:
    .explicit
    // Same-cycle parallel OR group (WAW: NONE on p6).
    { .mii
      cmp.eq.or p6, p0 = r14, r15
      cmp.ne.or p6, p0 = 5, r16
      tbit.nz.or p6, p0 = r17, 7 ;;
    }
    // Same-cycle parallel AND group (WAW: NONE on p7).
    { .mii
      cmp.eq.and p7, p0 = r14, r15
      cmp.ne.and p7, p0 = -1, r16
      tbit.z.and p7, p0 = r17, 15 ;;
    }
    // Format A7 parallel OR co-issuing with branch (RAW: NONE to br.cond).
    { .mmb
      cmp4.gt.or p6, p0 = r0, r14
      cmp4.le.or p6, p0 = r0, r15
      (p6) br.cond.sptk.few Ldone ;;
    }
    // Format A7 parallel AND co-issuing with branch (RAW: NONE to br.cond).
    { .mmb
      cmp4.ge.and p7, p0 = r0, r14
      cmp4.lt.and p7, p0 = r0, r15
      (p7) br.cond.sptk.few Ldone ;;
    }
    // tbit bit positions 7, 15, 31, 63.
    { .mii
      nop.m 0
      tbit.z.unc p6, p7 = r14, 7
      tbit.z.unc p8, p9 = r15, 15 ;;
    }
    { .mii
      nop.m 0
      tbit.z.or.andcm p6, p7 = r16, 31
      tbit.nz.or.andcm p6, p7 = r17, 63 ;;
    }
Ldone:
    { .mib
      nop.m 0
      nop.i 0
      br.ret.sptk.many b0 ;;
    }
    .endp test_parcmp_tbit#
