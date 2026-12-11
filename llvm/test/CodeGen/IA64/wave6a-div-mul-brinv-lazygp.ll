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
; RUN: llvm-readobj --unwind %t.win.o | FileCheck %s --check-prefix=WINUNW

declare i64 @ext_callee(i64)
declare i64 @ext_buf_callee(ptr)
declare void @ext_noreturn(i64) noreturn

define internal i64 @local_helper(i64 %x) noinline {
entry:
  %r = add i64 %x, 17
  ret i64 %r
}

; 1. 32-bit Intel SDM minimum-latency division (setf.exp 0xffdd, 1 fnma.s1)
;    with fused xma.l remainder (no xmpy.l + sub round-trip) and div-by-zero trap.
; CHECK-LABEL: {{^\.?}}udivrem32_fast:
; CHECK-DAG: setf.exp f{{[0-9]+}} =
; CHECK-DAG: break.m 1
; CHECK: frcpa.s1
; CHECK: fnma.s1
; CHECK-NOT: fnma.s1
; CHECK: fcvt.fxu.trunc.s1
; CHECK-NOT: xmpy.l
; CHECK: xma.l f{{[0-9]+}} = f{{[0-9]+}}, f{{[0-9]+}}, f{{[0-9]+}}
; CHECK: br.ret.sptk.many b0
define i32 @udivrem32_fast(i32 %a, i32 %b, ptr nocapture %rem_out) {
entry:
  %q = udiv i32 %a, %b
  %r = urem i32 %a, %b
  store i32 %r, ptr %rem_out, align 4
  ret i32 %q
}

; 2. 64-bit Markstein parallel quotient+reciprocal division (2 fnma.s1, no setf.exp).
; CHECK-LABEL: {{^\.?}}sdiv64_markstein:
; CHECK-NOT: setf.exp
; CHECK-DAG: fcvt.xf
; CHECK-DAG: break.m 1
; CHECK: frcpa.s1
; CHECK: fnma.s1
; CHECK: fnma.s1
; CHECK-NOT: fnma.s1
; CHECK: fcvt.fx.trunc.s1
; CHECK: br.ret.sptk.many b0
define i64 @sdiv64_markstein(i64 %a, i64 %b) {
entry:
  %q = sdiv i64 %a, %b
  ret i64 %q
}

; 3. SSA MUL64 hoists loop-invariant setf.sig out of counted loop and emits
;    br.cloop without a dead trailing fallthrough br.cond.
; CHECK-LABEL: {{^\.?}}mul64_loop_hoist:
; CHECK: setf.sig
; CHECK: xmpy.l
; CHECK: br.{{cloop|ctop}}.sptk.
; CHECK-NOT: br.cond.sptk.
; CHECK: br.ret.sptk.many b0
define i64 @mul64_loop_hoist(ptr nocapture readonly %p, i64 %n, i64 %seed, i64 %prime) {
entry:
  %cmp0 = icmp sgt i64 %n, 0
  br i1 %cmp0, label %loop, label %exit
loop:
  %i = phi i64 [ 0, %entry ], [ %inc, %loop ]
  %acc = phi i64 [ %seed, %entry ], [ %next, %loop ]
  %gep = getelementptr inbounds i64, ptr %p, i64 %i
  %v = load i64, ptr %gep, align 8
  %x = xor i64 %acc, %v
  %next = mul i64 %x, %prime
  %inc = add nuw nsw i64 %i, 1
  %cond = icmp slt i64 %inc, %n
  br i1 %cond, label %loop, label %exit
exit:
  %res = phi i64 [ %seed, %entry ], [ %next, %loop ]
  ret i64 %res
}

; 4. Fallthrough branch inversion: hot fallthrough + cold call branch uses a
;    single inverted conditional branch without an `.mbb` fallthrough pair.
; CHECK-LABEL: {{^\.?}}branch_fallthrough_invert:
; CHECK-NOT: .mbb
; CHECK: (p{{[0-9]+}}) br.cond
; CHECK: br.ret.sptk.many b0
define i64 @branch_fallthrough_invert(i64 %a, i64 %b, ptr nocapture %p) {
entry:
  %cmp = icmp eq i64 %a, %b
  br i1 %cmp, label %hot, label %cold, !prof !0
hot:
  %v0 = add i64 %a, 42
  %v1 = xor i64 %v0, %b
  %v2 = call i64 @local_helper(i64 %v1)
  store i64 %v0, ptr %p, align 8
  %p1 = getelementptr inbounds i64, ptr %p, i64 1
  store i64 %v1, ptr %p1, align 8
  ret i64 %v2
cold:
  %c = call i64 @ext_callee(i64 %b)
  ret i64 %c
}

