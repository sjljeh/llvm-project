; RUN: opt -S -passes=gvn < %s | FileCheck %s

declare void @may_throw()
declare i32 @pure_fn(i32) nounwind willreturn memory(none)
declare i32 @__CxxFrameHandler3(...)

; GVN scalar PRE must not hoist a call across catchret into a catchpad block,
; where it would lack a matching "funclet" operand bundle and cause WinEHPrepare
; to replace the catchpad body with unreachable.
define i32 @no_scalar_pre_into_catchpad(i32 %a, ptr %out) personality ptr @__CxxFrameHandler3 {
; CHECK-LABEL: define i32 @no_scalar_pre_into_catchpad(
; CHECK-LABEL: catch:
; CHECK-NEXT:    %cp = catchpad within %cs [ptr null, i32 64, ptr null]
; CHECK-NEXT:    catchret from %cp to label %cont
; CHECK-LABEL: cont:
; CHECK:         %v2 = call i32 @pure_fn(i32 %a)
entry:
  invoke void @may_throw()
          to label %try.cont unwind label %catch.dispatch

try.cont:
  %v1 = call i32 @pure_fn(i32 %a)
  store i32 %v1, ptr %out, align 4
  br label %cont

catch.dispatch:
  %cs = catchswitch within none [label %catch] unwind to caller

catch:
  %cp = catchpad within %cs [ptr null, i32 64, ptr null]
  catchret from %cp to label %cont

cont:
  %v2 = call i32 @pure_fn(i32 %a)
  ret i32 %v2
}

; GVN load PRE must not hoist a load across catchret into a catchpad block.
define i32 @no_load_pre_into_catchpad(ptr %p) personality ptr @__CxxFrameHandler3 {
; CHECK-LABEL: define i32 @no_load_pre_into_catchpad(
; CHECK-LABEL: catch:
; CHECK-NEXT:    %cp = catchpad within %cs [ptr null, i32 64, ptr null]
; CHECK-NEXT:    catchret from %cp to label %cont
; CHECK-LABEL: cont:
; CHECK:         %v2 = load i32, ptr %p, align 4
entry:
  invoke void @may_throw()
          to label %try.cont unwind label %catch.dispatch

try.cont:
  store i32 42, ptr %p, align 4
  br label %cont

catch.dispatch:
  %cs = catchswitch within none [label %catch] unwind to caller

catch:
  %cp = catchpad within %cs [ptr null, i32 64, ptr null]
  catchret from %cp to label %cont

cont:
  %v2 = load i32, ptr %p, align 4
  ret i32 %v2
}
