; RUN: opt -S -passes="coro-early,cgscc(coro-split),coro-cleanup" < %s | FileCheck %s

declare token @llvm.coro.id(i32, ptr readnone, ptr nocapture readonly, ptr)
declare ptr @llvm.coro.begin(token, ptr writeonly)
declare i8 @llvm.coro.suspend(token, i1)
declare i1 @llvm.coro.end(ptr, i1, token)
declare ptr @llvm.coro.free(token, ptr nocapture readonly)
declare void @llvm.seh.scope.begin()
declare void @llvm.seh.scope.end()
declare void @llvm.seh.try.begin()
declare void @llvm.seh.try.end()
declare void @may_throw()
declare void @dtor_outer() nounwind
declare ptr @alloc(i64)
declare void @dealloc(ptr)
declare i32 @__CxxFrameHandler3(...)

; A suspend point reachable only via catchret inside an enclosing /EHa scope
; must still re-enter the enclosing seh.scope.begin in the .resume ramp so
; faulting operations after resume unwind through the outer cleanuppad.
define ptr @coro_post_catch(ptr %p) presplitcoroutine #0 personality ptr @__CxxFrameHandler3 {
entry:
  %id = call token @llvm.coro.id(i32 0, ptr null, ptr null, ptr null)
  %mem = call ptr @alloc(i64 64)
  %hdl = call ptr @llvm.coro.begin(token %id, ptr %mem)
  invoke void @llvm.seh.scope.begin()
          to label %outer.body unwind label %cleanup.outer

outer.body:
  invoke void @llvm.seh.try.begin()
          to label %try.body unwind label %catch.dispatch

try.body:
  invoke void @may_throw()
          to label %try.end unwind label %catch.dispatch

try.end:
  invoke void @llvm.seh.try.end()
          to label %outer.end unwind label %cleanup.outer

catch.dispatch:
  %cs = catchswitch within none [label %catch] unwind label %cleanup.outer

catch:
  %cp = catchpad within %cs [ptr null, i32 64, ptr null]
  catchret from %cp to label %post.catch

post.catch:
  %s = call i8 @llvm.coro.suspend(token none, i1 false)
  switch i8 %s, label %suspend [
    i8 0, label %resume
    i8 1, label %cleanup.coro
  ]

resume:
  store i32 42, ptr %p, align 4
  br label %outer.end

outer.end:
  invoke void @llvm.seh.scope.end()
          to label %cleanup.coro unwind label %cleanup.outer

cleanup.outer:
  %cl = cleanuppad within none []
  call void @dtor_outer() [ "funclet"(token %cl) ]
  cleanupret from %cl unwind to caller

cleanup.coro:
  %fmem = call ptr @llvm.coro.free(token %id, ptr %hdl)
  call void @dealloc(ptr %fmem)
  br label %suspend

suspend:
  %u = call i1 @llvm.coro.end(ptr %hdl, i1 false, token none)
  ret ptr %hdl
}

; CHECK-LABEL: define internal void @coro_post_catch.resume(
; CHECK:         invoke void @llvm.seh.scope.begin()
; CHECK-NEXT:            to label %[[RES:.*]] unwind label %cleanup.outer
; CHECK:         store i32 42, ptr
; CHECK:         invoke void @llvm.seh.scope.end()

attributes #0 = { "async-exceptions" null_pointer_is_valid }
