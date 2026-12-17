; RUN: llc -mtriple=riscv64-pc-windows-msvc -verify-machineinstrs < %s | FileCheck %s --check-prefix=WIN-RVA22
; RUN: llc -mtriple=riscv64-pc-windows-msvc -mattr=+zacas -verify-machineinstrs < %s | FileCheck %s --check-prefix=WIN-ZACAS
; RUN: llc -mtriple=riscv64-pc-windows-msvc -mattr=+zacas -O0 -verify-machineinstrs < %s | FileCheck %s --check-prefix=WIN-ZACAS-O0
; RUN: llc -mtriple=riscv64-unknown-linux-gnu -mattr=+a -verify-machineinstrs < %s | FileCheck %s --check-prefix=ELF-NOZACAS

; Verify 128-bit atomics on Windows RISC-V64:
; - Pure RVA22 (no Zacas): cmpxchg i128 lowers to __riscv_cas128.
; - +zacas (-O2 and -O0): cmpxchg/load/store/atomicrmw i128 emit amocas.q with
;   even-numbered GPR pairs.
; - ELF without Zacas remains unchanged (__atomic_compare_exchange_16).

define dso_local { i128, i1 } @cas128_seq_cst(ptr %p, i128 %cmp, i128 %new) {
; WIN-RVA22-LABEL:    cas128_seq_cst:
; WIN-RVA22:          call __riscv_cas128
; WIN-RVA22-NOT:      __atomic_compare_exchange_16
;
; WIN-ZACAS-LABEL:    cas128_seq_cst:
; WIN-ZACAS:          fence rw, rw
; WIN-ZACAS:          amocas.q.aqrl {{(a0|a2|a4|a6|t1|t3|t5|s0|s2|s4|s6|s8|s10)}}, {{(a0|a2|a4|a6|t1|t3|t5|s0|s2|s4|s6|s8|s10)}}, (a1)
; WIN-ZACAS-NOT:      __riscv_cas128
;
; WIN-ZACAS-O0-LABEL: cas128_seq_cst:
; WIN-ZACAS-O0:       fence rw, rw
; WIN-ZACAS-O0:       amocas.q.aqrl
;
; ELF-NOZACAS-LABEL:  cas128_seq_cst:
; ELF-NOZACAS:        call __atomic_compare_exchange_16
entry:
  %r = cmpxchg ptr %p, i128 %cmp, i128 %new seq_cst seq_cst
  ret { i128, i1 } %r
}

define dso_local i128 @load128_seq_cst(ptr %p) {
; WIN-ZACAS-LABEL: load128_seq_cst:
; WIN-ZACAS:       amocas.q
entry:
  %v = load atomic i128, ptr %p seq_cst, align 16
  ret i128 %v
}

define dso_local void @store128_seq_cst(ptr %p, i128 %v) {
; WIN-ZACAS-LABEL: store128_seq_cst:
; WIN-ZACAS:       amocas.q
entry:
  store atomic i128 %v, ptr %p seq_cst, align 16
  ret void
}

define dso_local i128 @add128_seq_cst(ptr %p, i128 %v) {
; WIN-ZACAS-LABEL: add128_seq_cst:
; WIN-ZACAS:       amocas.q.aqrl
entry:
  %r = atomicrmw add ptr %p, i128 %v seq_cst, align 16
  ret i128 %r
}
