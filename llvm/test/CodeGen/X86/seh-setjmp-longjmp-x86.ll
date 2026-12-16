; RUN: llc -mtriple=i686-pc-windows-msvc -O2 < %s | FileCheck %s

; Verify x86-32 SEH _setjmp3 rewriting emits a stdcall wrapper that adjusts
; jmp_buf->Ebp to jmp_buf->Registration + 16 before calling VCRuntime's
; __seh_longjmp_unwind@4 / __seh_longjmp_unwind4@4 and restores jmp_buf->Ebp
; afterward.

@jb = external global [16 x i32]

declare i32 @_except_handler3(...)
declare i32 @_except_handler4(...)
declare i32 @_setjmp3(ptr, i32, ...) #0
declare void @cleanup()

; CHECK-LABEL: _test_eh3:
; CHECK:       pushl $___llvm_seh_longjmp_unwind@4
; CHECK:       calll __setjmp3
; CHECK-LABEL: _test_eh4:
; CHECK:       pushl $___llvm_seh_longjmp_unwind4@4
; CHECK:       calll __setjmp3
; CHECK-LABEL: ___llvm_seh_longjmp_unwind@4:
; CHECK:       movl 24(%{{.*}}), %[[REG:.*]]
; CHECK:       addl $16, %[[REG]]
; CHECK:       calll __seh_longjmp_unwind@4
; CHECK:       retl $4
; CHECK-LABEL: ___llvm_seh_longjmp_unwind4@4:
; CHECK:       movl 24(%{{.*}}), %[[REG4:.*]]
; CHECK:       addl $16, %[[REG4]]
; CHECK:       calll __seh_longjmp_unwind4@4
; CHECK:       retl $4

define i32 @test_eh3() personality ptr @_except_handler3 {
entry:
  %inv = invoke i32 (ptr, i32, ...) @_setjmp3(ptr @jb, i32 0) #0
          to label %invoke.cont unwind label %ehcleanup

invoke.cont:
  ret i32 %inv

ehcleanup:
  %cp = cleanuppad within none []
  call void @cleanup() [ "funclet"(token %cp) ]
  cleanupret from %cp unwind to caller
}

define i32 @test_eh4() personality ptr @_except_handler4 {
entry:
  %inv = invoke i32 (ptr, i32, ...) @_setjmp3(ptr @jb, i32 0) #0
          to label %invoke.cont unwind label %ehcleanup

invoke.cont:
  ret i32 %inv

ehcleanup:
  %cp = cleanuppad within none []
  call void @cleanup() [ "funclet"(token %cp) ]
  cleanupret from %cp unwind to caller
}

attributes #0 = { returns_twice }
