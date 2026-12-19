; RUN: split-file %s %t
; RUN: llc -mtriple=x86_64-pc-windows-msvc < %t/v3.ll | FileCheck %s --check-prefix=V3ASM
; RUN: llc -mtriple=x86_64-pc-windows-msvc -x86-wineh-unwindv2-unwind-codes-threshold=6 -enable-tail-merge=false -filetype=obj < %t/v2.ll | llvm-readobj --unwind - | FileCheck %s --check-prefix=V2OBJ

;--- v3.ll
declare void @use_ptr(ptr)
declare void @may_throw()
declare i32 @__C_specific_handler(...)

; Under Unwind V3, /GS functions (ssp) must use FrameOffset == 0 because
; CRT __GSHandlerCheckCommon reads FrameOffset directly from the leaf
; UNWIND_INFO without walking UNW_FLAG_CHAININFO (where chained V3 fragments
; have NumberOfPrologOps == 0).
define void @gs_fp_v3(i32 %n) ssp personality ptr @__C_specific_handler {
entry:
  %buf = alloca [256 x i8], align 16
  call void @use_ptr(ptr %buf)
  %dyn = alloca i8, i32 %n, align 16
  call void @use_ptr(ptr %dyn)
  invoke void @may_throw()
      to label %done unwind label %catch.dispatch

catch.dispatch:
  %cs = catchswitch within none [label %catch] unwind to caller

catch:
  %cp = catchpad within %cs [ptr null]
  catchret from %cp to label %done

done:
  ret void
}

; Without /GS (no ssp), Unwind V3 keeps its normal non-zero FrameOffset.
define void @nogs_fp_v3(i32 %n) personality ptr @__C_specific_handler {
entry:
  %buf = alloca [256 x i8], align 16
  call void @use_ptr(ptr %buf)
  %dyn = alloca i8, i32 %n, align 16
  call void @use_ptr(ptr %dyn)
  invoke void @may_throw()
      to label %done unwind label %catch.dispatch

catch.dispatch:
  %cs = catchswitch within none [label %catch] unwind to caller

catch:
  %cp = catchpad within %cs [ptr null]
  catchret from %cp to label %done

done:
  ret void
}

!llvm.module.flags = !{!0}
!0 = !{i32 1, !"winx64-eh-unwind", i32 3}

;--- v2.ll
declare void @use_ptr(ptr)
declare void @may_throw()
declare i32 @__C_specific_handler(...)

define void @gs_fp_v2_split(i32 %n) ssp personality ptr @__C_specific_handler {
entry:
  %buf = alloca [256 x i8], align 16
  call void @use_ptr(ptr %buf)
  %dyn = alloca i8, i32 %n, align 16
  call void @use_ptr(ptr %dyn)
  %cmp = icmp eq i32 %n, 0
  br i1 %cmp, label %early, label %body

early:
  ret void

body:
  invoke void @may_throw()
      to label %done unwind label %catch.dispatch

catch.dispatch:
  %cs = catchswitch within none [label %catch] unwind to caller

catch:
  %cp = catchpad within %cs [ptr null]
  catchret from %cp to label %done

done:
  ret void
}

!llvm.module.flags = !{!0}
!0 = !{i32 2, !"winx64-eh-unwindv2", i32 1}

; V3ASM:       .seh_unwindversion 3
; V3ASM-LABEL: gs_fp_v3:
; V3ASM:       .seh_setframe %rbp, 0
; V3ASM-LABEL: nogs_fp_v3:
; V3ASM:       .seh_setframe %rbp, 128

; Under V2 chained splits, Fragment 0 retains non-zero FrameOffset and
; Fragment 1 propagates both FrameRegister: RBP and the matching FrameOffset.
; V2OBJ-LABEL: StartAddress: gs_fp_v2_split (0x0)
; V2OBJ:         Version: 2
; V2OBJ:         FrameRegister: RBP (0x5)
; V2OBJ-NEXT:    FrameOffset: 0x8
; V2OBJ:       StartAddress: gs_fp_v2_split +0x{{[0-9A-F]+}}
; V2OBJ:         Version: 2
; V2OBJ:         ChainInfo (0x4)
; V2OBJ:         FrameRegister: RBP (0x5)
; V2OBJ-NEXT:    FrameOffset: 0x8
