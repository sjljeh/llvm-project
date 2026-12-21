; RUN: opt -mtriple=ia64-unknown-linux-gnu -mcpu=tukwila -O3 -S < %s \
; RUN:   | llc -mtriple=ia64-unknown-linux-gnu -mcpu=tukwila -O3 -verify-machineinstrs -o %t.elf.s
; RUN: FileCheck %s --check-prefixes=CHECK,ELF < %t.elf.s
; RUN: llvm-ias -N so -F ELF64 -X explicit %t.elf.s -o %t.elf.ias.o
; RUN: llvm-mc -triple=ia64-unknown-linux-gnu -mcpu=tukwila -filetype=obj %t.elf.s -o %t.elf.mc.o

; RUN: opt -mtriple=ia64-unknown-linux-gnu -mcpu=tukwila -O3 -S < %s \
; RUN:   | llc -mtriple=ia64-unknown-linux-gnu -mcpu=tukwila -O3 -enable-new-pm -verify-machineinstrs \
; RUN:   | FileCheck %s --check-prefixes=CHECK,ELF

; RUN: opt -mtriple=ia64-pc-windows-msvc -mcpu=tukwila -O3 -S < %s \
; RUN:   | llc -mtriple=ia64-pc-windows-msvc -mcpu=tukwila -O3 -verify-machineinstrs -o %t.win.s
; RUN: FileCheck %s --check-prefixes=CHECK,WIN < %t.win.s
; RUN: llvm-ias -N so -F COFF32_PLUS -X explicit %t.win.s -o %t.win.obj

; RUN: opt -mtriple=ia64-pc-windows-msvc -mcpu=tukwila -O3 -S < %s \
; RUN:   | llc -mtriple=ia64-pc-windows-msvc -mcpu=tukwila -O3 -enable-new-pm -verify-machineinstrs \
; RUN:   | FileCheck %s --check-prefixes=CHECK,WIN

; Verify IA-64 64-bit packed integer SIMD (v8i8/v4i16/v2i32 in GR), TTI
; auto-vectorization cost model, IA64SIMDOpt (zero-shuffle pmpy2.r/l reduction
; splitting + stride-8 loop alignment versioning), IA64OptExt PHI-cycle sxt4
; elimination, and br.ctop SWP under both Legacy PM and NPM on ELF64 & WinCOFF.

; 1. Native packed integer SIMD arithmetic & ABI in GR (no stack spills).
define <8 x i8> @vec_padd1(<8 x i8> %a, <8 x i8> %b) {
; ELF-LABEL: .proc vec_padd1
; WIN-LABEL: .proc .vec_padd1
; CHECK:     padd1 r8 = {{(r32, r33|r33, r32)}}
; CHECK:     br.ret.sptk.many b0
  %r = add <8 x i8> %a, %b
  ret <8 x i8> %r
}

define <8 x i8> @vec_padd1_sss(<8 x i8> %a, <8 x i8> %b) {
; ELF-LABEL: .proc vec_padd1_sss
; WIN-LABEL: .proc .vec_padd1_sss
; CHECK:     padd1.sss r8 = {{(r32, r33|r33, r32)}}
; CHECK:     br.ret.sptk.many b0
  %r = call <8 x i8> @llvm.sadd.sat.v8i8(<8 x i8> %a, <8 x i8> %b)
  ret <8 x i8> %r
}

define <8 x i8> @vec_pmin1_u(<8 x i8> %a, <8 x i8> %b) {
; ELF-LABEL: .proc vec_pmin1_u
; WIN-LABEL: .proc .vec_pmin1_u
; CHECK:     pmin1.u r8 = {{(r32, r33|r33, r32)}}
; CHECK:     br.ret.sptk.many b0
  %r = call <8 x i8> @llvm.umin.v8i8(<8 x i8> %a, <8 x i8> %b)
  ret <8 x i8> %r
}

define <4 x i16> @vec_pmul2(<4 x i16> %a, <4 x i16> %b) {
; ELF-LABEL: .proc vec_pmul2
; WIN-LABEL: .proc .vec_pmul2
; CHECK:     pmpyshr2.u r8 = {{(r32, r33|r33, r32)}}, 0
; CHECK:     br.ret.sptk.many b0
  %r = mul <4 x i16> %a, %b
  ret <4 x i16> %r
}

define <4 x i16> @vec_mux2_rev(<4 x i16> %a) {
; ELF-LABEL: .proc vec_mux2_rev
; WIN-LABEL: .proc .vec_mux2_rev
; CHECK:     mux2 r8 = r32, 27
; CHECK:     br.ret.sptk.many b0
  %r = shufflevector <4 x i16> %a, <4 x i16> poison, <4 x i32> <i32 3, i32 2, i32 1, i32 0>
  ret <4 x i16> %r
}

