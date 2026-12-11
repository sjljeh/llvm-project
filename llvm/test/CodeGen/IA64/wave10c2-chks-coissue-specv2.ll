; RUN: llc -mtriple=ia64-unknown-linux-gnu -mcpu=itanium2 -O2 -verify-machineinstrs < %s | FileCheck %s --check-prefixes=ELF,IT2
; RUN: llc -mtriple=ia64-unknown-linux-gnu -mcpu=itanium2 -O2 -enable-new-pm -verify-machineinstrs < %s | FileCheck %s --check-prefixes=ELF,IT2
; RUN: llc -mtriple=ia64-unknown-linux-gnu -mcpu=poulson -O2 -verify-machineinstrs < %s | FileCheck %s --check-prefixes=ELF,POULSON
; RUN: llc -mtriple=ia64-unknown-linux-gnu -mcpu=itanium2 -O2 -verify-machineinstrs < %s -o %t.elf.s
; RUN: llvm-ias -N so -F ELF64 -X explicit -o %t.elf.o %t.elf.s
; RUN: llvm-readobj --unwind %t.elf.o | FileCheck %s --check-prefix=ELFUNW
; RUN: llc -mtriple=ia64-unknown-linux-gnu -mcpu=itanium2 -O2 -filetype=obj -verify-machineinstrs < %s | llvm-readobj --unwind - | FileCheck %s --check-prefix=ELFUNW
; RUN: llc -mtriple=ia64-pc-windows-msvc -mcpu=itanium2 -O2 -verify-machineinstrs < %s | FileCheck %s --check-prefix=WIN
; RUN: llc -mtriple=ia64-pc-windows-msvc -mcpu=itanium2 -O2 -enable-new-pm -verify-machineinstrs < %s | FileCheck %s --check-prefix=WIN
; RUN: llc -mtriple=ia64-pc-windows-msvc -mcpu=itanium2 -O2 -verify-machineinstrs < %s -o %t.win.s
; RUN: llvm-ias -N so -F COFF32_PLUS -X explicit -o %t.win.o %t.win.s
; RUN: llvm-readobj --unwind %t.win.o | FileCheck %s --check-prefix=WINUNW
; RUN: llc -mtriple=ia64-pc-windows-msvc -mcpu=itanium2 -O2 -filetype=obj -verify-machineinstrs < %s | llvm-readobj --unwind - | FileCheck %s --check-prefix=WINUNW
; RUN: llc -mtriple=ia64-pc-windows-msvc -mcpu=itanium2 -O2 -enable-new-pm -filetype=obj -verify-machineinstrs < %s | llvm-readobj --unwind - | FileCheck %s --check-prefix=WINUNW

declare i64 @ext_two(i64, i64)
declare i64 @ext_one(i64)
declare i64 @ext_alt(i64)

; 1. P1: M-slot-heavy stop group (2 non-speculative stack loads + integer chk.s)
;    shifts integer chk.s to an I-slot (`chk.s.i`) automatically in
;    IA64BundlerPass while preserving zero DVs under llvm-ias.
; ELF-LABEL: chks_dual_unit_islot:
; ELF: ld8.s r{{[0-9]+}} = [r{{[0-9]+}}]
; ELF: chk.s.{{[mi]}} r{{[0-9]+}},
; ELF: .endp chks_dual_unit_islot
; WIN-LABEL: .chks_dual_unit_islot:
; WIN: ld8.s r{{[0-9]+}} = [r{{[0-9]+}}]
; WIN: chk.s.{{[mi]}} r{{[0-9]+}},
; WIN: .endp .chks_dual_unit_islot
define i64 @chks_dual_unit_islot(ptr %p, i64 %a0, i64 %b0, i64 %x) {
entry:
  %sa = alloca i64, align 8
  %sb = alloca i64, align 8
  store volatile i64 %a0, ptr %sa, align 8
  store volatile i64 %b0, ptr %sb, align 8
  %isnull = icmp eq ptr %p, null
  br i1 %isnull, label %cold, label %hot, !prof !0

hot:
  %v = load i64, ptr %p, align 8
  %a = load i64, ptr %sa, align 8
  %b = load i64, ptr %sb, align 8
  %s0 = add i64 %v, %a
  %s1 = add i64 %s0, %b
  %res = call i64 @ext_one(i64 %s1)
  ret i64 %res

cold:
  %fb = call i64 @ext_alt(i64 %x)
  ret i64 %fb
}

