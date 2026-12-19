# REQUIRES: x86
# RUN: rm -rf %t && split-file %s %t
# RUN: llvm-mc -triple=i686-windows-msvc -filetype=obj %t/x86.s -o %t/x86.obj
# RUN: lld-link /machine:x86 /subsystem:console /entry:main /safeseh /out:%t/x86.exe %t/x86.obj
# RUN: llvm-readobj --file-headers --coff-load-config %t/x86.exe | FileCheck %s --check-prefix=X86
# RUN: llvm-mc -triple=x86_64-windows-msvc -filetype=obj %t/x64.s -o %t/x64.obj
# RUN: lld-link /machine:x64 /subsystem:console /entry:main /guard:cf /out:%t/x64.exe %t/x64.obj
# RUN: llvm-readobj --file-headers --coff-load-config %t/x64.exe | FileCheck %s --check-prefix=X64

# Driver.cpp calls symtab.initializeLoadConfig() before
# resolveWeakAlias(), so a weak external _load_config_used silently produces
# LoadConfigTableRVA = 0 (breaking x86 /SAFESEH silently and x64 /GUARD:CF).

# X86-NOT: LoadConfigTableRVA: 0x0
# X86:     LoadConfig [
# X86:       SEHandlerCount: 1
# X86:     ]

# X64-NOT: LoadConfigTableRVA: 0x0
# X64:     LoadConfig [
# X64:       GuardFlags [
# X64:         CF_INSTRUMENTED
# X64:       ]
# X64:     ]

#--- x86.s
.def "@feat.00"; .scl 3; .type 0; .endef
.globl "@feat.00"
"@feat.00" = 1
.text
.globl _main
_main:
  xor %eax, %eax
  ret
.globl _h1
_h1:
  xor %eax, %eax
  ret
.safeseh _h1
.section .rdata,"dr"
.p2align 2
.globl _my_lc
_my_lc:
  .long 0x48
  .fill 15, 4, 0
  .long ___safe_se_handler_table
  .long ___safe_se_handler_count
.weak __load_config_used
.set __load_config_used, _my_lc

#--- x64.s
.weak _load_config_used
.set _load_config_used, my_lc
.section .rdata,"dr"
.p2align 3
.globl my_lc
my_lc:
  .long 0x148
  .zero 124
  .quad __guard_fids_table
  .quad __guard_fids_count
  .long __guard_flags
  .zero 28
  .quad __guard_longjmp_table
  .quad __guard_longjmp_count
  .zero 72
  .quad __guard_eh_cont_table
  .quad __guard_eh_cont_count
  .zero 48
.text
.globl main
main:
  ret
.def @feat.00; .scl 3; .type 0; .endef
.globl @feat.00
@feat.00 = 0x4800
