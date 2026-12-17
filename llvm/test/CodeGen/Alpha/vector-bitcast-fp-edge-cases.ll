; RUN: llc -mtriple=alpha-pc-windows-msvc12.0 -mcpu=ev6 -O3 -verify-machineinstrs < %s | FileCheck %s --check-prefix=EV6
; RUN: llc -mtriple=alpha-pc-windows-msvc12.0 -mcpu=pca56 -O2 -verify-machineinstrs < %s | FileCheck %s --check-prefix=PCA56
; RUN: llc -mtriple=alpha-pc-windows-msvc12.0 -mcpu=ev4 -O2 -verify-machineinstrs < %s | FileCheck %s --check-prefix=EV4
; RUN: llc -mtriple=alpha64-pc-windows-msvc12.0 -mcpu=ev6 -O2 -verify-machineinstrs < %s | FileCheck %s --check-prefix=EV6
; RUN: llc -mtriple=alpha64-pc-windows-msvc12.0 -mcpu=ev4 -O2 -pre-RA-sched=linearize -verify-machineinstrs < %s | FileCheck %s --check-prefix=EV4

declare <8 x i8> @llvm.smin.v8i8(<8 x i8>, <8 x i8>)
declare <4 x i16> @llvm.smin.v4i16(<4 x i16>, <4 x i16>)
declare float @llvm.minimum.f32(float, float)
declare float @llvm.maximum.f32(float, float)
declare float @llvm.minimumnum.f32(float, float)
declare float @llvm.maximumnum.f32(float, float)
declare i1 @llvm.is.fpclass.f32(float, i32)
declare double @ext_foo(ptr)
declare double @llvm.ceil.f64(double)
declare void @ext_bar(ptr, double)

; Bitcast f64 -> v8i8/v4i16 uses ftoit under +fix and expands through memory
; without +fix (e.g. pca56 with +max/-fix or ev4).
define void @bitcast_f64_v8i8_smin(double %x, <8 x i8> %y, ptr %out) {
; EV6-LABEL: bitcast_f64_v8i8_smin:
; EV6:       ftoit $f16,
; EV6:       minsb8
;
; PCA56-LABEL: bitcast_f64_v8i8_smin:
; PCA56:       stt $f16,
; PCA56:       ldq
; PCA56:       minsb8
;
; EV4-LABEL: bitcast_f64_v8i8_smin:
; EV4:       ret
  %a = bitcast double %x to <8 x i8>
  %r = call <8 x i8> @llvm.smin.v8i8(<8 x i8> %a, <8 x i8> %y)
  store <8 x i8> %r, ptr %out, align 8
  ret void
}

define double @bitcast_v4i16_f64_add(<4 x i16> %x, <4 x i16> %y, double %z) {
; EV6-LABEL: bitcast_v4i16_f64_add:
; EV6:       minsw4
; EV6:       itoft
; EV6:       addt/su
;
; PCA56-LABEL: bitcast_v4i16_f64_add:
; PCA56:       minsw4
; PCA56:       stq
; PCA56:       ldt
;
; EV4-LABEL: bitcast_v4i16_f64_add:
; EV4:       addt/su
  %m = call <4 x i16> @llvm.smin.v4i16(<4 x i16> %x, <4 x i16> %y)
  %d = bitcast <4 x i16> %m to double
  %r = fadd double %d, %z
  ret double %r
}

; Vector udiv/urem pairs must expand SDIVREM/UDIVREM rather than failing ISel.
define void @vec_v4i16_udivrem(<4 x i16> %a, <4 x i16> %b, ptr %qout, ptr %rout) {
; EV6-LABEL: vec_v4i16_udivrem:
; EV6:       ret
; PCA56-LABEL: vec_v4i16_udivrem:
; PCA56:       ret
; EV4-LABEL: vec_v4i16_udivrem:
; EV4:       ret
  %q = udiv <4 x i16> %a, %b
  %r = urem <4 x i16> %a, %b
  store <4 x i16> %q, ptr %qout, align 8
  store <4 x i16> %r, ptr %rout, align 8
  ret void
}

; frem f32/f64 lowers via fmodf/fmod libcalls on Windows MSVC (not ExpandIRInsts
; frexpf/ldexpf which are absent from MSVCRT).
define float @frem_f32_libcall(float %a, float %b) {
; EV6-LABEL: frem_f32_libcall:
; EV6:       bsr $26,$fmodf..ng
; EV4-LABEL: frem_f32_libcall:
; EV4:       bsr $26,$fmodf..ng
  %r = frem float %a, %b
  ret float %r
}

