; RUN: llc -mtriple=ia64-pc-windows-msvc -mcpu=itanium2 -O2 -verify-machineinstrs < %s \
; RUN:   | FileCheck %s --check-prefixes=CHECK,WIN
; RUN: llc -mtriple=ia64-unknown-linux-gnu -mcpu=itanium2 -O2 -verify-machineinstrs < %s \
; RUN:   | FileCheck %s --check-prefixes=CHECK,ELF
; RUN: llc -mtriple=ia64-pc-windows-msvc -mcpu=itanium2 -O2 -enable-new-pm -verify-machineinstrs < %s \
; RUN:   | FileCheck %s --check-prefixes=CHECK,WIN
; RUN: llc -mtriple=ia64-pc-windows-msvc -mcpu=itanium2 -O2 < %s -o %t.s
; RUN: llvm-ias -N so -F COFF32_PLUS -X explicit -o %t.obj %t.s

declare i64 @ext_sink(i64)
declare void @ext_notify(i64)

; ---------------------------------------------------------------------------
; Test 1: Short-circuit || ladder on locally-computed values -> parallel
;         `.or.andcm` with dependency-free `cmp.eq.unc p0, pT = r0, r0`
;         pre-init hiding behind the earlier ALU/load cycle.
; ---------------------------------------------------------------------------
define i64 @parcmp_or_ladder_preinit(i64 %a0, i64 %b0, i64 %c0, i64 %x) {
; WIN-LABEL: .proc .parcmp_or_ladder_preinit
; ELF-LABEL: .proc parcmp_or_ladder_preinit
; CHECK:     cmp.eq.unc [[PF:p[0-9]+]], [[PT:p[0-9]+]] = r0, r0
; CHECK:     cmp.eq.or.andcm [[PT]], [[PF]] = 0, r{{[0-9]+}}
; CHECK:     cmp.eq.or.andcm [[PT]], [[PF]] = 0, r{{[0-9]+}}
; CHECK:     cmp.eq.or.andcm [[PT]], [[PF]] = 0, r{{[0-9]+}}
entry:
  %a = xor i64 %a0, 17
  %b = xor i64 %b0, 31
  %c = xor i64 %c0, 63
  %c1 = icmp eq i64 %a, 0
  br i1 %c1, label %early, label %chk2

chk2:
  %c2 = icmp eq i64 %b, 0
  br i1 %c2, label %early, label %chk3

chk3:
  %c3 = icmp eq i64 %c, 0
  br i1 %c3, label %early, label %work

early:
  %e = add i64 %a, %b
  %r0 = call i64 @ext_sink(i64 %e)
  ret i64 %r0

work:
  %s1 = add i64 %a, %b
  %s2 = add i64 %s1, %c
  %s3 = add i64 %s2, %x
  %r1 = call i64 @ext_sink(i64 %s3)
  ret i64 %r1
}

; ---------------------------------------------------------------------------
; Test 2: Short-circuit && ladder with non-tiny body -> .or.andcm collapse.
; ---------------------------------------------------------------------------
define i64 @parcmp_and_ladder(i64 %a, i64 %b, i64 %c, i64 %x) {
; WIN-LABEL: .proc .parcmp_and_ladder
; ELF-LABEL: .proc parcmp_and_ladder
; CHECK:     cmp.{{(eq|ne)}}.or.andcm p{{[0-9]+}}, p{{[0-9]+}} = 0, r{{[0-9]+}}
entry:
  %c1 = icmp ne i64 %a, 0
  br i1 %c1, label %chk2, label %fail

chk2:
  %c2 = icmp ne i64 %b, 0
  br i1 %c2, label %chk3, label %fail

chk3:
  %c3 = icmp ne i64 %c, 0
  br i1 %c3, label %work, label %fail

work:
  %t1 = add i64 %a, %b
  %t2 = xor i64 %t1, %c
  %t3 = add i64 %t2, %x
  %r = call i64 @ext_sink(i64 %t3)
  ret i64 %r

fail:
  %e = call i64 @ext_sink(i64 -1)
  ret i64 %e
}

