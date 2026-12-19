; RUN: llc -mtriple=alpha-unknown-openbsd -relocation-model=pic -emulated-tls -O2 -verify-machineinstrs < %s | FileCheck %s --check-prefix=ASM
; RUN: llc -mtriple=alpha-unknown-openbsd -relocation-model=pic -emulated-tls -O2 -filetype=obj < %s -o %t.o
; RUN: llvm-readobj -r %t.o | FileCheck %s --check-prefix=RELOC

@tls_var = thread_local global i32 42, align 4

define i32 @read_tls() {
; ASM-LABEL: read_tls:
; ASM-NOT:   gottprel
; ASM-NOT:   tprel
; ASM-NOT:   call_pal 0x9e
; ASM:       __emutls_v.tls_var
; ASM:       __emutls_get_address
; RELOC:     R_ALPHA_LITERAL __emutls_v.tls_var
; RELOC:     R_ALPHA_LITERAL __emutls_get_address
; RELOC-NOT: R_ALPHA_GOTTPREL
  %v = load i32, ptr @tls_var, align 4
  ret i32 %v
}
