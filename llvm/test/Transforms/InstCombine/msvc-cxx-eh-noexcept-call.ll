; RUN: opt -passes=instcombine -S < %s | FileCheck %s

declare i32 @__CxxFrameHandler4(...)
declare void @may_throw()

; Do not stamp call-site nounwind onto throwing calls inside a function with
; msvc-cxx-eh-noexcept: the function is nounwind because MSVC EH metadata
; terminates on escaping exceptions, not because calls inside it cannot throw.
define void @msvc_noexcept() #0 personality ptr @__CxxFrameHandler4 {
; CHECK-LABEL: define void @msvc_noexcept()
; CHECK-NEXT:    call void @may_throw(){{$}}
; CHECK-NEXT:    ret void
  call void @may_throw()
  ret void
}

; Plain nounwind functions continue to propagate nounwind to CallInsts.
define void @plain_nounwind() #1 {
; CHECK-LABEL: define void @plain_nounwind()
; CHECK-NEXT:    call void @may_throw() #[[NW:[0-9]+]]
; CHECK-NEXT:    ret void
  call void @may_throw()
  ret void
}

attributes #0 = { nounwind "msvc-cxx-eh-noexcept" }
attributes #1 = { nounwind }
; CHECK: attributes #[[NW]] = { nounwind }
