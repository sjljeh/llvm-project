; RUN: opt -passes=lower-trapping-eh -mtriple=x86_64-pc-windows-msvc < %s | llc -mtriple=x86_64-pc-windows-msvc -O2 | FileCheck %s --check-prefix=X64
; RUN: opt -passes=lower-trapping-eh -mtriple=aarch64-pc-windows-msvc < %s | llc -mtriple=aarch64-pc-windows-msvc -O2 | FileCheck %s --check-prefix=ARM64

; Under asynchronous EH, DAGCombiner::visitSTORE must NOT delete an
; earlier observable store (`stage = 1`) overwritten by a later store
; (`stage = 2`) across a trapping FP operation (ISD::FDIV is chainless in SDAG).

define double @store_across_fdiv(ptr %stage, double %a, double %b) "async-exceptions" {
entry:
  store i32 1, ptr %stage, align 4
  %q = fdiv double %a, %b
  store i32 2, ptr %stage, align 4
  ret double %q
}

; X64-LABEL: store_across_fdiv:
; X64: movl $1, (%rcx)
; X64: divsd
; X64: movl $2, (%rcx)
; X64: retq

; ARM64-LABEL: store_across_fdiv:
; ARM64: mov w[[ONE:[0-9]+]], #1
; ARM64: str w[[ONE]], [x0]
; ARM64: fdiv
; ARM64: mov w[[TWO:[0-9]+]], #2
; ARM64: str w[[TWO]], [x0]
; ARM64: ret
