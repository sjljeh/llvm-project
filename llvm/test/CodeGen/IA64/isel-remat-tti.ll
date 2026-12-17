; RUN: llc -mtriple=ia64-pc-windows-msvc -O2 -verify-machineinstrs < %s | FileCheck --check-prefixes=CHECK,WIN %s
; RUN: llc -mtriple=ia64-pc-windows-msvc -O2 -enable-new-pm -verify-machineinstrs < %s | FileCheck --check-prefixes=CHECK,WIN %s
; RUN: llc -mtriple=ia64-unknown-linux-gnu -O2 -verify-machineinstrs < %s | FileCheck --check-prefixes=CHECK,ELF %s
; RUN: llc -mtriple=ia64-unknown-linux-gnu -O2 -enable-new-pm -verify-machineinstrs < %s | FileCheck --check-prefixes=CHECK,ELF %s
; RUN: llc -mtriple=ia64-pc-windows-msvc -O2 -verify-machineinstrs < %s -o %t.win.s
; RUN: llvm-ias -N so -F COFF32_PLUS -X explicit -o %t.win.obj %t.win.s
; RUN: llc -mtriple=ia64-unknown-linux-gnu -O2 -verify-machineinstrs < %s -o %t.elf.s
; RUN: llvm-ias -N so -F ELF64 -X explicit -o %t.elf.o %t.elf.s
; RUN: llc -mtriple=ia64-unknown-linux-gnu -code-model=large -O2 -verify-machineinstrs < %s | FileCheck --check-prefix=LARGE %s

declare void @ext_sink(i64, ptr)

; 1. shladd for (x << 1..4) + y, standalone shift-by-1..4 (A-unit shladd r0),
;    and multiply-by-constant strength reduction without setf.sig/getf.sig.
; CHECK-LABEL: {{^\.?}}shladd_and_mulconst:
; CHECK-NOT: setf.sig
; CHECK-NOT: getf.sig
; CHECK: shladd {{r[0-9]+}} = {{r[0-9]+}}, 2, {{r[0-9]+}}
; CHECK: shladd {{r[0-9]+}} = {{r[0-9]+}}, 1, {{r[0-9]+}}
; CHECK: shladd {{r[0-9]+}} = {{r[0-9]+}}, 3, {{r[0-9]+}}
define i64 @shladd_and_mulconst(i64 %x, i64 %y) {
  %m11 = mul i64 %x, 11
  %s3 = shl i64 %y, 3
  %r = add i64 %m11, %s3
  ret i64 %r
}

; 2. Post-increment load and store with signed 9-bit stride (positive and
;    negative), keeping out-of-range +256 stride non-post-incremented.
; CHECK-LABEL: {{^\.?}}postinc_copy_i32:
; CHECK: ld4 {{r[0-9]+}} = [{{r[0-9]+}}], 4
; CHECK: st4 [{{r[0-9]+}}] = {{r[0-9]+}}, 4
define void @postinc_copy_i32(ptr %dst, ptr %src, i64 %n) {
entry:
  %cmp0 = icmp sgt i64 %n, 0
  br i1 %cmp0, label %loop, label %exit
loop:
  %i = phi i64 [ 0, %entry ], [ %inc, %loop ]
  %sp = getelementptr inbounds i32, ptr %src, i64 %i
  %dp = getelementptr inbounds i32, ptr %dst, i64 %i
  %v = load i32, ptr %sp, align 4
  store i32 %v, ptr %dp, align 4
  %inc = add nuw nsw i64 %i, 1
  %cond = icmp slt i64 %inc, %n
  br i1 %cond, label %loop, label %exit
exit:
  ret void
}

