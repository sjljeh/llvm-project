; RUN: llc -mtriple=x86_64-pc-windows-msvc < %s | FileCheck %s --check-prefix=X64
; RUN: llc -mtriple=aarch64-pc-windows-msvc < %s | FileCheck %s --check-prefix=ARM64
; RUN: llc -mtriple=arm64ec-pc-windows-msvc < %s | FileCheck %s --check-prefix=ARM64EC
; RUN: llc -mtriple=thumbv7-pc-windows-msvc < %s | FileCheck %s --check-prefix=ARM32

declare i32 @__C_specific_handler_noexcept(...)
declare void @may_throw()
declare void @touch(ptr)
declare void @fin_body(i8, ptr)
declare ptr @llvm.localaddress()

; 1) noexcept SEH __try/__except without /GS -> __C_specific_handler_noexcept
define dso_local i32 @seh_noexcept_exc() "msvc-cxx-eh-noexcept" personality ptr @__C_specific_handler_noexcept {
entry:
  invoke void @may_throw()
          to label %ret unwind label %catch.dispatch
catch.dispatch:
  %cs = catchswitch within none [label %catch] unwind to caller
catch:
  %cp = catchpad within %cs [ptr null]
  catchret from %cp to label %ret
ret:
  ret i32 0
}

; 2) noexcept SEH __try/__finally with /GS (sspstrong) -> __GSHandlerCheck_SEH_noexcept
;    with UNW_FLAG_EHANDLER (bit 0 = 1) set in GSUnwindInfo even though the
;    scope table has only a __finally entry (so __C_specific_handler_noexcept
;    is still dispatched on C++ exceptions to call std::terminate).
define dso_local void @seh_noexcept_fin_gs() sspstrong "msvc-cxx-eh-noexcept" personality ptr @__C_specific_handler_noexcept {
entry:
  %buf = alloca [32 x i8], align 8
  call void @touch(ptr %buf)
  invoke void @may_throw()
          to label %cont unwind label %ehcleanup
cont:
  %fp = call ptr @llvm.localaddress()
  call void @fin_body(i8 0, ptr %fp)
  ret void
ehcleanup:
  %cp = cleanuppad within none []
  %fp2 = call ptr @llvm.localaddress()
  call void @fin_body(i8 1, ptr %fp2) [ "funclet"(token %cp) ]
  cleanupret from %cp unwind to caller
}

; X64-LABEL: seh_noexcept_exc:
; X64:       .seh_handler __C_specific_handler_noexcept, @unwind, @except
; X64-LABEL: seh_noexcept_fin_gs:
; X64:       .seh_handler __GSHandlerCheck_SEH_noexcept, @unwind, @except
; X64:       .seh_handlerdata
; X64:       .long (.Llsda_end1-.Llsda_begin1)/16 # Number of call sites
; X64:       .long 75 # GS handler data (cookie offset | flags)

; ARM64-LABEL: seh_noexcept_exc:
; ARM64:       .seh_handler __C_specific_handler_noexcept, @unwind, @except
; ARM64-LABEL: seh_noexcept_fin_gs:
; ARM64:       .seh_handler __GSHandlerCheck_SEH_noexcept, @unwind, @except

; ARM64EC-LABEL: "#seh_noexcept_exc":
; ARM64EC:       .seh_handler "#__C_specific_handler_noexcept", @unwind, @except
; ARM64EC-LABEL: "#seh_noexcept_fin_gs":
; ARM64EC:       .seh_handler "#__GSHandlerCheck_SEH_noexcept", @unwind, @except

; ARM32-LABEL: seh_noexcept_exc:
; ARM32:       .seh_handler __C_specific_handler_noexcept, %unwind, %except
; ARM32-LABEL: seh_noexcept_fin_gs:
; ARM32:       .seh_handler __GSHandlerCheck_SEH_noexcept, %unwind, %except
; ARM32:       .seh_handlerdata
; ARM32:       .long ($Mlsda_end1-$Mlsda_begin1)/16 @ Number of call sites
; ARM32:       .long 4294967284 @ GS handler data (cookie offset)
