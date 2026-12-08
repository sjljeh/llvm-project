; RUN: llc -mtriple=riscv64-w64-windows-gnu < %s | FileCheck %s --check-prefix=ASM64
; RUN: llc -mtriple=riscv64-w64-windows-gnu -filetype=obj < %s | llvm-readobj --relocations - | FileCheck %s --check-prefix=RELOC
; RUN: llc -mtriple=riscv32-pc-windows-msvc < %s | FileCheck %s --check-prefix=ASM32
; RUN: llc -mtriple=riscv32-pc-windows-msvc -filetype=obj < %s | llvm-readobj --relocations - | FileCheck %s --check-prefix=RELOC

@tls_var = thread_local global i32 0, align 4

define ptr @get_tls_ptr() {
; ASM64:          .secrel32 tls_var
; ASM64-LABEL: get_tls_ptr:
; ASM64:          auipc [[INDEX_ADDR:a[0-9]+]], %pcrel_hi(_tls_index)
; ASM64-NEXT:     lwu [[INDEX:a[0-9]+]], %pcrel_lo({{.*}})([[INDEX_ADDR]])
; ASM64-NEXT:     ld [[ARRAY:a[0-9]+]], 88(tp)
; ASM64-NEXT:     slli [[INDEX]], [[INDEX]], 3
; ASM64-NEXT:     add [[SLOT:a[0-9]+]], [[ARRAY]], [[INDEX]]
; ASM64:          ld [[BLOCK:a[0-9]+]], 0([[SLOT]])
; ASM64:          lwu [[OFFSET:a[0-9]+]], %pcrel_lo({{.*}})({{a[0-9]+}})
; ASM64-NEXT:     add a0, [[BLOCK]], [[OFFSET]]
;
; ASM32:          .secrel32 tls_var
; ASM32-LABEL: get_tls_ptr:
; ASM32:          auipc [[INDEX_ADDR:a[0-9]+]], %pcrel_hi(_tls_index)
; ASM32-NEXT:     lw [[INDEX:a[0-9]+]], %pcrel_lo({{.*}})([[INDEX_ADDR]])
; ASM32-NEXT:     lw [[ARRAY:a[0-9]+]], 44(tp)
; ASM32-NEXT:     slli [[INDEX]], [[INDEX]], 2
; ASM32-NEXT:     add [[SLOT:a[0-9]+]], [[ARRAY]], [[INDEX]]
; ASM32:          lw [[BLOCK:a[0-9]+]], 0([[SLOT]])
; ASM32:          lw [[OFFSET:a[0-9]+]], %pcrel_lo({{.*}})({{a[0-9]+}})
; ASM32-NEXT:     add a0, [[BLOCK]], [[OFFSET]]
  ret ptr @tls_var
}

; RELOC: IMAGE_REL_RISCV_SECREL tls_var
