; Verify that inlining a non-noexcept helper into an msvc-cxx-eh-noexcept
; caller stamps 'notail' on potentially throwing cloned calls (preserving the
; caller frame so __CxxFrameHandler{3,4} can enforce std::terminate()), while
; leaving known-nounwind callees eligible for tail-call optimization.
; RUN: opt -passes=inline -S < %s | FileCheck %s

declare i32 @__CxxFrameHandler4(...)
declare i32 @may_throw(i32)
declare i32 @cannot_throw(i32) nounwind

define internal i32 @helper_throwing(i32 %x) alwaysinline {
  %r = tail call i32 @may_throw(i32 %x)
  ret i32 %r
}

define internal i32 @helper_indirect(ptr %fn, i32 %x) alwaysinline {
  %r = tail call i32 %fn(i32 %x)
  ret i32 %r
}

define internal i32 @helper_nounwind(i32 %x) alwaysinline {
  %r = tail call i32 @cannot_throw(i32 %x)
  ret i32 %r
}

define i32 @caller_throwing(i32 %x) nounwind "msvc-cxx-eh-noexcept" personality ptr @__CxxFrameHandler4 {
; CHECK-LABEL: define i32 @caller_throwing(
; CHECK-NEXT:    %r.i = notail call i32 @may_throw(i32 %x)
; CHECK-NEXT:    ret i32 %r.i
  %r = notail call i32 @helper_throwing(i32 %x)
  ret i32 %r
}

define i32 @caller_indirect(ptr %fn, i32 %x) nounwind "msvc-cxx-eh-noexcept" personality ptr @__CxxFrameHandler4 {
; CHECK-LABEL: define i32 @caller_indirect(
; CHECK-NEXT:    %r.i = notail call i32 %fn(i32 %x)
; CHECK-NEXT:    ret i32 %r.i
  %r = notail call i32 @helper_indirect(ptr %fn, i32 %x)
  ret i32 %r
}

define i32 @caller_nounwind(i32 %x) nounwind "msvc-cxx-eh-noexcept" personality ptr @__CxxFrameHandler4 {
; CHECK-LABEL: define i32 @caller_nounwind(
; CHECK-NEXT:    %r.i = call i32 @cannot_throw(i32 %x)
; CHECK-NEXT:    ret i32 %r.i
  %r = notail call i32 @helper_nounwind(i32 %x)
  ret i32 %r
}
