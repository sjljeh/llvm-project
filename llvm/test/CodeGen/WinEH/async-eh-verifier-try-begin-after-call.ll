; RUN: llc -mtriple=x86_64-pc-windows-msvc -verify-machineinstrs < %s -o - | FileCheck %s --check-prefix=X64
; RUN: llc -mtriple=aarch64-pc-windows-msvc -verify-machineinstrs < %s -o - | FileCheck %s --check-prefix=ARM64
; RUN: llc -mtriple=thumbv7-pc-windows-msvc -verify-machineinstrs < %s -o - | FileCheck %s --check-prefix=ARM32

; When a block ends with an empty SEH scope-boundary invoke
; (invoke void @llvm.seh.try.begin()) after a regular non-invoking call and a
; virtual register definition used after the __try/__except, MachineVerifier
; must not clamp the EH edge live-out point to the earlier regular call.

@g = external global i32

declare i32 @__C_specific_handler(...)
declare void @llvm.seh.try.begin()
declare void @llvm.seh.try.end()
declare void @helper(i32)
declare void @use(i32, i32)

; X64-LABEL: test_try_begin_after_call:
; ARM64-LABEL: test_try_begin_after_call:
; ARM32-LABEL: test_try_begin_after_call:
define i32 @test_try_begin_after_call() personality ptr @__C_specific_handler {
entry:
  call void @helper(i32 0)
  %v0 = load i32, ptr @g, align 4
  store i32 0, ptr @g, align 4
  invoke void @llvm.seh.try.begin()
          to label %try.body unwind label %catch.dispatch

try.body:
  invoke void @helper(i32 1)
          to label %try.end unwind label %catch.dispatch

try.end:
  invoke void @llvm.seh.try.end()
          to label %after unwind label %catch.dispatch

catch.dispatch:
  %cs = catchswitch within none [label %catch] unwind to caller

catch:
  %cp = catchpad within %cs [ptr null]
  catchret from %cp to label %catch.body

catch.body:
  %cur = load i32, ptr @g, align 4
  %inc = add i32 %cur, 1000
  store i32 %inc, ptr @g, align 4
  br label %after

after:
  %v1 = load i32, ptr @g, align 4
  call void @use(i32 %v0, i32 %v1)
  ret i32 %v0
}
