; REQUIRES: x86
; RUN: split-file %s %t.dir
; RUN: llvm-as %t.dir/tu1.ll -o %t.tu1.obj
; RUN: llvm-as %t.dir/tu2.ll -o %t.tu2.obj
; RUN: lld-link /machine:x64 /subsystem:console /entry:main /opt:lldlto=2 /out:%t.exe %t.tu1.obj %t.tu2.obj
; RUN: llvm-objdump -d --no-show-raw-insn %t.exe | FileCheck %s

; Mixed-mode Full LTO linking non-/EHa TU1 with /EHa TU2
; (eh-asynch=1) must NOT fold crash_read(null)/crash_write(null) into
; unreachable/nop/int3.

; CHECK-LABEL: Disassembly of section .text:
; CHECK-NOT: ud2
; CHECK: movl 0x0
; CHECK: movl $0x2a, 0x0

;--- tu1.ll
target datalayout = "e-m:w-p270:32:32-p271:32:32-p272:64:64-i64:64-i128:128-f80:128-n8:16:32:64-S128"
target triple = "x86_64-pc-windows-msvc"

define dso_local i32 @crash_read(ptr %p) noinline {
entry:
  %v = load i32, ptr %p, align 4
  ret i32 %v
}

define dso_local void @crash_write(ptr %p) noinline {
entry:
  store i32 42, ptr %p, align 4
  ret void
}

;--- tu2.ll
target datalayout = "e-m:w-p270:32:32-p271:32:32-p272:64:64-i64:64-i128:128-f80:128-n8:16:32:64-S128"
target triple = "x86_64-pc-windows-msvc"

declare dso_local i32 @crash_read(ptr)
declare dso_local void @crash_write(ptr)

define dso_local i32 @main() "async-exceptions" null_pointer_is_valid {
entry:
  %r = call i32 @crash_read(ptr null)
  call void @crash_write(ptr null)
  ret i32 %r
}

!llvm.module.flags = !{!0}
!0 = !{i32 2, !"eh-asynch", i32 1}
