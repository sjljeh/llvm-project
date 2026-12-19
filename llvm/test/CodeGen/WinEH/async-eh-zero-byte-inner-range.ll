; RUN: llc -mtriple=x86_64-pc-windows-msvc -O2 < %s | FileCheck %s

declare i32 @__C_specific_handler(...)
declare i32 @__CxxFrameHandler3(...)
declare void @llvm.seh.try.begin()
declare void @llvm.seh.try.end()
declare void @do_cleanup()

; When a nested async-EH block's instructions are eliminated/coalesced away,
; leaving adjacent range-opening and range-closing EH_LABELs at the exact same
; PC, InvokeStateChangeIterator must suppress the degenerate zero-byte inner
; range instead of splitting the enclosing range and emitting empty SCOPE_TABLE
; or duplicate-IP IPToState entries.

define i32 @seh_zero_byte_nested_try(ptr %p, i32 %x) "async-exceptions" personality ptr @__C_specific_handler {
; CHECK-LABEL: seh_zero_byte_nested_try:
; CHECK-LABEL: .Llsda_begin0:
; CHECK-NEXT:    .long .Ltmp0@IMGREL
; CHECK-NEXT:    .long .Ltmp{{[0-9]+}}@IMGREL
; CHECK-NEXT:    .long 1
; CHECK-NEXT:    .long .LBB0_{{.*}}@IMGREL
; CHECK-NEXT:  .Llsda_end0:
entry:
  invoke void @llvm.seh.try.begin()
          to label %outer1 unwind label %except.disp

outer1:
  store volatile i32 1, ptr %p
  invoke void @llvm.seh.try.begin()
          to label %inner.empty unwind label %cleanup.pad

inner.empty:
  %y = freeze i32 %x
  invoke void @llvm.seh.try.end()
          to label %outer2 unwind label %cleanup.pad

outer2:
  store volatile i32 %y, ptr %p
  invoke void @llvm.seh.try.end()
          to label %done unwind label %except.disp

cleanup.pad:
  %cp = cleanuppad within none []
  call void @do_cleanup() [ "funclet"(token %cp) ]
  cleanupret from %cp unwind label %except.disp

except.disp:
  %cs = catchswitch within none [label %except.body] unwind to caller

except.body:
  %catch = catchpad within %cs [ptr null]
  catchret from %catch to label %done

done:
  ret i32 %x
}

define i32 @cxx_eha_zero_byte_nested_try(ptr %p, i32 %x) "async-exceptions" personality ptr @__CxxFrameHandler3 {
; CHECK-LABEL: cxx_eha_zero_byte_nested_try:
; CHECK-LABEL: $ip2state$cxx_eha_zero_byte_nested_try:
; CHECK-NEXT:    .long .Lfunc_begin1@IMGREL
; CHECK-NEXT:    .long -1
; CHECK-NEXT:    .long .Ltmp{{[0-9]+}}@IMGREL
; CHECK-NEXT:    .long 0
; CHECK-NEXT:    .long .Ltmp{{[0-9]+}}@IMGREL
; CHECK-NEXT:    .long -1
; CHECK-NOT:     .long 1
; CHECK-LABEL:   .text
entry:
  invoke void @llvm.seh.try.begin()
          to label %outer1 unwind label %catch.disp

outer1:
  store volatile i32 1, ptr %p
  invoke void @llvm.seh.try.begin()
          to label %inner.empty unwind label %cleanup.pad

inner.empty:
  %y = freeze i32 %x
  invoke void @llvm.seh.try.end()
          to label %outer2 unwind label %cleanup.pad

outer2:
  store volatile i32 %y, ptr %p
  invoke void @llvm.seh.try.end()
          to label %done unwind label %catch.disp

cleanup.pad:
  %cp = cleanuppad within none []
  call void @do_cleanup() [ "funclet"(token %cp) ]
  cleanupret from %cp unwind label %catch.disp

catch.disp:
  %cs = catchswitch within none [label %catch.body] unwind to caller

catch.body:
  %catch = catchpad within %cs [ptr null, i32 64, ptr null]
  catchret from %catch to label %done

done:
  ret i32 %x
}
