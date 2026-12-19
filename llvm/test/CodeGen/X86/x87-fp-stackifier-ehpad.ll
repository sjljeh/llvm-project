; RUN: llc -mtriple=i686-pc-windows-msvc -mattr=-sse,-sse2 -verify-machineinstrs < %s | FileCheck %s

; When a block inside an x86-32 SEH __try exits normally with a live x87 FP
; register (e.g. return value in st(0)) and also has an EH edge to a catchpad
; landing pad with no FP live-ins, X86FloatingPointStackifier must NOT bundle
; the EH pad into the live-out edge bundle. Otherwise it inserts `fstp st(0)`
; at the entry of the EH pad (re-raising pending unmasked x87 exceptions before
; _clearfp() can run, or underflowing the x87 stack) and a bogus `fldz`/`fstp`
; pair on sibling predecessors.

declare i32 @_except_handler3(...)
declare void @llvm.seh.try.begin()
declare void @llvm.seh.try.end()
declare i32 @filter(ptr, ptr)
declare void @_clearfp()

; CHECK-LABEL: _fp_div_seh:
; CHECK-NOT: fldz
; CHECK: fdivl
; CHECK: fstl
; The __except handler (entered before calling __clearfp) must NOT pop st(0).
; CHECK: LBB0_2:
; CHECK-NOT: fstp
; CHECK: calll __clearfp
; CHECK: flds
define double @fp_div_seh(double %a, double %b) personality ptr @_except_handler3 {
entry:
  %res = alloca double, align 8
  %a.slot = alloca double, align 8
  %b.slot = alloca double, align 8
  store double %a, ptr %a.slot, align 8
  store double %b, ptr %b.slot, align 8
  store double -1.0, ptr %res, align 8
  invoke void @llvm.seh.try.begin()
          to label %try.body unwind label %catch.dispatch

try.body:
  %va = load volatile double, ptr %a.slot, align 8
  %vb = load volatile double, ptr %b.slot, align 8
  %div = fdiv double %va, %vb
  store volatile double %div, ptr %res, align 8
  invoke void @llvm.seh.try.end()
          to label %exit unwind label %catch.dispatch

catch.dispatch:
  %cs = catchswitch within none [label %catch] unwind to caller

catch:
  %cp = catchpad within %cs [ptr @filter]
  catchret from %cp to label %catch.body

catch.body:
  call void @_clearfp()
  br label %exit

exit:
  %ret = phi double [ %div, %try.body ], [ 777.0, %catch.body ]
  ret double %ret
}
