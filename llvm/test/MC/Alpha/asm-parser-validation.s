# RUN: split-file %s %t
# RUN: not llvm-mc -triple=alpha-unknown-linux-gnu %t/bad-br.s -o /dev/null 2>&1 | FileCheck %s --check-prefix=BAD-BR
# RUN: not llvm-mc -triple=alpha-unknown-linux-gnu %t/bad-bsr.s -o /dev/null 2>&1 | FileCheck %s --check-prefix=BAD-BSR
# RUN: not llvm-mc -triple=alpha-unknown-linux-gnu %t/bad-ret.s -o /dev/null 2>&1 | FileCheck %s --check-prefix=BAD-RET
# RUN: not llvm-mc -triple=alpha-unknown-linux-gnu %t/bad-ret-garbage.s -o /dev/null 2>&1 | FileCheck %s --check-prefix=BAD-RET-GARBAGE
# RUN: not llvm-mc -triple=alpha-unknown-linux-gnu %t/bad-fpr-in-addq.s -o /dev/null 2>&1 | FileCheck %s --check-prefix=BAD-GPR
# RUN: not llvm-mc -triple=alpha-unknown-linux-gnu %t/bad-gpr-in-ldt.s -o /dev/null 2>&1 | FileCheck %s --check-prefix=BAD-FPR
# RUN: llvm-mc -triple=alpha-pc-windows-msvc -target-abi=taso -filetype=obj %t/dollar-label.s -o - | llvm-readobj --relocations - | FileCheck %s --check-prefix=DOLLAR
# RUN: llvm-mc -triple=alpha-unknown-linux-gnu -filetype=obj %t/usepv-hidden.s -o - | llvm-readobj --symbols - | FileCheck %s --check-prefix=USEPV
# RUN: llvm-mc -triple=alpha-unknown-linux-gnu -filetype=obj %t/aliases.s -o - | llvm-readobj --hex-dump=.text - | FileCheck %s --check-prefix=ALIASES

# BAD-BR: error: br link register must be $31
# BAD-BSR: error: bsr link register must be $26
# BAD-RET: error: ret return-address register must be $26
# BAD-RET-GARBAGE: error: expected Alpha register
# BAD-GPR: error: expected Alpha integer register
# BAD-FPR: error: expected Alpha floating-point register

# DOLLAR:      Relocations [
# DOLLAR:        Section (1) .text {
# DOLLAR-NEXT:     0x4 IMAGE_REL_ALPHA_BRADDR $ehgcr_ext
# DOLLAR-NEXT:   }
# DOLLAR-NEXT: ]

# USEPV:      Name: hidden_fn
# USEPV:      Other [ (0x8A)
# USEPV-NEXT:   STV_HIDDEN (0x2)

# ALIASES:      Hex dump of section '.text':
# ALIASES-NEXT: 0x00000000 f0ffde23 00005eb7 00041f42 00005ea7
# ALIASES-NEXT: 0x00000010 1000de23 0000e0c3 0180fa6b

#--- bad-br.s
.text
  br $0, 1f
1:
  ret

#--- bad-bsr.s
.text
  bsr $1, target

#--- bad-ret.s
.text
  ret $31, ($0), 1

#--- bad-ret-garbage.s
.text
  ret garbage

#--- bad-fpr-in-addq.s
.text
  addq $f0, $1, $2

#--- bad-gpr-in-ldt.s
.text
  ldt $0, 0($1)

#--- dollar-label.s
.text
.globl eh_test
eh_test:
  br $31, $ehgcr_0
  bsr $26, $ehgcr_ext
$ehgcr_0:
  ret

#--- usepv-hidden.s
.text
.globl hidden_fn
.hidden hidden_fn
hidden_fn:
  ret
.usepv hidden_fn, std

#--- aliases.s
.text
.globl aliases
aliases:
  lda $sp, -16($sp)
  stq $ra, 0($sp)
  addq $a0, $zero, $v0
  ldq $ra, 0($sp)
  lda $sp, 16($sp)
  br $zero, 1f
1:
  ret $zero, ($ra), 1
