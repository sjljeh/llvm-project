; RUN: opt -passes='thinlto<O2>' -S < %s | FileCheck %s

; Verify ThinLTO postlink upgrades an imported non-/EHa callee reachable from
; an SEH __try block to explicit @llvm.trapping.* before inlining/IPO.

declare i32 @__C_specific_handler(...)
declare void @llvm.seh.try.begin()
declare void @llvm.seh.try.end()

define available_externally i32 @imported_helper(ptr %p) {
  %v = load i32, ptr %p, align 4
  ret i32 %v
}

define i32 @caller(ptr %p) personality ptr @__C_specific_handler {
; CHECK-LABEL: define i32 @caller(
; CHECK:       invoke void @llvm.seh.try.begin()
; CHECK:       call i32 @llvm.trapping.load.i32.p0(ptr align 4 %p)
; CHECK:       invoke void @llvm.seh.try.end()
entry:
  invoke void @llvm.seh.try.begin()
          to label %try unwind label %disp

try:
  %v = call i32 @imported_helper(ptr %p)
  invoke void @llvm.seh.try.end()
          to label %done unwind label %disp

disp:
  %cs = catchswitch within none [label %catch] unwind to caller

catch:
  %cp = catchpad within %cs [ptr null]
  catchret from %cp to label %caught

caught:
  ret i32 -1

done:
  ret i32 %v
}
