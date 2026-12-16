; RUN: opt -S -passes=sink < %s | FileCheck %s
; RUN: opt -S -passes='sink,win-eh-prepare' < %s | FileCheck %s --check-prefix=WINEH

; Ensure Sink does not sink a CallBase into a non-EHPad block that belongs to
; a different EH funclet color.

target triple = "x86_64-pc-windows-msvc"

declare i32 @__CxxFrameHandler3(...)
declare void @may_throw()
declare i32 @pure_fn(i32) nounwind willreturn memory(none)
declare void @use(i32)

; CHECK-LABEL: define void @test_sink_into_catch_body(
; CHECK-LABEL: entry:
; CHECK-NEXT:  %v = call i32 @pure_fn(i32 %x)
; CHECK-NEXT:  invoke void @may_throw()
; CHECK-LABEL: catch.body:
; CHECK-NEXT:  call void @use(i32 %v) [ "funclet"(token %cp) ]
; CHECK-NEXT:  catchret from %cp to label %exit

; WINEH-LABEL: define void @test_sink_into_catch_body(
; WINEH-LABEL: entry:
; WINEH-NEXT:  %v = call i32 @pure_fn(i32 %x)
; WINEH-LABEL: catch:
; WINEH:       %cp = catchpad within %cs [ptr null, i32 64, ptr null]
; WINEH-NEXT:  call void @use(i32 %v) [ "funclet"(token %cp) ]
; WINEH-NEXT:  catchret from %cp to label %exit

define void @test_sink_into_catch_body(i32 %x) personality ptr @__CxxFrameHandler3 {
entry:
  %v = call i32 @pure_fn(i32 %x)
  invoke void @may_throw()
          to label %exit unwind label %catch.dispatch

catch.dispatch:
  %cs = catchswitch within none [label %catch] unwind to caller

catch:
  %cp = catchpad within %cs [ptr null, i32 64, ptr null]
  br label %catch.body

catch.body:
  call void @use(i32 %v) [ "funclet"(token %cp) ]
  catchret from %cp to label %exit

exit:
  ret void
}
