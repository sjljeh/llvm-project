// REQUIRES: ia64
// RUN: split-file %s %t
// RUN: llvm-mc -triple=ia64-pc-windows-msvc -filetype=obj %t/srel.s -o %t/srel.obj
// RUN: yaml2obj %t/urel.yaml -o %t/urel.obj
// RUN: lld-link /machine:ia64 /subsystem:console /entry:main /nodefaultlib /opt:noref /out:%t/out.exe %t/srel.obj %t/urel.obj
// RUN: llvm-readobj --sections --hex-dump=.data %t/out.exe | FileCheck %s
// RUN: llvm-objdump -d %t/out.exe | FileCheck %s --check-prefix=DISASM

// Verify that IMAGE_REL_IA64_SREL14, IMAGE_REL_IA64_SREL22,
// IMAGE_REL_IA64_SREL32, and IMAGE_REL_IA64_UREL32 are accepted as declarative
// span-dependent no-ops without modifying section bytes or raising out-of-range
// errors even when the referenced symbol is more than 16 KiB into its section.

// CHECK: Name: .data
// CHECK: Hex dump of section '.data':
// CHECK: 00000000 44332211 88776655

// DISASM: mov{{.*}}r14 = r14
// DISASM: addl r15 = 0x0, r1

//--- srel.s
    .section .rdata, "dr"
    .align 16
    .space 32768
    .global far_table
far_table:
    data8 0x0123456789ABCDEF

    .section .text, "xr"
    .align 16
    .global .main
    .global main
    .proc .main
.main:
    .prologue
    .body
    adds r14 = @srel(far_table), r14
    addl r15 = @srel(far_table), r1 ;;
    br.ret.sptk.many b0 ;;
    .endp .main

    .section .data$a, "dw"
    .align 4
srel32_ref:
    data4 @srel(far_table)

//--- urel.yaml
--- !COFF
header:
  Machine:         IMAGE_FILE_MACHINE_IA64
  Characteristics: []
sections:
  - Name:            .data$b
    Characteristics: [ IMAGE_SCN_CNT_INITIALIZED_DATA, IMAGE_SCN_MEM_READ, IMAGE_SCN_MEM_WRITE ]
    Alignment:       4
    SectionData:     4433221188776655
    Relocations:
      - VirtualAddress:  0
        SymbolName:      far_table
        Type:            0x0013
      - VirtualAddress:  4
        SymbolName:      far_table
        Type:            0x0014
symbols:
  - Name:            .data$b
    Value:           0
    SectionNumber:   1
    SimpleType:      IMAGE_SYM_TYPE_NULL
    ComplexType:     IMAGE_SYM_DTYPE_NULL
    StorageClass:    IMAGE_SYM_CLASS_STATIC
    SectionDefinition:
      Length:          8
      NumberOfRelocations: 2
      NumberOfLinenumbers: 0
      CheckSum:        0
      Number:          1
  - Name:            far_table
    Value:           0
    SectionNumber:   0
    SimpleType:      IMAGE_SYM_TYPE_NULL
    ComplexType:     IMAGE_SYM_DTYPE_NULL
    StorageClass:    IMAGE_SYM_CLASS_EXTERNAL
...
