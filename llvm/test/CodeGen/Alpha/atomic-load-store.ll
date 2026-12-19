; RUN: llc -mtriple=alpha64-pc-windows-msvc -mcpu=ev67 -O2 -verify-machineinstrs < %s | FileCheck %s --check-prefix=BWX
; RUN: llc -mtriple=alpha-pc-windows-msvc -mcpu=ev4 -O2 -verify-machineinstrs < %s | FileCheck %s --check-prefix=EV4
; RUN: llc -mtriple=alpha-unknown-linux-gnu -mcpu=ev67 -O2 -verify-machineinstrs < %s | FileCheck %s --check-prefix=BWX

; Atomic loads must emit real load instructions (never ldl_l/stl_c writes that
; fault on read-only pages).
define i32 @load32_relaxed(ptr %p) {
; BWX-LABEL: load32_relaxed:
; BWX-NOT:   ldl_l
; BWX-NOT:   stl_c
; BWX-NOT:   mb
; BWX:       ldl $0,0($16)
; BWX:       ret
; EV4-LABEL: load32_relaxed:
; EV4-NOT:   ldl_l
; EV4-NOT:   stl_c
; EV4:       ldl $0,0($16)
; EV4:       ret
  %v = load atomic i32, ptr %p monotonic, align 4
  ret i32 %v
}

define i64 @load64_relaxed(ptr %p) {
; BWX-LABEL: load64_relaxed:
; BWX-NOT:   ldq_l
; BWX-NOT:   stq_c
; BWX-NOT:   mb
; BWX:       ldq $0,0($16)
; BWX:       ret
; EV4-LABEL: load64_relaxed:
; EV4-NOT:   ldq_l
; EV4-NOT:   stq_c
; EV4:       ldq $0,0($16)
; EV4:       ret
  %v = load atomic i64, ptr %p monotonic, align 8
  ret i64 %v
}

define i64 @load64_acquire(ptr %p) {
; BWX-LABEL: load64_acquire:
; BWX-NOT:   ldq_l
; BWX-NOT:   stq_c
; BWX:       ldq $0,0($16)
; BWX:       mb
; BWX:       ret
  %v = load atomic i64, ptr %p acquire, align 8
  ret i64 %v
}

define i32 @load32_seqcst(ptr %p) {
; BWX-LABEL: load32_seqcst:
; BWX-NOT:   ldl_l
; BWX-NOT:   stl_c
; BWX:       ldl $0,0($16)
; BWX:       mb
; BWX:       ret
  %v = load atomic i32, ptr %p seq_cst, align 4
  ret i32 %v
}

define void @store32_relaxed(ptr %p, i32 %v) {
; BWX-LABEL: store32_relaxed:
; BWX-NOT:   ldl_l
; BWX-NOT:   stl_c
; BWX-NOT:   mb
; BWX:       stl $17,0($16)
; BWX:       ret
  store atomic i32 %v, ptr %p monotonic, align 4
  ret void
}

define void @store64_release(ptr %p, i64 %v) {
; BWX-LABEL: store64_release:
; BWX-NOT:   ldq_l
; BWX-NOT:   stq_c
; BWX:       mb
; BWX:       stq $17,0($16)
; BWX-NOT:   mb
; BWX:       ret
  store atomic i64 %v, ptr %p release, align 8
  ret void
}

define void @store64_seqcst(ptr %p, i64 %v) {
; BWX-LABEL: store64_seqcst:
; BWX-NOT:   ldq_l
; BWX-NOT:   stq_c
; BWX:       mb
; BWX:       stq $17,0($16)
; BWX:       mb
; BWX:       ret
  store atomic i64 %v, ptr %p seq_cst, align 8
  ret void
}

define i8 @load8_relaxed(ptr %p) {
; BWX-LABEL: load8_relaxed:
; BWX-NOT:   ldl_l
; BWX:       ldbu $0,0($16)
; BWX:       ret
; EV4-LABEL: load8_relaxed:
; EV4-NOT:   ldl_l
; EV4:       ldq_u
; EV4:       extbl
; EV4:       ret
  %v = load atomic i8, ptr %p monotonic, align 1
  ret i8 %v
}

define void @store8_release(ptr %p, i8 %v) {
; BWX-LABEL: store8_release:
; BWX-NOT:   ldl_l
; BWX:       mb
; BWX:       stb $17,0($16)
; BWX:       ret
; EV4-LABEL: store8_release:
; EV4:       mb
; EV4:       ldl_l
; EV4:       stl_c
; EV4:       ret
  store atomic i8 %v, ptr %p release, align 1
  ret void
}
