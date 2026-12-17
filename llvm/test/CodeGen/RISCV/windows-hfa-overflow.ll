; RUN: llc -mtriple=riscv64-pc-windows-msvc -verify-machineinstrs < %s | FileCheck %s

; Verify Windows RISC-V64 HFA consecutive register allocation and overflow:
; when insufficient consecutive fa* registers remain, all remaining fa* are
; marked consumed (no backfill) and the entire HFA is passed in a contiguous
; 8-byte-aligned stack block without consuming GPRs.

; 1. Vec3f ([3 x float]) after 6 floats: fa6..fa7 consumed, Vec3f on [sp+0..8],
;    trailing float in a0 (NOT fa6).
define dso_local float @hfa_ovf_vec3f(float %f0, float %f1, float %f2, float %f3, float %f4, float %f5, [3 x float] %v, float %after) {
; CHECK-LABEL: hfa_ovf_vec3f:
; CHECK-DAG:   flw {{fa[0-9]+}}, 0(sp)
; CHECK-DAG:   flw {{fa[0-9]+}}, 4(sp)
; CHECK-DAG:   flw {{fa[0-9]+}}, 8(sp)
; CHECK-DAG:   fmv.w.x {{fa[0-9]+}}, a0
; CHECK-NOT:   fa6
; CHECK-NOT:   fa7
; CHECK:       ret
entry:
  %s0 = fadd float %f0, %f1
  %s1 = fadd float %s0, %f2
  %s2 = fadd float %s1, %f3
  %s3 = fadd float %s2, %f4
  %s4 = fadd float %s3, %f5
  %v0 = extractvalue [3 x float] %v, 0
  %v1 = extractvalue [3 x float] %v, 1
  %v2 = extractvalue [3 x float] %v, 2
  %s5 = fadd float %s4, %v0
  %s6 = fadd float %s5, %v1
  %s7 = fadd float %s6, %v2
  %res = fadd float %s7, %after
  ret float %res
}

; 2. Vec4d ([4 x double]) after 5 doubles: fa5..fa7 consumed, Vec4d wholly on
;    [sp+0..24], trailing double in a0 (NOT fa5).
define dso_local double @hfa_ovf_vec4d(double %d0, double %d1, double %d2, double %d3, double %d4, [4 x double] %v, double %after) {
; CHECK-LABEL: hfa_ovf_vec4d:
; CHECK-DAG:   fld {{f[a-z0-9]+}}, 0(sp)
; CHECK-DAG:   fld {{f[a-z0-9]+}}, 8(sp)
; CHECK-DAG:   fld {{f[a-z0-9]+}}, 16(sp)
; CHECK-DAG:   fld {{f[a-z0-9]+}}, 24(sp)
; CHECK-DAG:   fmv.d.x {{f[a-z0-9]+}}, a0
; CHECK:       ret
entry:
  %s0 = fadd double %d0, %d1
  %s1 = fadd double %s0, %d2
  %s2 = fadd double %s1, %d3
  %s3 = fadd double %s2, %d4
  %v0 = extractvalue [4 x double] %v, 0
  %v1 = extractvalue [4 x double] %v, 1
  %v2 = extractvalue [4 x double] %v, 2
  %v3 = extractvalue [4 x double] %v, 3
  %s4 = fadd double %s3, %v0
  %s5 = fadd double %s4, %v1
  %s6 = fadd double %s5, %v2
  %s7 = fadd double %s6, %v3
  %res = fadd double %s7, %after
  ret double %res
}

; 3. Vec4f ([4 x float]) after 7 ints (a0..a6) + 6 floats (fa0..fa5):
;    Vec4f must NOT split across a7+stack; it goes wholly on [sp+0..12] and
;    trailing float goes in a7.
define dso_local float @hfa_ovf_with_7_gprs(i32 %i0, i32 %i1, i32 %i2, i32 %i3, i32 %i4, i32 %i5, i32 %i6, float %f0, float %f1, float %f2, float %f3, float %f4, float %f5, [4 x float] %v, float %after) {
; CHECK-LABEL: hfa_ovf_with_7_gprs:
; CHECK-DAG:   flw {{fa[0-9]+}}, 0(sp)
; CHECK-DAG:   flw {{fa[0-9]+}}, 4(sp)
; CHECK-DAG:   flw {{fa[0-9]+}}, 8(sp)
; CHECK-DAG:   flw {{fa[0-9]+}}, 12(sp)
; CHECK-DAG:   fmv.w.x {{fa[0-9]+}}, a7
; CHECK:       ret
entry:
  %sumi = add i32 %i0, %i6
  %fi = sitofp i32 %sumi to float
  %s0 = fadd float %fi, %f0
  %s1 = fadd float %s0, %f5
  %v0 = extractvalue [4 x float] %v, 0
  %v1 = extractvalue [4 x float] %v, 1
  %v2 = extractvalue [4 x float] %v, 2
  %v3 = extractvalue [4 x float] %v, 3
  %s2 = fadd float %s1, %v0
  %s3 = fadd float %s2, %v1
  %s4 = fadd float %s3, %v2
  %s5 = fadd float %s4, %v3
  %res = fadd float %s5, %after
  ret float %res
}

; 4. Caller side of hfa_ovf_vec3f stores HFA contiguously at [sp+0..8] and
;    passes trailing float in a0.
define dso_local float @call_hfa_ovf_vec3f(float %a, [3 x float] %v, float %after) {
; CHECK-LABEL: call_hfa_ovf_vec3f:
; CHECK-DAG:   fsw {{f[a-z0-9]+}}, 0(sp)
; CHECK-DAG:   fsw {{f[a-z0-9]+}}, 4(sp)
; CHECK-DAG:   fsw {{f[a-z0-9]+}}, 8(sp)
; CHECK-DAG:   fmv.x.w a0,
; CHECK:       call hfa_ovf_vec3f
entry:
  %r = call float @hfa_ovf_vec3f(float %a, float %a, float %a, float %a, float %a, float %a, [3 x float] %v, float %after)
  ret float %r
}
