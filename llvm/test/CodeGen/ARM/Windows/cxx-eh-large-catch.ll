; RUN: llc -mtriple=thumbv7-pc-windows-msvc < %s | FileCheck %s
; RUN: llc -mtriple=thumbv7-pc-windows-msvc -filetype=obj -o %t.obj %s
; RUN: llvm-readobj --unwind %t.obj | FileCheck %s --check-prefix=UNWIND

; Large Windows ARM32 C++ EH catch objects (e.g., 512KB) must be placed below
; CSRs so CSRs (including LR) are saved first and a single `bl __chkstk` probes
; the frame, rather than emitting an unbounded pre-CSR inline probe loop that
; overflows the ARMNT .xdata unwind code limit.

%struct.Big512K = type { [524288 x i8] }

declare i32 @__CxxFrameHandler3(...)
declare void @may_throw()
declare void @touch(ptr)

define dso_local i32 @eh_catch_512k() personality ptr @__CxxFrameHandler3 {
entry:
  %e = alloca %struct.Big512K, align 1
  invoke void @may_throw()
          to label %ret unwind label %catch.dispatch
catch.dispatch:
  %cs = catchswitch within none [label %catch] unwind to caller
catch:
  %cp = catchpad within %cs [ptr null, i32 0, ptr %e]
  %v = load i8, ptr %e, align 1
  %ext = sext i8 %v to i32
  catchret from %cp to label %ret.catch
ret:
  ret i32 0
ret.catch:
  ret i32 %ext
}

define dso_local i32 @eh_realign_and_large_catch() personality ptr @__CxxFrameHandler3 {
entry:
  %buf = alloca [128 x i8], align 64
  %e = alloca %struct.Big512K, align 1
  call void @touch(ptr %buf)
  invoke void @may_throw()
          to label %ret unwind label %catch.dispatch
catch.dispatch:
  %cs = catchswitch within none [label %catch] unwind to caller
catch:
  %cp = catchpad within %cs [ptr null, i32 0, ptr %e]
  %v1 = load i8, ptr %e, align 1
  %v2 = load i8, ptr %buf, align 64
  %s1 = sext i8 %v1 to i32
  %s2 = sext i8 %v2 to i32
  %sum = add i32 %s1, %s2
  catchret from %cp to label %ret.catch
ret:
  ret i32 0
ret.catch:
  ret i32 %sum
}

; CHECK-LABEL: eh_catch_512k:
; CHECK:       push {r4, r5, r6, lr}
; CHECK-NEXT:  .seh_save_regs {r4-r6, lr}
; CHECK:       bl __chkstk
; CHECK:       sub.w sp, sp, r4
; CHECK:       .seh_stackalloc_w 524304
; CHECK:       .seh_endprologue
; CHECK:       $cppxdata$eh_catch_512k:
; CHECK:       .long -524312 @ UnwindHelp
; CHECK:       .long -524304 @ CatchObjOffset

; CHECK-LABEL: eh_realign_and_large_catch:
; CHECK:       push {r4, r5, r6, r7}
; CHECK-NEXT:  .seh_save_regs {r4-r7}
; CHECK-NEXT:  push.w {r11, lr}
; CHECK-NEXT:  .seh_save_regs_w {r11, lr}
; CHECK-NEXT:  mov r11, sp
; CHECK-NEXT:  .seh_save_sp r11
; CHECK:       bl __chkstk
; CHECK-NEXT:  .seh_nop_w
; CHECK-NEXT:  sub.w sp, sp, r4
; CHECK-NEXT:  .seh_nop_w
; CHECK-NEXT:  .seh_endprologue
; CHECK:       bfc r4, #0, #6
; CHECK:       $cppxdata$eh_realign_and_large_catch:
; CHECK:       .long -524320 @ UnwindHelp
; CHECK:       .long -524312 @ CatchObjOffset

; UNWIND: Function: eh_catch_512k
; UNWIND: ByteCodeLength: 16
; UNWIND: Routine: __CxxFrameHandler3
; UNWIND: Function: eh_realign_and_large_catch
; UNWIND: ByteCodeLength: 12
; UNWIND: Routine: __CxxFrameHandler3
