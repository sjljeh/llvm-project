; RUN: llc -mtriple=alpha-pc-windows-msvc -target-abi=taso -mcpu=ev6 -O2 -verify-machineinstrs < %s | FileCheck %s --check-prefix=TASO
; RUN: llc -mtriple=alpha-pc-windows-msvc -mcpu=ev6 -O2 -verify-machineinstrs < %s | FileCheck %s --check-prefix=A64
; RUN: llc -mtriple=alpha-pc-windows-msvc -mcpu=ev6 -O2 -filetype=obj < %s | llvm-readobj --relocations - | FileCheck %s --check-prefix=A64OBJ

@gvar = dso_local global i32 42, align 4
@tls_var = dso_local thread_local global i32 7, align 4

%struct.Big = type { i64, i64, i64 }

; Alpha32 (-mtaso): canonical sign-extended 32-bit pointers (never zapnot 15!).
define i32 @read_kptr_inttoptr(i32 %addr) {
; TASO-LABEL: read_kptr_inttoptr:
; TASO-NOT:   zapnot {{.*}},15,
; TASO:       addl $16,0,[[P:\$[0-9]+]]
; TASO:       ldl $0,0([[P]])
; TASO:       ret
  %p = inttoptr i32 %addr to ptr
  %v = load i32, ptr %p, align 4
  ret i32 %v
}

define i32 @read_kptr_const() {
; TASO-LABEL: read_kptr_const:
; TASO-NOT:   zapnot {{.*}},15,
; TASO:       ldah
; TASO:       ldl
; TASO:       ret
  %p = inttoptr i32 -2147479000 to ptr
  %v = load volatile i32, ptr %p, align 4
  ret i32 %v
}

define ptr @align_kptr(ptr %p) {
; TASO-LABEL: align_kptr:
; TASO-NOT:   zapnot {{.*}},15,
; TASO:       bic $16,3,$0
; TASO:       ret
  %i = ptrtoint ptr %p to i32
  %m = and i32 %i, -4
  %r = inttoptr i32 %m to ptr
  ret ptr %r
}

; Alpha64 COFF 48-bit address materialization (REFQ3 -> sll 32 -> REFQ2 -> REFQ1).
define i32 @load_global() {
; A64-LABEL:  load_global:
; A64:        lda [[R1:\$[0-9]+]],gvar($31){{.*}}!refq3
; A64:        sll [[R1]],32,[[R2:\$[0-9]+]]
; A64:        ldah [[R3:\$[0-9]+]],gvar([[R2]]){{.*}}!refq2
; A64:        lda [[R4:\$[0-9]+]],gvar([[R3]]){{.*}}!refq1
; A64:        ldl $0,0([[R4]])
; A64:        ret
; A64OBJ:     IMAGE_REL_ALPHA_REFQ3 gvar
; A64OBJ:     IMAGE_REL_ALPHA_REFQ2 gvar
; A64OBJ:     IMAGE_REL_ALPHA_REFQ1 gvar
  %v = load i32, ptr @gvar, align 4
  ret i32 %v
}

; Windows NT COFF implicit TLS lowering (rdteb + TEB.ThreadLocalStoragePointer
; + _tls_index + SECRELHI/SECRELLO).
define i32 @load_tls() {
; TASO-LABEL: load_tls:
; TASO:       call_pal 0xab
; TASO-DAG:   ldl {{.*}},44($0)
; TASO-DAG:   ldah {{.*}},_tls_index($31)
; TASO:       ldah {{.*}},tls_var({{.*}}){{.*}}!secrelhi
; TASO:       lda {{.*}},tls_var({{.*}}){{.*}}!secrello
; TASO:       ret
; A64-LABEL:  load_tls:
; A64-DAG:    call_pal 0xab
; A64-DAG:    lda {{.*}},_tls_index($31){{.*}}!refq3
; A64:        ldq {{.*}},88($0)
; A64:        ldah {{.*}},tls_var({{.*}}){{.*}}!secrelhi
; A64:        lda {{.*}},tls_var({{.*}}){{.*}}!secrello
; A64:        ret
; A64OBJ:     IMAGE_REL_ALPHA_SECRELHI tls_var
; A64OBJ:     IMAGE_REL_ALPHA_SECRELLO tls_var
  %v = load i32, ptr @tls_var, align 4
  ret i32 %v
}

; C ABI sret: hidden sret pointer in $16 must be returned in $0.
define void @make_big(ptr noalias sret(%struct.Big) align 8 %agg, i64 %a, i64 %b) {
; TASO-LABEL: make_big:
; TASO-DAG:   stq $17,0($16)
; TASO-DAG:   stq $18,8($16)
; TASO-DAG:   {{(addl \$16,0,\$0|bis \$16,\$16,\$0)}}
; TASO:       ret
; A64-LABEL:  make_big:
; A64-DAG:    bis $16,$16,$0
; A64-DAG:    stq $17,0($[[BASE:(16|0)]])
; A64-DAG:    stq $18,8($[[BASE2:(16|0)]])
; A64:        ret
  store i64 %a, ptr %agg, align 8
  %p1 = getelementptr inbounds %struct.Big, ptr %agg, i32 0, i32 1
  store i64 %b, ptr %p1, align 8
  ret void
}
