# REQUIRES: x86
# RUN: rm -rf %t && split-file %s %t
# RUN: llvm-mc -triple=x86_64-windows-msvc -filetype=obj %t/main.s -o %t/main.obj
# RUN: llvm-lib -machine:x64 -def:%t/foo.def -out:%t/foo.lib
# RUN: lld-link /machine:x64 /subsystem:console /entry:main /nodefaultlib /debug /debugtype:pdata \
# RUN:   /merge:.xdata=.myxdata /delayload:foo.dll /alternatename:__delayLoadHelper2=main \
# RUN:   /pdb:%t/out.pdb /out:%t/out.exe %t/main.obj %t/foo.lib
# RUN: llvm-pdbutil dump -streams %t/out.pdb | FileCheck %s

# With /DEBUGTYPE:PDATA + /DELAYLOAD + /MERGE:.xdata=.myxdata,
# TailMergeUnwindInfo lands in .rdata and locks xdataHost = rdataSec, dropping
# all real input .xdata (from .myxdata) from PDB [Xdata] (only 40 bytes =
# 32B header + 8B TailMergeUnwindInfo instead of including main's .xdata too).

# CHECK: Stream {{ *[0-9]+}} ({{ *}}48 bytes): [Xdata]

#--- foo.def
LIBRARY foo.dll
EXPORTS
  foo_fn

#--- main.s
.text
.globl main
.seh_proc main
main:
  subq $40, %rsp
  .seh_stackalloc 40
  .seh_endprologue
  call foo_fn
  addq $40, %rsp
  ret
  .seh_endproc
