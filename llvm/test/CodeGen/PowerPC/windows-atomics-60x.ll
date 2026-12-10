; REQUIRES: powerpc-registered-target
; RUN: llc -mtriple=powerpcle-pc-windows-msvc -O2 -verify-machineinstrs < %s | FileCheck %s
; RUN: llc -mtriple=powerpcle-pc-windows-msvc -mcpu=601 -O2 -verify-machineinstrs < %s | FileCheck %s
; RUN: llc -mtriple=powerpcle-pc-windows-msvc -mcpu=603 -O2 -verify-machineinstrs < %s | FileCheck %s
; RUN: llc -mtriple=powerpcle-pc-windows-msvc -mcpu=604 -O2 -verify-machineinstrs < %s | FileCheck %s
; RUN: llc -mtriple=powerpcle-pc-windows-msvc -mcpu=750 -O2 -verify-machineinstrs < %s | FileCheck %s

; Pre-ISA-2.00 PowerPC processors (601/603/604/750) do not support lwsync
; (sync L=1) and clear lwarx reservations across intervening sync barriers.
; Verify zero lwsync instructions are emitted and strong cmpxchg places its
; release/seq_cst sync outside the lwarx..stwcx. loop.

define void @fence_rel() {
; CHECK-LABEL: ..fence_rel:
; CHECK-NOT:   lwsync
; CHECK:       sync
; CHECK:       blr
  fence release
  ret void
}

define void @fence_acq() {
; CHECK-LABEL: ..fence_acq:
; CHECK-NOT:   lwsync
; CHECK:       sync
; CHECK:       blr
  fence acquire
  ret void
}

define i32 @atomic_inc(ptr %p) {
; CHECK-LABEL: ..atomic_inc:
; CHECK-NOT:   lwsync
; CHECK:       sync
; CHECK:       lwarx
; CHECK-NOT:   sync
; CHECK:       stwcx.
; CHECK:       isync
; CHECK:       blr
  %r = atomicrmw add ptr %p, i32 1 seq_cst
  ret i32 %r
}

define i32 @atomic_cmpxchg_strong(ptr %p, i32 %old, i32 %new) {
; CHECK-LABEL: ..atomic_cmpxchg_strong:
; CHECK-NOT:   lwsync
; CHECK:       sync
; CHECK:       lwarx
; CHECK-NOT:   sync
; CHECK:       stwcx.
; CHECK:       isync
; CHECK:       blr
  %pair = cmpxchg ptr %p, i32 %old, i32 %new seq_cst seq_cst
  %val = extractvalue { i32, i1 } %pair, 0
  ret i32 %val
}
