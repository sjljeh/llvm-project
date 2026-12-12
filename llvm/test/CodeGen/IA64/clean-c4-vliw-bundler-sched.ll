; RUN: llc -mtriple=ia64-pc-windows-msvc -mcpu=itanium2 -mattr=+constant-gp -O2 -verify-machineinstrs < %s \
; RUN:   | FileCheck %s --check-prefixes=IT2,IT2CGP,COMMON,SENTINEL
; RUN: llc -mtriple=ia64-pc-windows-msvc -mcpu=itanium2 -O2 -verify-machineinstrs < %s \
; RUN:   | FileCheck %s --check-prefixes=IT2,IT2GP,COMMON
; RUN: llc -mtriple=ia64-pc-windows-msvc -mcpu=itanium2 -O2 -enable-new-pm -verify-machineinstrs < %s \
; RUN:   | FileCheck %s --check-prefixes=IT2,IT2GP,COMMON
; RUN: llc -mtriple=ia64-pc-windows-msvc -mcpu=itanium1 -O2 -verify-machineinstrs < %s \
; RUN:   | FileCheck %s --check-prefixes=IT1,COMMON
; RUN: llc -mtriple=ia64-pc-windows-msvc -mcpu=poulson -O2 -verify-machineinstrs < %s \
; RUN:   | FileCheck %s --check-prefixes=POULSON,COMMON
; RUN: llc -mtriple=ia64-pc-windows-msvc -mcpu=itanium2 -mattr=+constant-gp -O0 -verify-machineinstrs < %s \
; RUN:   | FileCheck %s --check-prefix=O0
; RUN: llc -mtriple=ia64-pc-windows-msvc -mcpu=itanium2 -O2 -verify-machineinstrs < %s -o %t.it2.s
; RUN: llvm-ias -N so %t.it2.s -o %t.it2.obj
; RUN: llc -mtriple=ia64-pc-windows-msvc -mcpu=itanium1 -O2 -verify-machineinstrs < %s -o %t.it1.s
; RUN: llvm-ias -N so %t.it1.s -o %t.it1.obj
; RUN: llc -mtriple=ia64-pc-windows-msvc -mcpu=poulson -O2 -verify-machineinstrs < %s -o %t.poulson.s
; RUN: llvm-ias -N so %t.poulson.s -o %t.poulson.obj
; RUN: llc -mtriple=ia64-pc-windows-msvc -mcpu=itanium2 -O0 -verify-machineinstrs < %s -o %t.o0.s
; RUN: llvm-ias -N so %t.o0.s -o %t.o0.obj
; RUN: llc -mtriple=ia64-pc-windows-msvc -mcpu=itanium2 -O2 -filetype=obj < %s -o %t.direct.obj
; RUN: llvm-readobj --unwind %t.direct.obj | FileCheck %s --check-prefix=UNWIND

; Verify unified IA64VLIWBundlerScheduler invariants:
;   1. 6-wide 2-bundle cycle packing with A-type M<->I slot swapping and hard
;      6-op cap (zero 3-bundle spills / oversized stop groups).
;   2. Subtarget dispersal: Itanium 1 honors strict 2M+2I limits (never
;      co-issuing 4 M-unit loads in one cycle), while Itanium 2/Poulson pack
;      up to 4M+2I (2 int loads + 2 stores / 4 A-in-M + 2 A-in-I).
;   3. 0-cycle cmp -> br same-cycle ordering (compare precedes branch in same
;      stop group).
;   4. SCRA FrameSetup prologue unwind integrity (llvm-readobj --unwind).
;   5. Trailing 16-byte break.m 0 sentinel bundle after function-ending call.
;   6. -O0 strict program-order packing with 0 DVs.
;   7. Mid-bundle stop fusion: .m;mi (0x0A/0x0B) on all subtargets and .mi;i
;      (0x02/0x03) on Itanium 2 while strictly avoiding .mi;i on Poulson.
;   8. Multi-way .mbb branch packing preserving exact B0 -> B1 slot priority.
;   9. Cross-block single-predecessor NOP-slot filling (fallthrough and
;      speculative conditional-branch pure ALU hoisting).

declare void @external_callee(i64)
declare void @external_noreturn(i64) noreturn

