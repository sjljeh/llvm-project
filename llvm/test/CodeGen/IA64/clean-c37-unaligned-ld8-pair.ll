; RUN: llc -mtriple=ia64-pc-windows-msvc -mcpu=itanium2 -O2 -verify-machineinstrs %s -o %t.win.s
; RUN: FileCheck %s --check-prefixes=CHECK,WIN < %t.win.s
; RUN: llvm-ias -N so -F COFF32_PLUS -X explicit %t.win.s -o %t.win.obj
; RUN: llc -mtriple=ia64-unknown-linux-gnu -mcpu=itanium2 -O2 -verify-machineinstrs %s -o %t.elf.s
; RUN: FileCheck %s --check-prefixes=CHECK,ELF < %t.elf.s
; RUN: llvm-ias -N so -F ELF64 -X explicit %t.elf.s -o %t.elf.obj
; RUN: llc -mtriple=ia64-pc-windows-msvc -mcpu=itanium2 -O2 -enable-new-pm -verify-machineinstrs %s -o %t.npm.s
; RUN: FileCheck %s --check-prefixes=CHECK,WIN < %t.npm.s
; RUN: llc -mtriple=ia64-pc-windows-msvc -mcpu=itanium2 -O0 -verify-machineinstrs %s -o %t.o0.s
; RUN: llvm-ias -N so -F COFF32_PLUS -X explicit %t.o0.s -o %t.o0.obj

declare void @use_ptr(ptr)

; 1. Standalone align-1 i64 load -> branchless page-safe aligned-pair ld8.
;    Uses hardware shl (returns 0 for count > 63 per Intel SDM Vol. 3) so
;    count == 64 when Ptr%8 == 0 is exact without branches or UB.
define i64 @unaligned_i64_a1(ptr %p) nounwind {
; WIN-LABEL: .proc .unaligned_i64_a1
; ELF-LABEL: .proc unaligned_i64_a1
; CHECK-DAG: adds [[HI:r[0-9]+]] = 7, r32
; CHECK-DAG: and [[LO:r[0-9]+]] = -8, r32
; CHECK-DAG: dep.z [[S1:r[0-9]+]] = r32, 3, 3
; CHECK-DAG: and [[HIA:r[0-9]+]] = -8, [[HI]]
; CHECK-DAG: sub [[S2:r[0-9]+]] = 64, [[S1]]
; CHECK-DAG: ld8 [[V0:r[0-9]+]] = [[[LO]]]
; CHECK-DAG: ld8 [[V1:r[0-9]+]] = [[[HIA]]]
; CHECK-DAG: shr.u [[T0:r[0-9]+]] = [[V0]], [[S1]]
; CHECK-DAG: shl [[T1:r[0-9]+]] = [[V1]], [[S2]]
; CHECK:     or r8 = [[T0]], [[T1]]
; CHECK-NOT: ld1
; CHECK-NOT: mix1.r
; CHECK-NOT: mix4.r
; CHECK:     br.ret.sptk.many b0
  %v = load i64, ptr %p, align 1
  ret i64 %v
}

; 2. Unaligned f64 (align 1) expands via i64 aligned-pair ld8 + setf.d.
define double @unaligned_f64_a1(ptr %p) nounwind {
; WIN-LABEL: .proc .unaligned_f64_a1
; ELF-LABEL: .proc unaligned_f64_a1
; CHECK:     dep.z {{r[0-9]+}} = r32, 3, 3
; CHECK:     ld8
; CHECK:     ld8
; CHECK:     shr.u
; CHECK:     shl
; CHECK:     or
; CHECK:     setf.d f8 =
; CHECK-NOT: ld1
; CHECK:     br.ret.sptk.many b0
  %v = load double, ptr %p, align 1
  ret double %v
}

