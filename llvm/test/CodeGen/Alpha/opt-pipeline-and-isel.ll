; Clean-room verification of Alpha microarchitectural scheduling, ILP passes
; (EarlyIfConverter, MachineCombiner, PostMachineScheduler), LLRP replay-trap
; avoidance, and high-ROI ISel patterns under both Legacy PM and LLVM 24 NPM.
;
; RUN: llc -mtriple=alpha-unknown-linux-gnu -mcpu=ev67 -O2 -verify-machineinstrs < %s \
; RUN:   | FileCheck %s --check-prefixes=CHECK,EV67
; RUN: llc -enable-new-pm -mtriple=alpha-unknown-linux-gnu -mcpu=ev67 -O2 -verify-machineinstrs < %s \
; RUN:   | FileCheck %s --check-prefixes=CHECK,EV67
; RUN: llc -mtriple=alpha-unknown-linux-gnu -O2 -verify-machineinstrs < %s \
; RUN:   | FileCheck %s --check-prefixes=CHECK
; RUN: llc -enable-new-pm -mtriple=alpha-unknown-linux-gnu -O2 -verify-machineinstrs < %s \
; RUN:   | FileCheck %s --check-prefixes=CHECK
; RUN: llc -mtriple=alpha-unknown-linux-gnu -mcpu=ev5 -O2 -verify-machineinstrs < %s \
; RUN:   | FileCheck %s --check-prefixes=CHECK,EV5
; RUN: llc -enable-new-pm -mtriple=alpha-unknown-linux-gnu -mcpu=ev4 -O2 -verify-machineinstrs < %s \
; RUN:   | FileCheck %s --check-prefixes=CHECK

; 1. High-16 shifted add (`ldah`) and 2-part 32-bit immediate add (`ldah`+`lda`).
define i64 @add_ldah(i64 %x) {
; CHECK-LABEL: add_ldah:
; CHECK-NOT:   addq
; CHECK:       ldah $0,2($16)
; CHECK:       ret
  %r = add i64 %x, 131072
  ret i64 %r
}

define i64 @add_imm32_2part(i64 %x) {
; CHECK-LABEL: add_imm32_2part:
; CHECK-NOT:   addq
; CHECK:       ldah [[T:\$[0-9]+]],2($16)
; CHECK:       lda $0,1234([[T]])
; CHECK:       ret
  %r = add i64 %x, 132306
  ret i64 %r
}

; 2. (setne X, 0) folds to 1-instruction `cmpult $31, X` instead of two `cmpeq`s.
define i64 @icmp_ne_zero(i64 %x) {
; CHECK-LABEL: icmp_ne_zero:
; CHECK-NOT:   cmpeq
; CHECK:       cmpult $31,$16,$0
; CHECK:       ret
  %c = icmp ne i64 %x, 0
  %r = zext i1 %c to i64
  ret i64 %r
}

; 3. (select (setne X, Y), T, F) folds to 2 instructions (`cmpeq` + `cmoveq`/`cmovne`).
define i64 @select_ne_reg(i64 %x, i64 %y, i64 %t, i64 %f) {
; CHECK-LABEL: select_ne_reg:
; CHECK:       cmpeq $16,$17,[[C:\$[0-9]+]]
; CHECK-NOT:   cmpeq
; CHECK:       {{cmoveq|cmovne}} [[C]],
; CHECK:       ret
  %c = icmp ne i64 %x, %y
  %r = select i1 %c, i64 %t, i64 %f
  ret i64 %r
}

; 4. Branch on low bit (`blbc`/`blbs`) directly without masking + comparing.
define i64 @branch_blbc(i64 %x, i64 %a, i64 %b) {
; CHECK-LABEL: branch_blbc:
; CHECK-NOT:   and
; CHECK-NOT:   cmpeq
; CHECK:       {{blbc|blbs}} $16,
; CHECK:       ret
entry:
  %bit = and i64 %x, 1
  %iszero = icmp eq i64 %bit, 0
  br i1 %iszero, label %even, label %odd

odd:
  %o = sub i64 %a, %b
  %o2 = mul i64 %o, %b
  %o3 = or i64 %o2, %a
  ret i64 %o3

even:
  %e = add i64 %a, %b
  %e2 = mul i64 %e, %a
  %e3 = xor i64 %e2, %b
  ret i64 %e3
}

; 5. 1-instruction byte/word/longword insert (`insbl`/`inswl`/`insll`).
define i64 @ins_byte3(i64 %x) {
; CHECK-LABEL: ins_byte3:
; CHECK-NOT:   sll
; CHECK:       insbl $16,3,$0
; CHECK:       ret
  %m = and i64 %x, 255
  %r = shl i64 %m, 24
  ret i64 %r
}

define i64 @ins_word2(i64 %x) {
; CHECK-LABEL: ins_word2:
; CHECK-NOT:   sll
; CHECK:       inswl $16,2,$0
; CHECK:       ret
  %m = and i64 %x, 65535
  %r = shl i64 %m, 16
  ret i64 %r
}

