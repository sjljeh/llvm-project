; RUN: llc -mtriple=ia64-pc-windows-msvc -mcpu=itanium2 -O2 -verify-machineinstrs < %s | FileCheck %s --check-prefix=WIN
; RUN: llc -mtriple=ia64-pc-windows-msvc -mcpu=itanium2 -O2 -enable-new-pm -verify-machineinstrs < %s | FileCheck %s --check-prefix=WIN
; RUN: llc -mtriple=ia64-pc-windows-msvc -mcpu=itanium2 -O2 -verify-machineinstrs < %s -o %t.win.s
; RUN: llvm-ias -N so -F COFF32_PLUS -X explicit -o %t.win.o %t.win.s
; RUN: llvm-readobj --unwind %t.win.o | FileCheck %s --check-prefix=WINUNW
; RUN: llc -mtriple=ia64-pc-windows-msvc -mcpu=itanium2 -O2 -filetype=obj -verify-machineinstrs < %s | llvm-readobj --unwind - | FileCheck %s --check-prefix=WINUNW
; RUN: llc -mtriple=ia64-pc-windows-msvc -mcpu=itanium2 -O2 -enable-new-pm -filetype=obj -verify-machineinstrs < %s | llvm-readobj --unwind - | FileCheck %s --check-prefix=WINUNW
; RUN: llc -mtriple=ia64-unknown-linux-gnu -mcpu=itanium2 -O2 -verify-machineinstrs < %s | FileCheck %s --check-prefix=ELF
; RUN: llc -mtriple=ia64-unknown-linux-gnu -mcpu=itanium2 -O2 -enable-new-pm -verify-machineinstrs < %s | FileCheck %s --check-prefix=ELF
; RUN: llc -mtriple=ia64-unknown-linux-gnu -mcpu=poulson -O2 -verify-machineinstrs < %s | FileCheck %s --check-prefix=ELF
; RUN: llc -mtriple=ia64-unknown-linux-gnu -mcpu=itanium2 -O2 -filetype=obj -verify-machineinstrs < %s | llvm-readobj --unwind - | FileCheck %s --check-prefix=ELFUNW
; RUN: opt -mtriple=ia64-unknown-linux-gnu -mcpu=itanium2 -passes="print<cost-model>" -cost-kind=code-size -disable-output < %s 2>&1 | FileCheck %s --check-prefix=COST

declare i64 @use_buf(ptr, i64)
declare i64 @use_buf_alt(ptr, i64)
declare i64 @ext_fallback(i64)
declare i64 @ext_use(i64)

; 1. P1 + P5: /GS (sspreq) function with control speculation splits cold
;    recovery blocks into .text$zy (WinCOFF) / .text.split.* (ELF), attaches
;    __GSHandlerCheck + cookie offset to both hot and cold .procs on WinCOFF,
;    and lowers the stack-protector cookie via plain ld8/st8 (no ld8.acq or
;    st8.rel serialization barriers) with @gprel(__security_cookie) on COFF.
; WIN-LABEL: .gs_spec_cold_split:
; WIN: .personality __GSHandlerCheck
; WIN-NOT: ld8.acq
; WIN-NOT: st8.rel
; WIN: @gprel(__security_cookie)
; WIN-NOT: ld8.acq
; WIN-NOT: st8.rel
; WIN: ld8.s r{{[0-9]+}} = [r{{[0-9]+}}]
; WIN: chk.s.{{[mi]}} r{{[0-9]+}}, [[WREC:[A-Za-z0-9_.]+]]
; WIN-NOT: ld8.acq
; WIN-NOT: st8.rel
; WIN: .handlerdata
; WIN: .endp .gs_spec_cold_split
; WIN: .section .text$zy,"xr"
; WIN: [[WREC]]:
; WIN: .proc [[WREC]]
; WIN: .personality __GSHandlerCheck
; WIN: .prologue
; WIN: .body
; WIN: ld8 r{{[0-9]+}} = [r{{[0-9]+}}]
; WIN: .handlerdata
; WIN: .endp [[WREC]]
;
; ELF-LABEL: gs_spec_cold_split:
; ELF-NOT: ld8.acq
; ELF-NOT: st8.rel
; ELF: @ltoffx(__stack_chk_guard)
; ELF: ld8.mov
; ELF-NOT: ld8.acq
; ELF-NOT: st8.rel
; ELF: ld8.s r{{[0-9]+}} = [r{{[0-9]+}}]
; ELF: chk.s.{{[mi]}} r{{[0-9]+}}, [[EREC:[A-Za-z0-9_.]+]]
; ELF: .section .text.split.gs_spec_cold_split,"ax",@progbits
; ELF: [[EREC]]:
; ELF: .proc [[EREC]]
; ELF: ld8 r{{[0-9]+}} = [r{{[0-9]+}}]
; ELF: .endp [[EREC]]
define i64 @gs_spec_cold_split(ptr %p, i64 %x) sspreq {
entry:
  %buf = alloca [32 x i8], align 8
  %isnull = icmp eq ptr %p, null
  br i1 %isnull, label %side_exit, label %hot, !prof !0

hot:
  %v = load i64, ptr %p, align 8
  %sum = add i64 %v, %x
  %r = call i64 @use_buf_alt(ptr %buf, i64 %sum)
  ret i64 %r

side_exit:
  %fb = call i64 @use_buf(ptr %buf, i64 %x)
  ret i64 %fb
}