; ---------------------------------------------------------------------------
; Test 3: Asymmetric `a == 0 || b < c` -> swap anchor to `cmp.lt.unc` and
;         fold `cmp.eq` into `cmp.eq.or.andcm`.
; ---------------------------------------------------------------------------
define i64 @parcmp_swap_cmp_lt_eq(i64 %a, i64 %b, i64 %c, ptr %out) {
; WIN-LABEL: .proc .parcmp_swap_cmp_lt_eq
; ELF-LABEL: .proc parcmp_swap_cmp_lt_eq
; CHECK:     cmp.lt.unc p{{[0-9]+}}, [[P:p[0-9]+]] = r33, r34
; CHECK:     cmp.eq.or.andcm p{{[0-9]+}}, [[P]] = 0, r32
; CHECK:     ([[P]]) br.cond
entry:
  %c1 = icmp eq i64 %a, 0
  br i1 %c1, label %hit, label %chk2

chk2:
  %c2 = icmp slt i64 %b, %c
  br i1 %c2, label %hit, label %miss

hit:
  %rh = call i64 @ext_sink(i64 1)
  ret i64 %rh

miss:
  store volatile i64 %a, ptr %out, align 8
  %d = sub i64 %b, %c
  call void @ext_notify(i64 %d)
  %rm = call i64 @ext_sink(i64 %d)
  ret i64 %rm
}

; ---------------------------------------------------------------------------
; Test 4: Dead-path de-predication of outgoing call argument setup.
;         `(p) mov out0 = arg` is dead when `!p`, so de-predicating packs it
;         into the earlier cycle and lets `cmp.eq.unc` + `(p) br.call`
;         co-issue in 0 cycles!
; ---------------------------------------------------------------------------
define i64 @depredicate_dead_call_arg(ptr %flagp, i64 %arg, i64 %retv) {
; WIN-LABEL: .proc .depredicate_dead_call_arg
; ELF-LABEL: .proc depredicate_dead_call_arg
; CHECK-NOT: (p{{[1-9][0-9]*}}) adds r{{[0-9]+}} = 0, r33
; CHECK:     mov r{{[0-9]+}} = r33
; CHECK:     cmp4.eq.unc [[P:p[0-9]+]], p0 = 0, r{{[0-9]+}}
; CHECK-NOT: ;;
; CHECK:     ([[P]]) br.call
entry:
  %f = load i8, ptr %flagp, align 1
  %z = icmp eq i8 %f, 0
  br i1 %z, label %do_call, label %done

do_call:
  call void @ext_notify(i64 %arg)
  br label %done

done:
  ret i64 %retv
}

; ---------------------------------------------------------------------------
; Test 5: Dead-path de-predication on complement-branched arm:
;         `movl` materializing a large constant is dead on the taken exit.
; ---------------------------------------------------------------------------
define i64 @depredicate_dead_branch_imm(ptr %p, ptr %q, i64 %x) {
; WIN-LABEL: .proc .depredicate_dead_branch_imm
; ELF-LABEL: .proc depredicate_dead_branch_imm
; CHECK-NOT: (p{{[1-9][0-9]*}}) movl
; CHECK:     {{^[[:space:]]+}}movl r{{[0-9]+}} = 305419896
entry:
  %v = load i64, ptr %p, align 8
  %z = icmp eq i64 %v, 0
  br i1 %z, label %arm_const, label %arm_other

arm_const:
  store volatile i64 1, ptr %q, align 8
  %r1 = call i64 @ext_sink(i64 305419896)
  ret i64 %r1

arm_other:
  call void @ext_notify(i64 %x)
  ret i64 0
}

; ---------------------------------------------------------------------------
; Test 6 (Negative soundness test): Destination register `r8` IS live on `!p`
;         path, so the predicated move into `r8` MUST remain predicated!
; ---------------------------------------------------------------------------
define i64 @no_depredicate_live_dest(ptr %p, i64 %orig) {
; WIN-LABEL: .proc .no_depredicate_live_dest
; ELF-LABEL: .proc no_depredicate_live_dest
; CHECK:     (p{{[1-9][0-9]*}}) adds r8 = 0, r{{[0-9]+}}
entry:
  %v = load i64, ptr %p, align 8
  %z = icmp eq i64 %v, 0
  %res = select i1 %z, i64 42, i64 %orig
  ret i64 %res
}
