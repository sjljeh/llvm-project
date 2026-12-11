; RUN: llc -mtriple=ia64-pc-windows-msvc -O2 -verify-machineinstrs < %s | FileCheck %s --check-prefixes=CHECK,WIN
; RUN: llc -mtriple=ia64-pc-windows-msvc -O2 -enable-new-pm -verify-machineinstrs < %s | FileCheck %s --check-prefixes=CHECK,WIN
; RUN: llc -mtriple=ia64-unknown-linux-gnu -O2 -verify-machineinstrs < %s | FileCheck %s --check-prefixes=CHECK,ELF
; RUN: llc -mtriple=ia64-unknown-linux-gnu -O2 -enable-new-pm -verify-machineinstrs < %s | FileCheck %s --check-prefixes=CHECK,ELF
; RUN: llc -mtriple=ia64-pc-windows-msvc -O0 -verify-machineinstrs < %s | FileCheck %s --check-prefix=O0SPILL
; RUN: llc -mtriple=ia64-pc-windows-msvc -O2 -verify-machineinstrs -filetype=obj < %s | llvm-readobj --unwind - | FileCheck %s --check-prefix=UNWIND

declare dso_local i64 @ext_callee_i64(i64, i64)
declare dso_local double @ext_callee_fp(double)

; Negative GP-elision callees: weak_odr, linkonce_odr, inline-asm.
define weak_odr dso_local i64 @weak_odr_callee(i64 %x) noinline nounwind {
  %r = add i64 %x, 5
  ret i64 %r
}

define linkonce_odr dso_local i64 @linkonce_callee(i64 %x) noinline nounwind {
  %r = add i64 %x, 9
  ret i64 %r
}

define internal i64 @inline_asm_callee(i64 %x) noinline nounwind {
  %r = call i64 asm sideeffect "adds $0 = 1, $1", "=r,r"(i64 %x)
  ret i64 %r
}

; 1. Pure leaf function: volatile scratch GRs only -> zero `alloc`.
; WIN-LABEL: .leaf_no_alloc:
; ELF-LABEL: leaf_no_alloc:
; CHECK-NOT: alloc r
; CHECK:     br.ret.sptk.many b0
define dso_local i64 @leaf_no_alloc(i64 %a, i64 %b, i64 %c) nounwind {
  %t0 = add i64 %a, %b
  %t1 = xor i64 %t0, %c
  %t2 = add i64 %t1, 7
  ret i64 %t2
}

; 2. Call-crossing live ranges allocate to stacked locals r32..r111 BEFORE
;    static CSRs r4..r7, with zero st8.spill/ld8.fill and zero ar.unat.
; WIN-LABEL: .call_crossing_uses_rse_locals:
; ELF-LABEL: call_crossing_uses_rse_locals:
; CHECK:     alloc r{{[0-9]+}} = ar.pfs,
; CHECK-NOT: st8.spill
; CHECK-NOT: ld8.fill
; CHECK-NOT: ar.unat
; CHECK:     br.call.sptk.many b0 =
; CHECK:     br.ret.sptk.many b0
define dso_local i64 @call_crossing_uses_rse_locals(ptr %p) nounwind {
  %a0 = load volatile i64, ptr %p
  %a1 = load volatile i64, ptr %p
  %a2 = load volatile i64, ptr %p
  %a3 = load volatile i64, ptr %p
  %a4 = load volatile i64, ptr %p
  %a5 = load volatile i64, ptr %p
  %a6 = load volatile i64, ptr %p
  %a7 = load volatile i64, ptr %p
  %c  = call i64 @ext_callee_i64(i64 %a0, i64 %a1)
  %s0 = add i64 %c, %a0
  %s1 = add i64 %s0, %a1
  %s2 = add i64 %s1, %a2
  %s3 = add i64 %s2, %a3
  %s4 = add i64 %s3, %a4
  %s5 = add i64 %s4, %a5
  %s6 = add i64 %s5, %a6
  %s7 = add i64 %s6, %a7
  ret i64 %s7
}

; 3. Internal-call-only GP save elision: no SaveGpReg (sol=4: 2 ins + pfs + rp)
;    and zero post-call `mov r1 = rX`.
define internal i64 @internal_helper_two(i64 %x, i64 %y) noinline nounwind {
  %r = add i64 %x, %y
  ret i64 %r
}

; WIN-LABEL: .caller_internal_only_no_gp_save:
; ELF-LABEL: caller_internal_only_no_gp_save:
; CHECK:     alloc r{{[0-9]+}} = ar.pfs, 0, 4, 2, 0
; CHECK-NOT: mov{{[[:space:]]+}}r{{[0-9]+}} = r1
; CHECK-NOT: adds r{{[0-9]+}} = 0, r1
; CHECK:     br.call.sptk.many b0 =
; CHECK-NOT: mov{{[[:space:]]+}}r1 =
; CHECK-NOT: adds r1 = 0,
; CHECK:     br.ret.sptk.many b0
define dso_local i64 @caller_internal_only_no_gp_save(i64 %a, i64 %b) nounwind {
  %v = call i64 @internal_helper_two(i64 %a, i64 %b)
  %r = add i64 %v, 1
  ret i64 %r
}

