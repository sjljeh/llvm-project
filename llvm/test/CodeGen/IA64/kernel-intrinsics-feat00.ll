; RUN: llc -mtriple=ia64-pc-windows-msvc -verify-machineinstrs < %s | FileCheck --check-prefix=ASM %s
; RUN: llc -mtriple=ia64-pc-windows-msvc -enable-new-pm -verify-machineinstrs < %s | FileCheck --check-prefix=ASM %s
; RUN: llc -mtriple=ia64-pc-windows-msvc -filetype=obj < %s | llvm-readobj --symbols - | FileCheck --check-prefix=OBJ %s

declare void @llvm.ia64.fci(ptr)
declare i64 @llvm.ia64.getreg(i32)
declare void @llvm.ia64.setreg(i32, i64)
declare i64 @llvm.ia64.cmp8xchg16.acq(ptr, i64, i64, i64)
declare i64 @llvm.ia64.cmp8xchg16.rel(ptr, i64, i64, i64)
declare i64 @llvm.ia64.thash(i64)
declare i64 @llvm.ia64.tpa(i64)
declare void @llvm.ia64.ptcl(i64, i64)
declare void @llvm.ia64.loadrs()
declare ptr @llvm.ia64.ntcurrentteb()
declare void @llvm.debugtrap()
declare void @external_barrier()

; ASM-LABEL: .test_fci_and_tlb:
; ASM: fc.i
; ASM: thash
; ASM: tpa
; ASM: ptc.l
; ASM: loadrs
define i64 @test_fci_and_tlb(ptr %p, i64 %va, i64 %sz) {
entry:
  call void @llvm.ia64.fci(ptr %p)
  %h = call i64 @llvm.ia64.thash(i64 %va)
  %pa = call i64 @llvm.ia64.tpa(i64 %va)
  call void @llvm.ia64.ptcl(i64 %va, i64 %sz)
  call void @llvm.ia64.loadrs()
  %sum = add i64 %h, %pa
  ret i64 %sum
}

; ASM-LABEL: .test_indirect_regs:
; ASM: mov {{r[0-9]+}} = cpuid[
; ASM: mov rr[
; ASM: mov pkr[
define i64 @test_indirect_regs(i64 %val) {
entry:
  %id = call i64 @llvm.ia64.getreg(i32 3332)
  call void @llvm.ia64.setreg(i32 6147, i64 %val)
  call void @llvm.ia64.setreg(i32 5122, i64 %val)
  ret i64 %id
}

; ASM-LABEL: .test_cmp8xchg16:
; ASM: mov.m ar.ccv =
; ASM: mov.m ar.csd =
; ASM: cmp8xchg16.acq
; ASM: cmp8xchg16.rel
define i64 @test_cmp8xchg16(ptr %p, i64 %hi, i64 %lo, i64 %cmp) {
entry:
  %a = call i64 @llvm.ia64.cmp8xchg16.acq(ptr %p, i64 %hi, i64 %lo, i64 %cmp)
  %b = call i64 @llvm.ia64.cmp8xchg16.rel(ptr %p, i64 %hi, i64 %lo, i64 %a)
  ret i64 %b
}

; ASM-LABEL: .test_teb_chained:
; ASM: mov {{r[0-9]+}} = r13
; ASM: br.call.sptk.many b0 = .external_barrier
; ASM: mov {{r[0-9]+}} = r13
define i64 @test_teb_chained() {
entry:
  %t1 = call ptr @llvm.ia64.ntcurrentteb()
  call void @external_barrier()
  %t2 = call ptr @llvm.ia64.ntcurrentteb()
  %i1 = ptrtoint ptr %t1 to i64
  %i2 = ptrtoint ptr %t2 to i64
  %r = add i64 %i1, %i2
  ret i64 %r
}

; ASM-LABEL: .test_debugtrap:
; ASM: break.m 524310
define void @test_debugtrap() {
entry:
  call void @llvm.debugtrap()
  ret void
}

; Windows COFF function alias emits both bare Plabel alias and dot-prefixed
; code-entry alias.
@func_alias = alias i64 (ptr, i64, i64), ptr @test_fci_and_tlb

; OBJ-DAG: Name: @feat.00
; OBJ-DAG: Name: func_alias
; OBJ-DAG: Name: .func_alias

!llvm.module.flags = !{!0}
!0 = !{i32 2, !"Kernel", i32 1}
