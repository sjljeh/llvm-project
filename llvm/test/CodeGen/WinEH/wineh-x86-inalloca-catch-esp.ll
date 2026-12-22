; RUN: llc -mtriple=i686-pc-windows-msvc < %s | FileCheck %s

; Regression tests for https://github.com/llvm/llvm-project/issues/158302:
; On i686-pc-windows-msvc, X86WinEHState::updateEspForInAllocas must not
; overwrite EHRegistrationNode.SavedESP with a post-inalloca ESP when no
; catchret resumes inside the inalloca's lifetime (otherwise _CxxFrameHandler3
; restores a shifted ESP on catchret, corrupting ESP-relative catch funclet
; epilogues and leaking stack in parent loops). When a catch funclet DOES
; update SavedESP for a dynamic alloca live across an inner catchret, it must
; also restore SavedESP before the consuming inalloca call and restore entry
; ESP at non-live catchret destinations and before the catch funclet's catchret.

%struct.Arg = type { i32, i32 }

declare i32 @__CxxFrameHandler3(...)
declare void @may_throw()
declare void @rethrow_inalloca(ptr inalloca(<{ %struct.Arg }>)) noreturn
declare void @take_inalloca(ptr inalloca(<{ %struct.Arg }>))
declare void @use_ptr(ptr)
declare ptr @llvm.stacksave.p0()
declare void @llvm.stackrestore.p0(ptr)

; 1. Issue #158302 shape: active inalloca invoke inside a catch funclet caught
;    by a nested catch. The outer catch funclet must save ESP into SavedESP
;    only once in its prologue, never overwriting it after `alloca inalloca`.
define void @test_inalloca_invoke_in_catch() personality ptr @__CxxFrameHandler3 {
; CHECK-LABEL: _test_inalloca_invoke_in_catch:
; CHECK:       LBB0_{{[0-9]+}}: # %catch1
; CHECK:         addl $12, %ebp
; CHECK-NEXT:    movl %esp, -28(%ebp)
; CHECK-NOT:     movl %esp, -28(%ebp)
; CHECK-NOT:     movl %{{e..}}, -28(%ebp)
; CHECK:         calll _rethrow_inalloca
; CHECK:         retl # CATCHRET
entry:
  invoke void @may_throw()
          to label %exit unwind label %catch1.dispatch

catch1.dispatch:
  %cs1 = catchswitch within none [label %catch1] unwind to caller

catch1:
  %cp1 = catchpad within %cs1 [ptr null, i32 64, ptr null]
  %arg = alloca inalloca <{ %struct.Arg }>, align 4
  store i32 1, ptr %arg, align 4
  invoke void @rethrow_inalloca(ptr inalloca(<{ %struct.Arg }>) %arg) [ "funclet"(token %cp1) ]
          to label %unreach unwind label %catch2.dispatch

catch2.dispatch:
  %cs2 = catchswitch within %cp1 [label %catch2] unwind to caller

catch2:
  %cp2 = catchpad within %cs2 [ptr null, i32 64, ptr null]
  catchret from %cp2 to label %after.catch2

after.catch2:
  catchret from %cp1 to label %exit

unreach:
  unreachable

exit:
  ret void
}

; 2. Active inalloca invoke inside a parent-function loop: SavedESP is set in
;    the prologue and must not be overwritten after `alloca inalloca` (which
;    would leak stack on every caught exception iteration).
define void @test_inalloca_invoke_in_parent_loop(i32 %n) personality ptr @__CxxFrameHandler3 {
; CHECK-LABEL: _test_inalloca_invoke_in_parent_loop:
; CHECK:         movl %esp, -28(%ebp)
; CHECK:         movl %eax, %fs:0
; CHECK-NOT:     movl %esp, -28(%ebp)
; CHECK-NOT:     movl %{{e..}}, -28(%ebp)
; CHECK:         calll _rethrow_inalloca
; CHECK:         retl
entry:
  br label %loop

loop:
  %i = phi i32 [ 0, %entry ], [ %inc, %after.catch ]
  %arg = alloca inalloca <{ %struct.Arg }>, align 4
  store i32 %i, ptr %arg, align 4
  invoke void @rethrow_inalloca(ptr inalloca(<{ %struct.Arg }>) %arg)
          to label %unreach unwind label %catch.dispatch

catch.dispatch:
  %cs = catchswitch within none [label %catch] unwind to caller

catch:
  %cp = catchpad within %cs [ptr null, i32 64, ptr null]
  catchret from %cp to label %after.catch

after.catch:
  %inc = add i32 %i, 1
  %cmp = icmp slt i32 %inc, %n
  br i1 %cmp, label %loop, label %exit

unreach:
  unreachable

exit:
  ret void
}

