; RUN: llc -mtriple=ia64-unknown-linux-gnu -mcpu=itanium2 -O2 -verify-machineinstrs < %s | FileCheck --check-prefix=IT2 %s
; RUN: llc -mtriple=ia64-unknown-linux-gnu -mcpu=poulson -O2 -enable-new-pm -verify-machineinstrs < %s | FileCheck --check-prefix=POULSON %s
; RUN: llc -mtriple=ia64-unknown-linux-gnu -mcpu=itanium2 -O2 -verify-machineinstrs < %s -o %t.s
; RUN: llvm-ias -N so -F ELF64 -X explicit -o %t.o %t.s

; 1. Pure leaf function elides alloc and sp frame adjustment (single bundle).
; IT2-LABEL: leaf_add:
; IT2-NOT: alloc
; IT2-NOT: adds r12
; IT2: add r8 =
; IT2: br.ret.sptk.many b0
define i64 @leaf_add(i64 %a, i64 %b) {
  %r = add i64 %a, %b
  ret i64 %r
}

; 2. True side-effecting diamond if-converted with dual predicates (pT, pF)
;    and zero conditional branches.
; IT2-LABEL: diamond_store:
; IT2: cmp.lt.unc {{p[0-9]+}}, {{p[0-9]+}} =
; IT2-NOT: br.cond
; IT2: ({{p[0-9]+}}) st8 [{{r[0-9]+}}] =
; IT2: ({{p[0-9]+}}) st8 [{{r[0-9]+}}] =
; IT2: br.ret.sptk.many b0
; POULSON-LABEL: diamond_store:
; POULSON-NOT: br.cond
define void @diamond_store(i64 %a, i64 %b, ptr %p, ptr %q, i64 %v1, i64 %v2) {
entry:
  %c = icmp slt i64 %a, %b
  br i1 %c, label %then, label %else
then:
  %t1 = add i64 %v1, 1
  store i64 %t1, ptr %p, align 8
  br label %exit
else:
  %e1 = sub i64 %v2, 1
  store i64 %e1, ptr %q, align 8
  br label %exit
exit:
  ret void
}

; 3. Callee-saved predicate register live across a call (saves/restores pr).
declare void @ext_bar()

; IT2-LABEL: csr_pred_across_call:
; IT2: .save pr, r{{[0-9]+}}
; IT2: mov r{{[0-9]+}} = pr
; IT2: mov pr = r{{[0-9]+}}, 65598
define i64 @csr_pred_across_call(i64 %a, i64 %b, i64 %x, i64 %y) {
entry:
  %c = call i1 asm "cmp.eq $0, p0 = $1, $2", "=c,r,r"(i64 %a, i64 %b)
  call void @ext_bar()
  %r = select i1 %c, i64 %x, i64 %y
  ret i64 %r
}
