; RUN: llc -mtriple=x86_64-pc-windows-msvc < %s | FileCheck %s
; RUN: llc -mtriple=x86_64-pc-windows-msvc -filetype=obj < %s | llvm-readobj --unwind - | FileCheck --check-prefix=OBJ %s
; RUN: llc -mtriple=x86_64-w64-mingw32 < %s | FileCheck --check-prefix=MINGW %s
; MINGW-LABEL: gs_no_eh:
; MINGW:       .seh_proc gs_no_eh
; MINGW-NOT:   __GSHandlerCheck
; MINGW:       .seh_endproc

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
;
; OBJ:      StartAddress: gs_no_eh
; OBJ:      Handler: __GSHandlerCheck
; OBJ-NEXT: GSHandlerData {
; OBJ-NEXT:   GSCookieOffset: 0x{{[0-9A-F]+}}
; OBJ-NEXT:   Flags [ (0x0)
; OBJ-NEXT:   ]
; OBJ-NEXT: }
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
;
; OBJ:      StartAddress: gs_fh4_try_catch
; OBJ:      Handler: __GSHandlerCheck_EH4
; OBJ:      GSHandlerData {
; OBJ-NEXT:   GSCookieOffset: 0x{{[0-9A-F]+}}
; OBJ-NEXT:   Flags [ (0x3)
; OBJ-NEXT:     HasEHA (0x1)
; OBJ-NEXT:     HasEHU (0x2)
; OBJ-NEXT:   ]
; OBJ-NEXT: }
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

; 3. FH4 unwind-only (cleanuppad, no try) -> __GSHandlerCheck_EH4 with exact
;    GSFlags = 0x2 (HasEHU only).
; CHECK-LABEL: gs_fh4_unwind_only:
; CHECK:       .seh_proc gs_fh4_unwind_only
; CHECK-NEXT:  .seh_handler __GSHandlerCheck_EH4, @unwind, @except
; CHECK:       .seh_handlerdata
; CHECK-NEXT:  .long $cppxdata$gs_fh4_unwind_only@IMGREL
; CHECK-NEXT:  .long {{[0-9]+}} # GS handler data (cookie offset | flags)
; CHECK-NEXT:  .text
; CHECK-NEXT:  .seh_endproc
;
; OBJ:      StartAddress: gs_fh4_unwind_only
; OBJ:      Handler: __GSHandlerCheck_EH4
; OBJ:      GSHandlerData {
; OBJ-NEXT:   GSCookieOffset: 0x{{[0-9A-F]+}}
; OBJ-NEXT:   Flags [ (0x2)
; OBJ-NEXT:     HasEHU (0x2)
; OBJ-NEXT:   ]
; OBJ-NEXT: }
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

