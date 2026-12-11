; RUN: llc -mtriple=ia64-unknown-linux-gnu -mcpu=itanium2 -O2 -verify-machineinstrs < %s | FileCheck %s --check-prefixes=ALL,IT2,ELF
; RUN: llc -mtriple=ia64-unknown-linux-gnu -mcpu=itanium2 -O2 -enable-new-pm -verify-machineinstrs < %s | FileCheck %s --check-prefixes=ALL,IT2,ELF
; RUN: llc -mtriple=ia64-unknown-linux-gnu -mcpu=itanium1 -O2 -verify-machineinstrs < %s | FileCheck %s --check-prefix=ALL
; RUN: llc -mtriple=ia64-unknown-linux-gnu -mcpu=poulson -O2 -verify-machineinstrs < %s | FileCheck %s --check-prefixes=ALL,ELF
; RUN: llc -mtriple=ia64-unknown-linux-gnu -mcpu=itanium2 -O2 -verify-machineinstrs < %s -o %t.elf.s
; RUN: llvm-ias -N so -F ELF64 -X explicit -o %t.elf.o %t.elf.s
; RUN: llvm-readobj --unwind %t.elf.o | FileCheck %s --check-prefix=UNW
; RUN: llc -mtriple=ia64-pc-windows-msvc -mcpu=itanium2 -O2 -verify-machineinstrs < %s | FileCheck %s --check-prefixes=ALL,IT2,WIN
; RUN: llc -mtriple=ia64-pc-windows-msvc -mcpu=itanium2 -O2 -enable-new-pm -verify-machineinstrs < %s | FileCheck %s --check-prefixes=ALL,IT2,WIN
; RUN: llc -mtriple=ia64-pc-windows-msvc -mcpu=itanium1 -O2 -verify-machineinstrs < %s | FileCheck %s --check-prefix=ALL
; RUN: llc -mtriple=ia64-pc-windows-msvc -mcpu=poulson -O2 -verify-machineinstrs < %s | FileCheck %s --check-prefixes=ALL,WIN
; RUN: llc -mtriple=ia64-pc-windows-msvc -mcpu=itanium2 -O2 -verify-machineinstrs < %s -o %t.win.s
; RUN: llvm-ias -N so -F COFF32_PLUS -X explicit -o %t.win.o %t.win.s
; RUN: llvm-readobj --unwind %t.win.o | FileCheck %s --check-prefix=UNW
; RUN: llc -mtriple=ia64-pc-windows-msvc -mcpu=itanium2 -O2 -filetype=obj -verify-machineinstrs < %s | llvm-readobj --unwind - | FileCheck %s --check-prefix=UNW

declare float @llvm.sqrt.f32(float)
declare i64 @ext_callee(i64)
declare i64 @ext_side(i64, i64)

define internal i64 @local_leaf_helper(i64 %x) noinline {
entry:
  %r = add i64 %x, 17
  ret i64 %r
}

; 1. Pre-scheduler expansion of PSEUDO_FDIV_D lets PostMachineScheduler
;    interleave independent integer/memory work inside the Newton-Raphson chain.
; ALL-LABEL: pre_sched_fdiv_d_interleave:
; ALL: frcpa.s0
; ALL: st8 [r{{[0-9]+}}] = r{{[0-9]+}}
; ALL: (p6) fnma.s1
; ALL: fma.d.s0
; ALL: br.ret.sptk.many b0
define double @pre_sched_fdiv_d_interleave(double %a, double %b, ptr %out, i64 %x, i64 %y) {
entry:
  %q = fdiv double %a, %b
  %s1 = add i64 %x, %y
  %s2 = xor i64 %s1, 99
  store i64 %s2, ptr %out, align 8
  ret double %q
}

; 2. Pre-scheduler expansion of PSEUDO_FSQRT_S cleanly schedules frsqrta.s0,
;    setf.exp, Goldschmidt fma.s1, and final fma.s.s0 alongside integer ops.
; ALL-LABEL: pre_sched_fsqrt_s_interleave:
; ALL: frsqrta.s0
; ALL: setf.exp
; ALL: (p6) fma.s1
; ALL: st8 [r{{[0-9]+}}] = r{{[0-9]+}}
; ALL: fma.s.s0
; ALL: br.ret.sptk.many b0
define float @pre_sched_fsqrt_s_interleave(float %a, ptr %out, i64 %x) {
entry:
  %r = call float @llvm.sqrt.f32(float %a)
  %v = add i64 %x, 41
  store i64 %v, ptr %out, align 8
  ret float %r
}

; 3. Pre-scheduler expansion of PSEUDO_BR_IND lowers switch jump tables cleanly
;    to mov b6 + br.cond.sptk.few b6 across Legacy PM, NPM, Itanium 1/2, and Poulson.
; ALL-LABEL: pre_sched_br_ind_jumptable:
; ALL: mov b6 = r{{[0-9]+}}
; ALL: br.cond.sptk.few b6
define i64 @pre_sched_br_ind_jumptable(i64 %k, i64 %x) {
entry:
  switch i64 %k, label %def [
    i64 0, label %c0
    i64 1, label %c1
    i64 2, label %c2
    i64 3, label %c3
    i64 4, label %c4
    i64 5, label %c5
  ]
c0:
  %r0 = add i64 %x, 3
  ret i64 %r0
c1:
  %r1 = mul i64 %x, 5
  ret i64 %r1
c2:
  %r2 = xor i64 %x, 11
  ret i64 %r2
c3:
  %r3 = sub i64 %x, 7
  ret i64 %r3
c4:
  %r4 = shl i64 %x, 2
  ret i64 %r4
c5:
  %r5 = or i64 %x, 13
  ret i64 %r5
def:
  ret i64 0
}

