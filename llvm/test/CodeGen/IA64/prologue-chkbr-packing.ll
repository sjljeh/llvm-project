; RUN: llc -mtriple=ia64-pc-windows-msvc -mcpu=itanium2 -O2 -verify-machineinstrs < %s \
; RUN:   | FileCheck %s --check-prefixes=CHECK,WIN
; RUN: llc -mtriple=ia64-pc-windows-msvc -mcpu=itanium2 -O2 -enable-new-pm -verify-machineinstrs < %s \
; RUN:   | FileCheck %s --check-prefixes=CHECK,WIN
; RUN: llc -mtriple=ia64-unknown-linux-gnu -mcpu=itanium2 -O2 -verify-machineinstrs < %s \
; RUN:   | FileCheck %s --check-prefixes=CHECK,ELF
; RUN: llc -mtriple=ia64-unknown-linux-gnu -mcpu=itanium2 -O2 -enable-new-pm -verify-machineinstrs < %s \
; RUN:   | FileCheck %s --check-prefixes=CHECK,ELF
; RUN: llc -mtriple=ia64-pc-windows-msvc -mcpu=itanium2 -O2 -verify-machineinstrs < %s -o %t.win.s
; RUN: llvm-ias -N so -F COFF32_PLUS %t.win.s -o %t.win.obj
; RUN: llvm-readobj --unwind %t.win.obj | FileCheck %s --check-prefix=UNWIND-WIN
; RUN: llc -mtriple=ia64-unknown-linux-gnu -mcpu=itanium2 -O2 -verify-machineinstrs < %s -o %t.elf.s
; RUN: llvm-mc -triple=ia64-unknown-linux-gnu -filetype=obj %t.elf.s -o %t.elf.obj
; RUN: llvm-readobj --unwind %t.elf.obj | FileCheck %s --check-prefix=UNWIND-ELF

; Verify Commit 14:
;  - Single-cycle chk.s + cmp + br.cond co-issue with cold recovery stub
;    replaying [ld ;; ... cmp | (p) br.cond Target | br.cond.sptk Resume]
;  - SCRA-exact interleaved prologue/body 6-op entry cycles (alloc + body loads +
;    mov rp + adds r12 + mov pr) with exact per-slot `when` offsets in .xdata /
;    .IA_64.unwind_info
;  - Early mov.ret b0 scheduling overlapping body ops + packed epilogue with exact
;    .restore sp unwind descriptors
;  - Negative safety: __chkstk never interleaved with body ops, CSR spills never
;    above `adds r12 = -N`, `adds r12 = +N`/`mov r12` never above stack fills,
;    and br.call / br.ctop never replayed in chk.s cold recovery stubs.

