# REQUIRES: x86
# RUN: llvm-mc -triple=x86_64-windows-msvc -filetype=obj %s -o %t.obj
# RUN: lld-link /machine:x64 /subsystem:console /entry:main /opt:ref,icf /out:%t.exe %t.obj
# RUN: llvm-readobj --unwind %t.exe | FileCheck %s

# When identical COMDAT functions f1 and f2 are referenced by
# non-associative .pdata entries with distinct .xdata handlers (h1 vs h2), ICF
# must NOT fold f1 and f2 into the same RVA range and emit two conflicting
# RUNTIME_FUNCTION entries for the exact same StartAddress.

# CHECK:      RuntimeFunction {
# CHECK-NEXT:   StartAddress: ([[A1:0x[0-9A-Fa-f]+]])
# CHECK:      RuntimeFunction {
# CHECK-NOT:    StartAddress: ([[A1]])
# CHECK:        EndAddress:

.section .text,"xr",one_only,f1
.globl f1
f1:
  subq $40, %rsp
  addq $40, %rsp
  ret

.section .text,"xr",one_only,f2
.globl f2
f2:
  subq $40, %rsp
  addq $40, %rsp
  ret

.section .xdata,"dr"
.globl h1, h2
x1:
  .byte 0x19, 0x04, 0x01, 0x00
  .byte 0x04, 0x42, 0x00, 0x00
  .rva h1
  .long 0
x2:
  .byte 0x19, 0x04, 0x01, 0x00
  .byte 0x04, 0x42, 0x00, 0x00
  .rva h2
  .long 0

.section .pdata,"dr"
  .rva f1, f1+9, x1
  .rva f2, f2+9, x2

.section .text,"xr"
h1: movl $1, %eax; ret
h2: movl $2, %eax; ret
.globl main
main:
  call f1
  call f2
  ret
