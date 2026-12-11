; RUN: llc -mtriple=ia64-unknown-linux-gnu -mcpu=itanium2 -O2 -verify-machineinstrs < %s | FileCheck %s --check-prefix=ELF
; RUN: llc -mtriple=ia64-unknown-linux-gnu -mcpu=poulson -O2 -verify-machineinstrs < %s | FileCheck %s --check-prefix=ELF
; RUN: llc -mtriple=ia64-unknown-linux-gnu -mcpu=itanium2 -O2 -enable-new-pm -verify-machineinstrs < %s | FileCheck %s --check-prefix=ELF
; RUN: llc -mtriple=ia64-unknown-linux-gnu -mcpu=poulson -O2 -enable-new-pm -verify-machineinstrs < %s | FileCheck %s --check-prefix=ELF
; RUN: llc -mtriple=ia64-unknown-linux-gnu -mcpu=itanium2 -O2 -ia64-enable-rotating-swp=false -verify-machineinstrs < %s | FileCheck %s --check-prefix=NOROT
; RUN: llc -mtriple=ia64-unknown-linux-gnu -mcpu=itanium2 -O2 -verify-machineinstrs < %s -o %t.elf.s
; RUN: llvm-ias -N so -F ELF64 -X explicit -o %t.elf.o %t.elf.s
; RUN: llvm-readobj --unwind %t.elf.o | FileCheck %s --check-prefix=ELFUNW
; RUN: llc -mtriple=ia64-pc-windows-msvc -mcpu=itanium2 -O2 -verify-machineinstrs < %s | FileCheck %s --check-prefix=WIN
; RUN: llc -mtriple=ia64-pc-windows-msvc -mcpu=itanium2 -O2 -enable-new-pm -verify-machineinstrs < %s | FileCheck %s --check-prefix=WIN
; RUN: llc -mtriple=ia64-pc-windows-msvc -mcpu=itanium2 -O2 -filetype=obj -verify-machineinstrs < %s | llvm-readobj --unwind - | FileCheck %s --check-prefix=WINUNW

declare i64 @llvm.fshr.i64(i64, i64, i64)
declare i64 @llvm.fshl.i64(i64, i64, i64)
declare i32 @llvm.fshr.i32(i32, i32, i32)
declare i32 @llvm.fshl.i32(i32, i32, i32)

; 1. Rotating-register `br.ctop` SWP on a 3-stage streaming 64-bit array
;    reduction with a live-across-loop incoming argument (%n used after the loop):
;    - `alloc` allocates sor=8 rotating GRs (r32..r39)
;    - Incoming args are evacuated to static stacked locals >= r40
;    - `pr` and `ar.lc` are saved/restored with SCRA unwind descriptors
;    - Preheader emits `clrrrb`, `mov pr.rot = 65536`, `mov.i ar.ec = 3`
;    - Kernel executes `(p16) ld8 r32 = [r..], 8`, `(p17) xor`, and `(p18) add`
;      ending with `br.ctop.sptk.`
; ELF-LABEL: rot_swp_sum_i64:
; ELF-DAG: .save pr, r{{[0-9]+}}
; ELF-DAG: .save ar.lc, r{{[0-9]+}}
; ELF-DAG: alloc r{{[0-9]+}} = ar.pfs, 0, {{[0-9]+}}, 0, 8
; ELF: clrrrb
; ELF: mov pr.rot = 65536
; ELF: mov.i ar.ec = 3
; ELF-DAG: (p16) ld8 r32 = [r{{[0-9]+}}]
; ELF-DAG: (p17) xor r{{[0-9]+}} =
; ELF-DAG: (p18) add r{{[0-9]+}} =
; ELF: br.ctop.sptk.
; ELF: clrrrb
; ELF: mov pr = r{{[0-9]+}}, 65598
; ELF: br.ret.sptk.many b0
;
; WIN-LABEL: .rot_swp_sum_i64:
; WIN: alloc r{{[0-9]+}} = ar.pfs, 0, {{[0-9]+}}, 0, 8
; WIN: clrrrb
; WIN: mov pr.rot = 65536
; WIN: mov.i ar.ec = 3
; WIN: br.ctop.sptk.
; WIN: clrrrb
; WIN: br.ret.sptk.many b0
;
; NOROT-LABEL: rot_swp_sum_i64:
; NOROT-NOT: clrrrb
; NOROT-NOT: mov pr.rot
; NOROT-NOT: br.ctop
; NOROT: br.cloop.sptk.
; NOROT: br.ret.sptk.many b0
define i64 @rot_swp_sum_i64(ptr nocapture readonly %p, i64 %n) {
entry:
  %cmp0 = icmp sgt i64 %n, 0
  br i1 %cmp0, label %loop, label %exit

loop:
  %i = phi i64 [ 0, %entry ], [ %inc, %loop ]
  %sum = phi i64 [ 0, %entry ], [ %add, %loop ]
  %gep = getelementptr inbounds i64, ptr %p, i64 %i
  %val = load i64, ptr %gep, align 8
  %mix = xor i64 %val, %n
  %add = add i64 %sum, %mix
  %inc = add nuw nsw i64 %i, 1
  %cond = icmp slt i64 %inc, %n
  br i1 %cond, label %loop, label %exit

exit:
  %res = phi i64 [ 0, %entry ], [ %add, %loop ]
  %out = add i64 %res, %n
  ret i64 %out
}

