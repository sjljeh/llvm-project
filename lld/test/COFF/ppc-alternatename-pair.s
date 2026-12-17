# REQUIRES: ppc
# RUN: llvm-mc -triple=powerpcle-pc-windows-msvc -filetype=obj %s -o %t.obj
# RUN: lld-link /entry:main /subsystem:console /alternatename:weak_fn=fallback_fn %t.obj /out:%t.exe
# RUN: llvm-objdump -d %t.exe | FileCheck %s

# Verify that /alternatename:weak_fn=fallback_fn automatically synthesizes
# ..weak_fn=..fallback_fn on Windows PowerPC so direct calls resolve alongside
# descriptor references.

# CHECK-LABEL: <.text>:
# CHECK:       bl {{0x[0-9a-f]+}}
# CHECK:       li 3, 42
# CHECK:       blr

.text
.globl ..main
.globl ..fallback_fn

..main:
  mflr 0
  stw 0, -4(1)
  stwu 1, -64(1)
  bl ..weak_fn
  lwz 0, 60(1)
  mtlr 0
  addi 1, 1, 64
  blr

..fallback_fn:
  li 3, 42
  blr

.section .rdata,"dr"
.p2align 2
.globl main
main:
  .long ..main
  .long .toc
.globl fallback_fn
fallback_fn:
  .long ..fallback_fn
  .long .toc
.globl ptr_ref
ptr_ref:
  .long weak_fn
