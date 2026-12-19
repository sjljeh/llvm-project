; RUN: llc -mtriple=x86_64-pc-windows-msvc -mattr=+avx2 -x86-wineh-unwindv2-force-mode=2 -verify-machineinstrs < %s | FileCheck %s

; X86InsertVZeroUpper must insert `vzeroupper` before `.seh_startepilogue`,
; never between `.seh_endepilogue` and `ret` / `catchret`. Otherwise Windows
; x64 Unwind V2 fails with "Unexpected instruction in or after the epilog".

declare i32 @__CxxFrameHandler4(...)
declare void @may_throw()
declare <8 x i32> @get_vec()

; CHECK-LABEL: "?catch$2@?0?test_avx_catch@4HA":
; CHECK: vpaddd %ymm
; CHECK: vzeroupper
; CHECK-NEXT: .seh_startepilogue
; CHECK: .seh_endepilogue
; CHECK-NEXT: retq
define i32 @test_avx_catch(ptr %out) personality ptr @__CxxFrameHandler4 {
entry:
  %slot = alloca <8 x i32>, align 32
  %v = call <8 x i32> @get_vec()
  store <8 x i32> %v, ptr %slot, align 32
  invoke void @may_throw()
          to label %exit unwind label %catch.dispatch

catch.dispatch:
  %cs = catchswitch within none [label %catch] unwind to caller

catch:
  %cp = catchpad within %cs [ptr null, i32 64, ptr null]
  %lv = load <8 x i32>, ptr %slot, align 32
  %sum = add <8 x i32> %lv, %lv
  store <8 x i32> %sum, ptr %out, align 32
  catchret from %cp to label %after.catch

after.catch:
  %r = load i32, ptr %out, align 4
  ret i32 %r

exit:
  ret i32 0
}
