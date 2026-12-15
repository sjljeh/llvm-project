; REQUIRES: x86

; Verify that symbol names registered by BitcodeFile::parseLazy() remain valid
; after the bitcode file's lto::InputFile is extracted and moved into LTO.

; RUN: rm -rf %t.dir
; RUN: split-file %s %t.dir
; RUN: llc -filetype=obj %t.dir/main.ll -o %t.dir/main.obj
; RUN: llvm-as %t.dir/lazy.ll -o %t.dir/lazy.bc

; RUN: lld-link /out:%t.exe /entry:main /opt:noref /opt:lldlto=0 /lldmap:%t.map \
; RUN:   %t.dir/main.obj -start-lib %t.dir/lazy.bc -end-lib
; RUN: FileCheck %s < %t.map

; CHECK-DAG: main
; CHECK-DAG: helper_used
; CHECK-DAG: helper_extra

#--- main.ll
target datalayout = "e-m:w-i64:64-f80:128-n8:16:32:64-S128"
target triple = "x86_64-pc-windows-msvc"

declare i32 @helper_used()

define i32 @main() {
  %r = call i32 @helper_used()
  ret i32 %r
}

#--- lazy.ll
target datalayout = "e-m:w-i64:64-f80:128-n8:16:32:64-S128"
target triple = "x86_64-pc-windows-msvc"

define i32 @helper_used() {
  ret i32 42
}

define i32 @helper_extra() {
  ret i32 7
}
