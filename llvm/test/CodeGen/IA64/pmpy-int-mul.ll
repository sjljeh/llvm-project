; RUN: llc -mtriple=ia64-pc-windows-msvc -mcpu=itanium2 -O2 -verify-machineinstrs %s -o %t.win.s
; RUN: FileCheck %s --check-prefixes=CHECK,WIN < %t.win.s
; RUN: llvm-ias -N so -F COFF32_PLUS -X explicit %t.win.s -o %t.win.obj
; RUN: llc -mtriple=ia64-unknown-linux-gnu -mcpu=itanium2 -O2 -verify-machineinstrs %s -o %t.elf.s
; RUN: FileCheck %s --check-prefixes=CHECK,ELF < %t.elf.s
; RUN: llvm-ias -N so -F ELF64 -X explicit %t.elf.s -o %t.elf.obj
; RUN: llc -mtriple=ia64-pc-windows-msvc -mcpu=poulson -O2 -verify-machineinstrs %s -o %t.poulson.s
; RUN: llvm-ias -N so -F COFF32_PLUS -X explicit %t.poulson.s -o %t.poulson.obj

; 1. Signed 16x16 -> 64: pmpy2.r + sxt4 (no setf.sig / xmpy.l / getf.sig).
define i64 @mul_s16_s16_to_i64(i16 signext %a, i16 signext %b) nounwind {
; WIN-LABEL: .proc .mul_s16_s16_to_i64
; ELF-LABEL: .proc mul_s16_s16_to_i64
; CHECK-NOT: setf.sig
; CHECK-NOT: xmpy.l
; CHECK:     pmpy2.r [[P:r[0-9]+]] =
; CHECK:     sxt4 r8 = [[P]]
; CHECK:     br.ret.sptk.many b0
entry:
  %ae = sext i16 %a to i64
  %be = sext i16 %b to i64
  %m = mul nsw i64 %ae, %be
  ret i64 %m
}

; 2. Signed 16x16 -> truncstore i32: single pmpy2.r, no sxt4, no sxt2.
define void @mul_s16_s16_store_i32(i16 %a, i16 %b, ptr %out) nounwind {
; WIN-LABEL: .proc .mul_s16_s16_store_i32
; ELF-LABEL: .proc mul_s16_s16_store_i32
; CHECK-NOT: setf.sig
; CHECK-NOT: sxt2
; CHECK-NOT: sxt4
; CHECK:     pmpy2.r [[P:r[0-9]+]] =
; CHECK:     st4 [r34] = [[P]]
; CHECK:     br.ret.sptk.many b0
entry:
  %ae = sext i16 %a to i32
  %be = sext i16 %b to i32
  %m = mul nsw i32 %ae, %be
  store i32 %m, ptr %out, align 4
  ret void
}

; 3. Unsigned 8x8 -> 64 (both in [0, 255] subset [0, 32767]): single pmpy2.r,
;    exact 64-bit zero-extended result without sxt4 or zxt4.
define i64 @mul_u8_u8_to_i64(i8 zeroext %a, i8 zeroext %b) nounwind {
; WIN-LABEL: .proc .mul_u8_u8_to_i64
; ELF-LABEL: .proc mul_u8_u8_to_i64
; CHECK-NOT: setf.sig
; CHECK-NOT: sxt4
; CHECK-NOT: zxt4
; CHECK:     pmpy2.r r8 =
; CHECK:     br.ret.sptk.many b0
entry:
  %ae = zext i8 %a to i64
  %be = zext i8 %b to i64
  %m = mul nuw nsw i64 %ae, %be
  ret i64 %m
}

; 4. Unsigned 16x16 -> 64: pmpyshr2.u(0) + pmpyshr2.u(16) + dep (3 ops, exact 64-bit).
define i64 @mul_u16_u16_to_i64(i16 zeroext %a, i16 zeroext %b) nounwind {
; WIN-LABEL: .proc .mul_u16_u16_to_i64
; ELF-LABEL: .proc mul_u16_u16_to_i64
; CHECK-NOT: setf.sig
; CHECK-NOT: xmpy.l
; CHECK-DAG: pmpyshr2.u [[LO:r[0-9]+]] = {{r32, r33|r33, r32}}, 0
; CHECK-DAG: pmpyshr2.u [[HI:r[0-9]+]] = {{r32, r33|r33, r32}}, 16
; CHECK:     dep r8 = [[HI]], [[LO]], 16, 16
; CHECK:     br.ret.sptk.many b0
entry:
  %ae = zext i16 %a to i64
  %be = zext i16 %b to i64
  %m = mul nuw nsw i64 %ae, %be
  ret i64 %m
}

