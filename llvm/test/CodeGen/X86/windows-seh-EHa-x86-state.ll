; RUN: llc -mtriple=i686-pc-windows-msvc < %s | FileCheck %s

declare i32 @__CxxFrameHandler3(...)
declare void @llvm.seh.try.begin()
declare void @llvm.seh.try.end()
declare void @llvm.seh.scope.begin()
declare void @llvm.seh.scope.end()
declare void @dtor()
declare void @touch_mem(ptr) nounwind

; Under x86-32 /EHa (eh-asynch + __CxxFrameHandler3):
; 1. invoke @llvm.seh.scope.end() inside a C++ try must restore the parent
;    try state (0), NOT reset to base state (-1).
; 2. Inline asm (e.g. guardAsyncEHDivisor) and nounwind calls inside a C++ try
;    must preserve the enclosing try state (0) rather than overwriting it with -1.

; CHECK-LABEL: _eha_scope_end_and_inline_asm:
; CHECK:       movl $-1, [[STATE:-[0-9]+]](%ebp)
; CHECK:       movl $0, [[STATE]](%ebp)
; CHECK:       movl $1, [[STATE]](%ebp)
; CHECK:       movl $0, [[STATE]](%ebp)
; CHECK-NOT:   movl $-1, [[STATE]](%ebp)
; CHECK:       #APP
; CHECK:       #NO_APP
; CHECK-NOT:   movl $-1, [[STATE]](%ebp)
; CHECK:       idivl
; CHECK-NOT:   movl $-1, [[STATE]](%ebp)
; CHECK:       calll _touch_mem
; CHECK:       movl $-1, [[STATE]](%ebp)
define i32 @eha_scope_end_and_inline_asm(i32 %d, ptr %p) personality ptr @__CxxFrameHandler3 {
entry:
  invoke void @llvm.seh.try.begin()
          to label %try.body unwind label %catch.dispatch

try.body:
  invoke void @llvm.seh.scope.begin()
          to label %inner.scope unwind label %ehcleanup

inner.scope:
  call void @touch_mem(ptr %p)
  invoke void @llvm.seh.scope.end()
          to label %after.scope unwind label %ehcleanup

after.scope:
  %guarded = call i32 asm sideeffect "", "=r,0"(i32 %d)
  %q = sdiv i32 100, %guarded
  call void @touch_mem(ptr %p)
  invoke void @llvm.seh.try.end()
          to label %try.cont unwind label %catch.dispatch

try.cont:
  ret i32 %q

ehcleanup:
  %cl = cleanuppad within none []
  call void @dtor() [ "funclet"(token %cl) ]
  cleanupret from %cl unwind label %catch.dispatch

catch.dispatch:
  %cs = catchswitch within none [label %catch.body] unwind to caller

catch.body:
  %cp = catchpad within %cs [ptr null, i32 64, ptr null]
  catchret from %cp to label %catch.ret

catch.ret:
  ret i32 -1
}

!llvm.module.flags = !{!0}
!0 = !{i32 2, !"eh-asynch", i32 1}
