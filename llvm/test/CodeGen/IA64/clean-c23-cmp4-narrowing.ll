; RUN: llc -mtriple=ia64-pc-windows-msvc -mcpu=itanium2 -O2 -verify-machineinstrs < %s \
; RUN:   | FileCheck %s --check-prefixes=CHECK,WIN
; RUN: llc -mtriple=ia64-unknown-linux-gnu -mcpu=itanium2 -O2 -verify-machineinstrs < %s \
; RUN:   | FileCheck %s --check-prefixes=CHECK,ELF
; RUN: llc -mtriple=ia64-pc-windows-msvc -mcpu=itanium2 -O2 -enable-new-pm -verify-machineinstrs < %s \
; RUN:   | FileCheck %s --check-prefixes=CHECK,WIN
; RUN: llc -mtriple=ia64-pc-windows-msvc -mcpu=itanium2 -O2 < %s -o %t.s
; RUN: llvm-ias -N so -F COFF32_PLUS -X explicit -o %t.obj %t.s

; 1. Signed 32-bit load compared `< 1`:
;    Narrows to `cmp4.lt.unc p..., p... = 0, r...` and eliminates both `sxt4`
;    and `adds r = 1, r0`.
define i64 @sextload_i32_lt_1(ptr %p) {
; WIN-LABEL: .proc .sextload_i32_lt_1
; ELF-LABEL: .proc sextload_i32_lt_1
; CHECK:     ld4 [[V:r[0-9]+]] = [r32]
; CHECK-NOT: sxt4
; CHECK:     cmp4.lt.unc {{p[0-9]+}}, {{p[0-9]+}} = 0, [[V]]
; CHECK-NOT: sxt4
  %v = load i32, ptr %p, align 4
  %c = icmp slt i32 %v, 1
  %r = select i1 %c, i64 10, i64 20
  ret i64 %r
}

; 2. Signed 32-bit load compared `== -5`:
;    Narrows signed equality to `cmp4.eq.unc -5, r...` and deletes `sxt4`.
define i64 @sextload_i32_eq_neg5(ptr %p) {
; WIN-LABEL: .proc .sextload_i32_eq_neg5
; ELF-LABEL: .proc sextload_i32_eq_neg5
; CHECK:     ld4 [[V:r[0-9]+]] = [r32]
; CHECK-NOT: sxt4
; CHECK:     cmp4.eq.unc {{p[0-9]+}}, {{p[0-9]+}} = -5, [[V]]
; CHECK-NOT: sxt4
  %v = load i32, ptr %p, align 4
  %c = icmp eq i32 %v, -5
  %r = select i1 %c, i64 1, i64 2
  ret i64 %r
}

; 3. Two signed 32-bit loads compared `<`:
;    Narrows to `cmp4.lt.unc` and eliminates both `sxt4` instructions.
define i64 @sextload_i32_pair_lt(ptr %p, ptr %q) {
; WIN-LABEL: .proc .sextload_i32_pair_lt
; ELF-LABEL: .proc sextload_i32_pair_lt
; CHECK-NOT: sxt4
; CHECK:     cmp4.lt.unc
; CHECK-NOT: sxt4
  %a = load i32, ptr %p, align 4
  %b = load i32, ptr %q, align 4
  %c = icmp slt i32 %a, %b
  %r = select i1 %c, i64 3, i64 4
  ret i64 %r
}

; 4. Unsigned 32-bit load compared `<u 16`:
;    Folds RHS constant into `cmp4.ltu.unc 15, r...` without materializing 16.
define i64 @zextload_i32_ult_16(ptr %p) {
; WIN-LABEL: .proc .zextload_i32_ult_16
; ELF-LABEL: .proc zextload_i32_ult_16
; CHECK:     ld4 [[V:r[0-9]+]] = [r32]
; CHECK-NOT: addp4
; CHECK:     cmp4.ltu.unc {{p[0-9]+}}, {{p[0-9]+}} = 15, [[V]]
  %v = load i32, ptr %p, align 4
  %c = icmp ult i32 %v, 16
  %r = select i1 %c, i64 7, i64 8
  ret i64 %r
}

