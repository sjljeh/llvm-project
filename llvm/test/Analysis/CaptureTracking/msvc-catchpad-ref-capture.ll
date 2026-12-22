; RUN: opt -mtriple=x86_64-pc-windows-msvc -passes=gvn -S < %s | FileCheck %s --check-prefix=GVN
; RUN: opt -mtriple=x86_64-pc-windows-msvc -passes='early-cse<memssa>' -S < %s | FileCheck %s --check-prefix=EARLYCSE
; RUN: opt -mtriple=x86_64-pc-windows-msvc -passes=licm -S < %s | FileCheck %s --check-prefix=LICM
; RUN: opt -mtriple=x86_64-pc-windows-msvc -passes=memcpyopt -S < %s | FileCheck %s --check-prefix=MEMCPYOPT

%rtti.TypeDescriptor = type { ptr, ptr, [8 x i8] }
@"??_7type_info@@6B@" = external constant ptr
@"??_R0?AUE@@@8" = linkonce_odr global %rtti.TypeDescriptor { ptr @"??_7type_info@@6B@", ptr null, [8 x i8] c".?AUE@@\00" }

declare i32 @__CxxFrameHandler3(...)
declare void @may_throw()
declare void @use_ptr(ptr)
declare void @use_i32(i32)
declare void @llvm.memcpy.p0.p0.i64(ptr noalias writeonly captures(none), ptr noalias readonly captures(none), i64, i1 immarg)

