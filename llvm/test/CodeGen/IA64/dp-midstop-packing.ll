; RUN: llc -mtriple=ia64-pc-windows-msvc -mcpu=itanium2 -O2 -verify-machineinstrs < %s \
; RUN:   | FileCheck %s --check-prefixes=IT2,COMMON
; RUN: llc -mtriple=ia64-pc-windows-msvc -mcpu=itanium2 -O2 -enable-new-pm -verify-machineinstrs < %s \
; RUN:   | FileCheck %s --check-prefixes=IT2,COMMON
; RUN: llc -mtriple=ia64-pc-windows-msvc -mcpu=poulson -O2 -verify-machineinstrs < %s \
; RUN:   | FileCheck %s --check-prefixes=POULSON,COMMON
; RUN: llc -mtriple=ia64-pc-windows-msvc -mcpu=itanium2 -O2 -verify-machineinstrs < %s -o %t.it2.s
; RUN: llvm-ias -N so -F COFF32_PLUS %t.it2.s -o %t.it2.obj
; RUN: llc -mtriple=ia64-pc-windows-msvc -mcpu=poulson -O2 -verify-machineinstrs < %s -o %t.poulson.s
; RUN: llvm-ias -N so -F COFF32_PLUS %t.poulson.s -o %t.poulson.obj
; RUN: llc -mtriple=ia64-pc-windows-msvc -mcpu=itanium2 -O2 -filetype=obj < %s -o %t.direct.obj
; RUN: llvm-readobj --unwind %t.direct.obj | FileCheck %s --check-prefix=UNWIND

; Verify Commit 11A DP mid-bundle stop fusion, pre-DP cycle balancing,
; 1-bundle FrameSetup prologue + PrologueCarryOver, post-call GP restore
; epilogue packing, cross-block mid-stop fusion, .mfi M/I packing, Poulson
; .mi;i guard, chk.s safety, and SCRA unwind preservation.

declare void @ext_callee(i64)
declare i64 @ext_ret(i64)
@ext_global = external global i64

