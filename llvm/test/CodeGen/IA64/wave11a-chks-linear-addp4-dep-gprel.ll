; RUN: llc -mtriple=ia64-unknown-linux-gnu -mcpu=itanium2 -O2 -verify-machineinstrs < %s | FileCheck %s --check-prefixes=ALL,ELF
; RUN: llc -mtriple=ia64-unknown-linux-gnu -mcpu=itanium2 -O2 -enable-new-pm -verify-machineinstrs < %s | FileCheck %s --check-prefixes=ALL,ELF
; RUN: llc -mtriple=ia64-unknown-linux-gnu -mcpu=poulson -O2 -verify-machineinstrs < %s | FileCheck %s --check-prefixes=ALL,ELF
; RUN: llc -mtriple=ia64-unknown-linux-gnu -mcpu=itanium2 -O2 -verify-machineinstrs < %s -o %t.elf.s
; RUN: llvm-ias -N so -F ELF64 -X explicit -o %t.elf.o %t.elf.s
; RUN: llvm-readobj --unwind %t.elf.o | FileCheck %s --check-prefix=UNW
; RUN: llc -mtriple=ia64-pc-windows-msvc -mcpu=itanium2 -O2 -verify-machineinstrs < %s | FileCheck %s --check-prefixes=ALL,WIN
; RUN: llc -mtriple=ia64-pc-windows-msvc -mcpu=itanium2 -O2 -enable-new-pm -verify-machineinstrs < %s | FileCheck %s --check-prefixes=ALL,WIN
; RUN: llc -mtriple=ia64-pc-windows-msvc -mcpu=itanium2 -O2 -verify-machineinstrs < %s -o %t.win.s
; RUN: llvm-ias -N so -F COFF32_PLUS -X explicit -o %t.win.o %t.win.s
; RUN: llvm-readobj --unwind %t.win.o | FileCheck %s --check-prefix=UNW
; RUN: llc -mtriple=ia64-pc-windows-msvc -mcpu=itanium2 -O2 -filetype=obj -verify-machineinstrs < %s | llvm-readobj --unwind - | FileCheck %s --check-prefix=UNW

declare i64 @ext_three(i64, i64, i64)
declare i64 @ext_one(i64)
declare i64 @ext_alt(i64)

; 1. Linear O(K) recovery chaining for K=3 co-issued `chk.s`:
;    - 3 hot `chk.s` checks
;    - Cold recovery section emits only K-1 = 2 cold `chk.s` (NOT K*(K-1)/2 = 3)
;      and a single shared `TailBB` copy of `br.call` (NOT 3 copies).
; ELF-LABEL: linear_chks_chain_k3:
; ELF: ld8.s
; ELF: ld8.s
; ELF: ld8.s
; ELF: chk.s.{{[mi]}} r{{[0-9]+}},
; ELF: chk.s.{{[mi]}} r{{[0-9]+}},
; ELF: chk.s.{{[mi]}} r{{[0-9]+}},
; ELF: br.call.sptk.many b0 = ext_three
; ELF: .section .text.split.linear_chks_chain_k3,"ax",@progbits
; ELF: chk.s.{{[mi]}} r{{[0-9]+}},
; ELF: chk.s.{{[mi]}} r{{[0-9]+}},
; ELF-NOT: chk.s.{{[mi]}}
; ELF: adds r{{[0-9]+}} = 3, r{{[0-9]+}}
; ELF-NOT: adds r{{[0-9]+}} = 3, r{{[0-9]+}}
; ELF: .endp
;
; WIN-LABEL: .linear_chks_chain_k3:
; WIN: ld8.s
; WIN: ld8.s
; WIN: ld8.s
; WIN: chk.s.{{[mi]}} r{{[0-9]+}},
; WIN: chk.s.{{[mi]}} r{{[0-9]+}},
; WIN: chk.s.{{[mi]}} r{{[0-9]+}},
; WIN: br.call.sptk.many b0 = .ext_three
; WIN: .section .text$zy,"xr"
; WIN: chk.s.{{[mi]}} r{{[0-9]+}},
; WIN: chk.s.{{[mi]}} r{{[0-9]+}},
; WIN-NOT: chk.s.{{[mi]}}
; WIN: adds r{{[0-9]+}} = 3, r{{[0-9]+}}
; WIN-NOT: adds r{{[0-9]+}} = 3, r{{[0-9]+}}
; WIN: .endp
define i64 @linear_chks_chain_k3(ptr %p, ptr %q, ptr %r, i64 %x) {
entry:
  %isnull = icmp eq ptr %p, null
  br i1 %isnull, label %cold, label %hot, !prof !0

hot:
  %v0 = load i64, ptr %p, align 8
  %v1 = load i64, ptr %q, align 8
  %v2 = load i64, ptr %r, align 8
  %a0 = add i64 %v0, 1
  %a1 = add i64 %v1, 2
  %a2 = add i64 %v2, 3
  %res = call i64 @ext_three(i64 %a0, i64 %a1, i64 %a2)
  ret i64 %res

cold:
  %fb = call i64 @ext_alt(i64 %x)
  ret i64 %fb
}

