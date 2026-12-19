; REQUIRES: x86-registered-target, aarch64-registered-target, arm-registered-target
; RUN: llc -mtriple=x86_64-pc-windows-msvc < %s | FileCheck %s --check-prefix=X64
; RUN: llc -mtriple=aarch64-pc-windows-msvc < %s | FileCheck %s --check-prefix=ARM64
; RUN: llc -mtriple=thumbv7-pc-windows-msvc < %s | FileCheck %s --check-prefix=ARM32

; Even for raw IR whose catchpad catch-object alloca carries an alignment
; greater than the target stack alignment (e.g. align 64), FunctionLoweringInfo
; must cap the fixed WinEH catch object alignment to the target stack alignment
; so the backend does not trigger pointless dynamic stack realignment for an
; unrealigned EstablisherFrame catch slot.

%rtti.TypeDescriptor = type { ptr, ptr, [8 x i8] }
@"??_R0H@8" = linkonce_odr global %rtti.TypeDescriptor zeroinitializer

declare i32 @__CxxFrameHandler3(...)
declare void @may_throw()
declare void @sink(ptr)

define void @raw_overaligned_catchobj() personality ptr @__CxxFrameHandler3 {
; X64-LABEL: raw_overaligned_catchobj:
; X64-NOT: andq $-64, %rsp
; X64: retq
;
; ARM64-LABEL: raw_overaligned_catchobj:
; ARM64-NOT: and sp, {{.*}}, #0xffffffffffffffc0
; ARM64: ret
;
; ARM32-LABEL: raw_overaligned_catchobj:
; ARM32-NOT: bfc {{.*}}, #0, #6
; ARM32: pop
entry:
  %e = alloca [64 x i8], align 64
  invoke void @may_throw()
          to label %exit unwind label %catch.dispatch

catch.dispatch:
  %cs = catchswitch within none [label %catch] unwind to caller

catch:
  %cp = catchpad within %cs [ptr @"??_R0H@8", i32 0, ptr %e]
  call void @sink(ptr %e) [ "funclet"(token %cp) ]
  catchret from %cp to label %exit

exit:
  ret void
}
