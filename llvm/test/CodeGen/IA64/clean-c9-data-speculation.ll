; RUN: llc -mtriple=ia64-pc-windows-msvc -mcpu=itanium2 -O2 -verify-machineinstrs < %s \
; RUN:   | FileCheck %s --check-prefixes=CHECK,WIN
; RUN: llc -mtriple=ia64-pc-windows-msvc -mcpu=itanium2 -O2 -enable-new-pm -verify-machineinstrs < %s \
; RUN:   | FileCheck %s --check-prefixes=CHECK,WIN
; RUN: llc -mtriple=ia64-unknown-linux-gnu -mcpu=itanium2 -O2 -verify-machineinstrs < %s \
; RUN:   | FileCheck %s --check-prefixes=CHECK,ELF
; RUN: llc -mtriple=ia64-unknown-linux-gnu -mcpu=itanium2 -O2 -enable-new-pm -verify-machineinstrs < %s \
; RUN:   | FileCheck %s --check-prefixes=CHECK,ELF
; RUN: llc -mtriple=ia64-pc-windows-msvc -mcpu=itanium2 -O2 -verify-machineinstrs < %s -o %t.win.s
; RUN: llvm-ias -N so -F COFF32_PLUS %t.win.s -o %t.win.obj
; RUN: llvm-readobj --unwind %t.win.obj | FileCheck %s --check-prefix=UNWIND-WIN
; RUN: llc -mtriple=ia64-unknown-linux-gnu -mcpu=itanium2 -O2 -verify-machineinstrs < %s -o %t.elf.s
; RUN: llvm-mc -triple=ia64-unknown-linux-gnu -filetype=obj %t.elf.s -o %t.elf.obj
; RUN: llvm-readobj --unwind %t.elf.obj | FileCheck %s --check-prefix=UNWIND-ELF
; RUN: llc -mtriple=ia64-pc-windows-msvc -mcpu=itanium2 -O2 \
; RUN:   -region-sched-max-intra-data-spec-per-block=16 -verify-machineinstrs < %s \
; RUN:   | FileCheck %s --check-prefix=CAP8

; Verify Commit 9 unified pre-RA data & combined speculation (ld*.a / ld*.sa /
; inline ld*.c.clr with active ALAT cap = 8) under Legacy PM and LLVM 24 NPM,
; with -verify-machineinstrs, llvm-ias -N so (zero ALAT DVs), and
; llvm-readobj --unwind on both WinCOFF and ELF64.

