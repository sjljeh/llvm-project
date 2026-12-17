; RUN: llc -mtriple=ia64-pc-windows-msvc -mcpu=itanium2 -O2 -verify-machineinstrs %s -o %t.win.s
; RUN: FileCheck %s --check-prefixes=CHECK,WIN < %t.win.s
; RUN: llvm-ias -N so -F COFF32_PLUS -X explicit %t.win.s -o %t.win.obj
; RUN: llc -mtriple=ia64-pc-windows-msvc -mcpu=itanium2 -O2 -enable-new-pm -verify-machineinstrs %s -o %t.npm.s
; RUN: FileCheck %s --check-prefixes=CHECK,WIN < %t.npm.s
; RUN: llvm-ias -N so -F COFF32_PLUS -X explicit %t.npm.s -o %t.npm.obj
; RUN: llc -mtriple=ia64-unknown-linux-gnu -mcpu=itanium2 -O2 -verify-machineinstrs %s -o %t.elf.s
; RUN: FileCheck %s --check-prefixes=CHECK,ELF < %t.elf.s
; RUN: llvm-ias -N so -F ELF64 -X explicit %t.elf.s -o %t.elf.obj
; RUN: llc -mtriple=ia64-pc-windows-msvc -mcpu=itanium2 -O0 -verify-machineinstrs %s -o %t.o0.s
; RUN: llvm-ias -N so -F COFF32_PLUS -X explicit %t.o0.s -o %t.o0.obj

declare void @sink_ptr(ptr)

; 1. Byte-exact unaligned 8-byte load burst (8 x ld1 under sanitize_address)
;    folds into dual-stream interleaved post-increment `ld1 r = [p], 2` across
;    two independent pointers, preserving 2 loads/cycle and eliminating 6 `adds`
;    instructions. The hardware `r1 != r3` constraint is enforced by
;    @earlyclobber and verified by llvm-ias -N so.
define i64 @unaligned_load_i64(ptr nocapture readonly %p) nounwind sanitize_address {
; WIN-LABEL: .proc .unaligned_load_i64
; ELF-LABEL: .proc unaligned_load_i64
; CHECK:     ld1 r{{[0-9]+}} = [r{{[0-9]+}}], 2
; CHECK:     ld1 r{{[0-9]+}} = [r{{[0-9]+}}], 2
; CHECK:     ld1 r{{[0-9]+}} = [r{{[0-9]+}}], 2
; CHECK:     ld1 r{{[0-9]+}} = [r{{[0-9]+}}], 2
; CHECK:     br.ret.sptk.many b0
entry:
  %v = load i64, ptr %p, align 1
  ret i64 %v
}

; 2. Unaligned 4-byte load burst (4 x ld1) folds into dual-stream post-inc.
define i32 @unaligned_load_i32(ptr nocapture readonly %p) nounwind {
; WIN-LABEL: .proc .unaligned_load_i32
; ELF-LABEL: .proc unaligned_load_i32
; CHECK:     ld1 r{{[0-9]+}} = [r{{[0-9]+}}], 2
; CHECK:     ld1 r{{[0-9]+}} = [r{{[0-9]+}}], 2
; CHECK:     br.ret.sptk.many b0
entry:
  %v = load i32, ptr %p, align 1
  ret i32 %v
}

; 3. Unaligned 8-byte store burst (8 x st1) folds into dual-stream interleaved
;    post-increment `st1 [p] = r, imm9`.
define void @unaligned_store_i64(ptr nocapture %p, i64 %v) nounwind {
; WIN-LABEL: .proc .unaligned_store_i64
; ELF-LABEL: .proc unaligned_store_i64
; CHECK:     st1 [r{{[0-9]+}}] = r{{[0-9]+}}, {{[0-9-]+}}
; CHECK:     st1 [r{{[0-9]+}}] = r{{[0-9]+}}, {{[0-9-]+}}
; CHECK:     st1 [r{{[0-9]+}}] = r{{[0-9]+}}, {{[0-9-]+}}
; CHECK:     st1 [r{{[0-9]+}}] = r{{[0-9]+}}, {{[0-9-]+}}
; CHECK:     br.ret.sptk.many b0
entry:
  store i64 %v, ptr %p, align 1
  ret void
}

