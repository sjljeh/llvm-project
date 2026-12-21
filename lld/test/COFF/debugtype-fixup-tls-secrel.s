# REQUIRES: x86
# RUN: llvm-mc -triple=x86_64-windows-msvc -filetype=obj %s -o %t.obj

# Verify SECREL relocations targeting a standalone .tls template emit TLS fixups.
# RUN: lld-link /entry:main /nodefaultlib /merge:.tls=.tls /debug /Brepro /debugtype:cv,fixup \
# RUN:   /pdb:%t-standalone.pdb /out:%t-standalone.exe %t.obj
# RUN: llvm-pdbutil dump --fixups %t-standalone.pdb | FileCheck --check-prefix=STANDALONE %s

# STANDALONE: Fixup Data
# STANDALONE: | .text | 00003000 | .tls | AMD64_SECREL | 0x2000 | TLS

# Verify SECREL relocations targeting a default-merged .tls template emit TLS fixups.
# RUN: lld-link /entry:main /nodefaultlib /debug /Brepro /debugtype:cv,fixup \
# RUN:   /pdb:%t-merged.pdb /out:%t-merged.exe %t.obj
# RUN: llvm-pdbutil dump --fixups %t-merged.pdb | FileCheck --check-prefix=MERGED %s

# MERGED: Fixup Data
# MERGED: | .text | 000020{{[0-9a-fA-F]+}} | .rdata | AMD64_SECREL | 0x2000 | TLS

.text
.globl main
main:
  movl rdata_anchor(%rip), %ecx
  movl gTlsVar@SECREL32(%rax), %eax
  addl %ecx, %eax
  ret

.section .rdata,"dr"
rdata_anchor:
  .long 1

.section .tls,"dw"
.globl gTlsVar
gTlsVar:
  .long 42