; 2. P1: Zero-split consecutive `chk.s` co-issue with `br.call` (where checked
;    registers feed call arguments and call clobbers scratch AddrReg).
; ELF-LABEL: chks_coissue_pair_and_call:
; ELF: ld8.s r{{[0-9]+}} = [r{{[0-9]+}}]
; ELF: ld8.s r{{[0-9]+}} = [r{{[0-9]+}}]
; ELF: chk.s.{{[mi]}} r{{[0-9]+}},
; ELF: chk.s.{{[mi]}} r{{[0-9]+}},
; ELF: br.call.sptk.many b0 = ext_two
; ELF: .section .text.split.chks_coissue_pair_and_call,"ax",@progbits
; ELF: .endp
; WIN-LABEL: .chks_coissue_pair_and_call:
; WIN: ld8.s r{{[0-9]+}} = [r{{[0-9]+}}]
; WIN: ld8.s r{{[0-9]+}} = [r{{[0-9]+}}]
; WIN: chk.s.{{[mi]}} r{{[0-9]+}},
; WIN: chk.s.{{[mi]}} r{{[0-9]+}},
; WIN: br.call.sptk.many b0 = .ext_two
; WIN: .section .text$zy,"xr"
; WIN: .endp
define i64 @chks_coissue_pair_and_call(ptr %p, ptr %q, i64 %x) {
entry:
  %isnull = icmp eq ptr %p, null
  br i1 %isnull, label %cold, label %hot, !prof !0

hot:
  %v1 = load i64, ptr %p, align 8
  %v2 = load i64, ptr %q, align 8
  %a1 = add i64 %v1, 1
  %a2 = add i64 %v2, 2
  %res = call i64 @ext_two(i64 %a1, i64 %a2)
  ret i64 %res

cold:
  %fb = call i64 @ext_alt(i64 %x)
  ret i64 %fb
}

; 3. P2: Running IA64LoadPairOpt BEFORE IA64ControlSpec forms post-increment
;    `ld8 [rA], 8` on adjacent struct fields first, exposing it to control
;    speculation as post-inc `ld8.s r = [r], 8` with `-8` rewind in RecBB.
; ELF-LABEL: prespec_postinc_struct_loads:
; IT2: ld8.s r{{[0-9]+}} = [r{{[0-9]+}}], {{8|16}}
; POULSON: ld8.s r{{[0-9]+}} = [r{{[0-9]+}}]
; ELF: chk.s.{{[mi]}} r{{[0-9]+}},
; ELF: .section .text.split.prespec_postinc_struct_loads,"ax",@progbits
; IT2: adds r{{[0-9]+}} = -{{8|16}}, r{{[0-9]+}}
; IT2: ld8 r{{[0-9]+}} = [r{{[0-9]+}}], {{8|16}}
; POULSON: ld8 r{{[0-9]+}} = [r{{[0-9]+}}]
; WIN-LABEL: .prespec_postinc_struct_loads:
; WIN: ld8.s r{{[0-9]+}} = [r{{[0-9]+}}], {{8|16}}
; WIN: chk.s.{{[mi]}} r{{[0-9]+}},
; WIN: .section .text$zy,"xr"
; WIN: adds r{{[0-9]+}} = -{{8|16}}, r{{[0-9]+}}
; WIN: ld8 r{{[0-9]+}} = [r{{[0-9]+}}], {{8|16}}
define i64 @prespec_postinc_struct_loads(ptr %p, i64 %x) {
entry:
  %isnull = icmp eq ptr %p, null
  br i1 %isnull, label %cold, label %hot, !prof !0

hot:
  %f0 = getelementptr inbounds i8, ptr %p, i64 8
  %v0 = load i64, ptr %f0, align 8
  %f1 = getelementptr inbounds i8, ptr %p, i64 16
  %v1 = load i64, ptr %f1, align 8
  %f2 = getelementptr inbounds i8, ptr %p, i64 24
  %v2 = load i64, ptr %f2, align 8
  %f3 = getelementptr inbounds i8, ptr %p, i64 32
  %v3 = load i64, ptr %f3, align 8
  %s0 = add i64 %v0, %v1
  %s1 = add i64 %v2, %v3
  %sum = add i64 %s0, %s1
  %res = call i64 @ext_one(i64 %sum)
  ret i64 %res

cold:
  %fb = call i64 @ext_alt(i64 %x)
  ret i64 %fb
}

; 4. P2: Chained `ld8.s -> adds 512 -> ld8.s` hoisting across a guard with
;    speculative address arithmetic consuming a depth-1 hoisted `ld8.s` result.
; ELF-LABEL: chained_lds_adds_lds_shared_chks:
; ELF: ld8.s r{{[0-9]+}} = [r{{[0-9]+}}]
; ELF: adds r{{[0-9]+}} = 512, r{{[0-9]+}}
; ELF: ld8.s r{{[0-9]+}} = [r{{[0-9]+}}]
; ELF: chk.s.{{[mi]}} r{{[0-9]+}},
; ELF: .section .text.split.chained_lds_adds_lds_shared_chks,"ax",@progbits
; ELF: ld8 r{{[0-9]+}} = [r{{[0-9]+}}]
; WIN-LABEL: .chained_lds_adds_lds_shared_chks:
; WIN: ld8.s r{{[0-9]+}} = [r{{[0-9]+}}]
; WIN: adds r{{[0-9]+}} = 512, r{{[0-9]+}}
; WIN: ld8.s r{{[0-9]+}} = [r{{[0-9]+}}]
; WIN: chk.s.{{[mi]}} r{{[0-9]+}},
; WIN: .section .text$zy,"xr"
; WIN: ld8 r{{[0-9]+}} = [r{{[0-9]+}}]
define i64 @chained_lds_adds_lds_shared_chks(ptr %pp, ptr %aux, i64 %x) {
entry:
  %isnull = icmp eq ptr %pp, null
  br i1 %isnull, label %cold, label %hot, !prof !0

hot:
  %p1 = load ptr, ptr %pp, align 8
  %p2 = getelementptr inbounds i8, ptr %p1, i64 512
  %v0 = load i64, ptr %p1, align 8
  %v1 = load i64, ptr %p2, align 8
  %u = load i64, ptr %aux, align 8
  %s0 = add i64 %v0, %v1
  %s1 = add i64 %s0, %u
  %sum = add i64 %s1, %x
  %res = call i64 @ext_one(i64 %sum)
  ret i64 %res

cold:
  %fb = call i64 @ext_alt(i64 %x)
  ret i64 %fb
}

