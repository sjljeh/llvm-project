# REQUIRES: x86
# RUN: llvm-mc -triple=x86_64-windows-msvc -filetype=obj %s -o %t.obj
# RUN: lld-link /entry:main /subsystem:console /nodefaultlib \
# RUN:   /debug /debugtype:cv,pdata /pdb:%t.pdb /out:%t.exe %t.obj
# RUN: llvm-pdbutil dump -streams %t.pdb | FileCheck %s

# Verify /debugtype:pdata emits both [Pdata] and [Xdata] DBI debug streams.
# CHECK-DAG: [Pdata]
# CHECK-DAG: [Xdata]

.text
.globl main
main:
.seh_proc main
  subq $40, %rsp
  .seh_stackalloc 40
  .seh_endprologue
  xorl %eax, %eax
  addq $40, %rsp
  retq
.seh_endproc
