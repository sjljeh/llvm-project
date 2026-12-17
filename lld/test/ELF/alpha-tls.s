# REQUIRES: alpha
# RUN: split-file %s %t
# RUN: llvm-mc -triple=alpha-unknown-linux-gnu -filetype=obj %t/ie.s -o %t/ie.o
# RUN: ld.lld -shared -o %t/ie.so %t/ie.o
# RUN: llvm-readobj --sections --relocations --dynamic-table %t/ie.so | FileCheck %s --check-prefix=IE
# RUN: llvm-mc -triple=alpha-unknown-linux-gnu -filetype=obj %t/le.s -o %t/le.o
# RUN: ld.lld -o %t/le.exe %t/le.o
# RUN: llvm-readobj --program-headers --relocations --hex-dump=.text %t/le.exe | FileCheck %s --check-prefix=LE
# RUN: llvm-mc -triple=alpha-unknown-linux-gnu -filetype=obj %t/le-align.s -o %t/le-align.o
# RUN: ld.lld -T %t/le-align.lds -o %t/le-align.exe %t/le-align.o
# RUN: llvm-readobj --program-headers --hex-dump=.text %t/le-align.exe | FileCheck %s --check-prefix=LE-ALIGN
# RUN: llvm-mc -triple=alpha-unknown-linux-gnu -filetype=obj %t/gottprel-addend.s -o %t/gottprel-addend.o
# RUN: not ld.lld -shared -o /dev/null %t/gottprel-addend.o 2>&1 | FileCheck %s --check-prefix=GOTTPREL-ADDEND

# IE: Name: .rela.dyn
# IE: Type: SHT_RELA
# IE: FLAGS STATIC_TLS
# IE: R_ALPHA_TPREL64 tls 0x0

# LE: Type: PT_TLS
# LE: Relocations [
# LE-NEXT: ]
# LE: Hex dump of section '.text':
# LE-NEXT: 0x{{[0-9a-f]+}} 0300bb27 2080bd23 00000024 10000020

## Variant 1 TLS with p_align = 64 and p_vaddr % 64 = 32 (0x20):
##   tpoff(a) = 0 + 16 + ((0x20 - 16) & 63) = 0x20
##   tpoff(b) = 0x20 + 0x20 = 0x40
# LE-ALIGN: Type: PT_TLS
# LE-ALIGN: VirtualAddress: 0x120020020
# LE-ALIGN: Alignment: 64
# LE-ALIGN: Hex dump of section '.text':
# LE-ALIGN-NEXT: 0x120010000 00000024 20000020 00002124 40002120
# LE-ALIGN-NEXT: 0x120010010 0180fa6b

# GOTTPREL-ADDEND: error: {{.*}}R_ALPHA_GOTTPREL with a non-zero addend is unsupported

#--- ie.s
.text
.globl function
.type function,@function
function:
  ldah $29,0($27) !gpdisp!1
  lda $29,0($29) !gpdisp!1
  ldq $2,tls($29) !gottprel
  ret
.size function,.-function
.usepv function,std

.section .tdata,"awT",@progbits
.globl tls
.type tls,@tls_object
tls:
  .quad 1

#--- le.s
.text
.globl _start
.type _start,@function
_start:
  ldah $29,0($27) !gpdisp!1
  lda $29,0($29) !gpdisp!1
  ldah $0,tls($0) !tprelhi
  lda $0,tls($0) !tprello
  ret
.size _start,.-_start
.usepv _start,std

.section .tdata,"awT",@progbits
.local tls
.type tls,@tls_object
tls:
  .quad 2

#--- le-align.lds
SECTIONS {
  .text 0x120010000 : { *(.text) }
  .tdata 0x120020020 : { *(.tdata) }
  .tbss : { *(.tbss) }
}

#--- le-align.s
.text
.globl _start
_start:
  ldah $0,a($0) !tprelhi
  lda $0,a($0) !tprello
  ldah $1,b($1) !tprelhi
  lda $1,b($1) !tprello
  ret

.section .tdata,"awT",@progbits
a:
  .quad 1

.section .tbss,"awT",@nobits
.p2align 6
b:
  .quad 0

#--- gottprel-addend.s
.text
.globl function
function:
  ldq $2,tls+8($29) !gottprel
  ret

.section .tdata,"awT",@progbits
.globl tls
.type tls,@tls_object
tls:
  .quad 1
  .quad 2