; 1. Eight independent A-type operations: on Itanium 2 / Poulson, the first
;    cycle packs 6 A-type ops across two .mmi bundles (4 in M slots, 2 swapped
;    into I slots) and closes with `;;` (never a 3-bundle mega-SG).
define i64 @wide_atype_six_pack(i64 %a, i64 %b, i64 %c, i64 %d,
                                i64 %e, i64 %f, i64 %g, i64 %h) {
; COMMON-LABEL: .proc .wide_atype_six_pack
; IT2:          { .mmi
; IT2-NOT:      nop.
; IT2:          }
; IT2-NEXT:     { .mmi
; IT2-NOT:      nop.
; IT2:          ;;
; IT2:          br.ret.sptk.many b0
; POULSON:      { .mmi
; POULSON-NOT:  nop.
; POULSON:      }
; POULSON-NEXT: { .mmi
; POULSON-NOT:  nop.
; POULSON:      ;;
; POULSON:      br.ret.sptk.many b0
; O0-LABEL:     .proc .wide_atype_six_pack
; O0:           br.ret.sptk.many b0
entry:
  %x0 = add i64 %a, 11
  %x1 = add i64 %b, 13
  %x2 = add i64 %c, 17
  %x3 = add i64 %d, 19
  %x4 = add i64 %e, 23
  %x5 = add i64 %f, 29
  %x6 = add i64 %g, 31
  %x7 = add i64 %h, 37
  %s0 = xor i64 %x0, %x1
  %s1 = xor i64 %x2, %x3
  %s2 = xor i64 %x4, %x5
  %s3 = xor i64 %x6, %x7
  %t0 = add i64 %s0, %s1
  %t1 = add i64 %s2, %s3
  %res = add i64 %t0, %t1
  ret i64 %res
}

; 2. Itanium 1 2M dispersal limit vs Itanium 2 4M dispersal: two independent
;    integer loads + two independent stores co-issue in ONE 2-bundle cycle on
;    Itanium 2 (2M+2M = 4M <= 4), whereas Itanium 1 (max 2M template slots)
;    must split them across a stop bit `;;`.
define i64 @itanium1_2m_dispersal(ptr noalias %p0, ptr noalias %p1,
                                  ptr noalias %p2, ptr noalias %p3,
                                  i64 %v0, i64 %v1) {
; COMMON-LABEL: .proc .itanium1_2m_dispersal
; IT1:          { .mmi
; IT1-NEXT:       {{(ld8|st8)}}
; IT1-NEXT:       {{(ld8|st8)}}
; IT1-NEXT:       nop.i 0 ;;
; IT1-NEXT:     }
; IT1-NEXT:     { .mmi
; IT1-NEXT:       {{(ld8|st8)}}
; IT1-NEXT:       {{(ld8|st8)}}
; IT1:          br.ret.sptk.many b0
; IT2:          { .mmi
; IT2-NEXT:       ld8 r14 = [r32]
; IT2-NEXT:       ld8 r15 = [r33]
; IT2-NEXT:       nop.i 0
; IT2-NEXT:     }
; IT2-NEXT:     { .mmi
; IT2-NEXT:       st8 [r34] = r36
; IT2-NEXT:       st8 [r35] = r37
; IT2-NEXT:       nop.i 0 ;;
; IT2-NEXT:     }
; IT2:          br.ret.sptk.many b0
entry:
  %a = load i64, ptr %p0, align 8
  %b = load i64, ptr %p1, align 8
  store i64 %v0, ptr %p2, align 8
  store i64 %v1, ptr %p3, align 8
  %sum = add i64 %a, %b
  ret i64 %sum
}

; 3. Prologue + cross-branch hoisting & 0-cycle cmp -> br scheduling:
;    post-RA hoisting fills Cycle 0 alongside the 3-op FrameSetup prologue
;    and co-issues `(p) br.cond` + fallthrough `br.call` in `.mbb`.
define i64 @cmp_br_same_cycle(i64 %a, i64 %b, i64 %x, i64 %y) {
; COMMON-LABEL: .proc .cmp_br_same_cycle
; IT2CGP:       .body
; IT2CGP-NEXT:  { .mmi
; IT2CGP-DAG:     cmp.eq
; IT2CGP-DAG:     mov{{[[:space:]]+}}r{{[0-9]+}} = r34
; IT2CGP-DAG:     adds r8 = -3, r35
; IT2CGP:       { .mbb
; IT2CGP:         br.cond
; IT2CGP-NEXT:    br.call
; IT2GP:        .body
; IT2GP-NEXT:   { .mmi
; IT2GP-DAG:      mov{{[[:space:]]+}}r{{[0-9]+}} = r1
; IT2GP-DAG:      cmp.eq
; IT2GP:        br.cond
; POULSON:      .body
; POULSON-NEXT: { .mmi
; POULSON:        cmp.eq
; POULSON:      br.cond
entry:
  %c = icmp eq i64 %a, %b
  br i1 %c, label %then, label %else

then:
  call void @external_callee(i64 %x)
  %r1 = add i64 %x, 5
  ret i64 %r1

else:
  %r2 = sub i64 %y, 3
  ret i64 %r2
}

; 4. Non-leaf function with stack frame and callee-saved register pressure:
;    SCRA prologue unwind directives stay intact and verifiable.
define i64 @scra_frame_unwind(i64 %a, i64 %b) {
; COMMON-LABEL: .proc .scra_frame_unwind
; COMMON:       .prologue
; COMMON:       alloc
; COMMON:       .fframe
; COMMON:       .body
; COMMON:       br.call.sptk.many b0 = .external_callee
; COMMON:       br.ret.sptk.many b0
entry:
  %buf = alloca [16 x i64], align 16
  store i64 %a, ptr %buf, align 8
  call void @external_callee(i64 %b)
  %v = load i64, ptr %buf, align 8
  %sum = add i64 %v, %b
  ret i64 %sum
}

; 5. Function whose last real instruction is a call must emit the trailing
;    16-byte break.m 0 sentinel bundle so return-address unwinding stays inside
;    the function's .pdata range.
define void @trailing_call_sentinel(i64 %x) {
; COMMON-LABEL:   .proc .trailing_call_sentinel
; COMMON:         br.call.sptk.many b0 = .external_noreturn
; SENTINEL:       { .mmi
; SENTINEL-NEXT:    break.m 0
; SENTINEL-NEXT:    nop.m 0
; SENTINEL-NEXT:    nop.i 0 ;;
; SENTINEL-NEXT:  }
; O0-LABEL:       .proc .trailing_call_sentinel
; O0:             br.call.sptk.many b0 = .external_noreturn
; O0:             break.m 0
entry:
  call void @external_noreturn(i64 %x)
  unreachable
}

; 6. Epilogue FrameDestroy SP restore (.restore sp) must never hoist above
;    preceding stack reloads or CSR fills (no red zone on IA-64).
define i64 @epilogue_sp_after_stack_load(i64 %a, i64 %b, i64 %c, i64 %d) {
; COMMON-LABEL: .proc .epilogue_sp_after_stack_load
; COMMON:       .fframe
; COMMON:       ld8
; COMMON:       .restore sp
; COMMON:       adds r12 =
; COMMON:       br.ret.sptk.many b0
entry:
  %slot = alloca [8 x i64], align 16
  store i64 %a, ptr %slot, align 8
  %p1 = getelementptr inbounds [8 x i64], ptr %slot, i64 0, i64 1
  store i64 %b, ptr %p1, align 8
  call void @external_callee(i64 %c)
  %v0 = load i64, ptr %slot, align 8
  %v1 = load i64, ptr %p1, align 8
  %s0 = add i64 %v0, %v1
  %s1 = add i64 %s0, %d
  ret i64 %s1
}

; 7. Inline asm inside a reordered block must preserve live register kill flags
;    under -verify-machineinstrs and reset predicate relations cleanly.
define i64 @inlineasm_reordered_liveness(i64 %a, i64 %b, i64 %c) {
; COMMON-LABEL: .proc .inlineasm_reordered_liveness
; COMMON:       //APP
; COMMON:       //NO_APP
; COMMON:       br.ret.sptk.many b0
entry:
  %x = add i64 %a, 7
  %y = add i64 %b, 9
  %z = add i64 %c, 11
  %asm_out = call i64 asm sideeffect "add $0 = $1, $2", "=r,r,r"(i64 %x, i64 %y)
  %r0 = add i64 %asm_out, %x
  %r1 = add i64 %r0, %z
  ret i64 %r1
}

; 8. Debug value metadata across FrameSetup prologue and post-call region
;    boundaries must never be spliced inside a finalized TargetOpcode::BUNDLE.
define i64 @dbg_value_across_regions(i64 %a, i64 %b) !dbg !6 {
; COMMON-LABEL: .proc .dbg_value_across_regions
; COMMON:       br.call.sptk.many b0 = .external_callee
; COMMON:       br.ret.sptk.many b0
entry:
  #dbg_value(i64 %a, !9, !DIExpression(), !10)
  %t = add i64 %a, %b, !dbg !10
  #dbg_value(i64 %t, !9, !DIExpression(), !10)
  call void @external_callee(i64 %t), !dbg !10
  #dbg_value(i64 %b, !9, !DIExpression(), !10)
  %r = add i64 %t, %b, !dbg !10
  ret i64 %r, !dbg !10
}

; 9. Mid-bundle stop fusion (.m;mi): 1-op M-unit cycle fuses directly with the
;    following 2-op (M/A + I/A) cycle into a zero-NOP .m;mi bundle on both
;    Itanium 2 and Poulson.
define i64 @midstop_mmi_fusion(ptr %p) {
; COMMON-LABEL: .proc .midstop_mmi_fusion
; IT2:          { .mmi
; IT2-NEXT:       ld8 {{.*}} ;;
; IT2-NEXT:       adds
; IT2-NEXT:       extr.u {{.*}} ;;
; IT2-NEXT:     }
; POULSON:      { .mmi
; POULSON-NEXT:   ld8 {{.*}} ;;
; POULSON-NEXT:   adds
; POULSON-NEXT:   extr.u {{.*}} ;;
; POULSON-NEXT: }
entry:
  %v0 = load i64, ptr %p, align 8
  %v1 = add i64 %v0, 7
  %v2 = lshr i64 %v0, 3
  %r = xor i64 %v1, %v2
  ret i64 %r
}

; 10. Mid-bundle stop fusion (.mi;i) + Poulson AvoidEvenMII guard:
;     Itanium 2 fuses a 2-op (M + I) cycle with a 1-op (A/I) cycle via .mi;i,
;     whereas Poulson must NEVER emit .mi;i (AvoidEvenMII = 1).
define i64 @midstop_mii_fusion(ptr %p, i64 %x) {
; COMMON-LABEL: .proc .midstop_mii_fusion
; IT2:          { .mii
; IT2-NEXT:       ld8
; IT2-NEXT:       dep.z {{.*}} ;;
; IT2-NEXT:       add {{.*}} ;;
; IT2-NEXT:     }
; POULSON:      { .mmi
; POULSON-NEXT:   ld8
; POULSON-NEXT:   nop.m 0
; POULSON-NEXT:   dep.z {{.*}} ;;
; POULSON-NEXT: }
; POULSON-NOT:  { .mii
entry:
  %v0 = load i64, ptr %p, align 8
  %sh = shl i64 %x, 5
  %sum = add i64 %v0, %sh
  %fin = lshr i64 %sum, 2
  ret i64 %fin
}

; 11. Multi-way .mbb branch packing with strict B0 -> B1 priority order:
;     the conditional branch MUST precede the unconditional fallback branch
;     in B0 -> B1 slot order inside the same .mbb bundle.
define i64 @multiway_mbb_order(i64 %a, i64 %b, i64 %c, i64 %d, ptr %p) {
; COMMON-LABEL: .proc .multiway_mbb_order
; IT2:          { .mbb
; IT2-NEXT:       {{st8 \[r36\] =|add r|nop\.m 0}}
; IT2-NEXT:       (p{{[0-9]+}}) br.cond.{{dptk|dpnt}}.few [[T1:\$LBB[0-9_]+]]
; IT2-NEXT:       br.cond.sptk.few [[T2:\$LBB[0-9_]+]] ;;
; IT2-NEXT:     }
; POULSON:      { .mbb
; POULSON-NEXT:   {{st8 \[r36\] =|add r|nop\.m 0}}
; POULSON-NEXT:   (p{{[0-9]+}}) br.cond.{{dptk|dpnt}}.few
; POULSON-NEXT:   br.cond.sptk.few
; POULSON-NEXT: }
entry:
  %c0 = icmp eq i64 %a, 0
  br i1 %c0, label %b1, label %b2
b1:
  %v1 = load i64, ptr %p, align 8
  %c1 = icmp eq i64 %v1, %b
  br i1 %c1, label %t1, label %t2
b2:
  %c2 = icmp eq i64 %c, 0
  br i1 %c2, label %b3, label %b4
b3:
  %v3 = add i64 %a, %b
  store i64 %v3, ptr %p, align 8
  %c3 = icmp eq i64 %d, 1
  br i1 %c3, label %t1, label %t2
b4:
  %v4 = sub i64 %a, %b
  store i64 %v4, ptr %p, align 8
  %c4 = icmp eq i64 %d, 2
  br i1 %c4, label %t1, label %t2
t1:
  %r1 = load i64, ptr %p, align 8
  %r1a = add i64 %r1, 100
  ret i64 %r1a
t2:
  %r2 = load i64, ptr %p, align 8
  %r2a = add i64 %r2, 200
  ret i64 %r2a
}

; 12. Cross-block single-predecessor NOP-slot filling (Case B speculative
;     hoist): pure non-trapping GR ALU (`adds r14 = 19, r34`) whose def is dead
;     on `%taken` hoists into `%entry`'s open M1 NOP slot before `(p6) br.cond`
;     (with +constant-gp, or packs into the 6-op prologue carry-over bundle and
;     hoists `%fall`'s `adds r15 = 8, r36` into the branch bundle under default GP).
;     Uses an indirect call in `%fall` so IfConversion leaves the branch intact.
define i64 @pred_nop_fill_spec(i64 %a, i64 %b, i64 %x, i64 %y, ptr %fn) {
; COMMON-LABEL: .proc .pred_nop_fill_spec
; IT2CGP:       .body
; IT2CGP-NEXT:  { .mmb
; IT2CGP-NEXT:    cmp.eq.unc p6, p0 = r32, r33
; IT2CGP-NEXT:    adds r14 = 19, r34
; IT2CGP-NEXT:    (p6) br.cond.dpnt.few
; IT2CGP-NEXT:  }
; IT2GP:        .body
; IT2GP-NEXT:   { .mmi
; IT2GP-DAG:      mov{{[[:space:]]+}}r{{[0-9]+}} = r1
; IT2GP-DAG:      cmp.eq.unc p6, p0 = r32, r33
; IT2GP:          adds r14 = 19, r34 ;;
; IT2GP-NEXT:   }
; IT2GP-NEXT:   { .mmb
; IT2GP-NEXT:     adds r15 = 8, r36
; IT2GP-NEXT:     nop.m 0
; IT2GP-NEXT:     (p6) br.cond.dpnt.few
; IT2GP-NEXT:   }
; POULSON:      .body
; POULSON-NEXT: { .mmi
; POULSON:        cmp.eq.unc p6, p0 = r32, r33
; POULSON:        adds r14 = 19, r34 ;;
; POULSON:      }
; POULSON-NEXT: { .mmb
; POULSON:        adds r15 = 8, r36
; POULSON:        (p6) br.cond.dpnt.few
; POULSON:      }
entry:
  %c = icmp eq i64 %a, %b
  br i1 %c, label %taken, label %fall
fall:
  %s0 = add i64 %x, 19
  %s1 = xor i64 %s0, %y
  call void %fn(i64 %s1)
  ret i64 %s1
taken:
  ret i64 %a
}

; 13. Cross-block single-predecessor NOP-slot filling (Case A fallthrough):
;     post-call fallthrough block packs cleanly with its predecessor's GP
;     restore (`mov r1 = rSave`) into a single `.mmi` bundle (no standalone
;     1-op GP restore bundle).
define i64 @pred_nop_fill_fallthrough(ptr %p, i64 %a) {
; COMMON-LABEL: .proc .pred_nop_fill_fallthrough
; COMMON:       br.call.sptk.many b0 = .external_callee
; IT2GP:        { .mmi
; IT2GP-NEXT:     ld8 r14 = [r32]
; IT2GP-NEXT:     mov r1 =
; IT2GP-NEXT:     mov.ret.sptk b0 =
; IT2GP-NEXT:   }
; COMMON:       br.ret.sptk.many b0
entry:
  call void @external_callee(i64 %a)
  br label %next
next:
  %v = load i64, ptr %p, align 8
  %r = add i64 %v, %a
  ret i64 %r
}

!llvm.dbg.cu = !{!0}
!llvm.module.flags = !{!2, !3}
!0 = distinct !DICompileUnit(language: DW_LANG_C99, file: !1, producer: "test", isOptimized: true, runtimeVersion: 0, emissionKind: FullDebug)
!1 = !DIFile(filename: "test.c", directory: ".")
!2 = !{i32 7, !"Dwarf Version", i32 4}
!3 = !{i32 2, !"Debug Info Version", i32 3}
!4 = !DISubroutineType(types: !5)
!5 = !{!8, !8, !8}
!6 = distinct !DISubprogram(name: "dbg_value_across_regions", scope: !1, file: !1, line: 1, type: !4, scopeLine: 1, spFlags: DISPFlagDefinition | DISPFlagOptimized, unit: !0, retainedNodes: !7)
!7 = !{!9}
!8 = !DIBasicType(name: "long", size: 64, encoding: DW_ATE_signed)
!9 = !DILocalVariable(name: "v", scope: !6, file: !1, line: 2, type: !8)
!10 = !DILocation(line: 2, column: 1, scope: !6)

; UNWIND: UnwindInformation [
; UNWIND:   RuntimeFunction {
; UNWIND:     UnwindInfo {
; UNWIND:       UnwindDescriptors [
; UNWIND:         R1: prologue(rlen=
; UNWIND:         P7: mem_stack_f(
; UNWIND:         R1: body(rlen=
; UNWIND:       ]
; UNWIND:     }
; UNWIND:   }
; UNWIND: ]
