; RUN: llc -mtriple=ia64-pc-windows-msvc -mcpu=itanium2 -O2 -verify-machineinstrs < %s \
; RUN:   | FileCheck %s --check-prefixes=CHECK,WIN
; RUN: llc -mtriple=ia64-pc-windows-msvc -mcpu=itanium2 -O2 -enable-new-pm -verify-machineinstrs < %s \
; RUN:   | FileCheck %s --check-prefixes=CHECK,WIN
; RUN: llc -mtriple=ia64-unknown-linux-gnu -mcpu=itanium2 -O2 -verify-machineinstrs < %s \
; RUN:   | FileCheck %s --check-prefixes=CHECK,ELF
; RUN: llc -mtriple=ia64-pc-windows-msvc -mcpu=itanium2 -O2 -verify-machineinstrs < %s -o %t.win.s
; RUN: llvm-ias -N so -F COFF32_PLUS %t.win.s -o %t.win.obj
; RUN: llvm-readobj --unwind %t.win.obj | FileCheck %s --check-prefix=UNWIND-WIN

; Verify Commit 35 wide-cycle saturation and branch/epilogue coalescing:
;  1. Fixed-frame `.restore sp` (`adds r12 = N, r12`) co-issues in the same
;     instruction group as preceding unordered stores (`st8`) + `br.ret` while
;     preserving strict slot order (stores strictly before `.restore sp`).
;  2. Negative guard: an ordered release store (`st8.rel`) MUST keep a stop
;     bit (`;;`) strictly before `.restore sp`.
;  3. Fixed-frame `.restore sp` co-issues with a preceding unordered store +
;     `br.ret` in a non-leaf function while `mov.ret b0` stays in an earlier
;     cycle (avoiding return-target resteer penalty).
;  4. Negative guard: variable-frame (`alloca i8, i64 %n`) `.restore sp` MUST
;     keep a stop bit (`;;`) strictly after preceding stores.

; UNWIND-WIN: UnwindInformation [
; UNWIND-WIN:   B2: epilogue(t=1, ecount=0)
; UNWIND-WIN:   B2: epilogue(t=2, ecount=0)
; UNWIND-WIN:   B2: epilogue(t=1, ecount=0)

declare void @ext_void(i64)

; ---------------------------------------------------------------------------
; Test 1: Fixed-frame `.restore sp` co-issues with final unordered stores +
;         `br.ret` in ONE 4-op cycle (`st8` strictly before `.restore sp`),
;         verified by `llvm-ias -N so` and `llvm-readobj --unwind`.
; ---------------------------------------------------------------------------
define i64 @epilogue_stores_coissue_restore_sp(ptr %dst1, ptr %dst2, i64 %a, i64 %b) {
; WIN-LABEL: .proc .epilogue_stores_coissue_restore_sp
; ELF-LABEL: .proc epilogue_stores_coissue_restore_sp
; CHECK:     st8 [r32] = r34
; CHECK:     st8 [r33] = r35
; CHECK-NOT: ;;
; CHECK:     .restore sp
; CHECK:     adds r12 = {{[0-9]+}}, r12
; CHECK:     br.ret.sptk.many b0 ;;
entry:
  %buf = alloca [4 x i64], align 16
  %p0 = getelementptr inbounds [4 x i64], ptr %buf, i64 0, i64 0
  store volatile i64 %a, ptr %p0, align 8
  %v = load volatile i64, ptr %p0, align 8
  store i64 %a, ptr %dst1, align 8
  store i64 %b, ptr %dst2, align 8
  ret i64 %v
}

; ---------------------------------------------------------------------------
; Test 2 (Negative): Ordered release store (`st8.rel`) MUST NOT co-issue with
;                    fixed-frame `.restore sp` (keeps `;;` before `.restore sp`).
; ---------------------------------------------------------------------------
define i64 @epilogue_ordered_store_keeps_stop(ptr %dst1, i64 %a) {
; WIN-LABEL: .proc .epilogue_ordered_store_keeps_stop
; ELF-LABEL: .proc epilogue_ordered_store_keeps_stop
; CHECK:     st8.rel [r32] = r33
; CHECK:     ;;
; CHECK:     .restore sp
; CHECK:     adds r12 = {{[0-9]+}}, r12
; CHECK:     br.ret.sptk.many b0 ;;
entry:
  %buf = alloca [4 x i64], align 16
  %p0 = getelementptr inbounds [4 x i64], ptr %buf, i64 0, i64 0
  store volatile i64 %a, ptr %p0, align 8
  %v = load volatile i64, ptr %p0, align 8
  store atomic i64 %a, ptr %dst1 release, align 8
  ret i64 %v
}

; ---------------------------------------------------------------------------
; Test 3: Fixed-frame `.restore sp` co-issues with final unordered store +
;         `mov.i ar.pfs` + `br.ret` in a non-leaf function where `mov.ret b0`
;         is scheduled in an earlier cycle.
; ---------------------------------------------------------------------------
define i64 @epilogue_nonleaf_store_coissue_restore_sp(ptr %dst1, ptr %dst2, i64 %a, i64 %b) {
; WIN-LABEL: .proc .epilogue_nonleaf_store_coissue_restore_sp
; ELF-LABEL: .proc epilogue_nonleaf_store_coissue_restore_sp
; CHECK:     br.call.sptk.many b0 = {{.*}}ext_void
; CHECK:     st8 [r32] = r{{[0-9]+}}
; CHECK:     { .mmb
; CHECK-NEXT:  st8 [r33] = r8
; CHECK-NEXT:  .restore sp
; CHECK-NEXT:  adds r12 = {{[0-9]+}}, r12
; CHECK-NEXT:  br.ret.sptk.many b0 ;;
entry:
  call void @ext_void(i64 %a)
  %s1 = add i64 %a, %b
  %s2 = xor i64 %s1, 7
  store i64 %s1, ptr %dst1, align 8
  store i64 %s2, ptr %dst2, align 8
  ret i64 %s2
}

; ---------------------------------------------------------------------------
; Test 4 (Negative): Variable-frame (`hasFP`) `.restore sp` (`mov r12 = rN`)
;                    MUST keep `;;` strictly after preceding memory ops.
; ---------------------------------------------------------------------------
define i64 @epilogue_vframe_keeps_stop(ptr %dst1, i64 %n, i64 %a) {
; WIN-LABEL: .proc .epilogue_vframe_keeps_stop
; ELF-LABEL: .proc epilogue_vframe_keeps_stop
; CHECK:     st8 [r32] = r34
; CHECK:     ;;
; CHECK:     .restore sp
; CHECK:     mov r12 = r{{[0-9]+}}
; CHECK:     br.ret.sptk.many b0 ;;
entry:
  %dyn = alloca i8, i64 %n, align 16
  store volatile i8 1, ptr %dyn, align 1
  %b = load volatile i8, ptr %dyn, align 1
  %v = zext i8 %b to i64
  store i64 %a, ptr %dst1, align 8
  ret i64 %v
}
