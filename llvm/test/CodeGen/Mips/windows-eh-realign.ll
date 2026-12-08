; RUN: llc -mtriple=mipsel-pc-windows-msvc19.33 -O2 < %s | FileCheck %s --check-prefix=NTUW
; RUN: llc -mtriple=mipsel-pc-windows-msvc19.33 -O2 -filetype=obj < %s -o %t.obj
; RUN: %python %llvm_src_root/utils/ntuw-check.py %t.obj | FileCheck %s --check-prefix=EVERYPC

; Stack realignment combined with Windows NTUW C++ EH (__CxxFrameHandler3) and
; C SEH (__C_specific_handler). Funclets must not realign their own $sp; they
; recompute the parent's aligned frame base in $s7 ($23) from $fp, while fixed
; objects (catch objects and UnwindHelp) stay addressed from $fp. SEH filters
; apply the parent's published $parent_frame_mask to the recovered incoming $sp.

%rtti.TypeDescriptor2 = type { ptr, ptr, [3 x i8] }
@"??_7type_info@@6B@" = external constant ptr
@"??_R0H@8" = linkonce_odr global %rtti.TypeDescriptor2 { ptr @"??_7type_info@@6B@", ptr null, [3 x i8] c".H\00" }

declare void @use(ptr)
declare i32 @filt(i32, ptr)
declare i32 @__CxxFrameHandler3(...)
declare i32 @__C_specific_handler(...)
declare void @llvm.localescape(...)
declare ptr @llvm.eh.recoverfp(ptr, ptr)
declare ptr @llvm.localrecover(ptr, ptr, i32 immarg)

; NTUW-LABEL: realigned_cxx_ntuw:
; NTUW:         move $fp, $sp
; NTUW:         and $sp, $sp, ${{[0-9]+}}
; NTUW:         move $23, $sp
; NTUW:         .seh_endprologue
; NTUW-LABEL: "?catch${{[0-9]+}}@?0?realigned_cxx_ntuw@4HA":
; NTUW:         move $fp, $5
; NTUW-NOT:     and $sp, $sp,
; NTUW:         and $23, $23, ${{[0-9]+}}
; NTUW:         .seh_endprologue
define i32 @realigned_cxx_ntuw(i32 %n) personality ptr @__CxxFrameHandler3 {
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

; NTUW-LABEL: realigned_seh:
; NTUW:         and $sp, $sp, ${{[0-9]+}}
; NTUW:         .Lrealigned_seh$parent_frame_mask = -64
; NTUW-LABEL: "?filt$0@0@realigned_seh@@":
; NTUW:         %hi(.Lrealigned_seh$parent_frame_offset)
; NTUW:         %hi(.Lrealigned_seh$parent_frame_mask)
; NTUW:         %lo(.Lrealigned_seh$parent_frame_mask)
; NTUW:         and ${{[0-9]+}},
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

define internal i32 @"?filt$0@0@realigned_seh@@"(ptr %eptrs, ptr %frame) {
entry:
  %fp = call ptr @llvm.eh.recoverfp(ptr @realigned_seh, ptr %frame)
  %buf = call ptr @llvm.localrecover(ptr @realigned_seh, ptr %fp, i32 0)
  %v = load i32, ptr %buf, align 64
  %r = call i32 @filt(i32 %v, ptr %buf)
  ret i32 %r
}

; EVERYPC: 0 bad
