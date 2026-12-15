# REQUIRES: x86, arm, aarch64
# RUN: split-file %s %t.dir && cd %t.dir

# /guard:ehcont on x86-32 must fail (LNK1246).
# RUN: llvm-mc -triple=i686-windows-msvc -filetype=obj x86.s -o x86.obj
# RUN: env LLD_IN_TEST=1 not lld-link /safeseh:no /guard:cf /guard:ehcont /entry:main \
# RUN:   /subsystem:console /nodefaultlib /out:x86.exe x86.obj 2>&1 | FileCheck %s --check-prefix=X86
# X86: /guard:ehcont is not supported on x86 [LNK1246]

# /guard:ehcont and /highentropyva on ARMNT must fail (LNK1246).
# RUN: llvm-mc -triple=thumbv7-windows-msvc -filetype=obj arm.s -o arm.obj
# RUN: env LLD_IN_TEST=1 not lld-link /machine:arm /guard:cf /guard:ehcont /entry:main \
# RUN:   /subsystem:console /nodefaultlib /out:arm.exe arm.obj 2>&1 | FileCheck %s --check-prefix=ARM
# ARM: /guard:ehcont is not supported on arm [LNK1246]
# RUN: env LLD_IN_TEST=1 not lld-link /machine:arm /highentropyva /entry:main \
# RUN:   /subsystem:console /nodefaultlib /out:arm-heva.exe arm.obj 2>&1 | FileCheck %s --check-prefix=ARMHEVA
# ARMHEVA: /highentropyva is not compatible with arm [LNK1246]

# /guard:ehcont on x64 with a live C++ EH handler in a non-/guard:ehcont object must fail (LNK2047).
# RUN: llvm-mc -triple=x86_64-windows-msvc -filetype=obj no_ehcont_cxx.s -o no_ehcont_cxx.obj
# RUN: env LLD_IN_TEST=1 not lld-link /guard:cf /guard:ehcont /entry:main \
# RUN:   /subsystem:console /nodefaultlib /out:no_ehcont_cxx.exe no_ehcont_cxx.obj 2>&1 | FileCheck %s --check-prefix=NOEHC
# NOEHC: not compiled with /guard:ehcont [LNK2047]

# /guard:ehcont on x64 with non-/guard:ehcont SEH (__C_specific_handler and
# __GSHandlerCheck_SEH_noexcept) with an __except JumpTarget warns with LNK4291
# and synthesizes conservative GuardEHContTable entries.
# RUN: llvm-mc -triple=x86_64-windows-msvc -filetype=obj x64_seh_except.s -o x64_seh_except.obj
# RUN: env LLD_IN_TEST=1 lld-link /dll /noentry /opt:noref /guard:cf /guard:ehcont /nodefaultlib \
# RUN:   /out:x64_seh_except.dll x64_seh_except.obj 2>&1 | FileCheck %s --check-prefix=WARN4291
# RUN: llvm-readobj --coff-load-config x64_seh_except.dll | FileCheck %s --check-prefix=X64_EHCONT
# WARN4291: warning: {{.*}}module may contain '__except' (Structured Exception Handling) but was not compiled with /guard:ehcont; generating conservative metadata [LNK4291]
# X64_EHCONT: GuardEHContinuationCount: 2
# X64_EHCONT: GuardEHContTable [
# X64_EHCONT-NEXT: 0x180001001
# X64_EHCONT-NEXT: 0x180001003
# X64_EHCONT-NEXT: ]

# /IGNORE:4291 suppresses the warning while still emitting GuardEHContTable; /WX turns it into an error.
# RUN: env LLD_IN_TEST=1 lld-link /dll /noentry /opt:noref /guard:cf /guard:ehcont /ignore:4291 /nodefaultlib \
# RUN:   /out:x64_seh_ign.dll x64_seh_except.obj 2>&1 | count 0
# RUN: llvm-readobj --coff-load-config x64_seh_ign.dll | FileCheck %s --check-prefix=X64_EHCONT
# RUN: env LLD_IN_TEST=1 not lld-link /dll /noentry /opt:noref /guard:cf /guard:ehcont /wx /nodefaultlib \
# RUN:   /out:x64_seh_wx.dll x64_seh_except.obj 2>&1 | FileCheck %s --check-prefix=ERR4291
# ERR4291: error: {{.*}}[LNK4291]

