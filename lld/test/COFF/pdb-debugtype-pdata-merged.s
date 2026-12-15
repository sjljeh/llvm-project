# REQUIRES: x86
# RUN: rm -rf %t && split-file %s %t
# RUN: llvm-mc -triple=x86_64-windows-msvc -filetype=obj %t/pdata-merged.s -o %t/pdata-merged.obj
# RUN: llvm-mc -triple=x86_64-windows-msvc -filetype=obj %t/delay-only.s -o %t/delay-only.obj
# RUN: llvm-lib -machine:x64 -def:%t/foo.def -out:%t/foo.lib

# --- /debugtype:pdata + /merge:.pdata=.rdata still emits [Pdata] ---
# RUN: lld-link /subsystem:console /entry:main /nodefaultlib /debug /debugtype:pdata \
# RUN:   /merge:.pdata=.rdata /pdb:%t/merged.pdb /out:%t/merged.exe %t/pdata-merged.obj
# RUN: llvm-pdbutil dump -streams %t/merged.pdb | FileCheck %s --check-prefix=PDATA-MERGED
# PDATA-MERGED-DAG: [Pdata]
# PDATA-MERGED-DAG: [Xdata]

# --- /debugtype:pdata + /delayload (no input .xdata) emits [Pdata] & [Xdata] ---
# RUN: lld-link /subsystem:console /entry:main /nodefaultlib /debug /debugtype:pdata \
# RUN:   /delayload:foo.dll /alternatename:__delayLoadHelper2=main \
# RUN:   /pdb:%t/delay.pdb /out:%t/delay.exe %t/delay-only.obj %t/foo.lib
# RUN: llvm-pdbutil dump -streams %t/delay.pdb | FileCheck %s --check-prefix=DELAY-XDATA
# DELAY-XDATA-DAG: [Pdata]
# DELAY-XDATA-DAG: [Xdata]

#--- foo.def
LIBRARY foo.dll
EXPORTS
  foo_fn

#--- pdata-merged.s
.text
.globl main
.seh_proc main
main:
  subq $40, %rsp
  .seh_stackalloc 40
  .seh_endprologue
  addq $40, %rsp
  ret
  .seh_endproc

#--- delay-only.s
.text
.globl main
main:
  call foo_fn
  ret
