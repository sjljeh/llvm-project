; RUN: llc -mtriple=ia64-pc-windows-msvc -O2 -verify-machineinstrs < %s | FileCheck %s
; RUN: llc -mtriple=ia64-unknown-linux-gnu -O2 -verify-machineinstrs < %s | FileCheck %s

; The descriptor escape analysis must not walk the use-list of a null, undef
; or poison constant. In particular, null may be an underlying object of a
; select or PHI even when the called operand itself has a use-list.
; CHECK-LABEL: call_nullable
; CHECK: br.call.sptk.many b0 = b6
define i64 @call_nullable(ptr %fp, i1 %c) nounwind {
  %callee = select i1 %c, ptr %fp, ptr null
  %result = call i64 %callee()
  ret i64 %result
}
