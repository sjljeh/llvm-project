# REQUIRES: arm, aarch64
# RUN: rm -rf %t && split-file %s %t

# --- ARMNT getThunk must not shift lastThunkRVA by addend ---
# RUN: llvm-mc -triple=thumbv7-windows-msvc -filetype=obj %t/arm-neg-addend.s -o %t/arm-neg-addend.obj
# RUN: lld-link /subsystem:console /entry:main /verbose /out:%t/arm-neg.exe %t/arm-neg-addend.obj 2>&1 \
# RUN:   | FileCheck %s --check-prefix=ARM-NEG
# ARM-NEG: Added 1 thunks with margin 102400 in 1 passes

# RUN: llvm-mc -triple=thumbv7-windows-msvc -filetype=obj %t/arm-pos-addend.s -o %t/arm-pos-addend.obj
# RUN: lld-link /subsystem:console /entry:main /verbose /out:%t/arm-pos.exe %t/arm-pos-addend.obj 2>&1 \
# RUN:   | FileCheck %s --check-prefix=ARM-POS
# ARM-POS: Added 2 thunks with margin 102400 in 1 passes

# --- ARM64 misaligned branch must not be hidden by a thunk ---
# RUN: llvm-mc -triple=aarch64-windows-msvc -filetype=obj %t/arm64-misalign.s -o %t/arm64-misalign.obj
# RUN: not lld-link /subsystem:console /entry:main /out:%t/arm64-misalign.exe %t/arm64-misalign.obj 2>&1 \
# RUN:   | FileCheck %s --check-prefix=ARM64-MISALIGN
# ARM64-MISALIGN: error: {{.*}}arm64-misalign.obj: branch relocation target at 0x{{[0-9a-f]+}} is not 4-byte aligned

# --- ARMNT BLX24 on conditional blne to Thumb must error ---
# RUN: yaml2obj %t/arm-blx24-cond.yaml -o %t/arm-blx24-cond.obj
# RUN: not lld-link /subsystem:console /entry:main /out:%t/arm-blx24-cond.exe %t/arm-blx24-cond.obj 2>&1 \
# RUN:   | FileCheck %s --check-prefix=ARM-BLX24-COND
# ARM-BLX24-COND: error: {{.*}}arm-blx24-cond.obj: IMAGE_REL_ARM_BLX24 relocation against 'thumb_fn' is not on an unconditional BL or BLX instruction and cannot reach Thumb code

# --- ARMNT BLX23T with +2 addend to aligned ARM target must error ---
# RUN: yaml2obj %t/arm-blx23t-addend2.yaml -o %t/arm-blx23t-addend2.obj
# RUN: not lld-link /subsystem:console /entry:main /out:%t/arm-blx23t-addend2.exe %t/arm-blx23t-addend2.obj 2>&1 \
# RUN:   | FileCheck %s --check-prefix=ARM-BLX23T-ADDEND2
# ARM-BLX23T-ADDEND2: error: {{.*}}arm-blx23t-addend2.obj: IMAGE_REL_ARM_BLX23T relocation target 'arm_fn' is not 4-byte aligned

# --- ARMNT out-of-range BLX23T on B.W to ARM must not hide behind thunk ---
# RUN: yaml2obj %t/arm-blx23t-far-bw.yaml -o %t/arm-blx23t-far-bw.obj
# RUN: llvm-mc -triple=thumbv7-windows-msvc -filetype=obj %t/arm-pad18m.s -o %t/arm-pad18m.obj
# RUN: not lld-link /subsystem:console /entry:main /opt:noref /out:%t/arm-blx23t-far-bw.exe %t/arm-blx23t-far-bw.obj %t/arm-pad18m.obj 2>&1 \
# RUN:   | FileCheck %s --check-prefix=ARM-BLX23T-FAR-BW
# ARM-BLX23T-FAR-BW: error: {{.*}}arm-blx23t-far-bw.obj: IMAGE_REL_ARM_BLX23T relocation against 'arm_fn' is not on a BL or BLX instruction and cannot reach ARM code

#--- arm-neg-addend.s
.syntax unified
.thumb
.section .text$a,"xr"
.globl main
.thumb_func
main:
  beq.w target - 0x40000
  beq.w target - 0x40000
  beq.w target - 0x40000
  beq.w target - 0x40000
  bx lr
.section .text$b,"xr"
  .space 0x180000
.section .text$c,"xr"
.globl target
.thumb_func
target:
  bx lr

#--- arm-pos-addend.s
.syntax unified
.thumb
.section .text$a,"xr"
.globl main
.thumb_func
main:
  beq.w target + 0xF0000
  bl second
  bx lr
.section .text$b,"xr"
  .space 0x110000
.section .text$c,"xr"
.globl second
.thumb_func
second:
  beq.w target + 0xF0000
  bx lr
.section .text$d,"xr"
  .space 0x120000
.section .text$e,"xr"
.globl target
.thumb_func
target:
  bx lr
  .space 0x100000

#--- arm64-misalign.s
.section .text$a,"xr"
.globl main
.p2align 2
main:
  tbz x0, #0, misaligned
  ret
