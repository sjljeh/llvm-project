# REQUIRES: alpha
# RUN: llvm-mc -triple=alpha-unknown-linux-gnu -filetype=obj %s -o %t.o
# RUN: ld.lld --taso -o %t.taso %t.o
# RUN: llvm-readobj --file-headers --program-headers %t.taso | FileCheck %s
# RUN: ld.lld -taso -o %t.taso2 %t.o
# RUN: llvm-readobj --file-headers --program-headers %t.taso2 | FileCheck %s
# RUN: not ld.lld --taso --image-base=0x80000000 -o %t.fail %t.o 2>&1 | \
# RUN:   FileCheck %s --check-prefix=ERR

# CHECK:      Machine: EM_ALPHA (0x9026)
# CHECK:      Entry: 0x120{{[0-9A-Fa-f]+}}
# CHECK:      Flags [ (0x1)
# CHECK:      Type: PT_LOAD
# CHECK:      VirtualAddress: 0x12000000

# ERR: error: PT_LOAD segment at 0x80000000 of size 0x{{[0-9a-f]+}} exceeds 31-bit TASO address space (< 0x80000000)

.text
.globl _start
.type _start,@function
_start:
  ldah $29,0($27) !gpdisp!1
  lda $29,0($29) !gpdisp!1
  ldq $1,datum($29) !literal!2
  ret
.size _start,.-_start

.data
.globl datum
datum:
  .long _start
  .quad _gp
