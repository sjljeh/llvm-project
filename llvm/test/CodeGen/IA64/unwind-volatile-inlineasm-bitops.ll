; RUN: llc -mtriple=ia64-unknown-linux-gnu -mattr=+constant-gp -O2 -verify-machineinstrs < %s | FileCheck --check-prefix=ASM %s
; RUN: llc -mtriple=ia64-unknown-linux-gnu -mattr=+constant-gp -O2 -enable-new-pm -verify-machineinstrs < %s | FileCheck --check-prefix=ASM %s
; RUN: llc -mtriple=ia64-unknown-linux-gnu -mattr=+constant-gp -O2 -filetype=obj < %s | llvm-readobj -r - | FileCheck --check-prefix=REL %s

declare void @noreturn_abort() noreturn
declare i32 @__gxx_personality_v0(...)
declare void @may_throw()
declare i64 @llvm.fshl.i64(i64, i64, i64)
declare i64 @llvm.cttz.i64(i64, i1)
declare i64 @llvm.ctlz.i64(i64, i1)
declare double @llvm.sqrt.f64(double)

; 1. ELF C++ resume lowers cleanly via RuntimeLibcalls (_Unwind_Resume).
; REL: Section ({{[0-9]+}}) .rela.text
; REL: R_IA_64_PCREL21B _Unwind_Resume
; REL: Section ({{[0-9]+}}) .rela.IA_64.unwind
; REL: R_IA_64_SEGREL64LSB .IA_64.unwind_info
define void @test_elf_personality() personality ptr @__gxx_personality_v0 {
entry:
  invoke void @may_throw() to label %ok unwind label %lpad
ok:
  ret void
lpad:
  %lp = landingpad { ptr, i32 } cleanup
  resume { ptr, i32 } %lp
}

; 2. P0-2: FP truncating store rounds via fma.s.s0 before stfs.
; ASM-LABEL: test_truncstore_f32:
; ASM: fma.s.s0
; ASM: stfs
define void @test_truncstore_f32(double %d, ptr %p) {
  %f = fptrunc double %d to float
  store float %f, ptr %p, align 4
  ret void
}

; 3. P0-4: Noreturn final call bundle gets a trailing sentinel bundle.
; ASM-LABEL: test_noreturn_sentinel:
; ASM: br.call.sptk.many b0 = noreturn_abort
; ASM: break.m 0
define void @test_noreturn_sentinel() {
  call void @noreturn_abort()
  unreachable
}

; 4. P0-6: Ordered volatile FP loads and stores.
; ASM-LABEL: test_volatile_fp:
; ASM: ld4.acq
; ASM-DAG: setf.s
; ASM-DAG: getf.d
; ASM: st8.rel
define float @test_volatile_fp(ptr %pf, ptr %pd, double %dv) {
  %fv = load volatile float, ptr %pf, align 4
  store volatile double %dv, ptr %pd, align 8
  ret float %fv
}

; 5. P1-9: GCC IA-64 inline-asm constraints and %r/%F modifiers.
; ASM-LABEL: test_inline_asm_mods:
; ASM: add r{{[0-9]+}} = r0, r{{[0-9]+}}
define i64 @test_inline_asm_mods(i64 %x) {
  %r = call i64 asm "add $0 = ${1:r}, $2", "=r,rO,r"(i64 0, i64 %x)
  ret i64 %r
}

; 6. P3-14: Single-cycle shrp rotate, popcnt cttz, getf.exp ctlz, 2-insn 0.5 fsqrt.
; ASM-LABEL: test_epic_bitops:
; ASM-DAG: shrp
; ASM-DAG: popcnt
; ASM-DAG: getf.exp
; ASM: br.ret.sptk.many b0
define i64 @test_epic_bitops(i64 %a, i64 %b) {
  %rot = call i64 @llvm.fshl.i64(i64 %a, i64 %b, i64 13)
  %tz = call i64 @llvm.cttz.i64(i64 %a, i1 false)
  %lz = call i64 @llvm.ctlz.i64(i64 %b, i1 true)
  %s1 = add i64 %rot, %tz
  %s2 = add i64 %s1, %lz
  ret i64 %s2
}

; ASM-LABEL: test_fsqrt_half:
; ASM: setf.exp
define double @test_fsqrt_half(double %x) {
  %r = call double @llvm.sqrt.f64(double %x)
  ret double %r
}
