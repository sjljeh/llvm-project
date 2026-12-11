; RUN: llc -mtriple=ia64-pc-windows-msvc -mcpu=itanium2 -O2 -verify-machineinstrs < %s | FileCheck %s --check-prefix=WIN
; RUN: llc -mtriple=ia64-pc-windows-msvc -mcpu=itanium2 -O2 -enable-new-pm -verify-machineinstrs < %s | FileCheck %s --check-prefix=WIN
; RUN: llc -mtriple=ia64-pc-windows-msvc -mcpu=itanium2 -O2 -verify-machineinstrs < %s -o %t.win.s
; RUN: llvm-ias -N so -F COFF32_PLUS -X explicit -o %t.win.o %t.win.s
; RUN: llvm-readobj --unwind %t.win.o | FileCheck %s --check-prefix=WINUNW
; RUN: llc -mtriple=ia64-pc-windows-msvc -mcpu=itanium2 -O2 -filetype=obj -verify-machineinstrs < %s | llvm-readobj --unwind - | FileCheck %s --check-prefix=WINUNW
; RUN: llc -mtriple=ia64-unknown-linux-gnu -mcpu=itanium2 -O2 -verify-machineinstrs < %s | FileCheck %s --check-prefix=ELF
; RUN: llc -mtriple=ia64-unknown-linux-gnu -mcpu=itanium2 -O2 -enable-new-pm -verify-machineinstrs < %s | FileCheck %s --check-prefix=ELF
; RUN: llc -mtriple=ia64-unknown-linux-gnu -mcpu=poulson -O2 -verify-machineinstrs < %s | FileCheck %s --check-prefix=ELF
; RUN: llc -mtriple=ia64-unknown-linux-gnu -mcpu=itanium2 -O2 -verify-machineinstrs < %s -o %t.elf.s
; RUN: llvm-ias -N so -F ELF64 -X explicit -o %t.elf.o %t.elf.s
; RUN: llvm-readobj --unwind %t.elf.o | FileCheck %s --check-prefix=ELFUNW
; RUN: opt -mtriple=ia64-unknown-linux-gnu -mcpu=itanium2 -passes="print<cost-model>" -cost-kind=code-size -disable-output < %s 2>&1 | FileCheck %s --check-prefix=COST

declare i64 @ext_a(ptr, i64)
declare i64 @ext_b(ptr, i64)

; 1. Pillar 4: Relocate trailing non-fallthrough stack-check failure call block
;    before an earlier non-fallthrough block so no trailing `break.m 0` SCRA
;    sentinel bundle is emitted.
; WIN-LABEL: .gs_reloc_no_sentinel:
; WIN-NOT: break.m 0
; WIN: br.call.{{.*}} b0 = .__security_check_cookie
; WIN-NOT: break.m 0
; WIN: .endp .gs_reloc_no_sentinel
;
; ELF-LABEL: gs_reloc_no_sentinel:
; ELF-NOT: break.m 0
; ELF: br.call.{{.*}} b0 = __stack_chk_fail
; ELF-NOT: break.m 0
; ELF: .endp gs_reloc_no_sentinel
define i64 @gs_reloc_no_sentinel(i64 %cond, i64 %x) sspreq {
entry:
  %buf = alloca [32 x i8], align 8
  %c = icmp eq i64 %cond, 0
  br i1 %c, label %arm_a, label %arm_b

arm_a:
  %r1 = call i64 @ext_a(ptr %buf, i64 %x)
  ret i64 %r1

arm_b:
  %r2 = call i64 @ext_b(ptr %buf, i64 %x)
  ret i64 %r2
}

; 2. Pillar 5: Format A8 `imm - 1` folds for signed/unsigned `<` and `>=`
;    comparisons (`x <s 128`, `x <s -127`, `x <u 2`, `x <u 0xFFFFFFFD`,
;    `x >=u 128`) without materializing the RHS constant into a register.
; ELF-LABEL: cmp_s64_lt_128:
; ELF-NOT: adds r{{[0-9]+}} = 128, r0
; ELF: cmp.lt p{{[0-9]+}}, p{{[0-9]+}} = 127, r32
; ELF: br.ret.sptk.many b0
define i64 @cmp_s64_lt_128(i64 %x) {
  %c = icmp slt i64 %x, 128
  %r = select i1 %c, i64 11, i64 22
  ret i64 %r
}