; 5. Unsigned (u16 * u16) >> 16 -> single pmpyshr2.u(a, b, 16), exact 64-bit.
define i64 @mul_u16_shr16(i16 zeroext %a, i16 zeroext %b) nounwind {
; WIN-LABEL: .proc .mul_u16_shr16
; ELF-LABEL: .proc mul_u16_shr16
; CHECK-NOT: setf.sig
; CHECK-NOT: zxt2
; CHECK:     pmpyshr2.u r8 = {{r32, r33|r33, r32}}, 16
; CHECK:     br.ret.sptk.many b0
entry:
  %ae = zext i16 %a to i64
  %be = zext i16 %b to i64
  %m = mul nuw nsw i64 %ae, %be
  %s = lshr i64 %m, 16
  ret i64 %s
}

; 6. Signed (s16 * s16) >> 16 -> pmpyshr2(a, b, 16) + sxt2 (exact for all i16 pairs).
define i64 @mul_s16_ashr16(i16 signext %a, i16 signext %b) nounwind {
; WIN-LABEL: .proc .mul_s16_ashr16
; ELF-LABEL: .proc mul_s16_ashr16
; CHECK-NOT: setf.sig
; CHECK:     pmpyshr2 [[P:r[0-9]+]] = {{r32, r33|r33, r32}}, 16
; CHECK:     sxt2 r8 = [[P]]
; CHECK:     br.ret.sptk.many b0
entry:
  %ae = sext i16 %a to i64
  %be = sext i16 %b to i64
  %m = mul nsw i64 %ae, %be
  %s = ashr i64 %m, 16
  ret i64 %s
}

; 7. Signed (s16 * s16) >> 15 WITHOUT truncation to i16 MUST NOT emit pmpyshr2+sxt2,
;    because (-32768 * -32768) >> 15 = +32768 overflows signed i16 (-32768).
;    Instead, pmpy2.r + extr computes the exact 32-bit >> 15 result.
define i64 @mul_s16_ashr15_no_trunc(i16 signext %a, i16 signext %b) nounwind {
; WIN-LABEL: .proc .mul_s16_ashr15_no_trunc
; ELF-LABEL: .proc mul_s16_ashr15_no_trunc
; CHECK-NOT: pmpyshr2
; CHECK-NOT: setf.sig
; CHECK:     pmpy2.r
; CHECK:     br.ret.sptk.many b0
entry:
  %ae = sext i16 %a to i64
  %be = sext i16 %b to i64
  %m = mul nsw i64 %ae, %be
  %s = ashr i64 %m, 15
  ret i64 %s
}

; 8. Signed ((s16 * s16) >> 15) & 0xFFFF -> single pmpyshr2(a, b, 15) (exact,
;    upper lanes are guaranteed zero for count2 > 0).
define i64 @mul_s16_ashr15_mask16(i16 signext %a, i16 signext %b) nounwind {
; WIN-LABEL: .proc .mul_s16_ashr15_mask16
; ELF-LABEL: .proc mul_s16_ashr15_mask16
; CHECK-NOT: setf.sig
; CHECK-NOT: zxt2
; CHECK:     pmpyshr2 r8 = {{r32, r33|r33, r32}}, 15
; CHECK:     br.ret.sptk.many b0
entry:
  %ae = sext i16 %a to i64
  %be = sext i16 %b to i64
  %m = mul nsw i64 %ae, %be
  %s = ashr i64 %m, 15
  %z = and i64 %s, 65535
  ret i64 %z
}

; 9. Low-16-bit multiply of arbitrary 64-bit operands -> pmpyshr2.u(a, b, 0) + zxt2.
define i64 @mul_i64_mask16(i64 %a, i64 %b) nounwind {
; WIN-LABEL: .proc .mul_i64_mask16
; ELF-LABEL: .proc mul_i64_mask16
; CHECK-NOT: setf.sig
; CHECK:     pmpyshr2.u [[P:r[0-9]+]] = {{r32, r33|r33, r32}}, 0
; CHECK:     zxt2 r8 = [[P]]
; CHECK:     br.ret.sptk.many b0
entry:
  %m = mul i64 %a, %b
  %z = and i64 %m, 65535
  ret i64 %z
}

