; REQUIRES: x86
; RUN: split-file %s %t.dir
; RUN: llvm-as %t.dir/main.ll -o %t.main.obj
; RUN: opt -module-summary %t.dir/main.ll -o %t.main.thin.obj
; RUN: llvm-mc -triple=i686-windows-msvc -filetype=obj %t.dir/eh.s -o %t.eh.obj
; RUN: llvm-mc -triple=i686-windows-msvc -filetype=obj %t.dir/lc.s -o %t.lc.obj
; RUN: llvm-lib /machine:x86 /out:%t.rt.lib %t.eh.obj %t.lc.obj
; RUN: lld-link /machine:x86 /subsystem:native /entry:main /kernel /safeseh /out:%t.full.sys %t.main.obj %t.rt.lib
; RUN: llvm-readobj --coff-load-config %t.full.sys | FileCheck %s
; RUN: lld-link /machine:x86 /subsystem:native /entry:main /kernel /safeseh /out:%t.thin.sys %t.main.thin.obj %t.rt.lib
; RUN: llvm-readobj --coff-load-config %t.thin.sys | FileCheck %s
; RUN: lld-link /machine:x86 /subsystem:native /entry:main /kernel /out:%t.imp.sys %t.main.obj %t.rt.lib
; RUN: llvm-readobj --coff-load-config %t.imp.sys | FileCheck %s

; Under /KERNEL (explicit or implicit SafeSEH) with FullLTO or ThinLTO,
; lld-link must re-check .sxdata contributions AFTER compileBitcodeFiles() and
; pull lazy __load_config_used from its own archive member so SEHandlerTable
; is populated.

; CHECK: LoadConfig [
; CHECK:   SEHandlerCount: 1
; CHECK: ]

;--- main.ll
target datalayout = "e-m:x-p:32:32-p270:32:32-p271:32:32-p272:64:64-i64:64-i128:128-f80:128-n8:16:32-a:0:32-S32"
target triple = "i686-pc-windows-msvc"

declare i32 @_except_handler3(...)
declare void @may_fault()

define dso_local i32 @main() personality ptr @_except_handler3 {
entry:
  invoke void @may_fault()
          to label %done unwind label %cs

cs:
  %c = catchswitch within none [label %catch] unwind to caller

catch:
  %pad = catchpad within %c [ptr @filter]
  catchret from %pad to label %done

done:
  ret i32 0
}

define internal i32 @filter() {
  ret i32 1
}

;--- eh.s
.def @feat.00; .scl 3; .type 0; .endef
.globl @feat.00
@feat.00 = 1
.text
.globl _may_fault
_may_fault:
  ret
.globl __except_handler3
__except_handler3:
  xor %eax, %eax
  ret

;--- lc.s
.def @feat.00; .scl 3; .type 0; .endef
.globl @feat.00
@feat.00 = 1
.section .rdata,"dr"
.p2align 2
.globl __load_config_used
__load_config_used:
  .long 0x48
  .fill 15, 4, 0
  .long ___safe_se_handler_table
  .long ___safe_se_handler_count
