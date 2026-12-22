; RUN: llc -mtriple=x86_64-pc-windows-msvc < %s | FileCheck %s --check-prefix=X64
; RUN: llc -mtriple=i686-pc-windows-msvc < %s | FileCheck %s --check-prefix=X86

define dso_local void @suppressed_fn() #0 {
  ret void
}

define internal void @static_suppressed() #0 {
  ret void
}

define dso_local x86_stdcallcc void @stdcall_suppressed(i32 %x) #0 {
  ret void
}

define dso_local void @"?cpp_suppressed@@YAXXZ"() #0 {
  ret void
}

declare void @decl_only_suppressed() #0

attributes #0 = { "guard_suppress" }

; X64: .section .drectve,"yni"
; X64: .ascii " /GUARDSYM:suppressed_fn,S"
; X64: .ascii " /GUARDSYM:static_suppressed,S"
; X64: .ascii " /GUARDSYM:stdcall_suppressed,S"
; X64: .ascii " /GUARDSYM:\"?cpp_suppressed@@YAXXZ\",S"
; X64-NOT: decl_only_suppressed

; X86: .section .drectve,"yni"
; X86: .ascii " /GUARDSYM:_suppressed_fn,S"
; X86: .ascii " /GUARDSYM:_static_suppressed,S"
; X86: .ascii " /GUARDSYM:_stdcall_suppressed@4,S"
; X86: .ascii " /GUARDSYM:\"?cpp_suppressed@@YAXXZ\",S"
; X86-NOT: decl_only_suppressed
