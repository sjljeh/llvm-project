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

; Verify Commit 13:
;  - Pure-SSA sibling-path instruction merging (ALU + non-aliased loads)
;  - Short-block hoisting & early-return constant hoisting into branch blocks
;  - Pre-RA selective superblock tail duplication (respecting minsize/-Oz)
;  - Expanded intra-block data speculation (IntraIntMinSep=1, distinct indexed
;    arrays a[i] vs b[i], rejecting identical-slot collisions)
;  - Loop-focused post-inc load selection (parallel straight-line struct reads
;    vs post-inc loop induction loads)

; UNWIND-WIN: UnwindInformation [
; UNWIND-ELF: UnwindInformation {

declare void @ext_a(i64)
declare void @ext_b(i64)
declare i64 @ext_ret(i64)

; 1. Sibling-path pure ALU merging: identical shladd in both then/else arms is
;    merged and hoisted into entry before the branch, leaving only ONE shladd.
define i64 @sibling_merge_alu(i64 %cond, i64 %x, i64 %y) {
; WIN-LABEL:   .proc .sibling_merge_alu
; ELF-LABEL:   .proc sibling_merge_alu
; CHECK:       shladd {{r[0-9]+}} = r33, 2, r34
; CHECK:       br.cond
; CHECK-NOT:   shladd
; CHECK:       br.ret.sptk.many b0
entry:
  %c = icmp ne i64 %cond, 0
  br i1 %c, label %then, label %else

then:
  %s1 = shl i64 %x, 2
  %a1 = add i64 %s1, %y
  call void @ext_a(i64 %a1)
  %r1 = add i64 %a1, 7
  ret i64 %r1

else:
  %s2 = shl i64 %x, 2
  %a2 = add i64 %s2, %y
  call void @ext_b(i64 %a2)
  %r2 = xor i64 %a2, 13
  ret i64 %r2
}

; 2. Sibling-path identical load merging: identical leading load from [p] in
;    both arms executes on 100% of paths -> merged into a single ld8 in entry.
define i64 @sibling_merge_load(i64 %cond, ptr %p) {
; WIN-LABEL:   .proc .sibling_merge_load
; ELF-LABEL:   .proc sibling_merge_load
; CHECK:       ld8 {{r[0-9]+}} = [r33]
; CHECK:       br.cond
; CHECK-NOT:   ld8
; CHECK:       br.ret.sptk.many b0
entry:
  %c = icmp ne i64 %cond, 0
  br i1 %c, label %then, label %else

then:
  %v1 = load i64, ptr %p, align 8
  call void @ext_a(i64 %v1)
  %r1 = add i64 %v1, 1
  ret i64 %r1

else:
  %v2 = load i64, ptr %p, align 8
  call void @ext_b(i64 %v2)
  %r2 = add i64 %v2, 2
  ret i64 %r2
}

; 3. Short-block hoisting: 1-cycle cmp+br.cond block hoists early-return error
;    constant and dependent speculative load chain directly into the guard block.
define i64 @short_block_early_ret_const(ptr %p) {
; WIN-LABEL:   .proc .short_block_early_ret_const
; ELF-LABEL:   .proc short_block_early_ret_const
; CHECK:       adds [[ADDR:r[0-9]+]] = 16, r32
; CHECK-DAG:   ld8.s [[SVAL:r[0-9]+]] = [[[ADDR]]]
; CHECK-DAG:   adds r8 = 8, r0
; CHECK:       chk.s
; CHECK:       br.ret.sptk.many b0
entry:
  %isnull = icmp eq ptr %p, null
  br i1 %isnull, label %err, label %ok, !prof !0

err:
  ret i64 8

ok:
  %gep = getelementptr inbounds i8, ptr %p, i64 16
  %val = load i64, ptr %gep, align 8
  %res = call i64 @ext_ret(i64 %val)
  ret i64 %res
}

; 4. Pre-RA superblock tail duplication: small true-diamond fallthrough join
;    block is duplicated into both predecessors pre-RA, duplicating the join
;    load into both arms and removing the merge barrier.
define i64 @superblock_taildup_diamond(i64 %c1, i64 %c2, ptr %p, ptr %q) {
; WIN-LABEL:   .proc .superblock_taildup_diamond
; ELF-LABEL:   .proc superblock_taildup_diamond
; CHECK:       ld8
; CHECK:       ld8
; CHECK:       br.ret.sptk.many b0
entry:
  %cmp1 = icmp ne i64 %c1, 0
  br i1 %cmp1, label %armA, label %armB

armA:
  call void @ext_a(i64 %c2)
  br label %join

armB:
  call void @ext_b(i64 %c2)
  br label %join

join:
  %ptr = phi ptr [ %p, %armA ], [ %q, %armB ]
  %v = load i64, ptr %ptr, align 8
  %cmp2 = icmp eq i64 %v, 0
  br i1 %cmp2, label %exit0, label %exit1

exit0:
  ret i64 0

exit1:
  %out = add i64 %v, %c2
  ret i64 %out
}

; 5. Expanded intra-block data speculation: distinct indexed arrays a[i] vs b[i]
;    with IntraIntMinSep=1 advance ld8.a + inline ld8.c.clr over st8 [a + i*8].
define i64 @intra_distinct_indexed_ld_a(ptr %a, ptr %b, i64 %i, i64 %x, i64 %y) {
; WIN-LABEL:   .proc .intra_distinct_indexed_ld_a
; ELF-LABEL:   .proc intra_distinct_indexed_ld_a
; CHECK:       ld8.a [[VAL:r[0-9]+]] = [{{r[0-9]+}}]
; CHECK:       st8 [{{r[0-9]+}}] =
; CHECK:       ld8.c.clr [[VAL]] = [{{r[0-9]+}}]
; CHECK:       br.ret.sptk.many b0
entry:
  %t0 = add i64 %x, %y
  %t1 = xor i64 %t0, 7
  %pa = getelementptr inbounds i64, ptr %a, i64 %i
  %pb = getelementptr inbounds i64, ptr %b, i64 %i
  store i64 %t1, ptr %pa, align 8
  %v = load i64, ptr %pb, align 8
  %r = add i64 %v, %y
  ret i64 %r
}

; 6. Loop-focused post-inc load selection: straight-line struct field reads
;    avoid serializing post-inc writeback, keeping both loads parallel.
define i64 @straight_line_parallel_loads(ptr %p) {
; WIN-LABEL:   .proc .straight_line_parallel_loads
; ELF-LABEL:   .proc straight_line_parallel_loads
; CHECK-NOT:   ld8 {{r[0-9]+}} = [{{r[0-9]+}}], 16
; CHECK:       ld8
; CHECK:       ld8
; CHECK:       br.ret.sptk.many b0
entry:
  %v0 = load i64, ptr %p, align 8
  %p2 = getelementptr inbounds i8, ptr %p, i64 16
  %v2 = load i64, ptr %p2, align 8
  %sum = add i64 %v0, %v2
  ret i64 %sum
}

; 7. Loop induction load preserves post-increment addressing (ld8 [r], 8).
define i64 @loop_postinc_load(ptr %p, i64 %n) {
; WIN-LABEL:   .proc .loop_postinc_load
; ELF-LABEL:   .proc loop_postinc_load
; CHECK:       ld8 {{r[0-9]+}} = [{{r[0-9]+}}], 8
; CHECK:       br.ret.sptk.many b0
entry:
  %cmp0 = icmp sgt i64 %n, 0
  br i1 %cmp0, label %loop, label %exit

loop:
  %iv = phi i64 [ 0, %entry ], [ %iv.next, %loop ]
  %cur = phi ptr [ %p, %entry ], [ %cur.next, %loop ]
  %acc = phi i64 [ 0, %entry ], [ %acc.next, %loop ]
  %val = load i64, ptr %cur, align 8
  %cur.next = getelementptr inbounds i64, ptr %cur, i64 1
  %acc.next = add i64 %acc, %val
  %iv.next = add nuw nsw i64 %iv, 1
  %done = icmp eq i64 %iv.next, %n
  br i1 %done, label %exit, label %loop

exit:
  %res = phi i64 [ 0, %entry ], [ %acc.next, %loop ]
  ret i64 %res
}

; 8. NEGATIVE: Sibling arms where one arm has a may-alias store before the load
;    MUST NOT merge/hoist the load above the branch.
define i64 @neg_sibling_aliased_load(i64 %cond, ptr %p, ptr %q, i64 %w) {
; WIN-LABEL:   .proc .neg_sibling_aliased_load
; ELF-LABEL:   .proc neg_sibling_aliased_load
; CHECK:       br.cond
; CHECK:       st8
; CHECK:       ld8
; CHECK:       br.ret.sptk.many b0
entry:
  %c = icmp ne i64 %cond, 0
  br i1 %c, label %then, label %else

then:
  store i64 %w, ptr %q, align 8
  %v1 = load i64, ptr %p, align 8
  call void @ext_a(i64 %v1)
  ret i64 %v1

else:
  %v2 = load i64, ptr %p, align 8
  call void @ext_b(i64 %v2)
  ret i64 %v2
}

; 9. NEGATIVE: Identical base+index store and load (a[i] vs a[i]) MUST NEVER
;    advance into ld8.a / ld8.c.clr.
define i64 @neg_same_indexed_slot_no_ld_a(ptr %a, i64 %i, i64 %x, i64 %y) {
; WIN-LABEL:   .proc .neg_same_indexed_slot_no_ld_a
; ELF-LABEL:   .proc neg_same_indexed_slot_no_ld_a
; CHECK-NOT:   ld8.a
; CHECK-NOT:   ld8.c.clr
; CHECK:       br.ret.sptk.many b0
entry:
  %t0 = add i64 %x, %y
  %t1 = xor i64 %t0, 7
  %pa1 = getelementptr inbounds i64, ptr %a, i64 %i
  store i64 %t1, ptr %pa1, align 8
  %pa2 = getelementptr inbounds i64, ptr %a, i64 %i
  %v = load i64, ptr %pa2, align 8
  %r = add i64 %v, %y
  ret i64 %r
}

; 10. NEGATIVE: minsize (-Oz) disables speculative load hoisting and superblock
;     fallthrough diamond tail duplication (only one ld8 in the diamond join).
define i64 @neg_oz_no_spec(i64 %c1, ptr %p, ptr %q, i64 %x, i64 %y) minsize {
; WIN-LABEL:   .proc .neg_oz_no_spec
; ELF-LABEL:   .proc neg_oz_no_spec
; CHECK-NOT:   ld8.s
; CHECK-NOT:   ld8.a
; CHECK-NOT:   ld8.sa
; CHECK:       ld8
; CHECK-NOT:   ld8
; CHECK:       br.ret.sptk.many b0
entry:
  %t0 = add i64 %x, %y
  %t1 = xor i64 %t0, 3
  store i64 %t1, ptr %p, align 8
  %cmp1 = icmp ne i64 %c1, 0
  br i1 %cmp1, label %armA, label %armB

armA:
  call void @ext_a(i64 %x)
  br label %join

armB:
  call void @ext_b(i64 %y)
  br label %join

join:
  %ptr = phi ptr [ %p, %armA ], [ %q, %armB ]
  %v = load i64, ptr %ptr, align 8
  %cmp2 = icmp eq i64 %v, 0
  br i1 %cmp2, label %exit0, label %exit1

exit0:
  ret i64 0

exit1:
  %out = add i64 %v, %x
  ret i64 %out
}

!0 = !{!"branch_weights", i32 1, i32 20}
