; RUN: llc -mtriple=ia64-unknown-linux-gnu -mcpu=itanium2 -O2 -verify-machineinstrs < %s | FileCheck %s
; RUN: llc -mtriple=ia64-unknown-linux-gnu -mcpu=poulson -O2 -verify-machineinstrs < %s | FileCheck %s
; RUN: llc -mtriple=ia64-unknown-linux-gnu -mcpu=itanium2 -O2 -enable-new-pm -verify-machineinstrs < %s | FileCheck %s
; RUN: llc -mtriple=ia64-unknown-linux-gnu -mcpu=poulson -O2 -enable-new-pm -verify-machineinstrs < %s | FileCheck %s
; RUN: llc -mtriple=ia64-pc-windows-msvc -mcpu=itanium2 -O2 -verify-machineinstrs < %s | FileCheck %s
; RUN: llc -mtriple=ia64-pc-windows-msvc -mcpu=itanium2 -O2 -enable-new-pm -verify-machineinstrs < %s | FileCheck %s
; RUN: llc -mtriple=ia64-unknown-linux-gnu -mcpu=itanium2 -O2 -verify-machineinstrs < %s -o %t.elf.s
; RUN: llvm-ias -N so -F ELF64 -X explicit -o %t.elf.o %t.elf.s
; RUN: llc -mtriple=ia64-pc-windows-msvc -mcpu=itanium2 -O2 -verify-machineinstrs < %s -o %t.win.s
; RUN: llvm-ias -N so -F COFF32_PLUS -X explicit -o %t.win.o %t.win.s

declare i64 @ext_sink(ptr, i64)
declare void @ext_touch(ptr)

; 1. Cross-call trivial `adds` sinking + tiered RSE dynamic-frame remat keeps
;    `alloc sof` compact (zero static CSR `st8.spill` spills despite 12+ GEP
;    offsets live across calls).
; CHECK-LABEL: {{^\.?}}cross_call_sink_and_remat:
; CHECK: alloc r{{[0-9]+}} = ar.pfs,
; CHECK-NOT: st8.spill
; CHECK: br.call.sptk.many b0 =
; CHECK: br.ret.sptk.many b0
define i64 @cross_call_sink_and_remat(ptr %p) {
entry:
  %buf = alloca [16 x i64], align 16
  %a0 = getelementptr inbounds i64, ptr %p, i64 1
  %a1 = getelementptr inbounds i64, ptr %p, i64 2
  %a2 = getelementptr inbounds i64, ptr %p, i64 3
  %a3 = getelementptr inbounds i64, ptr %p, i64 4
  %a4 = getelementptr inbounds i64, ptr %p, i64 5
  %a5 = getelementptr inbounds i64, ptr %p, i64 6
  %a6 = getelementptr inbounds i64, ptr %p, i64 7
  %a7 = getelementptr inbounds i64, ptr %p, i64 8
  %b0 = getelementptr inbounds [16 x i64], ptr %buf, i64 0, i64 2
  %b1 = getelementptr inbounds [16 x i64], ptr %buf, i64 0, i64 4
  %b2 = getelementptr inbounds [16 x i64], ptr %buf, i64 0, i64 6
  %b3 = getelementptr inbounds [16 x i64], ptr %buf, i64 0, i64 8
  call void @ext_touch(ptr %buf)
  store i64 11, ptr %b0, align 8
  store i64 22, ptr %b1, align 8
  store i64 33, ptr %b2, align 8
  store i64 44, ptr %b3, align 8
  %c0 = call i64 @ext_sink(ptr %buf, i64 1)
  %v0 = load i64, ptr %a0, align 8
  %v1 = load i64, ptr %a1, align 8
  %v2 = load i64, ptr %a2, align 8
  %v3 = load i64, ptr %a3, align 8
  %s01 = add i64 %v0, %v1
  %s23 = add i64 %v2, %v3
  %s0 = add i64 %s01, %s23
  %c1 = call i64 @ext_sink(ptr %p, i64 %s0)
  %v4 = load i64, ptr %a4, align 8
  %v5 = load i64, ptr %a5, align 8
  %v6 = load i64, ptr %a6, align 8
  %v7 = load i64, ptr %a7, align 8
  %s45 = add i64 %v4, %v5
  %s67 = add i64 %v6, %v7
  %s1 = add i64 %s45, %s67
  %bv0 = load i64, ptr %b0, align 8
  %bv1 = load i64, ptr %b1, align 8
  %t0 = add i64 %c0, %c1
  %t1 = add i64 %s1, %bv0
  %res = add i64 %t0, %t1
  %res2 = add i64 %res, %bv1
  ret i64 %res2
}