; 4. Four-field struct load burst (`ld8` at offsets 0, 8, 16, 24) folds into
;    two parallel streams stepping by +16.
define i64 @struct_load4(ptr nocapture readonly %p) nounwind {
; WIN-LABEL: .proc .struct_load4
; ELF-LABEL: .proc struct_load4
; CHECK:     ld8 r{{[0-9]+}} = [r{{[0-9]+}}], 16
; CHECK:     ld8 r{{[0-9]+}} = [r{{[0-9]+}}], 16
; CHECK:     br.ret.sptk.many b0
entry:
  %p1 = getelementptr inbounds i64, ptr %p, i64 1
  %p2 = getelementptr inbounds i64, ptr %p, i64 2
  %p3 = getelementptr inbounds i64, ptr %p, i64 3
  %v0 = load i64, ptr %p, align 8
  %v1 = load i64, ptr %p1, align 8
  %v2 = load i64, ptr %p2, align 8
  %v3 = load i64, ptr %p3, align 8
  %s0 = add i64 %v0, %v1
  %s1 = add i64 %v2, %v3
  %s = add i64 %s0, %s1
  ret i64 %s
}

; 5. Four-field struct store burst (`st8` at offsets 0, 8, 16, 24) folds into
;    two parallel streams stepping by +16.
define void @struct_store4(ptr nocapture %p, i64 %a, i64 %b, i64 %c, i64 %d) nounwind {
; WIN-LABEL: .proc .struct_store4
; ELF-LABEL: .proc struct_store4
; CHECK:     st8 [r{{[0-9]+}}] = r{{[0-9]+}}, 16
; CHECK:     st8 [r{{[0-9]+}}] = r{{[0-9]+}}, 16
; CHECK:     br.ret.sptk.many b0
entry:
  %p1 = getelementptr inbounds i64, ptr %p, i64 1
  %p2 = getelementptr inbounds i64, ptr %p, i64 2
  %p3 = getelementptr inbounds i64, ptr %p, i64 3
  store i64 %a, ptr %p, align 8
  store i64 %b, ptr %p1, align 8
  store i64 %c, ptr %p2, align 8
  store i64 %d, ptr %p3, align 8
  ret void
}

; 6. Six-field local stack struct store burst (`PSEUDO_FI_ADDR` + disjoint
;    aligned `or r = 8, rBase` sharing the same FrameIndex) folds into
;    dual-stream `st8 [r], 16` without ever modifying sp (r12).
define void @stack_store6(i64 %a, i64 %b, i64 %c, i64 %d, i64 %e, i64 %f) nounwind {
; WIN-LABEL: .proc .stack_store6
; ELF-LABEL: .proc stack_store6
; CHECK:     st8 [r{{[0-9]+}}] = r{{[0-9]+}}, 16
; CHECK:     st8 [r{{[0-9]+}}] = r{{[0-9]+}}, 16
; CHECK:     st8 [r{{[0-9]+}}] = r{{[0-9]+}}, 16
; CHECK:     st8 [r{{[0-9]+}}] = r{{[0-9]+}}, 16
; CHECK:     br.ret.sptk.many b0
entry:
  %arr = alloca [6 x i64], align 16
  %p1 = getelementptr inbounds [6 x i64], ptr %arr, i64 0, i64 1
  %p2 = getelementptr inbounds [6 x i64], ptr %arr, i64 0, i64 2
  %p3 = getelementptr inbounds [6 x i64], ptr %arr, i64 0, i64 3
  %p4 = getelementptr inbounds [6 x i64], ptr %arr, i64 0, i64 4
  %p5 = getelementptr inbounds [6 x i64], ptr %arr, i64 0, i64 5
  store i64 %a, ptr %arr, align 8
  store i64 %b, ptr %p1, align 8
  store i64 %c, ptr %p2, align 8
  store i64 %d, ptr %p3, align 8
  store i64 %e, ptr %p4, align 8
  store i64 %f, ptr %p5, align 8
  call void @sink_ptr(ptr %arr)
  ret void
}

; 7. Isolated 2-load pair must NOT be serialized into single-stream post-inc.
define i64 @load_pair_no_serialize(ptr nocapture readonly %p) nounwind {
; WIN-LABEL: .proc .load_pair_no_serialize
; ELF-LABEL: .proc load_pair_no_serialize
; CHECK-NOT: ld8 r{{[0-9]+}} = [r{{[0-9]+}}],
; CHECK:     br.ret.sptk.many b0
entry:
  %p1 = getelementptr inbounds i64, ptr %p, i64 1
  %v0 = load i64, ptr %p, align 8
  %v1 = load i64, ptr %p1, align 8
  %sum = add i64 %v0, %v1
  ret i64 %sum
}

