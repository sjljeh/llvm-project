; RUN: llc -mtriple=ia64-pc-windows-msvc < %s | FileCheck %s

; 1. Unaligned i16 loads (align 1): zext and sext.
define i64 @unaligned_zext_i16_a1(ptr %p) {
; CHECK-LABEL: unaligned_zext_i16_a1:
; CHECK:       ld1
; CHECK:       ld1
; CHECK:       mix1.r {{r[0-9]+}} = {{r[0-9]+}}, {{r[0-9]+}}
; CHECK-NOT:   dep.z
; CHECK-NOT:   zxt2
  %v = load i16, ptr %p, align 1
  %z = zext i16 %v to i64
  ret i64 %z
}

define i64 @unaligned_sext_i16_a1(ptr %p) {
; CHECK-LABEL: unaligned_sext_i16_a1:
; CHECK:       ld1
; CHECK:       ld1
; CHECK:       mix1.r {{r[0-9]+}} = {{r[0-9]+}}, {{r[0-9]+}}
; CHECK:       sxt2 {{r[0-9]+}} = {{r[0-9]+}}
; CHECK-NOT:   sxt1
; CHECK-NOT:   dep.z
  %v = load i16, ptr %p, align 1
  %s = sext i16 %v to i64
  ret i64 %s
}

; 2. Unaligned i32 loads (align 1 and align 2): zext and sext.
define i64 @unaligned_zext_i32_a1(ptr %p) {
; CHECK-LABEL: unaligned_zext_i32_a1:
; CHECK:       mix1.r {{r[0-9]+}} = {{r[0-9]+}}, {{r[0-9]+}}
; CHECK:       mix1.r {{r[0-9]+}} = {{r[0-9]+}}, {{r[0-9]+}}
; CHECK:       mix2.r {{r[0-9]+}} = {{r[0-9]+}}, {{r[0-9]+}}
; CHECK-NOT:   dep.z
; CHECK-NOT:   zxt4
  %v = load i32, ptr %p, align 1
  %z = zext i32 %v to i64
  ret i64 %z
}

define i64 @unaligned_sext_i32_a1(ptr %p) {
; CHECK-LABEL: unaligned_sext_i32_a1:
; CHECK:       mix1.r {{r[0-9]+}} = {{r[0-9]+}}, {{r[0-9]+}}
; CHECK:       mix1.r {{r[0-9]+}} = {{r[0-9]+}}, {{r[0-9]+}}
; CHECK:       mix2.r {{r[0-9]+}} = {{r[0-9]+}}, {{r[0-9]+}}
; CHECK:       sxt4 {{r[0-9]+}} = {{r[0-9]+}}
; CHECK-NOT:   sxt1
; CHECK-NOT:   dep.z
  %v = load i32, ptr %p, align 1
  %s = sext i32 %v to i64
  ret i64 %s
}

define i64 @unaligned_zext_i32_a2(ptr %p) {
; CHECK-LABEL: unaligned_zext_i32_a2:
; CHECK:       ld2
; CHECK:       ld2
; CHECK:       mix2.r {{r[0-9]+}} = {{r[0-9]+}}, {{r[0-9]+}}
; CHECK-NOT:   dep.z
  %v = load i32, ptr %p, align 2
  %z = zext i32 %v to i64
  ret i64 %z
}

define i64 @unaligned_sext_i32_a2(ptr %p) {
; CHECK-LABEL: unaligned_sext_i32_a2:
; CHECK:       ld2
; CHECK:       ld2
; CHECK:       mix2.r {{r[0-9]+}} = {{r[0-9]+}}, {{r[0-9]+}}
; CHECK:       sxt4 {{r[0-9]+}} = {{r[0-9]+}}
; CHECK-NOT:   sxt2
; CHECK-NOT:   dep.z
  %v = load i32, ptr %p, align 2
  %s = sext i32 %v to i64
  ret i64 %s
}

