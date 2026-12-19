; RUN: llc -mtriple=x86_64-pc-windows-msvc -O2 < %s | FileCheck %s --check-prefix=X64
; RUN: llc -mtriple=thumbv7a-pc-windows-msvc -O2 < %s | FileCheck %s --check-prefix=ARM32

; When stack realignment requires MaxAlign >= 4096,
; X86-64 and ARM32 must include the realignment slack (MaxAlign - StackAlign)
; in the __chkstk stack probe size (matching AArch64's NumBytes + RealignmentPadding),
; so post-prologue `andq $-MaxAlign, %rsp` / `bic` cannot skip past the 4 KiB
; guard page without probing.

declare void @use(ptr)

define i8 @leaf_realign_4096() {
entry:
  %buf = alloca i8, align 4096
  store volatile i8 1, ptr %buf, align 4096
  %v = load volatile i8, ptr %buf, align 4096
  ret i8 %v
}

define void @realign_8192() {
entry:
  %buf = alloca i8, align 8192
  call void @use(ptr %buf)
  ret void
}

; On x86-64, leaf_realign_4096 has NumBytes=4080 plus up to 4080B realignment
; slack from `andq $-4096, %rsp`; __chkstk must probe > 4096 bytes (~8160),
; not just 4080!
; X64-LABEL: leaf_realign_4096:
; X64: movl ${{[5-9][0-9][0-9][0-9]|[1-9][0-9][0-9][0-9][0-9]+}}, %eax
; X64: callq __chkstk
; X64-LABEL: realign_8192:

; On ARM32, leaf_realign_4096 must probe > 4096 bytes (> 1024 words) via
; __chkstk (not skip __chkstk completely!), and realign_8192 must probe
; > 8192 bytes (> 2048 words, not just 2044 words).
; ARM32-LABEL: leaf_realign_4096:
; ARM32: movw r4, #{{[1-9][0-9][0-9][0-9]+}}
; ARM32: bl __chkstk

; ARM32-LABEL: realign_8192:
; ARM32: movw r4, #{{[3-9][0-9][0-9][0-9]+}}
; ARM32: bl __chkstk
