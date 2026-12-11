; RUN: llc -mtriple=ia64-unknown-linux-gnu -mcpu=itanium2 -O2 -verify-machineinstrs < %s | FileCheck %s
; RUN: llc -mtriple=ia64-unknown-linux-gnu -mcpu=poulson -O2 -verify-machineinstrs < %s | FileCheck %s
; RUN: llc -mtriple=ia64-unknown-linux-gnu -mcpu=itanium2 -O2 -enable-new-pm -verify-machineinstrs < %s | FileCheck %s
; RUN: llc -mtriple=ia64-unknown-linux-gnu -mcpu=poulson -O2 -enable-new-pm -verify-machineinstrs < %s | FileCheck %s
; RUN: llc -mtriple=ia64-pc-windows-msvc -mcpu=itanium2 -O2 -verify-machineinstrs < %s | FileCheck %s --check-prefix=WIN
; RUN: llc -mtriple=ia64-pc-windows-msvc -mcpu=itanium2 -O2 -enable-new-pm -verify-machineinstrs < %s | FileCheck %s --check-prefix=WIN
; RUN: llc -mtriple=ia64-unknown-linux-gnu -mcpu=itanium2 -O2 -verify-machineinstrs < %s -o %t.it2.s
; RUN: llvm-ias -N so -F ELF64 -X explicit -o %t.it2.o %t.it2.s
; RUN: llc -mtriple=ia64-pc-windows-msvc -mcpu=itanium2 -O2 -verify-machineinstrs < %s -o %t.win.s
; RUN: llvm-ias -N so -F COFF32_PLUS -X explicit -o %t.win.o %t.win.s
; RUN: llvm-readobj --unwind %t.win.o | FileCheck %s --check-prefix=WINUNW
; RUN: llc -mtriple=ia64-pc-windows-msvc -mcpu=itanium2 -O2 -filetype=obj -verify-machineinstrs < %s | llvm-readobj --unwind - | FileCheck %s --check-prefix=WINUNW

declare i64 @ext_fn(i64)
declare i64 @llvm.fshr.i64(i64, i64, i64)
declare i64 @llvm.fshl.i64(i64, i64, i64)

; 1. Win 5A: Post-RA struct-walking post-increment load chaining (Pattern 1b,
;    non-zero base offsets) eliminates dead field offset `adds` (+32) while
;    preserving 2-wide M-port memory ILP.
; CHECK-LABEL: struct_walk_loads:
; CHECK-NOT: adds r{{[0-9]+}} = 32,
; CHECK: ldfs f{{[0-9]+}} = [r{{[0-9]+}}], 16
; CHECK: ldfs f{{[0-9]+}} = [r{{[0-9]+}}]
; CHECK: br.ret.sptk.many b0
define float @struct_walk_loads(ptr nocapture readonly %p) {
entry:
  %p0 = getelementptr inbounds i8, ptr %p, i64 8
  %v0 = load float, ptr %p0, align 4
  %p1 = getelementptr inbounds i8, ptr %p, i64 16
  %v1 = load float, ptr %p1, align 4
  %p2 = getelementptr inbounds i8, ptr %p, i64 24
  %v2 = load float, ptr %p2, align 4
  %p3 = getelementptr inbounds i8, ptr %p, i64 32
  %v3 = load float, ptr %p3, align 4
  %s0 = fadd float %v0, %v1
  %s1 = fadd float %s0, %v2
  %s2 = fadd float %s1, %v3
  ret float %s2
}

; 2. Win 5A: Post-RA Dual-Lane Stride-2 struct-walking post-increment store
;    chaining (Pattern 1b, non-zero base offsets) eliminates dead field offset
;    `adds` (+16, +20) while preserving 2-wide store ILP (even lane on `p+8`,
;    odd lane on `p+12`, stride +8).
; CHECK-LABEL: struct_walk_stores:
; CHECK-NOT: adds r{{[0-9]+}} = 16,
; CHECK-NOT: adds r{{[0-9]+}} = 20,
; CHECK: st4 [r{{[0-9]+}}] = r{{[0-9]+}}, 8
; CHECK: st4 [r{{[0-9]+}}] = r{{[0-9]+}}, 8
; CHECK: st4 [r{{[0-9]+}}] = r{{[0-9]+}}
; CHECK: st4 [r{{[0-9]+}}] = r{{[0-9]+}}
; CHECK: br.ret.sptk.many b0
define void @struct_walk_stores(ptr nocapture %p, i32 %a, i32 %b, i32 %c, i32 %d) {
entry:
  %p0 = getelementptr inbounds i8, ptr %p, i64 8
  store i32 %a, ptr %p0, align 4
  %p1 = getelementptr inbounds i8, ptr %p, i64 12
  store i32 %b, ptr %p1, align 4
  %p2 = getelementptr inbounds i8, ptr %p, i64 16
  store i32 %c, ptr %p2, align 4
  %p3 = getelementptr inbounds i8, ptr %p, i64 20
  store i32 %d, ptr %p3, align 4
  ret void
}

