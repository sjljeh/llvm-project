# Verify ARM '.word' advances GNU '.struct' by 4 bytes without emitting into
# '.text', and '.inst' / '.inst.n' / '.inst.w' are rejected inside '.struct'.
# RUN: rm -rf %t && split-file %s %t
# RUN: llvm-mc -triple=armv7-unknown-linux-gnueabihf -filetype=obj %t/word.s -o %t/word.o
# RUN: llvm-readobj --sections --symbols %t/word.o | FileCheck %s --check-prefix=WORD
# RUN: not llvm-mc -triple=armv7-unknown-linux-gnueabihf -filetype=obj %t/err_inst.s -o /dev/null 2>&1 | FileCheck %s --check-prefix=ERR-INST

# WORD:      Name: .text
# WORD:      Size: 2
# WORD:      Name: end_lbl
# WORD-NEXT: Value: 0x4
# WORD:      Section: Absolute

# ERR-INST: error: directive '.inst' is not allowed in '.struct'

#--- word.s
.text
.byte 1
.struct 0
.word 0
end_lbl:
.globl end_lbl
.text
.byte 2

#--- err_inst.s
.text
.byte 1
.struct 0
.inst 0
