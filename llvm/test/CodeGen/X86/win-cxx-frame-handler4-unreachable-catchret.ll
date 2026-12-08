; RUN: llc -O0 -win-eh-prepare-cleanups=false -verify-machineinstrs -mtriple=x86_64-pc-windows-msvc < %s | FileCheck %s

; An unreachable X86::CATCHRET surviving to PEI at -O0 has no owning FH4 handler
; in EHScopeMembership and must fall back cleanly to LEA64r instead of crashing.

declare void @f()
declare i32 @__CxxFrameHandler4(...)

define void @unreachable_catchret() personality ptr @__CxxFrameHandler4 {
entry:
  invoke void @f()
          to label %cont unwind label %catch.dispatch

catch.dispatch:
  %cs = catchswitch within none [label %catch] unwind to caller

catch:
  %cp = catchpad within %cs [ptr null, i32 64, ptr null]
  %cond = fcmp false double 0.0, 0.0
  br i1 %cond, label %dead.catchret, label %live.catchret

dead.catchret:
  catchret from %cp to label %cont

live.catchret:
  catchret from %cp to label %cont

cont:
  ret void
}

; CHECK-LABEL: unreachable_catchret:
; CHECK:       .seh_handler __CxxFrameHandler4, @unwind, @except
; CHECK:       leaq {{.*}}(%rip), %rax
; CHECK:       "?catch$
; CHECK:       xorl %eax, %eax
; CHECK:       retq
