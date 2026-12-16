; RUN: opt -passes="always-inline" -pass-remarks=inline \
; RUN:   -pass-remarks-missed=inline -S < %s 2>&1 \
; RUN:   | FileCheck %s --implicit-check-not="remark: "

; Under asynchronous EH (/EHa), CallInsts inside a try/cleanup scope inherit
; the enclosing EH state instead of resetting to the function's base state.
; Do not inline a throwing msvc-cxx-eh-noexcept callee into an async-EH caller
; that has EH pads, while continuing to allow inlining non-throwing callees or
; inlining into callers without EH pads.

; CHECK-DAG: remark: {{.*}} 'contract' inlined into 'asynch_no_ehpad_caller' with (cost=always): always inline attribute
; CHECK-DAG: remark: {{.*}} 'nothrow_contract' inlined into 'asynch_try_caller' with (cost=always): always inline attribute
; CHECK-DAG: remark: {{.*}} 'contract' is not inlined into 'asynch_try_caller': Microsoft C++ EH noexcept callee in asynchronous EH caller
; CHECK-DAG: remark: {{.*}} 'contract_callsite_nounwind' is not inlined into 'asynch_try_caller': Microsoft C++ EH noexcept callee in asynchronous EH caller

declare i32 @__CxxFrameHandler4(...)
declare void @llvm.seh.try.begin()
declare void @llvm.seh.try.end()
declare void @may_throw()
declare void @never_throws() nounwind

define internal void @contract() #0 personality ptr @__CxxFrameHandler4 {
entry:
  call void @may_throw()
  ret void
}

define internal void @contract_callsite_nounwind() #0 personality ptr @__CxxFrameHandler4 {
entry:
  call void @may_throw() #2
  ret void
}

define internal void @nothrow_contract() #0 personality ptr @__CxxFrameHandler4 {
entry:
  call void @never_throws()
  ret void
}

define void @asynch_no_ehpad_caller() #1 personality ptr @__CxxFrameHandler4 {
entry:
  ; CHECK-LABEL: define void @asynch_no_ehpad_caller()
  ; CHECK-NOT: call void @contract()
  ; CHECK: call void @may_throw(){{$}}
  call void @contract()
  ret void
}

define void @asynch_try_caller() #1 personality ptr @__CxxFrameHandler4 {
entry:
  invoke void @llvm.seh.try.begin()
      to label %try.body unwind label %catch.dispatch

try.body:
  call void @nothrow_contract()
  call void @contract()
  call void @contract_callsite_nounwind()
  invoke void @llvm.seh.try.end()
      to label %return unwind label %catch.dispatch

catch.dispatch:
  %switch = catchswitch within none [label %catch] unwind to caller

catch:
  %pad = catchpad within %switch [ptr null, i32 64, ptr null]
  catchret from %pad to label %return

return:
  ; CHECK-LABEL: define void @asynch_try_caller()
  ; CHECK-NOT: call void @nothrow_contract()
  ; CHECK: call void @never_throws()
  ; CHECK: call void @contract()
  ; CHECK: call void @contract_callsite_nounwind()
  ret void
}

attributes #0 = { alwaysinline nounwind "msvc-cxx-eh-noexcept" }
attributes #1 = { nounwind "msvc-cxx-eh-noexcept" }
attributes #2 = { nounwind }

!llvm.module.flags = !{!0}
!0 = !{i32 2, !"eh-asynch", i32 1}
