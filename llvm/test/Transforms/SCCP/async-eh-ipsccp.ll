; RUN: opt -passes='lower-trapping-eh,ipsccp' -S %s | FileCheck %s
; RUN: opt -passes='lower-trapping-eh,ipsccp<func-spec>' -funcspec-min-function-size=1 -S %s | FileCheck %s --check-prefix=SPEC

; Do not propagate constants (such as zero divisors or null pointers) from an
; asynchronous-EH caller (e.g. a function using SEH __try) into an internal
; callee that does not itself use asynchronous EH, because folding the resulting
; fault to UB/poison would bypass the caller's exception handler.

declare i32 @__C_specific_handler(...)
declare void @llvm.seh.try.begin()
declare void @llvm.seh.try.end()
declare i32 @llvm.eh.exceptioncode(token)

define internal i32 @helper_div(i32 %a, i32 %b) noinline nounwind {
; CHECK-LABEL: define internal i32 @helper_div(i32 %a, i32 %b)
; CHECK-NEXT:    %q = call i32 @llvm.trapping.sdiv.i32(i32 %a, i32 0)
; CHECK-NEXT:    ret i32 %q
; SPEC-LABEL: define internal i32 @helper_div(i32 %a, i32 %b)
; SPEC-NEXT:    %q = call i32 @llvm.trapping.sdiv.i32(i32 %a, i32 0)
; SPEC-NEXT:    ret i32 %q
  %q = sdiv i32 %a, %b
  ret i32 %q
}

define internal i32 @helper_null(ptr %p) noinline nounwind {
; CHECK-LABEL: define internal i32 @helper_null(ptr %p)
; CHECK-NEXT:    %v = call i32 @llvm.trapping.load.i32.p0(ptr align 4 null)
; CHECK-NEXT:    ret i32 %v
; SPEC-LABEL: define internal i32 @helper_null(ptr %p)
; SPEC-NEXT:    %v = call i32 @llvm.trapping.load.i32.p0(ptr align 4 null)
; SPEC-NEXT:    ret i32 %v
  %v = load i32, ptr %p, align 4
  ret i32 %v
}

define i32 @seh_caller(i32 %a) personality ptr @__C_specific_handler {
; CHECK-LABEL: define i32 @seh_caller(i32 %a)
; CHECK: invoke i32 @helper_div(i32 %a, i32 0)
; CHECK: invoke i32 @helper_null(ptr null)
; SPEC-LABEL: define i32 @seh_caller(i32 %a)
; SPEC: invoke i32 @helper_div(i32 %a, i32 0)
; SPEC: invoke i32 @helper_null(ptr null)
entry:
  invoke void @llvm.seh.try.begin()
          to label %try1 unwind label %catch.dispatch

try1:
  %r1 = invoke i32 @helper_div(i32 %a, i32 0)
          to label %try2 unwind label %catch.dispatch

try2:
  %r2 = invoke i32 @helper_null(ptr null)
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
  %sum = add i32 %r1, %r2
  ret i32 %sum
}

; Synchronous callers still allow IPSCCP argument constant propagation.
define internal i32 @sync_helper(i32 %a, i32 %b) noinline nounwind {
; CHECK-LABEL: define internal i32 @sync_helper(i32 %a, i32 %b)
; CHECK-NEXT:    %q = add i32 %a, 7
; CHECK-NEXT:    ret i32 %q
  %q = add i32 %a, %b
  ret i32 %q
}

define i32 @sync_caller(i32 %a) {
  %r = call i32 @sync_helper(i32 %a, i32 7)
  ret i32 %r
}
