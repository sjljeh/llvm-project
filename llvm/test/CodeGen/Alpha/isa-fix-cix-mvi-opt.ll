; RUN: llc -mtriple=alpha-unknown-linux-gnu -mcpu=ev67 -O2 -verify-machineinstrs < %s | FileCheck %s --check-prefix=EV67
; RUN: llc -mtriple=alpha-unknown-linux-gnu -mcpu=ev7 -O2 -verify-machineinstrs < %s | FileCheck %s --check-prefix=EV7
; RUN: llc -mtriple=alpha-unknown-linux-gnu -mcpu=ev8 -O2 -verify-machineinstrs < %s | FileCheck %s --check-prefix=EV7
; RUN: llc -mtriple=alpha-unknown-linux-gnu -mcpu=ev4 -O2 -verify-machineinstrs < %s | FileCheck %s --check-prefix=EV4

declare i64 @llvm.ctlz.i64(i64, i1 immarg)
declare i64 @llvm.cttz.i64(i64, i1 immarg)
declare i64 @llvm.abs.i64(i64, i1 immarg)
declare <8 x i8> @llvm.umin.v8i8(<8 x i8>, <8 x i8>)
declare <8 x i8> @llvm.smax.v8i8(<8 x i8>, <8 x i8>)
declare <4 x i16> @llvm.smin.v4i16(<4 x i16>, <4 x i16>)
declare <4 x i16> @llvm.umax.v4i16(<4 x i16>, <4 x i16>)
declare void @llvm.prefetch.p0(ptr, i32 immarg, i32 immarg, i32 immarg)

; FIX: direct ftois / itofs for float <-> i32 bitcast without stack spills.
define i32 @bitcast_f32_to_i32(float %x) {
; EV67-LABEL: bitcast_f32_to_i32:
; EV67-NOT:   sts
; EV67:       ftois $f16,$0
; EV67:       ret
  %r = bitcast float %x to i32
  ret i32 %r
}

define float @bitcast_i32_to_f32(i32 %x) {
; EV67-LABEL: bitcast_i32_to_f32:
; EV67-NOT:   stl
; EV67:       itofs $16,$f0
; EV67:       ret
  %r = bitcast i32 %x to float
  ret float %r
}

; CIX: branchless ctlz / cttz without spurious zero-check branch.
define i64 @test_ctlz(i64 %x) {
; EV67-LABEL: test_ctlz:
; EV67-NOT:   beq
; EV67:       ctlz $16,$0
; EV67:       ret
  %r = call i64 @llvm.ctlz.i64(i64 %x, i1 false)
  ret i64 %r
}

define i64 @test_cttz(i64 %x) {
; EV67-LABEL: test_cttz:
; EV67-NOT:   beq
; EV67:       cttz $16,$0
; EV67:       ret
  %r = call i64 @llvm.cttz.i64(i64 %x, i1 false)
  ret i64 %r
}

; MVI (+max) packed vector min/max and crash-free RetCC_Alpha on all CPUs.
define <8 x i8> @vec_umin_v8i8(<8 x i8> %a, <8 x i8> %b) {
; EV67-LABEL: vec_umin_v8i8:
; EV67:       minub8 $16,$17,$0
; EV67:       ret
; EV4-LABEL:  vec_umin_v8i8:
; EV4-NOT:    minub8
; EV4:        ret
  %r = call <8 x i8> @llvm.umin.v8i8(<8 x i8> %a, <8 x i8> %b)
  ret <8 x i8> %r
}

define <8 x i8> @vec_smax_v8i8(<8 x i8> %a, <8 x i8> %b) {
; EV67-LABEL: vec_smax_v8i8:
; EV67:       maxsb8 $16,$17,$0
; EV67:       ret
  %r = call <8 x i8> @llvm.smax.v8i8(<8 x i8> %a, <8 x i8> %b)
  ret <8 x i8> %r
}

define <4 x i16> @vec_smin_v4i16(<4 x i16> %a, <4 x i16> %b) {
; EV67-LABEL: vec_smin_v4i16:
; EV67:       minsw4 $16,$17,$0
; EV67:       ret
  %r = call <4 x i16> @llvm.smin.v4i16(<4 x i16> %a, <4 x i16> %b)
  ret <4 x i16> %r
}

define <4 x i16> @vec_umax_v4i16(<4 x i16> %a, <4 x i16> %b) {
; EV67-LABEL: vec_umax_v4i16:
; EV67:       maxuw4 $16,$17,$0
; EV67:       ret
  %r = call <4 x i16> @llvm.umax.v4i16(<4 x i16> %a, <4 x i16> %b)
  ret <4 x i16> %r
}

