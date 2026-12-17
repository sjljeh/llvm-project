# REQUIRES: ia64
# RUN: yaml2obj %s -o %t.obj
# RUN: lld-link /machine:ia64 /subsystem:console /entry:main /nodefaultlib /opt:noref /out:%t.exe %t.obj
# RUN: llvm-objdump -d %t.exe | FileCheck %s

# Verify IA-64 COFF PCREL60X/B/F/I/M relocation handling:
# - PCREL60X (0x15): stays unrelaxed `{ .mlx ; nop.m 0 ; brl.cond }`
# - PCREL60B (0x16): relaxes in-range `brl` -> `{ .mbb ; nop.m 0 ; nop.b 0 ; br.cond }`
# - PCREL60F (0x17): relaxes in-range `brl` -> `{ .mfb ; nop.m 0 ; nop.f 0 ; br.cond }`
# - PCREL60I (0x18): relaxes in-range `brl.cond`/`brl.call` -> `{ .mib ; nop.m 0 ; nop.i 0 ; br.cond/br.call }`
# - PCREL60M (0x19): relaxes in-range `brl` -> `{ .mmb ; nop.m 0 ; nop.m 0 ; br.cond }`

# CHECK:      { .mlx
# CHECK-NEXT:   nop.m 0x0
# CHECK-NEXT:   brl.cond.sptk.few 0x60 ;;
# CHECK:      { .mbb
# CHECK-NEXT:   nop.m 0x0
# CHECK-NEXT:   nop.b 0x0
# CHECK-NEXT:   br.cond.sptk.few 0x50 ;;
# CHECK:      { .mfb
# CHECK-NEXT:   nop.m 0x0
# CHECK-NEXT:   nop.f 0x0
# CHECK-NEXT:   br.cond.sptk.few 0x40 ;;
# CHECK:      { .mib
# CHECK-NEXT:   nop.m 0x0
# CHECK-NEXT:   nop.i 0x0
# CHECK-NEXT:   br.cond.sptk.few 0x30 ;;
# CHECK:      { .mmb
# CHECK-NEXT:   nop.m 0x0
# CHECK-NEXT:   nop.m 0x0
# CHECK-NEXT:   br.cond.sptk.few 0x20 ;;
# CHECK:      { .mib
# CHECK-NEXT:   nop.m 0x0
# CHECK-NEXT:   nop.i 0x0
# CHECK-NEXT:   br.call.sptk.many b0 = 0x10 ;;

--- !COFF
header:
  Machine:         IMAGE_FILE_MACHINE_IA64
  Characteristics: []
sections:
  - Name:            .text
    Characteristics: [ IMAGE_SCN_CNT_CODE, IMAGE_SCN_MEM_EXECUTE, IMAGE_SCN_MEM_READ ]
    Alignment:       16
    SectionData:     050000000100000000000000000000c0050000000100000000000000000000c0050000000100000000000000000000c0050000000100000000000000000000c0050000000100000000000000000000c0050000000100000000000000080000d010000000010000000002008008008400
    Relocations:
      - VirtualAddress:  0x01
        SymbolName:      target_sym
        Type:            0x0015
      - VirtualAddress:  0x11
        SymbolName:      target_sym
        Type:            0x0016
      - VirtualAddress:  0x21
        SymbolName:      target_sym
        Type:            0x0017
      - VirtualAddress:  0x31
        SymbolName:      target_sym
        Type:            0x0018
      - VirtualAddress:  0x41
        SymbolName:      target_sym
        Type:            0x0019
      - VirtualAddress:  0x51
        SymbolName:      target_sym
        Type:            0x0018
  - Name:            .rdata
    Characteristics: [ IMAGE_SCN_CNT_INITIALIZED_DATA, IMAGE_SCN_MEM_READ ]
    Alignment:       16
    SectionData:     00000000000000000000000000000000
    Relocations:
      - VirtualAddress:  0x0
        SymbolName:      .main
        Type:            0x0005
symbols:
  - Name:            .main
    Value:           0
    SectionNumber:   1
    SimpleType:      IMAGE_SYM_TYPE_NULL
    ComplexType:     IMAGE_SYM_DTYPE_FUNCTION
    StorageClass:    IMAGE_SYM_CLASS_EXTERNAL
  - Name:            target_sym
    Value:           0x60
    SectionNumber:   1
    SimpleType:      IMAGE_SYM_TYPE_NULL
    ComplexType:     IMAGE_SYM_DTYPE_FUNCTION
    StorageClass:    IMAGE_SYM_CLASS_EXTERNAL
  - Name:            main
    Value:           0
    SectionNumber:   2
    SimpleType:      IMAGE_SYM_TYPE_NULL
    ComplexType:     IMAGE_SYM_DTYPE_NULL
    StorageClass:    IMAGE_SYM_CLASS_EXTERNAL
...