.section .text$b,"xr"
  .space 40960
.section .text$c,"xr"
  .byte 0, 0
.globl misaligned
misaligned:
  ret

#--- arm-blx24-cond.yaml
--- !COFF
header:
  Machine:         IMAGE_FILE_MACHINE_ARMNT
  Characteristics: []
sections:
  - Name:            .text$a
    Characteristics: [ IMAGE_SCN_CNT_CODE, IMAGE_SCN_MEM_EXECUTE, IMAGE_SCN_MEM_READ ]
    Alignment:       4
    # Conditional ARM `blne 0` (0x1b000000) + `bx lr` (0xe12fff1e)
    SectionData:     0000001B1EFF2FE1
    Relocations:
      - VirtualAddress:  0
        SymbolName:      thumb_fn
        Type:            IMAGE_REL_ARM_BLX24
  - Name:            .text$t
    Characteristics: [ IMAGE_SCN_CNT_CODE, IMAGE_SCN_MEM_16BIT, IMAGE_SCN_MEM_EXECUTE, IMAGE_SCN_MEM_READ ]
    Alignment:       2
    SectionData:     7047
symbols:
  - Name:            main
    Value:           0
    SectionNumber:   1
    SimpleType:      IMAGE_SYM_TYPE_NULL
    ComplexType:     IMAGE_SYM_DTYPE_FUNCTION
    StorageClass:    IMAGE_SYM_CLASS_EXTERNAL
  - Name:            thumb_fn
    Value:           0
    SectionNumber:   2
    SimpleType:      IMAGE_SYM_TYPE_NULL
    ComplexType:     IMAGE_SYM_DTYPE_FUNCTION
    StorageClass:    IMAGE_SYM_CLASS_EXTERNAL
...

#--- arm-blx23t-addend2.yaml
--- !COFF
header:
  Machine:         IMAGE_FILE_MACHINE_ARMNT
  Characteristics: []
sections:
  - Name:            .text$t
    Characteristics: [ IMAGE_SCN_CNT_CODE, IMAGE_SCN_MEM_16BIT, IMAGE_SCN_MEM_EXECUTE, IMAGE_SCN_MEM_READ ]
    Alignment:       4
    # Thumb-2 BL with +2 addend encoded (0xf000 0xf801) + `bx lr` (0x4770)
    SectionData:     00F001F87047
    Relocations:
      - VirtualAddress:  0
        SymbolName:      arm_fn
        Type:            IMAGE_REL_ARM_BLX23T
  - Name:            .text$a
    Characteristics: [ IMAGE_SCN_CNT_CODE, IMAGE_SCN_MEM_EXECUTE, IMAGE_SCN_MEM_READ ]
    Alignment:       4
    SectionData:     1EFF2FE1
symbols:
  - Name:            main
    Value:           0
    SectionNumber:   1
    SimpleType:      IMAGE_SYM_TYPE_NULL
    ComplexType:     IMAGE_SYM_DTYPE_FUNCTION
    StorageClass:    IMAGE_SYM_CLASS_EXTERNAL
  - Name:            arm_fn
    Value:           0
    SectionNumber:   2
    SimpleType:      IMAGE_SYM_TYPE_NULL
    ComplexType:     IMAGE_SYM_DTYPE_FUNCTION
    StorageClass:    IMAGE_SYM_CLASS_EXTERNAL
...

#--- arm-blx23t-far-bw.yaml
--- !COFF
header:
  Machine:         IMAGE_FILE_MACHINE_ARMNT
  Characteristics: []
sections:
  - Name:            .text$a
    Characteristics: [ IMAGE_SCN_CNT_CODE, IMAGE_SCN_MEM_16BIT, IMAGE_SCN_MEM_EXECUTE, IMAGE_SCN_MEM_READ ]
    Alignment:       4
    # Thumb-2 B.W (0xf000 0xb800 -> hw2 bit 14 == 0, NOT a BL!) + `bx lr`
    SectionData:     00F000B87047
    Relocations:
      - VirtualAddress:  0
        SymbolName:      arm_fn
        Type:            IMAGE_REL_ARM_BLX23T
  - Name:            .text$z
    Characteristics: [ IMAGE_SCN_CNT_CODE, IMAGE_SCN_MEM_EXECUTE, IMAGE_SCN_MEM_READ ]
    Alignment:       4
    SectionData:     1EFF2FE1
symbols:
  - Name:            main
    Value:           0
    SectionNumber:   1
    SimpleType:      IMAGE_SYM_TYPE_NULL
    ComplexType:     IMAGE_SYM_DTYPE_FUNCTION
    StorageClass:    IMAGE_SYM_CLASS_EXTERNAL
  - Name:            arm_fn
    Value:           0
    SectionNumber:   2
    SimpleType:      IMAGE_SYM_TYPE_NULL
    ComplexType:     IMAGE_SYM_DTYPE_FUNCTION
    StorageClass:    IMAGE_SYM_CLASS_EXTERNAL
...

#--- arm-pad18m.s
.syntax unified
.thumb
.section .text$m,"xr"
  .space 0x1200000
