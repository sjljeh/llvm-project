; RUN: llc -mtriple=riscv64-pc-windows-msvc -verify-machineinstrs < %s | FileCheck %s
; RUN: llc -mtriple=riscv64-pc-windows-msvc -mattr=+c -verify-machineinstrs < %s | FileCheck %s
; RUN: llc -mtriple=riscv64-w64-windows-gnu -verify-machineinstrs < %s | FileCheck %s

; Windows RISC-V probes stack allocations of at least one page through
; __chkstk: the size in bytes is passed in t1 and the routine is called with
; t0 as the link register. __chkstk probes and performs the allocation.

declare void @use(ptr)

define void @small() nounwind {
; CHECK-LABEL: small:
; CHECK-NOT:   __chkstk
; CHECK:       ret
  %a = alloca [3000 x i8]
  call void @use(ptr %a)
  ret void
}

define void @large() nounwind {
; CHECK-LABEL: large:
; CHECK:       call t0, __chkstk
; CHECK:       ret
  %a = alloca [8192 x i8]
  call void @use(ptr %a)
  ret void
}

define void @large_uwtable() uwtable {
; CHECK-LABEL: large_uwtable:
; CHECK:       call t0, __chkstk
; CHECK:       ret
  %a = alloca [8192 x i8]
  call void @use(ptr %a)
  ret void
}

define void @no_probe() nounwind "no-stack-arg-probe" {
; CHECK-LABEL: no_probe:
; CHECK-NOT:   __chkstk
; CHECK:       ret
  %a = alloca [8192 x i8]
  call void @use(ptr %a)
  ret void
}

define void @larger_probe_size() nounwind "stack-probe-size"="16384" {
; CHECK-LABEL: larger_probe_size:
; CHECK-NOT:   __chkstk
; CHECK:       ret
  %a = alloca [8192 x i8]
  call void @use(ptr %a)
  ret void
}

define void @dynamic(i64 %n) nounwind {
; CHECK-LABEL: dynamic:
; CHECK:       call t0, __chkstk
; CHECK:       mv {{[a-z0-9]+}}, sp
; CHECK:       ret
  %a = alloca i8, i64 %n
  call void @use(ptr %a)
  ret void
}

define void @dynamic_no_probe(i64 %n) nounwind "no-stack-arg-probe" {
; CHECK-LABEL: dynamic_no_probe:
; CHECK-NOT:   __chkstk
; CHECK:       ret
  %a = alloca i8, i64 %n
  call void @use(ptr %a)
  ret void
}

; Frames in [4096, 6112] bytes must not bypass __chkstk via split SP adjustments.
define void @split_4200() nounwind {
; CHECK-LABEL: split_4200:
; CHECK:       call t0, __chkstk
; CHECK:       ret
  %a = alloca [4200 x i8]
  call void @use(ptr %a)
  ret void
}

; /Gs0 sets stack-probe-size=0, which clamps to stack alignment without asserting.
define void @gs0() nounwind "stack-probe-size"="0" {
; CHECK-LABEL: gs0:
; CHECK:       call t0, __chkstk
; CHECK:       ret
  %a = alloca [64 x i8]
  call void @use(ptr %a)
  ret void
}

; Stack realignment exceeding the probe size must probe via __chkstk.
define void @realign_8192() nounwind {
; CHECK-LABEL: realign_8192:
; CHECK:       call t0, __chkstk
; CHECK:       ret
  %a = alloca [64 x i8], align 8192
  call void @use(ptr %a)
  ret void
}

; Over-aligned dynamic allocas must include alignment padding in __chkstk.
define void @dynamic_overaligned(i64 %n) nounwind {
; CHECK-LABEL: dynamic_overaligned:
; CHECK:       and [[NEWSP:[a-z0-9]+]], {{[a-z0-9]+}}, {{[a-z0-9]+}}
; CHECK:       sub {{[a-z0-9]+}}, sp, [[NEWSP]]
; CHECK:       call t0, __chkstk
; CHECK-NEXT:  mv {{[a-z0-9]+}}, sp
; CHECK:       call use
; CHECK:       ret
  %a = alloca i8, i64 %n, align 8192
  call void @use(ptr %a)
  ret void
}

; Large outgoing stack arguments with an unreserved call frame must call
; __chkstk without clobbering live values in t0/t1.
define void @large_call_args(i64 %n, ptr %fn, i64 %x) nounwind "stack-probe-size"="64" {
; CHECK-LABEL: large_call_args:
; CHECK:       call t0, __chkstk
; CHECK:       call t0, __chkstk
; CHECK:       jalr
; CHECK:       ret
  %dyn = alloca i8, i64 %n
  call void @use(ptr %dyn)
  call void %fn(i64 %x, i64 %x, i64 %x, i64 %x, i64 %x, i64 %x, i64 %x, i64 %x,
                i64 %x, i64 %x, i64 %x, i64 %x, i64 %x, i64 %x, i64 %x, i64 %x)
  ret void
}
