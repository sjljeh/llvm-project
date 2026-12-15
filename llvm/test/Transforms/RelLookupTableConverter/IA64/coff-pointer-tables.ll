; REQUIRES: ia64-registered-target
; RUN: opt -mtriple=ia64-pc-windows-msvc -relocation-model=pic -passes=rel-lookup-table-converter -S < %s | FileCheck %s --check-prefix=COFF
; RUN: opt -mtriple=ia64-unknown-linux-gnu -relocation-model=pic -passes=rel-lookup-table-converter -S < %s | FileCheck %s --check-prefix=ELF
; RUN: opt -mtriple=ia64-pc-windows-msvc -relocation-model=pic -passes=rel-lookup-table-converter -S < %s | llc -mtriple=ia64-pc-windows-msvc -filetype=obj -o %t.obj

; IA-64 COFF has no relocation for an arbitrary 32-bit symbol difference.
; Keep an absolute pointer table, rather than relying on a runtime workaround.
target datalayout = "e-p:64:64-i64:64-i128:128-n64-S128"

@a = private unnamed_addr constant [4 x i8] c"one\00"
@b = private unnamed_addr constant [4 x i8] c"two\00"
@c = private unnamed_addr constant [6 x i8] c"three\00"
@table = internal unnamed_addr constant [3 x ptr] [ptr @a, ptr @b, ptr @c], align 8

; COFF: @table = internal unnamed_addr constant [3 x ptr]
; COFF-NOT: @table.rel
; ELF: @table.rel = internal unnamed_addr constant [3 x i32]

define ptr @lookup(i64 %index) {
  %p = getelementptr inbounds [3 x ptr], ptr @table, i64 0, i64 %index
  %value = load ptr, ptr %p, align 8
  ret ptr %value
}