; 3. Active inalloca inside a catch funclet with BOTH an inner catchret resuming
;    before the consuming inalloca call AND an outer catchret escaping past it.
;    SavedESP must be updated after the alloca (for the inner catchret),
;    restored to the pre-alloca SP before the consuming invoke, and entry ESP
;    must be restored at the escaping outer catchret target and before the
;    catch funclet's CATCHRET.
define void @test_inalloca_inner_and_outer_catch_in_catch() personality ptr @__CxxFrameHandler3 {
; CHECK-LABEL: _test_inalloca_inner_and_outer_catch_in_catch:
; CHECK:       LBB2_{{[0-9]+}}: # %catch1
; Entry saves ESP to SavedESP and reuses Clang's single stacksave spill (no duplicate spills).
; CHECK:         addl $12, %ebp
; CHECK-NEXT:    movl %esp, -28(%ebp)
; CHECK-NEXT:    movl %esp, -{{[0-9]+}}(%ebp)
; CHECK-NOT:     movl %esp, -{{[0-9]+}}(%ebp)
; After alloca inalloca, SavedESP is updated for the inner catchret.
; CHECK:         subl $8, %esp
; CHECK:         movl %esp, -28(%ebp)
; CHECK:         calll _may_throw
; Before the consuming inalloca invoke, SavedESP is restored to pre-alloca SP.
; CHECK:       LBB2_{{[0-9]+}}: # %before.call
; CHECK:         movl -{{[0-9]+}}(%ebp), %[[PRESP:e..]]
; CHECK:         movl %[[PRESP]], -28(%ebp)
; CHECK:         calll _take_inalloca
; Escaping outer catchret target restores ESP and SavedESP once (no duplicate restore before CATCHRET).
; CHECK:       LBB2_{{[0-9]+}}: # %done.catch1
; CHECK:         movl -{{[0-9]+}}(%ebp), %[[ENTRYSP:e..]]
; CHECK:         movl %[[ENTRYSP]], %esp
; CHECK:         movl %[[ENTRYSP]], -28(%ebp)
; CHECK-NOT:     movl %{{e..}}, %esp
; CHECK:         retl # CATCHRET
entry:
  invoke void @may_throw()
          to label %exit unwind label %catch1.dispatch

catch1.dispatch:
  %cs1 = catchswitch within none [label %catch1] unwind to caller

catch1:
  %cp1 = catchpad within %cs1 [ptr null, i32 64, ptr null]
  %sp = call ptr @llvm.stacksave.p0()
  %arg = alloca inalloca <{ %struct.Arg }>, align 4
  store i32 10, ptr %arg, align 4
  invoke void @may_throw() [ "funclet"(token %cp1) ]
          to label %before.call unwind label %inner.dispatch

inner.dispatch:
  %cs.in = catchswitch within %cp1 [label %inner.catch] unwind label %outer.dispatch

inner.catch:
  %cp.in = catchpad within %cs.in [ptr null, i32 0, ptr null]
  catchret from %cp.in to label %before.call

before.call:
  invoke void @take_inalloca(ptr inalloca(<{ %struct.Arg }>) %arg) [ "funclet"(token %cp1) ]
          to label %after.call unwind label %outer.dispatch

after.call:
  call void @llvm.stackrestore.p0(ptr %sp)
  br label %done.catch1

outer.dispatch:
  %cs.out = catchswitch within %cp1 [label %outer.catch] unwind to caller

outer.catch:
  %cp.out = catchpad within %cs.out [ptr null, i32 64, ptr null]
  catchret from %cp.out to label %done.catch1

done.catch1:
  catchret from %cp1 to label %exit

exit:
  ret void
}

