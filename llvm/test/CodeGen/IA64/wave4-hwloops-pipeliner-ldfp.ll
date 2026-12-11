; RUN: llc -mtriple=ia64-unknown-linux-gnu -mcpu=itanium2 -O2 -verify-machineinstrs < %s | FileCheck %s
; RUN: llc -mtriple=ia64-unknown-linux-gnu -mcpu=poulson -O2 -verify-machineinstrs < %s | FileCheck %s
; RUN: llc -mtriple=ia64-unknown-linux-gnu -mcpu=itanium2 -O2 -enable-new-pm -verify-machineinstrs < %s | FileCheck %s
; RUN: llc -mtriple=ia64-unknown-linux-gnu -mcpu=poulson -O2 -enable-new-pm -verify-machineinstrs < %s | FileCheck %s
; RUN: llc -mtriple=ia64-unknown-linux-gnu -mcpu=itanium1 -O2 -verify-machineinstrs < %s | FileCheck %s --check-prefix=IT1
; RUN: llc -mtriple=ia64-pc-windows-msvc -mcpu=itanium2 -O2 -verify-machineinstrs < %s | FileCheck %s --check-prefix=WIN
; RUN: llc -mtriple=ia64-unknown-linux-gnu -mcpu=itanium2 -O2 -verify-machineinstrs < %s -o %t.it2.s
; RUN: llvm-ias -N so -F ELF64 -X explicit -o %t.it2.o %t.it2.s
; RUN: llc -mtriple=ia64-unknown-linux-gnu -mcpu=poulson -O2 -enable-new-pm -verify-machineinstrs < %s -o %t.poulson.s
; RUN: llvm-ias -N so -F ELF64 -X explicit -o %t.poulson.o %t.poulson.s
; RUN: llc -mtriple=ia64-pc-windows-msvc -mcpu=itanium2 -O2 -verify-machineinstrs < %s -o %t.win.s
; RUN: llvm-ias -N so -F COFF32_PLUS -X explicit -o %t.win.o %t.win.s

declare i64 @callee_two_args(i64, i64)
declare void @llvm.prefetch.p0(ptr, i32 immarg, i32 immarg, i32 immarg)
declare i64 @llvm.fshr.i64(i64, i64, i64)

; 1. Pillar 4A: Generic IR HardwareLoopsPass -> ar.lc + br.cloop with
;    callee-saved ar.lc save/restore and SCRA `.save ar.lc, rX`.
; CHECK-LABEL: hwloop_sum_i64:
; CHECK: .save ar.lc, r{{[0-9]+}}
; CHECK: mov.i r{{[0-9]+}} = ar.lc
; CHECK: mov.i ar.lc = r{{[0-9]+}}
; CHECK: br.{{cloop|ctop}}.sptk.
; CHECK: mov.i ar.lc = r{{[0-9]+}}
; CHECK: br.ret.sptk.many b0
; IT1-LABEL: hwloop_sum_i64:
; IT1: mov.i ar.lc =
; IT1: mov.i ar.ec =
; IT1: br.{{cloop|ctop}}.sptk.
; WIN-LABEL: .hwloop_sum_i64:
; WIN: .save ar.lc, r{{[0-9]+}}
; WIN: br.{{cloop|ctop}}.sptk.
define i64 @hwloop_sum_i64(ptr nocapture readonly %p, i64 %n) {
entry:
  %cmp0 = icmp sgt i64 %n, 0
  br i1 %cmp0, label %loop, label %exit

loop:
  %i = phi i64 [ 0, %entry ], [ %inc, %loop ]
  %sum = phi i64 [ 0, %entry ], [ %add, %loop ]
  %gep = getelementptr inbounds i64, ptr %p, i64 %i
  %val = load i64, ptr %gep, align 8
  %add = add i64 %sum, %val
  %inc = add nuw nsw i64 %i, 1
  %cond = icmp slt i64 %inc, %n
  br i1 %cond, label %loop, label %exit

exit:
  %res = phi i64 [ 0, %entry ], [ %add, %loop ]
  ret i64 %res
}

; 2. Pillar 4B: MachinePipeliner (Swing Modulo Scheduling) on a streaming FP
;    dot-product counted loop (dynamic trip count, verified clean under
;    -verify-machineinstrs on both Legacy and NPM).
; CHECK-LABEL: swp_fp_dot_product:
; CHECK: .save ar.lc, r{{[0-9]+}}
; CHECK: fma.d.s0
; CHECK: br.{{cloop|ctop}}.sptk.
; CHECK: br.ret.sptk.many b0
define double @swp_fp_dot_product(ptr nocapture readonly %a, ptr nocapture readonly %b, i64 %n) {
entry:
  %cmp0 = icmp sgt i64 %n, 0
  br i1 %cmp0, label %loop, label %exit

loop:
  %i = phi i64 [ 0, %entry ], [ %inc, %loop ]
  %acc = phi double [ 0.0, %entry ], [ %acc.next, %loop ]
  %pa = getelementptr inbounds double, ptr %a, i64 %i
  %pb = getelementptr inbounds double, ptr %b, i64 %i
  %va = load double, ptr %pa, align 8
  %vb = load double, ptr %pb, align 8
  %prod = fmul fast double %va, %vb
  %acc.next = fadd fast double %acc, %prod
  %inc = add nuw nsw i64 %i, 1
  %cond = icmp slt i64 %inc, %n
  br i1 %cond, label %loop, label %exit

exit:
  %res = phi double [ 0.0, %entry ], [ %acc.next, %loop ]
  ret double %res
}

