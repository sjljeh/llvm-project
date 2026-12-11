; RUN: llc -mtriple=ia64-pc-windows-msvc -mcpu=itanium2 -O2 -verify-machineinstrs < %s | FileCheck %s --check-prefixes=ALL,SPEC
; RUN: llc -mtriple=ia64-pc-windows-msvc -mcpu=itanium2 -O2 -enable-new-pm -verify-machineinstrs < %s | FileCheck %s --check-prefixes=ALL,SPEC
; RUN: llc -mtriple=ia64-unknown-linux-gnu -mcpu=itanium2 -O2 -verify-machineinstrs < %s | FileCheck %s --check-prefixes=ALL,SPEC
; RUN: llc -mtriple=ia64-unknown-linux-gnu -mcpu=itanium2 -O2 -enable-new-pm -verify-machineinstrs < %s | FileCheck %s --check-prefixes=ALL,SPEC
; RUN: llc -mtriple=ia64-pc-windows-msvc -mcpu=itanium1 -O2 -verify-machineinstrs < %s | FileCheck %s --check-prefixes=ALL,SPEC
; RUN: llc -mtriple=ia64-pc-windows-msvc -mcpu=poulson -O2 -verify-machineinstrs < %s | FileCheck %s --check-prefixes=ALL,SPEC
; RUN: llc -mtriple=ia64-pc-windows-msvc -mcpu=itanium2 -O2 -ia64-enable-data-spec=false -verify-machineinstrs < %s | FileCheck %s --check-prefixes=ALL,NOSPEC
; RUN: llc -mtriple=ia64-pc-windows-msvc -mcpu=itanium2 -O2 -verify-machineinstrs < %s -o %t.coff.s
; RUN: llvm-ias -N so -F COFF32_PLUS -X explicit -o %t.coff.obj %t.coff.s
; RUN: llvm-readobj --unwind %t.coff.obj | FileCheck %s --check-prefix=UNWIND
; RUN: llc -mtriple=ia64-unknown-linux-gnu -mcpu=itanium2 -O2 -enable-new-pm -verify-machineinstrs < %s -o %t.elf.s
; RUN: llvm-ias -N so -F ELF64 -X explicit -o %t.elf.o %t.elf.s
; RUN: llc -mtriple=ia64-pc-windows-msvc -mcpu=itanium1 -O2 -verify-machineinstrs < %s -o %t.it1.s
; RUN: llvm-ias -N so -F COFF32_PLUS -X explicit -o %t.it1.obj %t.it1.s
; RUN: llc -mtriple=ia64-pc-windows-msvc -mcpu=poulson -O2 -verify-machineinstrs < %s -o %t.poulson.s
; RUN: llvm-ias -N so -F COFF32_PLUS -X explicit -o %t.poulson.obj %t.poulson.s

declare void @ext_barrier(ptr)

; 1. Integer ld8 hoisted above may-alias store as ld8.a + ld8.c.clr.
; ALL-LABEL: spec_ld8:
; SPEC: ld8.a [[REG:r[0-9]+]] = [{{r[0-9]+}}]
; SPEC: st8 [{{r[0-9]+}}] =
; SPEC: ld8.c.clr [[REG]] = [{{r[0-9]+}}]
; NOSPEC-NOT: ld8.a
; NOSPEC-NOT: ld8.c.clr
; ALL: br.ret.sptk.many b0
define i64 @spec_ld8(ptr %p, ptr %q, i64 %v, i64 %k) {
entry:
  store i64 %v, ptr %p, align 8
  %x = load i64, ptr %q, align 8
  %r = add i64 %x, %k
  ret i64 %r
}

; 2. Narrow integer ld1/ld2/ld4 hoisted above may-alias stores.
; ALL-LABEL: spec_ld1_ld2_ld4:
; SPEC-DAG: ld1.a [[R1:r[0-9]+]] = [{{r[0-9]+}}]
; SPEC-DAG: ld2.a [[R2:r[0-9]+]] = [{{r[0-9]+}}]
; SPEC-DAG: ld4.a [[R4:r[0-9]+]] = [{{r[0-9]+}}]
; SPEC: st8 [{{r[0-9]+}}] =
; SPEC-DAG: ld1.c.clr [[R1]] = [{{r[0-9]+}}]
; SPEC-DAG: ld2.c.clr [[R2]] = [{{r[0-9]+}}]
; SPEC-DAG: ld4.c.clr [[R4]] = [{{r[0-9]+}}]
; NOSPEC-NOT: .c.clr
; ALL: br.ret.sptk.many b0
define i64 @spec_ld1_ld2_ld4(ptr %p, ptr %q1, ptr %q2, ptr %q4, i64 %v) {
entry:
  store i64 %v, ptr %p, align 8
  %b = load i8, ptr %q1, align 1
  %h = load i16, ptr %q2, align 2
  %w = load i32, ptr %q4, align 4
  %eb = zext i8 %b to i64
  %eh = zext i16 %h to i64
  %ew = zext i32 %w to i64
  %s1 = add i64 %eb, %eh
  %s2 = add i64 %s1, %ew
  ret i64 %s2
}

