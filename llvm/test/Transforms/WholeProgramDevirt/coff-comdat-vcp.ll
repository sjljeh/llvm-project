; REQUIRES: x86-registered-target
; RUN: opt -S -passes="wholeprogramdevirt,internalize,globalopt" -internalize-public-api-list=call_vcp,use_vt -whole-program-visibility %s | FileCheck %s
; RUN: opt -S -passes="wholeprogramdevirt,internalize,globalopt" -internalize-public-api-list=call_vcp,use_vt -whole-program-visibility %s | llc -mtriple=x86_64-pc-windows-msvc -o - | FileCheck %s --check-prefix=ASM

; Regression test for GH #87503:
; WholeProgramDevirt virtual constant propagation appends bytes after the vtable
; (empty Before.Bytes) and replaces the vtable with a private unnamed global
; plus a zero-offset alias carrying the COMDAT leader name. After
; internalization, GlobalOpt must transfer the leader name and internal linkage
; to the private global rather than erasing the alias and leaving a leaderless
; COFF COMDAT.

target datalayout = "e-m:w-p270:32:32-p271:32:32-p272:64:64-i64:64-i128:128-f80:128-n8:16:32:64-S128"
target triple = "x86_64-pc-windows-msvc"

$vt1 = comdat any
$vt2 = comdat any

; CHECK: $vt1 = comdat nodeduplicate
; CHECK: $vt2 = comdat nodeduplicate
; CHECK: @vt1 = internal constant { [0 x i8], [4 x ptr], [4 x i8] } {{.*}}, comdat
; CHECK: @vt2 = internal constant { [0 x i8], [3 x ptr], [4 x i8] } {{.*}}, comdat
; CHECK-NOT: alias

@vt1 = linkonce_odr constant [4 x ptr] [
  ptr null,
  ptr @vf0i1,
  ptr @vf1i1,
  ptr @vf1i32
], comdat, !type !1

@vt2 = linkonce_odr constant [3 x ptr] [
  ptr @vf1i1,
  ptr @vf0i1,
  ptr @vf2i32
], comdat, !type !0

define i1 @vf0i1(ptr %this) readnone {
  ret i1 0
}

define i1 @vf1i1(ptr %this) readnone {
  ret i1 1
}

define i32 @vf1i32(ptr %this) readnone {
  ret i32 3
}

define i32 @vf2i32(ptr %this) readnone {
  ret i32 4
}

define i32 @call_vcp(ptr %obj) {
  %vtable = load ptr, ptr %obj
  %p = call i1 @llvm.type.test(ptr %vtable, metadata !"typeid")
  call void @llvm.assume(i1 %p)
  %fptrptr = getelementptr [3 x ptr], ptr %vtable, i32 0, i32 2
  %fptr = load ptr, ptr %fptrptr
  %result = call i32 %fptr(ptr %obj)
  ret i32 %result
}

define ptr @use_vt(i1 %c) {
  %r = select i1 %c, ptr @vt1, ptr @vt2
  ret ptr %r
}

declare i1 @llvm.type.test(ptr, metadata)
declare void @llvm.assume(i1)

!0 = !{i32 0, !"typeid"}
!1 = !{i32 8, !"typeid"}

; ASM: .section .rdata,"dr",one_only,vt1
; ASM: .section .rdata,"dr",one_only,vt2
