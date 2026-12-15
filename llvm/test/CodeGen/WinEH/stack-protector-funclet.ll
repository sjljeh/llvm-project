; REQUIRES: x86-registered-target, aarch64-registered-target
; RUN: llc -O0 -mtriple=x86_64-windows-msvc < %s | FileCheck %s --check-prefix=X64
; RUN: llc -O0 -mtriple=aarch64-windows-msvc < %s | FileCheck %s --check-prefix=A64

; A throwing noreturn call inside a C++ catch funclet must not get an IR-level
; stack protector check (which would read the parent's guard slot and omit the
; funclet operand bundle) at -O0.

declare i32 @__CxxFrameHandler3(...)
declare void @use(ptr)
declare void @g(i32)
declare void @rethrow() noreturn

; X64-LABEL: cxx_catch_noreturn_throw:
; X64:       callq __security_check_cookie
; X64:       .seh_endproc
; X64-LABEL: "?catch${{.*}}@?0?cxx_catch_noreturn_throw@4HA":
; X64-NOT:   __security_check_cookie
; X64:       callq rethrow
; X64:       .seh_endproc

; A64-LABEL: cxx_catch_noreturn_throw:
; A64:       bl __security_check_cookie
; A64:       .seh_endproc
; A64-LABEL: "?catch${{.*}}@?0?cxx_catch_noreturn_throw@4HA":
; A64-NOT:   __security_check_cookie
; A64:       bl rethrow
; A64:       .seh_endproc

define void @cxx_catch_noreturn_throw() sspstrong personality ptr @__CxxFrameHandler3 {
entry:
  %buf = alloca [64 x i8], align 1
  call void @use(ptr %buf)
  invoke void @g(i32 0)
          to label %done unwind label %dispatch

dispatch:
  %cs = catchswitch within none [label %handler] unwind to caller

handler:
  %cp = catchpad within %cs [ptr null, i32 64, ptr null]
  call void @rethrow() noreturn [ "funclet"(token %cp) ]
  unreachable

done:
  ret void
}