; 10. Low-16-bit truncating store of arbitrary 64-bit multiply -> single pmpyshr2.u.
define void @mul_i64_store_i16(i64 %a, i64 %b, ptr %out) nounwind {
; WIN-LABEL: .proc .mul_i64_store_i16
; ELF-LABEL: .proc mul_i64_store_i16
; CHECK-NOT: setf.sig
; CHECK-NOT: zxt2
; CHECK:     pmpyshr2.u [[P:r[0-9]+]] = {{r32, r33|r33, r32}}, 0
; CHECK:     st2 [r34] = [[P]]
; CHECK:     br.ret.sptk.many b0
entry:
  %m = mul i64 %a, %b
  %t = trunc i64 %m to i16
  store i16 %t, ptr %out, align 2
  ret void
}

; 11. Signed 16x16 multiply-add stays in integer unit (pmpy2.r + add, NOT xma.l).
define i32 @mul_add_s16_s16(i16 signext %a, i16 signext %b, i32 %c) nounwind {
; WIN-LABEL: .proc .mul_add_s16_s16
; ELF-LABEL: .proc mul_add_s16_s16
; CHECK-NOT: setf.sig
; CHECK-NOT: xma.l
; CHECK:     pmpy2.r [[P:r[0-9]+]] =
; CHECK:     add r8 =
; CHECK:     br.ret.sptk.many b0
entry:
  %ae = sext i16 %a to i32
  %be = sext i16 %b to i32
  %m = mul nsw i32 %ae, %be
  %s = add i32 %m, %c
  ret i32 %s
}

; 12. Unsigned 16x32 -> 32 via mux2 + 2x pmpyshr2.u + dep.z + add.
define void @mul_u16_i32_store_i32(i16 zeroext %a, i32 %b, ptr %out) nounwind {
; WIN-LABEL: .proc .mul_u16_i32_store_i32
; ELF-LABEL: .proc mul_u16_i32_store_i32
; CHECK-NOT: setf.sig
; CHECK-NOT: xmpy.l
; CHECK:     mux2 [[BCAST:r[0-9]+]] = r32, 0
; CHECK-DAG: pmpyshr2.u [[P0:r[0-9]+]] = [[BCAST]], r33, 0
; CHECK-DAG: pmpyshr2.u [[C0:r[0-9]+]] = r32, r33, 16
; CHECK:     dep.z [[CSH:r[0-9]+]] = [[C0]], 16, 16
; CHECK:     add [[RES:r[0-9]+]] =
; CHECK:     st4 [r34] = [[RES]]
; CHECK:     br.ret.sptk.many b0
entry:
  %ae = zext i16 %a to i32
  %m = mul i32 %ae, %b
  store i32 %m, ptr %out, align 4
  ret void
}

; 13. Full 64-bit multiply continues to use FP-unit xmpy.l.
define i64 @mul_i64_full(i64 %a, i64 %b) nounwind {
; WIN-LABEL: .proc .mul_i64_full
; ELF-LABEL: .proc mul_i64_full
; CHECK-NOT: pmpy
; CHECK:     setf.sig
; CHECK:     xmpy.l
; CHECK:     getf.sig r8 =
; CHECK:     br.ret.sptk.many b0
entry:
  %m = mul i64 %a, %b
  ret i64 %m
}

; 14. Under optsize, 16x32 -> 32 stays on 4-op FP round-trip instead of 5-op mux2 sequence.
define void @mul_u16_i32_optsize(i16 zeroext %a, i32 %b, ptr %out) nounwind optsize {
; WIN-LABEL: .proc .mul_u16_i32_optsize
; ELF-LABEL: .proc mul_u16_i32_optsize
; CHECK-NOT: mux2
; CHECK:     xmpy.l
; CHECK:     br.ret.sptk.many b0
entry:
  %ae = zext i16 %a to i32
  %m = mul i32 %ae, %b
  store i32 %m, ptr %out, align 4
  ret void
}

; 15. Complex 16-bit constant multiplier with arbitrary 32-bit operand stays on
;     FP xmpy.l rather than inflating register pressure with mux2 + 2x pmpyshr2.u.
define void @mul_const10000_i32_store_i32(i32 %b, ptr %out) nounwind {
; WIN-LABEL: .proc .mul_const10000_i32_store_i32
; ELF-LABEL: .proc mul_const10000_i32_store_i32
; CHECK-NOT: mux2
; CHECK:     xmpy.l
; CHECK:     br.ret.sptk.many b0
entry:
  %m = mul i32 %b, 10000
  store i32 %m, ptr %out, align 4
  ret void
}

