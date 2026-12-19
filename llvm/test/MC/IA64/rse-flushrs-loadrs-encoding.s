// RUN: llvm-mc -triple=ia64-pc-windows-msvc -filetype=obj %s -o %t.win.obj
// RUN: llvm-objdump -d %t.win.obj | FileCheck %s --check-prefix=DISASM
// RUN: llvm-readobj -r --expand-relocs %t.win.obj | FileCheck %s --check-prefix=RELOC
// RUN: llvm-mc -triple=ia64-unknown-linux-gnu -filetype=obj %s -o %t.elf.obj
// RUN: llvm-objdump -d %t.elf.obj | FileCheck %s --check-prefix=DISASM

// Verify Format M25 (flushrs / loadrs) encodes x2=0b00 (not 0b01) and
// round-trips cleanly through the disassembler, and verify COFF
// IMAGE_REL_IA64_ADDEND sign-extends negative addends into SymbolTableIndex.

    .text
    .global ext_sym
    .proc test_m25_and_addend
test_m25_and_addend:
    { .mmi
      flushrs
      nop.m 0
      nop.i 0 ;;
    }
    { .mmi
      loadrs
      nop.m 0
      nop.i 0 ;;
    }
    { .mlx
      nop.m 0
      movl r8 = ext_sym - 16 ;;
    }
    { .mlx
      nop.m 0
      movl r9 = ext_sym + 32 ;;
    }
    .endp test_m25_and_addend

// DISASM: 09 00 00 00 0c 00 00 00 00 02 00 00 00 00 04 00
// DISASM: flushrs
// DISASM: 09 00 00 00 0a 00 00 00 00 02 00 00 00 00 04 00
// DISASM: loadrs

// RELOC:      Offset: 0x21
// RELOC-NEXT: Type: IMAGE_REL_IA64_IMM64 (3)
// RELOC:      Offset: 0xFFFFFFF0
// RELOC-NEXT: Type: IMAGE_REL_IA64_ADDEND (31)
// RELOC-NEXT: Symbol: -
// RELOC-NEXT: SymbolIndex: -1
// RELOC:      Offset: 0x31
// RELOC-NEXT: Type: IMAGE_REL_IA64_IMM64 (3)
// RELOC:      Offset: 0x20
// RELOC-NEXT: Type: IMAGE_REL_IA64_ADDEND (31)
// RELOC-NEXT: Symbol: -
// RELOC-NEXT: SymbolIndex: -1
