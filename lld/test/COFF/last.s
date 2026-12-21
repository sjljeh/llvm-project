# REQUIRES: x86
# RUN: llvm-mc -triple=x86_64-windows-msvc -filetype=obj -o %t.obj %s

# Baseline order without /last.
# RUN: lld-link /dll /noentry /out:%t.base.dll %t.obj
# RUN: llvm-readobj --sections %t.base.dll | FileCheck %s --check-prefix=BASE
# BASE: Name: .text
# BASE: Name: .data
# BASE: Name: .pdata
# BASE: Name: .aaa
# BASE: Name: .bbb
# BASE: Name: .ccc
# BASE: Name: .disc1
# BASE: Name: .disc2
# BASE: Name: .reloc

# /last:.data moves .data after .pdata and custom non-discardable sections,
# while keeping discardable sections and .reloc at the end.
# RUN: lld-link /dll /noentry /last:.data /out:%t.lastdata.dll %t.obj
# RUN: llvm-readobj --sections %t.lastdata.dll | FileCheck %s --check-prefix=LASTDATA
# LASTDATA: Name: .text
# LASTDATA: Name: .pdata
# LASTDATA: Name: .aaa
# LASTDATA: Name: .bbb
# LASTDATA: Name: .ccc
# LASTDATA: Name: .data
# LASTDATA: Name: .disc1
# LASTDATA: Name: .disc2
# LASTDATA: Name: .reloc

# Multiple /last flags preserve CLI order; repeated section uses its last position.
# RUN: lld-link /dll /noentry /last:.aaa /last:.bbb /last:.ccc /last:.aaa /out:%t.dup.dll %t.obj
# RUN: llvm-readobj --sections %t.dup.dll | FileCheck %s --check-prefix=DUP
# DUP: Name: .text
# DUP: Name: .data
# DUP: Name: .pdata
# DUP: Name: .bbb
# DUP: Name: .ccc
# DUP: Name: .aaa
# DUP: Name: .disc1
# DUP: Name: .disc2
# DUP: Name: .reloc

# /last is case-sensitive and ignores non-existent section names.
# RUN: lld-link /dll /noentry /last:.AAA /last:.nope /out:%t.case.dll %t.obj
# RUN: llvm-readobj --sections %t.case.dll | FileCheck %s --check-prefix=BASE

# /last on a discardable section orders within the discardable rank group.
# RUN: lld-link /dll /noentry /last:.disc1 /last:.data /out:%t.disc.dll %t.obj
# RUN: llvm-readobj --sections %t.disc.dll | FileCheck %s --check-prefix=DISC
# DISC: Name: .text
# DISC: Name: .pdata
# DISC: Name: .aaa
# DISC: Name: .bbb
# DISC: Name: .ccc
# DISC: Name: .data
# DISC: Name: .disc2
# DISC: Name: .disc1
# DISC: Name: .reloc

# /last applies to output section names after /merge.
# RUN: lld-link /dll /noentry /merge:.aaa=.bbb /last:.aaa /out:%t.mergesrc.dll %t.obj
# RUN: llvm-readobj --sections %t.mergesrc.dll | FileCheck %s --check-prefix=MERGESRC
# MERGESRC: Name: .text
# MERGESRC: Name: .data
# MERGESRC: Name: .pdata
# MERGESRC: Name: .bbb
# MERGESRC: Name: .ccc
# MERGESRC: Name: .disc1
# MERGESRC: Name: .disc2
# MERGESRC: Name: .reloc

# RUN: lld-link /dll /noentry /merge:.aaa=.bbb /last:.bbb /out:%t.mergedst.dll %t.obj
# RUN: llvm-readobj --sections %t.mergedst.dll | FileCheck %s --check-prefix=MERGEDST
# MERGEDST: Name: .text
# MERGEDST: Name: .data
# MERGEDST: Name: .pdata
# MERGEDST: Name: .ccc
# MERGEDST: Name: .bbb
# MERGEDST: Name: .disc1
# MERGEDST: Name: .disc2
# MERGEDST: Name: .reloc

# Empty /last: argument is an error.
# RUN: not lld-link /dll /noentry /last: /out:%t.err.dll %t.obj 2>&1 | FileCheck %s --check-prefix=ERR
# ERR: /last: missing section name

.text
.globl func
.seh_proc func
func:
  .seh_endprologue
  ret
  .seh_endproc

.data
.globl ptr
ptr:
  .quad func

.section .aaa,"drw"
  .long 1

.section .bbb,"drw"
  .long 2

.section .ccc,"drw"
  .long 3

.section .disc1,"drD"
  .long 4

.section .disc2,"drD"
  .long 5