; 16. Signed (s16 * u8) >> 15 cannot reach -32768 * -32768, so pmpyshr2(15)+sxt2 is exact.
define i64 @mul_s16_u8_ashr15(i16 signext %a, i8 zeroext %b) nounwind {
; WIN-LABEL: .proc .mul_s16_u8_ashr15
; ELF-LABEL: .proc mul_s16_u8_ashr15
; CHECK-NOT: setf.sig
; CHECK:     pmpyshr2 [[P:r[0-9]+]] = {{r32, r33|r33, r32}}, 15
; CHECK:     sxt2 r8 = [[P]]
; CHECK:     br.ret.sptk.many b0
entry:
  %ae = sext i16 %a to i64
  %be = zext i8 %b to i64
  %m = mul nsw i64 %ae, %be
  %s = ashr i64 %m, 15
  ret i64 %s
}

; 17. Unsigned (u8 * u15) >> 7 fits in 16 bits -> single pmpyshr2.u(a, b, 7).
define i64 @mul_u8_u15_shr7(i8 zeroext %a, i16 zeroext %b) nounwind {
; WIN-LABEL: .proc .mul_u8_u15_shr7
; ELF-LABEL: .proc mul_u8_u15_shr7
; CHECK-NOT: setf.sig
; CHECK-NOT: zxt2
; CHECK:     extr.u [[B15:r[0-9]+]] = r33, 0, 15
; CHECK:     pmpyshr2.u r8 = r32, [[B15]], 7
; CHECK:     br.ret.sptk.many b0
entry:
  %ae = zext i8 %a to i64
  %b64 = zext i16 %b to i64
  %be = and i64 %b64, 32767
  %m = mul nuw nsw i64 %ae, %be
  %s = lshr i64 %m, 7
  ret i64 %s
}

; 18. Signed ((s16 * s16) >> 7) & 0xFFFF -> single pmpyshr2(a, b, 7).
define i64 @mul_s16_ashr7_mask16(i16 signext %a, i16 signext %b) nounwind {
; WIN-LABEL: .proc .mul_s16_ashr7_mask16
; ELF-LABEL: .proc mul_s16_ashr7_mask16
; CHECK-NOT: setf.sig
; CHECK-NOT: zxt2
; CHECK:     pmpyshr2 r8 = {{r32, r33|r33, r32}}, 7
; CHECK:     br.ret.sptk.many b0
entry:
  %ae = sext i16 %a to i64
  %be = sext i16 %b to i64
  %m = mul nsw i64 %ae, %be
  %s = ashr i64 %m, 7
  %z = and i64 %s, 65535
  ret i64 %z
}

; 19. Non-signext i16 args multiplied and sign-extended to i64: IA64OptExt keeps
;     sxt4 on the output while eliminating redundant input sxt2 on pmpy2.r.
define i64 @mul_s16_raw_args_to_i64(i16 %a, i16 %b) nounwind {
; WIN-LABEL: .proc .mul_s16_raw_args_to_i64
; ELF-LABEL: .proc mul_s16_raw_args_to_i64
; CHECK-NOT: setf.sig
; CHECK-NOT: sxt2
; CHECK:     pmpy2.r [[P:r[0-9]+]] =
; CHECK:     sxt4 r8 = [[P]]
; CHECK:     br.ret.sptk.many b0
entry:
  %ae = sext i16 %a to i64
  %be = sext i16 %b to i64
  %m = mul nsw i64 %ae, %be
  ret i64 %m
}

; 20. Raw i8 args zero-extended and stored as i32: IA64OptExt MUST keep zxt1
;     because pmpy2.r reads 16 bits, not 8 bits.
define void @mul_u8_raw_store_i32(i8 %a, i8 %b, ptr %out) nounwind {
; WIN-LABEL: .proc .mul_u8_raw_store_i32
; ELF-LABEL: .proc mul_u8_raw_store_i32
; CHECK-NOT: setf.sig
; CHECK:     zxt1
; CHECK:     zxt1
; CHECK:     pmpy2.r [[P:r[0-9]+]] =
; CHECK:     st4 [r34] = [[P]]
; CHECK:     br.ret.sptk.many b0
entry:
  %ae = zext i8 %a to i32
  %be = zext i8 %b to i32
  %m = mul nuw nsw i32 %ae, %be
  store i32 %m, ptr %out, align 4
  ret void
}

