# REQUIRES: x86
# RUN: llvm-mc -triple=x86_64-windows-msvc -filetype=obj %s -o %t.obj

# Conflicting /alternatename: on the same source symbol silently keeps the
# first target (matching MSVC link.exe), even under /WX.
# RUN: lld-link /wx /entry:main /subsystem:console /nodefaultlib \
# RUN:   /alternatename:alias_fn=target_first /alternatename:alias_fn=target_second \
# RUN:   /out:%t.exe %t.obj 2>&1 | count 0
# RUN: llvm-objdump -d %t.exe | FileCheck %s --check-prefix=DISASM

# Verify main calls target_first (movl $0x11, %eax) rather than target_second (movl $0x22, %eax).
# DISASM:      b8 11 00 00 00  movl $0x11, %eax
# DISASM:      c3              retq
# DISASM-NOT:  b8 22 00 00 00

.text
.globl target_first
target_first:
  movl $0x11, %eax
  ret

.section .text$second,"xr",one_only,target_second
.globl target_second
target_second:
  movl $0x22, %eax
  ret

.text
.globl main
main:
  jmp alias_fn
