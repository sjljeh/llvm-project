; RUN: opt -passes=instcombine -S < %s | FileCheck %s

target datalayout = "e-m:w-p270:32:32-p271:32:32-p272:64:64-i64:64-f80:128-n8:16:32:64-S128"
target triple = "x86_64-pc-windows-msvc"

declare i32 @__CxxFrameHandler4(...)
declare void @llvm.seh.scope.begin()
declare void @llvm.seh.scope.end()
declare void @llvm.seh.try.begin()
declare void @llvm.seh.try.end()
declare void @dtor()

; Potentially trapping load must NOT sink past invoke @llvm.seh.scope.end().
; CHECK-LABEL: define i32 @no_sink_load_across_scope_end(
; CHECK:       scope.body:
; CHECK-NEXT:    %val = load i32, ptr %p, align 4
; CHECK-NEXT:    invoke void @llvm.seh.scope.end()
; CHECK:       cont:
; CHECK-NEXT:    ret i32 %val
define i32 @no_sink_load_across_scope_end(ptr %p) personality ptr @__CxxFrameHandler4 {
entry:
  invoke void @llvm.seh.scope.begin()
          to label %scope.body unwind label %ehcleanup

scope.body:
  %val = load i32, ptr %p, align 4
  invoke void @llvm.seh.scope.end()
          to label %cont unwind label %ehcleanup

cont:
  ret i32 %val

ehcleanup:
  %cp = cleanuppad within none []
  call void @dtor() [ "funclet"(token %cp) ]
  cleanupret from %cp unwind to caller
}

; Potentially trapping sdiv must NOT sink past invoke @llvm.seh.scope.end().
; CHECK-LABEL: define i32 @no_sink_sdiv_across_scope_end(
; CHECK:       scope.body:
; CHECK-NEXT:    %q = sdiv i32 100, %d
; CHECK-NEXT:    invoke void @llvm.seh.scope.end()
; CHECK:       cont:
; CHECK-NEXT:    ret i32 %q
define i32 @no_sink_sdiv_across_scope_end(i32 %d) personality ptr @__CxxFrameHandler4 {
entry:
  invoke void @llvm.seh.scope.begin()
          to label %scope.body unwind label %ehcleanup

scope.body:
  %q = sdiv i32 100, %d
  invoke void @llvm.seh.scope.end()
          to label %cont unwind label %ehcleanup

cont:
  ret i32 %q

ehcleanup:
  %cp = cleanuppad within none []
  call void @dtor() [ "funclet"(token %cp) ]
  cleanupret from %cp unwind to caller
}

; Potentially trapping udiv must NOT sink past invoke @llvm.seh.try.end().
; CHECK-LABEL: define i32 @no_sink_udiv_across_try_end(
; CHECK:       try.body:
; CHECK-NEXT:    %q = udiv i32 100, %d
; CHECK-NEXT:    invoke void @llvm.seh.try.end()
; CHECK:       cont:
; CHECK-NEXT:    ret i32 %q
define i32 @no_sink_udiv_across_try_end(i32 %d) personality ptr @__CxxFrameHandler4 {
entry:
  invoke void @llvm.seh.try.begin()
          to label %try.body unwind label %ehcleanup

try.body:
  %q = udiv i32 100, %d
  invoke void @llvm.seh.try.end()
          to label %cont unwind label %ehcleanup

cont:
  ret i32 %q

ehcleanup:
  %cp = cleanuppad within none []
  call void @dtor() [ "funclet"(token %cp) ]
  cleanupret from %cp unwind to caller
}

; Non-trapping arithmetic CAN still sink past invoke @llvm.seh.scope.end().
; CHECK-LABEL: define i32 @can_sink_add_across_scope_end(
; CHECK:       scope.body:
; CHECK-NEXT:    invoke void @llvm.seh.scope.end()
; CHECK:       cont:
; CHECK-NEXT:    %sum = add i32 %x, 1
; CHECK-NEXT:    ret i32 %sum
define i32 @can_sink_add_across_scope_end(i32 %x) personality ptr @__CxxFrameHandler4 {
entry:
  invoke void @llvm.seh.scope.begin()
          to label %scope.body unwind label %ehcleanup

scope.body:
  %sum = add i32 %x, 1
  invoke void @llvm.seh.scope.end()
          to label %cont unwind label %ehcleanup

cont:
  ret i32 %sum

ehcleanup:
  %cp = cleanuppad within none []
  call void @dtor() [ "funclet"(token %cp) ]
  cleanupret from %cp unwind to caller
}

; Multi-block sinking to a ret block must not sink sdiv across seh.scope.end.
; CHECK-LABEL: define i32 @no_multiblock_sink_sdiv(
; CHECK:       scope.body:
; CHECK-NEXT:    %q = sdiv i32 100, %d
; CHECK-NEXT:    br i1 %cond
; CHECK:       ret.bb:
; CHECK-NEXT:    ret i32 %q
define i32 @no_multiblock_sink_sdiv(i1 %cond, i32 %d) personality ptr @__CxxFrameHandler4 {
entry:
  invoke void @llvm.seh.scope.begin()
          to label %scope.body unwind label %ehcleanup

scope.body:
  %q = sdiv i32 100, %d
  br i1 %cond, label %end1, label %end2

end1:
  invoke void @llvm.seh.scope.end()
          to label %ret.bb unwind label %ehcleanup

end2:
  invoke void @llvm.seh.scope.end()
          to label %ret.bb unwind label %ehcleanup

ret.bb:
  ret i32 %q

ehcleanup:
  %cp = cleanuppad within none []
  call void @dtor() [ "funclet"(token %cp) ]
  cleanupret from %cp unwind to caller
}

!llvm.module.flags = !{!0}
!0 = !{i32 2, !"eh-asynch", i32 1}
