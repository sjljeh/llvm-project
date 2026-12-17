; RUN: llc -mtriple=alpha-pc-windows-msvc -mcpu=ev4 -O2 -verify-machineinstrs < %s | FileCheck %s --check-prefix=EV4
; RUN: llc -mtriple=alpha-pc-windows-msvc -mcpu=ev5 -O2 -verify-machineinstrs < %s | FileCheck %s --check-prefix=EV4
; RUN: llc -mtriple=alpha-pc-windows-msvc -mcpu=ev4 -O2 -pre-RA-sched=fast -enable-misched=false -disable-post-ra -verify-machineinstrs < %s | FileCheck %s --check-prefix=EV4
; RUN: llc -mtriple=alpha-pc-windows-msvc -mcpu=ev4 -O2 -pre-RA-sched=linearize -enable-misched=false -disable-post-ra -verify-machineinstrs < %s | FileCheck %s --check-prefix=EV4
; RUN: llc -mtriple=alpha-pc-windows-msvc -mcpu=ev56 -O2 -verify-machineinstrs < %s | FileCheck %s --check-prefix=EV56
; RUN: llc -mtriple=alpha-pc-windows-msvc -mcpu=ev6 -O2 -verify-machineinstrs < %s | FileCheck %s --check-prefix=EV6
; RUN: llc -mtriple=alpha64-pc-windows-msvc -mcpu=ev6 -O2 -verify-machineinstrs < %s | FileCheck %s --check-prefix=EV6

; Bug 1a: Unaligned 4-byte store at p+13 on EV4/EV5 lowers to two indivisible
; unaligned word RMWs (STW_U_RMW); no store may interleave between ldq_u and
; its matching stq_u.
define void @unaligned_store4_p13(ptr %p, i32 %v) {
; EV4-LABEL: unaligned_store4_p13:
; EV4:       ldq_u
; EV4:       ldq_u
; EV4-NOT:   stq_u
; EV4:       inswh
; EV4:       mskwh
; EV4:       bis
; EV4:       stq_u
; EV4-NOT:   ldq_u
; EV4:       inswl
; EV4:       mskwl
; EV4:       bis
; EV4:       stq_u
; EV4:       ldq_u
; EV4:       ldq_u
; EV4-NOT:   stq_u
; EV4:       inswh
; EV4:       mskwh
; EV4:       bis
; EV4:       stq_u
; EV4-NOT:   ldq_u
; EV4:       inswl
; EV4:       mskwl
; EV4:       bis
; EV4:       stq_u
; EV4:       ret
; EV56-LABEL: unaligned_store4_p13:
; EV56:       stb
; EV56:       ret
  %dst = getelementptr i8, ptr %p, i32 13
  store i32 %v, ptr %dst, align 1
  ret void
}

; Storing zero to a byte on non-BWX omits insbl and bis (ldq_u + mskbl + stq_u).
define void @store_zero_i8(ptr %p) {
; EV4-LABEL: store_zero_i8:
; EV4:       ldq_u
; EV4-NOT:   insbl
; EV4:       mskbl
; EV4:       stq_u
; EV4:       ret
  store i8 0, ptr %p, align 1
  ret void
}

define void @unaligned_memcpy4_p13(ptr %p, ptr %q) {
; EV4-LABEL: unaligned_memcpy4_p13:
; EV4:       mskwh
; EV4:       stq_u
; EV4-NOT:   ldq_u
; EV4:       mskwl
; EV4:       stq_u
; EV4:       ldq_u
; EV4:       ldq_u
; EV4-NOT:   stq_u
; EV4:       mskwh
; EV4:       stq_u
; EV4-NOT:   ldq_u
; EV4:       mskwl
; EV4:       stq_u
; EV4:       ret
  %dst = getelementptr i8, ptr %p, i32 13
  %v = load i32, ptr %q, align 1
  store i32 %v, ptr %dst, align 1
  ret void
}