; 4. Inlined inalloca (no inalloca call operand) escaping to a nested catch
;    inside a catch funclet with no live uses after the nested catchret:
;    SavedESP must not be overwritten after the dynamic alloca.
define void @test_inlined_inalloca_escape_in_catch() personality ptr @__CxxFrameHandler3 {
; CHECK-LABEL: _test_inlined_inalloca_escape_in_catch:
; CHECK:       LBB3_{{[0-9]+}}: # %catch1
; CHECK:         addl $12, %ebp
; CHECK-NEXT:    movl %esp, -28(%ebp)
; CHECK-NOT:     movl %esp, -28(%ebp)
; CHECK-NOT:     movl %{{e..}}, -28(%ebp)
; CHECK:         calll _use_ptr
; CHECK:         calll _may_throw
; CHECK:         retl # CATCHRET
entry:
  invoke void @may_throw()
          to label %exit unwind label %catch1.dispatch

catch1.dispatch:
  %cs1 = catchswitch within none [label %catch1] unwind to caller

catch1:
  %cp1 = catchpad within %cs1 [ptr null, i32 64, ptr null]
  %arg = alloca inalloca <{ %struct.Arg }>, align 4
  store i32 7, ptr %arg, align 4
  call void @use_ptr(ptr %arg) [ "funclet"(token %cp1) ]
  invoke void @may_throw() [ "funclet"(token %cp1) ]
          to label %unreach unwind label %catch2.dispatch

catch2.dispatch:
  %cs2 = catchswitch within %cp1 [label %catch2] unwind to caller

catch2:
  %cp2 = catchpad within %cs2 [ptr null, i32 64, ptr null]
  catchret from %cp2 to label %after.catch2

after.catch2:
  catchret from %cp1 to label %exit

unreach:
  unreachable

exit:
  ret void
}

; 5. Active inalloca inside a parent-function loop with BOTH an inner catchret
;    resuming before the consuming inalloca call AND an outer catchret escaping
;    past it. Entry's SavedESP stacksave is reused to restore ESP and SavedESP
;    at the escaping outer catchret target, closing the loop stack leak.
define void @test_inalloca_inner_and_outer_catch_in_parent(i32 %n) personality ptr @__CxxFrameHandler3 {
; CHECK-LABEL: _test_inalloca_inner_and_outer_catch_in_parent:
; Entry reuses emitExceptionRegistrationRecord's stacksave for both EntrySP spill and SavedESP.
; CHECK:         movl %esp, -{{[0-9]+}}(%ebp)
; CHECK-NEXT:    movl %esp, -28(%ebp)
; Loop reuses Clang's single stacksave spill, then updates SavedESP after alloca inalloca.
; CHECK:       LBB4_{{[0-9]+}}: # %loop
; CHECK:         movl %esp, -{{[0-9]+}}(%ebp)
; CHECK-NOT:     movl %esp, -{{[0-9]+}}(%ebp)
; CHECK:         pushl %eax
; CHECK-NEXT:    pushl %eax
; CHECK:         movl %esp, -28(%ebp)
; CHECK:         calll _may_throw
; CHECK:       LBB4_{{[0-9]+}}: # %before.call
; CHECK:         movl -{{[0-9]+}}(%ebp), %[[PRESP:e..]]
; CHECK:         movl %[[PRESP]], -28(%ebp)
; CHECK:         calll _take_inalloca
; CHECK:       LBB4_{{[0-9]+}}: # %loop.cont
; CHECK:         movl -{{[0-9]+}}(%ebp), %[[ENTRYSP:e..]]
; CHECK:         movl %[[ENTRYSP]], %esp
; CHECK:         movl %[[ENTRYSP]], -28(%ebp)
entry:
  br label %loop

loop:
  %i = phi i32 [ 0, %entry ], [ %inc, %loop.cont ]
  %sp = call ptr @llvm.stacksave.p0()
  %arg = alloca inalloca <{ %struct.Arg }>, align 4
  store i32 %i, ptr %arg, align 4
  invoke void @may_throw()
          to label %before.call unwind label %inner.dispatch

inner.dispatch:
  %cs.in = catchswitch within none [label %inner.catch] unwind label %outer.dispatch

inner.catch:
  %cp.in = catchpad within %cs.in [ptr null, i32 0, ptr null]
  catchret from %cp.in to label %before.call

before.call:
  invoke void @take_inalloca(ptr inalloca(<{ %struct.Arg }>) %arg)
          to label %after.call unwind label %outer.dispatch

after.call:
  call void @llvm.stackrestore.p0(ptr %sp)
  br label %loop.cont

outer.dispatch:
  %cs.out = catchswitch within none [label %outer.catch] unwind to caller

outer.catch:
  %cp.out = catchpad within %cs.out [ptr null, i32 64, ptr null]
  catchret from %cp.out to label %loop.cont

loop.cont:
  %inc = add i32 %i, 1
  %cmp = icmp slt i32 %inc, %n
  br i1 %cmp, label %loop, label %exit

exit:
  ret void
}

