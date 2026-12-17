; RUN: llc -mtriple=ia64-pc-windows-msvc -mcpu=itanium2 -O2 -verify-machineinstrs < %s \
; RUN:   | FileCheck %s --check-prefixes=CHECK,WIN
; RUN: llc -mtriple=ia64-pc-windows-msvc -mcpu=itanium2 -O2 -enable-new-pm -verify-machineinstrs < %s \
; RUN:   | FileCheck %s --check-prefixes=CHECK,WIN
; RUN: llc -mtriple=ia64-unknown-linux-gnu -mcpu=itanium2 -O2 -verify-machineinstrs < %s \
; RUN:   | FileCheck %s --check-prefixes=CHECK,ELF
; RUN: llc -mtriple=ia64-pc-windows-msvc -mcpu=itanium2 -O2 -filetype=obj < %s \
; RUN:   -o %t.win.obj
; RUN: llvm-readobj --unwind %t.win.obj | FileCheck %s --check-prefix=UNWIND-WIN
; RUN: llc -mtriple=ia64-pc-windows-msvc -mcpu=itanium2 -O2 < %s -o %t.win.s
; RUN: llvm-ias -N so -F COFF32_PLUS -X explicit -o %t.win.ias.obj %t.win.s

; Verify Commit 18 improvements:
;   1. Multi-hop control-speculative pointer chasing (`ld8.s -> adds -> ld8.s`)
;      with sound cold recovery stubs replaying `adds Dst = off, Base ;; ld8 Dst = [Dst]`.
;   2. Direct 2-hop pointer chasing (`ld8.s -> ld8.s`) checking both hops cleanly.
;   3. Wider intra-block ALAT data speculation with 2-op integer address chains
;      (`zxt4/shladd + adds + ld.a`) and skipping zero-gain `st; ld; st` byte copies.
;   4. Pre-RA SSA redundant `sxt4`/`zxt4` elimination across PHI / constant /
;      narrow-load / demanded-bits (`cmp4`/`st4`) chains, plus `cmpxchg4` constant
;      zero-extension elision.
;   5. Eliding dead post-call GP restore (`mov r1 = rSave`) after unconditional
;      `noreturn` calls while preserving GP restores on returning calls.

declare void @ext_sink(i64)
declare void @ext_noreturn(i64) noreturn
declare i64 @ext_returning(i64)

; 1. Multi-hop pointer chase `p1 = *pp; v = *(p1 + 128)` hoisted above a likely
;    guard branch into open cycles of entry. Both ld8.s hops hoist, and the
;    second recovery stub replays `adds Dst = 128, Base ;; ld8 Dst = [Dst]`.
define i64 @multihop_addr_load_chase(ptr %pp, i64 %cond, i64 %a, i64 %b) nofree {
; WIN-LABEL:   .proc .multihop_addr_load_chase
; ELF-LABEL:   .proc multihop_addr_load_chase
; CHECK:       ld8.s [[P1:r[0-9]+]] = [{{r[0-9]+}}]
; CHECK:       adds [[ADDR:r[0-9]+]] = 128, [[P1]]
; CHECK:       ld8.s [[VAL:r[0-9]+]] = [[[ADDR]]]
; CHECK:       chk.s.{{[mi]}} [[P1]],
; CHECK:       chk.s.{{[mi]}} [[VAL]], [[REC2:[\.\$]Lchk_rec[0-9]+]]
; CHECK:       [[REC2]]:
; CHECK:       adds [[VAL]] = 128, [[P1]]
; CHECK:       ld8 [[VAL]] = [[[VAL]]]
entry:
  %t0 = add i64 %a, %b
  %t1 = xor i64 %t0, 17
  %t2 = add i64 %t1, %cond
  %cmp = icmp eq i64 %t2, 0
  br i1 %cmp, label %cold, label %hot, !prof !0
hot:
  %p1 = load ptr, ptr %pp, align 8
  %gep = getelementptr inbounds i8, ptr %p1, i64 128
  %v = load i64, ptr %gep, align 8
  %res = add i64 %v, %t1
  %p1_i = ptrtoint ptr %p1 to i64
  %out = xor i64 %res, %p1_i
  ret i64 %out
cold:
  call void @ext_sink(i64 %a)
  ret i64 0
}

; 2. Direct 2-hop pointer chase `p1 = *pp; v = *p1` with both hops checked
;    against the checked pointer base.
define i64 @multihop_direct_ptr_chase(ptr %pp, i64 %cond, i64 %a, i64 %b) nofree {
; WIN-LABEL:   .proc .multihop_direct_ptr_chase
; ELF-LABEL:   .proc multihop_direct_ptr_chase
; CHECK:       ld8.s [[P1:r[0-9]+]] = [{{r[0-9]+}}]
; CHECK:       ld8.s [[VAL:r[0-9]+]] = [[[P1]]]
; CHECK:       chk.s.{{[mi]}} [[P1]],
; CHECK:       chk.s.{{[mi]}} [[VAL]], [[REC2:[\.\$]Lchk_rec[0-9]+]]
; CHECK:       [[REC2]]:
; CHECK:       ld8 [[VAL]] = [[[P1]]]
entry:
  %t0 = add i64 %a, %b
  %t1 = xor i64 %t0, 31
  %cmp = icmp eq i64 %cond, 0
  br i1 %cmp, label %cold, label %hot, !prof !0
hot:
  %p1 = load ptr, ptr %pp, align 8
  %v = load i64, ptr %p1, align 8
  %res = add i64 %v, %t1
  ret i64 %res
cold:
  call void @ext_sink(i64 %a)
  ret i64 0
}

