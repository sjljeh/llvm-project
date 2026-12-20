; RUN: opt -mtriple=x86_64-pc-windows-msvc -passes=gvn -S < %s | FileCheck %s --check-prefix=GVN
; RUN: llc -mtriple=x86_64-pc-windows-msvc -O2 < %s | FileCheck %s --check-prefix=SSP

%rtti.TypeDescriptor = type { ptr, ptr, [8 x i8] }
@"??_7type_info@@6B@" = external constant ptr
@"??_R0?AUE@@@8" = linkonce_odr global %rtti.TypeDescriptor { ptr @"??_7type_info@@6B@", ptr null, [8 x i8] c".?AUE@@\00" }

declare i32 @__CxxFrameHandler4(...)
declare void @may_throw()
declare void @use_ptr(ptr)
declare void @use_i32(i32)

; Catch-by-reference (Adjectives & 8 == HT_IsReference):
; - CaptureTracking must NOT treat %ex_slot as captured by catchpad, so GVN
;   eliminates the second load of %ex_slot across @use_ptr.
; - StackProtector must NOT emit __security_cookie / __GSHandlerCheck_EH4 for
;   the compiler-owned reference catch slot.
define void @catch_by_ref() sspstrong personality ptr @__CxxFrameHandler4 {
; GVN-LABEL: define void @catch_by_ref()
; GVN-LABEL: catch:
; GVN:   %p1 = load ptr, ptr %ex_slot, align 8
; GVN:   call void @use_ptr(ptr %p1)
; GVN-NOT: load ptr, ptr %ex_slot
; GVN:   call void @use_ptr(ptr %p1)
; SSP-LABEL: catch_by_ref:
; SSP-NOT: __GSHandlerCheck_EH4
; SSP-NOT: __security_cookie
; SSP: .seh_handler __CxxFrameHandler4
entry:
  %ex_slot = alloca ptr, align 8
  invoke void @may_throw()
          to label %done unwind label %dispatch

dispatch:
  %cs = catchswitch within none [label %catch] unwind to caller

catch:
  %cp = catchpad within %cs [ptr @"??_R0?AUE@@@8", i32 9, ptr %ex_slot]
  %p1 = load ptr, ptr %ex_slot, align 8
  call void @use_ptr(ptr %p1) [ "funclet"(token %cp) ]
  %p2 = load ptr, ptr %ex_slot, align 8
  call void @use_ptr(ptr %p2) [ "funclet"(token %cp) ]
  catchret from %cp to label %done

done:
  ret void
}

; Loop re-entering catchpad: catchpad is still a ModRef barrier, so GVN must
; NOT hoist or reuse the load across catchpad iterations.
define void @catch_by_ref_in_loop(i32 %n) personality ptr @__CxxFrameHandler4 {
; GVN-LABEL: define void @catch_by_ref_in_loop(
; GVN-LABEL: catch:
; GVN:   %cp = catchpad within %cs
; GVN:   %p1 = load ptr, ptr %ex_slot, align 8
; GVN:   call void @use_ptr(ptr %p1)
; GVN-NOT: load ptr, ptr %ex_slot
; GVN:   call void @use_ptr(ptr %p1)
entry:
  %ex_slot = alloca ptr, align 8
  br label %loop

loop:
  %i = phi i32 [ 0, %entry ], [ %next, %latch ]
  invoke void @may_throw()
          to label %latch unwind label %dispatch

dispatch:
  %cs = catchswitch within none [label %catch] unwind to caller

catch:
  %cp = catchpad within %cs [ptr @"??_R0?AUE@@@8", i32 9, ptr %ex_slot]
  %p1 = load ptr, ptr %ex_slot, align 8
  call void @use_ptr(ptr %p1) [ "funclet"(token %cp) ]
  %p2 = load ptr, ptr %ex_slot, align 8
  call void @use_ptr(ptr %p2) [ "funclet"(token %cp) ]
  catchret from %cp to label %latch

latch:
  %next = add i32 %i, 1
  %cond = icmp slt i32 %next, %n
  br i1 %cond, label %loop, label %done

done:
  ret void
}

; Catch-by-value (Adjectives == 0): a user copy constructor may capture the
; catch object address, so GVN must conservatively keep the second load.
define void @catch_by_value_conservative() personality ptr @__CxxFrameHandler4 {
; GVN-LABEL: define void @catch_by_value_conservative()
; GVN-LABEL: catch:
; GVN:   %v1 = load i32, ptr %val_slot, align 4
; GVN:   call void @use_i32(i32 %v1)
; GVN:   %v2 = load i32, ptr %val_slot, align 4
; GVN:   call void @use_i32(i32 %v2)
entry:
  %val_slot = alloca i32, align 4
  invoke void @may_throw()
          to label %done unwind label %dispatch

dispatch:
  %cs = catchswitch within none [label %catch] unwind to caller

catch:
  %cp = catchpad within %cs [ptr @"??_R0?AUE@@@8", i32 0, ptr %val_slot]
  %v1 = load i32, ptr %val_slot, align 4
  call void @use_i32(i32 %v1) [ "funclet"(token %cp) ]
  %v2 = load i32, ptr %val_slot, align 4
  call void @use_i32(i32 %v2) [ "funclet"(token %cp) ]
  catchret from %cp to label %done

done:
  ret void
}
