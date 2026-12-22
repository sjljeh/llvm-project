; RUN: llc -mtriple=x86_64-pc-windows-msvc -O2 < %s | FileCheck %s

%rtti.TypeDescriptor = type { ptr, ptr, [8 x i8] }
@"??_7type_info@@6B@" = external constant ptr
@"??_R0?AUE@@@8" = linkonce_odr global %rtti.TypeDescriptor { ptr @"??_7type_info@@6B@", ptr null, [8 x i8] c".?AUE@@\00" }

declare i32 @__CxxFrameHandler3(...)
declare void @may_throw()
declare void @use_ptr(ptr)
declare void @use_i32(i32)

; Catch-by-reference (Adjectives & 8 == HT_IsReference):
; StackProtector must NOT emit __security_cookie / __GSHandlerCheck_EH for the
; compiler-owned reference catch slot.
define void @catch_by_ref() sspstrong personality ptr @__CxxFrameHandler3 {
; CHECK-LABEL: catch_by_ref:
; CHECK-NOT: __GSHandlerCheck_EH
; CHECK-NOT: __security_cookie
; CHECK: .seh_handler __CxxFrameHandler3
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
  catchret from %cp to label %done

done:
  ret void
}

; Catch-by-value (Adjectives == 0): StackProtector MUST emit a stack cookie
; because the catch-object slot address may be exposed to a copy constructor.
define void @catch_by_value() sspstrong personality ptr @__CxxFrameHandler3 {
; CHECK-LABEL: catch_by_value:
; CHECK: .seh_handler __GSHandlerCheck_EH
; CHECK: __security_cookie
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
  catchret from %cp to label %done

done:
  ret void
}
