// RUN: split-file %s %t
// RUN: llvm-mc -triple=ia64-unknown-linux-gnu -filetype=obj %t/valid.s -o %t.elf.o
// RUN: llvm-objdump -d %t.elf.o | FileCheck --check-prefix=DISASM %s
// RUN: llvm-ias -N so -F COFF32_PLUS -X explicit -o %t.coff.obj %t/valid.s
// RUN: llvm-objdump -d %t.coff.obj | FileCheck --check-prefix=DISASM %s
// RUN: llvm-ias -N so -F ELF64 -X explicit -o %t.ias.o %t/valid.s
// RUN: cmp %t.elf.o %t.ias.o
// RUN: not llvm-ias -N so -F COFF32_PLUS -X explicit -o %t.bad1.obj %t/bad_even_even.s 2>&1 | FileCheck --check-prefix=ERR-EE %s
// RUN: not llvm-ias -N so -F COFF32_PLUS -X explicit -o %t.bad2.obj %t/bad_odd_odd.s 2>&1 | FileCheck --check-prefix=ERR-OO %s
// RUN: not llvm-ias -N so -F COFF32_PLUS -X explicit -o %t.bad3.obj %t/bad_f0.s 2>&1 | FileCheck --check-prefix=ERR-F0 %s
// RUN: not llvm-ias -N so -F COFF32_PLUS -X explicit -o %t.bad4.obj %t/bad_f1.s 2>&1 | FileCheck --check-prefix=ERR-F1 %s

// Verify Intel Itanium Architecture SDM Vol. 3 Formats M11 & M12 encodings
// (Sections 4.4.1.11 and 4.4.1.12) and architectural odd/even FR parity and
// hardwired f0/f1 target checks in llvm-ias.

// DISASM: 09 30 1c 1c 11 18 80 48 3c 22 34 00 00 00 04 00
// DISASM: ldfps f6, f7 = [r14]
// DISASM: ldfps f8, f9 = [r15], 8
// DISASM: 09 50 2c 20 1b 18 c0 68 44 3e 34 00 00 00 04 00
// DISASM: ldfpd.nt1 f10, f11 = [r16]
// DISASM: ldfpd.nta f12, f13 = [r17], 16
// DISASM: 09 70 3c 24 09 18 00 0a 4d 12 34 00 00 00 04 00
// DISASM: ldfp8 f14, f15 = [r18]
// DISASM: ldfp8 f32, f33 = [r19], 16
// DISASM: 09 38 18 28 31 98 91 40 54 b2 30 00 00 00 04 00
// DISASM: ldfps.s f7, f6 = [r20]
// DISASM: (p6) ldfpd.a f9, f8 = [r21]

// ERR-EE: error: floating-point load pair targets f6 and f8 must have opposite parity
// ERR-OO: error: floating-point load pair targets f7 and f9 must have opposite parity
// ERR-F0: error: cannot write to hardwired constant register f0
// ERR-F1: error: cannot write to hardwired constant register f1

//--- valid.s
    .text
    .align 16
    .proc test_ldfp#
    .global test_ldfp#
test_ldfp:
    .explicit
    { .mmi
      ldfps f6, f7 = [r14]
      ldfps f8, f9 = [r15], 8
      nop.i 0 ;;
    }
    { .mmi
      ldfpd.nt1 f10, f11 = [r16]
      ldfpd.nta f12, f13 = [r17], 16
      nop.i 0 ;;
    }
    { .mmi
      ldfp8 f14, f15 = [r18]
      ldfp8 f32, f33 = [r19], 16
      nop.i 0 ;;
    }
    { .mmi
      ldfps.s f7, f6 = [r20]
      (p6) ldfpd.a f9, f8 = [r21]
      nop.i 0 ;;
    }
    { .mib
      nop.m 0
      nop.i 0
      br.ret.sptk.many b0 ;;
    }
    .endp test_ldfp#

//--- bad_even_even.s
    .text
    .align 16
    .proc bad_ee#
bad_ee:
    .explicit
    { .mmi
      ldfps f6, f8 = [r14]
      nop.m 0
      nop.i 0 ;;
    }
    .endp bad_ee#

//--- bad_odd_odd.s
    .text
    .align 16
    .proc bad_oo#
bad_oo:
    .explicit
    { .mmi
      ldfpd f7, f9 = [r14], 16
      nop.m 0
      nop.i 0 ;;
    }
    .endp bad_oo#

//--- bad_f0.s
    .text
    .align 16
    .proc bad_f0#
bad_f0:
    .explicit
    { .mmi
      ldfps f0, f7 = [r14]
      nop.m 0
      nop.i 0 ;;
    }
    .endp bad_f0#

//--- bad_f1.s
    .text
    .align 16
    .proc bad_f1#
bad_f1:
    .explicit
    { .mmi
      ldfp8 f6, f1 = [r14]
      nop.m 0
      nop.i 0 ;;
    }
    .endp bad_f1#
