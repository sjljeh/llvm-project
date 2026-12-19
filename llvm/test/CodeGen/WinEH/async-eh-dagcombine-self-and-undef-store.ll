; RUN: opt -passes=lower-trapping-eh -mtriple=x86_64-pc-windows-msvc < %s | llc -mtriple=x86_64-pc-windows-msvc -O0 | FileCheck %s --check-prefix=X64
; RUN: opt -passes=lower-trapping-eh -mtriple=x86_64-pc-windows-msvc < %s | llc -mtriple=x86_64-pc-windows-msvc -O2 | FileCheck %s --check-prefix=X64
; RUN: opt -passes=lower-trapping-eh -mtriple=aarch64-pc-windows-msvc < %s | llc -mtriple=aarch64-pc-windows-msvc -O0 | FileCheck %s --check-prefix=ARM64
; RUN: opt -passes=lower-trapping-eh -mtriple=aarch64-pc-windows-msvc < %s | llc -mtriple=aarch64-pc-windows-msvc -O2 | FileCheck %s --check-prefix=ARM64

; Under asynchronous EH, DAGCombiner::visitSTORE must NOT eliminate
; self-stores (`*p = *p`, even at -O0) or `store undef, p`, since either can
; fault on NULL or PAGE_READONLY memory.

define void @self_store(ptr %p) "async-exceptions" {
entry:
  %v = load i32, ptr %p, align 4
  store i32 %v, ptr %p, align 4
  ret void
}

define void @undef_store(ptr %p) "async-exceptions" {
entry:
  store i32 undef, ptr %p, align 4
  ret void
}

; X64-LABEL: self_store:
; X64: movl (%rcx), %[[V:e..]]
; X64: movl %[[V]], (%rcx)
; X64: retq

; X64-LABEL: undef_store:
; X64: movl {{.*}}, (%rcx)
; X64: retq

; ARM64-LABEL: self_store:
; ARM64: ldr w[[V:[0-9]+]], [x0]
; ARM64: str w[[V]], [x0]
; ARM64: ret

; ARM64-LABEL: undef_store:
; ARM64: str {{w[0-9]+|wzr}}, [x0]
; ARM64: ret