; UNWIND-WIN: UnwindInformation [
; UNWIND-WIN-NOT: StartAddress: .text$zy
; UNWIND-ELF: UnwindInformation {

declare void @ext_sink(i64)
declare i32 @__C_specific_handler(...)

; 1. Intra-block FP double data speculation: delayed stfd [p] followed by
;    may-alias ldfd [q] -> hoisted ldfd.a + inline ldfd.c.clr (zero cold stub,
;    zero ar.unat).
define double @intra_fp_double_data_spec(ptr %p, ptr %q, double %a, double %b, double %c) {
; WIN-LABEL:   .proc .intra_fp_double_data_spec
; ELF-LABEL:   .proc intra_fp_double_data_spec
; CHECK-NOT:   ar.unat
; CHECK:       ldfd.a [[FREG:f[0-9]+]] = [r33]
; CHECK:       stfd [r32] =
; CHECK:       ldfd.c.clr [[FREG]] = [r33]
; CHECK-NOT:   .text$zy
; CHECK-NOT:   .text.cold
; CHECK:       br.ret.sptk.many b0
entry:
  %t0 = fmul double %a, %b
  %t1 = fadd double %t0, %c
  store double %t1, ptr %p, align 8
  %v = load double, ptr %q, align 8
  %res = fadd double %v, %c
  ret double %res
}

; 2. Intra-block FP single-precision data speculation: ldfs.a + stfs + ldfs.c.clr.
define float @intra_fp_float_data_spec(ptr %p, ptr %q, float %a, float %b, float %c) {
; WIN-LABEL:   .proc .intra_fp_float_data_spec
; ELF-LABEL:   .proc intra_fp_float_data_spec
; CHECK:       ldfs.a [[FSREG:f[0-9]+]] = [r33]
; CHECK:       stfs [r32] =
; CHECK:       ldfs.c.clr [[FSREG]] = [r33]
; CHECK:       br.ret.sptk.many b0
entry:
  %t0 = fmul float %a, %b
  %t1 = fadd float %t0, %c
  store float %t1, ptr %p, align 4
  %v = load float, ptr %q, align 4
  %res = fadd float %v, %c
  ret float %res
}

; 3. Intra-block integer ld8.a + inline ld8.c.clr across a delayed may-alias
;    store (zero cold stub, zero ar.unat).
define i64 @intra_int_ld8_data_spec(ptr %p, ptr %q, i64 %a, i64 %b) {
; WIN-LABEL:   .proc .intra_int_ld8_data_spec
; ELF-LABEL:   .proc intra_int_ld8_data_spec
; CHECK-NOT:   ar.unat
; CHECK-NOT:   st8.spill
; CHECK:       ld8.a [[RREG:r[0-9]+]] = [r33]
; CHECK:       st8 [r32] =
; CHECK:       ld8.c.clr [[RREG]] = [r33]
; CHECK:       br.ret.sptk.many b0
entry:
  %t0 = add i64 %a, %b
  %t1 = xor i64 %t0, 7
  %t2 = add i64 %t1, %a
  store i64 %t2, ptr %p, align 8
  %v = load i64, ptr %q, align 8
  %r = add i64 %v, %b
  ret i64 %r
}

; 4. Intra-block integer ld4.a + inline ld4.c.clr.
define i32 @intra_int_ld4_data_spec(ptr %p, ptr %q, i32 %a, i32 %b) {
; WIN-LABEL:   .proc .intra_int_ld4_data_spec
; ELF-LABEL:   .proc intra_int_ld4_data_spec
; CHECK:       ld4.a [[R4REG:r[0-9]+]] = [r33]
; CHECK:       st4 [r32] =
; CHECK:       ld4.c.clr [[R4REG]] = [r33]
; CHECK:       br.ret.sptk.many b0
entry:
  %t0 = add i32 %a, %b
  %t1 = xor i32 %t0, 3
  %t2 = add i32 %t1, %a
  store i32 %t2, ptr %p, align 4
  %v = load i32, ptr %q, align 4
  %r = add i32 %v, %b
  ret i32 %r
}

; 5. Cross-branch + may-alias store -> combined ld8.sa + inline ld8.c.clr
;    (ZERO chk.s, ZERO .text$zy / .text.cold stub!).
define i64 @cross_branch_combined_ld8_sa(ptr %p, ptr %q, i64 %x) {
; WIN-LABEL:   .proc .cross_branch_combined_ld8_sa
; ELF-LABEL:   .proc cross_branch_combined_ld8_sa
; CHECK:       // %bb.0:
; CHECK:       ld8.sa [[SAREG:r[0-9]+]] = [r33]
; CHECK:       br.cond
; CHECK:       st8 [r32] =
; CHECK:       ld8.c.clr [[SAREG]] = [r33]
; CHECK-NOT:   chk.s
; CHECK-NOT:   .text$zy
; CHECK-NOT:   .text.cold
; CHECK:       br.ret.sptk.many b0
entry:
  %c = icmp eq i64 %x, 0
  br i1 %c, label %cold, label %hot, !prof !0
hot:
  store i64 %x, ptr %p, align 8
  %v = load i64, ptr %q, align 8
  %r = add i64 %v, %x
  ret i64 %r
cold:
  call void @ext_sink(i64 %x)
  ret i64 0
}

; 6. Cross-branch + may-alias store for FP double -> ldfd.sa + inline ldfd.c.clr
;    (ZERO chk.s, ZERO cold recovery stub!).
define double @cross_branch_combined_ldfd_sa(ptr %p, ptr %q, i64 %cond, double %a) {
; WIN-LABEL:   .proc .cross_branch_combined_ldfd_sa
; ELF-LABEL:   .proc cross_branch_combined_ldfd_sa
; CHECK:       // %bb.0:
; CHECK:       ldfd.sa [[FSAREG:f[0-9]+]] = [r33]
; CHECK:       br.cond
; CHECK:       stfd [r32] =
; CHECK:       ldfd.c.clr [[FSAREG]] = [r33]
; CHECK-NOT:   chk.s
; CHECK-NOT:   .text$zy
; CHECK-NOT:   .text.cold
; CHECK:       br.ret.sptk.many b0
entry:
  %c = icmp eq i64 %cond, 0
  br i1 %c, label %cold, label %hot, !prof !0
hot:
  store double %a, ptr %p, align 8
  %v = load double, ptr %q, align 8
  %r = fadd double %v, %a
  ret double %r
cold:
  call void @ext_sink(i64 %cond)
  ret double 0.0
}

; 7. Distinct destination and base register (`rD != rBase`) enforced by
;    `@earlyclobber $dst` on PSEUDO_LD_C_GR even when %q is dead after the load.
define ptr @data_spec_distinct_dst_and_base(ptr %p, ptr %q, i64 %a, i64 %b) {
; WIN-LABEL:   .proc .data_spec_distinct_dst_and_base
; ELF-LABEL:   .proc data_spec_distinct_dst_and_base
; CHECK:       ld8.a [[PDST:r[0-9]+]] = [r33]
; CHECK:       st8 [r32] =
; CHECK:       ld8.c.clr [[PDST]] = [r33]
; CHECK:       br.ret.sptk.many b0
entry:
  %t0 = add i64 %a, %b
  %t1 = xor i64 %t0, 11
  %t2 = add i64 %t1, %a
  store i64 %t2, ptr %p, align 8
  %next = load ptr, ptr %q, align 8
  ret ptr %next
}

; 8. NEGATIVE: MustAlias store (same pointer %p) MUST NEVER be data-speculated.
define i64 @neg_must_alias_store(ptr %p, i64 %a, i64 %b) {
; WIN-LABEL:   .proc .neg_must_alias_store
; ELF-LABEL:   .proc neg_must_alias_store
; CHECK-NOT:   ld8.a
; CHECK-NOT:   ld8.c.clr
; CHECK:       br.ret.sptk.many b0
entry:
  %t0 = add i64 %a, %b
  %t1 = xor i64 %t0, 5
  %t2 = add i64 %t1, %a
  store i64 %t2, ptr %p, align 8
  %v = load i64, ptr %p, align 8
  %r = add i64 %v, %b
  ret i64 %r
}

; 9. NEGATIVE: Same-base-register store with dynamic index MUST NEVER advance
;    a load off the same base pointer.
define i64 @neg_same_base_reg_store(ptr %p, i64 %idx, i64 %a, i64 %b) {
; WIN-LABEL:   .proc .neg_same_base_reg_store
; ELF-LABEL:   .proc neg_same_base_reg_store
; CHECK-NOT:   ld8.a
; CHECK-NOT:   ld8.c.clr
; CHECK:       br.ret.sptk.many b0
entry:
  %t0 = add i64 %a, %b
  %t1 = xor i64 %t0, 9
  %t2 = add i64 %t1, %a
  %slot = getelementptr inbounds i64, ptr %p, i64 %idx
  store i64 %t2, ptr %slot, align 8
  %v = load i64, ptr %p, align 8
  %r = add i64 %v, %b
  ret i64 %r
}

; 10. NEGATIVE: Volatile and atomic loads MUST NEVER be data-speculated.
define i64 @neg_volatile_and_atomic_loads(ptr %p, ptr %q, i64 %a, i64 %b) {
; WIN-LABEL:   .proc .neg_volatile_and_atomic_loads
; ELF-LABEL:   .proc neg_volatile_and_atomic_loads
; CHECK-NOT:   {{ld8\.a[^c]}}
; CHECK-NOT:   ld8.c.clr
; CHECK:       br.ret.sptk.many b0
entry:
  %t0 = add i64 %a, %b
  %t1 = xor i64 %t0, 13
  %t2 = add i64 %t1, %a
  store i64 %t2, ptr %p, align 8
  %v1 = load volatile i64, ptr %q, align 8
  %v2 = load atomic i64, ptr %q acquire, align 8
  %r = add i64 %v1, %v2
  ret i64 %r
}

; 11. NEGATIVE: Personality-bearing EH/SEH function MUST NEVER emit combined
;     deferred-fault ld8.sa across a branch.
define i64 @neg_eh_personality_no_ld_sa(ptr %p, ptr %q, i64 %x) personality ptr @__C_specific_handler {
; WIN-LABEL:   .proc .neg_eh_personality_no_ld_sa
; ELF-LABEL:   .proc neg_eh_personality_no_ld_sa
; CHECK-NOT:   ld8.sa
; CHECK:       br.ret.sptk.many b0
entry:
  %c = icmp eq i64 %x, 0
  br i1 %c, label %cold, label %hot, !prof !0
hot:
  store i64 %x, ptr %p, align 8
  %v = load i64, ptr %q, align 8
  %r = add i64 %v, %x
  ret i64 %r
cold:
  call void @ext_sink(i64 %x)
  ret i64 0
}

; 12. MaxActiveALAT = 8 cap: 10 independent may-alias FP loads after a delayed
;     store MUST cap active advanced loads at 8 (never 9+).
define double @alat_cap_max_8_enforced(ptr %p, ptr %q0, ptr %q1, ptr %q2, ptr %q3, ptr %q4, ptr %q5, ptr %q6, ptr %q7, ptr %q8, ptr %q9, double %a, double %b) {
; CAP8-LABEL:  .proc .alat_cap_max_8_enforced
; CAP8:        ldfd.a
; CAP8:        ldfd.a
; CAP8:        ldfd.a
; CAP8:        ldfd.a
; CAP8:        ldfd.a
; CAP8:        ldfd.a
; CAP8:        ldfd.a
; CAP8:        ldfd.a
; CAP8-NOT:    ldfd.a
; CAP8:        br.ret.sptk.many b0
entry:
  %t0 = fmul double %a, %b
  %t1 = fadd double %t0, %a
  store double %t1, ptr %p, align 8
  %v0 = load double, ptr %q0, align 8
  %v1 = load double, ptr %q1, align 8
  %v2 = load double, ptr %q2, align 8
  %v3 = load double, ptr %q3, align 8
  %v4 = load double, ptr %q4, align 8
  %v5 = load double, ptr %q5, align 8
  %v6 = load double, ptr %q6, align 8
  %v7 = load double, ptr %q7, align 8
  %v8 = load double, ptr %q8, align 8
  %v9 = load double, ptr %q9, align 8
  %s0 = fadd double %v0, %v1
  %s1 = fadd double %s0, %v2
  %s2 = fadd double %s1, %v3
  %s3 = fadd double %s2, %v4
  %s4 = fadd double %s3, %v5
  %s5 = fadd double %s4, %v6
  %s6 = fadd double %s5, %v7
  %s7 = fadd double %s6, %v8
  %s8 = fadd double %s7, %v9
  ret double %s8
}

; 13. Intra-block high-latency FP load behind a GEP/adds address computation
;     and a delayed may-alias store: hoists both the pure address op and ldfd.a
;     above stfd, leaving inline ldfd.c.clr.
define double @intra_fp_gep_addr_chain_hoist(ptr %p, ptr %q, double %a, double %b, double %c) {
; WIN-LABEL:   .proc .intra_fp_gep_addr_chain_hoist
; ELF-LABEL:   .proc intra_fp_gep_addr_chain_hoist
; CHECK:       adds [[QADDR:r[0-9]+]] = 24, r33
; CHECK:       ldfd.a [[GFREG:f[0-9]+]] = [[[QADDR]]]
; CHECK:       stfd [r32] =
; CHECK:       ldfd.c.clr [[GFREG]] = [[[QADDR]]]
; CHECK:       br.ret.sptk.many b0
entry:
  %t0 = fmul double %a, %b
  %t1 = fadd double %t0, %c
  store double %t1, ptr %p, align 8
  %q3 = getelementptr inbounds double, ptr %q, i64 3
  %v = load double, ptr %q3, align 8
  %res = fadd double %v, %c
  ret double %res
}

; 14. IfConversion predication of PSEUDO_LD_C_GR -> `(pN) ld8.c.clr`:
;     ld8.sa hoists into the entry block across the branch and may-alias store,
;     then IfConversion predicates the small conditional arm cleanly.
define i64 @combined_ld_sa_ifcvt_predicated(ptr %p, ptr %q, i64 %cond, i64 %x) {
; WIN-LABEL:   .proc .combined_ld_sa_ifcvt_predicated
; ELF-LABEL:   .proc combined_ld_sa_ifcvt_predicated
; CHECK:       ld8.sa [[IFREG:r[0-9]+]] = [r33]
; CHECK:       (p{{[0-9]+}}) st8 [r32] =
; CHECK:       (p{{[0-9]+}}) ld8.c.clr [[IFREG]] = [r33]
; CHECK-NOT:   chk.s
; CHECK:       br.ret.sptk.many b0
entry:
  %c = icmp eq i64 %cond, 0
  br i1 %c, label %join, label %then, !prof !0
then:
  store i64 %x, ptr %p, align 8
  %v = load i64, ptr %q, align 8
  br label %join
join:
  %res = phi i64 [ %x, %entry ], [ %v, %then ]
  ret i64 %res
}

; 15. NaT-safe spill emitted for spilled combined ld8.sa (ar.unat + st8.spill +
;     ld8.fill), while IA64ExpandPseudo safely falls back to plain ld8 if RA
;     spilled the speculative value away from its ALAT register.
define i64 @combined_ld_sa_nat_safe_spill(ptr %p0, ptr %p1, ptr %st_ptr, ptr %arr_slot, i64 %cond, i64 %sel) nofree {
; WIN-LABEL:   .proc .combined_ld_sa_nat_safe_spill
; ELF-LABEL:   .proc combined_ld_sa_nat_safe_spill
; CHECK:       mov.m {{r[0-9]+}} = ar.unat
; CHECK:       ld8.sa
; CHECK:       st8.spill
; CHECK:       ld8.fill
; CHECK:       mov.m ar.unat =
entry:
  %c = icmp eq i64 %cond, 0
  br i1 %c, label %cold, label %mid, !prof !0
mid:
  store i64 %cond, ptr %st_ptr, align 8
  %arr = load ptr, ptr %arr_slot, align 8
  %g0 = getelementptr inbounds i64, ptr %arr, i64 0
  %a0 = load i64, ptr %g0, align 8
  %g1 = getelementptr inbounds i64, ptr %arr, i64 1
  %a1 = load i64, ptr %g1, align 8
  %g2 = getelementptr inbounds i64, ptr %arr, i64 2
  %a2 = load i64, ptr %g2, align 8
  %g3 = getelementptr inbounds i64, ptr %arr, i64 3
  %a3 = load i64, ptr %g3, align 8
  %g4 = getelementptr inbounds i64, ptr %arr, i64 4
  %a4 = load i64, ptr %g4, align 8
  %g5 = getelementptr inbounds i64, ptr %arr, i64 5
  %a5 = load i64, ptr %g5, align 8
  %g6 = getelementptr inbounds i64, ptr %arr, i64 6
  %a6 = load i64, ptr %g6, align 8
  %g7 = getelementptr inbounds i64, ptr %arr, i64 7
  %a7 = load i64, ptr %g7, align 8
  %g8 = getelementptr inbounds i64, ptr %arr, i64 8
  %a8 = load i64, ptr %g8, align 8
  %g9 = getelementptr inbounds i64, ptr %arr, i64 9
  %a9 = load i64, ptr %g9, align 8
  %g10 = getelementptr inbounds i64, ptr %arr, i64 10
  %a10 = load i64, ptr %g10, align 8
  %g11 = getelementptr inbounds i64, ptr %arr, i64 11
  %a11 = load i64, ptr %g11, align 8
  %g12 = getelementptr inbounds i64, ptr %arr, i64 12
  %a12 = load i64, ptr %g12, align 8
  %g13 = getelementptr inbounds i64, ptr %arr, i64 13
  %a13 = load i64, ptr %g13, align 8
  %g14 = getelementptr inbounds i64, ptr %arr, i64 14
  %a14 = load i64, ptr %g14, align 8
  %g15 = getelementptr inbounds i64, ptr %arr, i64 15
  %a15 = load i64, ptr %g15, align 8
  %g16 = getelementptr inbounds i64, ptr %arr, i64 16
  %a16 = load i64, ptr %g16, align 8
  %g17 = getelementptr inbounds i64, ptr %arr, i64 17
  %a17 = load i64, ptr %g17, align 8
  %g18 = getelementptr inbounds i64, ptr %arr, i64 18
  %a18 = load i64, ptr %g18, align 8
  %g19 = getelementptr inbounds i64, ptr %arr, i64 19
  %a19 = load i64, ptr %g19, align 8
  %g20 = getelementptr inbounds i64, ptr %arr, i64 20
  %a20 = load i64, ptr %g20, align 8
  %g21 = getelementptr inbounds i64, ptr %arr, i64 21
  %a21 = load i64, ptr %g21, align 8
  %g22 = getelementptr inbounds i64, ptr %arr, i64 22
  %a22 = load i64, ptr %g22, align 8
  %g23 = getelementptr inbounds i64, ptr %arr, i64 23
  %a23 = load i64, ptr %g23, align 8
  %g24 = getelementptr inbounds i64, ptr %arr, i64 24
  %a24 = load i64, ptr %g24, align 8
  %g25 = getelementptr inbounds i64, ptr %arr, i64 25
  %a25 = load i64, ptr %g25, align 8
  %g26 = getelementptr inbounds i64, ptr %arr, i64 26
  %a26 = load i64, ptr %g26, align 8
  %g27 = getelementptr inbounds i64, ptr %arr, i64 27
  %a27 = load i64, ptr %g27, align 8
  %g28 = getelementptr inbounds i64, ptr %arr, i64 28
  %a28 = load i64, ptr %g28, align 8
  %g29 = getelementptr inbounds i64, ptr %arr, i64 29
  %a29 = load i64, ptr %g29, align 8
  %g30 = getelementptr inbounds i64, ptr %arr, i64 30
  %a30 = load i64, ptr %g30, align 8
  %g31 = getelementptr inbounds i64, ptr %arr, i64 31
  %a31 = load i64, ptr %g31, align 8
  %g32 = getelementptr inbounds i64, ptr %arr, i64 32
  %a32 = load i64, ptr %g32, align 8
  %g33 = getelementptr inbounds i64, ptr %arr, i64 33
  %a33 = load i64, ptr %g33, align 8
  %g34 = getelementptr inbounds i64, ptr %arr, i64 34
  %a34 = load i64, ptr %g34, align 8
  %g35 = getelementptr inbounds i64, ptr %arr, i64 35
  %a35 = load i64, ptr %g35, align 8
  %g36 = getelementptr inbounds i64, ptr %arr, i64 36
  %a36 = load i64, ptr %g36, align 8
  %g37 = getelementptr inbounds i64, ptr %arr, i64 37
  %a37 = load i64, ptr %g37, align 8
  %g38 = getelementptr inbounds i64, ptr %arr, i64 38
  %a38 = load i64, ptr %g38, align 8
  %g39 = getelementptr inbounds i64, ptr %arr, i64 39
  %a39 = load i64, ptr %g39, align 8
  %g40 = getelementptr inbounds i64, ptr %arr, i64 40
  %a40 = load i64, ptr %g40, align 8
  %g41 = getelementptr inbounds i64, ptr %arr, i64 41
  %a41 = load i64, ptr %g41, align 8
  %g42 = getelementptr inbounds i64, ptr %arr, i64 42
  %a42 = load i64, ptr %g42, align 8
  %g43 = getelementptr inbounds i64, ptr %arr, i64 43
  %a43 = load i64, ptr %g43, align 8
  %g44 = getelementptr inbounds i64, ptr %arr, i64 44
  %a44 = load i64, ptr %g44, align 8
  %g45 = getelementptr inbounds i64, ptr %arr, i64 45
  %a45 = load i64, ptr %g45, align 8
  %g46 = getelementptr inbounds i64, ptr %arr, i64 46
  %a46 = load i64, ptr %g46, align 8
  %g47 = getelementptr inbounds i64, ptr %arr, i64 47
  %a47 = load i64, ptr %g47, align 8
  %g48 = getelementptr inbounds i64, ptr %arr, i64 48
  %a48 = load i64, ptr %g48, align 8
  %g49 = getelementptr inbounds i64, ptr %arr, i64 49
  %a49 = load i64, ptr %g49, align 8
  %g50 = getelementptr inbounds i64, ptr %arr, i64 50
  %a50 = load i64, ptr %g50, align 8
  %g51 = getelementptr inbounds i64, ptr %arr, i64 51
  %a51 = load i64, ptr %g51, align 8
  %g52 = getelementptr inbounds i64, ptr %arr, i64 52
  %a52 = load i64, ptr %g52, align 8
  %g53 = getelementptr inbounds i64, ptr %arr, i64 53
  %a53 = load i64, ptr %g53, align 8
  %g54 = getelementptr inbounds i64, ptr %arr, i64 54
  %a54 = load i64, ptr %g54, align 8
  %g55 = getelementptr inbounds i64, ptr %arr, i64 55
  %a55 = load i64, ptr %g55, align 8
  %g56 = getelementptr inbounds i64, ptr %arr, i64 56
  %a56 = load i64, ptr %g56, align 8
  %g57 = getelementptr inbounds i64, ptr %arr, i64 57
  %a57 = load i64, ptr %g57, align 8
  %g58 = getelementptr inbounds i64, ptr %arr, i64 58
  %a58 = load i64, ptr %g58, align 8
  %g59 = getelementptr inbounds i64, ptr %arr, i64 59
  %a59 = load i64, ptr %g59, align 8
  %g60 = getelementptr inbounds i64, ptr %arr, i64 60
  %a60 = load i64, ptr %g60, align 8
  %g61 = getelementptr inbounds i64, ptr %arr, i64 61
  %a61 = load i64, ptr %g61, align 8
  %g62 = getelementptr inbounds i64, ptr %arr, i64 62
  %a62 = load i64, ptr %g62, align 8
  %g63 = getelementptr inbounds i64, ptr %arr, i64 63
  %a63 = load i64, ptr %g63, align 8
  %g64 = getelementptr inbounds i64, ptr %arr, i64 64
  %a64 = load i64, ptr %g64, align 8
  %g65 = getelementptr inbounds i64, ptr %arr, i64 65
  %a65 = load i64, ptr %g65, align 8
  %g66 = getelementptr inbounds i64, ptr %arr, i64 66
  %a66 = load i64, ptr %g66, align 8
  %g67 = getelementptr inbounds i64, ptr %arr, i64 67
  %a67 = load i64, ptr %g67, align 8
  %g68 = getelementptr inbounds i64, ptr %arr, i64 68
  %a68 = load i64, ptr %g68, align 8
  %g69 = getelementptr inbounds i64, ptr %arr, i64 69
  %a69 = load i64, ptr %g69, align 8
  %g70 = getelementptr inbounds i64, ptr %arr, i64 70
  %a70 = load i64, ptr %g70, align 8
  %g71 = getelementptr inbounds i64, ptr %arr, i64 71
  %a71 = load i64, ptr %g71, align 8
  %g72 = getelementptr inbounds i64, ptr %arr, i64 72
  %a72 = load i64, ptr %g72, align 8
  %g73 = getelementptr inbounds i64, ptr %arr, i64 73
  %a73 = load i64, ptr %g73, align 8
  %g74 = getelementptr inbounds i64, ptr %arr, i64 74
  %a74 = load i64, ptr %g74, align 8
  %g75 = getelementptr inbounds i64, ptr %arr, i64 75
  %a75 = load i64, ptr %g75, align 8
  %g76 = getelementptr inbounds i64, ptr %arr, i64 76
  %a76 = load i64, ptr %g76, align 8
  %g77 = getelementptr inbounds i64, ptr %arr, i64 77
  %a77 = load i64, ptr %g77, align 8
  %g78 = getelementptr inbounds i64, ptr %arr, i64 78
  %a78 = load i64, ptr %g78, align 8
  %g79 = getelementptr inbounds i64, ptr %arr, i64 79
  %a79 = load i64, ptr %g79, align 8
  %g80 = getelementptr inbounds i64, ptr %arr, i64 80
  %a80 = load i64, ptr %g80, align 8
  %g81 = getelementptr inbounds i64, ptr %arr, i64 81
  %a81 = load i64, ptr %g81, align 8
  %g82 = getelementptr inbounds i64, ptr %arr, i64 82
  %a82 = load i64, ptr %g82, align 8
  %g83 = getelementptr inbounds i64, ptr %arr, i64 83
  %a83 = load i64, ptr %g83, align 8
  %g84 = getelementptr inbounds i64, ptr %arr, i64 84
  %a84 = load i64, ptr %g84, align 8
  %g85 = getelementptr inbounds i64, ptr %arr, i64 85
  %a85 = load i64, ptr %g85, align 8
  %g86 = getelementptr inbounds i64, ptr %arr, i64 86
  %a86 = load i64, ptr %g86, align 8
  %g87 = getelementptr inbounds i64, ptr %arr, i64 87
  %a87 = load i64, ptr %g87, align 8
  %g88 = getelementptr inbounds i64, ptr %arr, i64 88
  %a88 = load i64, ptr %g88, align 8
  %g89 = getelementptr inbounds i64, ptr %arr, i64 89
  %a89 = load i64, ptr %g89, align 8
  %g90 = getelementptr inbounds i64, ptr %arr, i64 90
  %a90 = load i64, ptr %g90, align 8
  %g91 = getelementptr inbounds i64, ptr %arr, i64 91
  %a91 = load i64, ptr %g91, align 8
  %g92 = getelementptr inbounds i64, ptr %arr, i64 92
  %a92 = load i64, ptr %g92, align 8
  %g93 = getelementptr inbounds i64, ptr %arr, i64 93
  %a93 = load i64, ptr %g93, align 8
  %g94 = getelementptr inbounds i64, ptr %arr, i64 94
  %a94 = load i64, ptr %g94, align 8
  %g95 = getelementptr inbounds i64, ptr %arr, i64 95
  %a95 = load i64, ptr %g95, align 8
  %g96 = getelementptr inbounds i64, ptr %arr, i64 96
  %a96 = load i64, ptr %g96, align 8
  %g97 = getelementptr inbounds i64, ptr %arr, i64 97
  %a97 = load i64, ptr %g97, align 8
  %g98 = getelementptr inbounds i64, ptr %arr, i64 98
  %a98 = load i64, ptr %g98, align 8
  %g99 = getelementptr inbounds i64, ptr %arr, i64 99
  %a99 = load i64, ptr %g99, align 8
  %g100 = getelementptr inbounds i64, ptr %arr, i64 100
  %a100 = load i64, ptr %g100, align 8
  %g101 = getelementptr inbounds i64, ptr %arr, i64 101
  %a101 = load i64, ptr %g101, align 8
  %g102 = getelementptr inbounds i64, ptr %arr, i64 102
  %a102 = load i64, ptr %g102, align 8
  %g103 = getelementptr inbounds i64, ptr %arr, i64 103
  %a103 = load i64, ptr %g103, align 8
  %g104 = getelementptr inbounds i64, ptr %arr, i64 104
  %a104 = load i64, ptr %g104, align 8
  %g105 = getelementptr inbounds i64, ptr %arr, i64 105
  %a105 = load i64, ptr %g105, align 8
  %g106 = getelementptr inbounds i64, ptr %arr, i64 106
  %a106 = load i64, ptr %g106, align 8
  %g107 = getelementptr inbounds i64, ptr %arr, i64 107
  %a107 = load i64, ptr %g107, align 8
  %g108 = getelementptr inbounds i64, ptr %arr, i64 108
  %a108 = load i64, ptr %g108, align 8
  %g109 = getelementptr inbounds i64, ptr %arr, i64 109
  %a109 = load i64, ptr %g109, align 8
  %g110 = getelementptr inbounds i64, ptr %arr, i64 110
  %a110 = load i64, ptr %g110, align 8
  %g111 = getelementptr inbounds i64, ptr %arr, i64 111
  %a111 = load i64, ptr %g111, align 8
  %g112 = getelementptr inbounds i64, ptr %arr, i64 112
  %a112 = load i64, ptr %g112, align 8
  %g113 = getelementptr inbounds i64, ptr %arr, i64 113
  %a113 = load i64, ptr %g113, align 8
  %g114 = getelementptr inbounds i64, ptr %arr, i64 114
  %a114 = load i64, ptr %g114, align 8
  %g115 = getelementptr inbounds i64, ptr %arr, i64 115
  %a115 = load i64, ptr %g115, align 8
  %g116 = getelementptr inbounds i64, ptr %arr, i64 116
  %a116 = load i64, ptr %g116, align 8
  %g117 = getelementptr inbounds i64, ptr %arr, i64 117
  %a117 = load i64, ptr %g117, align 8
  %g118 = getelementptr inbounds i64, ptr %arr, i64 118
  %a118 = load i64, ptr %g118, align 8
  %g119 = getelementptr inbounds i64, ptr %arr, i64 119
  %a119 = load i64, ptr %g119, align 8
  %g120 = getelementptr inbounds i64, ptr %arr, i64 120
  %a120 = load i64, ptr %g120, align 8
  %g121 = getelementptr inbounds i64, ptr %arr, i64 121
  %a121 = load i64, ptr %g121, align 8
  %f0 = xor i64 %a0, %a1
  %f1 = xor i64 %f0, %a2
  %f2 = xor i64 %f1, %a3
  %f3 = xor i64 %f2, %a4
  %f4 = xor i64 %f3, %a5
  %f5 = xor i64 %f4, %a6
  %f6 = xor i64 %f5, %a7
  %f7 = xor i64 %f6, %a8
  %f8 = xor i64 %f7, %a9
  %f9 = xor i64 %f8, %a10
  %f10 = xor i64 %f9, %a11
  %f11 = xor i64 %f10, %a12
  %f12 = xor i64 %f11, %a13
  %f13 = xor i64 %f12, %a14
  %f14 = xor i64 %f13, %a15
  %f15 = xor i64 %f14, %a16
  %f16 = xor i64 %f15, %a17
  %f17 = xor i64 %f16, %a18
  %f18 = xor i64 %f17, %a19
  %f19 = xor i64 %f18, %a20
  %f20 = xor i64 %f19, %a21
  %f21 = xor i64 %f20, %a22
  %f22 = xor i64 %f21, %a23
  %f23 = xor i64 %f22, %a24
  %f24 = xor i64 %f23, %a25
  %f25 = xor i64 %f24, %a26
  %f26 = xor i64 %f25, %a27
  %f27 = xor i64 %f26, %a28
  %f28 = xor i64 %f27, %a29
  %f29 = xor i64 %f28, %a30
  %f30 = xor i64 %f29, %a31
  %f31 = xor i64 %f30, %a32
  %f32 = xor i64 %f31, %a33
  %f33 = xor i64 %f32, %a34
  %f34 = xor i64 %f33, %a35
  %f35 = xor i64 %f34, %a36
  %f36 = xor i64 %f35, %a37
  %f37 = xor i64 %f36, %a38
  %f38 = xor i64 %f37, %a39
  %f39 = xor i64 %f38, %a40
  %f40 = xor i64 %f39, %a41
  %f41 = xor i64 %f40, %a42
  %f42 = xor i64 %f41, %a43
  %f43 = xor i64 %f42, %a44
  %f44 = xor i64 %f43, %a45
  %f45 = xor i64 %f44, %a46
  %f46 = xor i64 %f45, %a47
  %f47 = xor i64 %f46, %a48
  %f48 = xor i64 %f47, %a49
  %f49 = xor i64 %f48, %a50
  %f50 = xor i64 %f49, %a51
  %f51 = xor i64 %f50, %a52
  %f52 = xor i64 %f51, %a53
  %f53 = xor i64 %f52, %a54
  %f54 = xor i64 %f53, %a55
  %f55 = xor i64 %f54, %a56
  %f56 = xor i64 %f55, %a57
  %f57 = xor i64 %f56, %a58
  %f58 = xor i64 %f57, %a59
  %f59 = xor i64 %f58, %a60
  %f60 = xor i64 %f59, %a61
  %f61 = xor i64 %f60, %a62
  %f62 = xor i64 %f61, %a63
  %f63 = xor i64 %f62, %a64
  %f64 = xor i64 %f63, %a65
  %f65 = xor i64 %f64, %a66
  %f66 = xor i64 %f65, %a67
  %f67 = xor i64 %f66, %a68
  %f68 = xor i64 %f67, %a69
  %f69 = xor i64 %f68, %a70
  %f70 = xor i64 %f69, %a71
  %f71 = xor i64 %f70, %a72
  %f72 = xor i64 %f71, %a73
  %f73 = xor i64 %f72, %a74
  %f74 = xor i64 %f73, %a75
  %f75 = xor i64 %f74, %a76
  %f76 = xor i64 %f75, %a77
  %f77 = xor i64 %f76, %a78
  %f78 = xor i64 %f77, %a79
  %f79 = xor i64 %f78, %a80
  %f80 = xor i64 %f79, %a81
  %f81 = xor i64 %f80, %a82
  %f82 = xor i64 %f81, %a83
  %f83 = xor i64 %f82, %a84
  %f84 = xor i64 %f83, %a85
  %f85 = xor i64 %f84, %a86
  %f86 = xor i64 %f85, %a87
  %f87 = xor i64 %f86, %a88
  %f88 = xor i64 %f87, %a89
  %f89 = xor i64 %f88, %a90
  %f90 = xor i64 %f89, %a91
  %f91 = xor i64 %f90, %a92
  %f92 = xor i64 %f91, %a93
  %f93 = xor i64 %f92, %a94
  %f94 = xor i64 %f93, %a95
  %f95 = xor i64 %f94, %a96
  %f96 = xor i64 %f95, %a97
  %f97 = xor i64 %f96, %a98
  %f98 = xor i64 %f97, %a99
  %f99 = xor i64 %f98, %a100
  %f100 = xor i64 %f99, %a101
  %f101 = xor i64 %f100, %a102
  %f102 = xor i64 %f101, %a103
  %f103 = xor i64 %f102, %a104
  %f104 = xor i64 %f103, %a105
  %f105 = xor i64 %f104, %a106
  %f106 = xor i64 %f105, %a107
  %f107 = xor i64 %f106, %a108
  %f108 = xor i64 %f107, %a109
  %f109 = xor i64 %f108, %a110
  %f110 = xor i64 %f109, %a111
  %f111 = xor i64 %f110, %a112
  %f112 = xor i64 %f111, %a113
  %f113 = xor i64 %f112, %a114
  %f114 = xor i64 %f113, %a115
  %f115 = xor i64 %f114, %a116
  %f116 = xor i64 %f115, %a117
  %f117 = xor i64 %f116, %a118
  %f118 = xor i64 %f117, %a119
  %f119 = xor i64 %f118, %a120
  %f120 = xor i64 %f119, %a121
  %b0 = add i64 %f120, %a121
  %b1 = add i64 %b0, %a120
  %b2 = add i64 %b1, %a119
  %b3 = add i64 %b2, %a118
  %b4 = add i64 %b3, %a117
  %b5 = add i64 %b4, %a116
  %b6 = add i64 %b5, %a115
  %b7 = add i64 %b6, %a114
  %b8 = add i64 %b7, %a113
  %b9 = add i64 %b8, %a112
  %b10 = add i64 %b9, %a111
  %b11 = add i64 %b10, %a110
  %b12 = add i64 %b11, %a109
  %b13 = add i64 %b12, %a108
  %b14 = add i64 %b13, %a107
  %b15 = add i64 %b14, %a106
  %b16 = add i64 %b15, %a105
  %b17 = add i64 %b16, %a104
  %b18 = add i64 %b17, %a103
  %b19 = add i64 %b18, %a102
  %b20 = add i64 %b19, %a101
  %b21 = add i64 %b20, %a100
  %b22 = add i64 %b21, %a99
  %b23 = add i64 %b22, %a98
  %b24 = add i64 %b23, %a97
  %b25 = add i64 %b24, %a96
  %b26 = add i64 %b25, %a95
  %b27 = add i64 %b26, %a94
  %b28 = add i64 %b27, %a93
  %b29 = add i64 %b28, %a92
  %b30 = add i64 %b29, %a91
  %b31 = add i64 %b30, %a90
  %b32 = add i64 %b31, %a89
  %b33 = add i64 %b32, %a88
  %b34 = add i64 %b33, %a87
  %b35 = add i64 %b34, %a86
  %b36 = add i64 %b35, %a85
  %b37 = add i64 %b36, %a84
  %b38 = add i64 %b37, %a83
  %b39 = add i64 %b38, %a82
  %b40 = add i64 %b39, %a81
  %b41 = add i64 %b40, %a80
  %b42 = add i64 %b41, %a79
  %b43 = add i64 %b42, %a78
  %b44 = add i64 %b43, %a77
  %b45 = add i64 %b44, %a76
  %b46 = add i64 %b45, %a75
  %b47 = add i64 %b46, %a74
  %b48 = add i64 %b47, %a73
  %b49 = add i64 %b48, %a72
  %b50 = add i64 %b49, %a71
  %b51 = add i64 %b50, %a70
  %b52 = add i64 %b51, %a69
  %b53 = add i64 %b52, %a68
  %b54 = add i64 %b53, %a67
  %b55 = add i64 %b54, %a66
  %b56 = add i64 %b55, %a65
  %b57 = add i64 %b56, %a64
  %b58 = add i64 %b57, %a63
  %b59 = add i64 %b58, %a62
  %b60 = add i64 %b59, %a61
  %b61 = add i64 %b60, %a60
  %b62 = add i64 %b61, %a59
  %b63 = add i64 %b62, %a58
  %b64 = add i64 %b63, %a57
  %b65 = add i64 %b64, %a56
  %b66 = add i64 %b65, %a55
  %b67 = add i64 %b66, %a54
  %b68 = add i64 %b67, %a53
  %b69 = add i64 %b68, %a52
  %b70 = add i64 %b69, %a51
  %b71 = add i64 %b70, %a50
  %b72 = add i64 %b71, %a49
  %b73 = add i64 %b72, %a48
  %b74 = add i64 %b73, %a47
  %b75 = add i64 %b74, %a46
  %b76 = add i64 %b75, %a45
  %b77 = add i64 %b76, %a44
  %b78 = add i64 %b77, %a43
  %b79 = add i64 %b78, %a42
  %b80 = add i64 %b79, %a41
  %b81 = add i64 %b80, %a40
  %b82 = add i64 %b81, %a39
  %b83 = add i64 %b82, %a38
  %b84 = add i64 %b83, %a37
  %b85 = add i64 %b84, %a36
  %b86 = add i64 %b85, %a35
  %b87 = add i64 %b86, %a34
  %b88 = add i64 %b87, %a33
  %b89 = add i64 %b88, %a32
  %b90 = add i64 %b89, %a31
  %b91 = add i64 %b90, %a30
  %b92 = add i64 %b91, %a29
  %b93 = add i64 %b92, %a28
  %b94 = add i64 %b93, %a27
  %b95 = add i64 %b94, %a26
  %b96 = add i64 %b95, %a25
  %b97 = add i64 %b96, %a24
  %b98 = add i64 %b97, %a23
  %b99 = add i64 %b98, %a22
  %b100 = add i64 %b99, %a21
  %b101 = add i64 %b100, %a20
  %b102 = add i64 %b101, %a19
  %b103 = add i64 %b102, %a18
  %b104 = add i64 %b103, %a17
  %b105 = add i64 %b104, %a16
  %b106 = add i64 %b105, %a15
  %b107 = add i64 %b106, %a14
  %b108 = add i64 %b107, %a13
  %b109 = add i64 %b108, %a12
  %b110 = add i64 %b109, %a11
  %b111 = add i64 %b110, %a10
  %b112 = add i64 %b111, %a9
  %b113 = add i64 %b112, %a8
  %b114 = add i64 %b113, %a7
  %b115 = add i64 %b114, %a6
  %b116 = add i64 %b115, %a5
  %b117 = add i64 %b116, %a4
  %b118 = add i64 %b117, %a3
  %b119 = add i64 %b118, %a2
  %b120 = add i64 %b119, %a1
  %b121 = add i64 %b120, %a0
  store i64 %b121, ptr %st_ptr, align 8
  %c2 = icmp eq i64 %sel, 0
  br i1 %c2, label %alt, label %hot, !prof !1
hot:
  %v0 = load i64, ptr %p0, align 8
  %v1 = load i64, ptr %p1, align 8
  %t0 = add i64 %v0, %v1
  %r = add i64 %t0, %b121
  ret i64 %r
alt:
  ret i64 %b121
cold:
  call void @ext_sink(i64 %cond)
  ret i64 0
}

; 16. Pure data-speculative load (ld8.a) NEVER sets NaT: unlike ld8.s / ld8.sa,
;     it must emit ZERO ar.unat save/restore and ZERO st8.spill overhead.
define i64 @pure_ld_a_zero_unat_overhead(ptr %p, ptr %q, ptr noalias %arr, i64 %x) {
; WIN-LABEL:   .proc .pure_ld_a_zero_unat_overhead
; ELF-LABEL:   .proc pure_ld_a_zero_unat_overhead
; CHECK-NOT:   ar.unat
; CHECK-NOT:   st8.spill
; CHECK:       ld8.a [[PAREG:r[0-9]+]] = [r33]
; CHECK:       st8 [r32] =
; CHECK:       ld8.c.clr [[PAREG]] = [r33]
; CHECK-NOT:   ar.unat
; CHECK-NOT:   st8.spill
; CHECK:       br.ret.sptk.many b0
entry:
  %a0 = load i64, ptr %arr, align 8
  %t0 = add i64 %a0, %x
  %t1 = xor i64 %t0, 17
  %t2 = add i64 %t1, %a0
  store i64 %t2, ptr %p, align 8
  %v = load i64, ptr %q, align 8
  %r = add i64 %v, %t2
  ret i64 %r
}

!0 = !{!"branch_weights", i32 1, i32 99}
!1 = !{!"branch_weights", i32 40, i32 60}
