; RUN: llc -mtriple=x86_64-pc-windows-msvc -verify-machineinstrs < %s | FileCheck %s
; RUN: llc -mtriple=x86_64-pc-windows-msvc -filetype=obj < %s | llvm-readobj --unwind - | FileCheck --check-prefix=OBJ %s

declare i32 @__CxxFrameHandler4(...)
declare i32 @__CxxFrameHandler3(...)
declare i32 @__C_specific_handler(...)
declare void @use(ptr)
declare void @may_throw()
declare void @dtor(ptr)

; 1. Over-aligned plain /GS function (align 64) -> 12-byte GSHandlerData with
;    GS_HAS_ALIGN (0x4), AlignedBaseOffset = 0, Alignment = 64.
; CHECK-LABEL: gs_align64_plain:
; CHECK:       .seh_proc gs_align64_plain
; CHECK-NEXT:  .seh_handler __GSHandlerCheck, @unwind, @except
; CHECK:       andq $-64, %rsp
; CHECK:       xorq %rbp, %[[REG0:[a-z0-9]+]]
; CHECK-NEXT:  movq %[[REG0]], [[#OFF:]](%rsp)
; CHECK:       .seh_handlerdata
; CHECK-NEXT:  .long [[#OFF + 4]] # GS handler data (cookie offset | flags)
; CHECK-NEXT:  .long 0 # GS aligned base offset
; CHECK-NEXT:  .long 64 # GS stack alignment
; CHECK-NEXT:  .text
; CHECK-NEXT:  .seh_endproc

; OBJ:      StartAddress: gs_align64_plain
; OBJ:      Handler: __GSHandlerCheck
; OBJ-NEXT: GSHandlerData {
; OBJ-NEXT:   GSCookieOffset: 0x{{[0-9A-F]+}}
; OBJ-NEXT:   Flags [ (0x4)
; OBJ-NEXT:     HasAlignment (0x4)
; OBJ-NEXT:   ]
; OBJ-NEXT:   BaseRegOffset: 0
; OBJ-NEXT:   Alignment: 0x40
; OBJ-NEXT: }
define void @gs_align64_plain() uwtable sspstrong {
entry:
  %buf = alloca [64 x i8], align 64
  call void @use(ptr %buf)
  ret void
}

; 2. Over-aligned (align 64) + FH4 try/catch -> __GSHandlerCheck_EH4 with
;    GS_HAS_ALIGN | HasEHA | HasEHU (0x7), AlignedBaseOffset = 0, Alignment = 64.
; CHECK-LABEL: gs_align64_fh4:
; CHECK:       .seh_proc gs_align64_fh4
; CHECK-NEXT:  .seh_handler __GSHandlerCheck_EH4, @unwind, @except
; CHECK:       andq $-64, %rsp
; CHECK:       .seh_handlerdata
; CHECK-NEXT:  .long $cppxdata$gs_align64_fh4@IMGREL
; CHECK-NEXT:  .long {{[0-9]+}} # GS handler data (cookie offset | flags)
; CHECK-NEXT:  .long 0 # GS aligned base offset
; CHECK-NEXT:  .long 64 # GS stack alignment
; CHECK-NEXT:  .text
; CHECK-NEXT:  .seh_endproc

; OBJ:      StartAddress: gs_align64_fh4
; OBJ:      Handler: __GSHandlerCheck_EH4
; OBJ:      GSHandlerData {
; OBJ-NEXT:   GSCookieOffset: 0x{{[0-9A-F]+}}
; OBJ-NEXT:   Flags [ (0x7)
; OBJ-NEXT:     HasAlignment (0x4)
; OBJ-NEXT:     HasEHA (0x1)
; OBJ-NEXT:     HasEHU (0x2)
; OBJ-NEXT:   ]
; OBJ-NEXT:   BaseRegOffset: 0
; OBJ-NEXT:   Alignment: 0x40
; OBJ-NEXT: }
define void @gs_align64_fh4() uwtable sspstrong personality ptr @__CxxFrameHandler4 {
entry:
  %buf = alloca [64 x i8], align 64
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

; 3. Over-aligned (align 32) + dynamic alloca + FH4 -> __GSHandlerCheck_EH4
;    with GS_HAS_ALIGN | HasEHA | HasEHU (0x7), BaseRegOffset = 0, Alignment = 32.
; CHECK-LABEL: gs_align32_vla_fh4:
; CHECK:       .seh_proc gs_align32_vla_fh4
; CHECK-NEXT:  .seh_handler __GSHandlerCheck_EH4, @unwind, @except
; CHECK:       andq $-32, %rsp
; CHECK:       .seh_handlerdata
; CHECK-NEXT:  .long $cppxdata$gs_align32_vla_fh4@IMGREL
; CHECK-NEXT:  .long {{[0-9]+}} # GS handler data (cookie offset | flags)
; CHECK-NEXT:  .long 0 # GS aligned base offset
; CHECK-NEXT:  .long 32 # GS stack alignment
; CHECK-NEXT:  .text
; CHECK-NEXT:  .seh_endproc

; OBJ:      StartAddress: gs_align32_vla_fh4
; OBJ:      Handler: __GSHandlerCheck_EH4
; OBJ:      GSHandlerData {
; OBJ-NEXT:   GSCookieOffset: 0x{{[0-9A-F]+}}
; OBJ-NEXT:   Flags [ (0x7)
; OBJ-NEXT:     HasAlignment (0x4)
; OBJ-NEXT:     HasEHA (0x1)
; OBJ-NEXT:     HasEHU (0x2)
; OBJ-NEXT:   ]
; OBJ-NEXT:   BaseRegOffset: 0
; OBJ-NEXT:   Alignment: 0x20
; OBJ-NEXT: }
define void @gs_align32_vla_fh4(i64 %n) uwtable sspstrong personality ptr @__CxxFrameHandler4 {
entry:
  %buf = alloca [32 x i8], align 32
  %vla = alloca i8, i64 %n, align 16
  call void @use(ptr %buf)
  call void @use(ptr %vla)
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

; 4. FH3 cleanup-only -> exact GSFlags = 0x2 (HasEHU only, no HasEHA).
; CHECK-LABEL: gs_fh3_cleanup_only:
; CHECK:       .seh_proc gs_fh3_cleanup_only
; CHECK-NEXT:  .seh_handler __GSHandlerCheck_EH, @unwind, @except
; CHECK:       .seh_handlerdata
; CHECK-NEXT:  .long $cppxdata$gs_fh3_cleanup_only@IMGREL
; CHECK-NEXT:  .long {{[0-9]+}} # GS handler data (cookie offset | flags)
; CHECK-NEXT:  .text
; CHECK-NEXT:  .seh_endproc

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

; 5. FH3 try/catch -> exact GSFlags = 0x3 (HasEHA | HasEHU).
; OBJ:      StartAddress: gs_fh3_try_catch
; OBJ:      Handler: __GSHandlerCheck_EH
; OBJ:      GSHandlerData {
; OBJ-NEXT:   GSCookieOffset: 0x{{[0-9A-F]+}}
; OBJ-NEXT:   Flags [ (0x3)
; OBJ-NEXT:     HasEHA (0x1)
; OBJ-NEXT:     HasEHU (0x2)
; OBJ-NEXT:   ]
; OBJ-NEXT: }
define void @gs_fh3_try_catch() uwtable sspstrong personality ptr @__CxxFrameHandler3 {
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