# __finally-only SEH (JumpTarget == 0) links silently without warning or error.
# RUN: llvm-mc -triple=x86_64-windows-msvc -filetype=obj x64_seh_finonly.s -o x64_seh_finonly.obj
# RUN: env LLD_IN_TEST=1 lld-link /dll /noentry /opt:noref /guard:cf /guard:ehcont /nodefaultlib \
# RUN:   /out:x64_seh_finonly.dll x64_seh_finonly.obj 2>&1 | count 0

# /guard:ehcont on ARM64EC must strip the leading '#' from EC-mangled EH
# handler names (#__CxxFrameHandler3 -> LNK2047; #__C_specific_handler_noexcept
# with __except -> LNK4291 + conservative GuardEHContTable), while accepting
# /guard:ehcont objects silently.
# RUN: llvm-mc -triple=arm64ec-windows-msvc -filetype=obj arm64ec_cxx.s -o arm64ec_cxx.obj
# RUN: env LLD_IN_TEST=1 not lld-link /machine:arm64ec /dll /noentry /opt:noref \
# RUN:   /guard:cf /guard:ehcont /nodefaultlib /out:arm64ec_cxx.dll arm64ec_cxx.obj 2>&1 \
# RUN:   | FileCheck %s --check-prefix=EC_CXX
# EC_CXX: not compiled with /guard:ehcont [LNK2047]

# RUN: llvm-mc -triple=arm64ec-windows-msvc -filetype=obj arm64ec_seh.s -o arm64ec_seh.obj
# RUN: env LLD_IN_TEST=1 lld-link /machine:arm64ec /dll /noentry /opt:noref \
# RUN:   /guard:cf /guard:ehcont /nodefaultlib /out:arm64ec_seh.dll arm64ec_seh.obj 2>&1 \
# RUN:   | FileCheck %s --check-prefix=WARN4291
# RUN: llvm-readobj --coff-load-config arm64ec_seh.dll | FileCheck %s --check-prefix=EC_EHCONT
# EC_EHCONT: GuardEHContinuationCount: 1
# EC_EHCONT: GuardEHContTable [
# EC_EHCONT-NEXT: 0x180001008
# EC_EHCONT-NEXT: ]

# RUN: llvm-mc -triple=arm64ec-windows-msvc -filetype=obj arm64ec_ok.s -o arm64ec_ok.obj
# RUN: env LLD_IN_TEST=1 lld-link /machine:arm64ec /dll /noentry /opt:noref \
# RUN:   /guard:cf /guard:ehcont /nodefaultlib /out:arm64ec_ok.dll arm64ec_ok.obj

# /guard:ehcont must reject non-/guard:ehcont objects whose live executable code
# references _local_unwind (x64, ARM64) or #_local_unwind (ARM64EC) with
# LNK2046, including when combined with __except (precedence over LNK4291).
# Dead-stripped _local_unwind under /opt:ref must not trigger LNK2046.
# RUN: llvm-mc -triple=x86_64-windows-msvc -filetype=obj x64_local_unwind.s -o x64_local_unwind.obj
# RUN: env LLD_IN_TEST=1 not lld-link /dll /noentry /opt:noref /guard:cf /guard:ehcont /nodefaultlib \
# RUN:   /out:x64_lu.dll x64_local_unwind.obj 2>&1 | FileCheck %s --check-prefix=ERR2046
# ERR2046-NOT: LNK4291
# ERR2046: error: {{.*}}module contains _local_unwind but was not compiled with /guard:ehcont [LNK2046]

# RUN: llvm-mc -triple=x86_64-windows-msvc -filetype=obj x64_local_unwind_dead.s -o x64_local_unwind_dead.obj
# RUN: env LLD_IN_TEST=1 lld-link /entry:main /subsystem:console /opt:ref /guard:cf /guard:ehcont /nodefaultlib \
# RUN:   /out:x64_lu_dead.exe x64_local_unwind_dead.obj 2>&1 | count 0

