# REQUIRES: x86, arm
# RUN: split-file %s %t.dir && cd %t.dir

# /guard:ehcont on x86-32 must fail (LNK1246).
# RUN: llvm-mc -triple=i686-windows-msvc -filetype=obj x86.s -o x86.obj
# RUN: env LLD_IN_TEST=1 not lld-link /safeseh:no /guard:cf /guard:ehcont /entry:main \
# RUN:   /subsystem:console /nodefaultlib /out:x86.exe x86.obj 2>&1 | FileCheck %s --check-prefix=X86
# X86: /guard:ehcont is not supported on x86 [LNK1246]

# /guard:ehcont on ARMNT must fail (LNK1246), and /highentropyva warns on ARMNT.
# RUN: llvm-mc -triple=thumbv7-windows-msvc -filetype=obj arm.s -o arm.obj
# RUN: env LLD_IN_TEST=1 not lld-link /machine:arm /guard:cf /guard:ehcont /entry:main \
# RUN:   /subsystem:console /nodefaultlib /out:arm.exe arm.obj 2>&1 | FileCheck %s --check-prefix=ARM
# ARM: /guard:ehcont is not supported on arm [LNK1246]
# RUN: env LLD_IN_TEST=1 lld-link /machine:arm /highentropyva /entry:main \
# RUN:   /subsystem:console /nodefaultlib /out:arm-heva.exe arm.obj 2>&1 | FileCheck %s --check-prefix=ARMHEVA
# ARMHEVA: /highentropyva is not compatible with arm; ignoring

# /guard:ehcont on x64 with a live EH handler in a non-/guard:ehcont object must fail (LNK2047).
# RUN: llvm-mc -triple=x86_64-windows-msvc -filetype=obj no_ehcont.s -o no_ehcont.obj
# RUN: env LLD_IN_TEST=1 not lld-link /guard:cf /guard:ehcont /entry:main \
# RUN:   /subsystem:console /nodefaultlib /out:no_ehcont.exe no_ehcont.obj 2>&1 | FileCheck %s --check-prefix=NOEHC
# NOEHC: not compiled with /guard:ehcont [LNK2047]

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

#--- no_ehcont.s
.text
.globl main
main:
.seh_proc main
  .seh_handler __C_specific_handler, @except
  .seh_handlerdata
  .long 0
  .text
  ret
.seh_endproc

.globl __C_specific_handler
__C_specific_handler:
  ret
