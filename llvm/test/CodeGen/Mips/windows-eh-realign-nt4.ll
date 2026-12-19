; RUN: llc -mtriple=mipsel-pc-windows-msvc12.0 -O2 < %s | FileCheck %s

; Stack realignment combined with legacy NT 4.0 C++ EH (__CxxFrameHandler) and
; C SEH (__C_specific_handler). NT 4.0 funclets must not realign their own $sp;
; instead they recompute the parent's aligned base in $s7 ($23) from $fp, while
; fixed objects (catch objects and pinned legacy UnwindHelp) stay on $fp.

%rtti.TypeDescriptor2 = type { ptr, ptr, [3 x i8] }
@"??_7type_info@@6B@" = external constant ptr
@"??_R0H@8" = linkonce_odr global %rtti.TypeDescriptor2 { ptr @"??_7type_info@@6B@", ptr null, [3 x i8] c".H\00" }

declare void @use(ptr)
declare i32 @filt(i32, ptr)
declare i32 @__CxxFrameHandler(...)
declare i32 @__C_specific_handler(...)
declare void @llvm.localescape(...)
declare ptr @llvm.eh.recoverfp(ptr, ptr)
declare ptr @llvm.localrecover(ptr, ptr, i32 immarg)

; CHECK-LABEL: realigned_cxx_nt4:
; CHECK:         move $fp, $sp
; CHECK:         and $sp, $sp, ${{[0-9]+}}
; CHECK:         move $23, $sp
; CHECK:         .seh_endprologue
; CHECK-LABEL: "?catch${{[0-9]+}}@?0?realigned_cxx_nt4@4HA":
; CHECK:         move $fp, $2
; CHECK-NOT:     and $sp, $sp,
; CHECK:         and $23, $23, ${{[0-9]+}}
; CHECK:         .seh_endprologue
define i32 @realigned_cxx_nt4(i32 %n) personality ptr @__CxxFrameHandler {
entry:
  %buf = alloca [16 x i32], align 64
  %e = alloca i32, align 4
  store i32 %n, ptr %buf, align 64
  invoke void @use(ptr %buf)
          to label %done unwind label %dispatch

dispatch:
  %cs = catchswitch within none [label %catch] unwind to caller

catch:
  %cp = catchpad within %cs [ptr @"??_R0H@8", i32 0, ptr %e]
  call void @use(ptr %buf) [ "funclet"(token %cp) ]
  %ev = load i32, ptr %e, align 4
  %p1 = getelementptr inbounds i8, ptr %buf, i32 4
  %b1 = load i32, ptr %p1, align 4
  %s = add i32 %b1, %ev
  catchret from %cp to label %exit

done:
  %p2 = getelementptr inbounds i8, ptr %buf, i32 8
  %b2 = load i32, ptr %p2, align 8
  br label %exit

exit:
  %r = phi i32 [ %b2, %done ], [ %s, %catch ]
  ret i32 %r
}

; CHECK-LABEL: realigned_seh:
; CHECK:         and $sp, $sp, ${{[0-9]+}}
; CHECK:         .Lrealigned_seh$parent_frame_align_mask = -64
; CHECK-LABEL: "?filt$0@0@realigned_seh@@":
; CHECK:         %hi(.Lrealigned_seh$parent_frame_offset)
; CHECK:         %hi(.Lrealigned_seh$parent_frame_align_mask)
; CHECK:         %lo(.Lrealigned_seh$parent_frame_align_mask)
; CHECK:         and ${{[0-9]+}},
define i32 @realigned_seh(i32 %n) personality ptr @__C_specific_handler {
entry:
  %buf = alloca [16 x i32], align 64
  call void (...) @llvm.localescape(ptr %buf)
  store i32 %n, ptr %buf, align 64
  invoke void @use(ptr %buf)
          to label %done unwind label %dispatch

dispatch:
  %cs = catchswitch within none [label %except.ret] unwind to caller

except.ret:
  %cp = catchpad within %cs [ptr @"?filt$0@0@realigned_seh@@"]
  catchret from %cp to label %except

except:
  %p1 = getelementptr inbounds i8, ptr %buf, i32 4
  %v1 = load i32, ptr %p1, align 4
  ret i32 %v1

done:
  %p2 = getelementptr inbounds i8, ptr %buf, i32 8
  %v2 = load i32, ptr %p2, align 8
  ret i32 %v2
}

define internal i32 @"?filt$0@0@realigned_seh@@"(ptr %eptrs, ptr %faddr, ptr %frame) {
entry:
  %fp = call ptr @llvm.eh.recoverfp(ptr @realigned_seh, ptr %frame)
  %buf = call ptr @llvm.localrecover(ptr @realigned_seh, ptr %fp, i32 0)
  %v = load i32, ptr %buf, align 64
  %r = call i32 @filt(i32 %v, ptr %buf)
  ret i32 %r
}
