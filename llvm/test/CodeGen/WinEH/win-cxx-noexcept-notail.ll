; REQUIRES: x86-registered-target, aarch64-registered-target, arm-registered-target
; Verify that even if a potentially throwing call inside an msvc-cxx-eh-noexcept
; function is marked 'tail', isInTailCallPosition prevents tail-call lowering on
; x86-64 (FH4 & FH3), AArch64, and ARM32 so the EH frame remains active to
; enforce std::terminate().
; RUN: split-file %s %t
; RUN: llc -mtriple=x86_64-pc-windows-msvc -O2 < %t/fh4.ll | FileCheck %t/fh4.ll --check-prefix=X64
; RUN: llc -mtriple=x86_64-pc-windows-msvc -O2 < %t/fh3.ll | FileCheck %t/fh3.ll --check-prefix=X64
; RUN: llc -mtriple=aarch64-pc-windows-msvc -O2 < %t/fh3.ll | FileCheck %t/fh3.ll --check-prefix=ARM64
; RUN: llc -mtriple=thumbv7-pc-windows-msvc -O2 < %t/fh3.ll | FileCheck %t/fh3.ll --check-prefix=ARM32

;--- fh4.ll
declare i32 @__CxxFrameHandler4(...)
declare i32 @may_throw(i32)
declare i32 @cannot_throw(i32) nounwind

define i32 @noexcept_fh4(i32 %x) nounwind "msvc-cxx-eh-noexcept" personality ptr @__CxxFrameHandler4 {
; X64-LABEL: noexcept_fh4:
; X64:       .seh_handler __CxxFrameHandler4, @unwind, @except
; X64:       callq may_throw
; X64-NOT:   jmp may_throw
; X64:       retq
  %r = tail call i32 @may_throw(i32 %x)
  ret i32 %r
}

define i32 @noexcept_fh4_nounwind_callee(i32 %x) nounwind "msvc-cxx-eh-noexcept" personality ptr @__CxxFrameHandler4 {
; X64-LABEL: noexcept_fh4_nounwind_callee:
; X64:       jmp cannot_throw
  %r = tail call i32 @cannot_throw(i32 %x)
  ret i32 %r
}

;--- fh3.ll
declare i32 @__CxxFrameHandler3(...)
declare i32 @may_throw(i32)
declare i32 @cannot_throw(i32) nounwind

define i32 @noexcept_fh3(i32 %x) nounwind "msvc-cxx-eh-noexcept" personality ptr @__CxxFrameHandler3 {
; X64-LABEL: noexcept_fh3:
; X64:       .seh_handler __CxxFrameHandler3, @unwind, @except
; X64:       callq may_throw
; X64-NOT:   jmp may_throw
; X64:       retq
;
; ARM64-LABEL: noexcept_fh3:
; ARM64:       .seh_handler __CxxFrameHandler3, @unwind, @except
; ARM64:       bl may_throw
; ARM64-NOT:   b may_throw
; ARM64:       ret
;
; ARM32-LABEL: noexcept_fh3:
; ARM32:       bl may_throw
; ARM32-NOT:   b.w may_throw
  %r = tail call i32 @may_throw(i32 %x)
  ret i32 %r
}

define i32 @noexcept_fh3_nounwind_callee(i32 %x) nounwind "msvc-cxx-eh-noexcept" personality ptr @__CxxFrameHandler3 {
; X64-LABEL: noexcept_fh3_nounwind_callee:
; X64:       jmp cannot_throw
;
; ARM64-LABEL: noexcept_fh3_nounwind_callee:
; ARM64:       b cannot_throw
;
; ARM32-LABEL: noexcept_fh3_nounwind_callee:
; ARM32:       b.w cannot_throw
  %r = tail call i32 @cannot_throw(i32 %x)
  ret i32 %r
}
