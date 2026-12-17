; RUN: llc -mtriple=ia64-pc-windows-msvc -mcpu=itanium2 -O2 -verify-machineinstrs %s -o %t.win.s
; RUN: FileCheck %s --check-prefixes=CHECK,WIN < %t.win.s
; RUN: llvm-ias -N so -F COFF32_PLUS -X explicit %t.win.s -o %t.win.obj
; RUN: llc -mtriple=ia64-unknown-linux-gnu -mcpu=itanium2 -O2 -verify-machineinstrs %s -o %t.elf.s
; RUN: FileCheck %s --check-prefixes=CHECK,ELF < %t.elf.s
; RUN: llvm-ias -N so -F ELF64 -X explicit %t.elf.s -o %t.elf.obj
; RUN: llc -mtriple=ia64-pc-windows-msvc -mcpu=itanium2 -O0 -verify-machineinstrs %s -o %t.o0.s
; RUN: llvm-ias -N so -F COFF32_PLUS -X explicit %t.o0.s -o %t.o0.obj
; RUN: llc -mtriple=ia64-unknown-linux-gnu -mcpu=itanium2 -mattr=+reserve-f32-f127 -O2 -verify-machineinstrs %s -o %t.nohi.s
; RUN: FileCheck %s --check-prefix=NOHI < %t.nohi.s
; RUN: llvm-ias -N so -F ELF64 -X explicit %t.nohi.s -o %t.nohi.obj

declare i64 @llvm.ia64.mulh(i64, i64)
declare i64 @llvm.ia64.umulh(i64, i64)
declare void @ext_call()
declare i64 @ext_ret_i64()

; Under +reserve-f32-f127 (kernel mode), integer multiply loops must never
; allocate rotating high FP registers f32..f127.
; NOHI-LABEL: .proc licm_hoist_const_mul
; NOHI-NOT:   f{{3[2-9]|[4-9][0-9]|1[0-2][0-9]}}
; NOHI:       br.ret.sptk.many b0

; 1. Loop-invariant setf.sig hoisting by MachineLICM (and MachinePipeliner SMS
;    with br.ctop rotating registers unlocked by native pre-RA setf/xma/getf!):
;    Constant multiplier 2654435761 is converted to FR once before the loop;
;    the inner loop body executes only ONE setf.sig (for the loaded element).
define i64 @licm_hoist_const_mul(ptr nocapture readonly %p, i64 %n) nounwind {
; WIN-LABEL: .proc .licm_hoist_const_mul
; ELF-LABEL: .proc licm_hoist_const_mul
; CHECK:     movl r{{[0-9]+}} = 2654435761
; CHECK:     setf.sig [[FCONST:f[0-9]+]] = r{{[0-9]+}}
; CHECK:     // =>This Inner Loop Header: Depth=1
; CHECK-DAG: (p{{[0-9]+}}) xma.l f{{[0-9]+}} = {{.*}}[[FCONST]], f0
; CHECK-DAG: (p{{[0-9]+}}) getf.sig r{{[0-9]+}} = f{{[0-9]+}}
; CHECK-DAG: (p{{[0-9]+}}) setf.sig f{{[0-9]+}} = r{{[0-9]+}}
; CHECK:     br.ctop.dptk.few
; CHECK:     br.ret.sptk.many b0
entry:
  %cmp0 = icmp sgt i64 %n, 0
  br i1 %cmp0, label %loop, label %exit

loop:
  %i = phi i64 [ 0, %entry ], [ %i.next, %loop ]
  %acc = phi i64 [ 0, %entry ], [ %acc.next, %loop ]
  %gep = getelementptr inbounds i64, ptr %p, i64 %i
  %v = load i64, ptr %gep, align 8
  %m = mul i64 %v, 2654435761
  %s = lshr i64 %m, 12
  %acc.next = xor i64 %acc, %s
  %i.next = add nuw nsw i64 %i, 1
  %cond = icmp slt i64 %i.next, %n
  br i1 %cond, label %loop, label %exit

exit:
  %res = phi i64 [ 0, %entry ], [ %acc.next, %loop ]
  ret i64 %res
}

