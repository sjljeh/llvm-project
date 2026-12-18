; RUN: llc -mtriple=thumbv7a-pc-windows-msvc < %s | FileCheck %s
; RUN: llc -mtriple=thumbv7a-pc-windows-msvc -filetype=obj -o %t.obj %s
; RUN: llvm-readobj --unwind %t.obj | FileCheck %s --check-prefix=UNWIND

; ARM32 /GS functions must emit __GSHandlerCheck / __GSHandlerCheck_SEH /
; __GSHandlerCheck_SEH_noexcept / __GSHandlerCheck_EH in .xdata with a raw
; 4-byte-aligned SP_entry-relative GSUnwindInfo word (bit 0 = 0 because LLVM
; stores the unmixed __security_cookie, matching ARM32 CRT __GSHandlerCheckCommon).
; Catch funclets keep raw __CxxFrameHandler3, and realigned frames omit
; __GSHandlerCheck because ARM32 CRT has no GS_HAS_ALIGN encoding.

declare i32 @__C_specific_handler(...)
declare i32 @__C_specific_handler_noexcept(...)
declare i32 @__CxxFrameHandler3(...)
declare void @ext_use(ptr)
declare void @ext_throw()

define dso_local i32 @arm32_plain_gs() sspstrong {
entry:
  %buf = alloca [64 x i8], align 1
  call void @ext_use(ptr %buf)
  %v = load i8, ptr %buf, align 1
  %r = sext i8 %v to i32
  ret i32 %r
}

define dso_local i32 @arm32_seh_gs() sspstrong personality ptr @__C_specific_handler {
entry:
  %buf = alloca [64 x i8], align 1
  call void @ext_use(ptr %buf)
  invoke void @ext_throw()
          to label %done unwind label %dispatch
dispatch:
  %cs = catchswitch within none [label %handler] unwind to caller
handler:
  %cp = catchpad within %cs [ptr null]
  catchret from %cp to label %done
done:
  %v = load i8, ptr %buf, align 1
  %r = sext i8 %v to i32
  ret i32 %r
}

define dso_local i32 @arm32_cxx_gs() sspstrong personality ptr @__CxxFrameHandler3 {
entry:
  %buf = alloca [64 x i8], align 1
  call void @ext_use(ptr %buf)
  invoke void @ext_throw()
          to label %done unwind label %dispatch
dispatch:
  %cs = catchswitch within none [label %handler] unwind to caller
handler:
  %cp = catchpad within %cs [ptr null, i32 64, ptr null]
  catchret from %cp to label %done
done:
  %v = load i8, ptr %buf, align 1
  %r = sext i8 %v to i32
  ret i32 %r
}

define dso_local i32 @arm32_realigned_gs() sspstrong {
entry:
  %buf = alloca [64 x i8], align 64
  call void @ext_use(ptr %buf)
  %v = load i8, ptr %buf, align 64
  %r = sext i8 %v to i32
  ret i32 %r
}

; CHECK-LABEL: arm32_plain_gs:
; CHECK:       .seh_handler __GSHandlerCheck, %unwind, %except
; CHECK:       .seh_handlerdata
; CHECK-NEXT:  .long 4294967284 @ GS handler data (cookie offset)

; CHECK-LABEL: arm32_seh_gs:
; CHECK:       .seh_handler __GSHandlerCheck_SEH, %unwind, %except
; CHECK:       .seh_handlerdata
; CHECK:       .long 4294967284 @ GS handler data (cookie offset)

; CHECK-LABEL: arm32_cxx_gs:
; CHECK:       .seh_handler __GSHandlerCheck_EH, %unwind, %except
; CHECK:       .seh_handlerdata
; CHECK-NEXT:  .long $cppxdata$arm32_cxx_gs(imgrel)
; CHECK-NEXT:  .long 4294967276 @ GS handler data (cookie offset)
; CHECK:       "?catch${{.*}}@?0?arm32_cxx_gs@4HA":
; CHECK:       .seh_handler __CxxFrameHandler3, %unwind, %except

; CHECK-LABEL: arm32_realigned_gs:
; CHECK-NOT:   .seh_handler __GSHandlerCheck
; CHECK:       .seh_endproc

; UNWIND: Function: arm32_plain_gs
; UNWIND: ExceptionData: Yes
; UNWIND: Routine: __GSHandlerCheck
; UNWIND: Parameter: 0xFFFFFFF4
; UNWIND: Function: arm32_seh_gs
; UNWIND: Routine: __GSHandlerCheck_SEH
; UNWIND: Function: arm32_cxx_gs
; UNWIND: Routine: __GSHandlerCheck_EH
; UNWIND: Function: ?catch$
; UNWIND: Routine: __CxxFrameHandler3
; UNWIND: Function: arm32_realigned_gs
; UNWIND: ExceptionData: No
