; RUN: llc -mtriple=x86_64-pc-windows-msvc -O2 < %s | FileCheck %s
; RUN: llc -mtriple=aarch64-pc-windows-msvc -O2 < %s | FileCheck %s --check-prefix=ARM64

declare i32 @__C_specific_handler(...)
declare void @llvm.seh.try.begin()
declare void @llvm.seh.try.end()
declare void @sink(i32)

; SEH CatchPad (__except handler body) must execute in ParentState, NOT TryState,
; so a fault inside the __except handler does not self-catch in an infinite loop
; and unwinds to any enclosing outer __try.
define i32 @seh_except_no_self_catch(ptr %p, ptr %q) personality ptr @__C_specific_handler {
; CHECK-LABEL: seh_except_no_self_catch:
; CHECK:       .Ltmp[[START:[0-9]+]]:
; CHECK:       movl $1, (%{{.*}})
; CHECK:       .Ltmp[[END:[0-9]+]]:
; CHECK:       $ehgcr_0_[[HANDLER:[0-9]+]]:
; CHECK:       movl $2, (%{{.*}})
; CHECK-LABEL: .Llsda_begin0:
; CHECK-NEXT:    .long .Ltmp[[START]]@IMGREL
; CHECK-NEXT:    .long .Ltmp[[END]]@IMGREL
; CHECK-NEXT:    .long 1
; CHECK-NEXT:    .long .LBB0_[[HANDLER]]@IMGREL
; CHECK-NEXT:  .Llsda_end0:

; ARM64-LABEL: seh_except_no_self_catch:
; ARM64:       .Ltmp[[ASTART:[0-9]+]]:
; ARM64:       .Ltmp[[AEND:[0-9]+]]:
; ARM64:       $ehgcr_0_[[AHANDLER:[0-9]+]]:
; ARM64-LABEL: .Llsda_begin0:
; ARM64-NEXT:    .word .Ltmp[[ASTART]]@IMGREL
; ARM64-NEXT:    .word .Ltmp[[AEND]]@IMGREL
; ARM64-NEXT:    .word 1
; ARM64-NEXT:    .word .LBB0_[[AHANDLER]]@IMGREL
; ARM64-NEXT:  .Llsda_end0:
entry:
  invoke void @llvm.seh.try.begin()
          to label %try.body unwind label %except.disp

try.body:
  store volatile i32 1, ptr %p, align 4
  invoke void @llvm.seh.try.end()
          to label %done unwind label %except.disp

except.disp:
  %cs = catchswitch within none [label %except.body] unwind to caller

except.body:
  %cp = catchpad within %cs [ptr null]
  store volatile i32 2, ptr %q, align 4
  catchret from %cp to label %done

done:
  ret i32 0
}

; Nested __try inside outer __try: inner __except executes in outer TryState (0)
; and its catchret does NOT pop outer TryState (0).
define i32 @seh_nested_except_keeps_outer_state(ptr %p, ptr %q, ptr %r) personality ptr @__C_specific_handler {
; CHECK-LABEL: seh_nested_except_keeps_outer_state:
; CHECK:       movl $3, (%{{.*}})
; CHECK-LABEL: .Llsda_begin1:
; CHECK:         .long 1
; CHECK:         .long .LBB1_{{[0-9]+}}@IMGREL
entry:
  invoke void @llvm.seh.try.begin()
          to label %outer.body unwind label %outer.disp

outer.body:
  invoke void @llvm.seh.try.begin()
          to label %inner.body unwind label %inner.disp

inner.body:
  store volatile i32 1, ptr %p, align 4
  invoke void @llvm.seh.try.end()
          to label %after.inner unwind label %inner.disp

inner.disp:
  %ics = catchswitch within none [label %inner.except] unwind label %outer.disp

inner.except:
  %icp = catchpad within %ics [ptr null]
  store volatile i32 2, ptr %q, align 4
  catchret from %icp to label %after.inner

after.inner:
  store volatile i32 3, ptr %r, align 4
  invoke void @llvm.seh.try.end()
          to label %done unwind label %outer.disp

outer.disp:
  %ocs = catchswitch within none [label %outer.except] unwind to caller

outer.except:
  %ocp = catchpad within %ocs [ptr null]
  catchret from %ocp to label %done

done:
  ret i32 0
}
