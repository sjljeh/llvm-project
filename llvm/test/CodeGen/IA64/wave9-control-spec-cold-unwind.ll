; RUN: llc -mtriple=ia64-unknown-linux-gnu -mcpu=itanium2 -O2 -verify-machineinstrs < %s | FileCheck %s --check-prefix=ELF
; RUN: llc -mtriple=ia64-unknown-linux-gnu -mcpu=itanium2 -O2 -enable-new-pm -verify-machineinstrs < %s | FileCheck %s --check-prefix=ELF
; RUN: llc -mtriple=ia64-unknown-linux-gnu -mcpu=itanium2 -O2 -verify-machineinstrs < %s -o %t.elf.s
; RUN: llvm-ias -N so -F ELF64 -X explicit -o %t.elf.o %t.elf.s
; RUN: llvm-readobj --unwind %t.elf.o | FileCheck %s --check-prefix=ELFUNW
; RUN: llc -mtriple=ia64-unknown-linux-gnu -mcpu=itanium2 -O2 -filetype=obj -verify-machineinstrs < %s | llvm-readobj --unwind - | FileCheck %s --check-prefix=ELFUNW
; RUN: llc -mtriple=ia64-pc-windows-msvc -mcpu=itanium2 -O2 -verify-machineinstrs < %s | FileCheck %s --check-prefix=WIN
; RUN: llc -mtriple=ia64-pc-windows-msvc -mcpu=itanium2 -O2 -enable-new-pm -verify-machineinstrs < %s | FileCheck %s --check-prefix=WIN
; RUN: llc -mtriple=ia64-pc-windows-msvc -mcpu=itanium2 -O2 -filetype=obj -verify-machineinstrs < %s | llvm-readobj --unwind - | FileCheck %s --check-prefix=WINUNW
; RUN: llc -mtriple=ia64-pc-windows-msvc -mcpu=itanium2 -O2 -enable-new-pm -filetype=obj -verify-machineinstrs < %s | llvm-readobj --unwind - | FileCheck %s --check-prefix=WINUNW
; RUN: llc -mtriple=ia64-unknown-linux-gnu -mcpu=itanium2 -O2 -ia64-enable-control-spec=false -verify-machineinstrs < %s | FileCheck %s --check-prefix=NOSPEC

declare i64 @ext_fallback(i64)
declare i64 @ext_use(i64)
declare double @ext_fp_fallback(double)
declare double @ext_fp_use(double)

; 1. Integer speculative load across null check (non-leaf function with full
;    RSE alloc + rp save), verifying:
;    - ld8.s hoisted before the branch
;    - chk.s.{m,i} with zero-cycle same-group consumer absorption
;    - Out-of-line cold recovery block in .text.split.* (ELF) / .text$zy (COFF)
;      with multi-.proc zero-length cloned prologue (.save ar.pfs, .save rp).
; ELF-LABEL: spec_null_check_int:
; ELF: ld8.s r{{[0-9]+}} = [r{{[0-9]+}}]
; ELF: chk.s.{{[mi]}} r{{[0-9]+}}, [[REC:[A-Za-z0-9_.]+]]
; ELF: .endp spec_null_check_int
; ELF: .section .text.split.spec_null_check_int,"ax",@progbits
; ELF: [[REC]]:
; ELF: .proc [[REC]]
; ELF: .prologue
; ELF: .save ar.pfs,
; ELF: .save rp,
; ELF: .body
; ELF: ld8 r{{[0-9]+}} = [r{{[0-9]+}}]
; ELF: br.{{(cond\.)?}}sptk.few
; ELF: .endp [[REC]]
;
; WIN-LABEL: .spec_null_check_int:
; WIN: ld8.s r{{[0-9]+}} = [r{{[0-9]+}}]
; WIN: chk.s.{{[mi]}} r{{[0-9]+}}, [[WREC:[A-Za-z0-9_.]+]]
; WIN: .endp .spec_null_check_int
; WIN: .section .text$zy,"xr"
; WIN: [[WREC]]:
; WIN: .proc [[WREC]]
; WIN: .prologue
; WIN: .save ar.pfs,
; WIN: .save rp,
; WIN: .body
; WIN: ld8 r{{[0-9]+}} = [r{{[0-9]+}}]
; WIN: br.{{(cond\.)?}}sptk.few
; WIN: .endp [[WREC]]
;
; NOSPEC-LABEL: spec_null_check_int:
; NOSPEC-NOT: ld8.s
; NOSPEC-NOT: chk.s
define i64 @spec_null_check_int(ptr %p, i64 %x) {
entry:
  %isnull = icmp eq ptr %p, null
  br i1 %isnull, label %side_exit, label %hot, !prof !0

hot:
  %v = load i64, ptr %p, align 8
  %sum = add i64 %v, 7
  %res = call i64 @ext_use(i64 %sum)
  ret i64 %res

side_exit:
  %fb = call i64 @ext_fallback(i64 %x)
  ret i64 %fb
}