; 3. Unaligned i64 loads (align 1 uses aligned-pair ld8, align 1 under
;    sanitize_address stays byte-exact with mix1.r/mix2.r/mix4.r, align 2 and
;    align 4 stay halfword/word mix trees).
define i64 @unaligned_i64_a1(ptr %p) {
; CHECK-LABEL: unaligned_i64_a1:
; CHECK-DAG:   adds {{r[0-9]+}} = 7, r32
; CHECK-DAG:   and {{r[0-9]+}} = -8, r32
; CHECK-DAG:   dep.z {{r[0-9]+}} = r32, 3, 3
; CHECK-DAG:   sub {{r[0-9]+}} = 64,
; CHECK-DAG:   ld8
; CHECK-DAG:   ld8
; CHECK-DAG:   shr.u
; CHECK-DAG:   shl
; CHECK:       or
; CHECK-NOT:   mix1.r
  %v = load i64, ptr %p, align 1
  ret i64 %v
}

define i64 @unaligned_i64_a1_asan(ptr %p) sanitize_address {
; CHECK-LABEL: unaligned_i64_a1_asan:
; CHECK:       mix1.r
; CHECK:       mix1.r
; CHECK:       mix1.r
; CHECK:       mix1.r
; CHECK:       mix2.r
; CHECK:       mix2.r
; CHECK:       mix4.r
; CHECK-NOT:   dep.z
  %v = load i64, ptr %p, align 1
  ret i64 %v
}

define i64 @unaligned_i64_a2(ptr %p) {
; CHECK-LABEL: unaligned_i64_a2:
; CHECK:       mix2.r
; CHECK:       mix2.r
; CHECK:       mix4.r
; CHECK-NOT:   dep.z
  %v = load i64, ptr %p, align 2
  ret i64 %v
}

define i64 @unaligned_i64_a4(ptr %p) {
; CHECK-LABEL: unaligned_i64_a4:
; CHECK:       ld4
; CHECK:       ld4
; CHECK:       mix4.r {{r[0-9]+}} = {{r[0-9]+}}, {{r[0-9]+}}
; CHECK-NOT:   dep.z
  %v = load i64, ptr %p, align 4
  ret i64 %v
}

; 4. Manual little-endian and big-endian linear byte-packing trees.
define i64 @manual_le32_linear(i8 zeroext %b0, i8 zeroext %b1, i8 zeroext %b2, i8 zeroext %b3) {
; CHECK-LABEL: manual_le32_linear:
; CHECK:       mix1.r
; CHECK:       mix1.r
; CHECK:       mix2.r
; CHECK-NOT:   dep.z
  %z0 = zext i8 %b0 to i64
  %z1 = zext i8 %b1 to i64
  %z2 = zext i8 %b2 to i64
  %z3 = zext i8 %b3 to i64
  %s1 = shl nuw nsw i64 %z1, 8
  %o1 = or disjoint i64 %z0, %s1
  %s2 = shl nuw nsw i64 %z2, 16
  %o2 = or disjoint i64 %o1, %s2
  %s3 = shl nuw nsw i64 %z3, 24
  %o3 = or disjoint i64 %o2, %s3
  ret i64 %o3
}

define i64 @manual_be32_linear(i8 zeroext %b0, i8 zeroext %b1, i8 zeroext %b2, i8 zeroext %b3) {
; CHECK-LABEL: manual_be32_linear:
; CHECK:       mix1.r
; CHECK:       mix1.r
; CHECK:       mix2.r
; CHECK-NOT:   dep.z
  %z0 = zext i8 %b0 to i64
  %z1 = zext i8 %b1 to i64
  %z2 = zext i8 %b2 to i64
  %z3 = zext i8 %b3 to i64
  %s0 = shl nuw nsw i64 %z0, 24
  %s1 = shl nuw nsw i64 %z1, 16
  %o1 = or disjoint i64 %s0, %s1
  %s2 = shl nuw nsw i64 %z2, 8
  %o2 = or disjoint i64 %o1, %s2
  %o3 = or disjoint i64 %o2, %z3
  ret i64 %o3
}