; 4. Zero-NOP `.mib` epilogue ordering: `mov.ret b0` is emitted before
;    `adds r12 = FrameSize, r12` so `[adds r12 | mov.i ar.pfs | br.ret]` packs
;    into one 0-NOP `.mib` bundle with valid `.restore sp` unwind metadata.
; IT2-LABEL: epilogue_zero_nop_mib:
; IT2: mov.ret.sptk b0 = r{{[0-9]+}}
; IT2: { .mib
; IT2: adds r12 = {{[0-9]+}}, r12
; IT2-NEXT: mov.i ar.pfs = r{{[0-9]+}}
; IT2-NEXT: br.ret.sptk.many b0 ;;
define i64 @epilogue_zero_nop_mib(i64 %x) {
entry:
  %buf = alloca [16 x i64], align 16
  store volatile i64 %x, ptr %buf, align 8
  %c = call i64 @ext_callee(i64 %x)
  ret i64 %c
}

; 5a. Internal-call-only GP save elision: calling only a non-interposable
;     same-module function does not save or restore r1 (gp).
; ELF-LABEL: internal_call_elides_gp_save:
; ELF-NOT: mov{{[ \t]+}}r{{[0-9]+}} = r1
; ELF: br.call.sptk.many b0 = local_leaf_helper
; ELF-NOT: mov{{[ \t]+}}r1 = r{{[0-9]+}}
; ELF: br.ret.sptk.many b0
; WIN-LABEL: .internal_call_elides_gp_save:
; WIN-NOT: mov{{[ \t]+}}r{{[0-9]+}} = r1
; WIN: br.call.sptk.many b0 = .local_leaf_helper
; WIN-NOT: mov{{[ \t]+}}r1 = r{{[0-9]+}}
; WIN: br.ret.sptk.many b0
define i64 @internal_call_elides_gp_save(i64 %a, i64 %b) {
entry:
  %c = call i64 @local_leaf_helper(i64 %a)
  %r = add i64 %c, %b
  ret i64 %r
}

; 5b. External call MUST preserve GP save/restore on both ELF and WinCOFF.
; ELF-LABEL: external_call_preserves_gp_save:
; ELF: mov{{[ \t]+}}r{{[0-9]+}} = r1
; ELF: br.call.sptk.many b0 = ext_callee
; ELF: mov{{[ \t]+}}r1 = r{{[0-9]+}}
; ELF: br.call.sptk.many b0 = ext_side
; WIN-LABEL: .external_call_preserves_gp_save:
; WIN: mov{{[ \t]+}}r{{[0-9]+}} = r1
; WIN: br.call.sptk.many b0 = .ext_callee
; WIN: mov{{[ \t]+}}r1 = r{{[0-9]+}}
; WIN: br.call.sptk.many b0 = .ext_side
define i64 @external_call_preserves_gp_save(i64 %a, i64 %b) {
entry:
  %c1 = call i64 @ext_callee(i64 %a)
  %c2 = call i64 @ext_side(i64 %c1, i64 %b)
  ret i64 %c2
}

declare i64 @ext_zero()

; 6. Broadened `.mbb` fallthrough `br.cond | br.call` fusion even when a
;    caller-saved register (`r8` / scratch) is live on the taken branch edge.
; IT2-LABEL: mbb_fallthrough_cond_call:
; IT2: { .mbb
; IT2: br.cond.
; IT2-NEXT: br.call.sptk.many b0 =
; IT2: br.ret.sptk.many b0
define i64 @mbb_fallthrough_cond_call(i64 %a, i64 %b, ptr %p) {
entry:
  %x = call i64 @ext_callee(i64 %a)
  %v = load volatile i64, ptr %p, align 8
  %c = icmp eq i64 %v, 0
  br i1 %c, label %taken, label %do_call, !prof !0

do_call:
  %r = call i64 @ext_zero()
  %sum = add i64 %r, %x
  ret i64 %sum

taken:
  %t = add i64 %x, %v
  %t2 = xor i64 %t, %b
  ret i64 %t2
}

; 7. Widened GP-restore sinking + cross-group balance on a merge successor.
; ALL-LABEL: gp_restore_sink_merge:
; ALL: br.call.sptk.many b0 =
; ALL: mov{{[ \t]+}}r1 = r{{[0-9]+}}
; ALL: br.ret.sptk.many b0
define i64 @gp_restore_sink_merge(i1 %cond, i64 %a, i64 %b, ptr %p1, ptr %p2) {
entry:
  br i1 %cond, label %call_path, label %other_path

call_path:
  %c = call i64 @ext_callee(i64 %a)
  br label %merge

other_path:
  %d = call i64 @ext_callee(i64 %b)
  br label %merge

merge:
  %phi = phi i64 [ %c, %call_path ], [ %d, %other_path ]
  %l1 = load i64, ptr %p1, align 8
  %l2 = load i64, ptr %p2, align 8
  %s1 = add i64 %l1, %l2
  %s2 = add i64 %s1, %phi
  %r = call i64 @ext_callee(i64 %s2)
  ret i64 %r
}

; UNW: UnwindInformation

!0 = !{!"branch_weights", i32 1, i32 99}