define <2 x i32> @vec_padd4_shift(<2 x i32> %a, <2 x i32> %b) {
; ELF-LABEL: .proc vec_padd4_shift
; WIN-LABEL: .proc .vec_padd4_shift
; CHECK:     pshl4 {{r[0-9]+}} = r32, 3
; CHECK:     padd4 r8 = {{r[0-9]+}}, {{r[0-9]+}}
; CHECK:     br.ret.sptk.many b0
  %s = shl <2 x i32> %a, <i32 3, i32 3>
  %r = add <2 x i32> %s, %b
  ret <2 x i32> %r
}

define <8 x i8> @vec_unaligned_load(ptr %p) {
; ELF-LABEL: .proc vec_unaligned_load
; WIN-LABEL: .proc .vec_unaligned_load
; CHECK:     ld8
; CHECK:     ld8
; CHECK:     shr.u
; CHECK:     shl
; CHECK:     or r8 =
; CHECK:     br.ret.sptk.many b0
  %v = load <8 x i8>, ptr %p, align 1
  ret <8 x i8> %v
}

; 2. Statically aligned u8 * i8 -> i32 dot product (GEMM inner loop):
;    Auto-vectorizes to VF=8, splits via IA64SIMDOpt into 4x <2 x i32> PHIs,
;    and software-pipelines to br.ctop with ld8 x2, pcmp1.gt, unpack1.l/h x4,
;    pmpy2.r/l x4, padd4 x4 — zero xma.l, zero sxt4, zero runtime check!
define i32 @dot_u8_i8_aligned(ptr noalias readonly align 8 %A,
                              ptr noalias readonly align 8 %B,
                              i32 %init) {
; ELF-LABEL: .proc dot_u8_i8_aligned
; WIN-LABEL: .proc .dot_u8_i8_aligned
; CHECK-NOT: xma.l
; CHECK-NOT: sxt4
; CHECK:     mov.i ar.lc = 127
; CHECK-DAG: (p16) ld8 {{r[0-9]+}} = [{{r[0-9]+}}], 8
; CHECK-DAG: (p16) pcmp1.gt {{r[0-9]+}} = r0,
; CHECK-DAG: unpack1.l {{r[0-9]+}} = r0,
; CHECK-DAG: unpack1.h {{r[0-9]+}} = r0,
; CHECK-DAG: unpack1.l {{r[0-9]+}} = r{{[1-9][0-9]*}},
; CHECK-DAG: unpack1.h {{r[0-9]+}} = r{{[1-9][0-9]*}},
; CHECK-DAG: pmpy2.r
; CHECK-DAG: pmpy2.l
; CHECK-DAG: padd4
; CHECK:     br.ctop.dptk
; CHECK:     clrrrb
; CHECK:     extr.u
; CHECK:     add r8 =
; CHECK:     br.ret.sptk.many b0
entry:
  br label %loop

loop:
  %k = phi i64 [ 0, %entry ], [ %k.next, %loop ]
  %acc = phi i32 [ %init, %entry ], [ %acc.next, %loop ]
  %pA = getelementptr inbounds nuw i8, ptr %A, i64 %k
  %pB = getelementptr inbounds nuw i8, ptr %B, i64 %k
  %a = load i8, ptr %pA, align 1
  %b = load i8, ptr %pB, align 1
  %za = zext i8 %a to i32
  %sb = sext i8 %b to i32
  %prod = mul nsw i32 %za, %sb
  %acc.next = add nsw i32 %acc, %prod
  %k.next = add nuw nsw i64 %k, 1
  %done = icmp eq i64 %k.next, 1024
  br i1 %done, label %exit, label %loop

exit:
  ret i32 %acc.next
}

; 3. Unaligned-param u8 * i8 -> i32 dot product (matches noinline template GEMM):
;    Versions on ((ptrtoint(A) | ptrtoint(B)) & 7) == 0 so aligned callers run
;    pure ld8 [p], 8 + pcmp1.gt + unpack1 + pmpy2 + padd4 + br.ctop while
;    unaligned callers safely run the aligned-pair ld8 fallback loop.
define i32 @dot_u8_i8_versioned(ptr noalias readonly align 1 %A,
                                ptr noalias readonly align 1 %B,
                                i32 %init) {
; ELF-LABEL: .proc dot_u8_i8_versioned
; WIN-LABEL: .proc .dot_u8_i8_versioned
; CHECK-NOT: xma.l
; CHECK:     or [[OR:r[0-9]+]] =
; CHECK:     and [[MSK:r[0-9]+]] = 7, [[OR]]
; CHECK:     cmp4.eq.unc
; CHECK:     br.cond
; CHECK-DAG: (p16) ld8 {{r[0-9]+}} = [{{r[0-9]+}}], 8
; CHECK-DAG: (p16) pcmp1.gt
; CHECK-DAG: pmpy2.r
; CHECK-DAG: pmpy2.l
; CHECK-DAG: padd4
; CHECK:     br.ctop.dptk
; CHECK:     br.ret.sptk.many b0
entry:
  br label %loop

loop:
  %k = phi i64 [ 0, %entry ], [ %k.next, %loop ]
  %acc = phi i32 [ %init, %entry ], [ %acc.next, %loop ]
  %pA = getelementptr inbounds nuw i8, ptr %A, i64 %k
  %pB = getelementptr inbounds nuw i8, ptr %B, i64 %k
  %a = load i8, ptr %pA, align 1
  %b = load i8, ptr %pB, align 1
  %za = zext i8 %a to i32
  %sb = sext i8 %b to i32
  %prod = mul nsw i32 %za, %sb
  %acc.next = add nsw i32 %acc, %prod
  %k.next = add nuw nsw i64 %k, 1
  %done = icmp eq i64 %k.next, 1024
  br i1 %done, label %exit, label %loop

exit:
  ret i32 %acc.next
}

