; RUN: opt -passes='lower-trapping-eh,vector-combine' -S < %s | FileCheck %s

; Under asynchronous EH, VectorCombine::scalarizeLoad must NOT
; scalarize a potentially faulting vector load (which previously dropped faults
; on unused lanes, sunk the load across faults, AND entered an infinite loop in
; scalarizeLoadExtract because isInstructionTriviallyDead(LI) is false).

target datalayout = "e-m:w-p270:32:32-p271:32:32-p272:64:64-i64:64-i128:128-f80:128-n8:16:32:64-S128"
target triple = "x86_64-pc-windows-msvc"

define i32 @test_scalarize_load_extract(ptr %p) "async-exceptions" {
entry:
  %v = load <4 x i32>, ptr %p, align 16
  %e = extractelement <4 x i32> %v, i32 0
  ret i32 %e
}

; CHECK-LABEL: define i32 @test_scalarize_load_extract(
; CHECK: %v = call <4 x i32> @llvm.trapping.load.v4i32.p0(ptr align 16 %p)
; CHECK: %e = extractelement <4 x i32> %v, i32 0
; CHECK: ret i32 %e