; Bug 1b: Same-quadword stl/stq_u + dependent byte store under -pre-RA-sched=fast
; must not hoist ldq_u above the earlier stl to p+4.
define void @same_qw_stl_then_byte(ptr %p, i32 %v, i32 %idx) {
; EV4-LABEL: same_qw_stl_then_byte:
; EV4:       stl
; EV4:       ldq_u
; EV4:       extbl
; EV4:       ldq_u
; EV4-NOT:   stl
; EV4:       mskbl
; EV4:       stq_u
; EV4:       ret
  %p4 = getelementptr i8, ptr %p, i32 4
  store i32 %v, ptr %p4, align 4
  %off = and i32 %idx, 3
  %pe = getelementptr i8, ptr %p4, i32 %off
  %b = load i8, ptr %pe, align 1
  store i8 %b, ptr %p, align 1
  ret void
}

; Bug 2a: Vector element extract/insert on Alpha32 must use i64 index width.
define i8 @extract_v8i8(<8 x i8> %v, i64 %i) {
; EV6-LABEL: extract_v8i8:
; EV6:       ret
; EV56-LABEL: extract_v8i8:
; EV56:       ret
  %e = extractelement <8 x i8> %v, i64 %i
  ret i8 %e
}

define <8 x i8> @insert_v8i8(<8 x i8> %v, i8 %x, i64 %i) {
; EV6-LABEL: insert_v8i8:
; EV6:       ret
; EV56-LABEL: insert_v8i8:
; EV56:       ret
  %r = insertelement <8 x i8> %v, i8 %x, i64 %i
  ret <8 x i8> %r
}

; Bug 2b: Non-f32 i32 = bitcast under +fix (EV6) must not fall into LowerVAARG.
define i32 @bitcast_v2i16_to_i32(<2 x i16> %v) {
; EV6-LABEL: bitcast_v2i16_to_i32:
; EV6:       ret
  %r = bitcast <2 x i16> %v to i32
  ret i32 %r
}

define i32 @bitcast_v4i8_to_i32(<4 x i8> %v) {
; EV6-LABEL: bitcast_v4i8_to_i32:
; EV6:       ret
  %r = bitcast <4 x i8> %v to i32
  ret i32 %r
}

; Bug 2c: 2-value BUILD_VECTOR / INSERT_VECTOR_ELT must not loop via shuffles.
define <4 x i16> @build_2val_v4i16(i16 %a, i16 %b) {
; EV6-LABEL: build_2val_v4i16:
; EV6:       ret
; EV56-LABEL: build_2val_v4i16:
; EV56:       ret
  %v0 = insertelement <4 x i16> poison, i16 %a, i64 0
  %v1 = insertelement <4 x i16> %v0, i16 %b, i64 1
  %v2 = insertelement <4 x i16> %v1, i16 %a, i64 2
  %v3 = insertelement <4 x i16> %v2, i16 %b, i64 3
  ret <4 x i16> %v3
}

; Bug 2d: Extending loads / truncating stores on narrower vectors (v4i8, v4i1).
define void @load_xor_store_v4i8(ptr %p, <4 x i8> %v) {
; EV6-LABEL: load_xor_store_v4i8:
; EV6:       ret
; EV56-LABEL: load_xor_store_v4i8:
; EV56:       ret
  %a = load <4 x i8>, ptr %p, align 4
  %b = xor <4 x i8> %a, %v
  store <4 x i8> %b, ptr %p, align 4
  ret void
}

define i4 @bitcast_v4i1_to_i4(<4 x i1> %v) {
; EV6-LABEL: bitcast_v4i1_to_i4:
; EV6:       ret
; EV56-LABEL: bitcast_v4i1_to_i4:
; EV56:       ret
  %r = bitcast <4 x i1> %v to i4
  ret i4 %r
}

; Bug 3: Alpha32 PreprocessISelDAG dead-node cleanup under -pre-RA-sched=linearize.
define void @alpha32_linearize_dead_addr(ptr %pp, i32 %idx) {
; EV4-LABEL: alpha32_linearize_dead_addr:
; EV4:       ret
  %base = load ptr, ptr %pp, align 4
  %gep1 = getelementptr i8, ptr %base, i32 %idx
  %gep2 = getelementptr i8, ptr %gep1, i32 168
  store i32 1, ptr %gep2, align 4
  %v = load i32, ptr %gep1, align 4
  store i32 %v, ptr %pp, align 4
  ret void
}
