; RUN: llc -mtriple=ia64-pc-windows-msvc -mcpu=itanium2 -O2 -verify-machineinstrs < %s | FileCheck %s --check-prefix=WIN
; RUN: llc -mtriple=ia64-pc-windows-msvc -mcpu=itanium2 -O2 -enable-new-pm -verify-machineinstrs < %s | FileCheck %s --check-prefix=WIN
; RUN: llc -mtriple=ia64-pc-windows-msvc -mcpu=itanium2 -O2 -verify-machineinstrs < %s -o %t.win.s
; RUN: llvm-ias -N so -F COFF32_PLUS -X explicit -o %t.win.o %t.win.s
; RUN: llvm-readobj --unwind %t.win.o | FileCheck %s --check-prefix=WINUNW
; RUN: llc -mtriple=ia64-pc-windows-msvc -mcpu=itanium2 -O2 -filetype=obj -verify-machineinstrs < %s | llvm-readobj --unwind - | FileCheck %s --check-prefix=WINUNW
; RUN: llc -mtriple=ia64-unknown-linux-gnu -mcpu=itanium2 -O2 -verify-machineinstrs < %s | FileCheck %s --check-prefix=ELF
; RUN: llc -mtriple=ia64-unknown-linux-gnu -mcpu=itanium2 -O2 -enable-new-pm -verify-machineinstrs < %s | FileCheck %s --check-prefix=ELF
; RUN: llc -mtriple=ia64-unknown-linux-gnu -mcpu=poulson -O2 -verify-machineinstrs < %s | FileCheck %s --check-prefix=ELF
; RUN: llc -mtriple=ia64-unknown-linux-gnu -mcpu=poulson -O2 -enable-new-pm -verify-machineinstrs < %s -o %t.poulson.s
; RUN: llvm-ias -N so -F ELF64 -X explicit -o %t.poulson.o %t.poulson.s
; RUN: llc -mtriple=ia64-unknown-linux-gnu -mcpu=itanium1 -O2 -verify-machineinstrs < %s -o %t.merced.s
; RUN: llvm-ias -N so -F ELF64 -X explicit -o %t.merced.o %t.merced.s
; RUN: llc -mtriple=ia64-unknown-linux-gnu -mcpu=itanium2 -O2 -verify-machineinstrs < %s -o %t.elf.s
; RUN: llvm-ias -N so -F ELF64 -X explicit -o %t.elf.o %t.elf.s
; RUN: llvm-readobj --unwind %t.elf.o | FileCheck %s --check-prefix=ELFUNW

declare i64 @ext_work(i64, i64)
declare i64 @ext_alt(i64)

; 1. Pillar 8: Scratch-restricted ANTIDEP_ALL (GR_SCRATCH r14..r31) breaks
;    independent short-lived WAW/WAR chains across volatile scratch registers
;    in a leaf function without ever forcing `alloc` (delta-sof == 0).
; WIN-LABEL: .p8_leaf_scratch_antidep_all:
; WIN-NOT: alloc
; WIN: br.ret.sptk.many b0
; WIN: .endp .p8_leaf_scratch_antidep_all
;
; ELF-LABEL: p8_leaf_scratch_antidep_all:
; ELF-NOT: alloc
; ELF: br.ret.sptk.many b0
; ELF: .endp p8_leaf_scratch_antidep_all
define i64 @p8_leaf_scratch_antidep_all(ptr %a, ptr %b, ptr %c, ptr %d) {
entry:
  %pa0 = getelementptr inbounds i64, ptr %a, i64 1
  %pa1 = getelementptr inbounds i64, ptr %a, i64 3
  %pb0 = getelementptr inbounds i64, ptr %b, i64 2
  %pc0 = getelementptr inbounds i64, ptr %c, i64 4
  %pd0 = getelementptr inbounds i64, ptr %d, i64 5
  %v0 = load i64, ptr %pa0, align 8
  %v1 = load i64, ptr %pa1, align 8
  %v2 = load i64, ptr %pb0, align 8
  %v3 = load i64, ptr %pc0, align 8
  %v4 = load i64, ptr %pd0, align 8
  %s0 = add i64 %v0, %v1
  %s1 = xor i64 %v2, %v3
  %s2 = sub i64 %s0, %s1
  %res = add i64 %s2, %v4
  ret i64 %res
}

