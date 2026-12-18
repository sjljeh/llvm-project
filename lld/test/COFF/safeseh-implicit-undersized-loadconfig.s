# REQUIRES: x86
# RUN: split-file %s %t.dir
# RUN: llvm-mc -triple=i686-windows-msvc -filetype=obj %t.dir/h.s -o %t.h.obj
# RUN: llvm-mc -triple=i686-windows-msvc -filetype=obj %t.dir/lc.s -o %t.lc.obj
# RUN: lld-link /machine:x86 /subsystem:console /entry:main /out:%t.exe %t.h.obj %t.lc.obj 2>&1 | FileCheck %s --check-prefix=WARN
# RUN: not lld-link /machine:x86 /subsystem:console /entry:main /safeseh /out:%t.err.exe %t.h.obj %t.lc.obj 2>&1 | FileCheck %s --check-prefix=ERR

# With implicit SafeSEH (without explicit /SAFESEH) and an undersized
# _load_config_used (Size = 0x40, smaller than SafeSEH fields), lld-link must
# warn (matching MSVC LNK4239) and succeed instead of hard-erroring LNK1280.
# With explicit /SAFESEH, it must still error.

# WARN: warning:
# ERR: error:

#--- h.s
.def @feat.00; .scl 3; .type 0; .endef
.globl @feat.00
@feat.00 = 1
.safeseh _my_h
.text
.globl _my_h
_my_h: ret
.globl _main
_main:
  call _my_h
  ret

#--- lc.s
.def @feat.00; .scl 3; .type 0; .endef
.globl @feat.00
@feat.00 = 1
.section .rdata,"dr"
.p2align 2
.globl __load_config_used
__load_config_used:
  .long 0x40
  .zero 0x3c
