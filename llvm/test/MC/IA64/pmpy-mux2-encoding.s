// RUN: llvm-mc -triple=ia64-unknown-linux-gnu -filetype=obj %s -o %t.elf.o
// RUN: llvm-objdump -d %t.elf.o | FileCheck --check-prefix=DISASM %s
// RUN: llvm-ias -N so -F COFF32_PLUS -o %t.coff.obj %s
// RUN: llvm-objdump -d %t.coff.obj | FileCheck --check-prefix=DISASM %s
// RUN: llvm-ias -N so -F ELF64 -o %t.ias.o %s
// RUN: cmp %t.elf.o %t.ias.o

// Verify exact Intel Itanium Architecture SDM Vol. 3 encodings for:
//   Form I1: pmpyshr2 / pmpyshr2.u (op=7, za=0, x2a=0, zb=1, ve=0,
//            ct2d[31:30] in {0->0, 7->1, 15->2, 16->3}, x2b[29:28]=1(.u)/3)
//   Form I2: pmpy2.r / pmpy2.l (op=7, za=0, x2a=2, zb=1, ve=0,
//            x2c[31:30]=3, x2b[29:28]=1(.r)/3(.l))
//   Form I4: mux2 (op=7, za=0, x2a=3, zb=1, ve=0, x2c=2, x2b=2, mht8c[27:20])

// DISASM: 01 00 00 00 01 00 e0 78 40 b4 3a 00 00 00 04 00
// DISASM: pmpy2.r r14 = r15, r16
// DISASM: 01 00 00 00 01 00 e0 78 40 bc 3a 00 00 00 04 00
// DISASM: pmpy2.l r14 = r15, r16
// DISASM: 01 00 00 00 01 80 e1 78 40 b4 3a 00 00 00 04 00
// DISASM: (p6) pmpy2.r r14 = r15, r16
// DISASM: 01 00 00 00 01 00 e0 78 40 84 38 00 00 00 04 00
// DISASM: pmpyshr2.u r14 = r15, r16, 0x0
// DISASM: 01 00 00 00 01 00 e0 78 40 94 38 00 00 00 04 00
// DISASM: pmpyshr2.u r14 = r15, r16, 0x7
// DISASM: 01 00 00 00 01 00 e0 78 40 a4 38 00 00 00 04 00
// DISASM: pmpyshr2.u r14 = r15, r16, 0xf
// DISASM: 01 00 00 00 01 00 e0 78 40 b4 38 00 00 00 04 00
// DISASM: pmpyshr2.u r14 = r15, r16, 0x10
// DISASM: 01 00 00 00 01 00 e0 78 40 8c 38 00 00 00 04 00
// DISASM: pmpyshr2 r14 = r15, r16, 0x0
// DISASM: 01 00 00 00 01 00 e0 78 40 9c 38 00 00 00 04 00
// DISASM: pmpyshr2 r14 = r15, r16, 0x7
// DISASM: 01 00 00 00 01 00 e0 78 40 ac 38 00 00 00 04 00
// DISASM: pmpyshr2 r14 = r15, r16, 0xf
// DISASM: 01 00 00 00 01 00 e0 78 40 bc 38 00 00 00 04 00
// DISASM: pmpyshr2 r14 = r15, r16, 0x10
// DISASM: 01 00 00 00 01 00 e0 78 00 a8 3b 00 00 00 04 00
// DISASM: mux2 r14 = r15, 0x0
// DISASM: 01 00 00 00 01 00 e0 78 90 ab 3b 00 00 00 04 00
// DISASM: mux2 r14 = r15, 0xe4
// DISASM: 01 00 00 00 01 c0 e1 78 fc ab 3b 00 00 00 04 00
// DISASM: (p7) mux2 r14 = r15, 0xff

    .text
    .align 16
    .proc test_pmpy_mux2_encodings#
    .global test_pmpy_mux2_encodings#
test_pmpy_mux2_encodings:
    { .mii
      nop.m 0
      pmpy2.r r14 = r15, r16
      nop.i 0 ;;
    }
    { .mii
      nop.m 0
      pmpy2.l r14 = r15, r16
      nop.i 0 ;;
    }
    { .mii
      nop.m 0
      (p6) pmpy2.r r14 = r15, r16
      nop.i 0 ;;
    }
    { .mii
      nop.m 0
      pmpyshr2.u r14 = r15, r16, 0
      nop.i 0 ;;
    }
    { .mii
      nop.m 0
      pmpyshr2.u r14 = r15, r16, 7
      nop.i 0 ;;
    }
    { .mii
      nop.m 0
      pmpyshr2.u r14 = r15, r16, 15
      nop.i 0 ;;
    }
    { .mii
      nop.m 0
      pmpyshr2.u r14 = r15, r16, 16
      nop.i 0 ;;
    }
    { .mii
      nop.m 0
      pmpyshr2 r14 = r15, r16, 0
      nop.i 0 ;;
    }
    { .mii
      nop.m 0
      pmpyshr2 r14 = r15, r16, 7
      nop.i 0 ;;
    }
    { .mii
      nop.m 0
      pmpyshr2 r14 = r15, r16, 15
      nop.i 0 ;;
    }
    { .mii
      nop.m 0
      pmpyshr2 r14 = r15, r16, 16
      nop.i 0 ;;
    }
    { .mii
      nop.m 0
      mux2 r14 = r15, 0x0
      nop.i 0 ;;
    }
    { .mii
      nop.m 0
      mux2 r14 = r15, 0xe4
      nop.i 0 ;;
    }
    { .mii
      nop.m 0
      (p7) mux2 r14 = r15, 0xff
      nop.i 0 ;;
    }
    br.ret.sptk.many b0 ;;
    .endp test_pmpy_mux2_encodings#
