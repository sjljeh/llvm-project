; RUN: llc -mtriple=riscv64-pc-windows-msvc -verify-machineinstrs < %s | FileCheck %s
; RUN: llc -mtriple=riscv64-pc-windows-msvc -O0 -verify-machineinstrs < %s | FileCheck %s --check-prefix=CHECK-O0

; Verify Windows __ptr32 __sptr (addrspace 270, sign-extend) and __ptr32 __uptr
; (addrspace 271, zero-extend) lowering for atomics, memory intrinsics,
; prefetches, and indirect/tail function pointer calls.

declare void @llvm.memcpy.p270.p270.i64(ptr addrspace(270), ptr addrspace(270), i64, i1)
declare void @llvm.memmove.p271.p271.i64(ptr addrspace(271), ptr addrspace(271), i64, i1)
declare void @llvm.memset.p270.i64(ptr addrspace(270), i8, i64, i1)
declare void @llvm.prefetch.p270(ptr addrspace(270), i32 immarg, i32 immarg, i32 immarg)

define dso_local i32 @atomic_load_sptr(ptr addrspace(270) %p) {
; CHECK-LABEL: atomic_load_sptr:
; CHECK:       sext.w [[P:[a-z0-9]+]], a0
; CHECK:       lw a0, 0([[P]])
; CHECK-O0-LABEL: atomic_load_sptr:
  %v = load atomic i32, ptr addrspace(270) %p seq_cst, align 4
  ret i32 %v
}

define dso_local void @atomic_store_uptr(ptr addrspace(271) %p, i32 %v) {
; CHECK-LABEL: atomic_store_uptr:
; CHECK:       zext.w [[P:[a-z0-9]+]], a0
; CHECK:       sw a1, 0([[P]])
; CHECK-O0-LABEL: atomic_store_uptr:
  store atomic i32 %v, ptr addrspace(271) %p seq_cst, align 4
  ret void
}

define dso_local i32 @atomic_rmw_sptr(ptr addrspace(270) %p, i32 %v) {
; CHECK-LABEL: atomic_rmw_sptr:
; CHECK:       sext.w [[P:[a-z0-9]+]], a0
; CHECK:       amoadd.w.aqrl a0, a1, ([[P]])
; CHECK-O0-LABEL: atomic_rmw_sptr:
  %r = atomicrmw add ptr addrspace(270) %p, i32 %v seq_cst, align 4
  ret i32 %r
}

define dso_local i8 @atomic_rmw_i8_uptr(ptr addrspace(271) %p, i8 %v) {
; CHECK-LABEL: atomic_rmw_i8_uptr:
; CHECK:       srliw [[P:[a-z0-9]+]], a0, 2
; CHECK:       slli [[P]], [[P]], 2
; CHECK:       lr.w.aqrl
; CHECK-O0-LABEL: atomic_rmw_i8_uptr:
  %r = atomicrmw add ptr addrspace(271) %p, i8 %v seq_cst, align 1
  ret i8 %r
}

define dso_local i64 @atomic_cmpxchg_uptr(ptr addrspace(271) %p, i64 %cmp, i64 %new) {
; CHECK-LABEL: atomic_cmpxchg_uptr:
; CHECK:       zext.w
; CHECK:       lr.d.aqrl
; CHECK-O0-LABEL: atomic_cmpxchg_uptr:
  %pair = cmpxchg ptr addrspace(271) %p, i64 %cmp, i64 %new seq_cst seq_cst
  %old = extractvalue { i64, i1 } %pair, 0
  ret i64 %old
}

define dso_local void @memcpy_large_sptr(ptr addrspace(270) %dst, ptr addrspace(270) %src) {
; CHECK-LABEL: memcpy_large_sptr:
; CHECK-DAG:   sext.w a0, a0
; CHECK-DAG:   sext.w a1, a1
; CHECK:       li a2, 512
; CHECK:       call memcpy
; CHECK-O0-LABEL: memcpy_large_sptr:
  call void @llvm.memcpy.p270.p270.i64(ptr addrspace(270) align 8 %dst, ptr addrspace(270) align 8 %src, i64 512, i1 false)
  ret void
}

define dso_local void @memmove_large_uptr(ptr addrspace(271) %dst, ptr addrspace(271) %src) {
; CHECK-LABEL: memmove_large_uptr:
; CHECK-DAG:   zext.w a0, a0
; CHECK-DAG:   zext.w a1, a1
; CHECK:       li a2, 512
; CHECK:       call memmove
; CHECK-O0-LABEL: memmove_large_uptr:
  call void @llvm.memmove.p271.p271.i64(ptr addrspace(271) align 8 %dst, ptr addrspace(271) align 8 %src, i64 512, i1 false)
  ret void
}

define dso_local void @memset_large_sptr(ptr addrspace(270) %dst, i8 %val) {
; CHECK-LABEL: memset_large_sptr:
; CHECK:       sext.w a0, a0
; CHECK:       li a2, 512
; CHECK:       call memset
; CHECK-O0-LABEL: memset_large_sptr:
  call void @llvm.memset.p270.i64(ptr addrspace(270) align 8 %dst, i8 %val, i64 512, i1 false)
  ret void
}

define dso_local void @prefetch_sptr(ptr addrspace(270) %p) {
; CHECK-LABEL: prefetch_sptr:
; CHECK:       sext.w [[P:[a-z0-9]+]], a0
; CHECK:       prefetch.r 0([[P]])
; CHECK-O0-LABEL: prefetch_sptr:
  call void @llvm.prefetch.p270(ptr addrspace(270) %p, i32 0, i32 3, i32 1)
  ret void
}

define dso_local i32 @tail_call_fn_sptr(ptr addrspace(270) %fn, i32 %x) {
; CHECK-LABEL: tail_call_fn_sptr:
; CHECK:       sext.w [[T:[a-z0-9]+]], a0
; CHECK:       mv a0, a1
; CHECK:       jr [[T]]
; CHECK-O0-LABEL: tail_call_fn_sptr:
  %r = tail call addrspace(270) i32 %fn(i32 %x)
  ret i32 %r
}

define dso_local i32 @call_fn_uptr(ptr addrspace(271) %fn, i32 %x) {
; CHECK-LABEL: call_fn_uptr:
; CHECK:       zext.w [[T:[a-z0-9]+]], a0
; CHECK:       mv a0, a1
; CHECK:       jalr [[T]]
; CHECK-O0-LABEL: call_fn_uptr:
  %r = call addrspace(271) i32 %fn(i32 %x)
  %r2 = add i32 %r, 1
  ret i32 %r2
}
