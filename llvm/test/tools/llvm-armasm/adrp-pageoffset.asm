; REQUIRES: aarch64-registered-target
; Verify ARMASM64 adrp + bare add / ldr / str with symbol and symbol +/- offset
; emits PAGEOFFSET_12A / PAGEOFFSET_12L relocations with addends encoded in the
; instruction immediate, matching Microsoft armasm64.
; RUN: llvm-armasm64 %s %t.obj
; RUN: llvm-objdump -dr %t.obj | FileCheck %s

        IMPORT ext_sym

        AREA |.data|, DATA, READWRITE
g_arr   SPACE 64

        AREA |.text|, CODE, READONLY
        EXPORT test_pageoff
test_pageoff PROC
        adrp x0, g_arr + 16
        add  x0, x0, g_arr + 16
        adrp x1, ext_sym - 16
        add  x1, x1, ext_sym - 16
        adrp x2, g_arr
        ldr  x3, [x2, g_arr]
        str  x3, [x2, g_arr]
        ldrb w4, [x2, g_arr]
        ldrh w5, [x2, g_arr]
        ldr  w6, [x2, g_arr]
        ldr  d7, [x2, g_arr]
        ldr  q8, [x2, g_arr]
        adrp x9, g_arr + 16
        ldr  x10, [x9, g_arr + 16]
        str  x10, [x9, g_arr + 16]
        adrp x11, ext_sym + 8
        ldr  x12, [x11, ext_sym + 8]
        str  x12, [x11, ext_sym + 8]
        ret
        ENDP
        END

; CHECK-LABEL: <test_pageoff>:
; CHECK:       90000080  adrp x0,
; CHECK-NEXT:  IMAGE_REL_ARM64_PAGEBASE_REL21 g_arr
; CHECK-NEXT:  91004000  add x0, x0, #0x10
; CHECK-NEXT:  IMAGE_REL_ARM64_PAGEOFFSET_12A g_arr
; CHECK-NEXT:  90ffff81  adrp x1,
; CHECK-NEXT:  IMAGE_REL_ARM64_PAGEBASE_REL21 ext_sym
; CHECK-NEXT:  913fc021  add x1, x1, #0xff0
; CHECK-NEXT:  IMAGE_REL_ARM64_PAGEOFFSET_12A ext_sym
; CHECK-NEXT:  90000002  adrp x2,
; CHECK-NEXT:  IMAGE_REL_ARM64_PAGEBASE_REL21 g_arr
; CHECK-NEXT:  f9400043  ldr x3, [x2]
; CHECK-NEXT:  IMAGE_REL_ARM64_PAGEOFFSET_12L g_arr
; CHECK-NEXT:  f9000043  str x3, [x2]
; CHECK-NEXT:  IMAGE_REL_ARM64_PAGEOFFSET_12L g_arr
; CHECK-NEXT:  39400044  ldrb w4, [x2]
; CHECK-NEXT:  IMAGE_REL_ARM64_PAGEOFFSET_12L g_arr
; CHECK-NEXT:  79400045  ldrh w5, [x2]
; CHECK-NEXT:  IMAGE_REL_ARM64_PAGEOFFSET_12L g_arr
; CHECK-NEXT:  b9400046  ldr w6, [x2]
; CHECK-NEXT:  IMAGE_REL_ARM64_PAGEOFFSET_12L g_arr
; CHECK-NEXT:  fd400047  ldr d7, [x2]
; CHECK-NEXT:  IMAGE_REL_ARM64_PAGEOFFSET_12L g_arr
; CHECK-NEXT:  3dc00048  ldr q8, [x2]
; CHECK-NEXT:  IMAGE_REL_ARM64_PAGEOFFSET_12L g_arr
; CHECK-NEXT:  90000089  adrp x9,
; CHECK-NEXT:  IMAGE_REL_ARM64_PAGEBASE_REL21 g_arr
; CHECK-NEXT:  f940092a  ldr x10, [x9, #0x10]
; CHECK-NEXT:  IMAGE_REL_ARM64_PAGEOFFSET_12L g_arr
; CHECK-NEXT:  f900092a  str x10, [x9, #0x10]
; CHECK-NEXT:  IMAGE_REL_ARM64_PAGEOFFSET_12L g_arr
; CHECK-NEXT:  9000004b  adrp x11,
; CHECK-NEXT:  IMAGE_REL_ARM64_PAGEBASE_REL21 ext_sym
; CHECK-NEXT:  f940056c  ldr x12, [x11, #0x8]
; CHECK-NEXT:  IMAGE_REL_ARM64_PAGEOFFSET_12L ext_sym
; CHECK-NEXT:  f900056c  str x12, [x11, #0x8]
; CHECK-NEXT:  IMAGE_REL_ARM64_PAGEOFFSET_12L ext_sym
; CHECK-NEXT:  d65f03c0  ret
