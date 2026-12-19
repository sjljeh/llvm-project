; RUN: llc -mtriple=thumbv7-pc-windows-msvc -O2 < %s | FileCheck %s

declare i32 @__C_specific_handler(...)
declare void @may_throw(ptr)
declare void @cleanup_fn(ptr)

; Verify that the parent allocates its large local frame (512 bytes), while
; the cleanup funclet does NOT re-allocate the parent's 512-byte local frame.
; CHECK-LABEL: large_frame_seh:
; CHECK:       .seh_stackalloc_w 512
; CHECK:       bl may_throw
; CHECK-LABEL: "?dtor$2@?0?large_frame_seh@4HA":
; CHECK-NOT:   .seh_stackalloc
; CHECK-NOT:   sub{{(\.w)?}} sp, {{.*}}#512
; CHECK:       bl cleanup_fn
; CHECK-NOT:   .seh_stackalloc
; CHECK-NOT:   add{{(\.w)?}} sp, {{.*}}#512
; CHECK:       .seh_endproc

define void @large_frame_seh() personality ptr @__C_specific_handler {
entry:
  %buf = alloca [512 x i8], align 4
  invoke void @may_throw(ptr %buf)
          to label %cont unwind label %cleanup

cont:
  call void @cleanup_fn(ptr %buf)
  ret void

cleanup:
  %cp = cleanuppad within none []
  call void @cleanup_fn(ptr %buf) [ "funclet"(token %cp) ]
  cleanupret from %cp unwind to caller
}
