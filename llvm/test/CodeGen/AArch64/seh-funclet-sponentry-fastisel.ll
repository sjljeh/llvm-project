; RUN: llc -mtriple=aarch64-pc-windows-msvc -O0 -verify-machineinstrs < %s | FileCheck %s --check-prefix=ARM64
; RUN: llc -mtriple=aarch64-pc-windows-msvc -O2 -verify-machineinstrs < %s | FileCheck %s --check-prefix=ARM64
; RUN: llc -mtriple=thumbv7-windows-msvc -O0 -verify-machineinstrs < %s | FileCheck %s --check-prefix=ARM32
; RUN: llc -mtriple=thumbv7-windows-msvc -O2 -verify-machineinstrs < %s | FileCheck %s --check-prefix=ARM32

declare i32 @__CxxFrameHandler3(...)
declare void @may_throw()
declare void @use_ptr(ptr)
declare ptr @llvm.sponentry.p0()

; llvm.sponentry() inside a WinEH funclet must resolve to the
; funclet's own entry SP (sp + FuncletFrameSize) under both FastISel (-O0)
; and SelectionDAG (-O2), rather than the parent function's FP/SP.
define void @funclet_sponentry() uwtable personality ptr @__CxxFrameHandler3 {
; ARM64-LABEL: "?catch$2@?0?funclet_sponentry@4HA":
; ARM64:         .seh_endprologue
; ARM64:         add x0, sp, #{{[1-9][0-9]*}}
; ARM64:         bl use_ptr
; ARM64:         .seh_startepilogue
;
; ARM32-LABEL: "?catch$2@?0?funclet_sponentry@4HA":
; ARM32:         .seh_endprologue
; ARM32:         add{{(\.w)?}} r0, sp, #{{[1-9][0-9]*}}
; ARM32:         bl use_ptr
; ARM32:         .seh_startepilogue
entry:
  %local = alloca [128 x i8], align 16
  call void @use_ptr(ptr %local)
  invoke void @may_throw()
          to label %done unwind label %catch.disp

catch.disp:
  %cs = catchswitch within none [label %catch] unwind to caller

catch:
  %cp = catchpad within %cs [ptr null, i32 64, ptr null]
  %sp = call ptr @llvm.sponentry.p0() [ "funclet"(token %cp) ]
  call void @use_ptr(ptr %sp) [ "funclet"(token %cp) ]
  catchret from %cp to label %done

done:
  ret void
}
