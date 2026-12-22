; RUN: opt -passes='cgscc(inline),function(simplifycfg,sink)' -S %s | FileCheck %s

@g_tls = dso_local thread_local global i32 0, align 4

declare void @switch_fiber()
declare void @switch_fiber2()
declare ptr @llvm.threadlocal.address.p0(ptr)

; SimplifyCFG must NOT sink @llvm.threadlocal.address past fiber-switching calls.
; CHECK-LABEL: define i32 @test_no_sink(i1 %cond)
; CHECK: if.then:
; CHECK:   %p1 = call ptr @llvm.threadlocal.address.p0(ptr @g_tls)
; CHECK:   call void @switch_fiber()
; CHECK: if.else:
; CHECK:   %p2 = call ptr @llvm.threadlocal.address.p0(ptr @g_tls)
; CHECK:   call void @switch_fiber2()
; CHECK: if.end:
; CHECK:   %p = phi ptr [ %p1, %if.then ], [ %p2, %if.else ]
; CHECK-NOT: llvm.threadlocal.address
; CHECK:   %v = load i32, ptr %p
define i32 @test_no_sink(i1 %cond) "fiber-safe-tls" {
entry:
  br i1 %cond, label %if.then, label %if.else

if.then:
  %p1 = call ptr @llvm.threadlocal.address.p0(ptr @g_tls)
  call void @switch_fiber()
  br label %if.end

if.else:
  %p2 = call ptr @llvm.threadlocal.address.p0(ptr @g_tls)
  call void @switch_fiber2()
  br label %if.end

if.end:
  %p = phi ptr [ %p1, %if.then ], [ %p2, %if.else ]
  %v = load i32, ptr %p, align 4
  ret i32 %v
}

; Inlining a fiber-safe-tls callee into a non-fiber-safe-tls caller must
; propagate "fiber-safe-tls" to the caller.
define internal i32 @helper_with_gt() "fiber-safe-tls" {
  %p1 = call ptr @llvm.threadlocal.address.p0(ptr @g_tls)
  %a = load i32, ptr %p1, align 4
  call void @switch_fiber()
  %p2 = call ptr @llvm.threadlocal.address.p0(ptr @g_tls)
  %b = load i32, ptr %p2, align 4
  %s = add i32 %a, %b
  ret i32 %s
}

; CHECK-LABEL: define i32 @caller_no_gt()
; CHECK-SAME: #[[GT_ATTR:[0-9]+]]
define i32 @caller_no_gt() {
  %r = call i32 @helper_with_gt()
  ret i32 %r
}

; CHECK: attributes #[[GT_ATTR]] = { {{.*}}"fiber-safe-tls"{{.*}} }
