; RUN: llc -mtriple=x86_64-pc-windows-msvc -O2 < %s | FileCheck %s --check-prefix=X64
; RUN: llc -mtriple=aarch64-pc-windows-msvc -O2 < %s | FileCheck %s --check-prefix=ARM64
; RUN: llc -mtriple=thumbv7a-pc-windows-msvc -O2 < %s | FileCheck %s --check-prefix=ARM32

; BranchFolding (and FuncletLayout) must never materialize an
; unconditional branch (jmp / b) directly into an EHFuncletEntry (?dtor$ /
; ?catch$) after a call+unreachable block.

declare i32 @__C_specific_handler(...)
declare void @llvm.seh.scope.begin()
declare void @llvm.seh.scope.end()
declare void @llvm.seh.try.begin()
declare void @llvm.seh.try.end()
declare void @do_throw() noreturn
declare void @ext_fn()
declare void @dtor(ptr)
declare i32 @filter()

define void @test_no_branch_to_funclet(ptr %flag) personality ptr @__C_specific_handler {
entry:
  %obj = alloca i32, align 4
  invoke void @llvm.seh.scope.begin()
          to label %try_outer unwind label %ehcleanup_outer

try_outer:
  invoke void @llvm.seh.try.begin()
          to label %try_body unwind label %ehcleanup_inner

try_body:
  invoke void @llvm.seh.try.end()
          to label %after_try unwind label %ehcleanup_inner

after_try:
  invoke void @ext_fn()
          to label %check unwind label %catch.dispatch

check:
  %v = load i32, ptr %flag, align 4
  %c = icmp eq i32 %v, 0
  br i1 %c, label %throw_bb, label %normal_ret

ehcleanup_inner:
  %cl1 = cleanuppad within none []
  invoke void @ext_fn() [ "funclet"(token %cl1) ]
          to label %inner_ret unwind label %catch.dispatch

inner_ret:
  cleanupret from %cl1 unwind label %catch.dispatch

catch.dispatch:
  %cs = catchswitch within none [label %catch] unwind label %ehcleanup_outer

catch:
  %cp = catchpad within %cs [ptr @filter]
  catchret from %cp to label %normal_ret

throw_bb:
  invoke void @llvm.seh.scope.end()
          to label %do_call unwind label %ehcleanup_outer

do_call:
  call void @do_throw()
  unreachable

ehcleanup_outer:
  %cl2 = cleanuppad within none []
  call void @dtor(ptr %obj) [ "funclet"(token %cl2) ]
  cleanupret from %cl2 unwind to caller

normal_ret:
  ret void
}

; X64-LABEL: test_no_branch_to_funclet:
; X64: callq do_throw
; X64-NOT: jmp .LBB0_
; X64: .LBB0_{{[0-9]+}}:
; X64: $ehgcr_0_

; ARM64-LABEL: test_no_branch_to_funclet:
; ARM64: bl do_throw
; ARM64-NOT: b .LBB0_
; ARM64: .LBB0_{{[0-9]+}}:
; ARM64: $ehgcr_0_

; ARM32-LABEL: test_no_branch_to_funclet:
; ARM32: bl do_throw
; ARM32-NOT: b $MBB0_
; ARM32: $MBB0_{{[0-9]+}}:
; ARM32: $ehgcr_0_
