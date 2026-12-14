; RUN: llc -mtriple=x86_64-pc-windows-msvc < %s | FileCheck %s

declare i32 @__C_specific_handler(...)
declare void @may_raise()
declare void @llvm.localescape(...)
declare ptr @llvm.eh.recoverfp(ptr, ptr)
declare ptr @llvm.localrecover(ptr, ptr, i32)

; Verify that when a Win64 SEH parent function dynamically realigns the stack
; (64-byte alignment), it emits $parent_frame_offset = 0 and
; $parent_frame_align_mask = -64, and the SEH filter recovers the realigned
; local frame base via (EstablisherFrame + offset) & mask.

; CHECK-LABEL: realign_parent:
; CHECK:       andq $-64, %rsp
; CHECK:       .Lrealign_parent$frame_escape_0 =
; CHECK:       .seh_handlerdata
; CHECK-NEXT:  .Lrealign_parent$parent_frame_offset = 0
; CHECK:       .Llsda_end0:
; CHECK-NEXT:  .Lrealign_parent$parent_frame_align_mask = -64

define i32 @realign_parent() personality ptr @__C_specific_handler {
entry:
  %magic = alloca i64, align 64
  call void (...) @llvm.localescape(ptr %magic)
  store i64 42, ptr %magic, align 64
  invoke void @may_raise()
          to label %cont unwind label %lpad

lpad:
  %cs = catchswitch within none [label %handler] unwind to caller

handler:
  %cp = catchpad within %cs [ptr @realign_filter]
  catchret from %cp to label %cont

cont:
  ret i32 0
}

; CHECK-LABEL: realign_filter:
; CHECK:       .Lrealign_parent$parent_frame_offset
; CHECK:       .Lrealign_parent$parent_frame_align_mask
; CHECK:       andq
; CHECK:       .Lrealign_parent$frame_escape_0

define internal i32 @realign_filter(ptr %exptrs, ptr %fp) {
entry:
  %parent_fp = call ptr @llvm.eh.recoverfp(ptr @realign_parent, ptr %fp)
  %magic_ptr = call ptr @llvm.localrecover(ptr @realign_parent, ptr %parent_fp, i32 0)
  %val = load i64, ptr %magic_ptr, align 64
  %cmp = icmp eq i64 %val, 42
  %res = zext i1 %cmp to i32
  ret i32 %res
}
