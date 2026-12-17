; Verify the R10000 LL/SC speculative retry erratum workaround emits branch-likely
; beqzl with a nop delay slot for sc retry loops when targeting r10000 or
; +fix-r10000, while plain mips4 keeps normal beqz.
; RUN: llc -mtriple=mipsel-pc-windows-msvc -mcpu=r10000 -O2 < %s \
; RUN:   | FileCheck %s --check-prefixes=ALL,R10K32
; RUN: llc -mtriple=mipsel-pc-windows-msvc -mcpu=mips4 -mattr=+fix-r10000 -O2 < %s \
; RUN:   | FileCheck %s --check-prefixes=ALL,R10K32
; RUN: llc -mtriple=mipsel-pc-windows-msvc -mcpu=mips4 -O2 < %s \
; RUN:   | FileCheck %s --check-prefixes=ALL,MIPS4
; RUN: llc -mtriple=mips64el-unknown-linux-gnu -mcpu=r10000 -O2 < %s \
; RUN:   | FileCheck %s --check-prefix=R10K64

; ALL-LABEL: atomic_inc32:
; R10K32:      ll ${{[0-9]+}}, 0($4)
; R10K32:      sc $[[SC:[0-9]+]], 0($4)
; R10K32-NEXT: beqzl $[[SC]],
; R10K32-NEXT: nop
; MIPS4:       sc $[[SC:[0-9]+]], 0($4)
; MIPS4-NEXT:  beqz $[[SC]],
define dso_local i32 @atomic_inc32(ptr %p) {
entry:
  %v = atomicrmw add ptr %p, i32 1 seq_cst
  ret i32 %v
}

; ALL-LABEL: atomic_cmpxchg32:
; R10K32:      ll ${{[0-9]+}}, 0($4)
; R10K32:      sc $[[SC:[0-9]+]], 0($4)
; R10K32-NEXT: beqzl $[[SC]],
; R10K32-NEXT: nop
; MIPS4:       sc $[[SC:[0-9]+]], 0($4)
; MIPS4-NEXT:  beqz $[[SC]],
define dso_local i32 @atomic_cmpxchg32(ptr %p, i32 %old, i32 %new) {
entry:
  %r = cmpxchg ptr %p, i32 %old, i32 %new seq_cst seq_cst
  %v = extractvalue { i32, i1 } %r, 0
  ret i32 %v
}

; ALL-LABEL: atomic_inc8:
; R10K32:      ll ${{[0-9]+}}, 0(${{[0-9]+}})
; R10K32:      sc $[[SC:[0-9]+]], 0(${{[0-9]+}})
; R10K32-NEXT: beqzl $[[SC]],
; R10K32-NEXT: nop
define dso_local i8 @atomic_inc8(ptr %p) {
entry:
  %v = atomicrmw add ptr %p, i8 1 seq_cst
  ret i8 %v
}

; R10K64-LABEL: atomic_inc64:
; R10K64:       lld ${{[0-9]+}}, 0($4)
; R10K64:       scd $[[SC:[0-9]+]], 0($4)
; R10K64-NEXT:  beqzl $[[SC]],
; R10K64-NEXT:  nop
define dso_local i64 @atomic_inc64(ptr %p) {
entry:
  %v = atomicrmw add ptr %p, i64 1 seq_cst
  ret i64 %v
}