; 1. Catch-by-reference (Adjectives & 8 == HT_IsReference):
; CaptureTracking must NOT treat %ex_slot as captured by catchpad, so GVN and
; EarlyCSE eliminate the redundant second load of %ex_slot across @use_ptr.
define void @catch_by_ref() personality ptr @__CxxFrameHandler3 {
; GVN-LABEL: define void @catch_by_ref()
; GVN-LABEL: catch:
; GVN:   %p1 = load ptr, ptr %ex_slot, align 8
; GVN:   call void @use_ptr(ptr %p1)
; GVN-NOT: load ptr, ptr %ex_slot
; GVN:   call void @use_ptr(ptr %p1)
; EARLYCSE-LABEL: define void @catch_by_ref()
; EARLYCSE-LABEL: catch:
; EARLYCSE:   %p1 = load ptr, ptr %ex_slot, align 8
; EARLYCSE:   call void @use_ptr(ptr %p1)
; EARLYCSE-NOT: load ptr, ptr %ex_slot
; EARLYCSE:   call void @use_ptr(ptr %p1)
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

; 2. Loop re-entering catchpad: catchpad is still a ModRef barrier, so GVN/LICM
; must NOT hoist %p1 out of the catchpad across iterations, while still
; eliminating the redundant load within a single catchpad execution.
define void @catch_by_ref_in_loop(i32 %n) personality ptr @__CxxFrameHandler3 {
; GVN-LABEL: define void @catch_by_ref_in_loop(
; GVN-LABEL: catch:
; GVN:   %cp = catchpad within %cs
; GVN:   %p1 = load ptr, ptr %ex_slot, align 8
; GVN:   call void @use_ptr(ptr %p1)
; GVN-NOT: load ptr, ptr %ex_slot
; GVN:   call void @use_ptr(ptr %p1)
; LICM-LABEL: define void @catch_by_ref_in_loop(
; LICM-LABEL: catch:
; LICM:   %cp = catchpad within %cs
; LICM:   %p1 = load ptr, ptr %ex_slot, align 8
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

; 3. Loop strictly inside a catchpad handler: LICM CAN hoist the load of
; %ex_slot out of the inner loop because %ex_slot is not captured and no
; catchpad executes inside the inner loop.
define void @catch_by_ref_inner_loop(i32 %n) personality ptr @__CxxFrameHandler3 {
; LICM-LABEL: define void @catch_by_ref_inner_loop(
; LICM-LABEL: catch:
; LICM:   %cp = catchpad within %cs
; LICM:   %p = load ptr, ptr %ex_slot, align 8
; LICM:   br label %inner
; LICM-LABEL: inner:
; LICM-NOT: load ptr, ptr %ex_slot
; LICM:   call void @use_ptr(ptr %p)
entry:
  %ex_slot = alloca ptr, align 8
  invoke void @may_throw()
          to label %done unwind label %dispatch

dispatch:
  %cs = catchswitch within none [label %catch] unwind to caller

catch:
  %cp = catchpad within %cs [ptr @"??_R0?AUE@@@8", i32 9, ptr %ex_slot]
  br label %inner

inner:
  %i = phi i32 [ 0, %catch ], [ %next, %inner ]
  %p = load ptr, ptr %ex_slot, align 8
  call void @use_ptr(ptr %p) [ "funclet"(token %cp) ]
  %next = add i32 %i, 1
  %cond = icmp slt i32 %next, %n
  br i1 %cond, label %inner, label %catch.exit

catch.exit:
  catchret from %cp to label %done

done:
  ret void
}

; 4. Catch-by-value (Adjectives == 0): a user copy constructor may capture the
; catch object address, so GVN must conservatively keep the second load.
define void @catch_by_value_conservative() personality ptr @__CxxFrameHandler3 {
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

; 5. Wide ConstantInt (>64 bits) in catchpad adjectives must be treated
; conservatively without asserting/truncating in APInt::getZExtValue().
define void @catch_wide_adjectives_conservative() personality ptr @__CxxFrameHandler3 {
; GVN-LABEL: define void @catch_wide_adjectives_conservative()
; GVN-LABEL: catch:
; GVN:   %p1 = load ptr, ptr %ex_slot, align 8
; GVN:   call void @use_ptr(ptr %p1)
; GVN:   %p2 = load ptr, ptr %ex_slot, align 8
; GVN:   call void @use_ptr(ptr %p2)
entry:
  %ex_slot = alloca ptr, align 8
  invoke void @may_throw()
          to label %done unwind label %dispatch

dispatch:
  %cs = catchswitch within none [label %catch] unwind to caller

catch:
  %cp = catchpad within %cs [ptr null, i128 18446744073709551624, ptr %ex_slot]
  %p1 = load ptr, ptr %ex_slot, align 8
  call void @use_ptr(ptr %p1) [ "funclet"(token %cp) ]
  %p2 = load ptr, ptr %ex_slot, align 8
  call void @use_ptr(ptr %p2) [ "funclet"(token %cp) ]
  catchret from %cp to label %done

done:
  ret void
}

; 6. MemCpyOpt stack-move optimization must NOT rewrite catchpad arg 2 into a
; GEP into another alloca (which breaks IR verifier / WinEH catch-slot lowering).
define ptr @memcpyopt_no_catchpad_gep(ptr %a, ptr %b) personality ptr @__CxxFrameHandler3 {
; MEMCPYOPT-LABEL: define ptr @memcpyopt_no_catchpad_gep(
; MEMCPYOPT:   %ex_slot = alloca ptr, align 8
; MEMCPYOPT:   %cp = catchpad within %cs [ptr null, i32 8, ptr %ex_slot]
entry:
  %src = alloca [2 x ptr], align 8
  %ex_slot = alloca ptr, align 8
  store ptr %a, ptr %src, align 8
  %src1 = getelementptr inbounds [2 x ptr], ptr %src, i64 0, i64 1
  store ptr %b, ptr %src1, align 8
  call void @llvm.memcpy.p0.p0.i64(ptr align 8 %ex_slot, ptr align 8 %src1, i64 8, i1 false)
  invoke void @may_throw()
          to label %ok unwind label %catch.dispatch

catch.dispatch:
  %cs = catchswitch within none [label %catch] unwind to caller

catch:
  %cp = catchpad within %cs [ptr null, i32 8, ptr %ex_slot]
  %val = load ptr, ptr %ex_slot, align 8
  call void @use_ptr(ptr %val) [ "funclet"(token %cp) ]
  catchret from %cp to label %done

ok:
  br label %done

done:
  %res = phi ptr [ %val, %catch ], [ %a, %ok ]
  ret ptr %res
}
