; RUN: opt -passes='lower-trapping-eh,argpromotion' -S %s | FileCheck %s

; Do not promote pointer arguments of a callee invoked from an asynchronous-EH
; caller (such as Windows SEH __try): hoisting a non-volatile load from the
; callee before the invoke can turn a caught null-pointer fault into poison or
; unreachable when the caller does not have null_pointer_is_valid.

declare i32 @__C_specific_handler(...)
declare void @llvm.seh.try.begin()
declare void @llvm.seh.try.end()
declare i32 @llvm.eh.exceptioncode(token)

define internal i32 @load_ptr(ptr %p) noinline nounwind {
; CHECK-LABEL: define internal i32 @load_ptr(ptr %p)
; CHECK-NEXT:    %v = call i32 @llvm.trapping.load.i32.p0(ptr align 4 %p)
; CHECK-NEXT:    ret i32 %v
  %v = load i32, ptr %p, align 4
  ret i32 %v
}

define i32 @seh_caller() personality ptr @__C_specific_handler {
; CHECK-LABEL: define i32 @seh_caller()
; CHECK: invoke i32 @load_ptr(ptr null)
entry:
  invoke void @llvm.seh.try.begin()
          to label %try.body unwind label %catch.dispatch

try.body:
  %r = invoke i32 @load_ptr(ptr null)
          to label %try.end unwind label %catch.dispatch

try.end:
  invoke void @llvm.seh.try.end()
          to label %exit unwind label %catch.dispatch

catch.dispatch:
  %cs = catchswitch within none [label %catch] unwind to caller

catch:
  %cp = catchpad within %cs [ptr null]
  catchret from %cp to label %catch.body

catch.body:
  %code = call i32 @llvm.eh.exceptioncode(token %cp)
  ret i32 %code

exit:
  ret i32 %r
}

; Synchronous callers are unaffected and still promote pointer arguments.
define internal i32 @sync_load(ptr %p) noinline nounwind {
; CHECK-LABEL: define internal i32 @sync_load(i32 %p.0.val)
; CHECK-NEXT:    ret i32 %p.0.val
  %v = load i32, ptr %p, align 4
  ret i32 %v
}

define i32 @sync_caller(ptr %p) {
  %r = call i32 @sync_load(ptr %p)
  ret i32 %r
}
