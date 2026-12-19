# REQUIRES: ppc
# RUN: split-file %s %t.dir
# RUN: llvm-mc -triple=powerpcle-pc-windows-msvc -filetype=obj %t.dir/overflow.s -o %t.ovf.obj
# RUN: not lld-link /entry:main /subsystem:console %t.ovf.obj /out:%t.ovf.exe 2>&1 | FileCheck %s --check-prefix=OVF
# RUN: llvm-mc -triple=powerpcle-pc-windows-msvc -filetype=obj %t.dir/ok_rdata.s -o %t.ok.obj
# RUN: lld-link /entry:main /subsystem:console %t.ok.obj /out:%t.ok.exe

# OVF: error: PowerPC TOC size ({{[0-9]+}} bytes) exceeds 64 KB limit

#--- overflow.s
.text
.globl ..main
..main:
  li 3, 0
  blr

.section .tocd,"dr"
.p2align 2
huge_tocd:
  .space 68000

.section .rdata,"dr"
.p2align 2
.globl main
main:
  .long ..main
  .long .toc

#--- ok_rdata.s
.text
.globl ..main
..main:
  li 3, 0
  blr

.section .rdata,"dr"
.p2align 2
.globl main
main:
  .long ..main
  .long .toc
big_rdata:
  .space 100000
