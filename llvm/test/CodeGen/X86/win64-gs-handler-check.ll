; RUN: llc -mtriple=x86_64-pc-windows-msvc < %s | FileCheck %s

declare i32 @__CxxFrameHandler4(...)
declare i32 @__CxxFrameHandler3(...)
declare i32 @__C_specific_handler(...)
declare void @use(ptr)
declare void @may_throw()
declare void @dtor(ptr)

; 1. No EH personality -> __GSHandlerCheck with 4-byte GSUnwindInfo (flags = 0).
; CHECK-LABEL: gs_no_eh:
; CHECK:       .seh_proc gs_no_eh
; CHECK-NEXT:  .seh_handler __GSHandlerCheck, @unwind, @except
; CHECK:       .seh_handlerdata
; CHECK-NEXT:  .long {{[0-9]+}} # GS handler data (cookie offset | flags)
; CHECK-NEXT:  .text
; CHECK-NEXT:  .seh_endproc
define void @gs_no_eh() uwtable sspstrong {
entry:
  %buf = alloca [64 x i8], align 16
  call void @use(ptr %buf)
  ret void
}

; 2. FH4 with try/catch -> __GSHandlerCheck_EH4 on parent (flags = 3), plain
;    __CxxFrameHandler4 on catch funclet (no GS data).
; CHECK-LABEL: gs_fh4_try_catch:
; CHECK:       .seh_proc gs_fh4_try_catch
; CHECK-NEXT:  .seh_handler __GSHandlerCheck_EH4, @unwind, @except
; CHECK:       .seh_handlerdata
; CHECK-NEXT:  .long $cppxdata$gs_fh4_try_catch@IMGREL
; CHECK-NEXT:  .long {{[0-9]+}} # GS handler data (cookie offset | flags)
; CHECK-NEXT:  .text
; CHECK-NEXT:  .seh_endproc
; CHECK-LABEL: "?catch${{[0-9]+}}@?0?gs_fh4_try_catch@4HA":
; CHECK-NOT:   __GSHandlerCheck
; CHECK:       .seh_endproc
define void @gs_fh4_try_catch() uwtable sspstrong personality ptr @__CxxFrameHandler4 {
entry:
  %buf = alloca [64 x i8], align 16
  call void @use(ptr %buf)
  invoke void @may_throw()
          to label %exit unwind label %catch.dispatch

catch.dispatch:
  %cs = catchswitch within none [label %catch.body] unwind to caller

catch.body:
  %cp = catchpad within %cs [ptr null, i32 64, ptr null]
  catchret from %cp to label %exit

exit:
  ret void
}

; 3. FH4 unwind-only (cleanuppad, no try) -> __GSHandlerCheck_EH4 with both
;    @unwind and @except on UNWIND_INFO so cookie is checked on dispatch & unwind.
; CHECK-LABEL: gs_fh4_unwind_only:
; CHECK:       .seh_proc gs_fh4_unwind_only
; CHECK-NEXT:  .seh_handler __GSHandlerCheck_EH4, @unwind, @except
; CHECK:       .seh_handlerdata
; CHECK-NEXT:  .long $cppxdata$gs_fh4_unwind_only@IMGREL
; CHECK-NEXT:  .long {{[0-9]+}} # GS handler data (cookie offset | flags)
; CHECK-NEXT:  .text
; CHECK-NEXT:  .seh_endproc
define void @gs_fh4_unwind_only() uwtable sspstrong personality ptr @__CxxFrameHandler4 {
entry:
  %buf = alloca [64 x i8], align 16
  call void @use(ptr %buf)
  invoke void @may_throw()
          to label %exit unwind label %cleanup

cleanup:
  %cl = cleanuppad within none []
  call void @dtor(ptr %buf) [ "funclet"(token %cl) ]
  cleanupret from %cl unwind to caller

exit:
  ret void
}

; 4. FH3 -> __GSHandlerCheck_EH.
; CHECK-LABEL: gs_fh3:
; CHECK:       .seh_proc gs_fh3
; CHECK-NEXT:  .seh_handler __GSHandlerCheck_EH, @unwind, @except
; CHECK:       .seh_handlerdata
; CHECK-NEXT:  .long $cppxdata$gs_fh3@IMGREL
; CHECK-NEXT:  .long {{[0-9]+}} # GS handler data (cookie offset | flags)
; CHECK-NEXT:  .text
; CHECK-NEXT:  .seh_endproc
define void @gs_fh3() uwtable sspstrong personality ptr @__CxxFrameHandler3 {
entry:
  %buf = alloca [64 x i8], align 16
  call void @use(ptr %buf)
  invoke void @may_throw()
          to label %exit unwind label %catch.dispatch

catch.dispatch:
  %cs = catchswitch within none [label %catch.body] unwind to caller

catch.body:
  %cp = catchpad within %cs [ptr null, i32 64, ptr null]
  catchret from %cp to label %exit

exit:
  ret void
}

; 5. Table SEH (__C_specific_handler) -> __GSHandlerCheck_SEH.
; CHECK-LABEL: gs_seh:
; CHECK:       .seh_proc gs_seh
; CHECK-NEXT:  .seh_handler __GSHandlerCheck_SEH, @unwind, @except
; CHECK:       .seh_handlerdata
; CHECK:       .long {{[0-9]+}} # GS handler data (cookie offset | flags)
; CHECK-NEXT:  .text
; CHECK-NEXT:  .seh_endproc
define void @gs_seh() uwtable sspstrong personality ptr @__C_specific_handler {
entry:
  %buf = alloca [64 x i8], align 16
  call void @use(ptr %buf)
  invoke void @may_throw()
          to label %exit unwind label %catch.dispatch

catch.dispatch:
  %cs = catchswitch within none [label %catch.body] unwind to caller

catch.body:
  %cp = catchpad within %cs [ptr null]
  catchret from %cp to label %exit

exit:
  ret void
}
