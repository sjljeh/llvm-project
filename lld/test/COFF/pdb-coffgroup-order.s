# REQUIRES: x86
# RUN: llvm-mc -triple=x86_64-windows-msvc -filetype=obj %s -o %t.obj
# RUN: lld-link /entry:main /nodefaultlib /opt:noref /debug /Brepro /pdb:%t.pdb \
# RUN:   /merge:.aaa=.rdata /out:%t.exe %t.obj
# RUN: llvm-pdbutil dump -symbols %t.pdb | FileCheck %s

# Verify S_COFFGROUP records in the linker module are ordered by RVA rather
# than section name: .rdata starts at offset 0 and merged .aaa follows it.
# CHECK:      S_SECTION {{.*}} `.rdata`
# CHECK:      S_COFFGROUP {{.*}} `.rdata`
# CHECK-NEXT:   length = 4, addr = 0002:0000
# CHECK:      S_COFFGROUP {{.*}} `.aaa`
# CHECK-NEXT:   length = 4, addr = 0002:{{[0-9a-fA-F]+}}

.text
.globl main
main:
  ret

.section .rdata,"dr"
  .long 0x11223344

.section .aaa,"dr"
  .long 0x55667788