; 3. Pillar 4C: IA64LoadPairOpt fuses adjacent aligned FP loads into ldfps /
;    ldfpd (verified opposite-parity by IA64MCChecker in llvm-ias).
; CHECK-LABEL: load_pair_f32:
; CHECK: ldfps f{{[0-9]+}}, f{{[0-9]+}} = [r{{[0-9]+}}]
; CHECK: br.ret.sptk.many b0
define float @load_pair_f32(ptr nocapture readonly align 8 %p) {
entry:
  %v0 = load float, ptr %p, align 8
  %p1 = getelementptr inbounds float, ptr %p, i64 1
  %v1 = load float, ptr %p1, align 4
  %sum = fadd float %v0, %v1
  ret float %sum
}

; CHECK-LABEL: load_pair_f64:
; CHECK: ldfpd f{{[0-9]+}}, f{{[0-9]+}} = [r{{[0-9]+}}]
; CHECK: br.ret.sptk.many b0
define double @load_pair_f64(ptr nocapture readonly align 16 %p) {
entry:
  %v0 = load double, ptr %p, align 16
  %p1 = getelementptr inbounds double, ptr %p, i64 1
  %v1 = load double, ptr %p1, align 8
  %sum = fadd double %v0, %v1
  ret double %sum
}

; 4. Pillar 4C: ISD::PREFETCH -> lfetch / lfetch.excl with locality hints, plus
;    !nontemporal loads and stores -> .nta completers.
; CHECK-LABEL: prefetch_and_nontemporal:
; CHECK-DAG: lfetch.nta [r{{[0-9]+}}]
; CHECK-DAG: lfetch.nt2 [r{{[0-9]+}}]
; CHECK-DAG: lfetch.nt1 [r{{[0-9]+}}]
; CHECK-DAG: lfetch.excl [r{{[0-9]+}}]
; CHECK-DAG: ld8.nta r{{[0-9]+}} = [r{{[0-9]+}}]
; CHECK-DAG: st8.nta [r{{[0-9]+}}] = r{{[0-9]+}}
; CHECK: br.ret.sptk.many b0
define void @prefetch_and_nontemporal(ptr %p, ptr %dst) {
entry:
  call void @llvm.prefetch.p0(ptr %p, i32 0, i32 0, i32 1)
  call void @llvm.prefetch.p0(ptr %p, i32 0, i32 1, i32 1)
  call void @llvm.prefetch.p0(ptr %p, i32 0, i32 2, i32 1)
  call void @llvm.prefetch.p0(ptr %dst, i32 1, i32 3, i32 1)
  %v = load i64, ptr %p, align 8, !nontemporal !0
  store i64 %v, ptr %dst, align 8, !nontemporal !0
  ret void
}

; 5. Pillar 4D: Zero-local non-leaf sp elision (reuses caller's 16-byte scratch
;    area [sp+0..sp+15] with zero `adds r12` / `.fframe` / `.restore sp`).
; CHECK-LABEL: nonleaf_zero_local_sp_elision:
; CHECK-NOT: .fframe
; CHECK-NOT: adds r12 =
; CHECK-NOT: .restore sp
; CHECK: br.call.sptk.many b0 = callee_two_args
; CHECK: br.ret.sptk.many b0
; WIN-LABEL: .nonleaf_zero_local_sp_elision:
; WIN-NOT: .fframe
; WIN-NOT: adds r12 =
; WIN-NOT: .restore sp
; WIN: br.call.sptk.many b0 = .callee_two_args
; WIN: br.ret.sptk.many b0
define i64 @nonleaf_zero_local_sp_elision(i64 %a, i64 %b) {
entry:
  %r = call i64 @callee_two_args(i64 %a, i64 %b)
  %out = add i64 %r, 1
  ret i64 %out
}

; 6. Pillar 4D: 64-bit rotate -> single `shrp r = x, x, k`, and broader `cmp4`
;    on 32-bit loaded values.
; CHECK-LABEL: rotate_i64_shrp:
; CHECK: shrp r8 = r32, r32, 13
; CHECK: br.ret.sptk.many b0
define i64 @rotate_i64_shrp(i64 %x) {
entry:
  %r = call i64 @llvm.fshr.i64(i64 %x, i64 %x, i64 13)
  ret i64 %r
}

; CHECK-LABEL: cmp4_loaded_u32:
; CHECK: ld4 r{{[0-9]+}} = [r32]
; CHECK: cmp4.eq
; CHECK: br.ret.sptk.many b0
define i64 @cmp4_loaded_u32(ptr nocapture readonly %p) {
entry:
  %v = load i32, ptr %p, align 4
  %c = icmp eq i32 %v, 42
  %res = zext i1 %c to i64
  ret i64 %res
}

!0 = !{i32 1}