; 8. Volatile loads and stores must never be mutated into post-increment forms.
define i64 @volatile_no_fold(ptr %p) nounwind {
; WIN-LABEL: .proc .volatile_no_fold
; ELF-LABEL: .proc volatile_no_fold
; CHECK-NOT: ld8 r{{[0-9]+}} = [r{{[0-9]+}}],
; CHECK-NOT: st8 [r{{[0-9]+}}] = r{{[0-9]+}},
; CHECK:     br.ret.sptk.many b0
entry:
  %p1 = getelementptr inbounds i64, ptr %p, i64 1
  %p2 = getelementptr inbounds i64, ptr %p, i64 2
  %p3 = getelementptr inbounds i64, ptr %p, i64 3
  %v0 = load volatile i64, ptr %p, align 8
  %v1 = load volatile i64, ptr %p1, align 8
  %v2 = load volatile i64, ptr %p2, align 8
  %v3 = load volatile i64, ptr %p3, align 8
  store volatile i64 %v0, ptr %p, align 8
  store volatile i64 %v1, ptr %p1, align 8
  store volatile i64 %v2, ptr %p2, align 8
  store volatile i64 %v3, ptr %p3, align 8
  %s0 = add i64 %v0, %v1
  %s1 = add i64 %v2, %v3
  %s = add i64 %s0, %s1
  ret i64 %s
}

; 9. Aliasing safety: exact program order across an unknown potentially-aliasing
;    store `%q` is preserved (loads stay in-place; only pure address arithmetic
;    is folded onto post-inc).
define i64 @aliasing_store_order(ptr %p, ptr %q, i64 %x) nounwind {
; WIN-LABEL: .proc .aliasing_store_order
; ELF-LABEL: .proc aliasing_store_order
; CHECK:     ld8 r{{[0-9]+}} = [r{{[0-9]+}}], 16
; CHECK:     st8 [r{{[0-9]+}}] = r{{[0-9]+}}
; CHECK:     br.ret.sptk.many b0
entry:
  %p1 = getelementptr inbounds i64, ptr %p, i64 1
  %p2 = getelementptr inbounds i64, ptr %p, i64 2
  %p3 = getelementptr inbounds i64, ptr %p, i64 3
  %v0 = load i64, ptr %p, align 8
  %v1 = load i64, ptr %p1, align 8
  store i64 %x, ptr %q, align 8
  %v2 = load i64, ptr %p2, align 8
  %v3 = load i64, ptr %p3, align 8
  %s0 = add i64 %v0, %v1
  %s1 = add i64 %v2, %v3
  %s = add i64 %s0, %s1
  ret i64 %s
}

; 10. Separate load and store streams on the same base pointer: a 3-store
;     burst (`8, 16, 24`) folds onto its own store stream (`+16`) without
;     serializing an independent load at offset 32 behind the stores.
define i64 @separate_load_store_streams(ptr %p, i64 %a, i64 %b, i64 %c) nounwind {
; WIN-LABEL: .proc .separate_load_store_streams
; ELF-LABEL: .proc separate_load_store_streams
; CHECK:     st8 [r{{[0-9]+}}] = r{{[0-9]+}}, 16
; CHECK-NOT: ld8 r{{[0-9]+}} = [r{{[0-9]+}}],
; CHECK:     br.ret.sptk.many b0
entry:
  %p1 = getelementptr inbounds i64, ptr %p, i64 1
  %p2 = getelementptr inbounds i64, ptr %p, i64 2
  %p3 = getelementptr inbounds i64, ptr %p, i64 3
  %p4 = getelementptr inbounds i64, ptr %p, i64 4
  store i64 %a, ptr %p1, align 8
  store i64 %b, ptr %p2, align 8
  store i64 %c, ptr %p3, align 8
  %v4 = load i64, ptr %p4, align 8
  ret i64 %v4
}

; 11. Floating-point dual-stream load and store bursts (`ldfd`/`stfd` +16).
define void @fp_dual_stream_copy4(ptr noalias nocapture readonly %src,
                                  ptr noalias nocapture %dst) nounwind {
; WIN-LABEL: .proc .fp_dual_stream_copy4
; ELF-LABEL: .proc fp_dual_stream_copy4
; CHECK-DAG: ldfd f{{[0-9]+}} = [r{{[0-9]+}}], 16
; CHECK-DAG: stfd [r{{[0-9]+}}] = f{{[0-9]+}}, 16
; CHECK:     br.ret.sptk.many b0
entry:
  %s1 = getelementptr inbounds double, ptr %src, i64 1
  %s2 = getelementptr inbounds double, ptr %src, i64 2
  %s3 = getelementptr inbounds double, ptr %src, i64 3
  %v0 = load double, ptr %src, align 8
  %v1 = load double, ptr %s1, align 8
  %v2 = load double, ptr %s2, align 8
  %v3 = load double, ptr %s3, align 8
  %d1 = getelementptr inbounds double, ptr %dst, i64 1
  %d2 = getelementptr inbounds double, ptr %dst, i64 2
  %d3 = getelementptr inbounds double, ptr %dst, i64 3
  store double %v0, ptr %dst, align 8
  store double %v1, ptr %d1, align 8
  store double %v2, ptr %d2, align 8
  store double %v3, ptr %d3, align 8
  ret void
}