; 3. Intra-block ALAT data speculation with a 2-op integer address chain
;    (`shladd` + `adds`) hoisted past a delayed may-alias store.
define i64 @intra_alat_two_op_int_addr(ptr %dst, ptr %src, i64 %idx, i64 %a, i64 %b) {
; WIN-LABEL:   .proc .intra_alat_two_op_int_addr
; ELF-LABEL:   .proc intra_alat_two_op_int_addr
; CHECK:       ld8.a [[VAL:r[0-9]+]] = [{{r[0-9]+}}]
; CHECK:       st8 [{{r[0-9]+}}] =
; CHECK:       ld8.c.clr [[VAL]] = [{{r[0-9]+}}]
entry:
  %t0 = add i64 %a, %b
  %t1 = xor i64 %t0, 7
  %t2 = add i64 %t1, %a
  %t3 = xor i64 %t2, %b
  store i64 %t3, ptr %dst, align 8
  %elt = getelementptr inbounds i64, ptr %src, i64 %idx
  %off = getelementptr inbounds i8, ptr %elt, i64 16
  %v = load i64, ptr %off, align 8
  %res = add i64 %v, %t3
  ret i64 %res
}

; 4. Negative: pure unrolled byte copy (`st1; ld1; st1`) where a 1-cycle integer
;    load's sole user is a store in the same block MUST NOT waste M-slots on
;    intra-block `ld1.a` + `ld1.c.clr`.
define void @neg_intra_alat_store_copy(ptr %dst, ptr %src, i8 %v0) {
; WIN-LABEL:   .proc .neg_intra_alat_store_copy
; ELF-LABEL:   .proc neg_intra_alat_store_copy
; CHECK-NOT:   ld1.a
; CHECK-NOT:   ld1.c.clr
; CHECK:       br.ret.sptk.many b0
entry:
  store i8 %v0, ptr %dst, align 1
  %p1 = getelementptr inbounds i8, ptr %src, i64 1
  %b1 = load i8, ptr %p1, align 1
  %d1 = getelementptr inbounds i8, ptr %dst, i64 1
  store i8 %b1, ptr %d1, align 1
  %p2 = getelementptr inbounds i8, ptr %src, i64 2
  %b2 = load i8, ptr %p2, align 1
  %d2 = getelementptr inbounds i8, ptr %dst, i64 2
  store i8 %b2, ptr %d2, align 1
  ret void
}

; 5. Redundant `sxt4` elimination across a PHI of small constants and narrow
;    zero-extending loads (`ld2` has 48 leading zero bits => SignBits >= 33).
define i64 @opt_ext_phi_const_and_ld2(i1 %cond, ptr %p16) {
; WIN-LABEL:   .proc .opt_ext_phi_const_and_ld2
; ELF-LABEL:   .proc opt_ext_phi_const_and_ld2
; CHECK-NOT:   sxt4
; CHECK:       br.ret.sptk.many b0
entry:
  br i1 %cond, label %then, label %else
then:
  %v16 = load i16, ptr %p16, align 2
  %z32 = zext i16 %v16 to i32
  br label %join
else:
  br label %join
join:
  %phi = phi i32 [ %z32, %then ], [ 10, %else ]
  %ext = sext i32 %phi to i64
  ret i64 %ext
}

; 6. Redundant `zxt4` elision on `cmpxchg4` with a small constant expected value.
define i32 @opt_ext_cmpxchg4_const(ptr %p, i32 %newv) {
; WIN-LABEL:   .proc .opt_ext_cmpxchg4_const
; ELF-LABEL:   .proc opt_ext_cmpxchg4_const
; CHECK-NOT:   zxt4
; CHECK:       cmpxchg4.acq
entry:
  %pair = cmpxchg ptr %p, i32 2, i32 %newv acq_rel monotonic
  %old = extractvalue { i32, i1 } %pair, 0
  ret i32 %old
}

; 7. Dead post-call GP restore elision on an unconditional `noreturn` call
;    terminating an unreachable block, while a returning call in the sibling
;    arm still restores `r1`.
define i64 @elide_dead_gp_restore_noreturn(i1 %fail, i64 %x) {
; WIN-LABEL:   .proc .elide_dead_gp_restore_noreturn
; ELF-LABEL:   .proc elide_dead_gp_restore_noreturn
; CHECK:       br.call.sptk.many b0 = {{(\.)?}}ext_returning
; CHECK:       mov r1 = r{{[0-9]+}}
; CHECK:       br.ret.sptk.many b0
; CHECK:       br.call.sptk.many b0 = {{(\.)?}}ext_noreturn
; CHECK-NOT:   mov r1 =
; CHECK:       .endp
entry:
  br i1 %fail, label %abort_bb, label %ok_bb, !prof !1
ok_bb:
  %r = call i64 @ext_returning(i64 %x)
  %s = add i64 %r, 1
  ret i64 %s
abort_bb:
  call void @ext_noreturn(i64 %x)
  unreachable
}

; UNWIND-WIN: UnwindInformation
; UNWIND-WIN-NOT: Error
; UNWIND-WIN-NOT: Malformed

!0 = !{!"branch_weights", i32 1, i32 19}
!1 = !{!"branch_weights", i32 1, i32 99}
