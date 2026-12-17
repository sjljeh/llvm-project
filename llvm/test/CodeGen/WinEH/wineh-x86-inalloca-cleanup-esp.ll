; RUN: llc -mtriple=i686-pc-windows-msvc < %s | FileCheck %s

; X86WinEHState::updateEspForInAllocas must not emit stores to the parent
; function's SavedESP slot inside a cleanuppad funclet, because the cleanup
; funclet runs on the unwinder's stack (its %esp is unrelated to the parent's
; stack frame).

%struct.Arg = type { i32 }

declare i32 @__CxxFrameHandler3(...)
declare void @may_throw()
declare void @take_inalloca(ptr inalloca(<{ %struct.Arg }>))
declare ptr @llvm.stacksave.p0()
declare void @llvm.stackrestore.p0(ptr)

define void @test_inalloca_in_cleanup() personality ptr @__CxxFrameHandler3 {
; CHECK-LABEL: _test_inalloca_in_cleanup:
; In the parent function, SavedESP ([ebp-24]) is updated before the inalloca call.
; CHECK: movl %esp, -{{[0-9]+}}(%ebp)
; CHECK: calll _take_inalloca
; CHECK: retl
;
; Inside the cleanup funclet, %esp must NEVER be stored into the parent's
; SavedESP slot (which would be relative to %ebp).
; CHECK-LABEL: "?dtor${{[0-9]+}}@?0?test_inalloca_in_cleanup@4HA":
; CHECK-NOT: movl %esp, {{.*}}(%ebp)
; CHECK: calll _take_inalloca
; CHECK-NOT: movl %esp, {{.*}}(%ebp)
; CHECK: retl
entry:
  %sp0 = call ptr @llvm.stacksave.p0()
  %arg0 = alloca inalloca <{ %struct.Arg }>, align 4
  store i32 1, ptr %arg0, align 4
  invoke void @take_inalloca(ptr inalloca(<{ %struct.Arg }>) %arg0)
          to label %cont unwind label %cleanup

cont:
  call void @llvm.stackrestore.p0(ptr %sp0)
  invoke void @may_throw()
          to label %exit unwind label %cleanup

cleanup:
  %cl = cleanuppad within none []
  %sp1 = call ptr @llvm.stacksave.p0()
  %arg1 = alloca inalloca <{ %struct.Arg }>, align 4
  store i32 2, ptr %arg1, align 4
  call void @take_inalloca(ptr inalloca(<{ %struct.Arg }>) %arg1) [ "funclet"(token %cl) ]
  call void @llvm.stackrestore.p0(ptr %sp1)
  cleanupret from %cl unwind to caller

exit:
  ret void
}
