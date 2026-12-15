; RUN: llc -mtriple=aarch64-windows-msvc < %s | FileCheck %s
; RUN: llc -mtriple=aarch64-windows-msvc -filetype=obj -o /dev/null %s

declare i32 @__C_specific_handler(...)
declare void @may_throw(ptr)
declare void @llvm.localescape(...)
declare ptr @llvm.eh.recoverfp(ptr, ptr)
declare ptr @llvm.localrecover(ptr, ptr, i32)

define dso_local i32 @realigned_parent() personality ptr @__C_specific_handler {
entry:
  %big = alloca [16 x i32], align 64
  %val = alloca i32, align 4
  call void (...) @llvm.localescape(ptr %val)
  store i32 42, ptr %val, align 4
  invoke void @may_throw(ptr %big)
          to label %cont unwind label %catch.dispatch

catch.dispatch:
  %cs = catchswitch within none [label %catch] unwind to caller

catch:
  %cp = catchpad within %cs [ptr @filter_realigned]
  catchret from %cp to label %cont

cont:
  %r = load i32, ptr %val, align 4
  ret i32 %r
}

define internal i32 @filter_realigned(ptr %exc, ptr %fp) {
entry:
  %recovered = call ptr @llvm.eh.recoverfp(ptr @realigned_parent, ptr %fp)
  %val.ptr = call ptr @llvm.localrecover(ptr @realigned_parent, ptr %recovered, i32 0)
  %v = load i32, ptr %val.ptr, align 4
  ret i32 %v
}

; CHECK-LABEL: realigned_parent:
; CHECK:       .Lrealigned_parent$parent_frame_offset = -
; CHECK:       .Lrealigned_parent$parent_frame_align_mask = -64

; CHECK-LABEL: filter_realigned:
; CHECK:       .Lrealigned_parent$parent_frame_offset
; CHECK:       .Lrealigned_parent$parent_frame_align_mask
; CHECK:       and x{{[0-9]+}}, x{{[0-9]+}}, x{{[0-9]+}}
; CHECK:       .Lrealigned_parent$frame_escape_0
