# REQUIRES: x86
# RUN: split-file %s %t.dir && cd %t.dir

# Verify x86-32 delay-load thunk and __tailMerge emit DIR32 and REL32 fixups.
# RUN: llvm-mc -filetype=obj -triple=i686-windows-msvc main32.s -o main32.obj
# RUN: llvm-lib -machine:x86 -def:delay32.def -out:delay32.lib
# RUN: lld-link /safeseh:no /entry:main /nodefaultlib /debug /Brepro /debugtype:cv,fixup \
# RUN:   /pdb:app32.pdb /out:app32.exe /delayload:delay32.dll \
# RUN:   /alternatename:___delayLoadHelper2@8=_main main32.obj delay32.lib
# RUN: llvm-pdbutil dump --fixups app32.pdb | FileCheck %s

# CHECK: Fixup Data
# CHECK-DAG: | .text {{.*}} | .data  | I386_DIR32 | 0x0000 | DATA
# CHECK-DAG: | .text {{.*}} | .text  | I386_REL32 | 0x0000 | DATA
# CHECK-DAG: | .text {{.*}} | .rdata | I386_DIR32 | 0x0000 | DATA
# CHECK-DAG: | .text {{.*}} | .text  | I386_REL32 | 0x8000 | FUNCTION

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
