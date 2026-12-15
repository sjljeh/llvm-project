# REQUIRES: x86

# Verify PDBLinker::addPublicsToPDB() safely handles 1-byte external symbol
# names (such as "_") without reading past the end of the symbol name.

# RUN: llvm-mc -triple=x86_64-windows-msvc -filetype=obj %s -o %t.obj
# RUN: lld-link /out:%t.exe /entry:main /debug /Brepro /pdb:%t.pdb /opt:noref %t.obj
# RUN: llvm-pdbutil dump -publics %t.pdb | FileCheck %s

# CHECK: S_PUB32 {{.*}} `_`

.text
.globl main
.globl _
main:
  call _
  ret
_:
  ret
