; RUN: opt -passes='early-cse,gvn,licm,newgvn' -S %s | FileCheck %s --check-prefix=OPT
; RUN: llc -mtriple=x86_64-pc-windows-msvc -O2 < %s | FileCheck %s --check-prefix=X64
; RUN: llc -mtriple=i686-pc-windows-msvc -O2 < %s | FileCheck %s --check-prefix=X86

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

; OPT-LABEL: define i32 @test_gt()
; OPT: call align 4 ptr @llvm.threadlocal.address.p0(ptr align 4 @tls_var)
; OPT: call void @bar()
; OPT: call align 4 ptr @llvm.threadlocal.address.p0(ptr align 4 @tls_var)

; X64-LABEL: test_gt:
; X64: movq %gs:88,
; X64: callq bar
; X64: movq %gs:88,

; X86-LABEL: _test_gt:
; X86: movl %fs:__tls_array,
; X86: calll _bar
; X86: movl %fs:__tls_array,
