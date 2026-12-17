; RUN: llc -mtriple=ia64-pc-windows-msvc -O2 -verify-machineinstrs < %s | FileCheck %s

; Intel SDM Vol. 3: addp4 / shladdp4 zero-extends bits {31:0} and then copies
; GR[r3]{31:30} into GR[r1]{62:61}. A 32-bit zero-extended operand has unknown
; bits {31:30} and must NOT be used as r3 of addp4/shladdp4 for 32-bit zext add.

; Negative immediate (-7 has bits {31:30} == 0b11) + unknown 32-bit load:
; neither operand has bits {31:30} == 0, so addp4 imm14 must NOT be selected.
; CHECK-LABEL: add_zext32_neg_imm_no_addp4:
; CHECK-NOT: addp4 {{r[0-9]+}} = -7,
; CHECK: adds {{r[0-9]+}} = -7,
; CHECK: addp4 {{r[0-9]+}} = {{r[0-9]+}}, r0
define i64 @add_zext32_neg_imm_no_addp4(ptr %p) {
entry:
  %v = load i32, ptr %p, align 4
  %s = add i32 %v, -7
  %z = zext i32 %s to i64
  ret i64 %z
}

; Positive immediate (7 has bits {31:30} == 0b00) placed in r3 is valid;
; addp4 r1 = 7, r_unknown is NOT valid.
; CHECK-LABEL: add_zext32_pos_imm_safe_r3:
; CHECK-NOT: addp4 {{r[0-9]+}} = 7,
; CHECK: adds [[C:r[0-9]+]] = 7, r0
; CHECK: addp4 {{r[0-9]+}} = {{r[0-9]+}}, [[C]]
define i64 @add_zext32_pos_imm_safe_r3(ptr %p) {
entry:
  %v = load i32, ptr %p, align 4
  %s = add i32 %v, 7
  %z = zext i32 %s to i64
  ret i64 %z
}

; CHECK-LABEL: add_zext32_reg_no_addp4:
; CHECK: ld4
; CHECK: ld4
; CHECK: add {{r[0-9]+}} =
; CHECK: addp4 {{r[0-9]+}} = {{r[0-9]+}}, r0
define i64 @add_zext32_reg_no_addp4(ptr %p, ptr %q) {
entry:
  %a = load i32, ptr %p, align 4
  %b = load i32, ptr %q, align 4
  %s = add i32 %a, %b
  %z = zext i32 %s to i64
  ret i64 %z
}

; CHECK-LABEL: shladd_zext32_no_shladdp4:
; CHECK-NOT: shladdp4
; CHECK: shladd
; CHECK: addp4 {{r[0-9]+}} = {{r[0-9]+}}, r0
define i64 @shladd_zext32_no_shladdp4(ptr %p, ptr %q) {
entry:
  %a = load i32, ptr %p, align 4
  %b = load i32, ptr %q, align 4
  %sh = shl i32 %a, 2
  %s = add i32 %sh, %b
  %z = zext i32 %s to i64
  ret i64 %z
}

; When r3{31:30} is proven zero (e.g. zext i16 or masked < 0x40000000),
; addp4 / shladdp4 produces an exact 32-bit zero-extended sum in 1 cycle.

; CHECK-LABEL: add_zext16_neg_imm_uses_addp4:
; CHECK: ld2 [[V:r[0-9]+]] = [r32]
; CHECK: addp4 {{r[0-9]+}} = -7, [[V]]
; CHECK-NOT: zxt4
define i64 @add_zext16_neg_imm_uses_addp4(ptr %p) {
entry:
  %v = load i16, ptr %p, align 2
  %v32 = zext i16 %v to i32
  %s = add i32 %v32, -7
  %z = zext i32 %s to i64
  ret i64 %z
}

; CHECK-LABEL: shladd_masked30_uses_shladdp4:
; CHECK: shladdp4 {{r[0-9]+}} = {{r[0-9]+}}, 2, {{r[0-9]+}}
; CHECK-NOT: zxt4
define i64 @shladd_masked30_uses_shladdp4(i64 %a, i64 %b) {
entry:
  %bm = and i64 %b, 1073741823
  %sh = shl i64 %a, 2
  %s = add i64 %sh, %bm
  %z = and i64 %s, 4294967295
  ret i64 %z
}
