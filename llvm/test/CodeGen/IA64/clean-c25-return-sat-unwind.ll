; RUN: llc -mtriple=ia64-pc-windows-msvc -mcpu=itanium2 -O2 -verify-machineinstrs < %s \
; RUN:   | FileCheck %s --check-prefixes=CHECK,WIN
; RUN: llc -mtriple=ia64-pc-windows-msvc -mcpu=itanium2 -O2 -enable-new-pm -verify-machineinstrs < %s \
; RUN:   | FileCheck %s --check-prefixes=CHECK,WIN
; RUN: llc -mtriple=ia64-unknown-linux-gnu -mcpu=itanium2 -O2 -verify-machineinstrs < %s \
; RUN:   | FileCheck %s --check-prefixes=CHECK,ELF
; RUN: llc -mtriple=ia64-unknown-linux-gnu -mcpu=itanium2 -O2 -enable-new-pm -verify-machineinstrs < %s \
; RUN:   | FileCheck %s --check-prefixes=CHECK,ELF
; RUN: llc -mtriple=ia64-pc-windows-msvc -mcpu=itanium2 -O2 -verify-machineinstrs < %s -o %t.win.s
; RUN: llvm-ias -N so -F COFF32_PLUS -X explicit %t.win.s -o %t.win.obj
; RUN: llvm-readobj --unwind %t.win.obj | FileCheck %s --check-prefix=UNWIND-WIN
; RUN: llc -mtriple=ia64-unknown-linux-gnu -mcpu=itanium2 -O2 -verify-machineinstrs < %s -o %t.elf.s
; RUN: llvm-mc -triple=ia64-unknown-linux-gnu -filetype=obj %t.elf.s -o %t.elf.obj
; RUN: llvm-readobj --unwind %t.elf.obj | FileCheck %s --check-prefix=UNWIND-ELF

; End-to-end WinCOFF + ELF64 + NPM verification for Commit 25:
;  1. Multi-epilogue function with duplicated returns and deferred `.restore sp`
;     emits valid SCRA `.label_state 1` / `.copy_state 1` / `B2: epilogue`
;     unwind descriptors on both WinCOFF and ELF64.
;  2. Zero-frame leaf function with constant error returns folds `(p) br.cond`
;     into unpredicated constant materialization + `(p) br.ret`.

; UNWIND-WIN: UnwindInformation [
; UNWIND-WIN:   R1: prologue(rlen=
; UNWIND-WIN:   P7: mem_stack_f(t=
; UNWIND-WIN:   B1: label_state(label=1)
; UNWIND-WIN:   B2: epilogue(t=
; UNWIND-WIN:   B1: copy_state(label=1)
; UNWIND-WIN:   B2: epilogue(t=

; UNWIND-ELF: UnwindInformation {
; UNWIND-ELF:   R1: prologue(rlen=
; UNWIND-ELF:   P7: mem_stack_f(t=
; UNWIND-ELF:   B1: label_state(label=1)
; UNWIND-ELF:   B2: epilogue(t=
; UNWIND-ELF:   B1: copy_state(label=1)
; UNWIND-ELF:   B2: epilogue(t=

declare i64 @ext_step(i64, ptr)

define i64 @multi_epilogue_unwind_return_sat(i64 %k, i64 %a, i64 %b, ptr %out) {
; WIN-LABEL: .proc .multi_epilogue_unwind_return_sat
; ELF-LABEL: .proc multi_epilogue_unwind_return_sat
; CHECK:     .label_state 1
; CHECK:     .restore sp
; CHECK:     br.ret.sptk.many b0 ;;
; CHECK:     .copy_state 1
; CHECK:     .restore sp
; CHECK:     { .mib
; CHECK-NEXT:  adds r12 = {{[0-9]+}}, r12
; CHECK-NEXT:  mov.i ar.pfs = r{{[0-9]+}}
; CHECK-NEXT:  br.ret.sptk.many b0 ;;
; CHECK-NEXT:}
entry:
  %buf = alloca [4 x i64], align 16
  %v0 = call i64 @ext_step(i64 %a, ptr %buf)
  %c0 = icmp eq i64 %k, 0
  br i1 %c0, label %early0, label %cont1

early0:
  %r0 = add i64 %v0, 11
  ret i64 %r0

cont1:
  %v1 = call i64 @ext_step(i64 %b, ptr %buf)
  %c1 = icmp eq i64 %v1, 0
  br i1 %c1, label %early1, label %cont2

early1:
  store volatile i64 %v0, ptr %out, align 8
  ret i64 0

cont2:
  %v2 = call i64 @ext_step(i64 %v1, ptr %buf)
  %r2 = add i64 %v0, %v2
  store volatile i64 %r2, ptr %out, align 8
  ret i64 %r2
}

define i64 @leaf_const_error_return_fold(ptr %p, ptr %q, i64 %n) {
; WIN-LABEL: .proc .leaf_const_error_return_fold
; ELF-LABEL: .proc leaf_const_error_return_fold
; CHECK:     adds r8 = 87, r0
; CHECK:     (p{{[0-9]+}}) br.ret.dpnt.many b0
entry:
  %isnull = icmp eq ptr %p, null
  br i1 %isnull, label %err, label %check_q

check_q:
  %qnull = icmp eq ptr %q, null
  br i1 %qnull, label %err, label %check_n

check_n:
  %badn = icmp eq i64 %n, 0
  br i1 %badn, label %err, label %work

work:
  %v0 = load volatile i64, ptr %p, align 8
  %v1 = load volatile i64, ptr %q, align 8
  %s0 = add i64 %v0, %v1
  %s1 = xor i64 %s0, %n
  store volatile i64 %s1, ptr %p, align 8
  store volatile i64 %s0, ptr %q, align 8
  ret i64 %s1

err:
  ret i64 87
}