define i64 @manual_le48_sixbyte(i8 zeroext %b0, i8 zeroext %b1, i8 zeroext %b2,
                                i8 zeroext %b3, i8 zeroext %b4, i8 zeroext %b5) {
; CHECK-LABEL: manual_le48_sixbyte:
; CHECK:       mix1.r
; CHECK:       mix1.r
; CHECK:       mix1.r
; CHECK:       mix2.r
; CHECK:       mix4.r
; CHECK-NOT:   dep.z
  %z0 = zext i8 %b0 to i64
  %z1 = zext i8 %b1 to i64
  %z2 = zext i8 %b2 to i64
  %z3 = zext i8 %b3 to i64
  %z4 = zext i8 %b4 to i64
  %z5 = zext i8 %b5 to i64
  %s1 = shl nuw nsw i64 %z1, 8
  %s2 = shl nuw nsw i64 %z2, 16
  %s3 = shl nuw nsw i64 %z3, 24
  %s4 = shl nuw nsw i64 %z4, 32
  %s5 = shl nuw nsw i64 %z5, 40
  %o1 = or disjoint i64 %z0, %s1
  %o2 = or disjoint i64 %o1, %s2
  %o3 = or disjoint i64 %o2, %s3
  %o4 = or disjoint i64 %o3, %s4
  %o5 = or disjoint i64 %o4, %s5
  ret i64 %o5
}

; 5. mix4.r strips redundant 32-bit masks on both hi and lo operands.
define i64 @mix4_strips_both_masks(i64 %hi, i64 %lo) {
; CHECK-LABEL: mix4_strips_both_masks:
; CHECK:       mix4.r r8 = r32, r33
; CHECK-NOT:   zxt4
; CHECK-NOT:   addp4
  %hm = and i64 %hi, 4294967295
  %lm = and i64 %lo, 4294967295
  %sh = shl i64 %hm, 32
  %res = or i64 %sh, %lm
  ret i64 %res
}

; 6. General bitfield insertion via Format I15 dep and Format I14 dep -1.
define i64 @dep_insert_byte1(i64 %base, i64 %val) {
; CHECK-LABEL: dep_insert_byte1:
; CHECK:       dep r8 = r33, r32, 8, 8
; CHECK-NOT:   mix1.r
; CHECK-NOT:   dep.z
  %cleared = and i64 %base, -65281
  %masked = and i64 %val, 255
  %shifted = shl i64 %masked, 8
  %res = or i64 %cleared, %shifted
  ret i64 %res
}

define i64 @dep_insert_nonbyte_field(i64 %base, i64 %val) {
; CHECK-LABEL: dep_insert_nonbyte_field:
; CHECK:       dep r8 = r33, r32, 4, 6
; CHECK-NOT:   dep.z
  %cleared = and i64 %base, -1009
  %masked = and i64 %val, 63
  %shifted = shl i64 %masked, 4
  %res = or i64 %cleared, %shifted
  ret i64 %res
}

define i64 @dep_insert_pos0(i64 %base, i64 %val) {
; CHECK-LABEL: dep_insert_pos0:
; CHECK:       dep r8 = r33, r32, 0, 8
; CHECK-NOT:   zxt1
  %cleared = and i64 %base, -256
  %masked = and i64 %val, 255
  %res = or i64 %cleared, %masked
  ret i64 %res
}

define i64 @dep_insert_high12(i64 %base, i64 %val) {
; CHECK-LABEL: dep_insert_high12:
; CHECK:       dep r8 = r33, r32, 52, 12
; CHECK-NOT:   dep.z
  %cleared = and i64 %base, 4503599627370495
  %shifted = shl i64 %val, 52
  %res = or i64 %cleared, %shifted
  ret i64 %res
}

define i64 @dep_set_bitfield_ones(i64 %base) {
; CHECK-LABEL: dep_set_bitfield_ones:
; CHECK:       dep r8 = -1, r32, 16, 8
; CHECK-NOT:   movl
  %res = or i64 %base, 16711680
  ret i64 %res
}

; 7. Negative soundness tests: non-zero-extended inputs MUST NEVER emit
;    mix1.r or mix2.r (which interleave upper bytes/halfwords).
define i64 @neg_no_mix1_wide_hi_and_lo(i64 %hi, i64 %lo) {
; CHECK-LABEL: neg_no_mix1_wide_hi_and_lo:
; CHECK-NOT:   mix1.r
; CHECK-NOT:   mix2.r
; CHECK:       dep.z
; CHECK:       or
  %sh = shl i64 %hi, 8
  %res = or i64 %sh, %lo
  ret i64 %res
}

