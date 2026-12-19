; RUN: opt -passes='lower-trapping-eh,ipsccp,instcombine,simplifycfg' -S < %s | FileCheck %s

; When a non-/EHa TU is linked in Full LTO
; with an /EHa TU (module carries eh-asynch=1), functions from the non-/EHa TU
; lack the null_pointer_is_valid attribute. Passing null across TUs must NOT
; fold load/store of ptr null to unreachable/poison!

define internal i32 @crash_read(ptr %p) noinline {
entry:
  %v = load i32, ptr %p, align 4
  ret i32 %v
}

define internal void @crash_write(ptr %p) noinline {
entry:
  store i32 42, ptr %p, align 4
  ret void
}

define i32 @caller() "async-exceptions" null_pointer_is_valid {
entry:
  %r = call i32 @crash_read(ptr null)
  call void @crash_write(ptr null)
  ret i32 %r
}

!llvm.module.flags = !{!0}
!0 = !{i32 2, !"eh-asynch", i32 1}

; CHECK-LABEL: define internal i32 @crash_read(
; CHECK-NOT: unreachable
; CHECK: call i32 @llvm.trapping.load.i32.p0(ptr align 4 null)

; CHECK-LABEL: define internal void @crash_write(
; CHECK-NOT: unreachable
; CHECK: call void @llvm.trapping.store.i32.p0(i32 42, ptr align 4 null)
