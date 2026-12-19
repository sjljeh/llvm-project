; REQUIRES: x86-registered-target
; RUN: llvm-as %s -o %t.bc
; RUN: llvm-nm %t.bc | FileCheck %s

; RecordStreamer must override
; emitCOFFSafeSEH to record a symbol reference for module inline-asm `.safeseh`
; directives so LTO does not internalize or dead-strip the handler symbol.

target datalayout = "e-m:x-p:32:32-p270:32:32-p271:32:32-p272:64:64-i64:64-i128:128-f80:128-n8:16:32-a:0:32-S32"
target triple = "i686-pc-windows-msvc"

module asm ".safeseh _ext_lto_h"

define dso_local i32 @main() {
  ret i32 0
}

; CHECK: U _ext_lto_h
