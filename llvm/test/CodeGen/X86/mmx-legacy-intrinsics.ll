; RUN: llc -mtriple=x86_64-unknown-unknown -mattr=+mmx,+sse < %s | FileCheck %s

; Verify X86 backend lowering of the legacy MMX/SSE intrinsics that carry
; ClangBuiltin mappings for GCC builtin compatibility.

declare <1 x i64> @llvm.x86.sse.cvtps2pi(<4 x float>)
declare <1 x i64> @llvm.x86.sse.cvttps2pi(<4 x float>)
declare <4 x float> @llvm.x86.sse.cvtpi2ps(<4 x float>, <1 x i64>)
declare <1 x i64> @llvm.x86.mmx.pmaxu.b(<1 x i64>, <1 x i64>)
declare <1 x i64> @llvm.x86.mmx.pmaxs.w(<1 x i64>, <1 x i64>)
declare <1 x i64> @llvm.x86.mmx.pminu.b(<1 x i64>, <1 x i64>)
declare <1 x i64> @llvm.x86.mmx.pmins.w(<1 x i64>, <1 x i64>)
declare void @llvm.x86.mmx.movnt.dq(ptr, <1 x i64>)

; CHECK-LABEL: test_cvtps2pi:
; CHECK:       cvtps2pi
define <1 x i64> @test_cvtps2pi(<4 x float> %a) {
  %r = call <1 x i64> @llvm.x86.sse.cvtps2pi(<4 x float> %a)
  ret <1 x i64> %r
}

; CHECK-LABEL: test_cvttps2pi:
; CHECK:       cvttps2pi
define <1 x i64> @test_cvttps2pi(<4 x float> %a) {
  %r = call <1 x i64> @llvm.x86.sse.cvttps2pi(<4 x float> %a)
  ret <1 x i64> %r
}

; CHECK-LABEL: test_cvtpi2ps:
; CHECK:       cvtpi2ps
define <4 x float> @test_cvtpi2ps(<4 x float> %a, <1 x i64> %b) {
  %r = call <4 x float> @llvm.x86.sse.cvtpi2ps(<4 x float> %a, <1 x i64> %b)
  ret <4 x float> %r
}

; CHECK-LABEL: test_pmaxub:
; CHECK:       pmaxub
define <1 x i64> @test_pmaxub(<1 x i64> %a, <1 x i64> %b) {
  %r = call <1 x i64> @llvm.x86.mmx.pmaxu.b(<1 x i64> %a, <1 x i64> %b)
  ret <1 x i64> %r
}

; CHECK-LABEL: test_pmaxsw:
; CHECK:       pmaxsw
define <1 x i64> @test_pmaxsw(<1 x i64> %a, <1 x i64> %b) {
  %r = call <1 x i64> @llvm.x86.mmx.pmaxs.w(<1 x i64> %a, <1 x i64> %b)
  ret <1 x i64> %r
}

; CHECK-LABEL: test_pminub:
; CHECK:       pminub
define <1 x i64> @test_pminub(<1 x i64> %a, <1 x i64> %b) {
  %r = call <1 x i64> @llvm.x86.mmx.pminu.b(<1 x i64> %a, <1 x i64> %b)
  ret <1 x i64> %r
}

; CHECK-LABEL: test_pminsw:
; CHECK:       pminsw
define <1 x i64> @test_pminsw(<1 x i64> %a, <1 x i64> %b) {
  %r = call <1 x i64> @llvm.x86.mmx.pmins.w(<1 x i64> %a, <1 x i64> %b)
  ret <1 x i64> %r
}

; CHECK-LABEL: test_movntq:
; CHECK:       movntq
define void @test_movntq(ptr %p, <1 x i64> %a) {
  call void @llvm.x86.mmx.movnt.dq(ptr %p, <1 x i64> %a)
  ret void
}
