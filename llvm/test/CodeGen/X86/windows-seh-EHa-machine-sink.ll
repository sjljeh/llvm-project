; RUN: llc -mtriple=x86_64-pc-windows-msvc -O2 < %s | FileCheck %s

; Under /EHa ("eh-asynch"), MachineSink must NOT sink a potentially trapping
; load across an EH-scope boundary (e.g. out of a Guard cleanup scope past
; seh.scope.end() into the outer try scope).

declare i32 @__CxxFrameHandler4(...)
declare void @llvm.seh.try.begin()
declare void @llvm.seh.try.end()
declare void @llvm.seh.scope.begin()
declare void @llvm.seh.scope.end()
declare ptr @get_null()
declare void @guard_dtor()

; CHECK-LABEL: test_no_machine_sink_load:
; CHECK:       callq get_null
; CHECK:       movl (%rax),
; CHECK:       callq guard_dtor
define i32 @test_no_machine_sink_load() #0 personality ptr @__CxxFrameHandler4 {
entry:
  invoke void @llvm.seh.try.begin()
          to label %try.body unwind label %catch.dispatch

try.body:
  invoke void @llvm.seh.scope.begin()
          to label %in.scope unwind label %ehcleanup

in.scope:
  %p = invoke ptr @get_null()
          to label %do.load unwind label %ehcleanup

do.load:
  %v = load i32, ptr %p, align 4
  invoke void @llvm.seh.scope.end()
          to label %after.scope unwind label %ehcleanup

after.scope:
  call void @guard_dtor()
  invoke void @llvm.seh.try.end()
          to label %exit unwind label %catch.dispatch

ehcleanup:
  %cl = cleanuppad within none []
  call void @guard_dtor() [ "funclet"(token %cl) ]
  cleanupret from %cl unwind label %catch.dispatch

catch.dispatch:
  %cs = catchswitch within none [label %catch.body] unwind to caller

catch.body:
  %cp = catchpad within %cs [ptr null, i32 0, ptr null]
  catchret from %cp to label %exit

exit:
  %res = phi i32 [ %v, %after.scope ], [ -1, %catch.body ]
  ret i32 %res
}

attributes #0 = { null_pointer_is_valid }

!llvm.module.flags = !{!0}
!0 = !{i32 2, !"eh-asynch", i32 1}