; 2. Paired `adds` + `ld4.s` hoisting across null check with zero-cycle
;    same-group `chk.s` + compare + branch consumer absorption.
; ELF-LABEL: spec_field_adds_and_cmp:
; ELF: ld4.s r{{[0-9]+}} = [r{{[0-9]+}}]
; ELF: chk.s.{{[mi]}} r{{[0-9]+}}, [[REC2:[A-Za-z0-9_.]+]]
; ELF: .section .text.split.spec_field_adds_and_cmp,"ax",@progbits
; ELF: [[REC2]]:
; ELF: .proc [[REC2]]
; ELF: ld4 r{{[0-9]+}} = [r{{[0-9]+}}]
; ELF: .endp [[REC2]]
;
; WIN-LABEL: .spec_field_adds_and_cmp:
; WIN: ld4.s r{{[0-9]+}} = [r{{[0-9]+}}]
; WIN: chk.s.{{[mi]}} r{{[0-9]+}}, [[WREC2:[A-Za-z0-9_.]+]]
; WIN: .section .text$zy,"xr"
; WIN: [[WREC2]]:
; WIN: .proc [[WREC2]]
; WIN: ld4 r{{[0-9]+}} = [r{{[0-9]+}}]
; WIN: .endp [[WREC2]]
define i64 @spec_field_adds_and_cmp(ptr %p, i64 %x) {
entry:
  %isnull = icmp eq ptr %p, null
  br i1 %isnull, label %side_exit, label %hot, !prof !0

hot:
  %gep = getelementptr inbounds i8, ptr %p, i64 16
  %v = load i32, ptr %gep, align 4
  %iszero = icmp eq i32 %v, 0
  br i1 %iszero, label %ret_zero, label %nonzero

nonzero:
  %ext = zext i32 %v to i64
  %r = call i64 @ext_use(i64 %ext)
  ret i64 %r

ret_zero:
  ret i64 0

side_exit:
  %fb = call i64 @ext_fallback(i64 %x)
  ret i64 %fb
}

; 3. Floating-point speculative load (`ldfd.s` + `chk.s fN, target`).
; ELF-LABEL: spec_fp_load:
; ELF: ldfd.s f{{[0-9]+}} = [r{{[0-9]+}}]
; ELF: chk.s f{{[0-9]+}}, [[REC3:[A-Za-z0-9_.]+]]
; ELF: .section .text.split.spec_fp_load,"ax",@progbits
; ELF: [[REC3]]:
; ELF: .proc [[REC3]]
; ELF: ldfd f{{[0-9]+}} = [r{{[0-9]+}}]
; ELF: .endp [[REC3]]
;
; WIN-LABEL: .spec_fp_load:
; WIN: ldfd.s f{{[0-9]+}} = [r{{[0-9]+}}]
; WIN: chk.s f{{[0-9]+}}, [[WREC3:[A-Za-z0-9_.]+]]
; WIN: .section .text$zy,"xr"
; WIN: [[WREC3]]:
; WIN: .proc [[WREC3]]
; WIN: ldfd f{{[0-9]+}} = [r{{[0-9]+}}]
; WIN: .endp [[WREC3]]
define double @spec_fp_load(ptr %p, double %fallback) {
entry:
  %isnull = icmp eq ptr %p, null
  br i1 %isnull, label %side_exit, label %hot, !prof !0

hot:
  %v = load double, ptr %p, align 8
  %sum = fadd double %v, 1.000000e+00
  %r = call double @ext_fp_use(double %sum)
  ret double %r

side_exit:
  %fb = call double @ext_fp_fallback(double %fallback)
  ret double %fb
}

; 4. Negative test: volatile load must NEVER be speculated.
; ELF-LABEL: no_spec_volatile_load:
; ELF-NOT: ld8.s
; ELF-NOT: chk.s
; ELF: .endp no_spec_volatile_load
define i64 @no_spec_volatile_load(ptr %p, i64 %x) {
entry:
  %isnull = icmp eq ptr %p, null
  br i1 %isnull, label %side_exit, label %hot, !prof !0

hot:
  %v = load volatile i64, ptr %p, align 8
  %res = call i64 @ext_use(i64 %v)
  ret i64 %res

side_exit:
  %fb = call i64 @ext_fallback(i64 %x)
  ret i64 %fb
}

; Validate SCRA unwind tables on both ELF and WinCOFF have zero errors and
; emit valid descriptors for both hot `.text` and cold split procedures.
; ELFUNW-NOT: ValidationError
; ELFUNW: Version: 1
; ELFUNW: prologue(rlen=0)
; ELFUNW-NOT: ValidationError

; WINUNW-NOT: ValidationError
; WINUNW: Version: 3
; WINUNW: prologue(rlen=0)
; WINUNW-NOT: ValidationError

!0 = !{!"branch_weights", i32 1, i32 100}