; 3. Align-2 i64 load stays 4x ld2 + mix2.r + mix4.r (8 ops / 5 cyc).
define i64 @unaligned_i64_a2(ptr %p) nounwind {
; WIN-LABEL: .proc .unaligned_i64_a2
; ELF-LABEL: .proc unaligned_i64_a2
; CHECK:     ld2
; CHECK:     ld2
; CHECK:     ld2
; CHECK:     ld2
; CHECK:     mix2.r
; CHECK:     mix2.r
; CHECK:     mix4.r
; CHECK-NOT: dep.z
; CHECK-NOT: ld8
; CHECK:     br.ret.sptk.many b0
  %v = load i64, ptr %p, align 2
  ret i64 %v
}

; 4. Align-4 i64 load stays 2x ld4 + mix4.r (4 ops / 3 cyc).
define i64 @unaligned_i64_a4(ptr %p) nounwind {
; WIN-LABEL: .proc .unaligned_i64_a4
; ELF-LABEL: .proc unaligned_i64_a4
; CHECK:     ld4
; CHECK:     ld4
; CHECK:     mix4.r
; CHECK-NOT: dep.z
; CHECK-NOT: ld8
; CHECK:     br.ret.sptk.many b0
  %v = load i64, ptr %p, align 4
  ret i64 %v
}

; 5. Volatile align-1 i64 load MUST remain byte-exact (no widened ld8).
define i64 @unaligned_i64_a1_volatile(ptr %p) nounwind {
; WIN-LABEL: .proc .unaligned_i64_a1_volatile
; ELF-LABEL: .proc unaligned_i64_a1_volatile
; CHECK:     ld1.acq
; CHECK:     mix1.r
; CHECK:     mix4.r
; CHECK-NOT: ld8
; CHECK:     br.ret.sptk.many b0
  %v = load volatile i64, ptr %p, align 1
  ret i64 %v
}

; 6. Atomic unordered align-1 i64 load MUST NOT use non-atomic widened ld8.
define i64 @unaligned_i64_a1_atomic(ptr %p) nounwind {
; WIN-LABEL: .proc .unaligned_i64_a1_atomic
; ELF-LABEL: .proc unaligned_i64_a1_atomic
; CHECK:     __atomic_load
; CHECK-NOT: dep.z
; CHECK:     br.ret.sptk.many b0
  %v = load atomic i64, ptr %p unordered, align 1
  ret i64 %v
}

; 7. Sanitizers MUST remain byte-exact (never read outside [Ptr, Ptr+8)).
define i64 @unaligned_i64_a1_asan(ptr %p) nounwind sanitize_address {
; WIN-LABEL: .proc .unaligned_i64_a1_asan
; ELF-LABEL: .proc unaligned_i64_a1_asan
; CHECK:     ld1
; CHECK:     mix4.r
; CHECK-NOT: ld8
; CHECK:     br.ret.sptk.many b0
  %v = load i64, ptr %p, align 1
  ret i64 %v
}

define i64 @unaligned_i64_a1_tsan(ptr %p) nounwind sanitize_thread {
; WIN-LABEL: .proc .unaligned_i64_a1_tsan
; ELF-LABEL: .proc unaligned_i64_a1_tsan
; CHECK:     ld1
; CHECK:     mix4.r
; CHECK-NOT: ld8
; CHECK:     br.ret.sptk.many b0
  %v = load i64, ptr %p, align 1
  ret i64 %v
}

define i64 @unaligned_i64_a1_msan(ptr %p) nounwind sanitize_memory {
; WIN-LABEL: .proc .unaligned_i64_a1_msan
; ELF-LABEL: .proc unaligned_i64_a1_msan
; CHECK:     ld1
; CHECK:     mix4.r
; CHECK-NOT: ld8
; CHECK:     br.ret.sptk.many b0
  %v = load i64, ptr %p, align 1
  ret i64 %v
}