; 5. Unsigned 32-bit load compared `<u 0xFFFFFFFE`:
;    Folds into `cmp4.ltu.unc -3, r...` (0xFFFFFFFD <u v[31:0]).
define i64 @zextload_i32_ult_high_u32(ptr %p) {
; WIN-LABEL: .proc .zextload_i32_ult_high_u32
; ELF-LABEL: .proc zextload_i32_ult_high_u32
; CHECK:     ld4 [[V:r[0-9]+]] = [r32]
; CHECK:     cmp4.ltu.unc {{p[0-9]+}}, {{p[0-9]+}} = -3, [[V]]
  %v = load i32, ptr %p, align 4
  %c = icmp ult i32 %v, -2
  %r = select i1 %c, i64 11, i64 12
  ret i64 %r
}

; 6. Same-BB `sxt4` with a 64-bit user + 32-bit compare:
;    `sxt4` is kept for the 64-bit return value, while `cmp4.eq.unc` reads the
;    raw `ld4` register directly so it can issue in parallel with `sxt4`.
define i64 @sxt4_shared_with_wide_user(ptr %p, ptr %out) {
; WIN-LABEL: .proc .sxt4_shared_with_wide_user
; ELF-LABEL: .proc sxt4_shared_with_wide_user
; CHECK:     ld4 [[RAW:r[0-9]+]] = [r32]
; CHECK-DAG: sxt4 {{r[0-9]+}} = [[RAW]]
; CHECK-DAG: cmp4.eq.unc {{p[0-9]+}}, {{p[0-9]+}} = 0, [[RAW]]
  %v = load i32, ptr %p, align 4
  %ext = sext i32 %v to i64
  %z = icmp eq i32 %v, 0
  br i1 %z, label %if.z, label %if.nz
if.z:
  store i64 1, ptr %out, align 8
  ret i64 %ext
if.nz:
  ret i64 %ext
}

; 7. NEGATIVE SOUNDNESS TEST:
;    Mixed `(sext i32 %a to i64) == (zext i32 %b to i64)` MUST NOT narrow to
;    `cmp4.eq` (for %a = %b = 0xFFFFFFFF, sext = -1 != zext = +4294967295).
define i64 @no_narrow_mixed_sext_zext_eq(i32 %a, i32 %b) {
; WIN-LABEL: .proc .no_narrow_mixed_sext_zext_eq
; ELF-LABEL: .proc no_narrow_mixed_sext_zext_eq
; CHECK-NOT: cmp4.eq
; CHECK:     cmp.eq.unc
  %sa = sext i32 %a to i64
  %zb = zext i32 %b to i64
  %c = icmp eq i64 %sa, %zb
  %r = select i1 %c, i64 1, i64 0
  ret i64 %r
}

; 8. NEGATIVE SOUNDNESS TEST:
;    Signed compare `(zext i32 %a to i64) <s (sext i32 %b to i64)` MUST NOT
;    narrow to `cmp4.lt` (for %a = 0x80000000, %b = 0: +2^31 < 0 is false,
;    whereas cmp4.lt sees -2^31 < 0 = true).
define i64 @no_narrow_zext_vs_sext_slt(ptr %pa, ptr %pb) {
; WIN-LABEL: .proc .no_narrow_zext_vs_sext_slt
; ELF-LABEL: .proc no_narrow_zext_vs_sext_slt
; CHECK-NOT: cmp4.lt
; CHECK:     cmp.lt.unc
  %a = load i32, ptr %pa, align 4
  %b = load i32, ptr %pb, align 4
  %za = zext i32 %a to i64
  %sb = sext i32 %b to i64
  %c = icmp slt i64 %za, %sb
  %r = select i1 %c, i64 1, i64 0
  ret i64 %r
}

; 9. NEGATIVE SOUNDNESS TEST:
;    Unsigned compare `0xFFFFFFFFFFFFFFFE <u (zext i32 %a to i64)` (64-bit
;    negative imm8 = -2) MUST NOT narrow to `cmp4.ltu -2, %a` (which would
;    check 0xFFFFFFFE <u %a[31:0] and return true for %a = 0xFFFFFFFF).
define i64 @no_narrow_zext_ugt_neg2_64bit(ptr %pa) {
; WIN-LABEL: .proc .no_narrow_zext_ugt_neg2_64bit
; ELF-LABEL: .proc no_narrow_zext_ugt_neg2_64bit
; CHECK-NOT: cmp4.ltu
  %a = load i32, ptr %pa, align 4
  %za = zext i32 %a to i64
  %c = icmp ugt i64 %za, -2
  %r = select i1 %c, i64 1, i64 0
  ret i64 %r
}