; 2. NaT-propagation multi-load check merging:
;    Two speculative loads (`ld8.s` + `ld8.s`) feeding a single NaT-propagating
;    `add` merge into ONE shared `chk.s` whose single recovery block replays
;    both `ld8` loads and `add`.
; ELF-LABEL: nat_merge_two_loads_add:
; ELF: ld8.s
; ELF: ld8.s
; ELF: add r{{[0-9]+}} = r{{[0-9]+}}, r{{[0-9]+}}
; ELF: chk.s.{{[mi]}} r{{[0-9]+}},
; ELF-NOT: chk.s.{{[mi]}}
; ELF: .section .text.split.nat_merge_two_loads_add,"ax",@progbits
; ELF: ld8 r{{[0-9]+}} = [r{{[0-9]+}}]
; ELF: ld8 r{{[0-9]+}} = [r{{[0-9]+}}]
; ELF: add r{{[0-9]+}} = r{{[0-9]+}}, r{{[0-9]+}}
; ELF-NOT: chk.s.{{[mi]}}
; ELF: .endp
;
; WIN-LABEL: .nat_merge_two_loads_add:
; WIN: ld8.s
; WIN: ld8.s
; WIN: add r{{[0-9]+}} = r{{[0-9]+}}, r{{[0-9]+}}
; WIN: chk.s.{{[mi]}} r{{[0-9]+}},
; WIN-NOT: chk.s.{{[mi]}}
; WIN: .section .text$zy,"xr"
; WIN: ld8 r{{[0-9]+}} = [r{{[0-9]+}}]
; WIN: ld8 r{{[0-9]+}} = [r{{[0-9]+}}]
; WIN: add r{{[0-9]+}} = r{{[0-9]+}}, r{{[0-9]+}}
; WIN-NOT: chk.s.{{[mi]}}
; WIN: .endp
define i64 @nat_merge_two_loads_add(ptr %p, ptr %q, i64 %x) {
entry:
  %isnull = icmp eq ptr %p, null
  br i1 %isnull, label %cold, label %hot, !prof !0

hot:
  %v0 = load i64, ptr %p, align 8
  %v1 = load i64, ptr %q, align 8
  %sum = add i64 %v0, %v1
  %res = call i64 @ext_one(i64 %sum)
  ret i64 %res

cold:
  %fb = call i64 @ext_alt(i64 %x)
  ret i64 %fb
}

; 3. Direct `br.ret` absorption into `chk.s` stop group (no forced STOP before
;    predicated early return `(p) br.ret` in a shrink-wrapped / leaf guard).
; ELF-LABEL: chks_absorb_br_ret:
; ELF: ld8.s
; ELF: chk.s.{{[mi]}} r{{[0-9]+}}, [[RET_REC:[A-Za-z0-9_.]+]]
; ELF: cmp.eq
; ELF: br.ret.
; ELF: [[RET_REC]]:
; ELF: ld8
; ELF: br.ret.
; ELF: .endp
;
; WIN-LABEL: .chks_absorb_br_ret:
; WIN: ld8.s
; WIN: chk.s.{{[mi]}} r{{[0-9]+}}, [[WRET_REC:[A-Za-z0-9_.]+]]
; WIN: cmp.eq
; WIN: br.ret.
; WIN: [[WRET_REC]]:
; WIN: ld8
; WIN: br.ret.
; WIN: .endp
define i64 @chks_absorb_br_ret(ptr %p, i64 %fallback) {
entry:
  %isnull = icmp eq ptr %p, null
  br i1 %isnull, label %cold, label %hot, !prof !0

hot:
  %v = load i64, ptr %p, align 8
  %iszero = icmp eq i64 %v, 0
  br i1 %iszero, label %early_ret, label %more, !prof !0

early_ret:
  ret i64 0

more:
  %r = call i64 @ext_one(i64 %v)
  ret i64 %r

cold:
  %fb = call i64 @ext_alt(i64 %fallback)
  ret i64 %fb
}