define i64 @neg_no_mix1_wide_hi_zext_lo(i64 %hi, i8 zeroext %lo) {
; CHECK-LABEL: neg_no_mix1_wide_hi_zext_lo:
; CHECK-NOT:   mix1.r
; CHECK-NOT:   mix2.r
; CHECK:       dep.z
; CHECK:       or
  %zlo = zext i8 %lo to i64
  %sh = shl i64 %hi, 8
  %res = or i64 %sh, %zlo
  ret i64 %res
}

define i64 @neg_no_mix2_wide_hi_zext_lo(i64 %hi, i16 zeroext %lo) {
; CHECK-LABEL: neg_no_mix2_wide_hi_zext_lo:
; CHECK-NOT:   mix1.r
; CHECK-NOT:   mix2.r
; CHECK:       dep.z
; CHECK:       or
  %zlo = zext i16 %lo to i64
  %sh = shl i64 %hi, 16
  %res = or i64 %sh, %zlo
  ret i64 %res
}

define i64 @neg_no_mix1_zext_hi_wide_lo(i8 zeroext %hi, i64 %lo) {
; CHECK-LABEL: neg_no_mix1_zext_hi_wide_lo:
; CHECK-NOT:   mix1.r
; CHECK-NOT:   mix2.r
  %zhi = zext i8 %hi to i64
  %sh = shl i64 %zhi, 8
  %res = or i64 %sh, %lo
  ret i64 %res
}

; 8. IA64OptExt integration: mix2.r zero-extension narrows compare to cmp4
;    and eliminates redundant 32-bit extensions.
define i1 @unaligned_i32_cmp4(ptr %p, i32 zeroext %limit) {
; CHECK-LABEL: unaligned_i32_cmp4:
; CHECK:       mix1.r
; CHECK:       mix1.r
; CHECK:       mix2.r
; CHECK:       cmp4.ltu.unc
; CHECK-NOT:   zxt4
  %v = load i32, ptr %p, align 1
  %c = icmp ult i32 %v, %limit
  ret i1 %c
}

; 9. UnitA shladd preference over UnitI dep for non-stripping add/xor (shl 1..4).
define i64 @add_shl4_prefers_shladd(i8 zeroext %x, i64 %y) {
; CHECK-LABEL: add_shl4_prefers_shladd:
; CHECK:       shladd {{r[0-9]+}} = {{r[0-9]+}}, 4, {{r[0-9]+}}
; CHECK-NOT:   dep {{r[0-9]+}} =
  %zx = zext i8 %x to i64
  %s = shl i64 %zx, 4
  %ym = and i64 %y, 15
  %r = add i64 %s, %ym
  ret i64 %r
}

; 10. Slot4LoStrippedMask soundness: stripping low-32 mask on lo MUST force
;     mix4.r (never dep b7, lo, 56, 8 which would leak lo[55:32]).
define i64 @slot4_stripped_mask_must_use_mix4(i64 %lo, i8 zeroext %b7) {
; CHECK-LABEL: slot4_stripped_mask_must_use_mix4:
; CHECK:       mix4.r
; CHECK-NOT:   dep {{r[0-9]+}} = {{r[0-9]+}}, {{r[0-9]+}}, 56, 8
  %lo32 = and i64 %lo, 4294967295
  %zb7 = zext i8 %b7 to i64
  %hi = shl i64 %zb7, 56
  %r = or i64 %lo32, %hi
  ret i64 %r
}

; 11. ADD and XOR byte-packing trees (disjoint lanes -> zero carry).
define i64 @add_byte_pack_i32(i8 zeroext %b0, i8 zeroext %b1, i8 zeroext %b2, i8 zeroext %b3) {
; CHECK-LABEL: add_byte_pack_i32:
; CHECK:       mix1.r
; CHECK:       mix1.r
; CHECK:       mix2.r
; CHECK-NOT:   dep.z
  %z0 = zext i8 %b0 to i64
  %z1 = zext i8 %b1 to i64
  %z2 = zext i8 %b2 to i64
  %z3 = zext i8 %b3 to i64
  %s1 = shl i64 %z1, 8
  %a1 = add i64 %z0, %s1
  %s2 = shl i64 %z2, 16
  %a2 = add i64 %a1, %s2
  %s3 = shl i64 %z3, 24
  %a3 = add i64 %a2, %s3
  ret i64 %a3
}