; 2. Anti-clobber soft hints + free-scratch base renaming enable post-increment
;    integer struct loads (`ld4 rD = [rB], imm` with rD != rB).
; CHECK-LABEL: {{^\.?}}anticlobber_int_struct_loads:
; CHECK-NOT: adds r{{[0-9]+}} = 16,
; CHECK: ld4 r{{[0-9]+}} = [r{{[0-9]+}}], {{4|8}}
; CHECK: br.ret.sptk.many b0
define i64 @anticlobber_int_struct_loads(ptr nocapture readonly %p) {
entry:
  %p0 = getelementptr inbounds i8, ptr %p, i64 8
  %v0 = load i32, ptr %p0, align 4
  %p1 = getelementptr inbounds i8, ptr %p, i64 12
  %v1 = load i32, ptr %p1, align 4
  %p2 = getelementptr inbounds i8, ptr %p, i64 16
  %v2 = load i32, ptr %p2, align 4
  %p3 = getelementptr inbounds i8, ptr %p, i64 20
  %v3 = load i32, ptr %p3, align 4
  %z0 = zext i32 %v0 to i64
  %z1 = zext i32 %v1 to i64
  %z2 = zext i32 %v2 to i64
  %z3 = zext i32 %v3 to i64
  %a = add i64 %z0, %z1
  %b = add i64 %z2, %z3
  %sum = add i64 %a, %b
  ret i64 %sum
}

; 3. Under optsize (`-Os`), 2-field adjacent integer loads fold into a single
;    post-increment `ld4 [rB], 4` eliminating the second offset `adds`.
; CHECK-LABEL: {{^\.?}}optsize_two_field_postinc:
; CHECK-NOT: adds r{{[0-9]+}} = 12,
; CHECK: ld4 r{{[0-9]+}} = [r{{[0-9]+}}], 4
; CHECK: br.ret.sptk.many b0
define i64 @optsize_two_field_postinc(ptr nocapture readonly %p) optsize {
entry:
  %p0 = getelementptr inbounds i8, ptr %p, i64 8
  %v0 = load i32, ptr %p0, align 4
  %p1 = getelementptr inbounds i8, ptr %p, i64 12
  %v1 = load i32, ptr %p1, align 4
  %z0 = zext i32 %v0 to i64
  %z1 = zext i32 %v1 to i64
  %sum = add i64 %z0, %z1
  ret i64 %sum
}

; 4. Register-increment post-inc load (`ld8 rD = [rB], rStride`) folded from
;    Pattern 2 `ld8 [rB] ; ... ; add rB = rB, rStride`.
; CHECK-LABEL: {{^\.?}}reg_stride_postinc_load:
; CHECK: ld8 r{{[0-9]+}} = [r{{[0-9]+}}], r{{[0-9]+}}
; CHECK: br.ret.sptk.many b0
define i64 @reg_stride_postinc_load(ptr nocapture readonly %p, i64 %stride, i64 %n) {
entry:
  %cmp0 = icmp sgt i64 %n, 0
  br i1 %cmp0, label %loop, label %exit
loop:
  %i = phi i64 [ 0, %entry ], [ %inc, %loop ]
  %ptr = phi ptr [ %p, %entry ], [ %next_ptr, %loop ]
  %acc = phi i64 [ 0, %entry ], [ %next_acc, %loop ]
  %v = load i64, ptr %ptr, align 8
  %next_acc = add i64 %acc, %v
  %next_ptr = getelementptr inbounds i8, ptr %ptr, i64 %stride
  %inc = add nuw nsw i64 %i, 1
  %cond = icmp slt i64 %inc, %n
  br i1 %cond, label %loop, label %exit
exit:
  %res = phi i64 [ 0, %entry ], [ %next_acc, %loop ]
  ret i64 %res
}