; 12. Signed 9-bit delta boundary check: +255 and -256 are legal simm9 deltas,
;     while +256 exceeds simm9 and must not be folded.
define i64 @simm9_boundary_deltas(ptr nocapture readonly %p) nounwind {
; WIN-LABEL: .proc .simm9_boundary_deltas
; ELF-LABEL: .proc simm9_boundary_deltas
; CHECK-DAG: ld1 r{{[0-9]+}} = [r{{[0-9]+}}], 255
; CHECK-DAG: ld1 r{{[0-9]+}} = [r{{[0-9]+}}], -256
; CHECK-NOT: ld1 r{{[0-9]+}} = [r{{[0-9]+}}], 256
; CHECK:     br.ret.sptk.many b0
entry:
  %p1 = getelementptr inbounds i8, ptr %p, i64 257
  %p2 = getelementptr inbounds i8, ptr %p, i64 255
  %p3 = getelementptr inbounds i8, ptr %p, i64 1
  %p4 = getelementptr inbounds i8, ptr %p, i64 513
  %v0 = load i8, ptr %p, align 1
  %v1 = load i8, ptr %p1, align 1
  %v2 = load i8, ptr %p2, align 1
  %v3 = load i8, ptr %p3, align 1
  %v4 = load i8, ptr %p4, align 1
  %z0 = zext i8 %v0 to i64
  %z1 = zext i8 %v1 to i64
  %z2 = zext i8 %v2 to i64
  %z3 = zext i8 %v3 to i64
  %z4 = zext i8 %v4 to i64
  %a0 = add i64 %z0, %z1
  %a1 = add i64 %z2, %z3
  %a2 = add i64 %a0, %a1
  %res = add i64 %a2, %z4
  ret i64 %res
}

; 13. Segment barrier safety: a call between two bursts must flush streams and
;     must not hoist post-call address arithmetic across the call; inline asm
;     modifying r12 must not unify stack FrameIndex addresses across the barrier.
define void @segment_barriers_safe(i64 %a, i64 %b, i64 %c, i64 %d) nounwind {
; WIN-LABEL: .proc .segment_barriers_safe
; ELF-LABEL: .proc segment_barriers_safe
; CHECK:     br.call.sptk.many b0 =
; CHECK:     br.ret.sptk.many b0
entry:
  %arr = alloca [4 x i64], align 16
  %p1 = getelementptr inbounds [4 x i64], ptr %arr, i64 0, i64 1
  %p2 = getelementptr inbounds [4 x i64], ptr %arr, i64 0, i64 2
  %p3 = getelementptr inbounds [4 x i64], ptr %arr, i64 0, i64 3
  store i64 %a, ptr %arr, align 8
  store i64 %b, ptr %p1, align 8
  call void @sink_ptr(ptr %arr)
  tail call void asm sideeffect "", "~{r12}"() nounwind
  store i64 %c, ptr %p2, align 8
  store i64 %d, ptr %p3, align 8
  call void @sink_ptr(ptr %arr)
  ret void
}

; 14. TailIV subclass safety: an `adds` whose result is constrained to GR0_3
;     (via an `addl` large-offset user in a successor block) must keep exact
;     register-class compatibility under -verify-machineinstrs.
define ptr @tail_iv_gr03_safe(ptr nocapture readonly %p, i1 %cond) nounwind {
; WIN-LABEL: .proc .tail_iv_gr03_safe
; ELF-LABEL: .proc tail_iv_gr03_safe
; CHECK:     br.ret.sptk.many b0
entry:
  %p1 = getelementptr inbounds i64, ptr %p, i64 1
  %p2 = getelementptr inbounds i64, ptr %p, i64 2
  %p3 = getelementptr inbounds i64, ptr %p, i64 3
  %v0 = load i64, ptr %p, align 8
  %v1 = load i64, ptr %p1, align 8
  %v2 = load i64, ptr %p2, align 8
  %v3 = load i64, ptr %p3, align 8
  %next = getelementptr inbounds i64, ptr %p, i64 4
  %s = add i64 %v0, %v1
  %s2 = add i64 %v2, %v3
  %tot = add i64 %s, %s2
  %nz = icmp ne i64 %tot, 0
  %sel = and i1 %cond, %nz
  br i1 %sel, label %far, label %exit

far:
  %big = getelementptr inbounds i8, ptr %next, i64 100000
  ret ptr %big

exit:
  ret ptr %next
}
