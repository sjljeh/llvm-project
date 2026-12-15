# REQUIRES: x86
# RUN: llvm-mc -triple=x86_64-windows-msvc -filetype=obj %s -o %t.obj

# Transitive /alternatename chain: target -> mid -> fallback.
# RUN: lld-link /entry:main /subsystem:console /nodefaultlib /out:%t.exe \
# RUN:   /alternatename:target=mid /alternatename:mid=fallback %t.obj

# Cycle in /alternatename must terminate cleanly and report undefined symbol.
# RUN: env LLD_IN_TEST=1 not lld-link /entry:main /subsystem:console /nodefaultlib /out:%t2.exe \
# RUN:   /alternatename:target=mid /alternatename:mid=target %t.obj 2>&1 | FileCheck %s --check-prefix=CYCLE
# CYCLE: error: undefined symbol: target

.text
.globl main, fallback
main:
  jmp target
fallback:
  movl $11, %eax
  ret