define i64 @unaligned_i64_a1_hwasan(ptr %p) nounwind sanitize_hwaddress {
; WIN-LABEL: .proc .unaligned_i64_a1_hwasan
; ELF-LABEL: .proc unaligned_i64_a1_hwasan
; CHECK:     ld1
; CHECK:     mix4.r
; CHECK-NOT: ld8
; CHECK:     br.ret.sptk.many b0
  %v = load i64, ptr %p, align 1
  ret i64 %v
}

; 8. OptSize and MinSize also benefit (4 bundles vs 7-8 bundles).
define i64 @unaligned_i64_a1_optsize(ptr %p) nounwind optsize {
; WIN-LABEL: .proc .unaligned_i64_a1_optsize
; ELF-LABEL: .proc unaligned_i64_a1_optsize
; CHECK:     dep.z {{r[0-9]+}} = r32, 3, 3
; CHECK:     ld8
; CHECK:     ld8
; CHECK:     shr.u
; CHECK:     shl
; CHECK:     or
; CHECK-NOT: ld1
; CHECK:     br.ret.sptk.many b0
  %v = load i64, ptr %p, align 1
  ret i64 %v
}

define i64 @unaligned_i64_a1_minsize(ptr %p) nounwind minsize {
; WIN-LABEL: .proc .unaligned_i64_a1_minsize
; ELF-LABEL: .proc unaligned_i64_a1_minsize
; CHECK:     dep.z {{r[0-9]+}} = r32, 3, 3
; CHECK:     ld8
; CHECK:     ld8
; CHECK:     shr.u
; CHECK:     shl
; CHECK:     or
; CHECK-NOT: ld1
; CHECK:     br.ret.sptk.many b0
  %v = load i64, ptr %p, align 1
  ret i64 %v
}

; 9. Known constant mod-8 offset from aligned stack object folds to 2x ld8 + shrp.
define i64 @unaligned_i64_stack_off3() nounwind {
; WIN-LABEL: .proc .unaligned_i64_stack_off3
; ELF-LABEL: .proc unaligned_i64_stack_off3
; CHECK:     ld8 [[V0:r[0-9]+]] = [{{r[0-9]+}}]
; CHECK:     ld8 [[V1:r[0-9]+]] = [{{r[0-9]+}}]
; CHECK:     shrp r8 = [[V1]], [[V0]], 24
; CHECK-NOT: dep.z
; CHECK-NOT: shr.u
; CHECK:     br.ret.sptk.many b0
  %buf = alloca [16 x i8], align 8
  call void @use_ptr(ptr %buf)
  %q = getelementptr i8, ptr %buf, i64 3
  %v = load i64, ptr %q, align 1
  ret i64 %v
}

; 10. Adjacent unaligned loads (p, p+8) share a single dep.z and sub 64.
define i64 @unaligned_i64_pair_adjacent(ptr %p) nounwind {
; WIN-LABEL: .proc .unaligned_i64_pair_adjacent
; ELF-LABEL: .proc unaligned_i64_pair_adjacent
; CHECK:     dep.z [[S1:r[0-9]+]] = r32, 3, 3
; CHECK-NOT: dep.z
; CHECK:     sub {{r[0-9]+}} = 64, [[S1]]
; CHECK-NOT: sub {{r[0-9]+}} = 64,
; CHECK:     br.ret.sptk.many b0
  %v0 = load i64, ptr %p, align 1
  %p8 = getelementptr i8, ptr %p, i64 8
  %v1 = load i64, ptr %p8, align 1
  %r = xor i64 %v0, %v1
  ret i64 %r
}