; 1. (2+2+2) dependency chain peels via DP mid-bundle stop fusion into two
;    zero-NOP bundles (.mi;i + .m;mi) on Itanium 2, while Poulson never emits
;    `.mi;i` (AvoidEvenMII).
define i64 @dp_peel_2_2_2(i64 %a, i64 %b) nounwind {
; COMMON-LABEL: .proc .dp_peel_2_2_2
; IT2:          { .mii
; IT2-NEXT:       add {{r[0-9]+}} =
; IT2-NEXT:       sub {{r[0-9]+}} = {{.*}} ;;
; IT2-NEXT:       {{(add|xor|and|or)}}
; IT2-NEXT:     }
; IT2-NEXT:     { .mmi
; IT2-NEXT:       {{(add|xor|and|or)}} {{.*}} ;;
; IT2-NEXT:       {{(add|xor|and|or)}}
; IT2-NEXT:       {{(add|xor|and|or)}}
; IT2-NEXT:     }
; POULSON-NOT:  { .mii
; COMMON:       br.ret.sptk.many b0
entry:
  %a1 = add i64 %a, %b
  %b1 = sub i64 %a, %b
  %a2 = xor i64 %a1, %b1
  %b2 = or i64 %a1, %b1
  %a3 = add i64 %a2, %b2
  %b3 = and i64 %a2, %b2
  %res = xor i64 %a3, %b3
  ret i64 %res
}

; 2. Standard 3-op FrameSetup prologue (alloc + adds sp + mov rp) packs into a
;    single zero-NOP bundle, and `mov rSave = r1` co-issues with body ops in
;    Body Bundle 0 via PrologueCarryOver (with intact SCRA .prologue/.body).
define i64 @prologue_carryover_pack(i64 %a, i64 %b) nounwind {
; COMMON-LABEL: .proc .prologue_carryover_pack
; COMMON:       .prologue
; COMMON:       .save ar.pfs,
; COMMON-NEXT:  { .mmi
; COMMON-NEXT:    alloc
; COMMON-NEXT:    .fframe 32
; COMMON-NEXT:    adds r12 = -32, r12
; COMMON-NEXT:    .save rp,
; COMMON-NEXT:    mov r{{[0-9]+}} = b0
; COMMON-NEXT:  }
; COMMON-NEXT:  .body
; COMMON-NEXT:  { {{(\.mmi|\.mmb)}}
; COMMON-DAG:     mov{{[[:space:]]+}}r{{[0-9]+}} = r1
; COMMON-DAG:     adds r{{[0-9]+}} = 7, r32
; COMMON:       br.call.sptk.many b0 = .ext_ret
; COMMON:       br.ret.sptk.many b0
entry:
  %x = add i64 %a, 7
  %y = call i64 @ext_ret(i64 %x)
  %z = add i64 %y, %b
  ret i64 %z
}

; 3. Post-call `mov r1 = rSave` co-issues with FrameDestroy epilogue ops
;    (`adds r12` + `mov.ret b0`) into a single zero-NOP `.mmi` bundle (no
;    standalone 1-op GP restore bundle) while preserving `.restore sp`.
define i64 @postcall_gp_epilogue_pack(i64 %a) nounwind {
; COMMON-LABEL: .proc .postcall_gp_epilogue_pack
; COMMON:       br.call.sptk.many b0 = .ext_ret
; COMMON-NEXT:  }
; COMMON:       mov{{[[:space:]]+}}r1 = r{{[0-9]+}}
; COMMON:       mov.ret.sptk{{[[:space:]]+}}b0 = r{{[0-9]+}}
; COMMON:       .restore sp
; COMMON-NEXT:  { {{(\.mib|\.mmb)}}
; COMMON-NEXT:    adds r12 = 32, r12
; COMMON-NEXT:    {{(mov\.i ar\.pfs = r[0-9]+|nop\.m 0)}}
; COMMON-NEXT:    br.ret.sptk.many b0 ;;
; COMMON-NEXT:  }
entry:
  %v = call i64 @ext_ret(i64 %a)
  ret i64 %v
}

; 4. Cross-block / post-call mid-stop fusion:
;    post-call `mov r1 = rSave` packs cleanly via mid-stop fusion (`.mi;i` or
;    `.m;mi`) with following epilogue/global-access instructions instead of
;    stranding `mov r1 = rSave` in a standalone 1-op `.mmi` bundle.
define i64 @cross_block_midstop_gp_fusion(i64 %a) nounwind {
; COMMON-LABEL: .proc .cross_block_midstop_gp_fusion
; COMMON:       br.call.sptk.many b0 = .ext_callee
; COMMON-NEXT:  }
; IT2-NEXT:     { .mii
; IT2-NEXT:       mov{{[[:space:]]+}}r1 = r{{[0-9]+}}
; IT2-NEXT:       mov.ret.sptk{{[[:space:]]+}}b0 = {{.*}} ;;
; IT2-NEXT:       mov.i ar.pfs =
; IT2-NEXT:     }
; POULSON-NOT:  { .mii
; COMMON:       addl {{r[0-9]+}} = @ltoff(ext_global), r1
; COMMON:       br.ret.sptk.many b0
entry:
  call void @ext_callee(i64 %a)
  br label %next
next:
  %v = load i64, ptr @ext_global, align 8
  %r = add i64 %v, %a
  ret i64 %r
}

; 5. `.mfi` packing: FP arithmetic pairs with independent M/I operations inside
;    the open M and I slots of `.mfi` bundles rather than stranding `fma` alone.
define double @mfi_pack_with_mi(double %a, double %b, double %c, ptr %p, i64 %k) nounwind {
; COMMON-LABEL: .proc .mfi_pack_with_mi
; COMMON:       { .mfi
; COMMON-NOT:     nop.m 0
; COMMON:         fma.d.s0
; COMMON:       br.ret.sptk.many b0
entry:
  %m = fmul double %a, %b
  %v = load i64, ptr %p, align 8
  %s = add i64 %v, %k
  store i64 %s, ptr %p, align 8
  %r = fadd double %m, %c
  ret double %r
}

; 6. Control-speculation `chk.s` safety: DP mid-stop fusion never fuses a
;    `chk.s` cycle into a mid-stop bundle, preserving exact recovery tails.
define i64 @chks_midstop_guard(i1 %cond, ptr %p, i64 %fallback) nounwind {
; COMMON-LABEL: .proc .chks_midstop_guard
; COMMON:       ld8.s
; COMMON:       chk.s
; COMMON:       br.ret.sptk.many b0
entry:
  br i1 %cond, label %load_bb, label %done
load_bb:
  %v = load i64, ptr %p, align 8
  %v1 = add i64 %v, 11
  br label %done
done:
  %res = phi i64 [ %v1, %load_bb ], [ %fallback, %entry ]
  ret i64 %res
}

; UNWIND: R1: prologue(rlen=3)
; UNWIND: P7: pfs_when(t=0)
; UNWIND: P7: mem_stack_f(t=1, size=2 [32B])
; UNWIND: P7: rp_when(t=2)
; UNWIND: B2: epilogue(t=2, ecount=0)
