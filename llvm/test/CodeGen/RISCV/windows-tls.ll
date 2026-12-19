; RUN: llc -mtriple=riscv64-pc-windows-msvc -verify-machineinstrs < %s | FileCheck %s --check-prefixes=CHECK,ZBA
; RUN: llc -mtriple=riscv64-pc-windows-msvc -mattr=-zba -verify-machineinstrs < %s | FileCheck %s --check-prefixes=CHECK,NOZBA
; RUN: llc -mtriple=riscv64-pc-windows-msvc -filetype=obj < %s | llvm-readobj --relocs - | FileCheck %s --check-prefix=OBJ

@tls_var = thread_local global i32 0, align 4
@tls_arr = thread_local global [1024 x i32] zeroinitializer, align 4

; Verify Implicit Windows TLS sequence (Spec §7.1):
;   auipc  r0, %pcrel_hi(_tls_index)
;   lwu    r0, %pcrel_lo(...)(r0)
;   ld     r1, 88(tp)
;   sh3add r1, r0, r1         (or slli 3 + add when -zba)
;   ld     r1, 0(r1)
;   lui    r0, %secrel_hi(tls_var)
;   add    r1, r1, r0
;   addi   a0, r1, %secrel_lo(tls_var)
define ptr @get_tls_addr() {
; CHECK-LABEL: get_tls_addr:
; CHECK:         auipc [[IDX:a[0-7]|t[0-6]]], %pcrel_hi(_tls_index)
; CHECK:         lwu [[IDX]], %pcrel_lo({{.*}})([[IDX]])
; CHECK:         ld [[ARR:a[0-7]|t[0-6]]], 88(tp)
; ZBA:           sh3add [[SLOT:a[0-7]|t[0-6]]], [[IDX]], [[ARR]]
; NOZBA:         slli [[IDX]], [[IDX]], 3
; NOZBA:         add [[SLOT:a[0-7]|t[0-6]]], {{.*}}
; CHECK:         ld [[BASE:a[0-7]|t[0-6]]], 0([[SLOT]])
; CHECK:         lui [[HI:a[0-7]|t[0-6]]], %secrel_hi(tls_var)
; CHECK:         add [[SUM:a[0-7]|t[0-6]]], [[BASE]], [[HI]]
; CHECK:         addi a0, [[SUM]], %secrel_lo(tls_var)
; CHECK-NEXT:    ret
  ret ptr @tls_var
}

; Non-zero offset (+2048 = 0x800 carry boundary) folds into %secrel_hi/%secrel_lo
; and emits IMAGE_REL_RISCV64_SECREL_HI20 + IMAGE_REL_RISCV64_ADDEND (2048).
define ptr @get_tls_addr_offset() {
; CHECK-LABEL: get_tls_addr_offset:
; CHECK:         lui [[HI:a[0-7]|t[0-6]]], %secrel_hi(tls_arr+2048)
; CHECK:         add [[SUM:a[0-7]|t[0-6]]], {{.*}}, [[HI]]
; CHECK:         addi a0, [[SUM]], %secrel_lo(tls_arr+2048)
; CHECK-NEXT:    ret
  %p = getelementptr inbounds i32, ptr @tls_arr, i64 512
  ret ptr %p
}

; OBJ:      Section ({{[0-9]+}}) .text {
; OBJ:        IMAGE_REL_RISCV64_PCREL32_I _tls_index
; OBJ:        IMAGE_REL_RISCV64_SECREL_HI20 tls_var
; OBJ-NEXT:   IMAGE_REL_RISCV64_SECREL_LO12I tls_var
; OBJ:        IMAGE_REL_RISCV64_PCREL32_I _tls_index
; OBJ:        IMAGE_REL_RISCV64_SECREL_HI20 tls_arr
; OBJ-NEXT:   IMAGE_REL_RISCV64_ADDEND - (2048)
; OBJ-NEXT:   IMAGE_REL_RISCV64_SECREL_LO12I tls_arr
; OBJ-NEXT: }