; 4. A-unit `addp4 rD = rS, r0` for 32->64 zero-extension (instead of I-only `zxt4`).
; ALL-LABEL: zext32_uses_addp4:
; ALL-NOT: zxt4
; ALL: addp4 r{{[0-9]+}} = r{{[0-9]+}}, r0
; ALL: br.ret.sptk.many b0
define i64 @zext32_uses_addp4(i64 %x) {
entry:
  %m = and i64 %x, 4294967295
  %r = add i64 %m, 7
  ret i64 %r
}

; 5. Dead `sxt4` elimination when consumers only read bits [31:0] (`cmp4.*` / `st4`).
; ALL-LABEL: dead_signext4_cmp4_st4:
; ALL-NOT: sxt4
; ALL-DAG: cmp4.eq
; ALL-DAG: st4
; ALL: br.ret.sptk.many b0
define i64 @dead_signext4_cmp4_st4(i64 %a, i64 %b, ptr %out) {
entry:
  %t0 = add i64 %a, %b
  %t32 = trunc i64 %t0 to i32
  %sext = sext i32 %t32 to i64
  %tr2 = trunc i64 %sext to i32
  store i32 %tr2, ptr %out, align 4
  %cmp = icmp eq i32 %tr2, 0
  %ret = zext i1 %cmp to i64
  ret i64 %ret
}

; 6. `dep` byte-assembly for unaligned 32-bit load (halving `dep.z + or` chains).
; ALL-LABEL: byte_assembly_u32_dep:
; ALL-NOT: dep.z
; ALL: dep r{{[0-9]+}} = r{{[0-9]+}}, r{{[0-9]+}}, 8, 8
; ALL: dep r{{[0-9]+}} = r{{[0-9]+}}, r{{[0-9]+}}, 16, 8
; ALL: dep r{{[0-9]+}} = r{{[0-9]+}}, r{{[0-9]+}}, 24, 8
; ALL: br.ret.sptk.many b0
define i64 @byte_assembly_u32_dep(ptr %p) {
entry:
  %p1 = getelementptr inbounds i8, ptr %p, i64 1
  %p2 = getelementptr inbounds i8, ptr %p, i64 2
  %p3 = getelementptr inbounds i8, ptr %p, i64 3
  %b0 = load i8, ptr %p, align 1
  %b1 = load i8, ptr %p1, align 1
  %b2 = load i8, ptr %p2, align 1
  %b3 = load i8, ptr %p3, align 1
  %z0 = zext i8 %b0 to i64
  %z1 = zext i8 %b1 to i64
  %z2 = zext i8 %b2 to i64
  %z3 = zext i8 %b3 to i64
  %s1 = shl nuw nsw i64 %z1, 8
  %s2 = shl nuw nsw i64 %z2, 16
  %s3 = shl nuw nsw i64 %z3, 24
  %o1 = or disjoint i64 %z0, %s1
  %o2 = or disjoint i64 %o1, %s2
  %o3 = or disjoint i64 %o2, %s3
  ret i64 %o3
}

; 7. `dep` + `mix4.r` byte-assembly for unaligned 64-bit load.
; ALL-LABEL: byte_assembly_u64_dep_mix4r:
; ALL: dep r{{[0-9]+}} =
; ALL: dep r{{[0-9]+}} =
; ALL: mix4.r r{{[0-9]+}} =
; ALL: br.ret.sptk.many b0
define i64 @byte_assembly_u64_dep_mix4r(ptr %p) {
entry:
  %v = load i64, ptr %p, align 1
  ret i64 %v
}