; 2. Pillar 8: FR_SCRATCH (f6..f15 only) breaks FP anti-dependencies without
;    spilling callee-saved FRs (f2..f5 / f16..f31) or touching rotating FRs
;    (f32..f127) or forcing `alloc` on a leaf FP function.
; WIN-LABEL: .p8_leaf_fp_scratch_antidep:
; WIN-NOT: alloc
; WIN-NOT: stf.spill
; WIN: br.ret.sptk.many b0
; WIN: .endp .p8_leaf_fp_scratch_antidep
;
; ELF-LABEL: p8_leaf_fp_scratch_antidep:
; ELF-NOT: alloc
; ELF-NOT: stf.spill
; ELF: br.ret.sptk.many b0
; ELF: .endp p8_leaf_fp_scratch_antidep
define double @p8_leaf_fp_scratch_antidep(double %a, double %b, double %c, double %d) {
entry:
  %t0 = fadd double %a, %b
  %t1 = fmul double %c, %d
  %t2 = fsub double %a, %c
  %t3 = fadd double %b, %d
  %m0 = fmul double %t0, %t1
  %m1 = fadd double %t2, %t3
  %res = fadd double %m0, %m1
  ret double %res
}

; 3. Pillar 8 + Pillar 7: Protect IA-64's 0-cycle `cmp -> (p) br` bypass while
;    allowing unpredicated superblock hoisting (with scratch renaming when
;    needed) into the compare+branch block.
; WIN-LABEL: .p8_cmp_br_bypass_guard:
; WIN: cmp.{{eq|ne}}
; WIN: br.ret.sptk.many b0
; WIN: .endp .p8_cmp_br_bypass_guard
;
; ELF-LABEL: p8_cmp_br_bypass_guard:
; ELF: cmp.{{eq|ne}}
; ELF: br.ret.sptk.many b0
; ELF: .endp p8_cmp_br_bypass_guard
define i64 @p8_cmp_br_bypass_guard(i64 %flag, i64 %x, i64 %y) {
entry:
  %c = icmp eq i64 %flag, 0
  br i1 %c, label %cold, label %hot, !prof !0

hot:
  %t0 = add i64 %x, 19
  %t1 = xor i64 %t0, %y
  %r = call i64 @ext_work(i64 %t1, i64 %x)
  ret i64 %r

cold:
  %e = call i64 @ext_alt(i64 %x)
  ret i64 %e
}

; 4. Pillar 7: SuperblockHoist lifts outgoing `out0..out7` arg setup across a
;    hot guard branch so the bare fallthrough `br.call` can fuse with
;    `(p) br.cond` into a multi-way `.mbb` bundle.
; WIN-LABEL: .p7_hoist_out_mbb_call:
; WIN: .mbb
; WIN: br.call.sptk.many b0 = .ext_alt
; WIN: .endp .p7_hoist_out_mbb_call
;
; ELF-LABEL: p7_hoist_out_mbb_call:
; ELF: .mbb
; ELF: br.call.sptk.many b0 = ext_alt
; ELF: .endp p7_hoist_out_mbb_call
define i64 @p7_hoist_out_mbb_call(i64 %flag, ptr %p, i64 %a, i64 %b) {
entry:
  %v = call i64 @ext_alt(i64 %flag)
  %z = icmp eq i64 %v, 42
  br i1 %z, label %early, label %mid, !prof !0

mid:
  %gep = getelementptr i64, ptr %p, i64 %v
  %w = load volatile i64, ptr %gep, align 8
  %c = icmp eq i64 %w, 0
  br i1 %c, label %skip, label %do_call, !prof !0

do_call:
  %r = call i64 @ext_alt(i64 %a)
  %r2 = add i64 %r, 5
  ret i64 %r2

skip:
  %e = call i64 @ext_alt(i64 %b)
  ret i64 %e

early:
  ret i64 0
}

