# REQUIRES: x86
# RUN: llvm-mc -triple=x86_64-windows-msvc -filetype=obj %s -o %t.obj
# RUN: lld-link /machine:x64 /subsystem:console /entry:main /guard:cf /guard:ehcont /out:%t.exe %t.obj

# Under /GUARD:EHCONT, the conservative .xdata scanner must NOT fail
# with LNK2047 on a function whose .seh_handler is __C_specific_handler without
# trailing .seh_handlerdata (matching MSVC link.exe, which succeeds cleanly).

.text
.globl __C_specific_handler
__C_specific_handler:
  ret

.globl f_nohd
.seh_proc f_nohd
.seh_handler __C_specific_handler, @unwind, @except
f_nohd:
  subq $40, %rsp
  .seh_stackalloc 40
  .seh_endprologue
  addq $40, %rsp
  ret
.seh_endproc

.globl main
main:
  jmp f_nohd
