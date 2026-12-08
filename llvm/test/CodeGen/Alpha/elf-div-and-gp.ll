; RUN: llc -mtriple=alpha-unknown-linux-gnu -O2 < %s | FileCheck %s
; RUN: llc -mtriple=alpha-unknown-linux-gnu -O2 -filetype=obj < %s -o %t.obj
; RUN: llvm-readobj --relocations %t.obj | FileCheck %s --check-prefix=OBJ

declare i64 @ext1(i64)
declare i64 @ext2(i64)

; C07: ELF division/remainder use __divq/__remqu and link register $23.
define i64 @elf_sdiv(i64 %a, i64 %b) {
; CHECK-LABEL: elf_sdiv:
; CHECK:       ldq $27,__divq($29){{.*}}!literal
; CHECK:       jsr $23,($27),0
; CHECK:       ret
  %q = sdiv i64 %a, %b
  ret i64 %q
}

define i64 @elf_urem(i64 %a, i64 %b) {
; CHECK-LABEL: elf_urem:
; CHECK:       ldq $27,__remqu($29){{.*}}!literal
; CHECK:       jsr $23,($27),0
; CHECK:       ret
  %r = urem i64 %a, %b
  ret i64 %r
}

; C11: ELF direct calls keep LDQl (!literal) adjacent to JSRl (!lituse_jsr) and
; reload $29 ($gp) after every call via !gpdisp!N.
define i64 @multi_call(i64 %x) {
; CHECK-LABEL: multi_call:
; CHECK:       ldah $29,0($27){{.*}}!gpdisp!1
; CHECK-NEXT:  lda $29,0($29){{.*}}!gpdisp!1
; CHECK:       ldq $27,ext1($29){{.*}}!literal
; CHECK-NEXT:  jsr $26,($27),0{{.*}}!lituse_jsr
; CHECK-NEXT:  ldah $29,0($26){{.*}}!gpdisp!2
; CHECK-NEXT:  lda $29,0($29){{.*}}!gpdisp!2
; CHECK:       ldq $27,ext2($29){{.*}}!literal
; CHECK-NEXT:  jsr $26,($27),0{{.*}}!lituse_jsr
; CHECK-NEXT:  ldah $29,0($26){{.*}}!gpdisp!3
; CHECK-NEXT:  lda $29,0($29){{.*}}!gpdisp!3
; CHECK:       ret
  %a = call i64 @ext1(i64 %x)
  %b = call i64 @ext2(i64 %a)
  ret i64 %b
}

; OBJ: R_ALPHA_LITERAL __divq 0x0
; OBJ-NOT: R_ALPHA_LITUSE
; OBJ: R_ALPHA_LITERAL __remqu 0x0
; OBJ-NOT: R_ALPHA_LITUSE
; OBJ: R_ALPHA_LITERAL ext1 0x0
; OBJ: R_ALPHA_LITUSE - 0x3
; OBJ: R_ALPHA_GPDISP - 0x4
; OBJ: R_ALPHA_LITERAL ext2 0x0
; OBJ: R_ALPHA_LITUSE - 0x3
; OBJ: R_ALPHA_GPDISP - 0x4
