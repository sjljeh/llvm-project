# REQUIRES: x86
# RUN: llvm-mc -triple=x86_64-windows-msvc -filetype=obj %s -o %t.obj
# RUN: lld-link /entry:main /nodefaultlib /opt:noref /debug /Brepro /pdb:%t.pdb \
# RUN:   /merge:.aaa=.rdata /out:%t.exe %t.obj
# RUN: llvm-pdbutil dump -symbols %t.pdb | FileCheck %s

# Verify S_COFFGROUP records in the linker module are ordered by RVA rather
# than section name:
# - In .rdata, explicitly merged .aaa sorts before .rdata (matching link.exe).
# - In .data, .data starts at offset 0 and merged .bss follows it even though
#   '.bss' < '.data' alphabetically.
# CHECK:      S_SECTION {{.*}} `.rdata`
# CHECK:      S_COFFGROUP {{.*}} `.aaa`
# CHECK-NEXT:   length = 4, addr = 0002:0000
# CHECK:      S_COFFGROUP {{.*}} `.rdata`
# CHECK-NEXT:   length = 4, addr = 0002:0004
# CHECK:      S_SECTION {{.*}} `.data`
# CHECK:      S_COFFGROUP {{.*}} `.data`
# CHECK-NEXT:   length = 4, addr = 0003:0000
# CHECK:      S_COFFGROUP {{.*}} `.bss`
# CHECK-NEXT:   length = 4, addr = 0003:0004

.text
.globl main
main:
  ret

.section .rdata,"dr"
  .long 0x11223344

.section .aaa,"dr"
  .long 0x55667788

.data
  .long 0x99aabbcc

.bss
  .zero 4