; 4. Negative GP-elision checks: weak_odr, linkonce_odr, and
;    inline-asm callees MUST preserve and restore GP (r1).
; WIN-LABEL: .caller_weak_odr_saves_gp:
; ELF-LABEL: caller_weak_odr_saves_gp:
; CHECK:     mov{{[[:space:]]+}}r{{[0-9]+}} = r1
; CHECK:     br.call.sptk.many b0 =
; CHECK:     mov{{[[:space:]]+}}r1 = r{{[0-9]+}}
; CHECK:     br.ret.sptk.many b0
define dso_local i64 @caller_weak_odr_saves_gp(i64 %a) nounwind {
  %v = call i64 @weak_odr_callee(i64 %a)
  ret i64 %v
}

; WIN-LABEL: .caller_linkonce_saves_gp:
; ELF-LABEL: caller_linkonce_saves_gp:
; CHECK:     mov{{[[:space:]]+}}r{{[0-9]+}} = r1
; CHECK:     br.call.sptk.many b0 =
; CHECK:     mov{{[[:space:]]+}}r1 = r{{[0-9]+}}
; CHECK:     br.ret.sptk.many b0
define dso_local i64 @caller_linkonce_saves_gp(i64 %a) nounwind {
  %v = call i64 @linkonce_callee(i64 %a)
  ret i64 %v
}

; WIN-LABEL: .caller_inline_asm_callee_saves_gp:
; ELF-LABEL: caller_inline_asm_callee_saves_gp:
; CHECK:     mov{{[[:space:]]+}}r{{[0-9]+}} = r1
; CHECK:     br.call.sptk.many b0 =
; CHECK:     mov{{[[:space:]]+}}r1 = r{{[0-9]+}}
; CHECK:     br.ret.sptk.many b0
define dso_local i64 @caller_inline_asm_callee_saves_gp(i64 %a) nounwind {
  %v = call i64 @inline_asm_callee(i64 %a)
  ret i64 %v
}

; 5. Exact NumIns == 0 and NumOuts == 0 for pure FP-arg function calling pure
;    FP external callee (sol=3: SavePfs, SaveRp, SaveGp; out=0).
; WIN-LABEL: .caller_fp_only_zero_outs:
; ELF-LABEL: caller_fp_only_zero_outs:
; CHECK:     alloc r{{[0-9]+}} = ar.pfs, 0, 3, 0, 0
; CHECK:     br.call.sptk.many b0 =
; CHECK:     br.ret.sptk.many b0
define dso_local double @caller_fp_only_zero_outs(double %x) nounwind {
  %r = call double @ext_callee_fp(double %x)
  ret double %r
}

; 6. Non-speculative vreg spills (exercised at -O0) use plain st8/ld8 with ZERO
;    st8.spill/ld8.fill and ZERO ar.unat save/restore overhead.
; O0SPILL-LABEL: .non_spec_vreg_spill_uses_plain_st8:
; O0SPILL-NOT:   ar.unat
; O0SPILL-NOT:   st8.spill
; O0SPILL-NOT:   ld8.fill
; O0SPILL:       st8 [r{{[0-9]+}}] =
; O0SPILL:       ld8 r{{[0-9]+}} = [r{{[0-9]+}}]
; O0SPILL:       br.ret.sptk.many b0
define dso_local i64 @non_spec_vreg_spill_uses_plain_st8(i64 %a, i64 %b) nounwind {
  %x = add i64 %a, %b
  %c = call i64 @internal_helper_two(i64 %x, i64 %b)
  %r = add i64 %c, %x
  ret i64 %r
}

; 7. Callee-saved static GR (r7 as frame pointer for dynamic alloca) MUST still
;    use NaT-safe st8.spill/ld8.fill + ar.unat save/restore.
; WIN-LABEL: .csr_fp_spill_uses_nat_safe_unat:
; ELF-LABEL: csr_fp_spill_uses_nat_safe_unat:
; CHECK:     mov.m r{{[0-9]+}} = ar.unat
; CHECK:     st8.spill [r{{[0-9]+}}] = r7
; CHECK:     ld8.fill r7 = [r{{[0-9]+}}]
; CHECK:     mov.m ar.unat = r{{[0-9]+}}
; CHECK:     br.ret.sptk.many b0
; UNWIND:    UnwindInformation [
; UNWIND:    P3: unat_gr(gr=r
define dso_local i64 @csr_fp_spill_uses_nat_safe_unat(i64 %n) nounwind {
  %buf = alloca i64, i64 %n, align 16
  store volatile i64 %n, ptr %buf
  %v = load volatile i64, ptr %buf
  ret i64 %v
}
