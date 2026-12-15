# REQUIRES: x86
# RUN: llvm-mc -triple=x86_64-windows-msvc -filetype=obj -o %t.obj %s

# /verbose:ref reports discarded symbols without needing bare /verbose.
# RUN: lld-link /out:%t1.exe /entry:main /subsystem:console /nodefaultlib \
# RUN:   /opt:ref,noicf /verbose:ref %t.obj 2>&1 | FileCheck --check-prefix=REF %s
# REF: Discarded dead_fn from {{.*}}
# REF-NOT: Reading

# /verbose:icf reports folded symbols and total savings without bare /verbose.
# RUN: lld-link /out:%t2.exe /entry:main /subsystem:console /nodefaultlib \
# RUN:   /include:f1 /include:f2 /opt:ref,icf /verbose:icf %t.obj 2>&1 | \
# RUN:   FileCheck --check-prefix=ICF %s
# ICF: Selected symbol:
# ICF-NEXT: f1 from {{.*}}
# ICF-NEXT: Replaced symbol(s):
# ICF-NEXT: f2 from {{.*}}
# ICF: ICF total savings: {{[0-9]+}} bytes
# ICF-NOT: Reading

.section .text$main,"xr",one_only,main
.globl main
main:
  ret

.section .text$dead_fn,"xr",one_only,dead_fn
.globl dead_fn
dead_fn:
  movl $42, %eax
  ret

.section .text,"xr",one_only,f1
.globl f1
f1:
  movl $7, %eax
  ret

.section .text,"xr",one_only,f2
.globl f2
f2:
  movl $7, %eax
  ret
