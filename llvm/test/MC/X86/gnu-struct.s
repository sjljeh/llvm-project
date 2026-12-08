# RUN: llvm-mc -triple=x86_64-unknown-linux -filetype=obj %s -o %t.o
# RUN: llvm-readobj --sections --hex-dump=.text --hex-dump=.data %t.o | FileCheck %s
# RUN: not llvm-mc -triple=x86_64-unknown-linux -defsym ERR=1 %s -o /dev/null 2>&1 | FileCheck %s --check-prefix=ERR

# CHECK:      Name: .text
# CHECK:      Size: 10
# CHECK:      Name: .data
# CHECK:      Size: 1
# CHECK:      Hex dump of section '.text':
# CHECK-NEXT: 0x00000000 00041020 242c303c 3c3c
# CHECK:      Hex dump of section '.data':
# CHECK-NEXT: 0x00000000 7f

        .text
        .data

        .struct
f0:     .zero 4
f1:     .fill 2, 4, 0
        . = . + 4
f2:     .octa 0
f3:     .float 0.0
f4:     .double 0.0
        .subsection 1
f5:     .ds.w 2
f6:     .dcb.l 1, 0
        .org 0x3c
f7:
size = .

        .pushsection .rodata
        .byte 0
        .popsection
f8 = .

        .previous
        .byte 0x7f

        .text
        .byte f0, f1, f2, f3, f4, f5, f6, f7, f8, size

.ifdef ERR
        .comm csym, 4
        .struct 0
# ERR: error: symbol 'csym' is already defined
csym:   .space 4
# ERR: error: non-zero data expression is not allowed in '.struct'
        .long 42
# ERR: error: non-zero fill value is not allowed in '.struct'
        .space 4, 1
# ERR: error: instructions are not allowed in '.struct'
        nop
.endif
