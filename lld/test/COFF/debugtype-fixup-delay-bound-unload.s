# REQUIRES: x86
# RUN: split-file %s %t.dir && cd %t.dir
# RUN: llvm-mc -filetype=obj -triple=x86_64-windows-msvc main.s -o main.obj
# RUN: llvm-lib -machine:x64 -def:delay.def -out:delay.lib

# Verify DelayDirectoryChunk emits BoundDelayImportTable (+20) and
# UnloadDelayImportTable (+24) fixups when present (/delay:unload).
# RUN: lld-link /entry:main /nodefaultlib /debug /debugtype:cv,fixup \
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

# Also verify x86-32 delay-load thunk and __tailMerge emit DIR32 and REL32 fixups.
# RUN: llvm-mc -filetype=obj -triple=i686-windows-msvc main32.s -o main32.obj
# RUN: llvm-lib -machine:x86 -def:delay32.def -out:delay32.lib
# RUN: lld-link /safeseh:no /entry:main /nodefaultlib /debug /debugtype:cv,fixup \
# RUN:   /pdb:app32.pdb /out:app32.exe /delayload:delay32.dll \
# RUN:   /alternatename:___delayLoadHelper2@8=_main main32.obj delay32.lib
# RUN: llvm-pdbutil dump --fixups app32.pdb | FileCheck %s --check-prefix=X86

# X86: Fixup Data
# X86-DAG: | .text {{.*}} | .data  | I386_DIR32 | 0x0000 | DATA
# X86-DAG: | .text {{.*}} | .text  | I386_REL32 | 0x0000 | DATA
# X86-DAG: | .text {{.*}} | .rdata | I386_DIR32 | 0x0000 | DATA
# X86-DAG: | .text {{.*}} | .text  | I386_REL32 | 0x8000 | FUNCTION

#--- delay32.def
LIBRARY delay32.dll
EXPORTS
  DelayFn

#--- main32.s
.text
.globl _main
_main:
  call _DelayFn
  ret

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
