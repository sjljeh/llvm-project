; RUN: opt -S -passes=simplifycfg < %s | FileCheck %s

declare void @dtor1(ptr)
declare void @llvm.seh.scope.begin()
declare void @llvm.seh.scope.end()
declare i32 @__CxxFrameHandler3(...)

; Removing an empty inner cleanuppad that unwinds to an outer cleanuppad must
; NOT retarget inner llvm.seh.scope.begin/end invokes to the outer cleanuppad;
; otherwise the inner seh.scope.end prematurely closes the outer EH scope.
define void @remove_empty_inner_cleanup_eha(ptr %p, ptr %q) personality ptr @__CxxFrameHandler3 {
; CHECK-LABEL: define void @remove_empty_inner_cleanup_eha(
; CHECK:         invoke void @llvm.seh.scope.begin()
; CHECK-NEXT:            to label %[[AFTER_OUTER_BEGIN:.*]] unwind label %outer.cleanup
; CHECK-NOT:     invoke void @llvm.seh.scope.end()
; CHECK:         store i32 2, ptr %p
; CHECK:         store i32 3, ptr %q
; CHECK:         invoke void @llvm.seh.scope.end()
; CHECK-NEXT:            to label %[[EXIT:.*]] unwind label %outer.cleanup
entry:
  %outer = alloca i32, align 4
  invoke void @llvm.seh.scope.begin()
          to label %outer.body unwind label %outer.cleanup

outer.body:
  invoke void @llvm.seh.scope.begin()
          to label %inner.body unwind label %inner.cleanup

inner.body:
  store i32 2, ptr %p, align 4
  invoke void @llvm.seh.scope.end()
          to label %after.inner unwind label %inner.cleanup

after.inner:
  store i32 3, ptr %q, align 4
  invoke void @llvm.seh.scope.end()
          to label %exit unwind label %outer.cleanup

exit:
  ret void

inner.cleanup:
  %cp.in = cleanuppad within none []
  cleanupret from %cp.in unwind label %outer.cleanup

outer.cleanup:
  %cp.out = cleanuppad within none []
  call void @dtor1(ptr %outer) [ "funclet"(token %cp.out) ]
  cleanupret from %cp.out unwind to caller
}

!llvm.module.flags = !{!0}
!0 = !{i32 2, !"eh-asynch", i32 1}