; 6. Escaped dynamic/inlined-inalloca in a catch funclet with a subsequent
;    memory access after an inner catchret: SavedESP MUST be updated after the
;    dynamic alloca (not reset at the inner catchret target), and EntrySP MUST
;    still be restored before the outer catch funclet's CATCHRET.
@g_escaped_ptr = external global ptr

define void @test_escaped_dynamic_alloca_in_catch() personality ptr @__CxxFrameHandler3 {
; CHECK-LABEL: _test_escaped_dynamic_alloca_in_catch:
; CHECK:       LBB5_{{[0-9]+}}: # %catch1
; CHECK:         addl $12, %ebp
; CHECK-NEXT:    movl %esp, -28(%ebp)
; EntrySP saved, dynamic alloca updates SavedESP:
; CHECK:         movl %esp, -{{[0-9]+}}(%ebp)
; CHECK:         subl $8, %esp
; CHECK:         movl %esp, -28(%ebp)
; After inner catchret, memory access runs without resetting ESP prematurely,
; then EntrySP is restored right before catch1's CATCHRET:
; CHECK:       LBB5_{{[0-9]+}}: # %after.inner
; CHECK:         calll _use_ptr
; CHECK:         movl -{{[0-9]+}}(%ebp), %esp
; CHECK:         retl # CATCHRET
entry:
  invoke void @may_throw()
          to label %exit unwind label %catch1.dispatch

catch1.dispatch:
  %cs1 = catchswitch within none [label %catch1] unwind to caller

catch1:
  %cp1 = catchpad within %cs1 [ptr null, i32 64, ptr null]
  %buf = alloca inalloca <{ %struct.Arg }>, align 4
  store i32 42, ptr %buf, align 4
  store ptr %buf, ptr @g_escaped_ptr, align 4
  invoke void @may_throw() [ "funclet"(token %cp1) ]
          to label %after.inner unwind label %inner.dispatch

inner.dispatch:
  %cs2 = catchswitch within %cp1 [label %inner.catch] unwind to caller

inner.catch:
  %cp2 = catchpad within %cs2 [ptr null, i32 64, ptr null]
  catchret from %cp2 to label %after.inner

after.inner:
  %p = load ptr, ptr @g_escaped_ptr, align 4
  call void @use_ptr(ptr %p) [ "funclet"(token %cp1) ]
  catchret from %cp1 to label %exit

exit:
  ret void
}

; 7. Dynamic/inlined-inalloca in a catch funclet used directly inside a nested
;    cleanuppad after an inner catchret: cross-color use must keep SavedESP
;    updated across the inner catchret.
define void @test_dynamic_alloca_nested_cleanuppad() personality ptr @__CxxFrameHandler3 {
; CHECK-LABEL: _test_dynamic_alloca_nested_cleanuppad:
; CHECK:       LBB6_{{[0-9]+}}: # %catch1
; CHECK:         addl $12, %ebp
; CHECK-NEXT:    movl %esp, -28(%ebp)
; CHECK:         subl $8, %esp
; CHECK:         movl %esp, -28(%ebp)
entry:
  invoke void @may_throw()
          to label %exit unwind label %catch1.dispatch

catch1.dispatch:
  %cs1 = catchswitch within none [label %catch1] unwind to caller

catch1:
  %cp1 = catchpad within %cs1 [ptr null, i32 64, ptr null]
  %buf = alloca inalloca <{ %struct.Arg }>, align 4
  store i32 99, ptr %buf, align 4
  invoke void @may_throw() [ "funclet"(token %cp1) ]
          to label %after.inner unwind label %inner.dispatch

inner.dispatch:
  %cs2 = catchswitch within %cp1 [label %inner.catch] unwind label %dtor

inner.catch:
  %cp2 = catchpad within %cs2 [ptr null, i32 64, ptr null]
  catchret from %cp2 to label %after.inner

after.inner:
  invoke void @may_throw() [ "funclet"(token %cp1) ]
          to label %done.catch1 unwind label %dtor

dtor:
  %cl = cleanuppad within %cp1 []
  call void @use_ptr(ptr %buf) [ "funclet"(token %cl) ]
  cleanupret from %cl unwind to caller

done.catch1:
  catchret from %cp1 to label %exit

exit:
  ret void
}