; 10. Boundary check: signed `x < -128` (-128 - 1 = -129, out of imm8 range)
;     must NOT fold to an out-of-range imm8; uses reg-reg `cmp4.lt.unc`.
define i64 @boundary_slt_neg128(ptr %p) {
; WIN-LABEL: .proc .boundary_slt_neg128
; ELF-LABEL: .proc boundary_slt_neg128
; CHECK:     adds [[C:r[0-9]+]] = -128, r0
; CHECK:     cmp4.lt.unc {{p[0-9]+}}, {{p[0-9]+}} = {{r[0-9]+}}, [[C]]
  %v = load i32, ptr %p, align 4
  %c = icmp slt i32 %v, -128
  %r = select i1 %c, i64 1, i64 2
  ret i64 %r
}

; 11. Boundary check: signed `x < 128` folds to `cmp4.lt.unc 127, r...`,
;     whereas `x < 129` (129 - 1 = 128, out of imm8) stays reg-reg.
define i64 @boundary_slt_128(ptr %p) {
; WIN-LABEL: .proc .boundary_slt_128
; ELF-LABEL: .proc boundary_slt_128
; CHECK:     cmp4.lt.unc {{p[0-9]+}}, {{p[0-9]+}} = 127, {{r[0-9]+}}
  %v = load i32, ptr %p, align 4
  %c = icmp slt i32 %v, 128
  %r = select i1 %c, i64 1, i64 2
  ret i64 %r
}

define i64 @boundary_slt_129(ptr %p) {
; WIN-LABEL: .proc .boundary_slt_129
; ELF-LABEL: .proc boundary_slt_129
; CHECK:     adds [[C:r[0-9]+]] = 129, r0
; CHECK:     cmp4.lt.unc {{p[0-9]+}}, {{p[0-9]+}} = {{r[0-9]+}}, [[C]]
  %v = load i32, ptr %p, align 4
  %c = icmp slt i32 %v, 129
  %r = select i1 %c, i64 1, i64 2
  ret i64 %r
}

; 12. Boundary check: unsigned `x <u 0xFFFFFF81` (-127 in i32) folds to
;     `cmp4.ltu.unc -128, r...`, whereas `x <u 0xFFFFFF80` (-128 in i32)
;     must NOT fold (-129 is out of imm8 range).
define i64 @boundary_ult_u32_neg127(ptr %p) {
; WIN-LABEL: .proc .boundary_ult_u32_neg127
; ELF-LABEL: .proc boundary_ult_u32_neg127
; CHECK:     cmp4.ltu.unc {{p[0-9]+}}, {{p[0-9]+}} = -128, {{r[0-9]+}}
  %v = load i32, ptr %p, align 4
  %c = icmp ult i32 %v, -127
  %r = select i1 %c, i64 1, i64 2
  ret i64 %r
}

define i64 @boundary_ult_u32_neg128(ptr %p) {
; WIN-LABEL: .proc .boundary_ult_u32_neg128
; ELF-LABEL: .proc boundary_ult_u32_neg128
; CHECK-NOT: cmp4.ltu.unc {{p[0-9]+}}, {{p[0-9]+}} = -129
; CHECK:     cmp4.ltu.unc {{p[0-9]+}}, {{p[0-9]+}} = {{r[0-9]+}}, {{r[0-9]+}}
  %v = load i32, ptr %p, align 4
  %c = icmp ult i32 %v, -128
  %r = select i1 %c, i64 1, i64 2
  ret i64 %r
}

; 13. Small constant-bound counted loop (`i < 64`): RHS constant folding into
;     `cmp.lt.unc 63, iv` MUST preserve rotating `br.ctop` SWP in
;     IA64PipelinerExpander!
define i64 @counted_loop_small_const_swp(ptr readonly %a) {
; WIN-LABEL: .proc .counted_loop_small_const_swp
; ELF-LABEL: .proc counted_loop_small_const_swp
; CHECK:     mov.i ar.lc =
; CHECK:     br.ctop.dptk.few
entry:
  br label %loop

loop:
  %i = phi i64 [ 0, %entry ], [ %i.next, %loop ]
  %sum = phi i64 [ 0, %entry ], [ %sum.next, %loop ]
  %p = getelementptr inbounds i64, ptr %a, i64 %i
  %v = load i64, ptr %p, align 8
  %sum.next = add nsw i64 %sum, %v
  %i.next = add nuw nsw i64 %i, 1
  %cond = icmp slt i64 %i.next, 64
  br i1 %cond, label %loop, label %exit

exit:
  ret i64 %sum.next
}
