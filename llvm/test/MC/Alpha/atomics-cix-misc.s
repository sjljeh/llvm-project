# RUN: llvm-mc -triple=alpha-unknown-linux-gnu -filetype=obj %s -o - | llvm-readobj --hex-dump=.text - | FileCheck %s

.text
.globl test
test:
  ldl_l $0, 0($1)
  ldq_l $2, 8($3)
  stl_c $0, 0($1)
  stq_c $2, 8($3)
  ctpop $1, $2
  ctlz $3, $4
  cttz $5, $6
  cmpbge $7, $8, $9
  cmpbge $10, 15, $11
  rpcc $0

# CHECK:      Hex dump of section '.text':
# CHECK-NEXT: 0x00000000 000001a8 080043ac 000001b8 080043bc
# CHECK-NEXT: 0x00000010 0206e173 4406e373 6606e573 e901e840
# CHECK-NEXT: 0x00000020 ebf14141 00c01f60
