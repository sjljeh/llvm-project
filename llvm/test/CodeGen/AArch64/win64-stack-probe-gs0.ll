; RUN: llc -mtriple=aarch64-windows-msvc < %s | FileCheck %s

declare void @use(ptr)

; With /Gs0 ("stack-probe-size"="0"), any non-zero stack allocation must probe.
define void @small_alloc_gs0() "stack-probe-size"="0" {
; CHECK-LABEL: small_alloc_gs0:
; CHECK:       bl __chkstk
; CHECK:       ret
  %buf = alloca [32 x i8], align 16
  call void @use(ptr %buf)
  ret void
}

; Zero stack allocation should not emit a stack probe even with /Gs0.
define void @empty_gs0() "stack-probe-size"="0" {
; CHECK-LABEL: empty_gs0:
; CHECK-NOT:   __chkstk
; CHECK:       ret
  ret void
}

; "no-stack-arg-probe" suppresses probing even when stack-probe-size is 0.
define void @small_alloc_no_probe() "stack-probe-size"="0" "no-stack-arg-probe" {
; CHECK-LABEL: small_alloc_no_probe:
; CHECK-NOT:   __chkstk
; CHECK:       ret
  %buf = alloca [32 x i8], align 16
  call void @use(ptr %buf)
  ret void
}

; Functions without a per-function "stack-probe-size" attribute (such as
; compiler-synthesized thunks) must also honor module flag "stack-probe-size" = 0.
define void @small_alloc_module_flag_gs0() {
; CHECK-LABEL: small_alloc_module_flag_gs0:
; CHECK:       bl __chkstk
; CHECK:       ret
  %buf = alloca [32 x i8], align 16
  call void @use(ptr %buf)
  ret void
}

!llvm.module.flags = !{!0}
!0 = !{i32 1, !"stack-probe-size", i32 0}
