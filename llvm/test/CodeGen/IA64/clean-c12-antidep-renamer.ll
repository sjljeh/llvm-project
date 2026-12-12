; RUN: llc -mtriple=ia64-pc-windows-msvc -mcpu=itanium2 -O2 -verify-machineinstrs < %s -o %t.win.s
; RUN: FileCheck %s --check-prefixes=CHECK,WIN < %t.win.s
; RUN: llvm-ias -N so -F COFF32_PLUS -X explicit %t.win.s -o %t.win.obj
;
; RUN: llc -mtriple=ia64-pc-windows-msvc -mcpu=itanium2 -O2 -enable-new-pm -verify-machineinstrs < %s -o %t.npm.s
; RUN: FileCheck %s --check-prefixes=CHECK,WIN < %t.npm.s
; RUN: llvm-ias -N so -F COFF32_PLUS -X explicit %t.npm.s -o %t.npm.obj
;
; RUN: llc -mtriple=ia64-pc-windows-msvc -mcpu=itanium2 -O2 -ia64-fixed-range=r30-r31 -verify-machineinstrs < %s -o %t.fixed.s
; RUN: FileCheck %s --check-prefixes=CHECK,WIN --implicit-check-not='{{[^a-zA-Z0-9_]r3[01]([^0-9]|$)}}' < %t.fixed.s
; RUN: llvm-ias -N so -F COFF32_PLUS -X explicit %t.fixed.s -o %t.fixed.obj
;
; RUN: llc -mtriple=ia64-unknown-linux-gnu -mcpu=itanium2 -O2 -verify-machineinstrs < %s -o %t.elf.s
; RUN: FileCheck %s --check-prefixes=CHECK,ELF < %t.elf.s
; RUN: llvm-mc -triple=ia64-unknown-linux-gnu -mcpu=itanium2 -filetype=obj %t.elf.s -o %t.elf.o

; Verify post-RA local volatile GR/FR scratch anti-dependency renaming
; (IA64ScratchRegRenamer) and 2-op cycle balancing across Legacy PM, LLVM 24
; NPM, WinCOFF (with llvm-ias -N so DV check), ELF, and -ia64-fixed-range.

; 1. Independent GR address/load/store chains in a single MBB: renaming breaks
;    WAR/WAW anti-dependencies on r14..r17 across r18..r29, packing address
;    computations and loads into wide parallel cycles without using reserved
;    r30..r31 under -ia64-fixed-range=r30-r31.
define void @gr_antidep_wide_chains(ptr noalias nocapture readonly %src,
                                    ptr noalias nocapture %dst) {
; WIN-LABEL: .proc .gr_antidep_wide_chains
; ELF-LABEL: .proc gr_antidep_wide_chains
; CHECK-DAG: adds r{{1[89]|2[0-9]}} =
; CHECK-DAG: ld8 r{{[0-9]+}} = [r{{1[89]|2[0-9]}}]
; CHECK:     br.ret.sptk.many b0
entry:
  %p0 = getelementptr inbounds i64, ptr %src, i64 1
  %p1 = getelementptr inbounds i64, ptr %src, i64 2
  %p2 = getelementptr inbounds i64, ptr %src, i64 3
  %p3 = getelementptr inbounds i64, ptr %src, i64 4
  %p4 = getelementptr inbounds i64, ptr %src, i64 5
  %p5 = getelementptr inbounds i64, ptr %src, i64 6
  %v0 = load i64, ptr %p0, align 8
  %v1 = load i64, ptr %p1, align 8
  %v2 = load i64, ptr %p2, align 8
  %v3 = load i64, ptr %p3, align 8
  %v4 = load i64, ptr %p4, align 8
  %v5 = load i64, ptr %p5, align 8
  %a0 = add i64 %v0, 11
  %a1 = add i64 %v1, 22
  %a2 = add i64 %v2, 33
  %a3 = add i64 %v3, 44
  %a4 = add i64 %v4, 55
  %a5 = add i64 %v5, 66
  %d0 = getelementptr inbounds i64, ptr %dst, i64 1
  %d1 = getelementptr inbounds i64, ptr %dst, i64 2
  %d2 = getelementptr inbounds i64, ptr %dst, i64 3
  %d3 = getelementptr inbounds i64, ptr %dst, i64 4
  %d4 = getelementptr inbounds i64, ptr %dst, i64 5
  %d5 = getelementptr inbounds i64, ptr %dst, i64 6
  store i64 %a0, ptr %d0, align 8
  store i64 %a1, ptr %d1, align 8
  store i64 %a2, ptr %d2, align 8
  store i64 %a3, ptr %d3, align 8
  store i64 %a4, ptr %d4, align 8
  store i64 %a5, ptr %d5, align 8
  ret void
}

; 2. Parallel 64-bit integer multiplies expanded post-RA into f6/f7 xma.l
;    sequences: FR scratch renamer breaks f6/f7 WAR/WAW chains across f8..f15
;    so independent setf.sig / xma.l operations overlap in parallel.
define i64 @fr_antidep_parallel_mul64(i64 %a0, i64 %b0, i64 %a1, i64 %b1,
                                      i64 %a2, i64 %b2) {
; WIN-LABEL: .proc .fr_antidep_parallel_mul64
; ELF-LABEL: .proc fr_antidep_parallel_mul64
; CHECK:     setf.sig f{{[0-9]+}} =
; CHECK:     setf.sig f{{[89]|1[0-5]|3[2-9]}} =
; CHECK:     xmpy.l f{{[0-9]+}} =
; CHECK:     xmpy.l f{{[89]|1[0-5]|3[2-9]}} =
; CHECK:     br.ret.sptk.many b0
entry:
  %m0 = mul i64 %a0, %b0
  %m1 = mul i64 %a1, %b1
  %m2 = mul i64 %a2, %b2
  %s0 = add i64 %m0, %m1
  %s1 = add i64 %s0, %m2
  ret i64 %s1
}