; 2. Same-operand CSE: x * x emits only ONE setf.sig reused for both xmpy.l args.
define i64 @square_single_setf(i64 %x) nounwind {
; WIN-LABEL: .proc .square_single_setf
; ELF-LABEL: .proc square_single_setf
; CHECK:     setf.sig [[FX:f[0-9]+]] = r32
; CHECK-NOT: setf.sig
; CHECK:     xmpy.l [[FP:f[0-9]+]] = [[FX]], [[FX]]
; CHECK:     getf.sig r8 = [[FP]]
; CHECK:     br.ret.sptk.many b0
entry:
  %sq = mul i64 %x, %x
  ret i64 %sq
}

; 3. Fused xma.l multiply-add for live-in non-PHI register addend: a * b + c.
define i64 @fused_xma_livein(i64 %a, i64 %b, i64 %c) nounwind {
; WIN-LABEL: .proc .fused_xma_livein
; ELF-LABEL: .proc fused_xma_livein
; CHECK-DAG: setf.sig [[FA:f[0-9]+]] = r32
; CHECK-DAG: setf.sig [[FB:f[0-9]+]] = r33
; CHECK-DAG: setf.sig [[FC:f[0-9]+]] = r34
; CHECK:     xma.l [[FRES:f[0-9]+]] =
; CHECK:     getf.sig r8 = [[FRES]]
; CHECK-NOT: add r8 =
; CHECK:     br.ret.sptk.many b0
entry:
  %m = mul i64 %a, %b
  %s = add i64 %m, %c
  ret i64 %s
}

; 4. Reused-operand multiply-add: a * b + a emits only TWO setf.sig ops + xma.l.
define i64 @fused_xma_reused_operand(i64 %a, i64 %b) nounwind {
; WIN-LABEL: .proc .fused_xma_reused_operand
; ELF-LABEL: .proc fused_xma_reused_operand
; CHECK-DAG: setf.sig [[FA:f[0-9]+]] = r32
; CHECK-DAG: setf.sig [[FB:f[0-9]+]] = r33
; CHECK-NOT: setf.sig
; CHECK:     xma.l [[FRES:f[0-9]+]] =
; CHECK:     getf.sig r8 = [[FRES]]
; CHECK:     br.ret.sptk.many b0
entry:
  %m = mul i64 %a, %b
  %s = add i64 %m, %a
  ret i64 %s
}

; 5. Constant addend a * b + 7 stays unfused (adds after getf.sig, no extra setf.sig).
define i64 @unfused_mul_const_addend(i64 %a, i64 %b) nounwind {
; WIN-LABEL: .proc .unfused_mul_const_addend
; ELF-LABEL: .proc unfused_mul_const_addend
; CHECK:     setf.sig
; CHECK:     setf.sig
; CHECK-NOT: setf.sig
; CHECK:     xmpy.l
; CHECK:     getf.sig [[RP:r[0-9]+]] =
; CHECK:     adds r8 = 7, [[RP]]
; CHECK:     br.ret.sptk.many b0
entry:
  %m = mul i64 %a, %b
  %s = add i64 %m, 7
  ret i64 %s
}

; 6. UnitA shladd preservation: a * b + (c << 2) keeps xmpy.l + shladd (2 setf.sig).
define i64 @preserve_shladd_after_mul(i64 %a, i64 %b, i64 %c) nounwind {
; WIN-LABEL: .proc .preserve_shladd_after_mul
; ELF-LABEL: .proc preserve_shladd_after_mul
; CHECK:     setf.sig
; CHECK:     setf.sig
; CHECK-NOT: setf.sig
; CHECK:     xmpy.l
; CHECK:     getf.sig [[RP:r[0-9]+]] =
; CHECK:     shladd r8 = r34, 2, [[RP]]
; CHECK:     br.ret.sptk.many b0
entry:
  %m = mul i64 %a, %b
  %sh = shl i64 %c, 2
  %s = add i64 %m, %sh
  ret i64 %s
}

