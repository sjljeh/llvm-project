; RUN: llc -mtriple=ia64-unknown-linux-gnu -mcpu=itanium2 -O2 -verify-machineinstrs < %s | FileCheck --check-prefixes=CHECK,IT2 %s
; RUN: llc -mtriple=ia64-unknown-linux-gnu -mcpu=montecito -O2 -verify-machineinstrs < %s | FileCheck --check-prefixes=CHECK %s
; RUN: llc -mtriple=ia64-unknown-linux-gnu -mcpu=tukwila -O2 -verify-machineinstrs < %s | FileCheck --check-prefixes=CHECK %s
; RUN: llc -mtriple=ia64-unknown-linux-gnu -mcpu=poulson -O2 -verify-machineinstrs < %s | FileCheck --check-prefixes=CHECK,POULSON %s
; RUN: llc -mtriple=ia64-unknown-linux-gnu -mcpu=itanium2 -O2 -enable-new-pm -verify-machineinstrs < %s | FileCheck --check-prefixes=CHECK,IT2 %s
; RUN: llc -mtriple=ia64-unknown-linux-gnu -mcpu=montecito -O2 -enable-new-pm -verify-machineinstrs < %s | FileCheck --check-prefixes=CHECK %s
; RUN: llc -mtriple=ia64-unknown-linux-gnu -mcpu=tukwila -O2 -enable-new-pm -verify-machineinstrs < %s | FileCheck --check-prefixes=CHECK %s
; RUN: llc -mtriple=ia64-unknown-linux-gnu -mcpu=poulson -O2 -enable-new-pm -verify-machineinstrs < %s | FileCheck --check-prefixes=CHECK,POULSON %s
; RUN: llc -mtriple=ia64-unknown-linux-gnu -mcpu=itanium2 -O2 -verify-machineinstrs < %s -o %t.it2.s
; RUN: llvm-ias -N so -F ELF64 -X explicit -o %t.it2.o %t.it2.s
; RUN: llc -mtriple=ia64-unknown-linux-gnu -mcpu=poulson -O2 -enable-new-pm -verify-machineinstrs < %s -o %t.poulson.s
; RUN: llvm-ias -N so -F ELF64 -X explicit -o %t.poulson.o %t.poulson.s

@g_val = external global i64, align 8

declare void @hot_sink()
declare void @cold_sink()

