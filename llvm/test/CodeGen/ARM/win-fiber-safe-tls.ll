; RUN: llc -mtriple=thumbv7a-pc-windows-msvc -O2 < %s | FileCheck %s

@tls_var = dso_local thread_local global i32 0, align 4

declare void @bar()
declare ptr @llvm.threadlocal.address.p0(ptr)

define i32 @test_gt() "fiber-safe-tls" {
entry:
  %p1 = call align 4 ptr @llvm.threadlocal.address.p0(ptr align 4 @tls_var)
  %a = load i32, ptr %p1, align 4
  call void @bar()
  %p2 = call align 4 ptr @llvm.threadlocal.address.p0(ptr align 4 @tls_var)
  %b = load i32, ptr %p2, align 4
  %sum = add i32 %a, %b
  ret i32 %sum
}

; CHECK-LABEL: test_gt:
; CHECK: mrc p15, #0, {{r[0-9]+}}, c13, c0, #2
; CHECK: bl bar
; CHECK: mrc p15, #0, {{r[0-9]+}}, c13, c0, #2
