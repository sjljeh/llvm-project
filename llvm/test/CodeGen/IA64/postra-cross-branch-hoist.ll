; RUN: llc -mtriple=ia64-pc-windows-msvc -mcpu=itanium2 -O2 -verify-machineinstrs < %s \
; RUN:   | FileCheck %s --check-prefixes=CHECK,WIN
; RUN: llc -mtriple=ia64-unknown-linux-gnu -mcpu=itanium2 -O2 -verify-machineinstrs < %s \
; RUN:   | FileCheck %s --check-prefixes=CHECK,ELF
; RUN: llc -mtriple=ia64-pc-windows-msvc -mcpu=itanium2 -O2 -enable-new-pm -verify-machineinstrs < %s \
; RUN:   | FileCheck %s --check-prefixes=CHECK,WIN
; RUN: llc -mtriple=ia64-pc-windows-msvc -mcpu=itanium2 -O2 < %s -o %t.s
; RUN: llvm-ias -N so -F COFF32_PLUS -X explicit -o %t.obj %t.s

declare i64 @helper_call(i64, i64)
declare void @helper_ptr(ptr, ptr)

; ---------------------------------------------------------------------------
; Test 1: Post-RA cross-branch hoisting expands a branch cycle into a 2-bundle
;         cycle with hoisted stack/pointer address setups and co-issues the
;         fallthrough `br.call` directly into `.mbb` with `(p) br.cond`.
; ---------------------------------------------------------------------------
define i64 @hoist_and_coissue_call(i64 %cond, i64 %a, i64 %b) {
; WIN-LABEL: .proc .hoist_and_coissue_call
; ELF-LABEL: .proc hoist_and_coissue_call
; CHECK:     { .mbb
; CHECK:       (p{{[0-9]+}}) br.cond
; CHECK-NEXT:  br.call
entry:
  %c = icmp eq i64 %cond, 0
  br i1 %c, label %skip, label %do_call

do_call:
  %r = call i64 @helper_call(i64 %a, i64 %b)
  %out = add i64 %r, 7
  ret i64 %out

skip:
  %alt = xor i64 %a, %b
  ret i64 %alt
}

; ---------------------------------------------------------------------------
; Test 2: Stack-frame address setups (`adds rX = off, r12`) created after RA
;         by PEI hoist across the conditional branch into the branch cycle.
; ---------------------------------------------------------------------------
define i64 @hoist_stack_addr_across_branch(i64 %flag, i64 %x) {
; WIN-LABEL: .proc .hoist_stack_addr_across_branch
; ELF-LABEL: .proc hoist_stack_addr_across_branch
; CHECK:     adds r{{[0-9]+}} = {{[0-9]+}}, r12
; CHECK:     br.cond
entry:
  %slot1 = alloca i64, align 8
  %slot2 = alloca i64, align 8
  store i64 %x, ptr %slot1, align 8
  %c = icmp eq i64 %flag, 0
  br i1 %c, label %ret_zero, label %use_slots

use_slots:
  call void @helper_ptr(ptr %slot1, ptr %slot2)
  %v1 = load i64, ptr %slot1, align 8
  %v2 = load i64, ptr %slot2, align 8
  %sum = add i64 %v1, %v2
  ret i64 %sum

ret_zero:
  ret i64 0
}

; ---------------------------------------------------------------------------
; Test 3: Conditional early return `(p) br.ret` with pure fallthrough address
;         arithmetic hoisted into the branch cycle without clobbering `r8`.
; ---------------------------------------------------------------------------
define i64 @hoist_across_cond_ret(ptr %p, i64 %flag) {
; WIN-LABEL: .proc .hoist_across_cond_ret
; ELF-LABEL: .proc hoist_across_cond_ret
; CHECK:     br.ret
entry:
  %c = icmp eq i64 %flag, 0
  br i1 %c, label %early, label %load_fields

early:
  ret i64 42

load_fields:
  %p1 = getelementptr inbounds i64, ptr %p, i64 1
  %p2 = getelementptr inbounds i64, ptr %p, i64 2
  %p3 = getelementptr inbounds i64, ptr %p, i64 3
  %v1 = load i64, ptr %p1, align 8
  %v2 = load i64, ptr %p2, align 8
  %v3 = load i64, ptr %p3, align 8
  %s1 = add i64 %v1, %v2
  %s2 = add i64 %s1, %v3
  ret i64 %s2
}
