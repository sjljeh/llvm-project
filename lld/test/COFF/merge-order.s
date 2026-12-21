# REQUIRES: x86
# RUN: llvm-mc -triple=x86_64-windows-msvc -filetype=obj -o %t.obj %s

# Explicit /merge: orders merged sections lexicographically (ASCII, case-sensitive)
# by original input section name, independent of CLI option order, while keeping
# .bss at the end of .data.
# RUN: lld-link /dll /noentry /export:foo /map:%t.c1.map \
# RUN:   /merge:.MBDATA=.text /merge:.ZZZ=.text /merge:.aaa=.text /merge:.zzz=.text \
# RUN:   /merge:AAA=.text /merge:INIT=.text /merge:aaa=.text \
# RUN:   /merge:.adata=.data /merge:.zdata=.data /merge:.edata=.rdata \
# RUN:   /out:%t.c1.dll %t.obj
# RUN: FileCheck %s --check-prefix=C1 < %t.c1.map

# Reversed CLI option order produces identical chunk order.
# RUN: lld-link /dll /noentry /export:foo /map:%t.c2.map \
# RUN:   /merge:aaa=.text /merge:INIT=.text /merge:AAA=.text /merge:.zzz=.text \
# RUN:   /merge:.aaa=.text /merge:.ZZZ=.text /merge:.MBDATA=.text \
# RUN:   /merge:.zdata=.data /merge:.adata=.data /merge:.edata=.rdata \
# RUN:   /out:%t.c2.dll %t.obj
# RUN: FileCheck %s --check-prefix=C1 < %t.c2.map

# C1: 0001:00000000       s_MBDATA
# C1-NEXT: 0001:00000004       s_ZZZ
# C1-NEXT: 0001:00000008       s_aaa
# C1-NEXT: 0001:0000000c       foo
# C1-NEXT: 0001:00000010       s_zzz
# C1-NEXT: 0001:00000014       s_AAA
# C1-NEXT: 0001:00000018       s_INIT
# C1-NEXT: 0001:0000001c       s_low_aaa
# C1: 0003:00000000       s_adata
# C1-NEXT: 0003:00000004       s_data
# C1-NEXT: 0003:00000008       s_zdata
# C1-NEXT: 0003:0000000c       s_bss

# Explicit /merge:.edata=.rdata places .edata before .rdata (ExportTableRVA == .rdata VA).
# RUN: llvm-readobj --file-headers --sections %t.c1.dll | FileCheck %s --check-prefix=EDATA-EXPLICIT
# EDATA-EXPLICIT: ExportTableRVA: 0x2000
# EDATA-EXPLICIT: Name: .rdata
# EDATA-EXPLICIT: VirtualAddress: 0x2000

# Chained merge (/merge:.MBDATA=.zzz /merge:.zzz=.text) sorts .MBDATA by its
# original section name (before .text), not by intermediate .zzz.
# RUN: lld-link /dll /noentry /export:foo /map:%t.c3.map \
# RUN:   /merge:.MBDATA=.zzz /merge:.zzz=.text /out:%t.c3.dll %t.obj
# RUN: FileCheck %s --check-prefix=C3 < %t.c3.map
# C3: 0001:00000000       s_MBDATA
# C3-NEXT: 0001:00000004       foo
# C3-NEXT: 0001:00000008       s_zzz

.text
.globl foo
.p2align 2
foo:
  ret
  .byte 0x90, 0x90, 0x90

.section .MBDATA,"xr"
.globl s_MBDATA
s_MBDATA:
  .long 0x1BADB002

.section .ZZZ,"xr"
.globl s_ZZZ
s_ZZZ:
  .long 1

.section .aaa,"xr"
.globl s_aaa
s_aaa:
  .long 2

.section .zzz,"xr"
.globl s_zzz
s_zzz:
  .long 3

.section AAA,"xr"
.globl s_AAA
s_AAA:
  .long 4

.section INIT,"xr"
.globl s_INIT
s_INIT:
  .long 5

.section aaa,"xr"
.globl s_low_aaa
s_low_aaa:
  .long 6

.section .rdata,"dr"
.globl s_rdata
s_rdata:
  .long 7

.section .adata,"drw"
.globl s_adata
s_adata:
  .long 8

.data
.globl s_data
s_data:
  .long 9

.section .zdata,"drw"
.globl s_zdata
s_zdata:
  .long 10

.bss
.globl s_bss
s_bss:
  .zero 4
