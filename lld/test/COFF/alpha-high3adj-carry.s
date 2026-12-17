# REQUIRES: alpha
# RUN: llvm-mc -triple=alpha64-pc-windows-msvc -filetype=obj %s -o %t.obj
# RUN: lld-link /machine:alpha64 /base:0x140000000 /entry:entry /subsystem:native \
# RUN:   /nodefaultlib /out:%t.exe %t.obj
# RUN: llvm-readobj --hex-dump=.text --hex-dump=.reloc %t.exe | FileCheck %s

# Verify IMAGE_REL_ALPHA_REFQ3 emits IMAGE_REL_BASED_HIGH3ADJ (type 11) with
# raw (v >> 16) & 0xffff as its second extra word even when lo16 >= 0x8000.
# Target symbol is at .data + 0x8008 -> RVA 0x4000 + 0x8008 = 0xc008,
# VA = 0x14000c008:
#   - lo16  = 0xc008 (>= 0x8000)
#   - mid16 = 0x0000 (raw (v >> 16) & 0xffff; must NOT be 0x0001)
#   - REFQ3 immediate = 0x0001 (hi32 = 0x0001, carry from 0x4000c008 -> 0x4001)
#   - REFQ2 immediate = 0x4001 (carries from lo16 0xc008)
#   - REFQ1 immediate = 0xc008
#
# Wait: with base 0x140000000, VA = 0x14000c008 ->
#   v & 0xffff         = 0xc008
#   (v >> 16) & 0xffff = 0x4000  (NOT 0x4001!)
#   REFQ3 slot         = 0x0001
#   REFQ2 slot         = 0x4001
#   REFQ1 slot         = 0xc008
# .reloc block at page 0x2000:
#   entry 0 (REFQ3 at +0): 0xb000, 0xc008, 0x4000  (little-endian: 00b0 08c0 0040)
#   entry 1 (REFQ2 at +8): 0x4008, 0xc008          (little-endian: 0840 08c0)
#   entry 2 (REFQ1 at +12): 0x200c                 (little-endian: 0c20)

# CHECK:      Hex dump of section '.text':
# CHECK-NEXT: 0x140002000 01001f20 20170448 01400024 08c00020
# CHECK:      Hex dump of section '.reloc':
# CHECK-NEXT: 0x14000e000 00200000 14000000 00b008c0 00400840
# CHECK-NEXT: 0x14000e010 08c00c20

        .text
        .globl entry
entry:
        lda $0, target($31) !refq3
        sll $0, 32, $0
        ldah $0, target($0) !refq2
        lda $0, target($0) !refq1
        ret

        .data
        .zero 0x8008
        .globl target
target:
        .quad 0x1122334455667788
