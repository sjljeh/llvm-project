; RUN: llc -mtriple=ia64-pc-windows-msvc -mcpu=itanium2 -O2 -verify-machineinstrs < %s -o %t.s
; RUN: FileCheck %s --check-prefix=ASM < %t.s
; RUN: llvm-mc -triple=ia64-pc-windows-msvc -filetype=obj %t.s -o %t.obj
; RUN: llvm-readobj --unwind %t.obj | FileCheck %s --check-prefix=UNWIND

; Verify that Windows IA-64 prologues emitting P7:spill_base + P5/P6 CSR masks
; (without P4:spill_mask) never interleave CSR modifications (fmerge.s f2..f4,
; mov r7 = r12) or faulting non-prologue memory loads before `.body`.

declare double @ext_fp(double, double)
declare void @ext_ptr(ptr)

define double @win_csr_prologue_barrier(i32 %c, double %a, double %b, ptr %p) nounwind {
; ASM-LABEL: .proc .win_csr_prologue_barrier
; ASM:       .prologue
; ASM-NOT:   fmerge.s f{{[2-5]|1[6-9]|2[0-9]|3[01]}}
; ASM-NOT:   ldfs
; ASM-NOT:   ldfd
; ASM-NOT:   ld8
; ASM:       stf.spill
; ASM:       .body
; ASM:       fmerge.s f{{[2-5]}}
; ASM:       .endp .win_csr_prologue_barrier

; UNWIND:    StartAddress: .text+0x0
; UNWIND:    P7: spill_base(
; UNWIND:    P6: fr_mem(
; UNWIND-NOT: X1:
entry:
  %s1 = call double @ext_fp(double %a, double %b)
  %lv = load float, ptr %p, align 4
  %ld = fpext float %lv to double
  %cmp = icmp sgt i32 %c, 0
  br i1 %cmp, label %early, label %late

early:
  %r1 = fadd double %s1, %a
  %r2 = fadd double %r1, %b
  %r3 = fadd double %r2, %ld
  ret double %r3

late:
  %s2 = call double @ext_fp(double %b, double %a)
  %m = fmul double %s1, %s2
  %t1 = fadd double %m, %a
  %t2 = fsub double %t1, %b
  %t3 = fadd double %t2, %ld
  ret double %t3
}

define double @win_alloca_r7_after_body(i32 %n, double %a, double %b, ptr %p) nounwind {
; ASM-LABEL: .proc .win_alloca_r7_after_body
; ASM:       .prologue
; ASM-NOT:   mov{{[[:space:]]+}}r7 = r12
; ASM-NOT:   fmerge.s f{{[2-5]|1[6-9]|2[0-9]|3[01]}}
; ASM-NOT:   ld8
; ASM:       st8.spill
; ASM:       .body
; ASM-DAG:   mov{{[[:space:]]+}}r7 = r12
; ASM-DAG:   fmerge.s f{{[2-5]}}
; ASM:       .endp .win_alloca_r7_after_body

; UNWIND:    P7: mem_stack_v(
; UNWIND:    P7: spill_base(
; UNWIND:    P5: frgr_mem(grmask=[r7],
; UNWIND-NOT: X1:
entry:
  %sz = zext i32 %n to i64
  %buf = alloca i8, i64 %sz, align 16
  call void @ext_ptr(ptr %buf)
  %s1 = call double @ext_fp(double %a, double %b)
  %x = load i64, ptr %p, align 8
  %xd = sitofp i64 %x to double
  %r1 = fadd double %s1, %a
  %r2 = fadd double %r1, %b
  %r3 = fadd double %r2, %xd
  ret double %r3
}
