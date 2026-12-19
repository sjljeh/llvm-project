; REQUIRES: x86
; RUN: split-file %s %t.dir
; RUN: llvm-as %t.dir/a.ll -o %t.a.obj
; RUN: llvm-as %t.dir/b.ll -o %t.b.obj
; RUN: llvm-mc -triple=i686-windows-msvc -filetype=obj %t.dir/lc.s -o %t.lc.obj
; RUN: lld-link /machine:x86 /subsystem:console /entry:main /safeseh /out:%t.full.exe %t.a.obj %t.b.obj %t.lc.obj
; RUN: llvm-readobj --coff-load-config %t.full.exe | FileCheck %s
; RUN: opt -module-summary %t.dir/a.ll -o %t.a.thin.obj
; RUN: opt -module-summary %t.dir/b.ll -o %t.b.thin.obj
; RUN: lld-link /machine:x86 /subsystem:console /entry:main /safeseh /out:%t.thin.exe %t.a.thin.obj %t.b.thin.obj %t.lc.obj
; RUN: llvm-readobj --coff-load-config %t.thin.exe | FileCheck %s

; Module inline-asm `.safeseh _ext_lto_h` in TU A
; referencing a handler defined in TU B must survive both FullLTO and ThinLTO
; and appear in SEHandlerTable.

; CHECK: LoadConfig [
; CHECK:   SEHandlerCount: 1
; CHECK: ]

;--- a.ll
target datalayout = "e-m:x-p:32:32-p270:32:32-p271:32:32-p272:64:64-i64:64-i128:128-f80:128-n8:16:32-a:0:32-S32"
target triple = "i686-pc-windows-msvc"

module asm ".safeseh _ext_lto_h"

define dso_local i32 @main() {
  ret i32 0
}

;--- b.ll
target datalayout = "e-m:x-p:32:32-p270:32:32-p271:32:32-p272:64:64-i64:64-i128:128-f80:128-n8:16:32-a:0:32-S32"
target triple = "i686-pc-windows-msvc"

define dso_local i32 @ext_lto_h() noinline {
  ret i32 1
}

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
