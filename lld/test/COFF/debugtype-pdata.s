# REQUIRES: x86
# RUN: llvm-mc -triple=x86_64-windows-msvc -filetype=obj %s -o %t.obj
# RUN: lld-link /entry:main /subsystem:console /nodefaultlib \
# RUN:   /debug /Brepro /debugtype:cv,pdata /pdb:%t.pdb /out:%t.exe %t.obj
# RUN: llvm-pdbutil dump -streams %t.pdb | FileCheck %s

# Also verify /driver:wdm /debug enables /debugtype:pdata by default.
# RUN: lld-link /driver:wdm /subsystem:native /entry:main /nodefaultlib \
# RUN:   /debug /Brepro /pdb:%t-wdm.pdb /out:%t-wdm.sys %t.obj
# RUN: llvm-pdbutil dump -streams %t-wdm.pdb | FileCheck %s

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
