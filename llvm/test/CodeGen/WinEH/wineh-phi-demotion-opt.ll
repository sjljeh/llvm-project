; RUN: opt -mtriple=x86_64-pc-windows-msvc -passes=win-eh-prepare -S < %s | FileCheck %s

declare i32 @__CxxFrameHandler4(...)
declare void @may_throw()
declare void @use(i32, i32)

; Verify WinEHPrepare:
; 1. Eliminates redundant spill stores when a PHI value is unchanged across
;    sequential invokes (no second store of %s0 in %bb1, no second store of %r1
;    in %bb2).
; 2. Shares a single dominating load per catchpad handler instead of reloading
;    before every use.
define i32 @sequential_invokes_shared_loads(i32 %a, i32 %b, i32 %c) personality ptr @__CxxFrameHandler4 {
; CHECK-LABEL: define i32 @sequential_invokes_shared_loads(
; CHECK-LABEL: entry:
; CHECK-DAG: %r.wineh.spillslot = alloca i32
; CHECK-DAG: %s.wineh.spillslot = alloca i32
; CHECK:   %r0 = add i32 %a, 1
; CHECK:   %s0 = add i32 %b, 2
; CHECK-DAG: store i32 %r0, ptr %r.wineh.spillslot
; CHECK-DAG: store i32 %s0, ptr %s.wineh.spillslot
; CHECK:   invoke void @may_throw()
; CHECK-LABEL: bb1:
; CHECK:   %r1 = add i32 %r0, %c
; CHECK:   store i32 %r1, ptr %r.wineh.spillslot
; CHECK-NOT: store i32 %s0, ptr %s.wineh.spillslot
; CHECK:   invoke void @may_throw()
; CHECK-LABEL: bb2:
; CHECK:   %s1 = add i32 %s0, %r1
; CHECK-NOT: store i32 %r1, ptr %r.wineh.spillslot
; CHECK:   store i32 %s1, ptr %s.wineh.spillslot
; CHECK:   invoke void @may_throw()
; CHECK-LABEL: catch1:
; CHECK:   %cp1 = catchpad within %cs
; CHECK-DAG: %r.wineh.reload{{[0-9]*}} = load i32, ptr %r.wineh.spillslot
; CHECK-DAG: %s.wineh.reload{{[0-9]*}} = load i32, ptr %s.wineh.spillslot
; CHECK-NOT: load i32, ptr %r.wineh.spillslot
; CHECK-NOT: load i32, ptr %s.wineh.spillslot
; CHECK:   call void @use(i32 %r.wineh.reload{{[0-9]*}}, i32 %s.wineh.reload{{[0-9]*}})
; CHECK:   call void @use(i32 %r.wineh.reload{{[0-9]*}}, i32 %s.wineh.reload{{[0-9]*}})
; CHECK:   catchret from %cp1
entry:
  %r0 = add i32 %a, 1
  %s0 = add i32 %b, 2
  invoke void @may_throw()
          to label %bb1 unwind label %dispatch

bb1:
  %r1 = add i32 %r0, %c
  invoke void @may_throw()
          to label %bb2 unwind label %dispatch

bb2:
  %s1 = add i32 %s0, %r1
  invoke void @may_throw()
          to label %exit unwind label %dispatch

dispatch:
  %r = phi i32 [ %r0, %entry ], [ %r1, %bb1 ], [ %r1, %bb2 ]
  %s = phi i32 [ %s0, %entry ], [ %s0, %bb1 ], [ %s1, %bb2 ]
  %cs = catchswitch within none [label %catch1, label %catch2] unwind to caller

catch1:
  %cp1 = catchpad within %cs [ptr null, i32 64, ptr null]
  call void @use(i32 %r, i32 %s) [ "funclet"(token %cp1) ]
  call void @use(i32 %r, i32 %s) [ "funclet"(token %cp1) ]
  %sum1 = add i32 %r, %s
  catchret from %cp1 to label %exit

catch2:
  %cp2 = catchpad within %cs [ptr null, i32 64, ptr null]
  call void @use(i32 %s, i32 %s) [ "funclet"(token %cp2) ]
  catchret from %cp2 to label %exit

exit:
  %res = phi i32 [ %s1, %bb2 ], [ %sum1, %catch1 ], [ 0, %catch2 ]
  ret i32 %res
}

; Verify loop-redefined SSA values are NOT erroneously eliminated across the
; backedge, while an unchanged second invoke inside the same iteration IS
; deduplicated.
define i32 @loop_redefined_value(i32 %n) personality ptr @__CxxFrameHandler4 {
; CHECK-LABEL: define i32 @loop_redefined_value(
; CHECK-LABEL: loop:
; CHECK:   %i = phi i32 [ 0, %entry ], [ %i.next, %latch ]
; CHECK:   store i32 %i, ptr %[[I_SLOT:.*]]
; CHECK:   invoke void @may_throw()
; CHECK-LABEL: mid:
; CHECK-NOT: store i32 %i, ptr %[[I_SLOT]]
; CHECK:   invoke void @may_throw()
entry:
  br label %loop

loop:
  %i = phi i32 [ 0, %entry ], [ %i.next, %latch ]
  invoke void @may_throw()
          to label %mid unwind label %dispatch

mid:
  invoke void @may_throw()
          to label %latch unwind label %dispatch

latch:
  %i.next = add i32 %i, 1
  %cmp = icmp slt i32 %i.next, %n
  br i1 %cmp, label %loop, label %done

dispatch:
  %i.eh = phi i32 [ %i, %loop ], [ %i, %mid ]
  %cs = catchswitch within none [label %catch] unwind to caller

catch:
  %cp = catchpad within %cs [ptr null, i32 64, ptr null]
  call void @use(i32 %i.eh, i32 %i.eh) [ "funclet"(token %cp) ]
  catchret from %cp to label %done

done:
  ret i32 0
}

; Verify async-EH (/EHa / SEH) entry-block PHI spills are placed AFTER all
; static entry allocas (including the newly created %.wineh.spillslot), never
; emitting a store before the alloca definition.
define i32 @async_eh_entry_arg_phi(i32 %arg, ptr %p) "trapping-eh" personality ptr @__C_specific_handler {
; CHECK-LABEL: define i32 @async_eh_entry_arg_phi(
; CHECK-LABEL: entry:
; CHECK:   %x.eh.wineh.spillslot = alloca i32
; CHECK-NEXT: %local = alloca i32
; CHECK-NEXT: store i32 %arg, ptr %x.eh.wineh.spillslot
; CHECK-NEXT: store volatile i32 1, ptr %local
; CHECK-NEXT: invoke void @may_throw()
entry:
  %local = alloca i32, align 4
  store volatile i32 1, ptr %local, align 4
  invoke void @may_throw()
          to label %cont unwind label %dispatch

cont:
  invoke void @may_throw()
          to label %done unwind label %dispatch

dispatch:
  %x.eh = phi i32 [ %arg, %entry ], [ 42, %cont ]
  %cs = catchswitch within none [label %catch] unwind to caller

catch:
  %cp = catchpad within %cs [ptr null]
  catchret from %cp to label %catch.body

catch.body:
  ret i32 %x.eh

done:
  ret i32 0
}

declare i32 @__C_specific_handler(...)
