; RUN: llc -mtriple=aarch64-pc-windows-msvc < %s | FileCheck %s --check-prefix=ARM64
; RUN: llc -mtriple=arm64ec-pc-windows-msvc < %s | FileCheck %s --check-prefix=ARM64EC
; RUN: llc -mtriple=aarch64-pc-windows-msvc -filetype=obj -o %t.a64.obj %s
; RUN: llvm-readobj --unwind %t.a64.obj | FileCheck %s --check-prefix=UNWIND
; RUN: llc -mtriple=arm64ec-pc-windows-msvc -filetype=obj -o %t.ec.obj %s
; RUN: llvm-readobj --unwind %t.ec.obj | FileCheck %s --check-prefix=UNWIND-EC

; Large WinEH catch objects (>= 4KB) on ARM64 and ARM64EC must be placed below
; CSRs so pacibsp + stp x29, x30 save LR BEFORE calling __chkstk /
; #__chkstk_arm64ec. Never emit a pre-CSR bl __chkstk that clobbers x30 with
; only .seh_nop unwind codes.

%struct.Big16K = type { [16384 x i8] }

declare i32 @__CxxFrameHandler3(...)
declare void @may_throw()
declare void @touch(ptr)

define dso_local i32 @eh_catch_16k() "sign-return-address"="all" personality ptr @__CxxFrameHandler3 {
entry:
  %e = alloca %struct.Big16K, align 1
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

define dso_local i32 @eh_realign_and_large_catch() "sign-return-address"="all" personality ptr @__CxxFrameHandler3 {
entry:
  %buf = alloca [128 x i8], align 64
  %e = alloca %struct.Big16K, align 1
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

; ARM64-LABEL: eh_catch_16k:
; ARM64:       {{pacibsp|hint #27}}
; ARM64-NEXT:  .seh_pac_sign_lr
; ARM64-NEXT:  stp x29, x30, [sp, #-16]!
; ARM64-NEXT:  .seh_save_fplr_x 16
; ARM64-NEXT:  mov x29, sp
; ARM64-NEXT:  .seh_set_fp
; ARM64:       bl __chkstk
; ARM64-NEXT:  .seh_nop
; ARM64-NEXT:  sub sp, sp, x15, lsl #4
; ARM64-NEXT:  .seh_nop
; ARM64-NEXT:  .seh_endprologue
; ARM64:       $cppxdata$eh_catch_16k:
; ARM64:       .word -16416 // UnwindHelp
; ARM64:       .word -16400 // CatchObjOffset

; ARM64-LABEL: eh_realign_and_large_catch:
; ARM64:       {{pacibsp|hint #27}}
; ARM64-NEXT:  .seh_pac_sign_lr
; ARM64-NEXT:  str x19, [sp, #-32]!
; ARM64-NEXT:  .seh_save_reg_x x19, 32
; ARM64-NEXT:  stp x29, x30, [sp, #8]
; ARM64-NEXT:  .seh_save_fplr 8
; ARM64-NEXT:  add x29, sp, #8
; ARM64-NEXT:  .seh_add_fp 8
; ARM64:       bl __chkstk
; ARM64-NEXT:  .seh_nop
; ARM64-NEXT:  sub sp, sp, x15, lsl #4
; ARM64-NEXT:  .seh_nop
; ARM64-NEXT:  .seh_endprologue
; ARM64:       and sp, x15, #0xffffffffffffffc0
; ARM64:       $cppxdata$eh_realign_and_large_catch:
; ARM64:       .word -16432 // UnwindHelp
; ARM64:       .word -16416 // CatchObjOffset

; ARM64EC-LABEL: "#eh_catch_16k":
; ARM64EC:       {{pacibsp|hint #27}}
; ARM64EC-NEXT:  .seh_pac_sign_lr
; ARM64EC-NEXT:  stp x29, x30, [sp, #-16]!
; ARM64EC-NEXT:  .seh_save_fplr_x 16
; ARM64EC-NEXT:  mov x29, sp
; ARM64EC-NEXT:  .seh_set_fp
; ARM64EC:       bl "#__chkstk_arm64ec"
; ARM64EC-NEXT:  .seh_nop
; ARM64EC-NEXT:  sub sp, sp, x15, lsl #4
; ARM64EC-NEXT:  .seh_nop
; ARM64EC-NEXT:  .seh_endprologue

; UNWIND: Function: eh_catch_16k
; UNWIND: 0xe1 ; mov fp, sp
; UNWIND: 0x81 ; stp x29, x30, [sp, #-16]!
; UNWIND: 0xfc ; pacibsp
; UNWIND: Routine: __CxxFrameHandler3

; UNWIND-EC: Function: #eh_catch_16k
; UNWIND-EC: 0xe1 ; mov fp, sp
; UNWIND-EC: 0x81 ; stp x29, x30, [sp, #-16]!
; UNWIND-EC: 0xfc ; pacibsp
; UNWIND-EC: Routine: #__CxxFrameHandler3