; 2. P1: Shrink-wrapped function with in-frame control speculation splits cold
;    recovery blocks into .text$zy / .text.split.* while cloning the single
;    parent prologue unwind state.
; WIN-LABEL: .shrink_wrap_spec_split:
; WIN: ld8.s r{{[0-9]+}} = [r{{[0-9]+}}]
; WIN: chk.s.{{[mi]}} r{{[0-9]+}}, [[SWREC:[A-Za-z0-9_.]+]]
; WIN: .section .text$zy,"xr"
; WIN: [[SWREC]]:
; WIN: .proc [[SWREC]]
; WIN: .prologue
; WIN: .save ar.pfs,
; WIN: .save rp,
; WIN: .body
; WIN: .endp [[SWREC]]
define i64 @shrink_wrap_spec_split(i64 %fast_cond, ptr %p, i64 %x) {
entry:
  %is_fast = icmp eq i64 %fast_cond, 0
  br i1 %is_fast, label %early_ret, label %work, !prof !1

work:
  %c = call i64 @ext_fallback(i64 %x)
  %isnull = icmp eq ptr %p, null
  br i1 %isnull, label %side_exit, label %hot, !prof !0

hot:
  %v = load i64, ptr %p, align 8
  %sum = add i64 %v, %c
  %r = call i64 @ext_use(i64 %sum)
  ret i64 %r

side_exit:
  %fb = call i64 @ext_fallback(i64 %c)
  ret i64 %fb

early_ret:
  ret i64 42
}

; 3. P4: Dual-lane stride-2 struct-walking stores with scratch-register
;    scavenging preserve 2-wide store ILP (`st4 [rB] = rV, 8`).
; ELF-LABEL: dual_lane_store_walk:
; ELF-NOT: adds r{{[0-9]+}} = 16,
; ELF-NOT: adds r{{[0-9]+}} = 20,
; ELF: st4 [r{{[0-9]+}}] = r{{[0-9]+}}, 8
; ELF: st4 [r{{[0-9]+}}] = r{{[0-9]+}}, 8
; ELF: br.ret.sptk.many b0
define void @dual_lane_store_walk(ptr nocapture %p, i32 %a, i32 %b, i32 %c, i32 %d) {
entry:
  %p0 = getelementptr inbounds i8, ptr %p, i64 8
  store i32 %a, ptr %p0, align 4
  %p1 = getelementptr inbounds i8, ptr %p, i64 12
  store i32 %b, ptr %p1, align 4
  %p2 = getelementptr inbounds i8, ptr %p, i64 16
  store i32 %c, ptr %p2, align 4
  %p3 = getelementptr inbounds i8, ptr %p, i64 20
  store i32 %d, ptr %p3, align 4
  ret void
}

; 4. P6: Narrow loop whose Bundle 0 ends Cycle 0 downgrades from 32-byte
;    alignment to 16-byte alignment (`.p2align 4`).
; ELF-LABEL: narrow_loop_align16:
; ELF-NOT: .p2align{{[ \t]+}}5
; ELF: .p2align{{[ \t]+}}4
; ELF: br.ret.sptk.many b0
define i64 @narrow_loop_align16(ptr nocapture readonly %p) {
entry:
  %v0 = load i64, ptr %p, align 8
  %c0 = icmp ne i64 %v0, 0
  br i1 %c0, label %loop, label %done
loop:
  %cur = phi ptr [ %p, %entry ], [ %nxt, %loop ]
  %acc = phi i64 [ 0, %entry ], [ %nacc, %loop ]
  %v = load i64, ptr %cur, align 8
  %nacc = add i64 %acc, %v
  %nxt = getelementptr inbounds i64, ptr %cur, i64 1
  %cond = icmp ne i64 %v, 0
  br i1 %cond, label %loop, label %done, !prof !2
done:
  %res = phi i64 [ 0, %entry ], [ %nacc, %loop ]
  ret i64 %res
}

; 5. P2: TTI code-size costs for non-constant inline Newton-Raphson integer
;    division (36 / 48) and remainder (40 / 54).
; COST-LABEL: 'int_div_rem_cost'
; COST: Cost Model: Found an estimated cost of 36 for instruction: %q32 = sdiv i32
; COST: Cost Model: Found an estimated cost of 48 for instruction: %q64 = udiv i64
; COST: Cost Model: Found an estimated cost of 40 for instruction: %r32 = srem i32
; COST: Cost Model: Found an estimated cost of 54 for instruction: %r64 = urem i64
define i64 @int_div_rem_cost(i32 %a32, i32 %b32, i64 %a64, i64 %b64) {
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

; WINUNW-NOT: ValidationError
; WINUNW: Version: 3
; WINUNW: __GSHandlerCheck
; WINUNW: prologue(rlen=0)
; WINUNW: __GSHandlerCheck
; WINUNW-NOT: ValidationError

; ELFUNW-NOT: ValidationError
; ELFUNW: Version: 1
; ELFUNW: prologue(rlen=0)
; ELFUNW-NOT: ValidationError

!0 = !{!"branch_weights", i32 1, i32 100}
!1 = !{!"branch_weights", i32 1, i32 10}
!2 = !{!"branch_weights", i32 90, i32 10}
