; RUN: opt -passes=lower-trapping-eh -mtriple=x86_64-pc-windows-msvc < %s | llc -mtriple=x86_64-pc-windows-msvc -O2 -stop-after=finalize-isel | FileCheck %s --check-prefix=MIR
; RUN: opt -passes=lower-trapping-eh -mtriple=x86_64-pc-windows-msvc < %s | llc -mtriple=x86_64-pc-windows-msvc -O2 | FileCheck %s --check-prefix=ASM

; Under asynchronous EH, SelectionDAGISel must NOT stamp
; NoFPExcept on unconstrained FP instructions. Otherwise MI::mayRaiseFPException()
; returns false, causing AsmPrinter to omit the mandatory range-opening `nop`
; before a register-register `divsd` at an /EHa try-range start (and causing
; MachineCSE/ScheduleDAGInstrs to hoist/reorder trapping FP ops).

declare i32 @__CxxFrameHandler3(...)
declare void @llvm.seh.try.begin()
declare void @llvm.seh.try.end()
declare void @may_throw()
declare void @dtor(ptr)

define void @test_fp_range_opening_nop(double %a, double %b, ptr %out) personality ptr @__CxxFrameHandler3 {
entry:
  %obj = alloca i32, align 4
  invoke void @llvm.seh.try.begin()
          to label %try_body unwind label %catch.dispatch

try_body:
  %q = fdiv double %a, %b
  store double %q, ptr %out, align 8
  invoke void @llvm.seh.try.end()
          to label %done unwind label %catch.dispatch

catch.dispatch:
  %cs = catchswitch within none [label %catch] unwind label %ehcleanup

catch:
  %cp = catchpad within %cs [ptr null, i32 64, ptr null]
  catchret from %cp to label %done

ehcleanup:
  %cl = cleanuppad within none []
  call void @dtor(ptr %obj) [ "funclet"(token %cl) ]
  cleanupret from %cl unwind to caller

done:
  ret void
}

!llvm.module.flags = !{!0}
!0 = !{i32 2, !"eh-asynch", i32 1}

; MIR-LABEL: name: test_fp_range_opening_nop
; MIR-NOT: no-fpexcept {{.*}}DIVSD
; MIR: DIVSDrr

; After the opening EH_LABEL for %try_body, AsmPrinter MUST emit a `nop` before
; `divsd` because `divsd` can raise an FP exception!
; ASM-LABEL: test_fp_range_opening_nop:
; ASM: .Ltmp{{[0-9]+}}:
; ASM-NEXT: nop
; ASM-NEXT: divsd