; 1. Template-aware group packer: 2 loads (M), 2 FP muls (F), and 2 symmetric
;    variable shifts (I) in the same instruction group pack into two `.mfi`
;    bundles instead of splitting into 3 bundles under monotonic unit sorting.
; CHECK: {{(\.p2align|\.prefalign)[ \t]+5}}
; CHECK-LABEL: pack_two_mfi:
; CHECK: { .mfi
; CHECK: { .mfi
; CHECK: br.ret.sptk.many b0
define void @pack_two_mfi(ptr %p1, ptr %p2, double %fa, double %fb,
                          double %fc, double %fd, i64 %x, i64 %y,
                          i64 %s1, i64 %s2, ptr %out_i, ptr %out_f) {
entry:
  %l1 = load i64, ptr %p1, align 8
  %l2 = load i64, ptr %p2, align 8
  %m1 = fmul double %fa, %fb
  %m2 = fmul double %fc, %fd
  %sh1 = shl i64 %x, %s1
  %sh2 = lshr i64 %y, %s2
  %sum_i1 = add i64 %l1, %sh1
  %sum_i2 = add i64 %l2, %sh2
  %sum_i = add i64 %sum_i1, %sum_i2
  %sum_f = fadd double %m1, %m2
  store i64 %sum_i, ptr %out_i, align 8
  store double %sum_f, ptr %out_f, align 8
  ret void
}

; 2. `-g` / debug metadata bundle invariance: @dbg_ref and @dbg_with_meta
;    perform the exact same computation, with !dbg and #dbg_value attached to
;    @dbg_with_meta. Both must pack into the same `{ .mfi` bundle without debug
;    instructions acting as bundle barriers.
; CHECK-LABEL: dbg_ref:
; CHECK: { .mfi
; CHECK: br.ret.sptk.many b0
define double @dbg_ref(ptr %p, double %a, double %b, i64 %x, i64 %s, ptr %out) {
entry:
  %v = load i64, ptr %p, align 8
  %f = fmul double %a, %b
  %sh = shl i64 %x, %s
  %res = add i64 %v, %sh
  store i64 %res, ptr %out, align 8
  ret double %f
}

; CHECK-LABEL: dbg_with_meta:
; CHECK: { .mfi
; CHECK: br.ret.sptk.many b0
define double @dbg_with_meta(ptr %p, double %a, double %b, i64 %x, i64 %s, ptr %out) !dbg !4 {
entry:
  %v = load i64, ptr %p, align 8, !dbg !10
  #dbg_value(i64 %v, !6, !DIExpression(), !10)
  %f = fmul double %a, %b, !dbg !11
  #dbg_value(double %f, !7, !DIExpression(), !11)
  %sh = shl i64 %x, %s, !dbg !12
  #dbg_value(i64 %sh, !8, !DIExpression(), !12)
  %res = add i64 %v, %sh, !dbg !13
  store i64 %res, ptr %out, align 8, !dbg !14
  ret double %f, !dbg !15
}

; 3. Pre-sched pseudo expansion: exposes movl (64-bit imm), global address load,
;    and setf.sig/xma.l/getf.sig (64-bit mul) before IfConverter & PostMISched.
; CHECK-LABEL: presched_ifcvt_imm_global_mul:
; CHECK-DAG: movl r{{[0-9]+}} =
; CHECK-DAG: setf.sig
; CHECK: {{xma\.l|xmpy\.l}}
; CHECK: getf.sig
; CHECK: br.ret.sptk.many b0
define i64 @presched_ifcvt_imm_global_mul(i64 %cond, i64 %a, i64 %b) {
entry:
  %c = icmp ne i64 %cond, 0
  br i1 %c, label %then, label %else
then:
  %p = mul i64 %a, %b
  %t = add i64 %p, 1311768467463790320
  br label %exit
else:
  %g = load i64, ptr @g_val, align 8
  br label %exit
exit:
  %r = phi i64 [ %t, %then ], [ %g, %else ]
  ret i64 %r
}

; 4. Select expansion with predicate promotion: dual-complement compare feeds
;    one promoted unconditional default move (co-issued with compare) and one
;    predicated override move.
; CHECK-LABEL: mutex_select_coissue:
; CHECK: cmp.lt {{p[0-9]+}}, {{p[0-9]+}} =
; CHECK: {{(adds r8 = 0,|mov r8 =)}} r{{[0-9]+}}
; CHECK: ({{p[0-9]+}}) {{(adds r8 = 0,|mov r8 =)}} r{{[0-9]+}}
; CHECK: br.ret.sptk.many b0
define i64 @mutex_select_coissue(i64 %a, i64 %b, i64 %x, i64 %y) {
entry:
  %c = icmp slt i64 %a, %b
  %r = select i1 %c, i64 %x, i64 %y
  ret i64 %r
}

; 5. MBPI-driven branch hints: non-extreme probability emits dynamic prediction
;    (`.dptk` / `.dpnt`) while extreme 99:1 bias emits static prediction
;    (`.sptk` / `.spnt`).
; CHECK-LABEL: branch_hints_dynamic:
; CHECK: br.cond.dp{{tk|nt}}.
define void @branch_hints_dynamic(i64 %a, i64 %b) {
entry:
  %c = icmp slt i64 %a, %b
  br i1 %c, label %t, label %f, !prof !21
t:
  call void @hot_sink()
  ret void
f:
  call void @cold_sink()
  ret void
}

; CHECK-LABEL: branch_hints_static:
; CHECK: br.cond.sp{{tk|nt}}.
define void @branch_hints_static(i64 %a, i64 %b) {
entry:
  %c = icmp slt i64 %a, %b
  br i1 %c, label %t, label %f, !prof !20
t:
  call void @hot_sink()
  ret void
f:
  call void @cold_sink()
  ret void
}

; 6. Function alignment (`.p2align 5`) and adaptive loop alignment: a narrow
;    loop whose Cycle 0 ends inside Bundle 0 downgrades to 16-byte alignment
;    (`.p2align 4`) to avoid zero-gain 3-NOP padding bundles, while CPU-specific
;    loop-backedge branch hints (`br.cond.sptk` on It2 vs `br.cond.dptk` on
;    Poulson) are preserved for data-dependent non-counted loops.
; CHECK: {{(\.p2align|\.prefalign)[ \t]+5}}
; CHECK-LABEL: aligned_loop:
; CHECK: .p2align{{[ \t]+}}4
; IT2: br.cond.sptk.
; POULSON: br.cond.{{dptk|dpnt}}.
define i64 @aligned_loop(ptr %arr, ptr %out) {
entry:
  %v0 = load i64, ptr %arr, align 8
  %cmp0 = icmp ne i64 %v0, 0
  br i1 %cmp0, label %loop, label %done
loop:
  %p = phi ptr [ %arr, %entry ], [ %nextp, %loop ]
  %acc = phi i64 [ 0, %entry ], [ %next, %loop ]
  %v = load i64, ptr %p, align 8
  %next = add i64 %acc, %v
  %nextp = getelementptr inbounds i64, ptr %p, i64 1
  %cond = icmp ne i64 %v, 0
  br i1 %cond, label %loop, label %done, !prof !22
done:
  %res = phi i64 [ 0, %entry ], [ %next, %loop ]
  store i64 %res, ptr %out, align 8
  call void @hot_sink()
  ret i64 %res
}

; 7. Wide loop whose Cycle 0 spans 2 bundles (4+ independent operations without
;    an early stop in Bundle 0) keeps 32-byte fetch-line alignment (`.p2align 5`).
; CHECK: {{(\.p2align|\.prefalign)[ \t]+5}}
; CHECK-LABEL: aligned_wide_loop:
; CHECK: .p2align{{[ \t]+}}5
define i64 @aligned_wide_loop(ptr noalias %a, ptr noalias %b, ptr noalias %c, i64 %n) {
entry:
  %cmp0 = icmp sgt i64 %n, 0
  br i1 %cmp0, label %loop, label %done
loop:
  %i = phi i64 [ 0, %entry ], [ %ni, %loop ]
  %pa = phi ptr [ %a, %entry ], [ %npa, %loop ]
  %pb = phi ptr [ %b, %entry ], [ %npb, %loop ]
  %pc = phi ptr [ %c, %entry ], [ %npc, %loop ]
  %s0 = phi i64 [ 0, %entry ], [ %ns0, %loop ]
  %s1 = phi i64 [ 1, %entry ], [ %ns1, %loop ]
  %s2 = phi i64 [ 3, %entry ], [ %ns2, %loop ]
  %va = load i64, ptr %pa, align 8
  %vb = load i64, ptr %pb, align 8
  %vc = load i64, ptr %pc, align 8
  %npa = getelementptr inbounds i64, ptr %pa, i64 1
  %npb = getelementptr inbounds i64, ptr %pb, i64 1
  %npc = getelementptr inbounds i64, ptr %pc, i64 1
  %ni = add nuw nsw i64 %i, 1
  %ns0 = add i64 %s0, %va
  %ns1 = xor i64 %s1, %vb
  %ns2 = sub i64 %s2, %vc
  %cond = icmp slt i64 %ni, %n
  br i1 %cond, label %loop, label %done, !prof !22
done:
  %r0 = phi i64 [ 0, %entry ], [ %ns0, %loop ]
  %r1 = phi i64 [ 1, %entry ], [ %ns1, %loop ]
  %r2 = phi i64 [ 3, %entry ], [ %ns2, %loop ]
  %t = add i64 %r0, %r1
  %r = add i64 %t, %r2
  ret i64 %r
}

!llvm.dbg.cu = !{!0}
!llvm.module.flags = !{!3}

!0 = distinct !DICompileUnit(language: DW_LANG_C11, file: !1, producer: "clang", isOptimized: true, runtimeVersion: 0, emissionKind: FullDebug, globals: !2, splitDebugInlining: false, nameTableKind: None)
!1 = !DIFile(filename: "wave1.c", directory: "/test")
!2 = !{}
!3 = !{i32 2, !"Debug Info Version", i32 3}
!4 = distinct !DISubprogram(name: "dbg_with_meta", scope: !1, file: !1, line: 10, type: !5, scopeLine: 10, flags: DIFlagPrototyped | DIFlagAllCallsDescribed, spFlags: DISPFlagDefinition | DISPFlagOptimized, unit: !0, retainedNodes: !2)
!5 = !DISubroutineType(types: !2)
!6 = !DILocalVariable(name: "v", scope: !4, file: !1, line: 11, type: !9)
!7 = !DILocalVariable(name: "f", scope: !4, file: !1, line: 12, type: !16)
!8 = !DILocalVariable(name: "sh", scope: !4, file: !1, line: 13, type: !9)
!9 = !DIBasicType(name: "long", size: 64, encoding: DW_ATE_signed)
!10 = !DILocation(line: 11, column: 3, scope: !4)
!11 = !DILocation(line: 12, column: 3, scope: !4)
!12 = !DILocation(line: 13, column: 3, scope: !4)
!13 = !DILocation(line: 14, column: 3, scope: !4)
!14 = !DILocation(line: 15, column: 3, scope: !4)
!15 = !DILocation(line: 16, column: 3, scope: !4)
!16 = !DIBasicType(name: "double", size: 64, encoding: DW_ATE_float)
!20 = !{!"branch_weights", i32 99, i32 1}
!21 = !{!"branch_weights", i32 60, i32 40}
!22 = !{!"branch_weights", i32 90, i32 10}