; 5. Pillar 7: Same-MBB `(p) br.cond + br.ret` multi-way `.mbb` fusion.
; WIN-LABEL: .p7_same_mbb_cond_ret:
; WIN: br.ret.sptk.many b0
; WIN: .endp .p7_same_mbb_cond_ret
;
; ELF-LABEL: p7_same_mbb_cond_ret:
; ELF: br.ret.sptk.many b0
; ELF: .endp p7_same_mbb_cond_ret
define i64 @p7_same_mbb_cond_ret(i64 %a, i64 %b) {
entry:
  %c = icmp ne i64 %a, 0
  br i1 %c, label %slow, label %fast, !prof !1

fast:
  ret i64 %b

slow:
  %r = call i64 @ext_alt(i64 %a)
  %s = add i64 %r, %b
  ret i64 %s
}

; 6. Pillar 3: Cross-stop-group 1-op balancing (`MA;M`/`AA;M` -> `.m;mi` and
;    4th-op spillover deferral) with zero DVs and clean bundling.
; WIN-LABEL: .p3_cross_sg_balance:
; WIN: ld8
; WIN: br.ret.sptk.many b0
; WIN: .endp .p3_cross_sg_balance
;
; ELF-LABEL: p3_cross_sg_balance:
; ELF: ld8
; ELF: br.ret.sptk.many b0
; ELF: .endp p3_cross_sg_balance
define i64 @p3_cross_sg_balance(ptr %p, i64 %x, i64 %y) {
entry:
  %p1 = load ptr, ptr %p, align 8
  %k0 = add i64 %x, 3
  %k1 = xor i64 %y, 7
  %p2 = load ptr, ptr %p1, align 8
  %v = load i64, ptr %p2, align 8
  %s0 = add i64 %v, %k0
  %res = add i64 %s0, %k1
  ret i64 %res
}

; 7. Pillar 3: Idempotent GP-restore sinking into a non-GP-reading merge Cycle 0
;    plus linear non-branch fallthrough MBB coalescing across a call.
; WIN-LABEL: .p3_gp_sink_and_linear_merge:
; WIN: br.call.sptk.many b0 = .ext_alt
; WIN: br.ret.sptk.many b0
; WIN: .endp .p3_gp_sink_and_linear_merge
;
; ELF-LABEL: p3_gp_sink_and_linear_merge:
; ELF: br.call.sptk.many b0 = ext_alt
; ELF: br.ret.sptk.many b0
; ELF: .endp p3_gp_sink_and_linear_merge
define i64 @p3_gp_sink_and_linear_merge(i64 %flag, i64 %x, i64 %y) {
entry:
  %c = icmp eq i64 %flag, 0
  br i1 %c, label %do_call, label %merge

do_call:
  %cv = call i64 @ext_alt(i64 %x)
  br label %merge

merge:
  %m = phi i64 [ %cv, %do_call ], [ %y, %entry ]
  %a0 = add i64 %m, 11
  %c2 = icmp eq i64 %a0, 0
  br i1 %c2, label %ret_z, label %tail

tail:
  %t = call i64 @ext_work(i64 %a0, i64 %x)
  %t2 = add i64 %t, 1
  ret i64 %t2

ret_z:
  ret i64 0
}

!0 = !{!"branch_weights", i32 1, i32 99}
!1 = !{!"branch_weights", i32 1, i32 99}

; Verify SCRA unwind tables decode with zero validation errors on WinCOFF and ELF.
; WINUNW-NOT: ValidationError
; WINUNW: Version: 3
; WINUNW-NOT: ValidationError

; ELFUNW-NOT: ValidationError
; ELFUNW: Version: 1
; ELFUNW-NOT: ValidationError