; 4. Signed i16 * i16 -> i32 dot product: VF=4 -> ld8 + pmpy2.r/l + padd4.
define i32 @dot_i16_aligned(ptr noalias readonly align 8 %A,
                            ptr noalias readonly align 8 %B) {
; ELF-LABEL: .proc dot_i16_aligned
; WIN-LABEL: .proc .dot_i16_aligned
; CHECK-NOT: xma.l
; CHECK-DAG: ld8 {{r[0-9]+}} = [{{r[0-9]+}}], 8
; CHECK-DAG: pmpy2.r
; CHECK-DAG: pmpy2.l
; CHECK-DAG: padd4
; CHECK:     br.ctop.dptk
; CHECK:     br.ret.sptk.many b0
entry:
  br label %loop

loop:
  %k = phi i64 [ 0, %entry ], [ %k.next, %loop ]
  %acc = phi i32 [ 0, %entry ], [ %acc.next, %loop ]
  %pA = getelementptr inbounds nuw i16, ptr %A, i64 %k
  %pB = getelementptr inbounds nuw i16, ptr %B, i64 %k
  %a = load i16, ptr %pA, align 2
  %b = load i16, ptr %pB, align 2
  %sa = sext i16 %a to i32
  %sb = sext i16 %b to i32
  %prod = mul nsw i32 %sa, %sb
  %acc.next = add nsw i32 %acc, %prod
  %k.next = add nuw nsw i64 %k, 1
  %done = icmp eq i64 %k.next, 512
  br i1 %done, label %exit, label %loop

exit:
  ret i32 %acc.next
}

; 5. IA64OptExt PHI-cycle test: scalar 32-bit recurrence loop whose only exit
;    use is an i32 store must have ZERO sxt4 inside the loop!
define void @opt_ext_phi_cycle(ptr noalias readonly %A, ptr noalias %out, i64 %n) {
; ELF-LABEL: .proc opt_ext_phi_cycle
; WIN-LABEL: .proc .opt_ext_phi_cycle
; CHECK-NOT: sxt4
; CHECK:     st4 [{{r[0-9]+}}] =
; CHECK:     br.ret.sptk.many b0
entry:
  %cmp0 = icmp sgt i64 %n, 0
  br i1 %cmp0, label %loop, label %exit

loop:
  %i = phi i64 [ 0, %entry ], [ %i.next, %loop ]
  %acc = phi i32 [ 0, %entry ], [ %acc.next, %loop ]
  %p = getelementptr inbounds i32, ptr %A, i64 %i
  %v = load volatile i32, ptr %p, align 4
  %acc.next = add i32 %acc, %v
  %i.next = add nuw nsw i64 %i, 1
  %done = icmp eq i64 %i.next, %n
  br i1 %done, label %store, label %loop

store:
  store i32 %acc.next, ptr %out, align 4
  br label %exit

exit:
  ret void
}

; 6. Negative test: FP double dot product stays scalar (fma.d, no packed int ops).
define double @dot_f64_stays_scalar(ptr noalias readonly align 8 %A,
                                    ptr noalias readonly align 8 %B) {
; ELF-LABEL: .proc dot_f64_stays_scalar
; WIN-LABEL: .proc .dot_f64_stays_scalar
; CHECK-NOT: padd
; CHECK-NOT: pmpy2
; CHECK:     fma.d
; CHECK:     br.ret.sptk.many b0
entry:
  br label %loop

loop:
  %k = phi i64 [ 0, %entry ], [ %k.next, %loop ]
  %acc = phi double [ 0.0, %entry ], [ %acc.next, %loop ]
  %pA = getelementptr inbounds nuw double, ptr %A, i64 %k
  %pB = getelementptr inbounds nuw double, ptr %B, i64 %k
  %a = load double, ptr %pA, align 8
  %b = load double, ptr %pB, align 8
  %prod = fmul fast double %a, %b
  %acc.next = fadd fast double %acc, %prod
  %k.next = add nuw nsw i64 %k, 1
  %done = icmp eq i64 %k.next, 256
  br i1 %done, label %exit, label %loop

exit:
  ret double %acc.next
}

declare <8 x i8> @llvm.sadd.sat.v8i8(<8 x i8>, <8 x i8>)
declare <8 x i8> @llvm.umin.v8i8(<8 x i8>, <8 x i8>)
