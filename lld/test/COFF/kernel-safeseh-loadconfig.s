# REQUIRES: x86
# RUN: rm -rf %t && split-file %s %t
# RUN: llvm-mc -triple=i686-windows-msvc -filetype=obj %t/k_no_seh.s -o %t/k_no_seh.obj
# RUN: llvm-mc -triple=i686-windows-msvc -filetype=obj %t/k_seh.s -o %t/k_seh.obj
# RUN: llvm-mc -triple=i686-windows-msvc -filetype=obj %t/loadcfg_k.s -o %t/loadcfg_k.obj
# RUN: llvm-mc -triple=i686-windows-msvc -filetype=obj %t/loadcfg_nonk.s -o %t/loadcfg_nonk.obj
# RUN: llvm-lib /out:%t/fakecrt_k.lib %t/loadcfg_k.obj
# RUN: llvm-lib /out:%t/fakecrt_nonk.lib %t/loadcfg_nonk.obj

# 1. /kernel without .sxdata must NOT eagerly extract non-kernel __load_config_used.
# RUN: lld-link /driver /kernel /WX /subsystem:native /entry:DriverEntry /nodefaultlib \
# RUN:   /out:%t/c1.sys %t/k_no_seh.obj %t/fakecrt_nonk.lib 2>&1 | count 0
# RUN: llvm-readobj --file-headers %t/c1.sys | FileCheck %s --check-prefix=NO-LC

# 2. /kernel /safeseh without .sxdata also does not need __load_config_used.
# RUN: lld-link /driver /kernel /safeseh /WX /subsystem:native /entry:DriverEntry /nodefaultlib \
# RUN:   /out:%t/c2.sys %t/k_no_seh.obj %t/fakecrt_k.lib 2>&1 | count 0
# RUN: llvm-readobj --file-headers %t/c2.sys | FileCheck %s --check-prefix=NO-LC

# 3. /kernel with .sxdata (implicit SafeSEH) MUST extract __load_config_used from archives.
# RUN: lld-link /driver /kernel /WX /subsystem:native /entry:DriverEntry /nodefaultlib \
# RUN:   /out:%t/c3.sys %t/k_seh.obj %t/fakecrt_k.lib 2>&1 | count 0
# RUN: llvm-readobj --file-headers --coff-load-config %t/c3.sys | FileCheck %s --check-prefix=WITH-LC

# 4. /kernel /safeseh with .sxdata MUST extract __load_config_used from archives.
# RUN: lld-link /driver /kernel /safeseh /WX /subsystem:native /entry:DriverEntry /nodefaultlib \
# RUN:   /out:%t/c4.sys %t/k_seh.obj %t/fakecrt_k.lib 2>&1 | count 0
# RUN: llvm-readobj --file-headers --coff-load-config %t/c4.sys | FileCheck %s --check-prefix=WITH-LC

# NO-LC: LoadConfigTableRVA: 0x0
# NO-LC: LoadConfigTableSize: 0x0

# WITH-LC-NOT: IMAGE_DLL_CHARACTERISTICS_NO_SEH
# WITH-LC:     LoadConfigTableRVA: 0x{{[1-9a-fA-F]}}
# WITH-LC:     SEHandlerCount: 1

#--- k_no_seh.s
.def @feat.00; .scl 3; .type 0; .endef
.globl @feat.00
@feat.00 = 0x40000001
.text
.globl _DriverEntry
_DriverEntry:
  ret

#--- k_seh.s
.def @feat.00; .scl 3; .type 0; .endef
.globl @feat.00
@feat.00 = 0x40000001
.text
.globl _DriverEntry
_DriverEntry:
  ret
.globl _my_handler
_my_handler:
  ret
.safeseh _my_handler

#--- loadcfg_k.s
.def @feat.00; .scl 3; .type 0; .endef
.globl @feat.00
@feat.00 = 0x40000001
.section .rdata,"dr"
.p2align 2
.globl __load_config_used
__load_config_used:
  .long 72
  .zero 60
  .long ___safe_se_handler_table
  .long ___safe_se_handler_count

#--- loadcfg_nonk.s
.def @feat.00; .scl 3; .type 0; .endef
.globl @feat.00
@feat.00 = 1
.section .rdata,"dr"
.p2align 2
.globl __load_config_used
__load_config_used:
  .long 72
  .zero 60
  .long ___safe_se_handler_table
  .long ___safe_se_handler_count
