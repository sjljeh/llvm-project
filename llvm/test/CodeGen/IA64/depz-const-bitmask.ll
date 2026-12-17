; RUN: llc -mtriple=ia64-pc-windows-msvc -O2 -verify-machineinstrs < %s | FileCheck %s
; RUN: llc -mtriple=ia64-pc-windows-msvc -O2 -enable-new-pm -verify-machineinstrs < %s | FileCheck %s
; RUN: llc -mtriple=ia64-unknown-linux-gnu -O2 -verify-machineinstrs < %s | FileCheck %s
; RUN: llc -mtriple=ia64-unknown-linux-gnu -O2 -enable-new-pm -verify-machineinstrs < %s | FileCheck %s
; RUN: llc -mtriple=ia64-pc-windows-msvc -O2 -verify-machineinstrs < %s -o %t.win.s
; RUN: llvm-ias -N so -F COFF32_PLUS -X explicit -o %t.win.obj %t.win.s
; RUN: llc -mtriple=ia64-unknown-linux-gnu -O2 -verify-machineinstrs < %s -o %t.elf.s
; RUN: llvm-ias -N so -F ELF64 -X explicit -o %t.elf.o %t.elf.s

; --- Part A: 1-slot dep.z constant materialization ---

; Contiguous 1-bit runs outside signed 22-bit range use 1-slot dep.z (not movl).
; CHECK-LABEL: {{^\.?}}const_u32_max:
; CHECK-NOT: movl
; CHECK: dep.z r8 = -1, 0, 32
define i64 @const_u32_max() {
  ret i64 4294967295
}

; CHECK-LABEL: {{^\.?}}const_sign_bit:
; CHECK-NOT: movl
; CHECK: dep.z r8 = 1, 63, 1
define i64 @const_sign_bit() {
  ret i64 -9223372036854775808
}

; CHECK-LABEL: {{^\.?}}const_i64_max:
; CHECK-NOT: movl
; CHECK: dep.z r8 = -1, 0, 63
define i64 @const_i64_max() {
  ret i64 9223372036854775807
}

; CHECK-LABEL: {{^\.?}}const_u32_sign_bit:
; CHECK-NOT: movl
; CHECK: dep.z r8 = 1, 31, 1
define i64 @const_u32_sign_bit() {
  ret i64 2147483648
}

; CHECK-LABEL: {{^\.?}}const_sext_i32_min:
; CHECK-NOT: movl
; CHECK: dep.z r8 = -1, 31, 33
define i64 @const_sext_i32_min() {
  ret i64 -2147483648
}

; CHECK-LABEL: {{^\.?}}const_fp64_exp_mask:
; CHECK-NOT: movl
; CHECK: dep.z r8 = -1, 52, 11
define i64 @const_fp64_exp_mask() {
  ret i64 9218868437227405312
}

; Shifted positive and negative imm8 constants.
; CHECK-LABEL: {{^\.?}}const_shifted_pos_imm8:
; CHECK-NOT: movl
; CHECK: dep.z r8 = 85, 32, 7
define i64 @const_shifted_pos_imm8() {
  ret i64 365072220160
}

; CHECK-LABEL: {{^\.?}}const_shifted_neg_imm8:
; CHECK-NOT: movl
; CHECK: dep.z r8 = -127, 0, 32
define i64 @const_shifted_neg_imm8() {
  ret i64 4294967169
}

; Boundary values inside signed 22-bit MUST stay A-unit addl/adds (never dep.z).
; CHECK-LABEL: {{^\.?}}const_simm22_max:
; CHECK-NOT: dep.z
; CHECK-NOT: movl
; CHECK: {{(addl|mov)}} r8 = 2097151
define i64 @const_simm22_max() {
  ret i64 2097151
}

; CHECK-LABEL: {{^\.?}}const_simm22_min:
; CHECK-NOT: dep.z
; CHECK-NOT: movl
; CHECK: {{(addl|mov)}} r8 = -2097152
define i64 @const_simm22_min() {
  ret i64 -2097152
}

; Non-representable 64-bit constants MUST remain movl.
; CHECK-LABEL: {{^\.?}}const_non_depz:
; CHECK-NOT: dep.z
; CHECK: movl r8 = 1311768467463790320
define i64 @const_non_depz() {
  ret i64 1311768467463790320
}

; 0xffffff01 has bit 7 == 0 and bit 8 == 1 with bit 0 == 1: cannot fit dep.z.
; CHECK-LABEL: {{^\.?}}const_non_depz_bit7_gap:
; CHECK-NOT: dep.z
; CHECK: movl r8 = 4294967041
define i64 @const_non_depz_bit7_gap() {
  ret i64 4294967041
}

; --- Part B: Single-op bit-mask folding ---

; Full 64-bit contiguous cleared run -> 1-op dep 0.
; CHECK-LABEL: {{^\.?}}and_clear_mid_byte:
; CHECK-NOT: movl
; CHECK-NOT: dep.z
; CHECK: dep r8 = 0, {{r[0-9]+}}, 16, 8
define i64 @and_clear_mid_byte(i64 %x) {
  %r = and i64 %x, -16711681
  ret i64 %r
}