; ELF-LABEL: cmp_s32_lt_neg127:
; ELF-NOT: adds r{{[0-9]+}} = -127, r0
; ELF: cmp4.lt p{{[0-9]+}}, p{{[0-9]+}} = -128, r32
; ELF: br.ret.sptk.many b0
define i64 @cmp_s32_lt_neg127(i32 %x) {
  %c = icmp slt i32 %x, -127
  %r = select i1 %c, i64 11, i64 22
  ret i64 %r
}

; ELF-LABEL: cmp_u32_lt_2:
; ELF-NOT: adds r{{[0-9]+}} = 2, r0
; ELF: cmp4.ltu p{{[0-9]+}}, p{{[0-9]+}} = 1, r32
; ELF: br.ret.sptk.many b0
define i64 @cmp_u32_lt_2(i32 %x) {
  %c = icmp ult i32 %x, 2
  %r = select i1 %c, i64 11, i64 22
  ret i64 %r
}

; ELF-LABEL: cmp_u32_lt_neg3:
; ELF-NOT: adds r{{[0-9]+}} = -3, r0
; ELF: cmp4.ltu p{{[0-9]+}}, p{{[0-9]+}} = -4, r32
; ELF: br.ret.sptk.many b0
define i64 @cmp_u32_lt_neg3(i32 %x) {
  %c = icmp ult i32 %x, -3
  %r = select i1 %c, i64 11, i64 22
  ret i64 %r
}

; ELF-LABEL: cmp_u64_uge_128:
; ELF-NOT: adds r{{[0-9]+}} = 128, r0
; ELF: cmp.ltu p{{[0-9]+}}, p{{[0-9]+}} = 127, r32
; ELF: br.ret.sptk.many b0
define i64 @cmp_u64_uge_128(i64 %x) {
  %c = icmp uge i64 %x, 128
  %r = select i1 %c, i64 11, i64 22
  ret i64 %r
}

; 3. Pillar 5 boundary safety: out-of-range immediates (`-128`, `129`,
;    `0xFFFFFF80`) must never underflow or wrap into imm8.
; ELF-LABEL: cmp_s64_lt_neg128_nowrap:
; ELF: adds [[C:r[0-9]+]] = -128, r0
; ELF: cmp.lt p{{[0-9]+}}, p{{[0-9]+}} = r32, [[C]]
; ELF: br.ret.sptk.many b0
define i64 @cmp_s64_lt_neg128_nowrap(i64 %x) {
  %c = icmp slt i64 %x, -128
  %r = select i1 %c, i64 11, i64 22
  ret i64 %r
}

; ELF-LABEL: cmp_u32_lt_129_nowrap:
; ELF: adds [[C:r[0-9]+]] = 129, r0
; ELF: cmp4.ltu p{{[0-9]+}}, p{{[0-9]+}} = r32, [[C]]
; ELF: br.ret.sptk.many b0
define i64 @cmp_u32_lt_129_nowrap(i32 %x) {
  %c = icmp ult i32 %x, 129
  %r = select i1 %c, i64 11, i64 22
  ret i64 %r
}

; ELF-LABEL: cmp_u32_lt_neg128_nowrap:
; ELF-NOT: cmp4.ltu p{{[0-9]+}}, p{{[0-9]+}} = {{[-0-9]+}}, r32
; ELF: cmp4.ltu p{{[0-9]+}}, p{{[0-9]+}} = r32, r{{[0-9]+}}
; ELF: br.ret.sptk.many b0
define i64 @cmp_u32_lt_neg128_nowrap(i32 %x) {
  %c = icmp ult i32 %x, -128
  %r = select i1 %c, i64 11, i64 22
  ret i64 %r
}

