# REQUIRES: x86
# RUN: split-file %s %t.dir && cd %t.dir
# RUN: llvm-mc -filetype=obj -triple=x86_64-windows-msvc main.s -o main.obj
# RUN: llvm-lib -machine:x64 -def:delay.def -out:delay.lib

# Verify DelayDirectoryChunk emits BoundDelayImportTable (+20) and
# UnloadDelayImportTable (+24) fixups when present (/delay:unload).
# RUN: lld-link /entry:main /nodefaultlib /debug /Brepro /debugtype:cv,fixup \
# RUN:   /pdb:app.pdb /out:app.exe /delayload:delay.dll /delay:unload \
# RUN:   /alternatename:__delayLoadHelper2=main main.obj delay.lib
# RUN: llvm-readobj --file-headers --coff-imports app.exe > out.txt
# RUN: llvm-pdbutil dump --fixups app.pdb >> out.txt
# RUN: FileCheck %s < out.txt

# CHECK-DAG: DelayImportDescriptorRVA: 0x[[#%X,DELAY:]]
# CHECK-DAG: BoundDelayImportTable: 0x[[#%X,BOUND:]]
# CHECK-DAG: UnloadDelayImportTable: 0x[[#%X,UNLOAD:]]
# CHECK: Fixup Data
# CHECK-DAG: [[#%.8X,DELAY + 20]] | .rdata | [[#%.8X,BOUND]] | .rdata | AMD64_ADDR32NB | 0x0000 | DATA
# CHECK-DAG: [[#%.8X,DELAY + 24]] | .rdata | [[#%.8X,UNLOAD]] | .rdata | AMD64_ADDR32NB | 0x0000 | DATA

#--- delay.def
LIBRARY delay.dll
EXPORTS
  DelayFn

#--- main.s
.text
.globl main
main:
  call DelayFn
  ret
