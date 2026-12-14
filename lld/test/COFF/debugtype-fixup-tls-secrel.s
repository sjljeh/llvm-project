# REQUIRES: x86
# RUN: llvm-mc -triple=x86_64-windows-msvc -filetype=obj %s -o %t.obj
# RUN: lld-link /entry:main /nodefaultlib /debug /debugtype:cv,fixup \
# RUN:   /pdb:%t.pdb /out:%t.exe %t.obj
# RUN: llvm-pdbutil dump --fixups %t.pdb | FileCheck %s

# Verify SECREL relocations targeting a merged .tls template emit TLS fixups.
# CHECK: Fixup Data
# CHECK: | .text {{.*}} | .rdata | AMD64_SECREL | 0x2000 | TLS

.text
.globl main
main:
  movl gTlsVar@SECREL32(%rax), %eax
  ret

.section .tls,"dw"
.globl gTlsVar
gTlsVar:
  .long 42