# RUN: llvm-mc -triple=aarch64-windows-msvc -filetype=obj arm64_local_unwind.s -o arm64_local_unwind.obj
# RUN: env LLD_IN_TEST=1 not lld-link /machine:arm64 /dll /noentry /opt:noref /guard:cf /guard:ehcont /nodefaultlib \
# RUN:   /out:arm64_lu.dll arm64_local_unwind.obj 2>&1 | FileCheck %s --check-prefix=ERR2046

# RUN: llvm-mc -triple=arm64ec-windows-msvc -filetype=obj arm64ec_local_unwind.s -o arm64ec_local_unwind.obj
# RUN: env LLD_IN_TEST=1 not lld-link /machine:arm64ec /dll /noentry /opt:noref /guard:cf /guard:ehcont /nodefaultlib \
# RUN:   /out:arm64ec_lu.dll arm64ec_local_unwind.obj 2>&1 | FileCheck %s --check-prefix=ERR2046

#--- x86.s
.text
.globl _main
_main:
  ret

#--- arm.s
.syntax unified
.thumb
.text
.globl main
.thumb_func
main:
  bx lr

#--- no_ehcont_cxx.s
.text
.globl main
main:
.seh_proc main
  .seh_handler __CxxFrameHandler3, @except
  .seh_handlerdata
  .long 0
  .text
  ret
.seh_endproc

.globl __CxxFrameHandler3
__CxxFrameHandler3:
  ret

#--- x64_seh_except.s
.text
.globl f_cseh
f_cseh:
.seh_proc f_cseh
  .seh_handler __C_specific_handler, @except
  .seh_endprologue
.Ltry1_b:
  nop
.Ltry1_e:
  ret
.seh_handlerdata
  .long 1
  .rva .Ltry1_b
  .rva .Ltry1_e
  .long 1
  .rva .Ltry1_e
.text
.seh_endproc

.globl f_noexc_seh
f_noexc_seh:
.seh_proc f_noexc_seh
  .seh_handler __GSHandlerCheck_SEH_noexcept, @except
  .seh_endprologue
.Ltry2_b:
  nop
.Ltry2_e:
  ret
.seh_handlerdata
  .long 1
  .rva .Ltry2_b
  .rva .Ltry2_e
  .long 1
  .rva .Ltry2_e
  .long 0x11
.text
.seh_endproc

.globl __C_specific_handler
__C_specific_handler:
  ret
.globl __GSHandlerCheck_SEH_noexcept
__GSHandlerCheck_SEH_noexcept:
  ret

.section .rdata,"dr"
.globl _load_config_used
.p2align 3
_load_config_used:
  .long 312
  .fill 124, 1, 0
  .quad __guard_fids_table
  .quad __guard_fids_count
  .long __guard_flags
  .fill 12, 1, 0
  .quad __guard_iat_table
  .quad __guard_iat_count
  .quad __guard_longjmp_table
  .quad __guard_longjmp_count
  .fill 72, 1, 0
  .quad __guard_eh_cont_table
  .quad __guard_eh_cont_count
  .fill 32, 1, 0

#--- x64_seh_finonly.s
.text
.globl f_fin
f_fin:
.seh_proc f_fin
  .seh_handler __C_specific_handler_noexcept, @unwind, @except
  .seh_endprologue
.Lfin_b:
  nop
.Lfin_e:
  ret
.seh_handlerdata
  .long 1
  .rva .Lfin_b
  .rva .Lfin_e
  .rva fin_helper
  .long 0
.text
.seh_endproc

fin_helper:
  ret
.globl __C_specific_handler_noexcept
__C_specific_handler_noexcept:
  ret

.section .rdata,"dr"
.globl _load_config_used
.p2align 3
_load_config_used:
  .long 312
  .fill 124, 1, 0
  .quad __guard_fids_table
  .quad __guard_fids_count
  .long __guard_flags
  .fill 12, 1, 0
  .quad __guard_iat_table
  .quad __guard_iat_count
  .quad __guard_longjmp_table
  .quad __guard_longjmp_count
  .fill 72, 1, 0
  .quad __guard_eh_cont_table
  .quad __guard_eh_cont_count
  .fill 32, 1, 0

#--- arm64ec_cxx.s
.text
.globl "#func"
"#func":
.seh_proc "#func"
  .seh_handler "#__CxxFrameHandler3", @except
  sub sp, sp, #16
  .seh_stackalloc 16
  .seh_endprologue
  .seh_startepilogue
  add sp, sp, #16
  .seh_stackalloc 16
  .seh_endepilogue
  ret
  .seh_endfunclet
  .seh_handlerdata
  .word 0
  .text
