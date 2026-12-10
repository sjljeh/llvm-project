; RUN: llc -mtriple=ia64-unknown-linux-gnu -relocation-model=pic -verify-machineinstrs < %s | FileCheck --check-prefix=ELF %s
; RUN: llc -mtriple=ia64-unknown-linux-gnu -relocation-model=pic -enable-new-pm -verify-machineinstrs < %s | FileCheck --check-prefix=ELF %s
; RUN: llc -mtriple=ia64-pc-windows-msvc -verify-machineinstrs < %s | FileCheck --check-prefix=WIN %s
; RUN: llc -mtriple=ia64-pc-windows-msvc -enable-new-pm -verify-machineinstrs < %s | FileCheck --check-prefix=WIN %s
; RUN: llc -mtriple=ia64-unknown-linux-gnu -relocation-model=pic -filetype=obj < %s | llvm-readobj --relocations --unwind - | FileCheck --check-prefix=ELFOBJ %s
; RUN: llc -mtriple=ia64-pc-windows-msvc -filetype=obj < %s | llvm-readobj --relocations --unwind - | FileCheck --check-prefix=WINOBJ %s

@tls_le = thread_local(localexec) global i64 1, align 8
@tls_ie = external thread_local(initialexec) global i64, align 8
@tls_gd = external thread_local global i64, align 8

declare void @llvm.va_start.p0(ptr)
declare void @llvm.va_end.p0(ptr)
declare void @sink(ptr)

; 1. ELF Variant I TLS (LocalExec, InitialExec, GeneralDynamic) & Windows COFF TLS.
; ELF-LABEL: test_tls_le:
; ELF: mov {{r[0-9]+}} = @tprel(tls_le)
; ELF: add {{r[0-9]+}} = {{(r13, r[0-9]+|r[0-9]+, r13)}}
; WIN-LABEL: .test_tls_le:
; WIN: .proc .test_tls_le
; WIN-NOT: .proc .test_tls_le
; WIN-DAG: addl {{r[0-9]+}} = @ltoff(_tls_index), r1
; WIN-DAG: mov {{r[0-9]+}} = @secrel(tls_le)
; WIN: .endp .test_tls_le
; WIN-NOT: .endp .test_tls_le
; ELFOBJ: R_IA_64_TPREL22 tls_le 0x0
; WINOBJ-DAG: IMAGE_REL_IA64_LTOFF22 _tls_index
; WINOBJ-DAG: IMAGE_REL_IA64_SECREL22 tls_le
define i64 @test_tls_le() {
  %v = load i64, ptr @tls_le, align 8
  ret i64 %v
}

; ELF-LABEL: test_tls_ie:
; ELF: addl {{r[0-9]+}} = @ltoff(@tprel(tls_ie)), r1
; ELF: ld8 {{r[0-9]+}} = [{{r[0-9]+}}]
; ELF: add {{r[0-9]+}} = {{(r13, r[0-9]+|r[0-9]+, r13)}}
; ELFOBJ: R_IA_64_LTOFF_TPREL22 tls_ie 0x0
define i64 @test_tls_ie() {
  %v = load i64, ptr @tls_ie, align 8
  ret i64 %v
}

; ELF-LABEL: test_tls_gd:
; ELF: alloc {{r[0-9]+}} = ar.pfs, 0, {{[0-9]+}}, {{[0-9]+}}, 0
; ELF-DAG: addl {{r[0-9]+}} = @ltoff(@dtpmod(tls_gd)), r1
; ELF-DAG: addl {{r[0-9]+}} = @ltoff(@dtprel(tls_gd)), r1
; ELF: br.call.sptk.many b0 = __tls_get_addr
; ELFOBJ-DAG: R_IA_64_LTOFF_DTPMOD22 tls_gd 0x0
; ELFOBJ-DAG: R_IA_64_LTOFF_DTPREL22 tls_gd 0x0
define i64 @test_tls_gd() {
  %v = load i64, ptr @tls_gd, align 8
  ret i64 %v
}

; 2. Memory fence stop-bit isolation around xchg2 + mf + ld8.acq.
; Verify no memory op co-issues in the same instruction group as `mf`.
; ELF-LABEL: test_atomic_mf:
; ELF: mf
; ELF-NOT: xchg2
; ELF-NOT: ld8.acq
; ELF: ;;
; ELF: xchg2 {{r[0-9]+}} = [{{r[0-9]+}}], {{r[0-9]+}}
; ELF-NOT: mf
; ELF: ;;
; ELF: mf
; ELF-NOT: ld8.acq
; ELF: ;;
; ELF: ld8.acq {{r[0-9]+}} = [{{r[0-9]+}}]
define i64 @test_atomic_mf(ptr %p16, ptr %p64, i16 %v) {
  %old = atomicrmw xchg ptr %p16, i16 %v seq_cst, align 2
  %z = zext i16 %old to i64
  %ld = load atomic i64, ptr %p64 seq_cst, align 8
  %sum = add i64 %z, %ld
  ret i64 %sum
}

; 3. NaT-safe st8.spill varargs homing with ar.unat save/restore and 4-arg alloc.
; ELF-LABEL: test_varargs_nat:
; ELF: alloc {{r[0-9]+}} = ar.pfs, 0, {{[0-9]+}}, {{[0-9]+}}, 0
; ELF: .save ar.unat, {{r[0-9]+}}
; ELF: mov.m {{r[0-9]+}} = ar.unat
; ELF: st8.spill [{{r[0-9]+}}] =
; ELF: mov.m ar.unat = {{r[0-9]+}}
; ELFOBJ: P7: unat_when(t=
; ELFOBJ: P3: unat_gr(gr=
define i64 @test_varargs_nat(i64 %a, ...) {
  %ap = alloca ptr, align 8
  call void @llvm.va_start.p0(ptr %ap)
  %p = load ptr, ptr %ap, align 8
  %v = load i64, ptr %p, align 8
  call void @llvm.va_end.p0(ptr %ap)
  %sum = add i64 %a, %v
  ret i64 %sum
}

; 4. Pure-leaf function with >8 args avoids unnecessary 16-byte stack frame.
; ELF-LABEL: test_leaf_12args:
; ELF-NOT: adds r12 = -
; ELF-NOT: alloc
; ELF: adds {{r[0-9]+}} = {{16|24|32|40}}, r12
; ELF: br.ret.sptk.many b0
define i64 @test_leaf_12args(i64 %a0, i64 %a1, i64 %a2, i64 %a3,
                             i64 %a4, i64 %a5, i64 %a6, i64 %a7,
                             i64 %a8, i64 %a9, i64 %a10, i64 %a11) {
  %s0 = add i64 %a0, %a8
  %s1 = add i64 %s0, %a9
  %s2 = add i64 %s1, %a10
  %s3 = add i64 %s2, %a11
  ret i64 %s3
}

; 5. Multi-slot large-frame prologue emits exact `.fframe` slot timestamp
;    right before `add r12 = r12, r26`.
; ELF-LABEL: test_large_fframe:
; ELF: mov r26 =
; ELF: .fframe
; ELF: add r12 = r12, r26
; ELFOBJ: P7: mem_stack_f(t={{[1-9][0-9]*}}, size={{[0-9]+}} [16{{[0-9]+}}B])
define void @test_large_fframe() {
  %buf = alloca [2048 x i64], align 16
  call void @sink(ptr %buf)
  ret void
}
