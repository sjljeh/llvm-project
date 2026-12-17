# REQUIRES: powerpc-registered-target
# RUN: llvm-mc -triple=powerpcle-pc-windows-msvc -filetype=obj %s -o %t.obj
# RUN: llvm-readobj --sections --section-data --relocations %t.obj | FileCheck %s

# Test PASM section, data, COMDAT, and macro directives:
# .xdata, .sdata, .previous, .uaword, .uahalf, .dword, .unicode, .unicodez,
# .vbyte, .comdat, .lwi, and [secoff]/[secnum] in .long/.word/.short/.half.

    .xdata
xdata_sym:
    .uaword 0x11223344
    .uahalf 0x5566
    .dword  0x0102030405060708

    .sdata
sdata_sym:
    .unicode  "AB"
    .unicodez "C"
    .vbyte 1, 0xaa
    .vbyte 2, 0xbbcc
    .vbyte 4, 0xddeeff00
    .long  [secoff]xdata_sym
    .word  [secoff]xdata_sym+4
    .short [secnum]xdata_sym
    .half  [secnum]xdata_sym

    .rdata
    .previous
    .byte 0x77

    .comdat .text, ..comdat_fn, discard
    .globl ..comdat_fn
..comdat_fn:
    .lwi r.3, 42
    .lwi r.4, 0x12345678
    .lwi r.5, xdata_sym
    blr

# CHECK:      Section {
# CHECK:        Name: .xdata
# CHECK:        Characteristics [ (0x40400040)
# CHECK:          IMAGE_SCN_ALIGN_8BYTES
# CHECK:          IMAGE_SCN_CNT_INITIALIZED_DATA
# CHECK:          IMAGE_SCN_MEM_READ
# CHECK:        ]
# CHECK:        SectionData (
# CHECK-NEXT:     0000: 44332211 66550807 06050403 0201
# CHECK-NEXT:   )
# CHECK:      Section {
# CHECK:        Name: .sdata
# CHECK:        Characteristics [ (0xC0400040)
# CHECK:          IMAGE_SCN_ALIGN_8BYTES
# CHECK:          IMAGE_SCN_CNT_INITIALIZED_DATA
# CHECK:          IMAGE_SCN_MEM_READ
# CHECK:          IMAGE_SCN_MEM_WRITE
# CHECK:        ]
# CHECK:        SectionData (
# CHECK-NEXT:     0000: 41004200 43000000 AACCBB00 FFEEDD00
# CHECK-NEXT:     0010: 00000004 00000000 00000077
# CHECK-NEXT:   )
# CHECK:      Section {
# CHECK:        Name: .text
# CHECK:        Characteristics [
# CHECK:          IMAGE_SCN_CNT_CODE
# CHECK:          IMAGE_SCN_LNK_COMDAT
# CHECK:      Relocations [
# CHECK:        Section ({{[0-9]+}}) .sdata {
# CHECK-NEXT:     0xF IMAGE_REL_PPC_SECREL xdata_sym
# CHECK-NEXT:     0x13 IMAGE_REL_PPC_SECREL xdata_sym
# CHECK-NEXT:     0x17 IMAGE_REL_PPC_SECTION xdata_sym
# CHECK-NEXT:     0x19 IMAGE_REL_PPC_SECTION xdata_sym
# CHECK-NEXT:   }
# CHECK:        Section ({{[0-9]+}}) .text {
# CHECK-NEXT:     0xC IMAGE_REL_PPC_REFHI xdata_sym
# CHECK-NEXT:     0xC IMAGE_REL_PPC_PAIR
# CHECK-NEXT:     0x10 IMAGE_REL_PPC_REFLO xdata_sym
# CHECK-NEXT:   }
