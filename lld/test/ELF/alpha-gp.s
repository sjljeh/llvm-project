# REQUIRES: alpha
# RUN: split-file %s %t

## Direct _gp reference without GOT/GPREL/GPDISP relocations must still keep
## .got alive so _gp is .got + 0x8000 rather than absolute 0x8000.
# RUN: llvm-mc -triple=alpha-unknown-linux-gnu -filetype=obj %t/gp-only.s -o %t/gp-only.o
# RUN: ld.lld -o %t/gp-only.exe %t/gp-only.o
# RUN: llvm-readobj --sections --symbols %t/gp-only.exe | FileCheck %s --check-prefix=GP-ONLY

## Large .data (> 64 KiB) is placed before .got/.sdata/.sbss so R_ALPHA_GPREL16
## to .sbss stays within the signed 16-bit window around _gp.
# RUN: llvm-mc -triple=alpha-unknown-linux-gnu -filetype=obj %t/large-data.s -o %t/large-data.o
# RUN: ld.lld -o %t/large-data.exe %t/large-data.o
# RUN: llvm-readelf --sections %t/large-data.exe | FileCheck %s --check-prefix=ORDER

## R_ALPHA_GPDISP must check isInt<32>(v + 0x8000), rejecting v = 0x7fff8000
## while accepting v = 0x7fff7ffc.
# RUN: llvm-mc -triple=alpha-unknown-linux-gnu -filetype=obj %t/gpdisp.s -o %t/gpdisp.o
# RUN: ld.lld -T %t/gpdisp-ok.lds -o %t/gpdisp-ok.exe %t/gpdisp.o
# RUN: not ld.lld -T %t/gpdisp-ovf.lds -o /dev/null %t/gpdisp.o 2>&1 | FileCheck %s --check-prefix=GPDISP-OVF

## R_ALPHA_GPRELHIGH must check isInt<32>(v + 0x8000).
# RUN: llvm-mc -triple=alpha-unknown-linux-gnu -filetype=obj %t/gprelhigh.s -o %t/gprelhigh.o
# RUN: not ld.lld -T %t/gprelhigh-ovf.lds -o /dev/null %t/gprelhigh.o 2>&1 | FileCheck %s --check-prefix=GPRELHIGH-OVF

# GP-ONLY: Name: .got
# GP-ONLY: Address: 0x[[#%X,GOT:]]
# GP-ONLY: Name: _gp
# GP-ONLY-NEXT: Value: 0x[[#%X,GOT + 0x8000]]
# GP-ONLY: Section: .got

# ORDER: .data
# ORDER-NEXT: {{.*}} .got
# ORDER-NEXT: {{.*}} .sdata
# ORDER-NEXT: {{.*}} .sbss

# GPDISP-OVF: error: {{.*}}relocation R_ALPHA_GPDISP out of range: 2147483648 is not in [-2147483648, 2147483647]
# GPRELHIGH-OVF: error: {{.*}}relocation R_ALPHA_GPRELHIGH out of range: 2147483648 is not in [-2147483648, 2147483647]

#--- gp-only.s
.text
.globl _start
_start:
  ret

.data
.globl gp_ref
gp_ref:
  .quad _gp

#--- large-data.s
.text
.globl _start
_start:
  ldah $29,0($27) !gpdisp!1
  lda $29,0($29) !gpdisp!1
  lda $0,small_bss($29) !gprel
  ret

.data
  .space 0x20000

.section .sdata,"aws",@progbits
  .quad 1

.section .sbss,"aws",@nobits
small_bss:
  .space 8

#--- gpdisp.s
.text
.globl _start
_start:
  ldah $29,0($27) !gpdisp!1
  lda $29,0($29) !gpdisp!1
  ret

#--- gpdisp-ok.lds
SECTIONS {
  .text 0x10004 : { *(.text) }
  .got 0x80000000 : { *(.got) }
}

#--- gpdisp-ovf.lds
SECTIONS {
  .text 0x10000 : { *(.text) }
  .got 0x80000000 : { *(.got) }
}

#--- gprelhigh.s
.text
.globl _start
_start:
  ldah $0,far_sym($29) !gprelhigh
  lda $0,far_sym($0) !gprellow
  ret

.section .far,"aw",@progbits
far_sym:
  .quad 0

#--- gprelhigh-ovf.lds
SECTIONS {
  .text 0x10000 : { *(.text) }
  .got 0x20000 : { *(.got) }
  .far 0x80020000 : { *(.far) }
}
