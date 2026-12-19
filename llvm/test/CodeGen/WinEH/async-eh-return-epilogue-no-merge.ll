; RUN: llc -mtriple=x86_64-pc-windows-msvc -O2 -tail-merge-threshold=0 < %s | FileCheck %s

; WinException::buildWinEHStateChanges must NOT merge two
; consecutive async-EH state ranges of the same state S across an excluded
; return-block epilogue (which swallows the return epilogue back into state S).

declare i32 @__CxxFrameHandler3(...)
declare void @llvm.seh.try.begin()
declare void @dtor(ptr)
declare void @side(i32)

define i32 @test_ret_epilogue_merge(i1 %c, ptr %p) personality ptr @__CxxFrameHandler3 {
entry:
  %obj = alloca i32, align 4
  invoke void @llvm.seh.try.begin()
          to label %branch_bb unwind label %ehcleanup

branch_bb:
  br i1 %c, label %early_ret, label %cont

early_ret:
  %v1 = load i32, ptr %p, align 4
  call void @side(i32 %v1)
  ret i32 %v1

cont:
  %v2 = load i32, ptr %p, align 4
  %v3 = add i32 %v2, 7
  ret i32 %v3

ehcleanup:
  %cl = cleanuppad within none []
  call void @dtor(ptr %obj) [ "funclet"(token %cl) ]
  cleanupret from %cl unwind to caller
}

!llvm.module.flags = !{!0}
!0 = !{i32 2, !"eh-asynch", i32 1}

; $ip2state$ MUST transition back to -1 at the closing EH_LABEL before
; early_ret's epilogue, and then back to 0 at cont's opening EH_LABEL!
; CHECK-LABEL: $ip2state$test_ret_epilogue_merge:
; CHECK: .long .Ltmp0@IMGREL
; CHECK-NEXT: .long 0
; CHECK: .long .Ltmp3@IMGREL
; CHECK-NEXT: .long -1
; CHECK: .long .Ltmp4@IMGREL
; CHECK-NEXT: .long 0
; CHECK: .long .Ltmp5@IMGREL
; CHECK-NEXT: .long -1
