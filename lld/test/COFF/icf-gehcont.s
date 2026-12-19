# REQUIRES: x86
# RUN: llvm-mc -triple=x86_64-windows-msvc -filetype=obj %s -o %t.obj
# RUN: lld-link /machine:x64 /subsystem:console /entry:main /guard:cf /guard:ehcont /opt:ref,icf /verbose:icf /out:%t.exe %t.obj 2>&1 | FileCheck %s --check-prefix=ICF
# RUN: llvm-readobj --coff-load-config %t.exe | FileCheck %s --check-prefix=LC

# ICF considerForICF() ignores .gfids$y, .giats$y, .gljmp$y, but omits
# .gehcont$y, preventing identical COMDATs from folding while keeping their
# EHCont target preserved.

# ICF: Selected symbol:
# ICF: Replaced symbol(s):

# LC: GuardEHContinuationCount: 1

.section .text,"xr",one_only,f2
.globl f2
f2:
  nop
  nop
  movl $1, %eax
  ret

.section .text,"xr",one_only,f1
.globl f1
f1:
  nop
f1_cont:
  nop
  movl $1, %eax
  ret
.section .gehcont$y,"dr",associative,f1
  .symidx f1_cont

.section .text,"xr"
.globl main
main:
  call f2
  call f1
  ret

.section .rdata,"dr"
.p2align 3
.globl _load_config_used
_load_config_used:
  .long 0x148
  .zero 124
  .quad __guard_fids_table
  .quad __guard_fids_count
  .long __guard_flags
  .zero 28
  .quad __guard_longjmp_table
  .quad __guard_longjmp_count
  .zero 72
  .quad __guard_eh_cont_table
  .quad __guard_eh_cont_count
  .zero 48

.def @feat.00; .scl 3; .type 0; .endef
.globl @feat.00
@feat.00 = 0x4800