; Out-of-range stride (+256 exceeds signed 9-bit [-256, 255]) must NOT emit an
; invalid post-inc immediate.
; CHECK-LABEL: {{^\.?}}postinc_oob_stride:
; CHECK-NOT: st8 [{{r[0-9]+}}] = {{r[0-9]+}}, 256
define ptr @postinc_oob_stride(ptr %p, i64 %v) {
  store i64 %v, ptr %p, align 8
  %next = getelementptr inbounds i8, ptr %p, i64 256
  ret ptr %next
}

; 3. Default .unc compares: cmp.*.unc, cmp4.*.unc, fcmp.*.unc, and tbit.z.unc.
; CHECK-LABEL: {{^\.?}}unc_compares_and_tbit:
; CHECK-DAG: tbit.z.unc {{p[0-9]+}}, {{p[0-9]+}} = {{r[0-9]+}}, 13
; CHECK-DAG: cmp4.ltu.unc {{p[0-9]+}}, {{p[0-9]+}} =
; CHECK-DAG: fcmp.lt.unc.s0 {{p[0-9]+}}, {{p[0-9]+}} =
define i64 @unc_compares_and_tbit(i64 %x, i32 %a, i32 %b, double %da, double %db) {
  %bit = and i64 %x, 8192
  %b0 = icmp ne i64 %bit, 0
  %c32 = icmp ult i32 %a, %b
  %cf = fcmp olt double %da, %db
  %m1 = select i1 %b0, i64 17, i64 3
  %m2 = select i1 %c32, i64 2, i64 0
  %m3 = select i1 %cf, i64 4, i64 0
  %s1 = add i64 %m1, %m2
  %s2 = add i64 %s1, %m3
  ret i64 %s2
}

; 4. Bitfield & 32-bit zero-ext idioms: addp4, extr.u, extr, shrp, mix4.r.
; CHECK-LABEL: {{^\.?}}bitfield_idioms:
; CHECK-DAG: extr.u {{r[0-9]+}} = {{r[0-9]+}}, 5, 7
; CHECK-DAG: extr {{r[0-9]+}} = {{r[0-9]+}}, 16, 16
; CHECK-DAG: shrp {{r[0-9]+}} = {{r[0-9]+}}, {{r[0-9]+}}, 19
; CHECK-DAG: mix4.r {{r[0-9]+}} = {{r[0-9]+}}, {{r[0-9]+}}
; CHECK-DAG: addp4 {{r[0-9]+}} = {{r[0-9]+}}, r0
define i64 @bitfield_idioms(i64 %a, i64 %b, i32 %lo, i32 %hi) {
  %f1 = lshr i64 %a, 5
  %f2 = and i64 %f1, 127
  %s1 = shl i64 %a, 32
  %s2 = ashr i64 %s1, 48
  %rotl = shl i64 %a, 45
  %rotr = lshr i64 %b, 19
  %fnl = or i64 %rotl, %rotr
  %lo64 = zext i32 %lo to i64
  %hi64 = zext i32 %hi to i64
  %hish = shl i64 %hi64, 32
  %packed = or i64 %hish, %lo64
  %z32 = and i64 %b, 4294967295
  %t1 = add i64 %f2, %s2
  %t2 = add i64 %fnl, %packed
  %t3 = add i64 %t1, %t2
  %res = add i64 %t3, %z32
  ret i64 %res
}

; 5. Small FP constant pool entry uses direct 1-op @gprel22 (.srdata/.srodata)
;    without GOT @ltoff/@ltoffx indirection (disabled under CodeModel::Large).
; CHECK-LABEL: {{^\.?}}small_cp_gprel:
; WIN: addl {{r[0-9]+}} = @gprel({{.*}}), r1
; WIN-NOT: @ltoff
; ELF: addl {{r[0-9]+}} = @gprel({{.*}}), r1
; ELF-NOT: @ltoffx
; CHECK: ldfd {{f[0-9]+}} = [{{r[0-9]+}}]
; LARGE-LABEL: small_cp_gprel:
; LARGE: @ltoffx
; LARGE-NOT: @gprel
define double @small_cp_gprel(double %x) {
  %r = fadd double %x, 3.1415926535897931
  ret double %r
}