; 5. P2: General `DstReg` scratch-register renaming unlocks speculative loading
;    on leaf early-return guards and splits leaf cold recovery into `.text$zy` /
;    `.text.split.*` with an empty `.prologue; .body`.
; ELF-LABEL: early_ret_dst_rename_leaf:
; ELF-NOT: alloc r{{[0-9]+}} = ar.pfs
; ELF: ld8.s r{{[0-9]+}} = [r{{[0-9]+}}]
; ELF: chk.s.{{[mi]}} r{{[0-9]+}},
; ELF: .section .text.split.early_ret_dst_rename_leaf,"ax",@progbits
; ELF: .endp
; WIN-LABEL: .early_ret_dst_rename_leaf:
; WIN-NOT: alloc r{{[0-9]+}} = ar.pfs
; WIN: ld8.s r{{[0-9]+}} = [r{{[0-9]+}}]
; WIN: chk.s.{{[mi]}} r{{[0-9]+}},
; WIN: .section .text$zy,"xr"
; WIN: .endp
define i64 @early_ret_dst_rename_leaf(ptr %p, ptr %q, i64 %fallback) {
entry:
  %isnull = icmp eq ptr %p, null
  br i1 %isnull, label %early_ret, label %hot, !prof !0

hot:
  %v = load i64, ptr %p, align 8
  %c = icmp eq i64 %v, 0
  br i1 %c, label %zero, label %more, !prof !0

more:
  %w = load i64, ptr %q, align 8
  %res = add i64 %v, %w
  ret i64 %res

zero:
  ret i64 5

early_ret:
  ret i64 %fallback
}

; 6. P2: Shrink-wrapped function with pre-prologue speculative load keeps its
;    outside-frame recovery block inline with SCRA state-2 unwind (`.copy_state 2`)
;    while passing `llvm-readobj --unwind` cleanly on ELF and WinCOFF.
; ELF-LABEL: shrinkwrap_preprologue_spec:
; ELF: ld8.s r{{[0-9]+}} = [r{{[0-9]+}}]
; ELF: chk.s.{{[mi]}} r{{[0-9]+}},
; ELF: .copy_state 2
; ELF-NOT: .section .text.split.shrinkwrap_preprologue_spec
; ELF: .endp shrinkwrap_preprologue_spec
; WIN-LABEL: .shrinkwrap_preprologue_spec:
; WIN: ld8.s r{{[0-9]+}} = [r{{[0-9]+}}]
; WIN: chk.s.{{[mi]}} r{{[0-9]+}},
; WIN: .copy_state 2
; WIN-NOT: .section .text$zy
; WIN: .endp .shrinkwrap_preprologue_spec
define i64 @shrinkwrap_preprologue_spec(i64 %fast_flag, ptr %p, ptr %q, i64 %x) {
entry:
  %is_fast = icmp ne i64 %fast_flag, 0
  br i1 %is_fast, label %fast_guard, label %slow_path, !prof !1

fast_guard:
  %isnull = icmp eq ptr %p, null
  br i1 %isnull, label %fast_null, label %fast_load, !prof !0

fast_load:
  %v = load i64, ptr %p, align 8
  %cmpv = icmp eq i64 %v, 0
  br i1 %cmpv, label %fast_zero, label %fast_more, !prof !0

fast_more:
  %w = load i64, ptr %q, align 8
  %r = add i64 %v, %w
  ret i64 %r

fast_zero:
  ret i64 %x

fast_null:
  ret i64 0

slow_path:
  %c = call i64 @ext_alt(i64 %x)
  %s = add i64 %c, 1
  ret i64 %s
}

; ELFUNW-NOT: ValidationError
; ELFUNW: Version: 1
; ELFUNW-NOT: ValidationError

; WINUNW-NOT: ValidationError
; WINUNW: Version: 3
; WINUNW-NOT: ValidationError

!0 = !{!"branch_weights", i32 1, i32 100}
!1 = !{!"branch_weights", i32 10, i32 1}