; 21. Mixed s16 * u16 -> i64 MUST stay on FP xmpy.l (cannot use pmpy2.r or
;     unsigned 16x16 because u16 can exceed 32767 while s16 can be negative).
define i64 @mul_s16_u16_to_i64(i16 signext %a, i16 zeroext %b) nounwind {
; WIN-LABEL: .proc .mul_s16_u16_to_i64
; ELF-LABEL: .proc mul_s16_u16_to_i64
; CHECK-NOT: pmpy
; CHECK:     xmpy.l
; CHECK:     br.ret.sptk.many b0
entry:
  %ae = sext i16 %a to i64
  %be = zext i16 %b to i64
  %m = mul nsw i64 %ae, %be
  ret i64 %m
}

; 22. Mixed s16 * u16 -> truncstore i32 uses Case 4 (u16 x 32 -> 32).
define void @mul_s16_u16_store_i32(i16 signext %a, i16 zeroext %b, ptr %out) nounwind {
; WIN-LABEL: .proc .mul_s16_u16_store_i32
; ELF-LABEL: .proc mul_s16_u16_store_i32
; CHECK-NOT: setf.sig
; CHECK:     mux2 [[BCAST:r[0-9]+]] = r33, 0
; CHECK-DAG: pmpyshr2.u [[P0:r[0-9]+]] = [[BCAST]], r32, 0
; CHECK-DAG: pmpyshr2.u [[C0:r[0-9]+]] = r33, r32, 16
; CHECK:     dep.z [[CSH:r[0-9]+]] = [[C0]], 16, 16
; CHECK:     add [[RES:r[0-9]+]] =
; CHECK:     st4 [r34] = [[RES]]
; CHECK:     br.ret.sptk.many b0
entry:
  %ae = sext i16 %a to i32
  %be = zext i16 %b to i32
  %m = mul i32 %ae, %be
  store i32 %m, ptr %out, align 4
  ret void
}

; 23. Boundary negative: (u16 * u16) >> 15 without mask MUST NOT fold to a
;     single pmpyshr2.u because (65535 * 65535) >> 15 = 131068 overflows 16 bits.
define i64 @mul_u16_shr15_no_trunc(i16 zeroext %a, i16 zeroext %b) nounwind {
; WIN-LABEL: .proc .mul_u16_shr15_no_trunc
; ELF-LABEL: .proc mul_u16_shr15_no_trunc
; CHECK-NOT: pmpyshr2.u {{r[0-9]+}} = {{.*}}, 15
; CHECK:     dep
; CHECK:     extr.u
; CHECK:     br.ret.sptk.many b0
entry:
  %ae = zext i16 %a to i64
  %be = zext i16 %b to i64
  %m = mul nuw nsw i64 %ae, %be
  %s = lshr i64 %m, 15
  ret i64 %s
}

; 24. Boundary negative: (s11 * s11) >> 7 (S0+S1 = 106 < 107) MUST NOT fold to
;     pmpyshr2+sxt2 because (-1024 * -1024) >> 7 = +8192 fits, whereas for
;     s12 * s11 (-2048 * -1024 >> 7 = +16384) and s12 * s12 (-2048 * -2048 >> 7 = +32768)
;     overflows signed i16 (-32768).
define i64 @mul_s12_s12_ashr7_no_trunc(i64 %a, i64 %b) nounwind {
; WIN-LABEL: .proc .mul_s12_s12_ashr7_no_trunc
; ELF-LABEL: .proc mul_s12_s12_ashr7_no_trunc
; CHECK-NOT: pmpyshr2
; CHECK:     pmpy2.r
; CHECK:     br.ret.sptk.many b0
entry:
  %as = shl i64 %a, 52
  %a12 = ashr i64 %as, 52
  %bs = shl i64 %b, 52
  %b12 = ashr i64 %bs, 52
  %m = mul nsw i64 %a12, %b12
  %s = ashr i64 %m, 7
  ret i64 %s
}

