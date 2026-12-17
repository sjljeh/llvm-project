; RUN: llc -mtriple=riscv64-pc-windows-msvc -verify-machineinstrs < %s | FileCheck %s
; RUN: not llc -mtriple=riscv64-pc-windows-msvc -mattr=+zcmp < %s -o /dev/null 2>&1 \
; RUN:   | FileCheck %s --check-prefix=ERR-ZCMP
; RUN: not llc -mtriple=riscv64-pc-windows-msvc -mattr=+zcmt < %s -o /dev/null 2>&1 \
; RUN:   | FileCheck %s --check-prefix=ERR-ZCMP

; Verify RVA22U64 mandatory floor instructions are enabled by default on Windows
; RISC-V64 without explicit -mattr flags, gp/tp are never allocated, and
; Zcmp/Zcmt are strictly rejected.

; ERR-ZCMP: Zcmp and Zcmt extensions are prohibited on Windows

define i64 @test_zba_sh3add(i64 %base, i64 %idx) {
; CHECK-LABEL: test_zba_sh3add:
; CHECK:         sh3add a0, a1, a0
; CHECK-NEXT:    ret
  %shl = shl i64 %idx, 3
  %res = add i64 %base, %shl
  ret i64 %res
}

define i64 @test_zbb_ctz(i64 %x) {
; CHECK-LABEL: test_zbb_ctz:
; CHECK:         ctz a0, a0
; CHECK-NEXT:    ret
  %res = call i64 @llvm.cttz.i64(i64 %x, i1 false)
  ret i64 %res
}

define i64 @test_zbb_cpop(i64 %x) {
; CHECK-LABEL: test_zbb_cpop:
; CHECK:         cpop a0, a0
; CHECK-NEXT:    ret
  %res = call i64 @llvm.ctpop.i64(i64 %x)
  ret i64 %res
}

define i64 @test_zbb_rev8(i64 %x) {
; CHECK-LABEL: test_zbb_rev8:
; CHECK:         rev8 a0, a0
; CHECK-NEXT:    ret
  %res = call i64 @llvm.bswap.i64(i64 %x)
  ret i64 %res
}

define i64 @test_zbs_bext(i64 %x, i64 %bit) {
; CHECK-LABEL: test_zbs_bext:
; CHECK:         bext a0, a0, a1
; CHECK-NEXT:    ret
  %shr = lshr i64 %x, %bit
  %res = and i64 %shr, 1
  ret i64 %res
}

define void @test_zihintpause() {
; CHECK-LABEL: test_zihintpause:
; CHECK:       # %bb.0:
; CHECK-NEXT:    pause
; CHECK-NEXT:    ret
  call void @llvm.riscv.pause()
  ret void
}

; Heavy register pressure must never allocate or clobber gp (x3) or tp (x4).
define i64 @test_gp_tp_reserved(ptr %p) {
; CHECK-LABEL: test_gp_tp_reserved:
; CHECK:       # %bb.0:
; CHECK-NOT:     gp
; CHECK-NOT:     tp
; CHECK:         ret
  %v0 = load volatile i64, ptr %p
  %p1 = getelementptr i64, ptr %p, i64 1
  %v1 = load volatile i64, ptr %p1
  %p2 = getelementptr i64, ptr %p, i64 2
  %v2 = load volatile i64, ptr %p2
  %p3 = getelementptr i64, ptr %p, i64 3
  %v3 = load volatile i64, ptr %p3
  %p4 = getelementptr i64, ptr %p, i64 4
  %v4 = load volatile i64, ptr %p4
  %p5 = getelementptr i64, ptr %p, i64 5
  %v5 = load volatile i64, ptr %p5
  %p6 = getelementptr i64, ptr %p, i64 6
  %v6 = load volatile i64, ptr %p6
  %p7 = getelementptr i64, ptr %p, i64 7
  %v7 = load volatile i64, ptr %p7
  %p8 = getelementptr i64, ptr %p, i64 8
  %v8 = load volatile i64, ptr %p8
  %p9 = getelementptr i64, ptr %p, i64 9
  %v9 = load volatile i64, ptr %p9
  %p10 = getelementptr i64, ptr %p, i64 10
  %v10 = load volatile i64, ptr %p10
  %p11 = getelementptr i64, ptr %p, i64 11
  %v11 = load volatile i64, ptr %p11
  %p12 = getelementptr i64, ptr %p, i64 12
  %v12 = load volatile i64, ptr %p12
  %p13 = getelementptr i64, ptr %p, i64 13
  %v13 = load volatile i64, ptr %p13
  %p14 = getelementptr i64, ptr %p, i64 14
  %v14 = load volatile i64, ptr %p14
  %p15 = getelementptr i64, ptr %p, i64 15
  %v15 = load volatile i64, ptr %p15
  %s0 = add i64 %v0, %v1
  %s1 = add i64 %s0, %v2
  %s2 = add i64 %s1, %v3
  %s3 = add i64 %s2, %v4
  %s4 = add i64 %s3, %v5
  %s5 = add i64 %s4, %v6
  %s6 = add i64 %s5, %v7
  %s7 = add i64 %s6, %v8
  %s8 = add i64 %s7, %v9
  %s9 = add i64 %s8, %v10
  %s10 = add i64 %s9, %v11
  %s11 = add i64 %s10, %v12
  %s12 = add i64 %s11, %v13
  %s13 = add i64 %s12, %v14
  %s14 = add i64 %s13, %v15
  ret i64 %s14
}

declare i64 @llvm.cttz.i64(i64, i1)
declare i64 @llvm.ctpop.i64(i64)
declare i64 @llvm.bswap.i64(i64)
declare void @llvm.riscv.pause()
