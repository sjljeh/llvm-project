; RUN: llc -mtriple=mipsel-pc-windows-msvc -O2 < %s \
; RUN:   | FileCheck %s --check-prefix=ASM
; RUN: llc -mtriple=mipsel-pc-windows-msvc -O2 -filetype=obj < %s -o %t.obj
; RUN: llvm-readobj --sections --relocations %t.obj \
; RUN:   | FileCheck %s --check-prefix=OBJ
; RUN: llc -mtriple=mipsel-pc-windows-msvc -O2 < %s \
; RUN:   | llvm-mc -triple=mipsel-pc-windows-msvc -filetype=obj -o %t.mc.obj
; RUN: llvm-readobj --sections --relocations %t.mc.obj \
; RUN:   | FileCheck %s --check-prefix=OBJ

%struct.Pair = type { i32, i32 }

@tls_var = thread_local global i32 42, align 4
@tls_pair = thread_local global %struct.Pair { i32 1, i32 2 }, align 4
@static_tls = internal thread_local global i32 7, align 4

; ASM-NOT: %tprel
; ASM-NOT: rdhwr

; ASM-LABEL: get_tls:
; ASM-DAG:   lui $[[IDXHI:[0-9]+]], %hi(_tls_index)
; ASM-DAG:   addiu $[[IDXADDR:[0-9]+]], $[[IDXHI]], %lo(_tls_index)
; ASM-DAG:   lw $[[IDX:[0-9]+]], 0($[[IDXADDR]])
; ASM-DAG:   sll $[[SLOT:[0-9]+]], $[[IDX]], 2
; ASM-DAG:   lui $[[PCR:[0-9]+]], 32767
; ASM-DAG:   ori $[[PCR]], $[[PCR]], 62632
; ASM-DAG:   lw $[[TEB:[0-9]+]], 0($[[PCR]])
; ASM-DAG:   lw $[[ARR:[0-9]+]], 44($[[TEB]])
; ASM:       addu $[[ENT:[0-9]+]], $[[ARR]], $[[SLOT]]
; ASM:       lw $[[BLK:[0-9]+]], 0($[[ENT]])
; ASM:       lui $[[OFFHI:[0-9]+]], %secrel_hi(tls_var)
; ASM:       addu $[[BASE:[0-9]+]], $[[BLK]], $[[OFFHI]]
; ASM:       lw $2, %secrel_lo(tls_var)($[[BASE]])
define i32 @get_tls() {
  %v = load i32, ptr @tls_var, align 4
  ret i32 %v
}

; ASM-LABEL: addr_tls:
; ASM:       lui $[[OFFHI2:[0-9]+]], %secrel_hi(tls_var)
; ASM:       addu $[[BASE2:[0-9]+]], ${{[0-9]+}}, $[[OFFHI2]]
; ASM:       addiu $2, $[[BASE2]], %secrel_lo(tls_var)
define ptr @addr_tls() {
  ret ptr @tls_var
}

; ASM-LABEL: get_pair_second:
; ASM:       lui $[[PAIRHI:[0-9]+]], %secrel_hi(tls_pair)
; ASM:       addu $[[PAIRBASE:[0-9]+]], ${{[0-9]+}}, $[[PAIRHI]]
; ASM:       addiu $[[PAIRPTR:[0-9]+]], $[[PAIRBASE]], %secrel_lo(tls_pair)
; ASM:       lw $2, 4($[[PAIRPTR]])
define i32 @get_pair_second() {
  %p = getelementptr inbounds %struct.Pair, ptr @tls_pair, i32 0, i32 1
  %v = load i32, ptr %p, align 4
  ret i32 %v
}

; ASM-LABEL: set_static_tls:
; ASM:       lui $[[STHI:[0-9]+]], %secrel_hi(static_tls)
; ASM:       addu $[[STBASE:[0-9]+]], ${{[0-9]+}}, $[[STHI]]
; ASM:       sw $4, %secrel_lo(static_tls)($[[STBASE]])
define void @set_static_tls(i32 %x) {
  store i32 %x, ptr @static_tls, align 4
  ret void
}

; OBJ: Name: .tls$
; OBJ: Relocations [
; OBJ: Section ({{[0-9]+}}) .text {
; OBJ:   IMAGE_REL_MIPS_REFHI _tls_index
; OBJ:   IMAGE_REL_MIPS_PAIR
; OBJ:   IMAGE_REL_MIPS_REFLO _tls_index
; OBJ:   IMAGE_REL_MIPS_SECRELHI tls_var
; OBJ:   IMAGE_REL_MIPS_PAIR
; OBJ:   IMAGE_REL_MIPS_SECRELLO tls_var
; OBJ:   IMAGE_REL_MIPS_SECRELHI tls_pair
; OBJ:   IMAGE_REL_MIPS_PAIR
; OBJ:   IMAGE_REL_MIPS_SECRELLO tls_pair
; OBJ:   IMAGE_REL_MIPS_SECRELHI static_tls
; OBJ:   IMAGE_REL_MIPS_PAIR
; OBJ:   IMAGE_REL_MIPS_SECRELLO static_tls