; 11. Stride-8 indexed loop hoists dep.z + sub 64 completely out of the loop.
define i64 @unaligned_i64_loop_hoist(ptr %base, ptr %idxs, i64 %n) nounwind {
; WIN-LABEL: .proc .unaligned_i64_loop_hoist
; ELF-LABEL: .proc unaligned_i64_loop_hoist
; CHECK:     dep.z [[S1:r[0-9]+]] = {{r[0-9]+}}, 3, 3
; CHECK:     sub {{r[0-9]+}} = 64, [[S1]]
; CHECK:     // %loop
; CHECK-NOT: dep.z
; CHECK-NOT: sub {{r[0-9]+}} = 64,
; CHECK:     br.ctop.dptk.few
  br label %loop
loop:
  %i = phi i64 [0, %0], [%i1, %loop]
  %acc = phi i64 [0, %0], [%acc1, %loop]
  %ip = getelementptr i64, ptr %idxs, i64 %i
  %k = load i64, ptr %ip, align 8
  %off = shl i64 %k, 3
  %q = getelementptr i8, ptr %base, i64 %off
  %v = load i64, ptr %q, align 1
  %acc1 = xor i64 %acc, %v
  %i1 = add i64 %i, 1
  %c = icmp ult i64 %i1, %n
  br i1 %c, label %loop, label %exit
exit:
  ret i64 %acc1
}

; 12. Aliasing safety: stores to p-1 and p+3 stay ordered before both aligned ld8s
;     and same-base alignment-masked ld8s are not speculatively advanced across them.
define i64 @unaligned_i64_after_stores(ptr %p, i8 %a, i8 %b) nounwind {
; WIN-LABEL: .proc .unaligned_i64_after_stores
; ELF-LABEL: .proc unaligned_i64_after_stores
; CHECK-NOT: ld8.a
; CHECK:     st1
; CHECK:     st1
; CHECK:     ld8 r{{[0-9]+}} =
; CHECK:     ld8 r{{[0-9]+}} =
; CHECK:     br.ret.sptk.many b0
  %pm1 = getelementptr i8, ptr %p, i64 -1
  store i8 %a, ptr %pm1, align 1
  %p3 = getelementptr i8, ptr %p, i64 3
  store i8 %b, ptr %p3, align 1
  %v = load i64, ptr %p, align 1
  ret i64 %v
}

; 13. Constant 8-byte-aligned address short-circuits to a single aligned ld8.
define i64 @unaligned_i64_const_aligned() nounwind {
; WIN-LABEL: .proc .unaligned_i64_const_aligned
; ELF-LABEL: .proc unaligned_i64_const_aligned
; CHECK:     ld8 r8 =
; CHECK-NOT: dep.z
; CHECK-NOT: shl
; CHECK-NOT: shr.u
; CHECK:     br.ret.sptk.many b0
  %v = load i64, ptr inttoptr (i64 4096 to ptr), align 1
  ret i64 %v
}

; 14. Constant unaligned address folds shifts to 2x ld8 + shrp 24.
define i64 @unaligned_i64_const_off3() nounwind {
; WIN-LABEL: .proc .unaligned_i64_const_off3
; ELF-LABEL: .proc unaligned_i64_const_off3
; CHECK:     ld8
; CHECK:     ld8
; CHECK:     shrp r8 = {{r[0-9]+}}, {{r[0-9]+}}, 24
; CHECK-NOT: dep.z
; CHECK:     br.ret.sptk.many b0
  %v = load i64, ptr inttoptr (i64 4099 to ptr), align 1
  ret i64 %v
}

; 15. Poison and undef pointers lower cleanly without DAG CSE collisions.
define i64 @unaligned_i64_poison() nounwind {
; WIN-LABEL: .proc .unaligned_i64_poison
; ELF-LABEL: .proc unaligned_i64_poison
; CHECK:     br.ret.sptk.many b0
  %v = load i64, ptr poison, align 1
  ret i64 %v
}

define i64 @unaligned_i64_undef() nounwind {
; WIN-LABEL: .proc .unaligned_i64_undef
; ELF-LABEL: .proc unaligned_i64_undef
; CHECK:     br.ret.sptk.many b0
  %v = load i64, ptr undef, align 1
  ret i64 %v
}

