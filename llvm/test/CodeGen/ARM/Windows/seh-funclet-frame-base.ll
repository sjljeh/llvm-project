; RUN: llc -mtriple=thumbv7-pc-windows-msvc -O2 < %s | FileCheck %s

declare i32 @__C_specific_handler(...)
declare i32 @__CxxFrameHandler3(...)
declare void @may_throw()
declare void @touch(ptr)
declare void @sink(i32)

; On Windows ARM32, __C_ExecuteTerminationHandler overwrites r11 with its own
; frame pointer, restores r4-r10 (including LLVM's base pointer r6), and passes
; the parent's EstablisherFrame (entry SP) in r1.

; 1. Non-realigned function with dynamic alloca: both locals and fixed incoming
;    stack arguments must be addressed via r6 (never r11) in the cleanup funclet.
; CHECK-LABEL: "?dtor${{[0-9]+}}@?0?seh_alloca_fixed_and_local@4HA":
; CHECK:       .seh_endprologue
; CHECK-NOT:   [r11
; CHECK:       ldr {{.*}}, [r6
; CHECK-NOT:   [r11
; CHECK:       bl sink
; CHECK:       .seh_startepilogue
define void @seh_alloca_fixed_and_local(i32 %a, i32 %b, i32 %c, i32 %d, i32 %fifth) personality ptr @__C_specific_handler {
entry:
  %local = alloca i32, align 4
  store volatile i32 %a, ptr %local, align 4
  %dyn = alloca i8, i32 %b, align 8
  call void @touch(ptr %dyn)
  invoke void @may_throw()
          to label %done unwind label %cleanup

cleanup:
  %cp = cleanuppad within none []
  %lv = load volatile i32, ptr %local, align 4
  %sum = add i32 %lv, %fifth
  call void @sink(i32 %sum) [ "funclet"(token %cp) ]
  cleanupret from %cp unwind to caller

done:
  ret void
}

; 2. Dynamically realigned SEH function: fixed stack arguments use r11 while
;    locals use r6, so the SEH funclet reconstructs parent r11 from r1 right
;    after .seh_endprologue.
; CHECK-LABEL: "?dtor${{[0-9]+}}@?0?seh_realign_fixed_arg@4HA":
; CHECK:       .seh_endprologue
; CHECK-NEXT:  sub.w r11, r1, #{{[0-9]+}}
; CHECK:       bl sink
; CHECK:       .seh_startepilogue
define void @seh_realign_fixed_arg(i32 %a, i32 %b, i32 %c, i32 %d, i32 %fifth) personality ptr @__C_specific_handler {
entry:
  %aligned = alloca [64 x i8], align 64
  call void @touch(ptr %aligned)
  invoke void @may_throw()
          to label %done unwind label %cleanup

cleanup:
  %cp = cleanuppad within none []
  %b0 = load volatile i8, ptr %aligned, align 64
  %ext = sext i8 %b0 to i32
  %sum = add i32 %ext, %fifth
  call void @sink(i32 %sum) [ "funclet"(token %cp) ]
  cleanupret from %cp unwind to caller

done:
  ret void
}

; 3. Dynamically realigned C++ EH (__CxxFrameHandler3) function:
;    _CallSettingFrame already restores parent r11 (and does not pass
;    EstablisherFrame in r1), so the catch funclet must NOT rewrite r11 from r1.
; CHECK-LABEL: "?catch${{[0-9]+}}@?0?cxx_realign_no_r1_rewrite@4HA":
; CHECK:       .seh_endprologue
; CHECK-NOT:   sub.w r11, r1
; CHECK:       bl sink
; CHECK:       .seh_startepilogue
define void @cxx_realign_no_r1_rewrite(i32 %a, i32 %b, i32 %c, i32 %d, i32 %fifth) personality ptr @__CxxFrameHandler3 {
entry:
  %aligned = alloca [64 x i8], align 64
  call void @touch(ptr %aligned)
  invoke void @may_throw()
          to label %done unwind label %catch.dispatch

catch.dispatch:
  %cs = catchswitch within none [label %catch] unwind to caller

catch:
  %cp = catchpad within %cs [ptr null, i32 64, ptr null]
  %b0 = load volatile i8, ptr %aligned, align 64
  %ext = sext i8 %b0 to i32
  %sum = add i32 %ext, %fifth
  call void @sink(i32 %sum) [ "funclet"(token %cp) ]
  catchret from %cp to label %done

done:
  ret void
}
