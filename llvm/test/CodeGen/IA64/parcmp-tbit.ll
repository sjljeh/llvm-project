; RUN: llc -mtriple=ia64-pc-windows-msvc -mcpu=itanium2 -O2 -verify-machineinstrs < %s \
; RUN:   | FileCheck %s --check-prefixes=CHECK,WIN
; RUN: llc -mtriple=ia64-unknown-linux-gnu -mcpu=itanium2 -O2 -verify-machineinstrs < %s \
; RUN:   | FileCheck %s --check-prefixes=CHECK,ELF
; RUN: llc -mtriple=ia64-pc-windows-msvc -mcpu=itanium2 -O2 -enable-new-pm -verify-machineinstrs < %s \
; RUN:   | FileCheck %s --check-prefixes=CHECK,WIN
; RUN: llc -mtriple=ia64-pc-windows-msvc -mcpu=itanium2 -O0 -verify-machineinstrs < %s -o /dev/null
; RUN: llc -mtriple=ia64-pc-windows-msvc -mcpu=itanium2 -O2 < %s -o %t.s
; RUN: llvm-ias -N so -F COFF32_PLUS -X explicit -o %t.obj %t.s

declare i64 @ext_fn(i64)

; ---------------------------------------------------------------------------
; Test 1: Sign-bit load i8 (`sext i8` + `icmp slt 0`) -> 1-op `tbit.z.unc r, 7`
;         eliminating `sxt1` completely.
; ---------------------------------------------------------------------------
define i64 @signbit_load_i8_slt(ptr %p) {
; WIN-LABEL: .proc .signbit_load_i8_slt
; ELF-LABEL: .proc signbit_load_i8_slt
; CHECK-NOT: sxt1
; CHECK:     ld1 [[V:r[0-9]+]] = [r32]
; CHECK:     tbit.z.unc p{{[0-9]+}}, p{{[0-9]+}} = [[V]], 7
; CHECK:     .endp
entry:
  %b = load i8, ptr %p, align 1
  %neg = icmp slt i8 %b, 0
  %res = select i1 %neg, i64 1, i64 2
  ret i64 %res
}

; ---------------------------------------------------------------------------
; Test 2: Sign-bit load i16 (`sext i16` + `icmp sge 0`) -> 1-op `tbit.z.unc r, 15`
;         eliminating `sxt2` completely.
; ---------------------------------------------------------------------------
define i64 @signbit_load_i16_sge(ptr %p) {
; WIN-LABEL: .proc .signbit_load_i16_sge
; ELF-LABEL: .proc signbit_load_i16_sge
; CHECK-NOT: sxt2
; CHECK:     ld2 [[V:r[0-9]+]] = [r32]
; CHECK:     tbit.z.unc p{{[0-9]+}}, p{{[0-9]+}} = [[V]], 15
; CHECK:     .endp
entry:
  %h = load i16, ptr %p, align 2
  %nn = icmp sge i16 %h, 0
  %res = select i1 %nn, i64 10, i64 20
  ret i64 %res
}

; ---------------------------------------------------------------------------
; Test 3: Negative safety — `icmp sgt i8 %b, 0` (`0 < x`, NOT a sign-bit test
;         because x == 0 must yield false) MUST keep `sxt1`.
; ---------------------------------------------------------------------------
define i64 @neg_not_signbit_i8_sgt_zero(ptr %p) {
; WIN-LABEL: .proc .neg_not_signbit_i8_sgt_zero
; ELF-LABEL: .proc neg_not_signbit_i8_sgt_zero
; CHECK:     sxt1
; CHECK-NOT: tbit.z.unc {{.*}}, 7
; CHECK:     .endp
entry:
  %b = load i8, ptr %p, align 1
  %pos = icmp sgt i8 %b, 0
  %res = select i1 %pos, i64 1, i64 0
  ret i64 %res
}