; 5. Demand-driven lazy gp (r1) restore: skips `mov r1 = rSave` after same-TU
;    local direct call and between back-to-back indirect calls, restoring r1
;    once before br.ret per SCRA psABI §8.5.3.
; CHECK-LABEL: {{^\.?}}lazy_gp_local_and_indirect:
; CHECK: br.call.sptk.many b0 = {{\.?}}local_helper
; CHECK-NOT: mov r1 =
; CHECK: br.call.sptk.many b0 = b6
; CHECK-NOT: mov r1 =
; CHECK: br.call.sptk.many b0 = b6
; CHECK: mov r1 = r{{[0-9]+}}
; CHECK: br.ret.sptk.many b0
define i64 @lazy_gp_local_and_indirect(i64 %a, ptr %fn1, ptr %fn2) {
entry:
  %v0 = call i64 @local_helper(i64 %a)
  %v1 = call i64 %fn1(i64 %v0)
  %v2 = call i64 %fn2(i64 %v1)
  ret i64 %v2
}

; 6. Noreturn external call omits dead post-call `mov r1 = rSave`.
; CHECK-LABEL: {{^\.?}}lazy_gp_noreturn:
; CHECK: br.call.sptk.many b0 = {{.*}}ext_noreturn
; CHECK-NOT: mov r1 =
define void @lazy_gp_noreturn(i64 %code) {
entry:
  call void @ext_noreturn(i64 %code)
  unreachable
}

; 7. Pre-call early-return pruning: return path reached before any call omits
;    redundant `mov.ret b0` / `mov.i ar.pfs` while keeping `adds r12` and valid
;    SCRA unwind descriptors.
; CHECK-LABEL: {{^\.?}}precall_early_return:
; CHECK: alloc
; CHECK-NOT: mov.ret.sptk b0 =
; CHECK-NOT: mov.i ar.pfs =
; CHECK: br.ret.sptk.many b0
; CHECK: br.call.sptk.many b0 = {{.*}}ext_buf_callee
; CHECK: mov.ret.sptk b0 = r{{[0-9]+}}
; CHECK: br.ret.sptk.many b0
define i64 @precall_early_return(i64 %x, i64 %y) {
entry:
  %buf = alloca [8 x i64], align 16
  store i64 %x, ptr %buf, align 8
  %is_zero = icmp eq i64 %x, 0
  br i1 %is_zero, label %early, label %slow, !prof !0
early:
  %r0 = add i64 %y, 5
  ret i64 %r0
slow:
  %r1 = call i64 @ext_buf_callee(ptr %buf)
  %r2 = add i64 %r1, %y
  ret i64 %r2
}

; 8. Post-RA narrowing peephole: 32-bit `movl 0xfffffed4` (-300) feeding
;    `cmp4.ltu` narrows to 1-slot `adds -300, r0` (zero `.mlx` movl) and
;    redundant `zxt1` after zero-extending `ld1` is erased.
; CHECK-LABEL: {{^\.?}}narrowing_peephole:
; CHECK-NOT: movl
; CHECK-NOT: zxt1
; CHECK: adds r{{[0-9]+}} = -300, r0
; CHECK: cmp4.ltu
; CHECK: br.ret.sptk.many b0
define i64 @narrowing_peephole(ptr nocapture readonly %p, i32 %x) {
entry:
  %b = load i8, ptr %p, align 1
  %bz = zext i8 %b to i64
  %cmp = icmp ult i32 %x, -300
  %sel = select i1 %cmp, i64 %bz, i64 0
  ret i64 %sel
}

; WINUNW-NOT: ValidationError

!0 = !{!"branch_weights", i32 999, i32 1}
