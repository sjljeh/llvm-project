; RUN: llc -mtriple=ia64-pc-windows-msvc -mcpu=itanium2 -O2 -verify-machineinstrs < %s \
; RUN:   | FileCheck %s --check-prefixes=CHECK,WIN
; RUN: llc -mtriple=ia64-pc-windows-msvc -mcpu=itanium2 -O2 -enable-new-pm -verify-machineinstrs < %s \
; RUN:   | FileCheck %s --check-prefixes=CHECK,WIN
; RUN: llc -mtriple=ia64-unknown-linux-gnu -mcpu=itanium2 -O2 -verify-machineinstrs < %s \
; RUN:   | FileCheck %s --check-prefixes=CHECK,ELF
; RUN: llc -mtriple=ia64-pc-windows-msvc -mcpu=itanium2 -O2 -verify-machineinstrs < %s -o %t.win.s
; RUN: llvm-ias -N so -F COFF32_PLUS -X explicit -o %t.win.obj %t.win.s
; RUN: llvm-readobj --unwind %t.win.obj | FileCheck %s --check-prefix=UNWIND-WIN
; RUN: llc -mtriple=ia64-pc-windows-msvc -mcpu=itanium2 -O2 -ia64-enable-epilogue-restore-hoist=false -verify-machineinstrs < %s -o %t.win.dup.s
; RUN: llvm-ias -N so -F COFF32_PLUS -X explicit -o %t.win.dup.obj %t.win.dup.s
; RUN: llvm-readobj --unwind %t.win.dup.obj | FileCheck %s --check-prefix=UNWIND-WIN-DUP
; RUN: llc -mtriple=ia64-unknown-linux-gnu -mcpu=itanium2 -O2 -verify-machineinstrs < %s -o %t.elf.s
; RUN: llvm-mc -triple=ia64-unknown-linux-gnu -filetype=obj %t.elf.s -o %t.elf.obj
; RUN: llvm-readobj --unwind %t.elf.obj | FileCheck %s --check-prefix=UNWIND-ELF

declare i64 @ext_fn(i64)

; UNWIND-WIN: UnwindInformation [
; UNWIND-WIN:   RuntimeFunction {
; UNWIND-WIN:     B2: epilogue(

; UNWIND-WIN-DUP: UnwindInformation [
; UNWIND-WIN-DUP:   RuntimeFunction {
; UNWIND-WIN-DUP:     B2: epilogue(
; UNWIND-WIN-DUP:     B2: epilogue(

; UNWIND-ELF: UnwindInformation {
; UNWIND-ELF:   Entry {
; UNWIND-ELF:     B2: epilogue(

; ---------------------------------------------------------------------------
; Test 1: Post-call `mov r1 = rSave` after an indirect call falling into a tiny
;         shared epilogue is tail-duplicated so `mov r1` packs directly with
;         `adds r12` / `mov.ret b0` / `mov.i ar.pfs` / `br.ret` with valid
;         multi-epilogue SCRA unwind (.label_state / .copy_state / .restore sp).
; ---------------------------------------------------------------------------
define void @tail_dup_post_call_epilogue(ptr %fp_slot, i64 %arg) {
; WIN-LABEL: .proc .tail_dup_post_call_epilogue
; ELF-LABEL: .proc tail_dup_post_call_epilogue
; CHECK:     br.call.sptk.many b0 = b6
; CHECK:     mov.ret.sptk{{[[:space:]]+}}b0 =
; CHECK:     adds r12 =
; CHECK:     br.ret.sptk.many b0
entry:
  %c = icmp eq i64 %arg, 0
  br i1 %c, label %exit, label %do_call

do_call:
  %fn = load ptr, ptr %fp_slot, align 8
  call void %fn(i64 %arg)
  br label %exit

exit:
  ret void
}

; ---------------------------------------------------------------------------
; Test 2: Multi-predecessor join block after a conditional call hoists pure
;         independent ops from the join block into BOTH predecessors (filling
;         the post-call `mov r1 = rSave` bundle and the branch cycle).
; ---------------------------------------------------------------------------
define i64 @hoist_join_block_after_call(i64 %cond, i64 %a, i64 %b, ptr %p) {
; WIN-LABEL: .proc .hoist_join_block_after_call
; ELF-LABEL: .proc hoist_join_block_after_call
; CHECK:     br.call.sptk.many b0 =
; CHECK:     adds r{{[0-9]+}} = 16, r{{[0-9]+}}
; CHECK:     br.ret.sptk.many b0
entry:
  %c = icmp eq i64 %cond, 0
  br i1 %c, label %join, label %do_call

do_call:
  %r = call i64 @ext_fn(i64 %a)
  br label %join

join:
  %v = phi i64 [ %b, %entry ], [ %r, %do_call ]
  %p1 = getelementptr inbounds i64, ptr %p, i64 2
  %p2 = getelementptr inbounds i64, ptr %p, i64 3
  %x1 = load i64, ptr %p1, align 8
  %x2 = load i64, ptr %p2, align 8
  %s1 = add i64 %x1, %x2
  %s2 = add i64 %s1, %v
  ret i64 %s2
}
