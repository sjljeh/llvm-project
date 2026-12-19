; RUN: llc -mtriple=powerpcle-pc-windows-msvc -O2 -verify-machineinstrs < %s | FileCheck %s

; Verify that in 32-bit Windows PowerPC variadic functions, entry-block
; parameter allocas for named arguments are homed directly into the caller's
; parameter save area (caller_SP + 24 + offset), contiguous with the homed
; vararg registers, so pointer arithmetic (&last_named + sizeof(last_named))
; addresses the first variadic argument with zero offset error.

declare i32 @sink(ptr)

define i32 @vararg_1named(i32 %a, ...) {
; CHECK-LABEL: ..vararg_1named:
; CHECK:       stwu 1, -64(1)
; With F=64 (56 min frame + 8 save): caller_SP+24 = 88(1), +28 = 92(1), ..., +52 = 116(1).
; CHECK-DAG:   stw 3, 88(1)
; CHECK-DAG:   stw 4, 92(1)
; CHECK-DAG:   stw 5, 96(1)
; CHECK-DAG:   stw 10, 116(1)
; CHECK-DAG:   addi {{[0-9]+}}, 1, 92
; CHECK:       bl ..sink
entry:
  %a.addr = alloca i32, align 4
  store i32 %a, ptr %a.addr, align 4
  %ap = getelementptr inbounds i8, ptr %a.addr, i32 4
  %r = call i32 @sink(ptr %ap)
  ret i32 %r
}

define i32 @vararg_4named(i32 %a, i32 %b, i32 %c, i32 %d, ...) {
; CHECK-LABEL: ..vararg_4named:
; CHECK:       stwu 1, -64(1)
; d is at caller_SP+36 = 100(1); first vararg (r7) is at caller_SP+40 = 104(1).
; CHECK-DAG:   stw 6, 100(1)
; CHECK-DAG:   stw 7, 104(1)
; CHECK-DAG:   stw 8, 108(1)
; CHECK-DAG:   stw 9, 112(1)
; CHECK-DAG:   stw 10, 116(1)
; CHECK-DAG:   addi 3, 1, 104
; CHECK:       bl ..sink
entry:
  %d.addr = alloca i32, align 4
  store i32 %d, ptr %d.addr, align 4
  %ap = getelementptr inbounds i8, ptr %d.addr, i32 4
  %r = call i32 @sink(ptr %ap)
  ret i32 %r
}

define i32 @vararg_9named(i32 %a, i32 %b, i32 %c, i32 %d, i32 %e, i32 %f, i32 %g, i32 %h, i32 %i, ...) {
; CHECK-LABEL: ..vararg_9named:
; CHECK:       stwu 1, -64(1)
; i (9th arg) is at caller_SP+56 = 120(1); first vararg is at caller_SP+60 = 124(1).
; CHECK:       addi 3, 1, 124
; CHECK:       bl ..sink
entry:
  %i.addr = alloca i32, align 4
  store i32 %i, ptr %i.addr, align 4
  %ap = getelementptr inbounds i8, ptr %i.addr, i32 4
  %r = call i32 @sink(ptr %ap)
  ret i32 %r
}

define i32 @vararg_double_named(i32 %a, double %d, ...) {
; CHECK-LABEL: ..vararg_double_named:
; CHECK:       stwu 1, -64(1)
; a at caller_SP+24, padding +28, d (8-byte aligned) at caller_SP+32 = 96(1);
; first vararg (r7) at caller_SP+40 = 104(1).
; CHECK-DAG:   stfd 1, 96(1)
; CHECK-DAG:   stw 7, 104(1)
; CHECK-DAG:   addi 3, 1, 104
; CHECK:       bl ..sink
entry:
  %d.addr = alloca double, align 8
  store double %d, ptr %d.addr, align 8
  %ap = getelementptr inbounds i8, ptr %d.addr, i32 8
  %r = call i32 @sink(ptr %ap)
  ret i32 %r
}
