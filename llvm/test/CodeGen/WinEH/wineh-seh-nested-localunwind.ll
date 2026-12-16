; RUN: llc -mtriple=x86_64-pc-windows-msvc < %s | FileCheck %s --check-prefix=X64
; RUN: sed -e 's/__C_specific_handler/_except_handler3/' %s | \
; RUN:   llc -mtriple=i686-pc-windows-msvc | FileCheck %s --check-prefix=X86

declare void @may_throw()
declare void @inner_fin()
declare void @outer_fin()
declare i32 @__C_specific_handler(...)
declare void @llvm.seh.localunwind()

define internal i32 @local_unwind_filter(ptr %0, ptr %1) nounwind {
entry:
  ret i32 0
}

; On table-based SEH targets, a nested __finally bailout must emit a barrier
; ScopeTable entry between the inner and outer __finally handlers targeting the
; local-unwind catchpad with the 0-returning IR filter so _local_unwind stops
; before executing outer_fin twice.
; X64-LABEL: local_unwind_filter:
; X64:       xorl %eax, %eax
; X64-NEXT:  retq
; X64-LABEL: nested_local_unwind:
; X64:       .seh_handlerdata
; X64:       .long "?dtor${{.*}}@?0?nested_local_unwind@4HA"@IMGREL{{.*}}# FinallyFunclet
; X64:       .long local_unwind_filter@IMGREL
; X64:       .long "?dtor${{.*}}@?0?nested_local_unwind@4HA"@IMGREL{{.*}}# FinallyFunclet

; On 32-bit x86, seh_localunwind must unlink fs:[0] back to &RegNode.SubRecord,
; set %ebp to the end of the registration node as expected by
; restoreWin32EHStackPointers, and jump through the catchpad EHPad.
; X86-LABEL: _nested_local_unwind:
; X86:       [[PAD:LBB[0-9]+_[0-9]+]]:{{.*}}# %local.unwind
; X86:       movl -24(%ebp), %esp
; X86-NEXT:  addl $12, %ebp
; X86:       .def "?dtor$
; X86:       calll _inner_fin
; X86:       leal {{.*}}(%ebp), [[REG:%e[a-z]+]]
; X86:       movl [[REG]], %fs:0
; X86:       {{leal|addl|movl}} {{.*}}, %ebp
; X86-NEXT:  jmp [[PAD]]
define void @nested_local_unwind() personality ptr @__C_specific_handler {
entry:
  invoke void @may_throw()
          to label %done unwind label %inner.cleanup

inner.cleanup:
  %inner.cp = cleanuppad within none []
  invoke void @inner_fin() [ "funclet"(token %inner.cp) ]
          to label %transfer unwind label %local.dispatch

transfer:
  invoke void @llvm.seh.localunwind()
          to label %unreach unwind label %local.dispatch

unreach:
  unreachable

local.dispatch:
  %cs = catchswitch within none [label %local.unwind] unwind label %outer.cleanup

local.unwind:
  %cp = catchpad within %cs [ptr @local_unwind_filter]
  catchret from %cp to label %resume

resume:
  call void @outer_fin()
  ret void

outer.cleanup:
  %outer.cp = cleanuppad within none []
  call void @outer_fin() [ "funclet"(token %outer.cp) ]
  cleanupret from %outer.cp unwind to caller

done:
  ret void
}