; 4. FH3 cleanup-only -> __GSHandlerCheck_EH with exact GSFlags = 0x2 (HasEHU).
; CHECK-LABEL: gs_fh3_cleanup_only:
; CHECK:       .seh_proc gs_fh3_cleanup_only
; CHECK-NEXT:  .seh_handler __GSHandlerCheck_EH, @unwind, @except
; CHECK:       .seh_handlerdata
; CHECK-NEXT:  .long $cppxdata$gs_fh3_cleanup_only@IMGREL
; CHECK-NEXT:  .long {{[0-9]+}} # GS handler data (cookie offset | flags)
; CHECK-NEXT:  .text
; CHECK-NEXT:  .seh_endproc
;
; OBJ:      StartAddress: gs_fh3_cleanup_only
; OBJ:      Handler: __GSHandlerCheck_EH
; OBJ:      GSHandlerData {
; OBJ-NEXT:   GSCookieOffset: 0x{{[0-9A-F]+}}
; OBJ-NEXT:   Flags [ (0x2)
; OBJ-NEXT:     HasEHU (0x2)
; OBJ-NEXT:   ]
; OBJ-NEXT: }
define void @gs_fh3_cleanup_only() uwtable sspstrong personality ptr @__CxxFrameHandler3 {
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

; 5. FH3 try/catch -> __GSHandlerCheck_EH with exact GSFlags = 0x3 (HasEHA | HasEHU).
; CHECK-LABEL: gs_fh3:
; CHECK:       .seh_proc gs_fh3
; CHECK-NEXT:  .seh_handler __GSHandlerCheck_EH, @unwind, @except
; CHECK:       .seh_handlerdata
; CHECK-NEXT:  .long $cppxdata$gs_fh3@IMGREL
; CHECK-NEXT:  .long {{[0-9]+}} # GS handler data (cookie offset | flags)
; CHECK-NEXT:  .text
; CHECK-NEXT:  .seh_endproc
;
; OBJ:      StartAddress: gs_fh3
; OBJ:      Handler: __GSHandlerCheck_EH
; OBJ:      GSHandlerData {
; OBJ-NEXT:   GSCookieOffset: 0x{{[0-9A-F]+}}
; OBJ-NEXT:   Flags [ (0x3)
; OBJ-NEXT:     HasEHA (0x1)
; OBJ-NEXT:     HasEHU (0x2)
; OBJ-NEXT:   ]
; OBJ-NEXT: }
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

; 6. Table SEH __except-only -> exact GSFlags = 0x1 (HasEHA only).
; CHECK-LABEL: gs_seh_except_only:
; CHECK:       .seh_proc gs_seh_except_only
; CHECK-NEXT:  .seh_handler __GSHandlerCheck_SEH, @unwind, @except
; CHECK:       .seh_setframe %rbp, [[#SEH1_FP:]]
; CHECK:       xorq %rbp, %[[REG1:[a-z0-9]+]]
; CHECK-NEXT:  movq %[[REG1]], [[#%d,SEH1_SLOT:]](%rbp)
; CHECK:       .seh_handlerdata
; CHECK:       .long [[#%d, SEH1_FP + SEH1_SLOT + 1]] # GS handler data (cookie offset | flags)
; CHECK-NEXT:  .text
; CHECK-NEXT:  .seh_endproc
define void @gs_seh_except_only() uwtable sspstrong personality ptr @__C_specific_handler {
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

; 7. Table SEH __finally-only -> exact GSFlags = 0x2 (HasEHU only).
; CHECK-LABEL: gs_seh_finally_only:
; CHECK:       .seh_proc gs_seh_finally_only
; CHECK-NEXT:  .seh_handler __GSHandlerCheck_SEH, @unwind, @except
; CHECK:       .seh_setframe %rbp, [[#SEH2_FP:]]
; CHECK:       xorq %rbp, %[[REG2:[a-z0-9]+]]
; CHECK-NEXT:  movq %[[REG2]], [[#%d,SEH2_SLOT:]](%rbp)
; CHECK:       .seh_handlerdata
; CHECK:       .long [[#%d, SEH2_FP + SEH2_SLOT + 2]] # GS handler data (cookie offset | flags)
; CHECK-NEXT:  .text
; CHECK-NEXT:  .seh_endproc
define void @gs_seh_finally_only() uwtable sspstrong personality ptr @__C_specific_handler {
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

; 8. Table SEH both __except and __finally -> exact GSFlags = 0x3 (HasEHA | HasEHU).
; CHECK-LABEL: gs_seh_except_and_finally:
; CHECK:       .seh_proc gs_seh_except_and_finally
; CHECK-NEXT:  .seh_handler __GSHandlerCheck_SEH, @unwind, @except
; CHECK:       .seh_setframe %rbp, [[#SEH3_FP:]]
; CHECK:       xorq %rbp, %[[REG3:[a-z0-9]+]]
; CHECK-NEXT:  movq %[[REG3]], [[#%d,SEH3_SLOT:]](%rbp)
; CHECK:       .seh_handlerdata
; CHECK:       .long [[#%d, SEH3_FP + SEH3_SLOT + 3]] # GS handler data (cookie offset | flags)
; CHECK-NEXT:  .text
; CHECK-NEXT:  .seh_endproc
define void @gs_seh_except_and_finally() uwtable sspstrong personality ptr @__C_specific_handler {
entry:
  %buf = alloca [64 x i8], align 16
  call void @use(ptr %buf)
  invoke void @may_throw()
          to label %exit unwind label %cleanup

cleanup:
  %cl = cleanuppad within none []
  call void @dtor(ptr %buf) [ "funclet"(token %cl) ]
  cleanupret from %cl unwind label %catch.dispatch

catch.dispatch:
  %cs = catchswitch within none [label %catch.body] unwind to caller

catch.body:
  %cp = catchpad within %cs [ptr null]
  catchret from %cp to label %exit

exit:
  ret void
}