.seh_endproc

.globl "#__CxxFrameHandler3"
"#__CxxFrameHandler3":
  ret

#--- arm64ec_seh.s
.text
.globl "#func"
"#func":
.seh_proc "#func"
  .seh_handler "#__C_specific_handler_noexcept", @except
  sub sp, sp, #16
  .seh_stackalloc 16
  .seh_endprologue
.Lec_b:
  nop
.Lec_e:
  .seh_startepilogue
  add sp, sp, #16
  .seh_stackalloc 16
  .seh_endepilogue
  ret
  .seh_endfunclet
  .seh_handlerdata
  .long 1
  .rva .Lec_b
  .rva .Lec_e
  .long 1
  .rva .Lec_e
  .text
.seh_endproc

.globl "#__C_specific_handler_noexcept"
"#__C_specific_handler_noexcept":
  ret

.section .rdata,"dr"
.globl _load_config_used
.p2align 3
_load_config_used:
  .long 312
  .fill 124, 1, 0
  .quad __guard_fids_table
  .quad __guard_fids_count
  .long __guard_flags
  .fill 12, 1, 0
  .quad __guard_iat_table
  .quad __guard_iat_count
  .quad __guard_longjmp_table
  .quad __guard_longjmp_count
  .fill 72, 1, 0
  .quad __guard_eh_cont_table
  .quad __guard_eh_cont_count
  .fill 32, 1, 0

#--- arm64ec_ok.s
.globl "@feat.00"
"@feat.00" = 0x4800

.text
.globl "#func"
"#func":
.seh_proc "#func"
  .seh_handler "#__CxxFrameHandler3", @except
  sub sp, sp, #16
  .seh_stackalloc 16
  .seh_endprologue
  .seh_startepilogue
  add sp, sp, #16
  .seh_stackalloc 16
  .seh_endepilogue
  ret
  .seh_endfunclet
  .seh_handlerdata
  .word 0
  .text
.seh_endproc

.globl "#__CxxFrameHandler3"
"#__CxxFrameHandler3":
  ret

#--- x64_local_unwind.s
.text
.globl f_lu
f_lu:
.seh_proc f_lu
  .seh_handler __C_specific_handler, @unwind, @except
  .seh_endprologue
.Llu_b:
  callq _local_unwind
.Llu_e:
  ret
.seh_handlerdata
  .long 1
  .rva .Llu_b
  .rva .Llu_e
  .long 1
  .rva .Llu_e
.text
.seh_endproc

.section .text$lu,"xr"
.globl _local_unwind
_local_unwind:
  ret
.globl __C_specific_handler
__C_specific_handler:
  ret

#--- x64_local_unwind_dead.s
.section .text$mn,"xr",one_only,main
.globl main
main:
  xorl %eax, %eax
  ret

.section .text$mn,"xr",one_only,dead_lu
.globl dead_lu
dead_lu:
  callq _local_unwind
  ret

.section .text$mn,"xr",one_only,_local_unwind
.globl _local_unwind
_local_unwind:
  ret

.section .rdata,"dr"
.globl _load_config_used
.p2align 3
_load_config_used:
  .long 312
  .fill 124, 1, 0
  .quad __guard_fids_table
  .quad __guard_fids_count
  .long __guard_flags
  .fill 12, 1, 0
  .quad __guard_iat_table
  .quad __guard_iat_count
  .quad __guard_longjmp_table
  .quad __guard_longjmp_count
  .fill 72, 1, 0
  .quad __guard_eh_cont_table
  .quad __guard_eh_cont_count
  .fill 32, 1, 0

#--- arm64_local_unwind.s
.text
.globl f_lu
f_lu:
  bl _local_unwind
  ret

.section .text$lu,"xr"
.globl _local_unwind
_local_unwind:
  ret

#--- arm64ec_local_unwind.s
.text
.globl "#f_lu"
"#f_lu":
  bl "#_local_unwind"
  ret

.section .text$lu,"xr"
.globl "#_local_unwind"
"#_local_unwind":
  ret