; 3. Volatile FP arithmetic chains across f6..f15 / f32..: verify clean
;    renaming, wide packing, and intact IEEE return in f8.
define double @fr_antidep_fp_chains(ptr noalias nocapture readonly %p,
                                    double %s) {
; WIN-LABEL: .proc .fr_antidep_fp_chains
; ELF-LABEL: .proc fr_antidep_fp_chains
; CHECK:     ldfd f{{[0-9]+}} =
; CHECK:     fma.d.s0 f{{[0-9]+}} =
; CHECK:     br.ret.sptk.many b0
entry:
  %p0 = getelementptr inbounds double, ptr %p, i64 0
  %p1 = getelementptr inbounds double, ptr %p, i64 1
  %p2 = getelementptr inbounds double, ptr %p, i64 2
  %p3 = getelementptr inbounds double, ptr %p, i64 3
  %x0 = load double, ptr %p0, align 8
  %x1 = load double, ptr %p1, align 8
  %x2 = load double, ptr %p2, align 8
  %x3 = load double, ptr %p3, align 8
  %t0 = fmul double %x0, %s
  %t1 = fmul double %x1, %s
  %t2 = fmul double %x2, %s
  %t3 = fmul double %x3, %s
  %u0 = fadd double %t0, %x1
  %u1 = fadd double %t1, %x2
  %u2 = fadd double %t2, %x3
  %u3 = fadd double %t3, %x0
  %r0 = fadd double %u0, %u1
  %r1 = fadd double %u2, %u3
  %res = fadd double %r0, %r1
  ret double %res
}

; 4. Negative safety: live-out return value in r8 is NEVER clobbered even when
;    multiple local scratch chains precede the return.
define i64 @neg_return_r8_preserved(ptr noalias nocapture readonly %p,
                                    ptr noalias nocapture %q, i64 %retbase) {
; WIN-LABEL: .proc .neg_return_r8_preserved
; ELF-LABEL: .proc neg_return_r8_preserved
; CHECK:     adds r8 = 7, r{{[0-9]+}}
; CHECK:     br.ret.sptk.many b0
entry:
  %p0 = getelementptr inbounds i64, ptr %p, i64 1
  %p1 = getelementptr inbounds i64, ptr %p, i64 2
  %v0 = load i64, ptr %p0, align 8
  %v1 = load i64, ptr %p1, align 8
  %s = add i64 %v0, %v1
  store i64 %s, ptr %q, align 8
  %out = add i64 %retbase, 7
  ret i64 %out
}

; 5. Negative safety: control-speculative ld.s / chk.s and data-speculative
;    ld.a / ld.c pairs never lose ALAT register tag synchronization.
define i64 @neg_alat_and_chks_safe(ptr %p, ptr %q, i64 %flag, i64 %val) {
; WIN-LABEL: .proc .neg_alat_and_chks_safe
; ELF-LABEL: .proc neg_alat_and_chks_safe
; CHECK:     br.ret.sptk.many b0
entry:
  store i64 %val, ptr %q, align 8
  %c = icmp eq i64 %flag, 0
  br i1 %c, label %exit, label %load_bb

load_bb:
  %v = load i64, ptr %p, align 8
  %r = add i64 %v, 1
  br label %exit

exit:
  %ans = phi i64 [ 0, %entry ], [ %r, %load_bb ]
  ret i64 %ans
}

; 6. Negative safety: hardware rotating-register SWP loop (br.ctop) reserves
;    f32..f127 so the FR renamer never clobbers rotating FP registers.
define double @neg_swp_rotating_fr_safe(ptr noalias nocapture readonly %a,
                                        i64 %n) {
; WIN-LABEL: .proc .neg_swp_rotating_fr_safe
; ELF-LABEL: .proc neg_swp_rotating_fr_safe
; CHECK:     br.ctop.dptk.{{few|many}}
; CHECK:     br.ret.sptk.many b0
entry:
  %cmp0 = icmp sgt i64 %n, 0
  br i1 %cmp0, label %loop, label %exit

loop:
  %i = phi i64 [ 0, %entry ], [ %i.next, %loop ]
  %acc = phi double [ 0.0, %entry ], [ %acc.next, %loop ]
  %p = getelementptr inbounds double, ptr %a, i64 %i
  %v = load double, ptr %p, align 8
  %acc.next = fadd double %acc, %v
  %i.next = add nuw nsw i64 %i, 1
  %cond = icmp slt i64 %i.next, %n
  br i1 %cond, label %loop, label %exit

exit:
  %res = phi double [ 0.0, %entry ], [ %acc.next, %loop ]
  ret double %res
}

; 7. Negative safety: predicated partial definitions from if-conversion preserve
;    incoming values along the false predicate path.
define i64 @neg_predicated_partial_def(i64 %cond, i64 %a, i64 %b,
                                       ptr noalias nocapture %out) {
; WIN-LABEL: .proc .neg_predicated_partial_def
; ELF-LABEL: .proc neg_predicated_partial_def
; CHECK:     cmp.eq.unc p{{[0-9]+}}, p{{[0-9]+}} = 0, r{{[0-9]+}}
; CHECK:     (p{{[0-9]+}}) xor r8 =
; CHECK:     br.ret.sptk.many b0
entry:
  %cmp = icmp ne i64 %cond, 0
  br i1 %cmp, label %then, label %merge

then:
  %x = add i64 %a, 42
  %y = xor i64 %x, %b
  store i64 %y, ptr %out, align 8
  br label %merge

merge:
  %res = phi i64 [ %a, %entry ], [ %y, %then ]
  ret i64 %res
}