; 6. Rematerialization of cheap constants and frame-index addresses across
;    calls avoids pinning extra stacked locals in alloc.
; CHECK-LABEL: {{^\.?}}remat_across_call:
; CHECK: alloc {{r[0-9]+}} = ar.pfs, 0, {{[2-4]}}, 2, 0
; CHECK: br.call.sptk.many b0 = {{.*}}ext_sink
; CHECK: br.call.sptk.many b0 = {{.*}}ext_sink
define void @remat_across_call() {
  %buf = alloca [4 x i64], align 8
  call void @ext_sink(i64 42, ptr %buf)
  call void @ext_sink(i64 42, ptr %buf)
  ret void
}

; 7. Negative post-increment stride (-8) and register post-increment load, plus
;    bitfield-clear dep 0 and 32-bit shladdp4/addp4/cmp4.ltu.unc -1.
; CHECK-LABEL: {{^\.?}}postinc_neg_and_reg:
; CHECK: ld8 {{r[0-9]+}} = [{{r[0-9]+}}], -8
; CHECK: st8 [{{r[0-9]+}}] = {{r[0-9]+}}, -8
define void @postinc_neg_and_reg(ptr %dst, ptr %src, i64 %n) {
entry:
  %c0 = icmp sgt i64 %n, 0
  br i1 %c0, label %loop, label %exit
loop:
  %i = phi i64 [ %n, %entry ], [ %dec, %loop ]
  %sp = phi ptr [ %src, %entry ], [ %sp_next, %loop ]
  %dp = phi ptr [ %dst, %entry ], [ %dp_next, %loop ]
  %v = load i64, ptr %sp, align 8
  store i64 %v, ptr %dp, align 8
  %sp_next = getelementptr inbounds i8, ptr %sp, i64 -8
  %dp_next = getelementptr inbounds i8, ptr %dp, i64 -8
  %dec = add nsw i64 %i, -1
  %cond = icmp sgt i64 %dec, 0
  br i1 %cond, label %loop, label %exit
exit:
  ret void
}

; CHECK-LABEL: {{^\.?}}dep_clear_and_shladdp4:
; CHECK-DAG: dep {{r[0-9]+}} = 0, {{r[0-9]+}}, 8, 8
; CHECK-DAG: shladdp4 {{r[0-9]+}} = {{r[0-9]+}}, 2, {{r[0-9]+}}
; CHECK-DAG: cmp4.eq.unc {{p[0-9]+}}, {{p[0-9]+}} = -1, {{r[0-9]+}}
define i64 @dep_clear_and_shladdp4(i64 %x, i32 %a, i32 zeroext %b) {
  %clr = and i64 %x, -65281
  %a64 = zext i32 %a to i64
  %b64 = zext i32 %b to i64
  %b30 = and i64 %b64, 1073741823
  %sh = shl i64 %a64, 2
  %sum = add i64 %b30, %sh
  %zsum = and i64 %sum, 4294967295
  %cmp = icmp eq i32 %b, -1
  %sel = select i1 %cmp, i64 %clr, i64 %zsum
  ret i64 %sel
}

; 8. Conditional branch followed by indirectbr must stay MachineVerifier-clean
;    (PSEUDO_BR_IND stays late so MOV_TO_BR is never spliced after a terminator).
; CHECK-LABEL: {{^\.?}}cond_then_indirectbr:
; CHECK: mov b6 = {{r[0-9]+}}
; CHECK: br.cond.sptk.few b6
define i64 @cond_then_indirectbr(i1 %c, ptr %tgt) {
entry:
  br i1 %c, label %fast, label %dispatch
dispatch:
  indirectbr ptr %tgt, [label %t1, label %t2]
fast:
  ret i64 1
t1:
  ret i64 2
t2:
  ret i64 3
}
