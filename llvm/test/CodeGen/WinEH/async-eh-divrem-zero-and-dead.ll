; RUN: opt -passes=lower-trapping-eh -mtriple=x86_64-pc-windows-msvc < %s | llc -mtriple=x86_64-pc-windows-msvc -O0 | FileCheck %s --check-prefix=X64
; RUN: opt -passes=lower-trapping-eh -mtriple=x86_64-pc-windows-msvc < %s | llc -mtriple=x86_64-pc-windows-msvc -O2 | FileCheck %s --check-prefix=X64
; RUN: opt -passes='lower-trapping-eh,function(correlated-propagation)' -mtriple=x86_64-pc-windows-msvc -S < %s | FileCheck %s --check-prefix=CVP

; Under asynchronous EH (even at -O0!),
; DAGCombiner::simplifyDivRem and chainless SelectionDAG::RemoveDeadNodes must
; NOT eliminate trapping 0 / b, 0 % b, 0u / b, or unused sdiv/udiv/srem/urem.

define i32 @sdiv_zero_num(i32 %b) "async-exceptions" {
entry:
  %q = sdiv i32 0, %b
  ret i32 %q
}

define i32 @srem_zero_num(i32 %b) "async-exceptions" {
entry:
  %r = srem i32 0, %b
  ret i32 %r
}

define i32 @udiv_zero_num(i32 %b) "async-exceptions" {
entry:
  %q = udiv i32 0, %b
  ret i32 %q
}

define i32 @unused_sdiv(i32 %a, i32 %b) "async-exceptions" {
entry:
  %dead = sdiv i32 %a, %b
  ret i32 0
}

; X64-LABEL: sdiv_zero_num:
; X64: idivl
; X64: retq

; X64-LABEL: srem_zero_num:
; X64: idivl
; X64: retq

; X64-LABEL: udiv_zero_num:
; X64: divl
; X64: retq

; X64-LABEL: unused_sdiv:
; X64: idivl
; X64: retq

; CVP-LABEL: define i32 @sdiv_zero_num(
; CVP: call i32 @llvm.trapping.sdiv.i32(i32 0, i32 %b)
; CVP-LABEL: define i32 @udiv_zero_num(
; CVP: call i32 @llvm.trapping.udiv.i32(i32 0, i32 %b)