; 2. 3-stage predicated rotating-register `br.ctop` SWP (counting matching bytes
;    using stage predicates p16/p17 and rotating `.unc` compare predicate):
; ELF-LABEL: rot_swp_count_newlines:
; ELF: alloc r{{[0-9]+}} = ar.pfs, 0, {{[0-9]+}}, 0, 8
; ELF: clrrrb
; ELF: mov pr.rot = 65536
; ELF: mov.i ar.ec = {{[234]}}
; ELF: (p16) ld1 r32 = [r{{[0-9]+}}]
; ELF: (p17) cmp{{4?}}.eq.unc p{{[0-9]+}}, p{{[0-9]+}} = 10, r33
; ELF: br.ctop.sptk.
; ELF: clrrrb
; ELF: mov pr = r{{[0-9]+}}, 65598
; ELF: br.ret.sptk.many b0
;
; NOROT-LABEL: rot_swp_count_newlines:
; NOROT-NOT: br.ctop
; NOROT: br.cloop.sptk.
define i64 @rot_swp_count_newlines(ptr nocapture readonly %p, i64 %n) {
entry:
  %cmp0 = icmp sgt i64 %n, 0
  br i1 %cmp0, label %loop, label %exit

loop:
  %i = phi i64 [ 0, %entry ], [ %inc, %latch ]
  %cnt = phi i64 [ 0, %entry ], [ %cnt.next, %latch ]
  %gep = getelementptr inbounds i8, ptr %p, i64 %i
  %ch = load i8, ptr %gep, align 1
  %is.nl = icmp eq i8 %ch, 10
  br i1 %is.nl, label %hit, label %latch

hit:
  %inc.cnt = add i64 %cnt, 1
  br label %latch

latch:
  %cnt.next = phi i64 [ %inc.cnt, %hit ], [ %cnt, %loop ]
  %inc = add nuw nsw i64 %i, 1
  %cond = icmp slt i64 %inc, %n
  br i1 %cond, label %loop, label %exit

exit:
  %res = phi i64 [ 0, %entry ], [ %cnt.next, %latch ]
  ret i64 %res
}

; 3. FP-only rotating `br.ctop` SWP (sor=0 GRs, rotating f32+ and p16+):
; ELF-LABEL: rot_swp_fp_dot:
; ELF: alloc r{{[0-9]+}} = ar.pfs, 0, {{[0-9]+}}, 0, 0
; ELF: clrrrb
; ELF: mov pr.rot = 65536
; ELF: mov.i ar.ec = 2
; ELF-DAG: (p16) ldfd f32 =
; ELF-DAG: (p16) ldfd f34 =
; ELF-DAG: (p17) fma.d.s0 f{{[0-9]+}} = f{{33|35}}, f{{33|35}},
; ELF: br.ctop.sptk.
; ELF: clrrrb
; ELF: br.ret.sptk.many b0
define double @rot_swp_fp_dot(ptr nocapture readonly %a, ptr nocapture readonly %b, i64 %n) {
entry:
  %cmp0 = icmp sgt i64 %n, 0
  br i1 %cmp0, label %loop, label %exit

loop:
  %i = phi i64 [ 0, %entry ], [ %inc, %loop ]
  %acc = phi double [ 0.0, %entry ], [ %acc.next, %loop ]
  %pa = getelementptr inbounds double, ptr %a, i64 %i
  %pb = getelementptr inbounds double, ptr %b, i64 %i
  %va = load double, ptr %pa, align 8
  %vb = load double, ptr %pb, align 8
  %prod = fmul fast double %va, %vb
  %acc.next = fadd fast double %acc, %prod
  %inc = add nuw nsw i64 %i, 1
  %cond = icmp slt i64 %inc, %n
  br i1 %cond, label %loop, label %exit

exit:
  %res = phi double [ 0.0, %entry ], [ %acc.next, %loop ]
  ret double %res
}