; 3. Win 5D: `.mmb` branch-bundle packing on Itanium 2 / Poulson (preserving
;    scarce I-ports when slot 1 holds an A-unit op or NOP).
; CHECK-LABEL: mmb_branch_bundle:
; CHECK: st8 [r{{[0-9]+}}] = r{{[0-9]+}}
; CHECK: .mmb
; CHECK: br.ret.sptk.many b0
define i64 @mmb_branch_bundle(ptr nocapture %p, i64 %x, i64 %v) {
entry:
  store i64 %v, ptr %p, align 8
  %cmp = icmp eq i64 %x, 0
  br i1 %cmp, label %slow, label %fast, !prof !0
fast:
  %r = add i64 %v, 7
  ret i64 %r
slow:
  %c = call i64 @ext_fn(i64 %v)
  ret i64 %c
}

; 4. Win 5E: 64-bit funnel shifts and rotates lower directly to `shrp`.
; CHECK-LABEL: shrp_fshr_const:
; CHECK: shrp r{{[0-9]+}} = r{{[0-9]+}}, r{{[0-9]+}}, 13
; CHECK: br.ret.sptk.many b0
define i64 @shrp_fshr_const(i64 %hi, i64 %lo) {
entry:
  %r = call i64 @llvm.fshr.i64(i64 %hi, i64 %lo, i64 13)
  ret i64 %r
}

; CHECK-LABEL: shrp_fshl_const:
; CHECK: shrp r{{[0-9]+}} = r{{[0-9]+}}, r{{[0-9]+}}, 47
; CHECK: br.ret.sptk.many b0
define i64 @shrp_fshl_const(i64 %hi, i64 %lo) {
entry:
  %r = call i64 @llvm.fshl.i64(i64 %hi, i64 %lo, i64 17)
  ret i64 %r
}

; CHECK-LABEL: shrp_rotr_const:
; CHECK: shrp r{{[0-9]+}} = r{{[0-9]+}}, r{{[0-9]+}}, 9
; CHECK: br.ret.sptk.many b0
define i64 @shrp_rotr_const(i64 %x) {
entry:
  %r = call i64 @llvm.fshr.i64(i64 %x, i64 %x, i64 9)
  ret i64 %r
}

; 5. Win 5E: Masked-srl funnel shift pattern `(or (and (srl lo, k), LowMask),
;    (shl hi, 64 - k))` folds directly into a single `shrp`.
; CHECK-LABEL: shrp_masked_srl:
; CHECK: shrp r{{[0-9]+}} = r{{[0-9]+}}, r{{[0-9]+}}, 20
; CHECK: br.ret.sptk.many b0
define i64 @shrp_masked_srl(i64 %hi, i64 %lo) {
entry:
  %sr = lshr i64 %lo, 20
  %m = and i64 %sr, 17592186044415
  %sl = shl i64 %hi, 44
  %r = or i64 %m, %sl
  ret i64 %r
}

; 6. Win 5E: Tight 2-instruction counted `br.cloop` byte-sum loop cleanly
;    accepted by HardwareLoops and MachinePipeliner.
; CHECK-LABEL: tight_byte_sum:
; CHECK: .save ar.lc, r{{[0-9]+}}
; CHECK: br.{{cloop|ctop}}.sptk.
; CHECK: br.ret.sptk.many b0
define i64 @tight_byte_sum(ptr nocapture readonly %p, i64 %n) {
entry:
  %cmp0 = icmp sgt i64 %n, 0
  br i1 %cmp0, label %loop, label %exit
loop:
  %i = phi i64 [ 0, %entry ], [ %inc, %loop ]
  %sum = phi i64 [ 0, %entry ], [ %add, %loop ]
  %gep = getelementptr inbounds i8, ptr %p, i64 %i
  %b = load i8, ptr %gep, align 1
  %z = zext i8 %b to i64
  %add = add i64 %sum, %z
  %inc = add nuw nsw i64 %i, 1
  %cond = icmp slt i64 %inc, %n
  br i1 %cond, label %loop, label %exit
exit:
  %res = phi i64 [ 0, %entry ], [ %add, %loop ]
  ret i64 %res
}

; 7. Win 5C: Safe Windows shrink-wrapping skips `alloc` on the early-exit fast
;    path and emits valid multi-region SCRA Version 3 `.pdata`/`.xdata` unwind
;    descriptors (`.label_state` / `.prologue` / `.body`).
; WIN-LABEL: .win_shrink_wrap:
; WIN: .prologue
; WIN: .body
; WIN: .label_state 2
; WIN-NOT: alloc
; WIN: br.ret.sptk.many b0
; WIN: .prologue
; WIN: alloc
; WIN: .label_state 1
; WIN: br.call.sptk.many b0 = .ext_fn
; WINUNW-NOT: ValidationError
; WINUNW: Version: 3
; WINUNW: label_state
; WINUNW: label_state
; WINUNW-NOT: ValidationError
define i64 @win_shrink_wrap(i64 %x, i64 %y) {
entry:
  %fast = icmp eq i64 %x, 0
  br i1 %fast, label %fast_exit, label %slow, !prof !1
fast_exit:
  %r0 = add i64 %y, 3
  ret i64 %r0
slow:
  %r1 = call i64 @ext_fn(i64 %x)
  %r2 = add i64 %r1, %y
  ret i64 %r2
}

!0 = !{!"branch_weights", i32 1, i32 999}
!1 = !{!"branch_weights", i32 999, i32 1}