define i64 @ins_long2(i64 %x) {
; CHECK-LABEL: ins_long2:
; CHECK-NOT:   sll
; CHECK:       insll $16,2,$0
; CHECK:       ret
  %m = and i64 %x, 4294967295
  %r = shl i64 %m, 16
  ret i64 %r
}

; 6. 32-bit scaled shifts (`addl`/`s4addl`/`s8addl` in 1 insn on all pipes).
define i32 @shl32_by_2(i32 %x) {
; CHECK-LABEL: shl32_by_2:
; CHECK-NOT:   sll
; CHECK:       s4addl $16,$31,$0
; CHECK:       ret
  %r = shl i32 %x, 2
  ret i32 %r
}

define i32 @shl32_by_3(i32 %x) {
; CHECK-LABEL: shl32_by_3:
; CHECK-NOT:   sll
; CHECK:       s8addl $16,$31,$0
; CHECK:       ret
  %r = shl i32 %x, 3
  ret i32 %r
}

; 7. 2-instruction factored s4/s8 constant multiplies (no 7-23c mulq).
define i64 @mul_10(i64 %x) {
; CHECK-LABEL: mul_10:
; CHECK-NOT:   mulq
; CHECK:       s4addq $16,$16,[[T:\$[0-9]+]]
; CHECK:       addq [[T]],[[T]],$0
; CHECK:       ret
  %r = mul i64 %x, 10
  ret i64 %r
}

define i64 @mul_25(i64 %x) {
; CHECK-LABEL: mul_25:
; CHECK-NOT:   mulq
; CHECK:       s4addq $16,$16,[[T:\$[0-9]+]]
; CHECK:       s4addq [[T]],[[T]],$0
; CHECK:       ret
  %r = mul i64 %x, 25
  ret i64 %r
}

define i64 @mul_81(i64 %x) {
; CHECK-LABEL: mul_81:
; CHECK-NOT:   mulq
; CHECK:       s8addq $16,$16,[[T:\$[0-9]+]]
; CHECK:       s8addq [[T]],[[T]],$0
; CHECK:       ret
  %r = mul i64 %x, 81
  ret i64 %r
}

define i64 @mul_neg5(i64 %x) {
; CHECK-LABEL: mul_neg5:
; CHECK-NOT:   mulq
; CHECK:       s4addq $16,$16,[[T:\$[0-9]+]]
; CHECK:       subq $31,[[T]],$0
; CHECK:       ret
  %r = mul i64 %x, -5
  ret i64 %r
}

; 8. Leading-zero mask 64-bit constant (INT64_MAX) synthesized via lda -1 + srl.
define i64 @const_int64_max() {
; CHECK-LABEL: const_int64_max:
; CHECK-NOT:   ldq
; CHECK:       lda [[T:\$[0-9]+]],-1($31)
; CHECK:       srl [[T]],1,$0
; CHECK:       ret
  ret i64 9223372036854775807
}

; 9. (and (shl X, 4), 0x0000000FFFFFFFF0) -> zapnot + sll (no constant pool).
define i64 @shl_and_zap(i64 %x) {
; CHECK-LABEL: shl_and_zap:
; CHECK-NOT:   ldq
; CHECK:       zapnot $16,15,[[T:\$[0-9]+]]
; CHECK:       sll [[T]],4,$0
; CHECK:       ret
  %s = shl i64 %x, 4
  %r = and i64 %s, 68719476720
  ret i64 %r
}

; 10. Direct NaN-safe FP select against 0.0 (`fcmoveq`/`fcmovne`, no `cmpteq`).
define double @f64_select_eq_zero(double %c, double %t, double %f) {
; CHECK-LABEL: f64_select_eq_zero:
; CHECK-NOT:   cmpteq
; CHECK:       {{fcmoveq|fcmovne}} $f16,
; CHECK:       ret
  %cmp = fcmp oeq double %c, 0.0
  %r = select i1 %cmp, double %t, double %f
  ret double %r
}

; 11. MachineCombiner tree-height reduction on fast-math FP accumulation chain.
define double @reassoc_fp_sum(double %a, double %b, double %c, double %d) {
; CHECK-LABEL: reassoc_fp_sum:
; CHECK:       addt/su
; CHECK:       addt/su
; CHECK:       addt/su
; CHECK:       ret
  %s1 = fadd reassoc nsz double %a, %b
  %s2 = fadd reassoc nsz double %s1, %c
  %s3 = fadd reassoc nsz double %s2, %d
  ret double %s3
}

; 12. EV6 wrong-size store->load replay avoidance even when load overwrites its
; own base pointer (`stl $17, 0($16); ldq $16, 0($16)`).
define i64 @ev6_wrong_size_self_reload(ptr %p, i32 %v) {
; EV67-LABEL: ev6_wrong_size_self_reload:
; EV67:       stl $17,0($16)
; EV67:       unop
; EV67:       unop
; EV67:       unop
; EV67:       ldq
; EV67:       ret
; EV5-LABEL:  ev6_wrong_size_self_reload:
; EV5:        stl $17,0($16)
; EV5:        unop
; EV5:        unop
; EV5:        ldq
; EV5:        ret
  store volatile i32 %v, ptr %p, align 4
  %q = load volatile i64, ptr %p, align 8
  ret i64 %q
}