define i64 @xor_byte_pack_i16(i8 zeroext %b0, i8 zeroext %b1) {
; CHECK-LABEL: xor_byte_pack_i16:
; CHECK:       mix1.r
; CHECK-NOT:   dep.z
  %z0 = zext i8 %b0 to i64
  %z1 = zext i8 %b1 to i64
  %s1 = shl i64 %z1, 8
  %r = xor i64 %z0, %s1
  ret i64 %r
}

; 12. selectDep negative overlap tests and AND(SHL) / pos-0 zext8 forms.
define i64 @neg_no_dep_overlapping_base(i64 %base, i8 zeroext %v) {
; CHECK-LABEL: neg_no_dep_overlapping_base:
; CHECK-NOT:   dep {{r[0-9]+}} =
; CHECK-NOT:   mix1.r
  %zv = zext i8 %v to i64
  %sh = shl i64 %zv, 8
  %r = or i64 %base, %sh
  ret i64 %r
}

define i64 @neg_no_dep_outside_mask_clears_live_bits(i64 %base, i64 %v) {
; CHECK-LABEL: neg_no_dep_outside_mask_clears_live_bits:
; CHECK-NOT:   dep {{r[0-9]+}} = r33, r32, 8, 8
  %masked_base = and i64 %base, 255
  %mv = and i64 %v, 255
  %sh = shl i64 %mv, 8
  %r = or i64 %masked_base, %sh
  ret i64 %r
}

define i64 @dep_and_shl_form(i64 %base, i64 %v) {
; CHECK-LABEL: dep_and_shl_form:
; CHECK:       dep r8 = r33, r32, 12, 8
  %cleared = and i64 %base, -1044481
  %sh = shl i64 %v, 12
  %field = and i64 %sh, 1044480
  %r = or i64 %cleared, %field
  ret i64 %r
}

define i64 @dep_pos0_zext8_into_cleared(i64 %base, i8 zeroext %v) {
; CHECK-LABEL: dep_pos0_zext8_into_cleared:
; CHECK:       dep r8 = r33, r32, 0, 8
  %cleared = and i64 %base, -256
  %zv = zext i8 %v to i64
  %r = or i64 %cleared, %zv
  ret i64 %r
}

; 13. IA64OptExt demanded-bits for mix4.r and forward known-bits for dep.
define i64 @mix4_eliminates_sxt4_inputs(i32 %a, i32 %b) {
; CHECK-LABEL: mix4_eliminates_sxt4_inputs:
; CHECK-NOT:   sxt4{{[ \t]}}
; CHECK-NOT:   zxt4{{[ \t]}}
; CHECK:       mix4.r r8 = r32, r33
; CHECK-NEXT:  br.ret.sptk.many b0
  %sa = sext i32 %a to i64
  %sb = sext i32 %b to i64
  %lo = and i64 %sb, 4294967295
  %hi = shl i64 %sa, 32
  %r = or i64 %hi, %lo
  ret i64 %r
}

define i1 @dep_on_u32_narrows_cmp4(i32 zeroext %base, i8 zeroext %v, i32 zeroext %limit) {
; CHECK-LABEL: dep_on_u32_narrows_cmp4:
; CHECK:       dep {{r[0-9]+}} = {{r[0-9]+}}, {{r[0-9]+}}, 16, 8
; CHECK:       cmp4.ltu.unc
; CHECK-NOT:   zxt4
  %b64 = zext i32 %base to i64
  %cleared = and i64 %b64, -16711681
  %v64 = zext i8 %v to i64
  %sh = shl i64 %v64, 16
  %ins = or i64 %cleared, %sh
  %l64 = zext i32 %limit to i64
  %c = icmp ult i64 %ins, %l64
  ret i1 %c
}

; 14. Volatile misaligned sextload i32 emits ld1.acq + mix tree + sxt4.
define i64 @volatile_unaligned_sext_i32_a1(ptr %p) {
; CHECK-LABEL: volatile_unaligned_sext_i32_a1:
; CHECK:       ld1.acq
; CHECK:       ld1.acq
; CHECK:       ld1.acq
; CHECK:       ld1.acq
; CHECK:       mix1.r
; CHECK:       mix1.r
; CHECK:       mix2.r
; CHECK:       sxt4
  %v = load volatile i32, ptr %p, align 1
  %s = sext i32 %v to i64
  ret i64 %s
}

