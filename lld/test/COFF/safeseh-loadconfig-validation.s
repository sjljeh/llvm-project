# REQUIRES: x86
# RUN: rm -rf %t && split-file %s %t
# RUN: llvm-mc -triple=i386-pc-windows-msvc -filetype=obj %t/nolc.s -o %t/nolc.obj
# RUN: llvm-mc -triple=i386-pc-windows-msvc -filetype=obj %t/smalllc.s -o %t/smalllc.obj
# RUN: llvm-mc -triple=i386-pc-windows-msvc -filetype=obj %t/zerolc.s -o %t/zerolc.obj
# RUN: llvm-mc -triple=i386-pc-windows-msvc -filetype=obj %t/nohandlers.s -o %t/nohandlers.obj
# RUN: llvm-mc -triple=i386-pc-windows-msvc -filetype=obj %t/validlc.s -o %t/validlc.obj
# RUN: not lld-link /machine:x86 /subsystem:console /entry:start /safeseh %t/nolc.obj /out:%t/nolc.exe 2>&1 | FileCheck %s --check-prefix=ERR-NOLC
# RUN: not lld-link /machine:x86 /subsystem:console /entry:start /safeseh %t/smalllc.obj /out:%t/smalllc.exe 2>&1 | FileCheck %s --check-prefix=ERR-LC
# RUN: not lld-link /machine:x86 /subsystem:console /entry:start /safeseh %t/zerolc.obj /out:%t/zerolc.exe 2>&1 | FileCheck %s --check-prefix=ERR-LC
# RUN: lld-link /machine:x86 /subsystem:console /entry:start /safeseh %t/nohandlers.obj /out:%t/nohandlers.exe
# RUN: lld-link /machine:x86 /subsystem:console /entry:start /safeseh %t/validlc.obj /out:%t/validlc.exe
# RUN: llvm-readobj --coff-load-config %t/validlc.exe | FileCheck %s --check-prefix=VALID

# ERR-NOLC: error: LNK2001: unresolved external symbol __load_config_used
# ERR-LC: error: LNK1280: invalid load config structure for SAFESEH image

# VALID: Size: 0x48
# VALID: SEHandlerTable: 0x
# VALID: SEHandlerCount: 1

#--- nolc.s
.globl @feat.00
@feat.00 = 1
.text
.globl _start
_start:
  ret
_my_handler:
  ret
.safeseh _my_handler

#--- smalllc.s
.globl @feat.00
@feat.00 = 1
.text
.globl _start
_start:
  ret
_my_handler:
  ret
.safeseh _my_handler
.section .rdata,"dr"
.p2align 2
.globl __load_config_used
__load_config_used:
  .long 0x40
  .space 0x3C, 0

#--- zerolc.s
.globl @feat.00
@feat.00 = 1
.text
.globl _start
_start:
  ret
_my_handler:
  ret
.safeseh _my_handler
.section .rdata,"dr"
.p2align 2
.globl __load_config_used
__load_config_used:
  .long 0x48
  .space 0x44, 0

#--- nohandlers.s
.globl @feat.00
@feat.00 = 1
.text
.globl _start
_start:
  ret

#--- validlc.s
.globl @feat.00
@feat.00 = 1
.text
.globl _start
_start:
  ret
_my_handler:
  ret
.safeseh _my_handler
.section .rdata,"dr"
.p2align 2
.globl __load_config_used
__load_config_used:
  .long 0x48
  .space 0x3C, 0
  .long ___safe_se_handler_table
  .long ___safe_se_handler_count