; 5. Uniform-QP predicated post-inc loads inside a small if-converted block.
; CHECK-LABEL: {{^\.?}}predicated_postinc_loads:
; CHECK: ld4 r{{[0-9]+}} = [r{{[0-9]+}}], {{4|8}}
; CHECK: br.ret.sptk.many b0
define i64 @predicated_postinc_loads(i64 %cond, ptr nocapture readonly %p) {
entry:
  %c = icmp ne i64 %cond, 0
  br i1 %c, label %then, label %done
then:
  %p0 = getelementptr inbounds i8, ptr %p, i64 8
  %v0 = load i32, ptr %p0, align 4
  %p1 = getelementptr inbounds i8, ptr %p, i64 12
  %v1 = load i32, ptr %p1, align 4
  %p2 = getelementptr inbounds i8, ptr %p, i64 16
  %v2 = load i32, ptr %p2, align 4
  %z0 = zext i32 %v0 to i64
  %z1 = zext i32 %v1 to i64
  %z2 = zext i32 %v2 to i64
  %s0 = add i64 %z0, %z1
  %s1 = add i64 %s0, %z2
  br label %done
done:
  %r = phi i64 [ 0, %entry ], [ %s1, %then ]
  ret i64 %r
}

; 6. 2-MBB Loop-Latch post-inc folding: `header` loads `[ptr]` and exits early
;    on sentinel 0 while `latch` advances `ptr += 2` and branches back.
; CHECK-LABEL: {{^\.?}}loop_latch_postinc_fold:
; CHECK: ld2 r{{[0-9]+}} = [r{{[0-9]+}}], 2
; CHECK: br.ret.sptk.many b0
define i64 @loop_latch_postinc_fold(ptr nocapture readonly %p) {
entry:
  br label %header
header:
  %cur = phi ptr [ %p, %entry ], [ %next, %latch ]
  %sum = phi i64 [ 0, %entry ], [ %sum_next, %latch ]
  %v = load i16, ptr %cur, align 2
  %done = icmp eq i16 %v, 0
  br i1 %done, label %exit, label %latch
latch:
  %vz = zext i16 %v to i64
  %sum_next = add i64 %sum, %vz
  %next = getelementptr inbounds i8, ptr %cur, i64 2
  br label %header
exit:
  ret i64 %sum
}

; 7. Loop pre-offset hoisting: pointer IV read only at constant `+1` with
;    stride `+2` hoists `adds 1, %iv0` to preheader so body uses `ld1 [rIV], 2`.
; CHECK-LABEL: {{^\.?}}loop_preoffset_hoist:
; CHECK: ld1 r{{[0-9]+}} = [r{{[0-9]+}}], 2
; CHECK: br.ret.sptk.many b0
define i64 @loop_preoffset_hoist(ptr nocapture readonly %p, i64 %n) {
entry:
  %cmp0 = icmp sgt i64 %n, 0
  br i1 %cmp0, label %loop, label %exit
loop:
  %i = phi i64 [ 0, %entry ], [ %inc, %loop ]
  %cur = phi ptr [ %p, %entry ], [ %next, %loop ]
  %acc = phi i64 [ 0, %entry ], [ %next_acc, %loop ]
  %hi_ptr = getelementptr inbounds i8, ptr %cur, i64 1
  %b = load i8, ptr %hi_ptr, align 1
  %bz = zext i8 %b to i64
  %next_acc = add i64 %acc, %bz
  %next = getelementptr inbounds i8, ptr %cur, i64 2
  %inc = add nuw nsw i64 %i, 1
  %cond = icmp slt i64 %inc, %n
  br i1 %cond, label %loop, label %exit
exit:
  %res = phi i64 [ 0, %entry ], [ %next_acc, %loop ]
  ret i64 %res
}

; 8. Adjacent 16-byte-aligned double loads with opposite FP parity hints fuse
;    into `ldfpd`.
; CHECK-LABEL: {{^\.?}}fp_pair_parity_hint:
; CHECK: ldfpd f{{[0-9]+}}, f{{[0-9]+}} = [r{{[0-9]+}}]
; CHECK: br.ret.sptk.many b0
define double @fp_pair_parity_hint(ptr nocapture readonly align 16 %p, double %scale) {
entry:
  %a = load double, ptr %p, align 16
  %p1 = getelementptr inbounds double, ptr %p, i64 1
  %b = load double, ptr %p1, align 8
  %m = fmul double %a, %scale
  %res = fadd double %m, %b
  ret double %res
}