; 7. Loop-carried PHI accumulator stays in GR (1-cycle add recurrence, NOT
;    15-cycle xma.l with non-zero f2), unlocking br.ctop software pipelining!
define i64 @phi_acc_stays_in_gr(ptr nocapture readonly %a, ptr nocapture readonly %b, i64 %n) nounwind {
; WIN-LABEL: .proc .phi_acc_stays_in_gr
; ELF-LABEL: .proc phi_acc_stays_in_gr
; CHECK:     // =>This Inner Loop Header: Depth=1
; CHECK:     xma.l f{{[0-9]+}} = f{{[0-9]+}}, f{{[0-9]+}}, f0
; CHECK:     getf.sig
; CHECK:     add r{{[0-9]+}} =
; CHECK:     br.ctop.dptk.few
; CHECK:     br.ret.sptk.many b0
entry:
  %cmp0 = icmp sgt i64 %n, 0
  br i1 %cmp0, label %loop, label %exit

loop:
  %i = phi i64 [ 0, %entry ], [ %i.next, %loop ]
  %acc = phi i64 [ 0, %entry ], [ %acc.next, %loop ]
  %pa = getelementptr inbounds i64, ptr %a, i64 %i
  %pb = getelementptr inbounds i64, ptr %b, i64 %i
  %va = load i64, ptr %pa, align 8
  %vb = load i64, ptr %pb, align 8
  %prod = mul i64 %va, %vb
  %acc.next = add i64 %acc, %prod
  %i.next = add nuw nsw i64 %i, 1
  %cond = icmp slt i64 %i.next, %n
  br i1 %cond, label %loop, label %exit

exit:
  %res = phi i64 [ 0, %entry ], [ %acc.next, %loop ]
  ret i64 %res
}

; 8. In-FR chained multiply: (a * b) * c eliminates intermediate getf.sig + setf.sig.
define i64 @chained_mul_in_fr(i64 %a, i64 %b, i64 %c) nounwind {
; WIN-LABEL: .proc .chained_mul_in_fr
; ELF-LABEL: .proc chained_mul_in_fr
; CHECK:     setf.sig
; CHECK:     setf.sig
; CHECK:     setf.sig
; CHECK-NOT: setf.sig
; CHECK:     xmpy.l [[F1:f[0-9]+]] =
; CHECK-NOT: getf.sig
; CHECK:     xmpy.l [[F2:f[0-9]+]] =
; CHECK:     getf.sig r8 = [[F2]]
; CHECK-NOT: getf.sig
; CHECK:     br.ret.sptk.many b0
entry:
  %m1 = mul i64 %a, %b
  %m2 = mul i64 %m1, %c
  ret i64 %m2
}

; 9. Chained (a * b + c) * d stays in FR (xma.l -> xmpy.l -> single getf.sig).
define i64 @chained_muladd_mul_in_fr(i64 %a, i64 %b, i64 %c, i64 %d) nounwind {
; WIN-LABEL: .proc .chained_muladd_mul_in_fr
; ELF-LABEL: .proc chained_muladd_mul_in_fr
; CHECK:     xma.l [[F1:f[0-9]+]] =
; CHECK-NOT: getf.sig
; CHECK:     xmpy.l [[F2:f[0-9]+]] =
; CHECK:     getf.sig r8 = [[F2]]
; CHECK-NOT: getf.sig
; CHECK:     br.ret.sptk.many b0
entry:
  %m1 = mul i64 %a, %b
  %s1 = add i64 %m1, %c
  %m2 = mul i64 %s1, %d
  ret i64 %m2
}

; 10. Signed and unsigned high multiply intrinsics share setf.sig for common inputs.
define i64 @mulh_and_umulh_share_setf(i64 %a, i64 %b) nounwind {
; WIN-LABEL: .proc .mulh_and_umulh_share_setf
; ELF-LABEL: .proc mulh_and_umulh_share_setf
; CHECK-DAG: setf.sig [[FA:f[0-9]+]] = r32
; CHECK-DAG: setf.sig [[FB:f[0-9]+]] = r33
; CHECK-NOT: setf.sig
; CHECK-DAG: xmpy.h {{f[0-9]+}} =
; CHECK-DAG: xmpy.hu {{f[0-9]+}} =
; CHECK:     br.ret.sptk.many b0
entry:
  %hi_s = call i64 @llvm.ia64.mulh(i64 %a, i64 %b)
  %hi_u = call i64 @llvm.ia64.umulh(i64 %a, i64 %b)
  %r = xor i64 %hi_s, %hi_u
  ret i64 %r
}

; 11. Minimum-op shladd constant multiply synthesis (largest factor first):
;     45 = 9 * 5 (2 shladd ops), 81 = 9 * 9 (2 ops), 153 = 17 * 9 (2 ops).
define i64 @const_mul_45(i64 %x) nounwind {
; WIN-LABEL: .proc .const_mul_45
; ELF-LABEL: .proc const_mul_45
; CHECK-NOT: setf.sig
; CHECK-NOT: xmpy.l
; CHECK:     shladd [[T:r[0-9]+]] = r32, 2, r32
; CHECK:     shladd r8 = [[T]], 3, [[T]]
; CHECK:     br.ret.sptk.many b0
entry:
  %r = mul i64 %x, 45
  ret i64 %r
}

