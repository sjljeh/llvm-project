; RUN: llc -mtriple=alpha64-pc-windows-msvc -O2 -verify-machineinstrs < %s | FileCheck %s

target datalayout = "e-m:w-p:64:64-p270:32:32-p271:32:32-p272:64:64-i64:64-i128:128-f64:64-n64-S128"
target triple = "alpha64-pc-windows-msvc"

%struct.PtrPair = type { ptr addrspace(270), ptr addrspace(271) }

; Signed 32-bit pointer (__ptr32 __sptr, addrspace 270) is 4 bytes in memory
; and sign-extended via ldl on load.
define ptr @load_sptr32(ptr %pp) {
; CHECK-LABEL: load_sptr32:
; CHECK:       ldl $0,0($16)
; CHECK-NOT:   ldq
; CHECK:       ret
  %p32 = load ptr addrspace(270), ptr %pp, align 4
  %p64 = addrspacecast ptr addrspace(270) %p32 to ptr
  ret ptr %p64
}

; Unsigned 32-bit pointer (__ptr32 __uptr, addrspace 271) is 4 bytes in memory
; and zero-extended via ldl + zapnot 15 on load.
define ptr @load_uptr32(ptr %pp) {
; CHECK-LABEL: load_uptr32:
; CHECK:       ldl $0,0($16)
; CHECK:       zapnot $0,15,$0
; CHECK:       ret
  %p32 = load ptr addrspace(271), ptr %pp, align 4
  %p64 = addrspacecast ptr addrspace(271) %p32 to ptr
  ret ptr %p64
}

; Storing a 32-bit pointer uses 4-byte stl, and a pair of __ptr32 fields
; occupies 8 bytes (second field at offset 4).
define void @store_pair(ptr %pair, ptr %a, ptr %b) {
; CHECK-LABEL: store_pair:
; CHECK:       stl $17,0($16)
; CHECK:       stl $18,4($16)
; CHECK:       ret
  %a32 = addrspacecast ptr %a to ptr addrspace(270)
  %b32 = addrspacecast ptr %b to ptr addrspace(271)
  %f0 = getelementptr inbounds %struct.PtrPair, ptr %pair, i64 0, i32 0
  %f1 = getelementptr inbounds %struct.PtrPair, ptr %pair, i64 0, i32 1
  store ptr addrspace(270) %a32, ptr %f0, align 4
  store ptr addrspace(271) %b32, ptr %f1, align 4
  ret void
}