; Low contiguous 1-bit mask -> 1-op extr.u.
; CHECK-LABEL: {{^\.?}}and_low_31_bits:
; CHECK-NOT: movl
; CHECK-NOT: dep.z
; CHECK: extr.u r8 = {{r[0-9]+}}, 0, 31
define i64 @and_low_31_bits(i64 %x) {
  %r = and i64 %x, 2147483647
  ret i64 %r
}

; Known-zero upper 32 bits + 0xfffffffe -> 1-op UnitA `and -2, x` (zero movl).
; CHECK-LABEL: {{^\.?}}and_zext32_clear_low_bit:
; CHECK-NOT: movl
; CHECK-NOT: dep.z
; CHECK: ld4 [[LD:r[0-9]+]] = [{{r[0-9]+}}]
; CHECK: and r8 = -2, [[LD]]
define i64 @and_zext32_clear_low_bit(ptr %p) {
  %v = load i32, ptr %p, align 4
  %z = zext i32 %v to i64
  %r = and i64 %z, 4294967294
  ret i64 %r
}

; Known-zero upper 32 bits + 0xffffff00 -> 1-op dep 0, x, 0, 8 (zero movl).
; CHECK-LABEL: {{^\.?}}and_zext32_clear_low_byte:
; CHECK-NOT: movl
; CHECK-NOT: dep.z
; CHECK: ld4 [[LD:r[0-9]+]] = [{{r[0-9]+}}]
; CHECK: dep r8 = 0, [[LD]], 0, 8
define i64 @and_zext32_clear_low_byte(ptr %p) {
  %v = load i32, ptr %p, align 4
  %z = zext i32 %v to i64
  %r = and i64 %z, 4294967040
  ret i64 %r
}

; Known-zero upper 32 bits + 0x80000000 -> 1-op dep 0, x, 0, 31 (zero movl).
; CHECK-LABEL: {{^\.?}}and_zext32_keep_bit31:
; CHECK-NOT: movl
; CHECK-NOT: dep.z
; CHECK: ld4 [[LD:r[0-9]+]] = [{{r[0-9]+}}]
; CHECK: dep r8 = 0, [[LD]], 0, 31
define i64 @and_zext32_keep_bit31(ptr %p) {
  %v = load i32, ptr %p, align 4
  %z = zext i32 %v to i64
  %r = and i64 %z, 2147483648
  ret i64 %r
}

; Unknown upper 32 bits + 0xfffffffe MUST NOT fold to 1-op `and -2` or `dep 0`
; (upper 32 bits must also be cleared); uses 1-slot dep.z + and.
; CHECK-LABEL: {{^\.?}}and_unknown64_fffffffe:
; CHECK-NOT: movl
; CHECK: dep.z [[MASK:r[0-9]+]] = -1, 1, 31
; CHECK: and r8 =
define i64 @and_unknown64_fffffffe(i64 %x) {
  %r = and i64 %x, 4294967294
  ret i64 %r
}

; (srl (and x, 0xfffffff8), 3) -> single 1-op extr.u x, 3, 29 (bypassing the
; multi-use `and` dependency while materializing the stored mask via dep.z).
; CHECK-LABEL: {{^\.?}}srl_and_mask_to_extru:
; CHECK-NOT: movl
; CHECK-DAG: dep.z {{r[0-9]+}} = -1, 3, 29
; CHECK-DAG: extr.u r8 = {{r[0-9]+}}, 3, 29
define i64 @srl_and_mask_to_extru(i64 %x, ptr %sink) {
  %m = and i64 %x, 4294967288
  store i64 %m, ptr %sink, align 8
  %s = lshr i64 %m, 3
  ret i64 %s
}

; Contiguous OR bitfield -> 1-op dep -1, x, pos, len.
; CHECK-LABEL: {{^\.?}}or_set_mid_byte:
; CHECK-NOT: movl
; CHECK-NOT: dep.z
; CHECK: dep r8 = -1, {{r[0-9]+}}, 16, 8
define i64 @or_set_mid_byte(i64 %x) {
  %r = or i64 %x, 16711680
  ret i64 %r
}

; CHECK-LABEL: {{^\.?}}or_set_sign_bit:
; CHECK-NOT: movl
; CHECK-NOT: dep.z
; CHECK: dep r8 = -1, {{r[0-9]+}}, 63, 1
define i64 @or_set_sign_bit(i64 %x) {
  %r = or i64 %x, -9223372036854775808
  ret i64 %r
}

; Truncating store of 0xffffffff uses UnitA adds -1, r0 (no movl, no dep.z).
; CHECK-LABEL: {{^\.?}}truncstore_u32_all_ones:
; CHECK-NOT: movl
; CHECK-NOT: dep.z
; CHECK: adds [[NEG1:r[0-9]+]] = -1, r0
; CHECK: st4 [{{r[0-9]+}}] = [[NEG1]]
define void @truncstore_u32_all_ones(ptr %p) {
  store i32 -1, ptr %p, align 4
  ret void
}