define i64 @const_mul_153(i64 %x) nounwind {
; WIN-LABEL: .proc .const_mul_153
; ELF-LABEL: .proc const_mul_153
; CHECK-NOT: setf.sig
; CHECK-NOT: xmpy.l
; CHECK:     shladd [[T:r[0-9]+]] = r32, 3, r32
; CHECK:     shladd r8 = [[T]], 4, [[T]]
; CHECK:     br.ret.sptk.many b0
entry:
  %r = mul i64 %x, 153
  ret i64 %r
}

; 12. 2-cycle parallel 2^k - F constant multiply (59 = 64 - 5, 118 = 2*(64 - 5)).
define i64 @const_mul_118(i64 %x) nounwind {
; WIN-LABEL: .proc .const_mul_118
; ELF-LABEL: .proc const_mul_118
; CHECK-NOT: setf.sig
; CHECK-NOT: xmpy.l
; CHECK-DAG: dep.z {{r[0-9]+}} = r32, 6, 58
; CHECK-DAG: shladd {{r[0-9]+}} = r32, 2, r32
; CHECK:     sub
; CHECK:     shladd r8 = {{r[0-9]+}}, 1, r0
; CHECK:     br.ret.sptk.many b0
entry:
  %r = mul i64 %x, 118
  ret i64 %r
}

; 13. Struct-stride indexing base + i * 48 folds outer shift into shladd (zero dep.z).
define ptr @struct_stride_48(ptr %base, i64 %idx) nounwind {
; WIN-LABEL: .proc .struct_stride_48
; ELF-LABEL: .proc struct_stride_48
; CHECK-NOT: setf.sig
; CHECK-NOT: dep.z
; CHECK:     shladd [[T:r[0-9]+]] = r33, 1, r33
; CHECK:     shladd r8 = [[T]], 4, r32
; CHECK:     br.ret.sptk.many b0
entry:
  %off = mul i64 %idx, 48
  %p = getelementptr inbounds i8, ptr %base, i64 %off
  ret ptr %p
}

; 14. Parallel FP CSR epilogue restores via renamed scratch base pointers.
define double @parallel_fp_csr_restore(double %a, double %b, double %c, double %d) nounwind {
; WIN-LABEL: .proc .parallel_fp_csr_restore
; ELF-LABEL: .proc parallel_fp_csr_restore
; CHECK:     stf.spill [r{{[0-9]+}}] = f2
; CHECK:     br.call.sptk.many
; CHECK:     adds r14 = {{[0-9]+}}, r12
; CHECK:     adds r{{1[5-9]|2[0-9]|3[01]}} = {{[0-9]+}}, r12
; CHECK:     ldf.fill
; CHECK:     ldf.fill
; CHECK:     br.ret.sptk.many b0
entry:
  call void @ext_call()
  %s1 = fadd double %a, %b
  %s2 = fadd double %c, %d
  %s3 = fadd double %s1, %s2
  ret double %s3
}

; 15. Call-result addend is NOT fused into post-call xma.l (avoids delaying
;     the 15-cycle multiply behind the call and spilling FRs across the call).
define i64 @call_then_mac(i64 %a, i64 %b) nounwind {
; WIN-LABEL: .proc .call_then_mac
; ELF-LABEL: .proc call_then_mac
; CHECK:     xmpy.l
; CHECK-NOT: xma.l
; CHECK:     br.call.sptk.many
; CHECK:     add r8 =
; CHECK:     br.ret.sptk.many b0
entry:
  %m = mul i64 %a, %b
  %c = call i64 @ext_ret_i64()
  %s = add i64 %m, %c
  ret i64 %s
}

; 16. 2-cycle parallel 2^k - 3 constant multiply (29 = 32 - 3): dep.z | shladd ;; sub.
define i64 @const_mul_29(i64 %x) nounwind {
; WIN-LABEL: .proc .const_mul_29
; ELF-LABEL: .proc const_mul_29
; CHECK-NOT: setf.sig
; CHECK-NOT: xmpy.l
; CHECK-DAG: dep.z {{r[0-9]+}} = r32, 5, 59
; CHECK-DAG: shladd {{r[0-9]+}} = r32, 1, r32
; CHECK:     sub r8 =
; CHECK:     br.ret.sptk.many b0
entry:
  %r = mul i64 %x, 29
  ret i64 %r
}
