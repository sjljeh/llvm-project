; RUN: llc -mtriple=i686-pc-windows-msvc -O2 < %s | FileCheck %s

; Under 32-bit x86 _except_handler4 / _except_handler4_noexcept,
; TRYLEVEL_NONE is -2 (not -1). A top-level seh.localunwind invoke must store
; $-2 into the TryLevel slot, never $-1 (which indexes ScopeRecord[-1] OOB).

declare i32 @_except_handler4(...)
declare void @llvm.seh.localunwind()
declare i32 @__clang_seh_local_unwind_filter()

define dso_local void @test_eh4_lu(i1 %cond) personality ptr @_except_handler4 {
entry:
  br i1 %cond, label %do_lu, label %done

do_lu:
  invoke void @llvm.seh.localunwind()
          to label %unreach unwind label %cs

unreach:
  unreachable

cs:
  %c = catchswitch within none [label %cp] unwind to caller

cp:
  %pad = catchpad within %c [ptr @__clang_seh_local_unwind_filter]
  catchret from %pad to label %done

done:
  ret void
}

; CHECK-LABEL: _test_eh4_lu:
; CHECK: movl $-2, -16(%ebp)
; CHECK-NOT: movl $-1, -16(%ebp)
; CHECK: # -- End function
