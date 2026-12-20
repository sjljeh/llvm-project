; RUN: llc -mtriple=riscv64-pc-windows-msvc -verify-machineinstrs -o - %s | FileCheck %s

%struct.Wrapper = type { i32, i32, i32 }

declare i32 @__CxxFrameHandler4(...)
declare void @leaf_ctor(ptr, i32)
declare void @leaf_dtor(ptr) nounwind
declare void @may_throw()

define void @subobject_gep_in_parent() personality ptr @__CxxFrameHandler4 {
; CHECK-LABEL: subobject_gep_in_parent:
; CHECK-NOT: ?dtor$
; CHECK: $stateUnwindMap$subobject_gep_in_parent:
; CHECK:   .word leaf_dtor@IMGREL
entry:
  %w = alloca %struct.Wrapper, align 4
  %a = getelementptr inbounds %struct.Wrapper, ptr %w, i32 0, i32 1
  call void @leaf_ctor(ptr %a, i32 1)
  invoke void @may_throw()
          to label %done unwind label %cleanup

done:
  call void @leaf_dtor(ptr %a)
  ret void

cleanup:
  %cp = cleanuppad within none []
  call void @leaf_dtor(ptr %a) [ "funclet"(token %cp) ]
  cleanupret from %cp unwind to caller
}

define ptr @ctor_ssa_ptr_members(ptr %this) personality ptr @__CxxFrameHandler4 {
; CHECK-LABEL: ctor_ssa_ptr_members:
; CHECK-NOT: ?dtor$
; CHECK: $stateUnwindMap$ctor_ssa_ptr_members:
; CHECK:   .word leaf_dtor@IMGREL
; CHECK:   .word leaf_dtor@IMGREL
entry:
  call void @leaf_ctor(ptr %this, i32 1)
  %m1 = getelementptr inbounds i8, ptr %this, i64 4
  invoke void @leaf_ctor(ptr %m1, i32 2)
          to label %cont unwind label %cleanup0

cont:
  %m2 = getelementptr inbounds i8, ptr %this, i64 8
  invoke void @leaf_ctor(ptr %m2, i32 3)
          to label %done unwind label %cleanup1

done:
  ret ptr %this

cleanup1:
  %cp1 = cleanuppad within none []
  call void @leaf_dtor(ptr %m1) [ "funclet"(token %cp1) ]
  cleanupret from %cp1 unwind label %cleanup0

cleanup0:
  %cp0 = cleanuppad within none []
  call void @leaf_dtor(ptr %this) [ "funclet"(token %cp0) ]
  cleanupret from %cp0 unwind to caller
}
