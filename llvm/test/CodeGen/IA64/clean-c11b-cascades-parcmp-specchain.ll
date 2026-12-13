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

; Verify Commit 11B:
;  1. Multi-way branch cascade collapsing (Case A unpredicated -> .mmi + .bbb,
;     preserving strict B0 -> B1 -> B2 hardware branch priority).
;  2. Predicated guard-ladder cascade collapsing (Case B with loads/chk.s and
;     dual-exit .mbb, plus IfConvertTriangle early-exit predicate renaming).
;  3. Parallel .or.andcm compare folding for compound `||` conditions (same-cycle
;     parallel .or.andcm co-issue) and shared-target multi-way dispatch.
;  4. Speculative ld.s + dependent ALU chain hoisting above chk.s with compact
;     2-bundle cold recovery stubs (rY != rBase && rY != rOther) and SCRA R1
;     cloned-prologue unwind descriptors.
;  5. Negative cases: live-on-L1 clobber safety, volatile/call barriers, and
;     multi-use speculative load rejection.

; UNWIND-WIN:      UnwindInformation [
; UNWIND-WIN:        StartAddress: .text$zy
; UNWIND-WIN:        R1: prologue(rlen=0)
; UNWIND-ELF:      UnwindInformation {
; UNWIND-ELF:        R1: prologue(rlen=0)

declare i64 @sink_a(i64)
declare i64 @sink_b(i64)
declare i64 @sink_c(i64)
declare i64 @sink_d(i64)
declare void @side_effect(i64)

; ---------------------------------------------------------------------------
; Test 1: 3-way switch / guard cascade collapsing (Case A -> .mmi + .bbb)
; ---------------------------------------------------------------------------
define i64 @cascade_3way_bbb(i64 %x, i64 %y) {
; WIN-LABEL: .proc .cascade_3way_bbb
; ELF-LABEL: .proc cascade_3way_bbb
; CHECK:     { .mmi
; CHECK:       cmp.eq.unc [[P1:p[0-9]+]], p0 = 3, r32
; CHECK:       cmp.eq.unc [[P2:p[0-9]+]], p0 = 18, r32
; CHECK:     }
; CHECK:     { .bbb
; CHECK-NEXT:  ([[P1]]) br.cond
; CHECK-NEXT:  ([[P2]]) br.cond
; CHECK-NEXT:  (p{{[0-9]+}}) br.cond
; CHECK-NEXT: }
entry:
  %c1 = icmp eq i64 %x, 3
  br i1 %c1, label %case1, label %check2

check2:
  %c2 = icmp eq i64 %x, 18
  br i1 %c2, label %case2, label %check3

check3:
  %c3 = icmp ugt i64 %y, 1
  br i1 %c3, label %case3, label %fallback

case1:
  %r1 = call i64 @sink_a(i64 %y)
  ret i64 %r1

case2:
  %r2 = call i64 @sink_b(i64 %y)
  ret i64 %r2

case3:
  %r3 = call i64 @sink_c(i64 %x)
  ret i64 %r3

fallback:
  %r4 = call i64 @sink_d(i64 %y)
  ret i64 %r4
}

; ---------------------------------------------------------------------------
; Test 2a: Guard ladder with speculative load + chk.s + early-exit predicate
;          renaming in IfConvertTriangle (verifies renamed predicate is used
;          on the conditional branch, never a stale clobbered predicate).
; ---------------------------------------------------------------------------
define i64 @guard_ladder_chk_triangle(ptr %hdr, i64 %req) {
; WIN-LABEL: .proc .guard_ladder_chk_triangle
; ELF-LABEL: .proc guard_ladder_chk_triangle
; CHECK:     ld8.s [[CAP:r[0-9]+]] = [r32]
; CHECK:     cmp.eq.unc p0, [[PG:p[0-9]+]] = 0, r33
; CHECK:     ([[PG]]) chk.s.{{[mi]}} [[CAP]],
; CHECK:     ([[PG]]) cmp.ltu.unc p0, [[POK:p[0-9]+]] = [[CAP]], r33
; CHECK:     ([[POK]]) br.cond
entry:
  %z = icmp eq i64 %req, 0
  br i1 %z, label %ret_zero, label %check_cap, !prof !0

check_cap:
  %cap = load i64, ptr %hdr, align 8
  %oob = icmp ugt i64 %req, %cap
  br i1 %oob, label %ret_zero2, label %ok, !prof !0

ok:
  %rem = sub i64 %cap, %req
  store i64 %rem, ptr %hdr, align 8
  ret i64 %rem

ret_zero:
  ret i64 0

ret_zero2:
  ret i64 0
}

; ---------------------------------------------------------------------------
; Test 2b: Predicated guard-ladder cascade (Case B with chk.s + dual-exit .mbb)
; ---------------------------------------------------------------------------
define i64 @guard_ladder_case_b_mbb(ptr %hdr, i64 %req) {
; WIN-LABEL: .proc .guard_ladder_case_b_mbb
; ELF-LABEL: .proc guard_ladder_case_b_mbb
; CHECK:     cmp.eq.unc [[P0T:p[0-9]+]], [[P0F:p[0-9]+]] = 0, r33
; CHECK:     ([[P0F]]) chk.s.{{[mi]}}
; CHECK:     ([[P0F]]) cmp.ltu.unc [[POOB:p[0-9]+]], p0 =
; CHECK:     { .mbb
; CHECK:       ([[P0T]]) br.cond
; CHECK:       ([[POOB]]) br.cond
; CHECK:     }
entry:
  %z = icmp eq i64 %req, 0
  br i1 %z, label %err_zero, label %check_cap, !prof !0

check_cap:
  %cap = load i64, ptr %hdr, align 8
  %oob = icmp ult i64 %cap, %req
  br i1 %oob, label %err_oob, label %ok, !prof !0

ok:
  %rem = sub i64 %cap, %req
  %rok = call i64 @sink_c(i64 %rem)
  ret i64 %rok

err_zero:
  %rz = call i64 @sink_a(i64 %req)
  ret i64 %rz

err_oob:
  %ro = call i64 @sink_b(i64 %req)
  ret i64 %ro
}

; ---------------------------------------------------------------------------
; Test 3: Parallel .or.andcm compare folding for compound `||` diamond
;         (zero conditional branches, two .or.andcm co-issued in one cycle!)
; ---------------------------------------------------------------------------
define i64 @parcmp_or_andcm_diamond(i64 %x, i64 %a, i64 %b) {
; WIN-LABEL: .proc .parcmp_or_andcm_diamond
; ELF-LABEL: .proc parcmp_or_andcm_diamond
; CHECK:     cmp.eq.unc [[PT:p[0-9]+]], [[PF:p[0-9]+]] = 3, r32
; CHECK:     { .{{mmi|mii}}
; CHECK-NEXT:  cmp.eq.or.andcm [[PT]], [[PF]] = 6, r32
; CHECK-NEXT:  cmp.eq.or.andcm p0, [[PF]] = 12, r32
; CHECK-NOT: br.cond
; CHECK:     ([[PF]]) adds r8 = 0,
; CHECK:     br.ret.sptk.many b0
entry:
  %c1 = icmp eq i64 %x, 3
  br i1 %c1, label %hit, label %try2

try2:
  %c2 = icmp eq i64 %x, 6
  br i1 %c2, label %hit, label %try3

try3:
  %c3 = icmp eq i64 %x, 12
  br i1 %c3, label %hit, label %miss

hit:
  %v1 = add i64 %a, 11
  ret i64 %v1

miss:
  %v2 = add i64 %b, 29
  ret i64 %v2
}

; ---------------------------------------------------------------------------
; Test 4: Shared-target multi-way dispatch (.or.andcm + .bbb)
; ---------------------------------------------------------------------------
define i64 @parcmp_multiway_switch(i64 %m, i64 %k) {
; WIN-LABEL: .proc .parcmp_multiway_switch
; ELF-LABEL: .proc parcmp_multiway_switch
; CHECK:     cmp4.eq.unc [[PS:p[0-9]+]], p{{[0-9]+}} = 3, r32
; CHECK:     cmp4.eq.or.andcm [[PS]], p{{[0-9]+}} = 6, r32
; CHECK:     { .bbb
; CHECK-NEXT:  ([[PS]]) br.cond
; CHECK-NEXT:  (p{{[0-9]+}}) br.cond
; CHECK-NEXT:  (p{{[0-9]+}}) br.cond
; CHECK-NEXT: }
entry:
  %m32 = trunc i64 %m to i32
  %c1 = icmp eq i32 %m32, 3
  br i1 %c1, label %hit_shared, label %chk2

chk2:
  %c2 = icmp eq i32 %m32, 6
  br i1 %c2, label %hit_shared, label %chk3

chk3:
  %c3 = icmp eq i32 %m32, 18
  br i1 %c3, label %hit_b, label %chk4

chk4:
  %c4 = icmp ugt i64 %k, 1
  br i1 %c4, label %hit_c, label %hit_d

hit_shared:
  %ra = call i64 @sink_a(i64 %k)
  ret i64 %ra

hit_b:
  %rb = call i64 @sink_b(i64 %k)
  ret i64 %rb

hit_c:
  %rc = call i64 @sink_c(i64 %m)
  ret i64 %rc

hit_d:
  %rd = call i64 @sink_d(i64 %k)
  ret i64 %rd
}

; ---------------------------------------------------------------------------
; Test 5: Speculative ld.s + dependent ALU (`adds`) chain hoisting above chk.s
;         (2-cycle dominating block gives free Cycle 1 slot for dependent ALU)
; ---------------------------------------------------------------------------
define i64 @spec_chain_adds(ptr %p, i64 %tag) {
; WIN-LABEL: .proc .spec_chain_adds
; ELF-LABEL: .proc spec_chain_adds
; CHECK:     ld8.s [[LREG:r[0-9]+]] = [r32]
; CHECK:     adds [[YREG:r[0-9]+]] = 17, [[LREG]]
; CHECK:     chk.s.{{[mi]}} [[YREG]], [[REC:[\.\$]Lchk_rec[0-9]+]]
; WIN:       .section .text$zy
; ELF:       .section .text.cold
; CHECK:     [[REC]]:
; CHECK:     ld8 [[YREG]] = [r32]
; CHECK:     adds [[YREG]] = 17, [[YREG]]
entry:
  %h1 = add i64 %tag, 5
  %h2 = xor i64 %h1, 3
  %isnull = icmp eq i64 %h2, 0
  br i1 %isnull, label %early, label %hot, !prof !1

hot:
  %v = load i64, ptr %p, align 8
  %y = add i64 %v, 17
  %z = xor i64 %y, %h2
  ret i64 %z

early:
  ret i64 %h2
}

; ---------------------------------------------------------------------------
; Test 6: Speculative ld.s + binary reg-reg ALU (`shladd`) chain hoisting
;         verifying @earlyclobber guarantees rY != rBase && rY != rOther
; ---------------------------------------------------------------------------
define i64 @spec_chain_shladd(ptr %p, i64 %bias, i64 %tag) {
; WIN-LABEL: .proc .spec_chain_shladd
; ELF-LABEL: .proc spec_chain_shladd
; CHECK:     ld8.s [[LREG2:r[0-9]+]] = [r32]
; CHECK:     shladd [[YREG2:r[0-9]+]] = [[LREG2]], 2, r33
; CHECK:     chk.s.{{[mi]}} [[YREG2]], [[REC2:[\.\$]Lchk_rec[0-9]+]]
; CHECK:     [[REC2]]:
; CHECK:     ld8 [[YREG2]] = [r32]
; CHECK:     shladd [[YREG2]] = [[YREG2]], 2, r33
entry:
  %h1 = add i64 %tag, 9
  %h2 = xor i64 %h1, 7
  %isnull = icmp eq i64 %h2, 0
  br i1 %isnull, label %early, label %hot, !prof !1

hot:
  %v = load i64, ptr %p, align 8
  %sh = shl i64 %v, 2
  %y = add i64 %sh, %bias
  %z = xor i64 %y, %h2
  ret i64 %z

early:
  ret i64 %h2
}

; ---------------------------------------------------------------------------
; Test 7: Speculative ld.s + I-unit ALU (`extr.u`) chain hoisting above chk.s
;         with compact 2-bundle (.mmi + .mib) cold recovery stub + resume br!
; ---------------------------------------------------------------------------
define i64 @spec_chain_extru(ptr %p, i64 %tag) {
; WIN-LABEL: .proc .spec_chain_extru
; ELF-LABEL: .proc spec_chain_extru
; CHECK:     ld8.s [[LREG3:r[0-9]+]] = [r32]
; CHECK:     extr.u [[YREG3:r[0-9]+]] = [[LREG3]], 4, 12
; CHECK:     chk.s.{{[mi]}} [[YREG3]], [[REC3:[\.\$]Lchk_rec[0-9]+]]
; CHECK:     [[REC3]]:
; CHECK:     ld8 [[YREG3]] = [r32]
; CHECK:     extr.u [[YREG3]] = [[YREG3]], 4, 12
; CHECK:     br.cond.sptk.many
entry:
  %h1 = add i64 %tag, 11
  %h2 = xor i64 %h1, 5
  %isnull = icmp eq i64 %h2, 0
  br i1 %isnull, label %early, label %hot, !prof !1

hot:
  %v = load i64, ptr %p, align 8
  %s = lshr i64 %v, 4
  %y = and i64 %s, 4095
  %r = call i64 @sink_a(i64 %y)
  ret i64 %r

early:
  ret i64 %h2
}

; ---------------------------------------------------------------------------
; Test 8 (Negative): Never collapse across volatile loads or calls
; ---------------------------------------------------------------------------
define i64 @neg_no_collapse_volatile_or_call(ptr %vp, i64 %x) {
; WIN-LABEL: .proc .neg_no_collapse_volatile_or_call
; ELF-LABEL: .proc neg_no_collapse_volatile_or_call
; CHECK-NOT: { .bbb
; CHECK:     br.call
entry:
  %c1 = icmp eq i64 %x, 0
  br i1 %c1, label %exit0, label %mid

mid:
  %vv = load volatile i64, ptr %vp, align 8
  call void @side_effect(i64 %vv)
  %c2 = icmp eq i64 %vv, 7
  br i1 %c2, label %exit1, label %exit2

exit0:
  ret i64 1

exit1:
  ret i64 2

exit2:
  ret i64 3
}

; ---------------------------------------------------------------------------
; Test 9 (Negative): Never hoist a multi-use speculative load's dependent ALU
;                    into PSEUDO_CHK_S_CHAIN (check ld8.s directly instead).
; ---------------------------------------------------------------------------
define i64 @neg_no_chain_multiuse(ptr %p, i64 %tag) {
; WIN-LABEL: .proc .neg_no_chain_multiuse
; ELF-LABEL: .proc neg_no_chain_multiuse
; CHECK:     ld8.s [[MREG:r[0-9]+]] = [r32]
; CHECK-NOT: adds {{.*}} = 17, [[MREG]]
; CHECK:     chk.s.{{[mi]}} [[MREG]], [[MREC:[\.\$]Lchk_rec[0-9]+]]
; CHECK:     adds {{.*}} = 17, [[MREG]]
; CHECK:     [[MREC]]:
; CHECK:     ld8 [[MREG]] = [r32]
; CHECK:     br.cond.sptk.many
entry:
  %h1 = add i64 %tag, 13
  %h2 = xor i64 %h1, 9
  %isnull = icmp eq i64 %h2, 0
  br i1 %isnull, label %early, label %hot, !prof !1

hot:
  %v = load i64, ptr %p, align 8
  %y = add i64 %v, 17
  %z = xor i64 %y, %v
  %w = add i64 %z, %h2
  ret i64 %w

early:
  ret i64 %h2
}

; ---------------------------------------------------------------------------
; Test 10: Safe post-RA hoisting of remapped outgoing arg ($out0 -> r37) only
;          when dead on alternate exits: case1/case2 still materialize r37=r33
;          before calling sink_a/sink_b without clobbering %y.
; ---------------------------------------------------------------------------
define i64 @neg_no_clobber_live_on_l1(i64 %x, i64 %y) {
; WIN-LABEL: .proc .neg_no_clobber_live_on_l1
; ELF-LABEL: .proc neg_no_clobber_live_on_l1
; CHECK:     mov{{[ \t]+}}r37 = r32
; CHECK:     { .bbb
; CHECK:     br.call.sptk.many b0 = {{.*}}sink_c
; CHECK:     mov{{[ \t]+}}r37 = r33
; CHECK:     br.call.sptk.many b0 = {{.*}}sink_a
; CHECK:     mov{{[ \t]+}}r37 = r33
; CHECK:     br.call.sptk.many b0 = {{.*}}sink_b
; CHECK:     br.call.sptk.many b0 = {{.*}}sink_d
entry:
  %c1 = icmp eq i64 %x, 3
  br i1 %c1, label %case1, label %check2

check2:
  %c2 = icmp eq i64 %x, 18
  br i1 %c2, label %case2, label %check3

check3:
  %c3 = icmp ugt i64 %y, 1
  br i1 %c3, label %case3, label %fallback

case1:
  %r1 = call i64 @sink_a(i64 %y)
  ret i64 %r1

case2:
  %r2 = call i64 @sink_b(i64 %y)
  ret i64 %r2

case3:
  %r3 = call i64 @sink_c(i64 %x)
  ret i64 %r3

fallback:
  %r4 = call i64 @sink_d(i64 %x)
  ret i64 %r4
}

; ---------------------------------------------------------------------------
; Test 11 (Negative): Do NOT hoist an op that clobbers a register truly live
;                     on an alternate exit (both exits are real calls so
;                     if-conversion does not predicate them).
; ---------------------------------------------------------------------------
define i64 @neg_no_clobber_truly_live_on_alt_exit(i64 %x, i64 %y, i64 %cond) {
; WIN-LABEL: .proc .neg_no_clobber_truly_live_on_alt_exit
; ELF-LABEL: .proc neg_no_clobber_truly_live_on_alt_exit
; CHECK:     adds [[LIVE:r[0-9]+]] = 5, r32
; CHECK:     br.cond
; CHECK:     br.call.sptk.many b0 = {{.*}}sink_b
; CHECK:     mov{{[ \t]+}}r{{[0-9]+}} = [[LIVE]]
; CHECK:     br.call.sptk.many b0 = {{.*}}sink_a
entry:
  %base = add i64 %x, 5
  %c = icmp eq i64 %base, %cond
  br i1 %c, label %early, label %hot, !prof !0

early:
  %r1 = call i64 @sink_a(i64 %base)
  ret i64 %r1

hot:
  %alt = add i64 %y, 99
  %r2 = call i64 @sink_b(i64 %alt)
  ret i64 %r2
}

!0 = !{!"branch_weights", i32 1, i32 99}
!1 = !{!"branch_weights", i32 1, i32 100}
