; REQUIRES: x86-registered-target, aarch64-registered-target, arm-registered-target
; RUN: split-file %s %t
; RUN: llc -mtriple=x86_64-pc-windows-msvc < %t/x64.ll | FileCheck %t/x64.ll --check-prefix=X64
; RUN: llc -mtriple=aarch64-pc-windows-msvc < %t/arm.ll | FileCheck %t/arm.ll --check-prefix=ARM64
; RUN: llc -mtriple=thumbv7-pc-windows-msvc < %t/arm.ll | FileCheck %t/arm.ll --check-prefix=ARM32

; Verify that llvm.frameaddress(0) (x64) and llvm.sponentry() (ARM64, ARM32)
; inside a WinEH catch funclet resolve to the funclet's own EstablisherFrame
; (post-prologue RSP on x64, SP + FuncletFrameSize on ARM64/ARM32) while
; outside the funclet they still resolve to the parent function's frame.

;--- x64.ll
declare i32 @__CxxFrameHandler3(...)
declare void @may_throw()
declare i32 @_setjmp(ptr, ptr) returns_twice
declare ptr @llvm.frameaddress.p0(i32 immarg)

define i32 @test_x64_frameaddr(ptr %jb1, ptr %jb2) personality ptr @__CxxFrameHandler3 {
; X64-LABEL: test_x64_frameaddr:
; X64: leaq {{.*}}(%rbp), %rdx
; X64: callq _setjmp
; X64-LABEL: "?catch${{[0-9]+}}@?0?test_x64_frameaddr@4HA":
; X64: .seh_endprologue
; X64: movq %rsp, %rdx
; X64: callq _setjmp
entry:
  %fa0 = call ptr @llvm.frameaddress.p0(i32 0)
  %r0 = call i32 @_setjmp(ptr %jb1, ptr %fa0)
  invoke void @may_throw()
          to label %exit unwind label %catch.dispatch

catch.dispatch:
  %cs = catchswitch within none [label %catch] unwind to caller

catch:
  %cp = catchpad within %cs [ptr null, i32 64, ptr null]
  %fa1 = call ptr @llvm.frameaddress.p0(i32 0) [ "funclet"(token %cp) ]
  %r1 = call i32 @_setjmp(ptr %jb2, ptr %fa1) [ "funclet"(token %cp) ]
  catchret from %cp to label %exit

exit:
  ret i32 %r0
}

;--- arm.ll
declare i32 @__CxxFrameHandler3(...)
declare void @may_throw()
declare i32 @_setjmp(ptr, ptr) returns_twice
declare ptr @llvm.sponentry.p0()

define i32 @test_arm_sponentry(ptr %jb1, ptr %jb2) personality ptr @__CxxFrameHandler3 {
; ARM64-LABEL: test_arm_sponentry:
; ARM64: add x1, x29, #{{[0-9]+}}
; ARM64: bl _setjmp
; ARM64-LABEL: "?catch${{[0-9]+}}@?0?test_arm_sponentry@4HA":
; ARM64: stp x29, x30, [sp, #-16]!
; ARM64: .seh_endprologue
; ARM64: add x1, sp, #16
; ARM64: bl _setjmp
;
; ARM32-LABEL: test_arm_sponentry:
; ARM32: bl _setjmp
; ARM32-LABEL: "?catch${{[0-9]+}}@?0?test_arm_sponentry@4HA":
; ARM32: push {r6, lr}
; ARM32: .seh_endprologue
; ARM32: add r1, sp, #8
; ARM32: bl _setjmp
entry:
  %sp0 = call ptr @llvm.sponentry.p0()
  %r0 = call i32 @_setjmp(ptr %jb1, ptr %sp0)
  invoke void @may_throw()
          to label %exit unwind label %catch.dispatch

catch.dispatch:
  %cs = catchswitch within none [label %catch] unwind to caller

catch:
  %cp = catchpad within %cs [ptr null, i32 64, ptr null]
  %sp1 = call ptr @llvm.sponentry.p0() [ "funclet"(token %cp) ]
  %r1 = call i32 @_setjmp(ptr %jb2, ptr %sp1) [ "funclet"(token %cp) ]
  catchret from %cp to label %exit

exit:
  ret i32 %r0
}
