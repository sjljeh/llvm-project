# REQUIRES: x86, aarch64
# RUN: rm -rf %t && split-file %s %t

# --- .def SECTIONS overrides /section:, so .bss stays separate from SHARED .data ---
# RUN: llvm-mc -triple=x86_64-windows-msvc -filetype=obj %t/shared-bss.s -o %t/shared-bss.obj
# RUN: lld-link /dll /noentry /def:%t/shared.def /section:.data,!S \
# RUN:   /out:%t/shared.dll %t/shared-bss.obj
# RUN: llvm-readobj --sections %t/shared.dll | FileCheck %s --check-prefix=SHARED-BSS

# SHARED-BSS:      Name: .bss
# SHARED-BSS:      VirtualSize: 0x4
# SHARED-BSS-NOT:  IMAGE_SCN_MEM_SHARED
# SHARED-BSS:      Name: .data
# SHARED-BSS:      VirtualSize: 0x4
# SHARED-BSS:      IMAGE_SCN_MEM_SHARED

# --- Pure ARM64EC empty EXCEPTION_TABLE preserved when .pdata is merged ---
# RUN: llvm-mc -triple=arm64ec-windows-msvc -filetype=obj %t/ec-pdata.s -o %t/ec-pdata.obj
# RUN: lld-link /dll /noentry /machine:arm64ec /merge:.pdata=.rdata \
# RUN:   /out:%t/ec-merged.dll %t/ec-pdata.obj
# RUN: llvm-readobj --file-headers %t/ec-merged.dll | FileCheck %s --check-prefix=EC-PDATA

# EC-PDATA:      ExceptionTableRVA: 0x{{[1-9a-fA-F][0-9a-fA-F]*}}
# EC-PDATA-NEXT: ExceptionTableSize: 0x0

#--- shared.def
LIBRARY shared.dll
SECTIONS
  .data READ WRITE SHARED

#--- shared-bss.s
.text
.globl main
main:
  lea g_data(%rip), %rax
  lea g_bss(%rip), %rcx
  ret
.data
.globl g_data
g_data:
  .long 1
.bss
.globl g_bss
g_bss:
  .long 0

#--- ec-pdata.s
.text
.globl "#fn"
.p2align 2
.seh_proc "#fn"
"#fn":
  .seh_endprologue
  ret
  .seh_endproc