; Scalar optimizations: mul_15 / mul_31 (SLi + subq), mul32_5 (s4addl),
; extbl/extwl immediate, abs via cmov, 64-bit constant ALU synthesis.
define i64 @mul_15(i64 %x) {
; EV67-LABEL: mul_15:
; EV67-NOT:   mulq
; EV67:       sll $16,4,[[T:\$[0-9]+]]
; EV67:       subq [[T]],$16,$0
; EV67:       ret
  %r = mul i64 %x, 15
  ret i64 %r
}

define i64 @mul_31(i64 %x) {
; EV67-LABEL: mul_31:
; EV67-NOT:   mulq
; EV67:       sll $16,5,[[T:\$[0-9]+]]
; EV67:       subq [[T]],$16,$0
; EV67:       ret
  %r = mul i64 %x, 31
  ret i64 %r
}

define i32 @mul32_5(i32 %x) {
; EV67-LABEL: mul32_5:
; EV67-NOT:   mull
; EV67:       s4addl $16,$16,$0
; EV67:       ret
  %r = mul i32 %x, 5
  ret i32 %r
}

define i64 @ext_byte2(i64 %x) {
; EV67-LABEL: ext_byte2:
; EV67:       extbl $16,2,$0
; EV67:       ret
  %s = lshr i64 %x, 16
  %r = and i64 %s, 255
  ret i64 %r
}

define i64 @ext_word2(i64 %x) {
; EV67-LABEL: ext_word2:
; EV67:       extwl $16,2,$0
; EV67:       ret
  %s = lshr i64 %x, 16
  %r = and i64 %s, 65535
  ret i64 %r
}

define i64 @test_abs(i64 %x) {
; EV67-LABEL: test_abs:
; EV67-NOT:   beq
; EV67-NOT:   bne
; EV67:       subq
; EV67:       ret
  %r = call i64 @llvm.abs.i64(i64 %x, i1 false)
  ret i64 %r
}

; Direct f32 comparison/select without cvtst/s promotion.
define float @f32_select_olt(float %a, float %b, float %x, float %y) {
; EV67-LABEL: f32_select_olt:
; EV67-NOT:   cvtst/s
; EV67:       cmptlt/su $f16,$f17,
; EV67:       {{fcmoveq|fcmovne}}
; EV67:       ret
  %c = fcmp olt float %a, %b
  %r = select i1 %c, float %x, float %y
  ret float %r
}

; 64-bit constants 1ULL<<32 and 0xFFFFFFFF00000000 synthesized without .rdata load.
define i64 @const_1_shl_32() {
; EV67-LABEL: const_1_shl_32:
; EV67-NOT:   ldq
; EV67:       lda [[T:\$[0-9]+]],1($31)
; EV67:       sll [[T]],32,$0
; EV67:       ret
  ret i64 4294967296
}

define i64 @const_hi32_mask() {
; EV67-LABEL: const_hi32_mask:
; EV67-NOT:   ldq
; EV67:       lda [[T:\$[0-9]+]],-1($31)
; EV67:       zapnot [[T]],240,$0
; EV67:       ret
  ret i64 -4294967296
}

; Hardware prefetch lowering (EV7 enables ldt $f31 for write locality=0).
define void @test_prefetches(ptr %p) {
; EV67-LABEL: test_prefetches:
; EV67:       ldl $31,0($16)
; EV67:       ldq $31,64($16)
; EV67:       lds $f31,128($16)
; EV67:       lds $f31,192($16)
; EV67:       ret
; EV7-LABEL:  test_prefetches:
; EV7:        ldl $31,0($16)
; EV7:        ldq $31,64($16)
; EV7:        lds $f31,128($16)
; EV7:        ldt $f31,192($16)
; EV7:        ret
  call void @llvm.prefetch.p0(ptr %p, i32 0, i32 3, i32 1)
  %p1 = getelementptr i8, ptr %p, i64 64
  call void @llvm.prefetch.p0(ptr %p1, i32 0, i32 0, i32 1)
  %p2 = getelementptr i8, ptr %p, i64 128
  call void @llvm.prefetch.p0(ptr %p2, i32 1, i32 3, i32 1)
  %p3 = getelementptr i8, ptr %p, i64 192
  call void @llvm.prefetch.p0(ptr %p3, i32 1, i32 0, i32 1)
  ret void
}