; 4. `shrp` for 64-bit rotate (fshr & fshl) and two-register funnel shift:
; ELF-LABEL: shrp_rotr64:
; ELF: shrp r8 = r32, r32, 19
; ELF: br.ret.sptk.many b0
define i64 @shrp_rotr64(i64 %x) {
  %r = call i64 @llvm.fshr.i64(i64 %x, i64 %x, i64 19)
  ret i64 %r
}

; ELF-LABEL: shrp_rotl64:
; ELF: shrp r8 = r32, r32, 47
; ELF: br.ret.sptk.many b0
define i64 @shrp_rotl64(i64 %x) {
  %r = call i64 @llvm.fshl.i64(i64 %x, i64 %x, i64 17)
  ret i64 %r
}

; ELF-LABEL: shrp_funnel_pair64:
; ELF: shrp r8 = r32, r33, 24
; ELF: br.ret.sptk.many b0
define i64 @shrp_funnel_pair64(i64 %hi, i64 %lo) {
  %a = shl i64 %hi, 40
  %b = lshr i64 %lo, 24
  %r = or i64 %a, %b
  ret i64 %r
}

; 5. `mix4.r` + `shrp` for 32-bit rotate (`fshl.i32` / `fshr.i32`) and 32-bit
;    two-register funnel shift:
; ELF-LABEL: shrp_rotl32:
; ELF: mix4.r [[DUP:r[0-9]+]] = r32, r32
; ELF: shrp r8 = [[DUP]], [[DUP]], 25
; ELF: br.ret.sptk.many b0
define i32 @shrp_rotl32(i32 %x) {
  %r = call i32 @llvm.fshl.i32(i32 %x, i32 %x, i32 7)
  ret i32 %r
}

; ELF-LABEL: shrp_rotr32:
; ELF: mix4.r [[DUP:r[0-9]+]] = r32, r32
; ELF: shrp r8 = [[DUP]], [[DUP]], 11
; ELF: br.ret.sptk.many b0
define i32 @shrp_rotr32(i32 %x) {
  %r = call i32 @llvm.fshr.i32(i32 %x, i32 %x, i32 11)
  ret i32 %r
}

; ELF-LABEL: shrp_funnel_pair32:
; ELF: mix4.r [[PAIR:r[0-9]+]] = r32, r33
; ELF: shrp r8 = [[PAIR]], [[PAIR]], 16
; ELF: br.ret.sptk.many b0
define i32 @shrp_funnel_pair32(i32 %hi, i32 %lo) {
  %a = shl i32 %hi, 16
  %b = lshr i32 %lo, 16
  %r = or i32 %a, %b
  ret i32 %r
}

; 6. 32-bit word packing into 64-bit GR -> single `mix4.r`:
; ELF-LABEL: pack_u32_pair_mix4:
; ELF: mix4.r r8 = r32, r33
; ELF: br.ret.sptk.many b0
define i64 @pack_u32_pair_mix4(i64 %hi, i64 %lo) {
  %h = shl i64 %hi, 32
  %l = and i64 %lo, 4294967295
  %r = or i64 %h, %l
  ret i64 %r
}

; Verify valid ELF and WinCOFF SCRA unwind descriptors for rotating SWP procs.
; ELFUNW: UnwindInformation {
; ELFUNW:   SectionName: .IA_64.unwind
; ELFUNW-NOT: ValidationError
; WINUNW: RuntimeFunction {
; WINUNW:   StartAddress: .text+0x0
; WINUNW:   Version: 3
; WINUNW-NOT: ValidationError
