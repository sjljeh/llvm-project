# REQUIRES: arm
# RUN: split-file %s %t.dir
# RUN: llvm-mc -triple thumbv7-windows-msvc -filetype=obj -o %t.dir/main.obj %t.dir/main.s
# RUN: llvm-mc -triple thumbv7-windows-msvc -filetype=obj -o %t.dir/nocf.obj %t.dir/nocf.s
# RUN: yaml2obj %t.dir/arm_mode.yaml -o %t.dir/arm_mode.obj
# RUN: yaml2obj %t.dir/nocf_blx11.yaml -o %t.dir/nocf_blx11.obj
# RUN: lld-link -machine:arm -out:%t.dir/out.exe -entry:main -include:arm_mode_fn -include:nocf_blx11_caller -guard:cf -opt:ref,noicf \
# RUN:     %t.dir/main.obj %t.dir/nocf.obj %t.dir/arm_mode.obj %t.dir/nocf_blx11.obj
# RUN: llvm-readobj --coff-load-config %t.dir/out.exe | FileCheck %s

# Verify that ARMNT GuardFidTable and GuardLongJumpTargetTable entries set
# Thumb bit 0 ONLY on Thumb (IMAGE_SCN_MEM_16BIT) functions (leaving ARM-mode
# functions even), and that direct-called helpers in non-CFG objects are not
# added to GuardFidTable.
# CHECK: GuardFidTable [
# CHECK-NEXT: 0x{{[0-9A-Fa-f]+}}1
# CHECK-NEXT: 0x{{[0-9A-Fa-f]+}}1
# CHECK-NEXT: 0x{{[0-9A-Fa-f]+}}0
# CHECK-NEXT: ]
# CHECK: GuardLJmpTable [
# CHECK-NEXT: 0x{{[0-9A-Fa-f]+[13579BDFbdf]}}
# CHECK-NEXT: ]

#--- main.s
        .syntax unified
        .thumb

        .def "@feat.00"; .scl 3; .type 0; .endef
        .globl "@feat.00"
"@feat.00" = 0x800

        .section .rdata,"dr"
        .p2align 2
        .globl _load_config_used
_load_config_used:
        .long 192
        .fill 76, 1, 0
        .long __guard_fids_table
        .long __guard_fids_count
        .long __guard_flags
        .fill 12, 1, 0
        .long __guard_iat_table
        .long __guard_iat_count
        .long __guard_longjmp_table
        .long __guard_longjmp_count
        .fill 72, 1, 0

        .section .gfids$y,"dr"
        .symidx addr_taken

        .section .gljmp$y,"dr"
        .symidx ljmp_target

        .section .text,"rx"
        .p2align 4
        .globl main
        .def main; .scl 2; .type 32; .endef
        .thumb_func
main:
        push {r7, lr}
        bl nocf_caller
        nop
ljmp_target:
        pop {r7, pc}

        .p2align 4
        .globl addr_taken
        .def addr_taken; .scl 2; .type 32; .endef
        .thumb_func
addr_taken:
        bx lr

#--- nocf.s
        .syntax unified
        .thumb
        .section .text,"rx"
        .p2align 2
        .globl nocf_caller
        .def nocf_caller; .scl 2; .type 32; .endef
        .thumb_func
nocf_caller:
        push {lr}
        bl direct_only_helper
        pop {pc}

        .p2align 2
        .globl direct_only_helper
        .def direct_only_helper; .scl 2; .type 32; .endef
        .thumb_func
direct_only_helper:
        bx lr

#--- arm_mode.yaml
--- !COFF
header:
  Machine:         IMAGE_FILE_MACHINE_ARMNT
  Characteristics: []
sections:
  - Name:            '.text$a'
    Characteristics: [ IMAGE_SCN_CNT_CODE, IMAGE_SCN_MEM_EXECUTE, IMAGE_SCN_MEM_READ ]
    Alignment:       16
    SectionData:     1EFF2FE1
  - Name:            '.gfids$y'
    Characteristics: [ IMAGE_SCN_CNT_INITIALIZED_DATA, IMAGE_SCN_MEM_READ ]
    Alignment:       4
    SectionData:     03000000
symbols:
  - Name:            '@feat.00'
    Value:           0x800
    SectionNumber:   -1
    SimpleType:      IMAGE_SYM_TYPE_NULL
    ComplexType:     IMAGE_SYM_DTYPE_NULL
    StorageClass:    IMAGE_SYM_CLASS_STATIC
  - Name:            '.text$a'
    Value:           0
    SectionNumber:   1
    SimpleType:      IMAGE_SYM_TYPE_NULL
    ComplexType:     IMAGE_SYM_DTYPE_NULL
    StorageClass:    IMAGE_SYM_CLASS_STATIC
    SectionDefinition:
      Length:          4
      NumberOfRelocations: 0
      NumberOfLinenumbers: 0
      CheckSum:        0
      Number:          0
  - Name:            arm_mode_fn
    Value:           0
    SectionNumber:   1
    SimpleType:      IMAGE_SYM_TYPE_NULL
    ComplexType:     IMAGE_SYM_DTYPE_FUNCTION
    StorageClass:    IMAGE_SYM_CLASS_EXTERNAL
...

#--- nocf_blx11.yaml
--- !COFF
header:
  Machine:         IMAGE_FILE_MACHINE_ARMNT
  Characteristics: []
sections:
  - Name:            '.text$b'
    Characteristics: [ IMAGE_SCN_CNT_CODE, IMAGE_SCN_MEM_EXECUTE, IMAGE_SCN_MEM_READ, IMAGE_SCN_MEM_16BIT ]
    Alignment:       4
    SectionData:     00F000E87047
    Relocations:
      - VirtualAddress:  0
        SymbolName:      blx11_direct_target
        Type:            IMAGE_REL_ARM_BLX11
  - Name:            '.text$c'
    Characteristics: [ IMAGE_SCN_CNT_CODE, IMAGE_SCN_MEM_EXECUTE, IMAGE_SCN_MEM_READ ]
    Alignment:       4
    SectionData:     1EFF2FE1
symbols:
  - Name:            nocf_blx11_caller
    Value:           0
    SectionNumber:   1
    SimpleType:      IMAGE_SYM_TYPE_NULL
    ComplexType:     IMAGE_SYM_DTYPE_FUNCTION
    StorageClass:    IMAGE_SYM_CLASS_EXTERNAL
  - Name:            blx11_direct_target
    Value:           0
    SectionNumber:   2
    SimpleType:      IMAGE_SYM_TYPE_NULL
    ComplexType:     IMAGE_SYM_DTYPE_FUNCTION
    StorageClass:    IMAGE_SYM_CLASS_EXTERNAL
...