; 8. WinCOFF `.srdata` <= 8B constant pool addressed via 1-op `@gprel22` (no `@ltoff`).
; WIN: .section .srdata,"dr"
; WIN-LABEL: .wincoff_srdata_gprel_fp:
; WIN-NOT: @ltoff
; WIN: addl r{{[0-9]+}} = @gprel(.LCPI{{[0-9]+}}_{{[0-9]+}}), r1
; WIN: ldfd f{{[0-9]+}} = [r{{[0-9]+}}]
; ELF-LABEL: wincoff_srdata_gprel_fp:
; ELF: ldfd
define double @wincoff_srdata_gprel_fp(double %x) {
entry:
  %r = fmul double %x, 3.14159265358979311600e+00
  ret double %r
}

; 9. Dual-output `cmp.*.or.andcm` enables branchless diamond if-conversion.
; ALL-LABEL: parcmp_or_andcm_diamond:
; ALL: cmp.eq.or.andcm p{{[0-9]+}}, p{{[0-9]+}} =
; ALL-NOT: br.cond
; ALL: br.ret.sptk.many b0
define i64 @parcmp_or_andcm_diamond(i64 %a, i64 %b, i64 %x, i64 %y) {
entry:
  %c1 = icmp eq i64 %a, 0
  br i1 %c1, label %then, label %check2
check2:
  %c2 = icmp eq i64 %b, 0
  br i1 %c2, label %then, label %else
then:
  %t = add i64 %x, 7
  br label %join
else:
  %e = sub i64 %y, 3
  br label %join
join:
  %res = phi i64 [ %t, %then ], [ %e, %else ]
  ret i64 %res
}

; 10. Negative test: cross-MBB `ld4 -> sxt4` feeding a 64-bit consumer MUST NOT
;     drop sign-extension.
; ALL-LABEL: cross_mbb_sxt4_preserved:
; ALL: sxt4 r{{[0-9]+}} = r{{[0-9]+}}
; ALL: br.ret.sptk.many b0
define i64 @cross_mbb_sxt4_preserved(ptr %p, i64 %y, i1 %flag) {
entry:
  %v = load i32, ptr %p, align 4
  %s = sext i32 %v to i64
  br i1 %flag, label %use, label %exit
use:
  %sum = add i64 %s, %y
  ret i64 %sum
exit:
  ret i64 %y
}

; 11. `ISD::ADD` with shift 1..4 preserves `shladd`; disjoint `add` with shift >= 5 selects `dep`.
; ALL-LABEL: add_shladd_vs_dep:
; ALL-DAG: shladd r{{[0-9]+}} = r{{[0-9]+}}, 2, r{{[0-9]+}}
; ALL-DAG: dep r{{[0-9]+}} = r{{[0-9]+}}, r{{[0-9]+}}, 8, 8
; ALL: br.ret.sptk.many b0
define i64 @add_shladd_vs_dep(i64 %a, i64 %b, i8 %c) {
entry:
  %sh2 = shl i64 %b, 2
  %r1 = add i64 %a, %sh2
  %lo8 = and i64 %r1, 255
  %zc = zext i8 %c to i64
  %sh8 = shl i64 %zc, 8
  %r2 = add i64 %lo8, %sh8
  ret i64 %r2
}

@large_rodata_tbl = private unnamed_addr constant [4 x i64] [i64 11, i64 22, i64 33, i64 44], align 8

; 12. WinCOFF > 8B read-only object still uses `@ltoff`, NOT `@gprel`.
; WIN-LABEL: .wincoff_large_rodata_uses_ltoff:
; WIN-NOT: @gprel(
; WIN: @ltoff(
; ELF-LABEL: wincoff_large_rodata_uses_ltoff:
; ELF: br.ret.sptk.many b0
define i64 @wincoff_large_rodata_uses_ltoff(i64 %idx) {
entry:
  %gep = getelementptr inbounds [4 x i64], ptr @large_rodata_tbl, i64 0, i64 %idx
  %val = load i64, ptr %gep, align 8
  ret i64 %val
}

; UNW: UnwindInformation
; UNW-NOT: error:

!0 = !{!"branch_weights", i32 5, i32 95}