; 3. FP ldfs and ldfd hoisted above may-alias stores as ldfs.a/ldfd.a + .c.clr.
; ALL-LABEL: spec_ldfs:
; SPEC: ldfs.a [[FREG:f[0-9]+]] = [{{r[0-9]+}}]
; SPEC: stfs [{{r[0-9]+}}] =
; SPEC: ldfs.c.clr [[FREG]] = [{{r[0-9]+}}]
; NOSPEC-NOT: ldfs.a
; NOSPEC-NOT: ldfs.c.clr
; ALL: br.ret.sptk.many b0
define float @spec_ldfs(ptr %p, ptr %q, float %v, float %k) {
entry:
  store float %v, ptr %p, align 4
  %x = load float, ptr %q, align 4
  %r = fadd float %x, %k
  ret float %r
}

; ALL-LABEL: spec_ldfd:
; SPEC: ldfd.a [[DREG:f[0-9]+]] = [{{r[0-9]+}}]
; SPEC: stfd [{{r[0-9]+}}] =
; SPEC: ldfd.c.clr [[DREG]] = [{{r[0-9]+}}]
; NOSPEC-NOT: ldfd.a
; NOSPEC-NOT: ldfd.c.clr
; ALL: br.ret.sptk.many b0
define double @spec_ldfd(ptr %p, ptr %q, double %v, double %k) {
entry:
  store double %v, ptr %p, align 8
  %x = load double, ptr %q, align 8
  %r = fmul double %x, %k
  ret double %r
}

; 4. Struct-field offset load (`adds` + self-overwriting `ld8 rX = [rX]`
;    scratch-renamed so FinalDst != AddrReg) co-hoisted above may-alias store.
; ALL-LABEL: spec_field_offset:
; SPEC: ld8.a [[OREG:r[0-9]+]] = [{{r[0-9]+}}]
; SPEC: st8 [{{r[0-9]+}}] =
; SPEC: ld8.c.clr [[OREG]] = [{{r[0-9]+}}]
; NOSPEC-NOT: ld8.a
; ALL: br.ret.sptk.many b0
define i64 @spec_field_offset(ptr %p, ptr %q, i64 %v, i64 %k) {
entry:
  store i64 %v, ptr %p, align 8
  %q2 = getelementptr inbounds i64, ptr %q, i64 3
  %x = load i64, ptr %q2, align 8
  %r = add i64 %x, %k
  ret i64 %r
}

; 5. Negative: volatile store is a barrier (must NOT speculate across it).
; ALL-LABEL: neg_volatile_store:
; ALL-NOT: ld8.a
; ALL-NOT: ld8.c.clr
; ALL: br.ret.sptk.many b0
define i64 @neg_volatile_store(ptr %p, ptr %q, i64 %v, i64 %k) {
entry:
  store volatile i64 %v, ptr %p, align 8
  %x = load i64, ptr %q, align 8
  %r = add i64 %x, %k
  ret i64 %r
}

; 6. Negative: atomic release store is a barrier.
; ALL-LABEL: neg_atomic_store:
; ALL-NOT: ld8.a
; ALL-NOT: ld8.c.clr
; ALL: br.ret.sptk.many b0
define i64 @neg_atomic_store(ptr %p, ptr %q, i64 %v, i64 %k) {
entry:
  store atomic i64 %v, ptr %p release, align 8
  %x = load i64, ptr %q, align 8
  %r = add i64 %x, %k
  ret i64 %r
}

; 7. Negative: definite same-address alias (must NOT emit guaranteed ALAT miss).
; ALL-LABEL: neg_definite_alias:
; ALL-NOT: ld4.a
; ALL-NOT: ld4.c.clr
; ALL-NOT: ld8.a
; ALL-NOT: ld8.c.clr
; ALL: br.ret.sptk.many b0
define i64 @neg_definite_alias(ptr %p, i64 %v, i64 %k) {
entry:
  store i64 %v, ptr %p, align 8
  %x = load i32, ptr %p, align 4
  %ex = zext i32 %x to i64
  %r = add i64 %ex, %k
  ret i64 %r
}

; 8. Negative: call barrier between store and load.
; ALL-LABEL: neg_call_barrier:
; ALL-NOT: ld8.a
; ALL-NOT: ld8.c.clr
; ALL: br.ret.sptk.many b0
define i64 @neg_call_barrier(ptr %p, ptr %q, i64 %v, i64 %k) {
entry:
  store i64 %v, ptr %p, align 8
  call void @ext_barrier(ptr %p)
  %x = load i64, ptr %q, align 8
  %r = add i64 %x, %k
  ret i64 %r
}

; 9. Negative: `invala` inline asm barrier between store and load.
; ALL-LABEL: neg_invala_barrier:
; ALL-NOT: ld8.a
; ALL-NOT: ld8.c.clr
; ALL: br.ret.sptk.many b0
define i64 @neg_invala_barrier(ptr %p, ptr %q, i64 %v, i64 %k) {
entry:
  store i64 %v, ptr %p, align 8
  call void asm sideeffect "invala", ""()
  %x = load i64, ptr %q, align 8
  %r = add i64 %x, %k
  ret i64 %r
}

; 10. Negative: rAddr clobber / address computed by inline asm after store.
; ALL-LABEL: neg_addr_clobber:
; ALL-NOT: ld8.a
; ALL-NOT: ld8.c.clr
; ALL: br.ret.sptk.many b0
define i64 @neg_addr_clobber(ptr %p, ptr %q, i64 %v, i64 %k) {
entry:
  store i64 %v, ptr %p, align 8
  %q2 = call ptr asm "mov $0 = $1", "=r,r"(ptr %q)
  %x = load i64, ptr %q2, align 8
  %r = add i64 %x, %k
  ret i64 %r
}

; UNWIND: UnwindInformation
