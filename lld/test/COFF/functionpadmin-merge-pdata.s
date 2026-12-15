# REQUIRES: x86
# RUN: llvm-mc -triple=x86_64-windows-msvc -filetype=obj %s -o %t.obj
# RUN: lld-link /machine:x64 /subsystem:console /entry:main /functionpadmin:6 /merge:.pdata=.text /out:%t6.exe %t.obj
# RUN: llvm-readobj --file-headers %t6.exe | FileCheck %s
# RUN: lld-link /machine:x64 /subsystem:console /entry:main /functionpadmin:12 /merge:.pdata=.text /out:%t12.exe %t.obj
# RUN: llvm-readobj --file-headers %t12.exe | FileCheck %s

# /FUNCTIONPADMIN + /MERGE:.pdata=.text must NOT insert 0xCC hotpatch
# padding before non-code .pdata chunks merged into .text (which otherwise
# fails with unexpected .pdata size or injects {0xCCCCCCCC, ...} entries).

# CHECK: ExceptionTableRVA: 0x10
# CHECK: ExceptionTableSize: 0x24

.section .text,"xr",one_only,f1
.globl f1
.seh_proc f1
f1:
  subq $40, %rsp
  .seh_stackalloc 40
  .seh_endprologue
  addq $40, %rsp
  ret
  .seh_endproc

.section .text,"xr",one_only,f2
.globl f2
.seh_proc f2
f2:
  subq $48, %rsp
  .seh_stackalloc 48
  .seh_endprologue
  addq $48, %rsp
  ret
  .seh_endproc

.section .text,"xr"
.globl main
.seh_proc main
main:
  subq $40, %rsp
  .seh_stackalloc 40
  .seh_endprologue
  call f1
  call f2
  addq $40, %rsp
  ret
  .seh_endproc