; ---------------------------------------------------------------------------
; Test 4: `(trunc (lshr x, 13) to i1)` -> direct 1-op `tbit.z.unc r, 13`
;         with no shift/extract instruction.
; ---------------------------------------------------------------------------
define i64 @trunc_lshr_bit13(i64 %x) {
; WIN-LABEL: .proc .trunc_lshr_bit13
; ELF-LABEL: .proc trunc_lshr_bit13
; CHECK-NOT: extr
; CHECK:     tbit.z.unc p{{[0-9]+}}, p{{[0-9]+}} = r32, 13
; CHECK:     .endp
entry:
  %s = lshr i64 %x, 13
  %bit = trunc i64 %s to i1
  %res = select i1 %bit, i64 7, i64 3
  ret i64 %res
}

; ---------------------------------------------------------------------------
; Test 5: Bit 31 and bit 63 single-bit tests stay on UnitA `cmp4.lt`/`cmp.lt`
;         against r0 (4 issue slots/cycle vs UnitI `tbit`'s 2 slots/cycle).
; ---------------------------------------------------------------------------
define i64 @single_bit_63_unit_a(i64 %x) {
; WIN-LABEL: .proc .single_bit_63_unit_a
; ELF-LABEL: .proc single_bit_63_unit_a
; CHECK-NOT: tbit.
; CHECK:     cmp.lt.unc p{{[0-9]+}}, p{{[0-9]+}} = r32, r0
; CHECK:     .endp
entry:
  %m = and i64 %x, -9223372036854775808
  %c = icmp ne i64 %m, 0
  %res = select i1 %c, i64 11, i64 22
  ret i64 %res
}

; ---------------------------------------------------------------------------
; Test 6: Parallel OR reduction tree on `or i1` (3-way equality) -> native
;         `cmp.eq.or` / `cmp.eq.or.andcm` with zero GR materialization.
; ---------------------------------------------------------------------------
define i64 @parcmp_or3_i1(i64 %a, i64 %b, i64 %c) {
; WIN-LABEL: .proc .parcmp_or3_i1
; ELF-LABEL: .proc parcmp_or3_i1
; CHECK-NOT: tbit.z.unc {{.*}}, 0
; CHECK:     cmp.eq.{{(or|or\.andcm)}} p{{[0-9]+}}, p{{[0-9]+}} = 0, r{{[0-9]+}}
; CHECK:     cmp.eq.{{(or|or\.andcm)}} p{{[0-9]+}}, p{{[0-9]+}} = 0, r{{[0-9]+}}
; CHECK:     .endp
entry:
  %c1 = icmp eq i64 %a, 0
  %c2 = icmp eq i64 %b, 0
  %c3 = icmp eq i64 %c, 0
  %o1 = or i1 %c1, %c2
  %o2 = or i1 %o1, %c3
  br i1 %o2, label %hit, label %miss

hit:
  %r1 = call i64 @ext_fn(i64 1)
  ret i64 %r1

miss:
  %r2 = call i64 @ext_fn(i64 2)
  ret i64 %r2
}

; ---------------------------------------------------------------------------
; Test 7: Parallel AND reduction tree on `and i1` (3-way inequality) -> native
;         `cmp.ne.and` (or `.or.andcm`) with zero GR materialization.
; ---------------------------------------------------------------------------
define i64 @parcmp_and3_i1(i64 %a, i64 %b, i64 %c) {
; WIN-LABEL: .proc .parcmp_and3_i1
; ELF-LABEL: .proc parcmp_and3_i1
; CHECK-NOT: tbit.z.unc {{.*}}, 0
; CHECK:     cmp.{{(ne\.and|eq\.or\.andcm)}} p{{[0-9]+}}, p{{[0-9]+}} = 0, r{{[0-9]+}}
; CHECK:     cmp.{{(ne\.and|eq\.or\.andcm)}} p{{[0-9]+}}, p{{[0-9]+}} = 0, r{{[0-9]+}}
; CHECK:     .endp
entry:
  %c1 = icmp ne i64 %a, 0
  %c2 = icmp ne i64 %b, 0
  %c3 = icmp ne i64 %c, 0
  %a1 = and i1 %c1, %c2
  %a2 = and i1 %a1, %c3
  br i1 %a2, label %hit, label %miss

hit:
  %r1 = call i64 @ext_fn(i64 3)
  ret i64 %r1

miss:
  %r2 = call i64 @ext_fn(i64 4)
  ret i64 %r2
}

; ---------------------------------------------------------------------------
; Test 8: Mixed `or i1`: non-parallel anchor (`a < b`) + parallel `c == 0`
;         + parallel `d < 0` (Format A7 `cmp.gt.or r0, r`) + parallel `tbit`.
; ---------------------------------------------------------------------------
define i64 @parcmp_mixed_or_tbit(i64 %a, i64 %b, i64 %c, i64 %d, i64 %e) {
; WIN-LABEL: .proc .parcmp_mixed_or_tbit
; ELF-LABEL: .proc parcmp_mixed_or_tbit
; CHECK-NOT: tbit.z.unc {{.*}}, 0
; CHECK-DAG: cmp.lt.unc p{{[0-9]+}}, p{{[0-9]+}} = r32, r33
; CHECK-DAG: cmp.eq.or p{{[0-9]+}}, p0 = 0, r34
; CHECK-DAG: cmp.gt.or p{{[0-9]+}}, p0 = r0, r35
; CHECK-DAG: tbit.nz.or p{{[0-9]+}}, p0 = r36, 4
; CHECK:     .endp
entry:
  %c1 = icmp slt i64 %a, %b
  %c2 = icmp eq i64 %c, 0
  %c3 = icmp slt i64 %d, 0
  %m = and i64 %e, 16
  %c4 = icmp ne i64 %m, 0
  %o1 = or i1 %c1, %c2
  %o2 = or i1 %o1, %c3
  %o3 = or i1 %o2, %c4
  %res = zext i1 %o3 to i64
  ret i64 %res
}

; ---------------------------------------------------------------------------
; Test 9: Chained non-parallel `and i1` (`a < b && c < d && e == 0`) ->
;         predicated `(p) cmp.lt.unc` + `cmp.eq.and`, zero GR materialization.
; ---------------------------------------------------------------------------
define i64 @parcmp_chained_nonpar_and(i64 %a, i64 %b, i64 %c, i64 %d, i64 %e) {
; WIN-LABEL: .proc .parcmp_chained_nonpar_and
; ELF-LABEL: .proc parcmp_chained_nonpar_and
; CHECK-NOT: tbit.z.unc {{.*}}, 0
; CHECK:     cmp.lt.unc [[P1:p[0-9]+]], p0 = r32, r33
; CHECK:     ([[P1]]) cmp.lt.unc [[P2:p[0-9]+]], p0 = r34, r35
; CHECK:     cmp.eq.and [[P2]], p0 = 0, r36
; CHECK:     .endp
entry:
  %c1 = icmp slt i64 %a, %b
  %c2 = icmp slt i64 %c, %d
  %c3 = icmp eq i64 %e, 0
  %a1 = and i1 %c1, %c2
  %a2 = and i1 %a1, %c3
  %res = select i1 %a2, i64 1, i64 0
  ret i64 %res
}

; ---------------------------------------------------------------------------
; Test 10: Compound FP compare (`fcmp one`) -> `(p) cmp.eq.or` with zero GR
;          materialization.
; ---------------------------------------------------------------------------
define i64 @fcmp_one_pred_or(double %x, double %y) {
; WIN-LABEL: .proc .fcmp_one_pred_or
; ELF-LABEL: .proc fcmp_one_pred_or
; CHECK-NOT: tbit.z.unc {{.*}}, 0
; CHECK:     fcmp.lt.unc.s0
; CHECK:     fcmp.lt.unc.s0
; CHECK:     cmp.eq.or p{{[0-9]+}}, p0 = r0, r0
; CHECK:     .endp
entry:
  %c = fcmp one double %x, %y
  %res = zext i1 %c to i64
  ret i64 %res
}
