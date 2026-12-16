; RUN: llc -mtriple=aarch64-pc-windows-msvc -verify-machineinstrs < %s | FileCheck --check-prefixes=CHECK,ARM64 %s
; RUN: llc -mtriple=arm64ec-pc-windows-msvc -verify-machineinstrs < %s | FileCheck --check-prefixes=CHECK,ARM64EC %s
; RUN: llc -mtriple=aarch64-pc-windows-msvc -filetype=obj < %s -o %t.arm64.o
; RUN: llc -mtriple=arm64ec-pc-windows-msvc -filetype=obj < %s -o %t.arm64ec.o

declare i32 @__CxxFrameHandler3(...)
declare i32 @__C_specific_handler(...)
declare void @use(ptr)
declare void @may_throw()
declare void @dtor(ptr)

; 1. Small /GS function (cookie at [sp, #8], CFA offset -24 = 0xFFFFFFE8 = 4294967272):
;    Cookie mixing folds to single `sub x8, sp, x8` and emits __GSHandlerCheck.
; ARM64-LABEL:   gs_small:
; ARM64:         .seh_proc gs_small
; ARM64-NEXT:    .seh_handler __GSHandlerCheck, @unwind, @except
; ARM64EC-LABEL: "#gs_small":
; ARM64EC:       .seh_proc "#gs_small"
; ARM64EC-NEXT:  .seh_handler "#__GSHandlerCheck", @unwind, @except
; CHECK:         adrp x8, __security_cookie
; CHECK:         ldr x8, [x8, :lo12:__security_cookie]
; CHECK-NEXT:    sub x8, sp, x8
; CHECK-NEXT:    str x8, [sp, #8]
; CHECK:         .seh_handlerdata
; CHECK-NEXT:    .word 4294967272 // GS handler data (cookie offset | flags)
; CHECK-NEXT:    .text
; CHECK-NEXT:    .seh_endproc
define void @gs_small() uwtable sspreq {
entry:
  %x = alloca i32, align 4
  call void @use(ptr %x)
  ret void
}

; 2. C++ FH3 try/catch -> __GSHandlerCheck_EH (or #__GSHandlerCheck_EH on ARM64EC)
;    with GSFlags = 0x3 (HasEHA | HasEHU), and plain __CxxFrameHandler3 on catch funclet.
; ARM64-LABEL:   gs_fh3_try_catch:
; ARM64:         .seh_proc gs_fh3_try_catch
; ARM64-NEXT:    .seh_handler __GSHandlerCheck_EH, @unwind, @except
; ARM64EC-LABEL: "#gs_fh3_try_catch":
; ARM64EC:       .seh_proc "#gs_fh3_try_catch"
; ARM64EC-NEXT:  .seh_handler "#__GSHandlerCheck_EH", @unwind, @except
; CHECK:         .seh_handlerdata
; CHECK-NEXT:    .word {{"?}}$cppxdata${{.*}}gs_fh3_try_catch{{"?}}@IMGREL
; CHECK-NEXT:    .word {{[0-9]+}} // GS handler data (cookie offset | flags)
; CHECK-NEXT:    .text
; CHECK-NEXT:    .seh_endproc
; CHECK-LABEL:   "?catch${{[0-9]+}}@?0?{{.*}}gs_fh3_try_catch@4HA":
; CHECK-NOT:     __GSHandlerCheck
; CHECK:         .seh_endproc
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

; 3. C++ FH3 cleanup-only -> __GSHandlerCheck_EH with GSFlags = 0x2 (HasEHU only).
; ARM64-LABEL:   gs_fh3_cleanup:
; ARM64:         .seh_proc gs_fh3_cleanup
; ARM64-NEXT:    .seh_handler __GSHandlerCheck_EH, @unwind, @except
; ARM64EC-LABEL: "#gs_fh3_cleanup":
; ARM64EC:       .seh_proc "#gs_fh3_cleanup"
; ARM64EC-NEXT:  .seh_handler "#__GSHandlerCheck_EH", @unwind, @except
; CHECK:         .seh_handlerdata
; CHECK-NEXT:    .word {{"?}}$cppxdata${{.*}}gs_fh3_cleanup{{"?}}@IMGREL
; CHECK-NEXT:    .word {{[0-9]+}} // GS handler data (cookie offset | flags)
; CHECK-NEXT:    .text
; CHECK-NEXT:    .seh_endproc
define void @gs_fh3_cleanup() uwtable sspstrong personality ptr @__CxxFrameHandler3 {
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

; 4. Table SEH __except -> __GSHandlerCheck_SEH (or #__GSHandlerCheck_SEH on ARM64EC).
; ARM64-LABEL:   gs_seh_except:
; ARM64:         .seh_proc gs_seh_except
; ARM64-NEXT:    .seh_handler __GSHandlerCheck_SEH, @unwind, @except
; ARM64EC-LABEL: "#gs_seh_except":
; ARM64EC:       .seh_proc "#gs_seh_except"
; ARM64EC-NEXT:  .seh_handler "#__GSHandlerCheck_SEH", @unwind, @except
; CHECK:         .seh_handlerdata
; CHECK:         .word {{[0-9]+}} // GS handler data (cookie offset | flags)
; CHECK-NEXT:    .text
; CHECK-NEXT:    .seh_endproc
define void @gs_seh_except() uwtable sspstrong personality ptr @__C_specific_handler {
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

; 5. Table SEH __finally -> __GSHandlerCheck_SEH.
; ARM64-LABEL:   gs_seh_finally:
; ARM64:         .seh_proc gs_seh_finally
; ARM64-NEXT:    .seh_handler __GSHandlerCheck_SEH, @unwind, @except
; ARM64EC-LABEL: "#gs_seh_finally":
; ARM64EC:       .seh_proc "#gs_seh_finally"
; ARM64EC-NEXT:  .seh_handler "#__GSHandlerCheck_SEH", @unwind, @except
; CHECK:         .seh_handlerdata
; CHECK:         .word {{[0-9]+}} // GS handler data (cookie offset | flags)
; CHECK-NEXT:    .text
; CHECK-NEXT:    .seh_endproc
define void @gs_seh_finally() uwtable sspstrong personality ptr @__C_specific_handler {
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

; 6. Variable-sized alloca -> FP-relative cookie slot with (x29 - Cookie) - (off + 8)
;    and __GSHandlerCheck with fixed negative CFA offset.
; ARM64-LABEL:   gs_alloca:
; ARM64:         .seh_proc gs_alloca
; ARM64-NEXT:    .seh_handler __GSHandlerCheck, @unwind, @except
; ARM64EC-LABEL: "#gs_alloca":
; ARM64EC:       .seh_proc "#gs_alloca"
; ARM64EC-NEXT:  .seh_handler "#__GSHandlerCheck", @unwind, @except
; CHECK:         sub x{{[0-9]+}}, x29, x{{[0-9]+}}
; CHECK-NEXT:    sub x{{[0-9]+}}, x{{[0-9]+}}, #{{[0-9]+}}
; CHECK:         .seh_handlerdata
; CHECK-NEXT:    .word {{[0-9]+}} // GS handler data (cookie offset | flags)
; CHECK-NEXT:    .text
; CHECK-NEXT:    .seh_endproc
define void @gs_alloca(i64 %n) uwtable sspstrong {
entry:
  %vla = alloca i8, i64 %n, align 16
  call void @use(ptr %vla)
  ret void
}

; 7. Over-aligned frame (align 32) on ARM64 -> skips __GSHandlerCheck (ARM64's
;    __GSHandlerCheckCommon has no GS_HAS_ALIGN support), keeps epilogue check.
; ARM64-LABEL:   gs_realign:
; ARM64:         .seh_proc gs_realign
; ARM64EC-LABEL: "#gs_realign":
; ARM64EC:       .seh_proc "#gs_realign"
; CHECK-NOT:     __GSHandlerCheck
; CHECK:         __security_check_cookie
; CHECK:         .seh_endproc
define void @gs_realign() uwtable sspstrong {
entry:
  %buf = alloca [64 x i8], align 32
  call void @use(ptr %buf)
  ret void
}
