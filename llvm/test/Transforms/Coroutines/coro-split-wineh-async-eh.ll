; RUN: opt -S -passes='coro-early,cgscc(coro-split),simplifycfg' < %s | FileCheck %s

target datalayout = "e-m:w-p270:32:32-p271:32:32-p272:64:64-i64:64-i128:128-f80:128-n8:16:32:64-S128"
target triple = "x86_64-pc-windows-msvc"

declare token @llvm.coro.id(i32, ptr readnone, ptr nocapture readonly, ptr)
declare i1 @llvm.coro.alloc(token)
declare i64 @llvm.coro.size.i64()
declare ptr @llvm.coro.begin(token, ptr writeonly)
declare ptr @llvm.coro.free(token, ptr nocapture readonly)
declare token @llvm.coro.save(ptr)
declare i8 @llvm.coro.suspend(token, i1)
declare void @llvm.coro.end(ptr, i1, token)
declare void @llvm.seh.scope.begin() nounwind
declare void @llvm.seh.scope.end() nounwind
declare void @llvm.seh.try.begin() nounwind
declare void @llvm.seh.try.end() nounwind
declare i32 @__CxxFrameHandler3(...)
declare ptr @alloc(i64)
declare void @dealloc(ptr) nounwind
declare void @destroy_ret_obj(ptr) nounwind
declare void @unhandled()

; Verify two /EHa + CoroSplit invariants:
;  1) In .resume/.destroy, replaceUnwindCoroEnd lowers an invoke
;     @llvm.seh.scope.end() inside CallCoroEnd's cleanuppad to a plain call so
;     all unwind edges out of the cleanuppad agree with `cleanupret ... unwind
;     to caller`, and ramp-only outer cleanups are dropped.
;  2) Resuming at a suspend point inside a try scope re-enters the active
;     @llvm.seh.try.begin() on the resume edge so post-suspend blocks inherit
;     the enclosing async-EH try state.

define ptr @coro_async_eh(ptr %p, ptr %ret_obj) #0 presplitcoroutine personality ptr @__CxxFrameHandler3 {
entry:
  %id = call token @llvm.coro.id(i32 0, ptr null, ptr null, ptr null)
  %need = call i1 @llvm.coro.alloc(token %id)
  br i1 %need, label %dyn.alloc, label %coro.init

dyn.alloc:
  %sz = call i64 @llvm.coro.size.i64()
  %mem = call ptr @alloc(i64 %sz)
  br label %coro.init

coro.init:
  %phi = phi ptr [ null, %entry ], [ %mem, %dyn.alloc ]
  %hdl = call ptr @llvm.coro.begin(token %id, ptr %phi)
  invoke void @llvm.seh.scope.begin()
          to label %after.outer unwind label %ehcleanup.ramp

after.outer:
  invoke void @llvm.seh.scope.begin()
          to label %after.coroend unwind label %ehcleanup.coroend

after.coroend:
  invoke void @llvm.seh.try.begin()
          to label %try.body unwind label %catch.dispatch

try.body:
  %s0 = call token @llvm.coro.save(ptr null)
  %r0 = call i8 @llvm.coro.suspend(token %s0, i1 false)
  switch i8 %r0, label %suspend [
    i8 0, label %resumed
    i8 1, label %cleanup.try
  ]

resumed:
  store i32 42, ptr %p, align 4
  br label %cleanup.try

cleanup.try:
  invoke void @llvm.seh.try.end()
          to label %coro.cleanup unwind label %catch.dispatch

catch.dispatch:
  %cs = catchswitch within none [label %catch] unwind label %ehcleanup.coroend

catch:
  %cp = catchpad within %cs [ptr null, i32 0, ptr null]
  invoke void @unhandled() [ "funclet"(token %cp) ]
          to label %catch.cont unwind label %ehcleanup.coroend

catch.cont:
  catchret from %cp to label %coro.cleanup

coro.cleanup:
  invoke void @llvm.seh.scope.end()
          to label %coro.free unwind label %ehcleanup.coroend

coro.free:
  %fmem = call ptr @llvm.coro.free(token %id, ptr %hdl)
  call void @dealloc(ptr %fmem)
  br label %suspend

suspend:
  call void @llvm.coro.end(ptr %hdl, i1 false, token none)
  ret ptr %hdl

ehcleanup.coroend:
  %cp.end = cleanuppad within none []
  invoke void @llvm.seh.scope.end() [ "funclet"(token %cp.end) ]
          to label %ehcleanup.coroend.cont unwind label %ehcleanup.ramp

ehcleanup.coroend.cont:
  call void @llvm.coro.end(ptr null, i1 true, token none) [ "funclet"(token %cp.end) ]
  cleanupret from %cp.end unwind label %ehcleanup.ramp

ehcleanup.ramp:
  %cp.ramp = cleanuppad within none []
  call void @destroy_ret_obj(ptr %ret_obj) [ "funclet"(token %cp.ramp) ]
  cleanupret from %cp.ramp unwind to caller
}

; CHECK-LABEL: define internal void @coro_async_eh.resume(
; CHECK:       invoke void @llvm.seh.try.begin()
; CHECK-NEXT:          to label %resumed unwind label %catch.dispatch
; CHECK:       store i32 42, ptr
; CHECK:       ehcleanup.coroend:
; CHECK-NEXT:  %[[CP:.*]] = cleanuppad within none []
; CHECK-NEXT:  call void @llvm.seh.scope.end() [ "funclet"(token %[[CP]]) ]
; CHECK-NEXT:  store ptr null, ptr %hdl, align 8
; CHECK-NEXT:  cleanupret from %[[CP]] unwind to caller
; CHECK-NOT:   destroy_ret_obj
; CHECK-LABEL: define internal void @coro_async_eh.destroy(
; CHECK:       invoke void @llvm.seh.try.begin()
; CHECK-NEXT:          to label %cleanup.try unwind label %catch.dispatch
; CHECK:       ehcleanup.coroend:
; CHECK-NEXT:  %[[CPD:.*]] = cleanuppad within none []
; CHECK-NEXT:  call void @llvm.seh.scope.end() [ "funclet"(token %[[CPD]]) ]
; CHECK-NEXT:  store ptr null, ptr %hdl, align 8
; CHECK-NEXT:  cleanupret from %[[CPD]] unwind to caller
; CHECK-NOT:   destroy_ret_obj

attributes #0 = { "async-exceptions" }