; 16. Volatile and ASan f64 align-1 loads preserve byte-exact guards.
define double @unaligned_f64_a1_volatile(ptr %p) nounwind {
; WIN-LABEL: .proc .unaligned_f64_a1_volatile
; ELF-LABEL: .proc unaligned_f64_a1_volatile
; CHECK:     ld1.acq
; CHECK:     mix4.r
; CHECK:     setf.d f8 =
; CHECK-NOT: ld8
; CHECK:     br.ret.sptk.many b0
  %v = load volatile double, ptr %p, align 1
  ret double %v
}

define double @unaligned_f64_a1_asan(ptr %p) nounwind sanitize_address {
; WIN-LABEL: .proc .unaligned_f64_a1_asan
; ELF-LABEL: .proc unaligned_f64_a1_asan
; CHECK:     ld1
; CHECK:     mix4.r
; CHECK:     setf.d f8 =
; CHECK-NOT: ld8
; CHECK:     br.ret.sptk.many b0
  %v = load double, ptr %p, align 1
  ret double %v
}

; 17. Non-temporal align-1 i64 load lowers cleanly via aligned-pair ld8.
define i64 @unaligned_i64_a1_nontemporal(ptr %p) nounwind {
; WIN-LABEL: .proc .unaligned_i64_a1_nontemporal
; ELF-LABEL: .proc unaligned_i64_a1_nontemporal
; CHECK:     dep.z {{r[0-9]+}} = r32, 3, 3
; CHECK:     ld8
; CHECK:     ld8
; CHECK:     shr.u
; CHECK:     shl
; CHECK:     or
; CHECK-NOT: ld1
; CHECK:     br.ret.sptk.many b0
  %v = load i64, ptr %p, align 1, !nontemporal !0
  ret i64 %v
}

; 18. MemTag / Concurrency sanitizers and non-zero address space stay byte-exact.
define i64 @unaligned_i64_a1_memtag(ptr %p) nounwind sanitize_memtag {
; WIN-LABEL: .proc .unaligned_i64_a1_memtag
; ELF-LABEL: .proc unaligned_i64_a1_memtag
; CHECK:     ld1
; CHECK:     mix4.r
; CHECK-NOT: ld8
; CHECK:     br.ret.sptk.many b0
  %v = load i64, ptr %p, align 1
  ret i64 %v
}

define i64 @unaligned_i64_a1_concurrency(ptr %p) nounwind sanitize_concurrency {
; WIN-LABEL: .proc .unaligned_i64_a1_concurrency
; ELF-LABEL: .proc unaligned_i64_a1_concurrency
; CHECK:     ld1
; CHECK:     mix4.r
; CHECK-NOT: ld8
; CHECK:     br.ret.sptk.many b0
  %v = load i64, ptr %p, align 1
  ret i64 %v
}

define i64 @unaligned_i64_a1_addrspace1(ptr addrspace(1) %p) nounwind {
; WIN-LABEL: .proc .unaligned_i64_a1_addrspace1
; ELF-LABEL: .proc unaligned_i64_a1_addrspace1
; CHECK:     ld1
; CHECK:     mix4.r
; CHECK-NOT: ld8
; CHECK:     br.ret.sptk.many b0
  %v = load i64, ptr addrspace(1) %p, align 1
  ret i64 %v
}

; 19. Sub multiple-of-8 offset (`base - (k << 3)`) still strips offset for dep.z.
define i64 @unaligned_i64_sub_stride8(ptr %base, i64 %k) nounwind {
; WIN-LABEL: .proc .unaligned_i64_sub_stride8
; ELF-LABEL: .proc unaligned_i64_sub_stride8
; CHECK:     dep.z {{r[0-9]+}} = r32, 3, 3
; CHECK:     ld8
; CHECK:     ld8
; CHECK:     shr.u
; CHECK:     shl
; CHECK:     or
; CHECK:     br.ret.sptk.many b0
  %off = shl i64 %k, 3
  %neg = sub i64 0, %off
  %q = getelementptr i8, ptr %base, i64 %neg
  %v = load i64, ptr %q, align 1
  ret i64 %v
}

!0 = !{i32 1}
