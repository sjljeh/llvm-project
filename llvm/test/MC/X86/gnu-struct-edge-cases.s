# RUN: rm -rf %t && split-file %s %t
# RUN: llvm-mc -triple=x86_64-pc-windows-msvc -filetype=obj %t/even.s -o %t/even.obj
# RUN: llvm-readobj --symbols --hex-dump=.text %t/even.obj | FileCheck %s --check-prefix=EVEN
# RUN: llvm-mc -triple=x86_64-unknown-linux -filetype=obj %t/pushprev.s -o %t/pushprev.o
# RUN: llvm-readobj --symbols %t/pushprev.o | FileCheck %s --check-prefix=PUSHPREV
# RUN: not llvm-mc -triple=x86_64-pc-windows-msvc -filetype=obj %t/err_nops.s -o /dev/null 2>&1 | FileCheck %s --check-prefix=ERR-NOPS
# RUN: not llvm-mc -triple=x86_64-pc-windows-msvc -filetype=obj %t/err_rva.s -o /dev/null 2>&1 | FileCheck %s --check-prefix=ERR-RVA
# RUN: not llvm-mc -triple=x86_64-pc-windows-msvc -filetype=obj %t/err_secrel.s -o /dev/null 2>&1 | FileCheck %s --check-prefix=ERR-SECREL
# RUN: not llvm-mc -triple=x86_64-unknown-linux -filetype=obj %t/err_reloc.s -o /dev/null 2>&1 | FileCheck %s --check-prefix=ERR-RELOC
# RUN: not llvm-mc -triple=x86_64-unknown-linux -filetype=obj %t/err_prefalign.s -o /dev/null 2>&1 | FileCheck %s --check-prefix=ERR-PREFALIGN

# EVEN:      Name: f_after_even
# EVEN-NEXT: Value: 2
# EVEN-NEXT: Section: IMAGE_SYM_ABSOLUTE
# EVEN:      Hex dump of section '.text':
# EVEN-NEXT: 0x00000000 aabb

# PUSHPREV:      Name: f_prev
# PUSHPREV-NEXT: Value: 0x10
# PUSHPREV:      Section: Absolute
# PUSHPREV:      Name: f_pop
# PUSHPREV-NEXT: Value: 0x14
# PUSHPREV:      Section: Absolute

# ERR-NOPS:      error: directive '.nops' is not allowed in '.struct'
# ERR-RVA:       error: directive '.rva' is not allowed in '.struct'
# ERR-SECREL:    error: directive '.secrel32' is not allowed in '.struct'
# ERR-RELOC:     error: directive '.reloc' is not allowed in '.struct'
# ERR-PREFALIGN: error: directive '.prefalign' is not allowed in '.struct'

#--- even.s
.text
.byte 0xAA
.struct 1
.even
f_after_even:
.globl f_after_even
.text
.byte 0xBB

#--- pushprev.s
.text
.byte 1
.struct 16
.pushsection .data
.byte 2
.previous
f_prev:
.globl f_prev
.space 4
.previous
.popsection
f_pop:
.globl f_pop

#--- err_nops.s
.text
.struct 0
.nops 4

#--- err_rva.s
.text
foo:
.struct 0
.rva foo

#--- err_secrel.s
.text
foo:
.struct 0
.secrel32 foo

#--- err_reloc.s
.text
.long 0
.struct 0
.reloc 0, R_X86_64_NONE, foo

#--- err_prefalign.s
.text
foo:
.byte 1
.struct 0
.prefalign 4, foo, nop