; UNWIND-WIN:      UnwindInformation [
; UNWIND-WIN:        StartAddress: .text$zy+0x0
; UNWIND-WIN:        R1: prologue(rlen=0)
; UNWIND-WIN:      RuntimeFunction {
; UNWIND-WIN:        StartAddress: .text+0xC0
; UNWIND-WIN:        R1: prologue(rlen=9)
; UNWIND-WIN:        P7: pfs_when(t=0)
; UNWIND-WIN:        P7: preds_when(t=2)
; UNWIND-WIN:        P7: mem_stack_f(t=4, size=2 [32B])
; UNWIND-WIN:        P7: rp_when(t=8)
; UNWIND-WIN:        B2: epilogue(t={{[12]}}, ecount=0)
; UNWIND-WIN:      RuntimeFunction {
; UNWIND-WIN:        R1: prologue(rlen=3)
; UNWIND-WIN:        P7: pfs_when(t=0)
; UNWIND-WIN:        P7: mem_stack_f(t=1, size=2 [32B])
; UNWIND-WIN:        P7: rp_when(t=2)
; UNWIND-WIN:        B2: epilogue(t={{[12]}}, ecount=0)
; UNWIND-WIN:      RuntimeFunction {
; UNWIND-WIN:        P7: mem_stack_f(t=13, size=602 [9632B])
; UNWIND-WIN:      RuntimeFunction {
; UNWIND-WIN:        P7: mem_stack_v(t=3)
; UNWIND-WIN:        P7: spill_base(pspoff=4)
; UNWIND-WIN:        P6: gr_mem(grmask=[r7])
; UNWIND-WIN-NOT:    X1:

; UNWIND-ELF:      UnwindInformation {
; UNWIND-ELF:        Entry {
; UNWIND-ELF:          StartAddress: .text+0xC0
; UNWIND-ELF:          R1: prologue(rlen=9)
; UNWIND-ELF:          P7: pfs_when(t=0)
; UNWIND-ELF:          P7: preds_when(t=2)
; UNWIND-ELF:          P7: mem_stack_f(t=4, size=2 [32B])
; UNWIND-ELF:          P7: rp_when(t=8)
; UNWIND-ELF:          B2: epilogue(t={{[12]}}, ecount=0)
; UNWIND-ELF:        Entry {
; UNWIND-ELF:          R1: prologue(rlen=3)
; UNWIND-ELF:          P7: pfs_when(t=0)
; UNWIND-ELF:          P7: mem_stack_f(t=1, size=2 [32B])
; UNWIND-ELF:          P7: rp_when(t=2)
; UNWIND-ELF:          B2: epilogue(t={{[12]}}, ecount=0)
; UNWIND-ELF:        Entry {
; UNWIND-ELF:          P7: mem_stack_v(t=3)
; UNWIND-ELF:          X1: spill_psprel(reg=r7, t=7, pspoff=6)
; UNWIND-ELF:        Entry {
; UNWIND-ELF:          StartAddress: .text.cold+0x0
; UNWIND-ELF:          R1: prologue(rlen=0)

declare i64 @ext_fn(i64, i64)
declare void @ext_void(ptr)

; 1. Single-cycle front-loaded chk.s + cmp + (p) br.cond co-issue with compact
;    Resume-at-Bundle-0 cold recovery stub (`ld8 ;; br.cond.sptk.many $Lchk_res`,
;    zero tail-op replay).
define i64 @chk_cmp_br_single_cycle(ptr %p, ptr %out, i64 %a, i64 %b, i64 %c) nounwind {
; WIN-LABEL: .proc .chk_cmp_br_single_cycle
; ELF-LABEL: .proc chk_cmp_br_single_cycle
; CHECK:     ld8.s
; CHECK:     [[RES:[\.\$]Lchk_res[0-9]+]]:
; CHECK:     chk.s.{{[mi]}} [[VREG:r[0-9]+]], [[REC:[\.\$]Lchk_rec[0-9]+]]
; CHECK-NOT: ;;
; CHECK:     cmp.eq.unc
; CHECK-NOT: ;;
; CHECK:     br.cond.
; CHECK:     [[REC]]:
; CHECK:     { .mmb
; CHECK:       ld8 [[VREG]] =
; CHECK:       nop.m 0
; CHECK:       br.cond.sptk.many [[RES]] ;;
; CHECK:     }
entry:
  %g = icmp eq i64 %a, 0
  br i1 %g, label %cold, label %hot, !prof !0

hot:
  %v = load i64, ptr %p, align 8
  %k = icmp eq i64 %v, 91
  br i1 %k, label %hit, label %miss, !prof !1

hit:
  %r1 = call i64 @ext_fn(i64 %b, i64 %c)
  store i64 %r1, ptr %out, align 8
  ret i64 %r1

miss:
  %r2 = sub i64 %v, %b
  ret i64 %r2

cold:
  %r3 = call i64 @ext_fn(i64 %a, i64 %b)
  ret i64 %r3
}

; 2. Interleaved prologue/body 6-op entry cycle: `alloc` + body `ld8` +
;    `mov rp = b0` + body `ld8` + `adds r12` + `mov rSave = r1` pack into a
;    6-op Cycle 0 (no `;;` after Bundle 0!), and `mov pr` packs cleanly with
;    exact SCRA `.prologue` / `.save` per-slot `when` offsets.
define i64 @interleaved_prologue_pr_rp(ptr %p0, ptr %p1, ptr %out, i64 %a, i64 %b) nounwind {
; WIN-LABEL: .proc .interleaved_prologue_pr_rp
; ELF-LABEL: .proc interleaved_prologue_pr_rp
; CHECK:     .prologue
; CHECK:     .save ar.pfs,
; CHECK-NEXT: { .mmi
; CHECK-NEXT:   alloc
; CHECK:        ld8
; CHECK:      .save pr,
; CHECK-NEXT:   mov r{{[0-9]+}} = pr
; CHECK-NOT: ;;
; CHECK:      }
; CHECK-NEXT: { .mmi
; CHECK-DAG:    ld8
; CHECK-DAG:    .fframe
; CHECK:      { .mmi
; CHECK:      .save rp,
; CHECK-NEXT:   mov r{{[0-9]+}} = b0 ;;
; CHECK:     .body
; CHECK:     br.call.sptk.many b0 =
; CHECK:     br.ret.sptk.many b0
entry:
  %v0 = load i64, ptr %p0, align 8
  %v1 = load i64, ptr %p1, align 8
  %c0 = icmp eq i64 %v0, %a
  %pre = select i1 %c0, i64 %v1, i64 %b
  store i64 %pre, ptr %out, align 8
  %r0 = call i64 @ext_fn(i64 %v0, i64 %v1)
  %s0 = select i1 %c0, i64 %r0, i64 %a
  %res = add i64 %s0, %v0
  ret i64 %res
}

; 3. Early `mov.ret.sptk b0` overlaps return-block body ops so `adds r12`,
;    `mov.i ar.pfs`, and `br.ret` pack cleanly with exact `.restore sp` unwind.
define i64 @early_ret_epilogue_pack(ptr %p0, ptr %p1, i64 %x, i64 %y) nounwind {
; WIN-LABEL: .proc .early_ret_epilogue_pack
; ELF-LABEL: .proc early_ret_epilogue_pack
; CHECK:     br.call.sptk.many b0 =
; CHECK:     mov.ret.sptk{{[[:space:]]+}}b0 =
; CHECK:     mov.i ar.pfs =
; CHECK:     .restore sp
; CHECK:     adds r12 =
; CHECK:     br.ret.sptk.many b0
entry:
  %c = call i64 @ext_fn(i64 %x, i64 %y)
  %a = load i64, ptr %p0, align 8
  %b = load i64, ptr %p1, align 8
  %m = add i64 %a, %b
  %s = xor i64 %m, %c
  %t = add i64 %s, %x
  %u = sub i64 %t, %y
  ret i64 %u
}

; 4. Negative safety: Windows >8 KB stack frame `__chkstk` probe stays strictly
;    in the prologue before `adds r12` and is never interleaved with body ops.
define i64 @neg_chkstk_never_interleaved(ptr %p, i64 %x) nounwind {
; WIN-LABEL: .proc .neg_chkstk_never_interleaved
; ELF-LABEL: .proc neg_chkstk_never_interleaved
; WIN:       .prologue
; WIN:       alloc
; WIN-NOT:   ld8
; WIN:       .__chkstk
; WIN:       .fframe
; WIN:       add r12 = r12, r26
; WIN:       .body
; CHECK:     br.ret.sptk.many b0
entry:
  %buf = alloca [1200 x i64], align 16
  %v = load i64, ptr %p, align 8
  %s = add i64 %v, %x
  store i64 %s, ptr %buf, align 8
  call void @ext_void(ptr %buf)
  %out = load i64, ptr %buf, align 8
  ret i64 %out
}

; 5. Negative safety: CSR spills (`st8.spill`) never reorder above `adds r12 = -N`,
;    and `.restore sp` (`mov r12 =` / `adds r12 =`) never reorders above CSR fills.
define i64 @neg_csr_spill_and_restore_order(ptr %p0, i64 %n) nounwind {
; WIN-LABEL: .proc .neg_csr_spill_and_restore_order
; ELF-LABEL: .proc neg_csr_spill_and_restore_order
; CHECK:     .prologue
; CHECK:     .vframe
; CHECK:     adds r12 = -
; CHECK:     st8.spill
; CHECK:     .body
; CHECK:     ld8.fill
; CHECK:     .restore sp
; CHECK:     {{(mov|adds)}} r12 =
; CHECK:     br.ret.sptk.many b0
entry:
  %dyn = alloca i64, i64 %n, align 16
  %v = load i64, ptr %p0, align 8
  store i64 %v, ptr %dyn, align 8
  call void @ext_void(ptr %dyn)
  %r = load i64, ptr %dyn, align 8
  ret i64 %r
}

; 6. Negative safety: `br.call` is NEVER replayed inside a `chk.s` cold recovery
;    stub (`.text$zy` / `.text.cold` contains only reload + replay ALU + resume).
define i64 @neg_chk_never_replays_call(ptr %p, i64 %a, i64 %b) nounwind {
; WIN-LABEL: .proc .neg_chk_never_replays_call
; ELF-LABEL: .proc neg_chk_never_replays_call
; CHECK:     ld8.s
; CHECK:     chk.s.
; CHECK:     br.call.sptk.many b0 =
; CHECK:     {{[\.\$]}}Lchk_rec
; CHECK-NOT: br.call
; CHECK:     br.cond.sptk.many {{[\.\$]}}Lchk_res
entry:
  %g = icmp eq i64 %a, 0
  br i1 %g, label %cold, label %hot, !prof !0

hot:
  %v = load i64, ptr %p, align 8
  %r = call i64 @ext_fn(i64 %v, i64 %b)
  ret i64 %r

cold:
  ret i64 %b
}

; 7. Negative safety: counted modulo/cloop branches (`br.ctop` / `br.cloop`) are
;    NEVER replayed inside a `chk.s` cold recovery stub.
define i64 @neg_chk_never_replays_ctop(ptr %arr, ptr %flags, i64 %n) nounwind {
; WIN-LABEL: .proc .neg_chk_never_replays_ctop
; ELF-LABEL: .proc neg_chk_never_replays_ctop
; CHECK-NOT: br.ctop.sptk.many {{[\.\$]}}Lchk_res
; CHECK-NOT: br.cloop.sptk.many {{[\.\$]}}Lchk_res
; CHECK:     br.ret.sptk.many b0
entry:
  %c0 = icmp sgt i64 %n, 0
  br i1 %c0, label %loop, label %exit

loop:
  %i = phi i64 [ 0, %entry ], [ %inc, %latch ]
  %sum = phi i64 [ 0, %entry ], [ %sum.next, %latch ]
  %fp = getelementptr inbounds i64, ptr %flags, i64 %i
  %fl = load i64, ptr %fp, align 8
  %nz = icmp ne i64 %fl, 0
  br i1 %nz, label %take, label %latch, !prof !0

take:
  %ap = getelementptr inbounds i64, ptr %arr, i64 %i
  %v = load i64, ptr %ap, align 8
  %s1 = add i64 %sum, %v
  br label %latch

latch:
  %sum.next = phi i64 [ %sum, %loop ], [ %s1, %take ]
  %inc = add nuw nsw i64 %i, 1
  %done = icmp eq i64 %inc, %n
  br i1 %done, label %exit, label %loop

exit:
  %res = phi i64 [ 0, %entry ], [ %sum.next, %latch ]
  ret i64 %res
}

!0 = !{!"branch_weights", i32 1, i32 1000}
!1 = !{!"branch_weights", i32 1, i32 99}
