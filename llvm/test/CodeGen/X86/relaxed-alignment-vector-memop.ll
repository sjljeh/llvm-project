; RUN: llc -mtriple=x86_64-pc-windows-msvc -mattr=+sse2 < %s | FileCheck %s --check-prefixes=X64-SSE2
; RUN: llc -mtriple=x86_64-pc-windows-msvc -mattr=+avx2 < %s | FileCheck %s --check-prefixes=X64-AVX2
; RUN: llc -mtriple=x86_64-pc-windows-msvc -mattr=+sse2 -O0 < %s | FileCheck %s --check-prefixes=X64-FAST
; RUN: llc -mtriple=i686-pc-windows-msvc -mattr=+sse2 < %s | FileCheck %s --check-prefixes=X86-SSE2

define <4 x float> @strict_load_v4f32(ptr %p) {
; X64-SSE2-LABEL: strict_load_v4f32:
; X64-SSE2:       movaps (%rcx), %xmm0
; X64-AVX2-LABEL: strict_load_v4f32:
; X64-AVX2:       vmovaps (%rcx), %xmm0
; X64-FAST-LABEL: strict_load_v4f32:
; X64-FAST:       movaps (%rcx), %xmm0
; X86-SSE2-LABEL: _strict_load_v4f32:
; X86-SSE2:       movaps (%eax), %xmm0
  %v = load <4 x float>, ptr %p, align 16
  ret <4 x float> %v
}

define <4 x float> @relaxed_load_v4f32(ptr %p) "relaxed-alignment" {
; X64-SSE2-LABEL: relaxed_load_v4f32:
; X64-SSE2:       movups (%rcx), %xmm0
; X64-AVX2-LABEL: relaxed_load_v4f32:
; X64-AVX2:       vmovups (%rcx), %xmm0
; X64-FAST-LABEL: relaxed_load_v4f32:
; X64-FAST:       movups (%rcx), %xmm0
; X86-SSE2-LABEL: _relaxed_load_v4f32:
; X86-SSE2:       movups (%eax), %xmm0
  %v = load <4 x float>, ptr %p, align 16
  ret <4 x float> %v
}

define void @relaxed_store_v4f32(ptr %p, <4 x float> %v) "relaxed-alignment" {
; X64-SSE2-LABEL: relaxed_store_v4f32:
; X64-SSE2:       movups (%rdx), %xmm0
; X64-SSE2:       movups %xmm0, (%rcx)
; X64-AVX2-LABEL: relaxed_store_v4f32:
; X64-AVX2:       vmovups (%rdx), %xmm0
; X64-AVX2:       vmovups %xmm0, (%rcx)
; X64-FAST-LABEL: relaxed_store_v4f32:
; X64-FAST:       movups (%rdx), %xmm0
; X64-FAST:       movups %xmm0, (%rcx)
; X86-SSE2-LABEL: _relaxed_store_v4f32:
; X86-SSE2:       movups %xmm0, (%eax)
  store <4 x float> %v, ptr %p, align 16
  ret void
}

define void @relaxed_copy_v8f32(ptr %dst, ptr %src) "relaxed-alignment" {
; X64-AVX2-LABEL: relaxed_copy_v8f32:
; X64-AVX2:       vmovups (%rdx), %ymm0
; X64-AVX2:       vmovups %ymm0, (%rcx)
  %v = load <8 x float>, ptr %src, align 32
  store <8 x float> %v, ptr %dst, align 32
  ret void
}

; Explicit non-temporal stores keep movntps even under relaxed-alignment.
define void @relaxed_nontemporal_store(ptr %p, <4 x float> %v) "relaxed-alignment" {
; X64-SSE2-LABEL: relaxed_nontemporal_store:
; X64-SSE2:       movntps %xmm0, (%rcx)
; X64-AVX2-LABEL: relaxed_nontemporal_store:
; X64-AVX2:       vmovntps %xmm0, (%rcx)
; X64-FAST-LABEL: relaxed_nontemporal_store:
; X64-FAST:       movntps %xmm0, (%rcx)
  store <4 x float> %v, ptr %p, align 16, !nontemporal !0
  ret void
}

!0 = !{i32 1}
