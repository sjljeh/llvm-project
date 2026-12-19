; RUN: llc -mtriple=x86_64-pc-windows-msvc -filetype=obj < %s | llvm-readobj --unwind - | FileCheck %s

; Verify X86WinEHUnwindV2 stamps Version: 2 on each frame (main function and
; every C++ EH / plain C SEH funclet) that has epilogs, while leaving
; epilog-less noreturn frames as Version: 1.

declare i32 @__CxxFrameHandler3(...)
declare i32 @__C_specific_handler(...)
declare void @may_throw()
declare void @dtor_call(ptr)
declare void @abort_fn() noreturn

; 1. C++ EH function with both cleanup (?dtor$) and catch (?catch$) funclets.
define i32 @cpp_dtor_and_catch() personality ptr @__CxxFrameHandler3 {
entry:
  %obj = alloca i32, align 4
  store i32 42, ptr %obj, align 4
  invoke void @may_throw()
      to label %ok unwind label %cleanup

ok:
  ret i32 0

cleanup:
  %cp = cleanuppad within none []
  call void @dtor_call(ptr %obj) [ "funclet"(token %cp) ]
  cleanupret from %cp unwind label %catch.dispatch

catch.dispatch:
  %cs = catchswitch within none [label %catch] unwind to caller

catch:
  %catchp = catchpad within %cs [ptr null, i32 64, ptr null]
  catchret from %catchp to label %caught

caught:
  ret i32 1
}

; 2. Plain C SEH function with __finally (?dtor$) funclet.
define i32 @c_seh_finally() personality ptr @__C_specific_handler {
entry:
  %x = alloca i32, align 4
  store i32 7, ptr %x, align 4
  invoke void @may_throw()
      to label %ok unwind label %finally

ok:
  call void @dtor_call(ptr %x)
  ret i32 1

finally:
  %cp = cleanuppad within none []
  call void @dtor_call(ptr %x) [ "funclet"(token %cp) ]
  cleanupret from %cp unwind to caller
}

; 3. Epilog-less noreturn main frame with a returning ?dtor$ funclet:
;    main must stay Version: 1, while ?dtor$ must emit Version: 2.
define void @noreturn_main_returning_dtor() personality ptr @__CxxFrameHandler3 {
entry:
  %obj = alloca i32, align 4
  store i32 1, ptr %obj, align 4
  invoke void @may_throw()
      to label %dead unwind label %cleanup

dead:
  call void @abort_fn()
  unreachable

cleanup:
  %cp = cleanuppad within none []
  call void @dtor_call(ptr %obj) [ "funclet"(token %cp) ]
  cleanupret from %cp unwind to caller
}

!llvm.module.flags = !{!0}
!0 = !{i32 2, !"winx64-eh-unwindv2", i32 1}

; CHECK-LABEL: StartAddress: cpp_dtor_and_catch (0x{{[0-9A-F]+}})
; CHECK:         Version: 2
; CHECK:         EPILOG
; CHECK-LABEL: StartAddress: ?dtor${{[0-9]+}}@?0?cpp_dtor_and_catch@4HA
; CHECK:         Version: 2
; CHECK:         EPILOG
; CHECK-LABEL: StartAddress: ?catch${{[0-9]+}}@?0?cpp_dtor_and_catch@4HA
; CHECK:         Version: 2
; CHECK:         EPILOG

; CHECK-LABEL: StartAddress: c_seh_finally (0x{{[0-9A-F]+}})
; CHECK:         Version: 2
; CHECK:         EPILOG
; CHECK-LABEL: StartAddress: ?dtor${{[0-9]+}}@?0?c_seh_finally@4HA
; CHECK:         Version: 2
; CHECK:         EPILOG

; CHECK-LABEL: StartAddress: noreturn_main_returning_dtor (0x{{[0-9A-F]+}})
; CHECK:         Version: 1
; CHECK-NOT:     EPILOG
; CHECK-LABEL: StartAddress: ?dtor${{[0-9]+}}@?0?noreturn_main_returning_dtor@4HA
; CHECK:         Version: 2
; CHECK:         EPILOG
