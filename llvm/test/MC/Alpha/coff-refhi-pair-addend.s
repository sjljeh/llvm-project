# RUN: llvm-mc -triple=alpha-pc-windows-msvc -target-abi=taso -filetype=obj %s -o %t.obj
# RUN: llvm-readobj --file-headers --relocations --hex-dump=.text %t.obj | FileCheck %s

# Both -target-abi=taso machine selection and COFF REFHI + PAIR +0x8000 high-half
# rounding for negative and bit-15-set addends.

.text
.globl test
test:
  ldah $0, sym - 4($31)
  lda  $0, sym - 4($0)
  ldah $1, sym + 0x8000($31)
  lda  $1, sym + 0x8000($1)

# CHECK:      Format: COFF-Alpha
# CHECK:      AddressSize: 32bit
# CHECK:      Machine: IMAGE_FILE_MACHINE_ALPHA (0x184)
# CHECK:      Relocations [
# CHECK:        Section (1) .text {
# CHECK-NEXT:     0x0 IMAGE_REL_ALPHA_REFHI sym
# CHECK-NEXT:     0x0 IMAGE_REL_ALPHA_PAIR
# CHECK-NEXT:     0x4 IMAGE_REL_ALPHA_REFLO sym
# CHECK-NEXT:     0x8 IMAGE_REL_ALPHA_REFHI sym
# CHECK-NEXT:     0x8 IMAGE_REL_ALPHA_PAIR
# CHECK-NEXT:     0xC IMAGE_REL_ALPHA_REFLO sym
# CHECK-NEXT:   }
# CHECK-NEXT: ]
# CHECK:      Hex dump of section '.text':
# CHECK-NEXT: 0x00000000 00001f24 fcff0020 01003f24 00802120
