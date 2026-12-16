; RUN: llc -mtriple=x86_64-pc-windows-msvc < %s | FileCheck %s

declare i32 @__CxxFrameHandler3(...)
declare i32 @__CxxFrameHandler4(...)
declare void @use(ptr)
declare void @may_throw(i32)
declare void @dtor(ptr)

; Win64 EH funclets in a function with dynamic alloca (_alloca) must NOT emit
; post-prologue `subq $..., %rsp` / `addq $..., %rsp` around calls, because
; funclets pre-allocate MaxCallFrameSize in their prologue and shifting RSP
; after .seh_endprologue corrupts Win64 unwinding / EstablisherFrame recovery.

; CHECK-LABEL: "?catch${{[0-9]+}}@?0?alloca_catch_fh4@4HA":
; CHECK:       .seh_stackalloc [[SZ4:[0-9]+]]
; CHECK:       .seh_endprologue
; CHECK-NOT:   subq {{.*}}, %rsp
; CHECK:       callq may_throw
; CHECK-NOT:   addq {{.*}}, %rsp
; CHECK-NOT:   subq {{.*}}, %rsp
; CHECK:       callq may_throw
; CHECK-NOT:   addq {{.*}}, %rsp
; CHECK:       .seh_startepilogue
; CHECK-NEXT:  addq $[[SZ4]], %rsp
; CHECK:       .seh_endproc
define void @alloca_catch_fh4(i64 %n, i1 %cond) personality ptr @__CxxFrameHandler4 {
entry:
  %local = alloca i32, align 4
  %dyn = alloca i8, i64 %n, align 16
  call void @use(ptr %dyn)
  invoke void @may_throw(i32 1)
          to label %exit unwind label %catch.dispatch

catch.dispatch:
  %cs = catchswitch within none [label %catch.body] unwind to caller

catch.body:
  %cp = catchpad within %cs [ptr null, i32 64, ptr null]
  store i32 42, ptr %local, align 4
  br i1 %cond, label %catch.branch, label %catch.cont

catch.branch:
  invoke void @may_throw(i32 2) [ "funclet"(token %cp) ]
          to label %catch.cont unwind label %catch.cleanup

catch.cont:
  call void @may_throw(i32 3) [ "funclet"(token %cp) ]
  catchret from %cp to label %exit

catch.cleanup:
  %cl = cleanuppad within %cp []
  call void @dtor(ptr %local) [ "funclet"(token %cl) ]
  cleanupret from %cl unwind to caller

exit:
  ret void
}

; CHECK-LABEL: "?catch${{[0-9]+}}@?0?alloca_catch_fh3@4HA":
; CHECK:       .seh_stackalloc [[SZ3C:[0-9]+]]
; CHECK:       .seh_endprologue
; CHECK-NOT:   subq {{.*}}, %rsp
; CHECK:       callq may_throw
; CHECK-NOT:   addq {{.*}}, %rsp
; CHECK:       .seh_startepilogue
; CHECK-NEXT:  addq $[[SZ3C]], %rsp
; CHECK:       .seh_endproc

; CHECK-LABEL: "?dtor${{[0-9]+}}@?0?alloca_catch_fh3@4HA":
; CHECK:       .seh_stackalloc [[SZ3D:[0-9]+]]
; CHECK:       .seh_endprologue
; CHECK-NOT:   subq {{.*}}, %rsp
; CHECK:       callq dtor
; CHECK-NOT:   addq {{.*}}, %rsp
; CHECK:       .seh_startepilogue
; CHECK-NEXT:  addq $[[SZ3D]], %rsp
; CHECK:       .seh_endproc
define void @alloca_catch_fh3(i64 %n) personality ptr @__CxxFrameHandler3 {
entry:
  %local = alloca i32, align 4
  %dyn = alloca i8, i64 %n, align 16
  call void @use(ptr %dyn)
  invoke void @may_throw(i32 1)
          to label %exit unwind label %catch.dispatch

catch.dispatch:
  %cs = catchswitch within none [label %catch.body] unwind to caller

catch.body:
  %cp = catchpad within %cs [ptr null, i32 64, ptr null]
  invoke void @may_throw(i32 2) [ "funclet"(token %cp) ]
          to label %catch.ret unwind label %catch.cleanup

catch.ret:
  catchret from %cp to label %exit

catch.cleanup:
  %cl = cleanuppad within %cp []
  call void @dtor(ptr %local) [ "funclet"(token %cl) ]
  cleanupret from %cl unwind to caller

exit:
  ret void
}