define double @frem_f64_libcall(double %a, double %b) {
; EV6-LABEL: frem_f64_libcall:
; EV6:       bsr $26,$fmod..ng
; EV4-LABEL: frem_f64_libcall:
; EV4:       bsr $26,$fmod..ng
  %r = frem double %a, %b
  ret double %r
}

; f32 minimum/maximum/minimumnum/maximumnum and is.fpclass lower in i64 without
; creating illegal i32 bitcast/setcc nodes after type legalization.
define float @f32_min_max_variants(float %a, float %b) {
; EV6-LABEL: f32_min_max_variants:
; EV6:       ftois
; EV6:       ret
; EV4-LABEL: f32_min_max_variants:
; EV4:       ret
  %m0 = call float @llvm.minimum.f32(float %a, float %b)
  %m1 = call float @llvm.maximum.f32(float %m0, float %b)
  %m2 = call float @llvm.minimumnum.f32(float %m1, float %a)
  %m3 = call float @llvm.maximumnum.f32(float %m2, float %b)
  ret float %m3
}

define i1 @f32_is_fpclass_poszero(float %a) {
; EV6-LABEL: f32_is_fpclass_poszero:
; EV6:       ftois $f16,$0
; EV6:       zapnot $0,15,$0
; EV6:       cmpeq $0,0,$0
; EV6:       ret
; EV4-LABEL: f32_is_fpclass_poszero:
; EV4:       sts $f16,
; EV4:       ldl
; EV4:       ret
  %r = call i1 @llvm.is.fpclass.f32(float %a, i32 64)
  ret i1 %r
}

; half (f16) and bfloat (bf16) load/store/conversions.
define float @load_bf16_to_f32(ptr %p) {
; EV6-LABEL: load_bf16_to_f32:
; EV6:       ldwu $0,0($16)
; EV6:       sll $0,16,$0
; EV6:       itofs $0,$f0
; EV6:       ret
; EV4-LABEL: load_bf16_to_f32:
; EV4:       sll
; EV4:       stl
; EV4:       lds $f0,
; EV4:       ret
  %v = load bfloat, ptr %p, align 2
  %r = fpext bfloat %v to float
  ret float %r
}

define void @store_f32_to_bf16(float %a, ptr %p) {
; EV6-LABEL: store_f32_to_bf16:
; EV6:       bsr $26,$__truncsfbf2..ng
; EV6:       stw
; EV4-LABEL: store_f32_to_bf16:
; EV4:       bsr $26,$__truncsfbf2..ng
; EV4:       stq_u
  %v = fptrunc float %a to bfloat
  store bfloat %v, ptr %p, align 2
  ret void
}

define float @load_f16_to_f32(ptr %p) {
; EV6-LABEL: load_f16_to_f32:
; EV6:       bsr $26,$__extendhfsf2..ng
; EV4-LABEL: load_f16_to_f32:
; EV4:       bsr $26,$__extendhfsf2..ng
  %v = load half, ptr %p, align 2
  %r = fpext half %v to float
  ret float %r
}

define void @store_f32_to_f16(float %a, ptr %p) {
; EV6-LABEL: store_f32_to_f16:
; EV6:       bsr $26,$__truncsfhf2..ng
; EV6:       stw
; EV4-LABEL: store_f32_to_f16:
; EV4:       bsr $26,$__truncsfhf2..ng
; EV4:       stq_u
  %v = fptrunc float %a to half
  store half %v, ptr %p, align 2
  ret void
}

; ScheduleDAGLinearize must not nest libcall call frames around preceding calls.
define void @linearize_libcall_between_calls(ptr %p) {
; EV6-LABEL: linearize_libcall_between_calls:
; EV6:       bsr $26,$ext_foo..ng
; EV6:       bsr $26,$ceil..ng
; EV6:       bsr $26,$ext_bar..ng
; EV4-LABEL: linearize_libcall_between_calls:
; EV4:       bsr $26,$ext_foo..ng
; EV4:       bsr $26,$ceil..ng
; EV4:       bsr $26,$ext_bar..ng
  %x = call double @ext_foo(ptr %p)
  %y = call double @llvm.ceil.f64(double %x)
  call void @ext_bar(ptr %p, double %y)
  ret void
}
