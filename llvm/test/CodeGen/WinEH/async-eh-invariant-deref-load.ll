; RUN: opt -passes=lower-trapping-eh -mtriple=x86_64-pc-windows-msvc < %s | llc -mtriple=x86_64-pc-windows-msvc -O2 | FileCheck %s

; Under asynchronous EH, MachineInstr::hasOrderedMemoryRef and
; isDereferenceableInvariantLoad must NOT treat arbitrary `dereferenceable` +
; `!invariant.load` loads (e.g. C++ vtable loads off a potentially-null pointer)
; as non-faulting, so MachineSink cannot sink them past a conditional branch.

declare void @use(i64)

define void @test_inv_deref_sink(ptr dereferenceable(8) align 8 %p, i1 %cond) "async-exceptions" {
entry:
  %v = load i64, ptr %p, align 8, !invariant.load !0
  br i1 %cond, label %use_bb, label %ret_zero

use_bb:
  call void @use(i64 %v)
  ret void

ret_zero:
  ret void
}

!0 = !{}

; The faulting load `(%rcx)` MUST stay in %entry BEFORE `testb $1, %dl`!
; CHECK-LABEL: test_inv_deref_sink:
; CHECK: movq (%rcx),
; CHECK: testb $1, %dl