; 4. Pillar 6 (leaf zero-alloc `ar.lc` scratch save + `sor=8` SWP gate):
;    A simple 2-stage counted reduction loop is gated out of `sor=8` SWP
;    (`NumStages < 3 && DeltaII < 2`) and saves/restores `ar.lc` in an unused
;    volatile scratch GR (`r14..r31`) with zero `alloc` and a valid SCRA P3
;    `lc_gr` unwind descriptor.
; ELF-LABEL: leaf_cloop_no_alloc:
; ELF-NOT: alloc r{{[0-9]+}} = ar.pfs
; ELF-NOT: br.ctop
; ELF: .save ar.lc, [[LCGR:r(1[4-9]|2[0-9]|3[01])]]
; ELF: mov.i [[LCGR]] = ar.lc
; ELF: br.cloop.sptk.
; ELF: mov.i ar.lc = [[LCGR]]
; ELF: br.ret.sptk.many b0
;
; WIN-LABEL: .leaf_cloop_no_alloc:
; WIN-NOT: alloc r{{[0-9]+}} = ar.pfs
; WIN-NOT: br.ctop
; WIN: .save ar.lc, [[WLCGR:r(1[4-9]|2[0-9]|3[01])]]
; WIN: mov.i [[WLCGR]] = ar.lc
; WIN: br.cloop.sptk.
; WIN: mov.i ar.lc = [[WLCGR]]
; WIN: br.ret.sptk.many b0
define i64 @leaf_cloop_no_alloc(ptr nocapture readonly %p, i64 %n) {
entry:
  %cmp0 = icmp sgt i64 %n, 0
  br i1 %cmp0, label %loop, label %exit

loop:
  %i = phi i64 [ 0, %entry ], [ %inc, %loop ]
  %sum = phi i64 [ 0, %entry ], [ %add, %loop ]
  %gep = getelementptr inbounds i64, ptr %p, i64 %i
  %val = load i64, ptr %gep, align 8
  %add = add i64 %sum, %val
  %inc = add nuw nsw i64 %i, 1
  %cond = icmp slt i64 %inc, %n
  br i1 %cond, label %loop, label %exit

exit:
  %res = phi i64 [ 0, %entry ], [ %add, %loop ]
  ret i64 %res
}

; 5. Pillar 6 (`sor=8` SWP tiny constant trip-count gate):
;    A 3-stage counted loop with known constant trip count 3 (< NumStages + 2)
;    must stay `br.cloop` instead of allocating `sor=8` rotating GRs.
; ELF-LABEL: tiny_trip_no_swp:
; ELF-NOT: br.ctop
; ELF: br.cloop.sptk.
; ELF: br.ret.sptk.many b0
define i64 @tiny_trip_no_swp(ptr nocapture readonly %p, i64 %k) {
entry:
  br label %loop

loop:
  %i = phi i64 [ 0, %entry ], [ %inc, %loop ]
  %sum = phi i64 [ 0, %entry ], [ %add, %loop ]
  %gep = getelementptr inbounds i64, ptr %p, i64 %i
  %val = load i64, ptr %gep, align 8
  %mix = xor i64 %val, %k
  %add = add i64 %sum, %mix
  %inc = add nuw nsw i64 %i, 1
  %cond = icmp slt i64 %inc, 3
  br i1 %cond, label %loop, label %exit

exit:
  ret i64 %add
}

; 6. Pillar 6 (TTI code-size costs for non-constant integer div/rem):
; COST-LABEL: 'tti_div_rem_costs'
; COST: Cost Model: Found an estimated cost of 48 for instruction: %q32 = sdiv i32
; COST: Cost Model: Found an estimated cost of 72 for instruction: %q64 = udiv i64
; COST: Cost Model: Found an estimated cost of 54 for instruction: %r32 = srem i32
; COST: Cost Model: Found an estimated cost of 80 for instruction: %r64 = urem i64
define i64 @tti_div_rem_costs(i32 %a32, i32 %b32, i64 %a64, i64 %b64) {
entry:
  %q32 = sdiv i32 %a32, %b32
  %q64 = udiv i64 %a64, %b64
  %r32 = srem i32 %a32, %b32
  %r64 = urem i64 %a64, %b64
  %z0 = zext i32 %q32 to i64
  %z1 = zext i32 %r32 to i64
  %s0 = add i64 %z0, %q64
  %s1 = add i64 %z1, %r64
  %s = add i64 %s0, %s1
  ret i64 %s
}

; Verify SCRA unwind descriptors (both WinCOFF v3 and ELF v1) decode cleanly
; including P3 lc_gr(gr=r14..r31) for the zero-alloc leaf ar.lc save.
; WINUNW-NOT: ValidationError
; WINUNW: Version: 3
; WINUNW: lc_gr(gr=r{{1[4-9]|2[0-9]|3[01]}})
; WINUNW-NOT: ValidationError

; ELFUNW-NOT: ValidationError
; ELFUNW: Version: 1
; ELFUNW: lc_gr(gr=r{{1[4-9]|2[0-9]|3[01]}})
; ELFUNW-NOT: ValidationError
