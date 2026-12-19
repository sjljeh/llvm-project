; RUN: opt -passes=lower-trapping-eh -mtriple=x86_64-pc-windows-msvc < %s | llc -mtriple=x86_64-pc-windows-msvc -O2 | FileCheck %s

; Even without the module-wide "eh-asynch" flag (/EHa), a function with
; explicit SEH __try (llvm.seh.try.begin/end) uses asynchronous EH and
; MachineSink must NOT sink a potentially trapping load past llvm.seh.try.end()
; outside the protected SEH region.

declare i32 @__C_specific_handler(...)
declare void @llvm.seh.try.begin()
declare void @llvm.seh.try.end()
declare ptr @get_null()
declare void @after_try_marker() nounwind

; CHECK-LABEL: test_explicit_seh_no_eha_machine_sink:
; CHECK:       callq get_null
; CHECK:       movl (%rax),
; CHECK:       .Ltmp{{[0-9]+}}:
; CHECK:       callq after_try_marker
define i32 @test_explicit_seh_no_eha_machine_sink() #0 personality ptr @__C_specific_handler {
entry:
  invoke void @llvm.seh.try.begin()
          to label %try.body unwind label %catch.dispatch

try.body:
  %p = invoke ptr @get_null()
          to label %do.load unwind label %catch.dispatch

do.load:
  %v = load i32, ptr %p, align 4
  invoke void @llvm.seh.try.end()
          to label %after.try unwind label %catch.dispatch

after.try:
  call void @after_try_marker()
  br label %exit

catch.dispatch:
  %cs = catchswitch within none [label %catch.body] unwind to caller

catch.body:
  %cp = catchpad within %cs [ptr null]
  catchret from %cp to label %exit

exit:
  %res = phi i32 [ %v, %after.try ], [ -1, %catch.body ]
  ret i32 %res
}

attributes #0 = { null_pointer_is_valid }
