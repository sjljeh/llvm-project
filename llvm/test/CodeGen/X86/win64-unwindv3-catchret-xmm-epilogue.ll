; RUN: llc -mtriple=x86_64-pc-windows-msvc -O2 < %s | FileCheck %s
; RUN: llc -mtriple=x86_64-pc-windows-msvc -O2 -filetype=obj < %s | llvm-readobj --unwind - | FileCheck %s --check-prefix=UNWIND

; Under X86-64 Unwind V3, X86FrameLowering::emitEpilogue must scan
; past emitCatchRetReturnValue (lea/xor) and DBG_VALUE instructions when
; locating FrameDestroy XMM6-XMM15 reloads so .seh_startepilogue precedes the
; XMM reloads and .seh_savexmm is emitted inside the epilogue.

declare i32 @__CxxFrameHandler3(...)
declare void @do_throw()
declare double @ext_dbl(double)

define double @test_v3_xmm_catch(double %a, double %b) personality ptr @__CxxFrameHandler3 {
entry:
  %s = fadd double %a, %b
  %t = invoke double @ext_dbl(double %a)
          to label %cont unwind label %cs

cont:
  %r1 = fadd double %s, %t
  invoke void @do_throw()
          to label %done unwind label %cs

cs:
  %cw = catchswitch within none [label %catch] unwind to caller

catch:
  %pad = catchpad within %cw [ptr null, i32 64, ptr null]
  %c = call double @ext_dbl(double %b) [ "funclet"(token %pad) ]
  %c2 = call double @ext_dbl(double %c) [ "funclet"(token %pad) ]
  %c3 = fadd double %c, %c2
  %r2 = fadd double %s, %c3
  catchret from %pad to label %ret_catch

ret_catch:
  ret double %r2

done:
  ret double %r1
}

!llvm.module.flags = !{!0}
!0 = !{i32 1, !"winx64-eh-unwind", i32 3}

; CHECK-LABEL: "?catch${{[0-9]+}}@?0?test_v3_xmm_catch@4HA":
; CHECK: .seh_savexmm %xmm6,
; CHECK: .seh_endprologue
; CHECK: leaq {{.*}}(%rip), %rax
; CHECK-NEXT: .seh_startepilogue
; CHECK-NEXT: .seh_savexmm %xmm6,
; CHECK-NEXT: movap{{[sd]}} {{.*}}(%rsp), %xmm6
; CHECK: .seh_endepilogue

; UNWIND: StartAddress: ?catch$
; UNWIND: Epilog [0] {
; UNWIND: SAVE_XMM128 Reg=XMM6