; 25. HasMask32: ((s16 * s16) & 0xFFFFFFFF) >> 16 -> single pmpyshr2(..., 16)
;     without sxt2 (upper 48 bits are guaranteed zero for count2 > 0).
define i64 @mul_s16_mask32_shr16(i16 signext %a, i16 signext %b) nounwind {
; WIN-LABEL: .proc .mul_s16_mask32_shr16
; ELF-LABEL: .proc mul_s16_mask32_shr16
; CHECK-NOT: setf.sig
; CHECK-NOT: sxt2
; CHECK-NOT: zxt2
; CHECK:     pmpyshr2 r8 = {{r32, r33|r33, r32}}, 16
; CHECK:     br.ret.sptk.many b0
entry:
  %ae = sext i16 %a to i64
  %be = sext i16 %b to i64
  %m = mul nsw i64 %ae, %be
  %m32 = and i64 %m, 4294967295
  %s = lshr i64 %m32, 16
  ret i64 %s
}

; 26. Standalone minsize (without optsize) must also suppress 5-op 16x32 -> 32.
define void @mul_u16_i32_minsize(i16 zeroext %a, i32 %b, ptr %out) nounwind minsize {
; WIN-LABEL: .proc .mul_u16_i32_minsize
; ELF-LABEL: .proc mul_u16_i32_minsize
; CHECK-NOT: mux2
; CHECK:     xmpy.l
; CHECK:     br.ret.sptk.many b0
entry:
  %ae = zext i16 %a to i32
  %m = mul i32 %ae, %b
  store i32 %m, ptr %out, align 4
  ret void
}

; 27. Speculative ld2.s -> pmpyshr2.u NaT-propagating recovery chain
;     (PSEUDO_CHK_S_CHAIN replays ld2 + pmpyshr2.u in cold recovery section).
define i64 @spec_ld2_pmpyshr2_recovery(ptr %p, i16 zeroext %b, i64 %tag) nounwind {
; WIN-LABEL: .proc .spec_ld2_pmpyshr2_recovery
; ELF-LABEL: .proc spec_ld2_pmpyshr2_recovery
; CHECK:     ld2.s [[LV:r[0-9]+]] = [r32]
; CHECK:     pmpyshr2.u [[PV:r[0-9]+]] = {{r[0-9]+, r[0-9]+}}, 16
; CHECK:     chk.s.{{[mi]}} [[PV]], [[REC:[\.\$]Lchk_rec[0-9]+]]
; CHECK:     [[REC]]:
; CHECK:     ld2 [[PV]] = [r32]
; CHECK:     pmpyshr2.u [[PV]] = {{r[0-9]+, r[0-9]+}}, 16
; CHECK:     br.cond.sptk.many
entry:
  %h1 = add i64 %tag, 11
  %h2 = xor i64 %h1, 5
  %h3 = add i64 %h2, 19
  %h4 = xor i64 %h3, 3
  %isnull = icmp eq i64 %h4, 0
  br i1 %isnull, label %null_ret, label %nonnull, !prof !0
nonnull:
  %v = load i16, ptr %p, align 2
  %ve = zext i16 %v to i64
  %be = zext i16 %b to i64
  %m = mul nuw nsw i64 %ve, %be
  %s = lshr i64 %m, 16
  %z = xor i64 %s, %h4
  ret i64 %z
null_ret:
  ret i64 %h4
}

; 28. Speculative ld1.s -> pmpy2.r NaT-propagating recovery chain.
define i64 @spec_ld1_pmpy2_recovery(ptr %p, i8 zeroext %b, i64 %tag) nounwind {
; WIN-LABEL: .proc .spec_ld1_pmpy2_recovery
; ELF-LABEL: .proc spec_ld1_pmpy2_recovery
; CHECK:     ld1.s [[LV:r[0-9]+]] = [r32]
; CHECK:     pmpy2.r [[PV:r[0-9]+]] =
; CHECK:     chk.s.{{[mi]}} [[PV]], [[REC:[\.\$]Lchk_rec[0-9]+]]
; CHECK:     [[REC]]:
; CHECK:     ld1 [[PV]] = [r32]
; CHECK:     pmpy2.r [[PV]] =
; CHECK:     br.cond.sptk.many
entry:
  %h1 = add i64 %tag, 13
  %h2 = xor i64 %h1, 7
  %h3 = add i64 %h2, 23
  %h4 = xor i64 %h3, 9
  %isnull = icmp eq i64 %h4, 0
  br i1 %isnull, label %null_ret, label %nonnull, !prof !0
nonnull:
  %v = load i8, ptr %p, align 1
  %ve = zext i8 %v to i64
  %be = zext i8 %b to i64
  %m = mul nuw nsw i64 %ve, %be
  %z = xor i64 %m, %h4
  ret i64 %z
null_ret:
  ret i64 %h4
}

!0 = !{!"branch_weights", i32 1, i32 99}
