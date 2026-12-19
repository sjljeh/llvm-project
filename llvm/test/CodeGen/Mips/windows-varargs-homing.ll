; Verify that address-taken named parameters of variadic functions on Windows
; MIPS O32 are homed in the caller's contiguous argument home area
; (incoming $sp + 0..12 and incoming stack slots) so va_start(ap, v) = &v + sizeof(v)
; reaches the homed variadic arguments directly.
; RUN: llc -mtriple=mipsel-pc-windows-msvc -O2 < %s | FileCheck %s --check-prefix=O2
; RUN: llc -mtriple=mipsel-pc-windows-msvc -O0 < %s | FileCheck %s --check-prefix=O0

declare void @consume(ptr)

; Frame has $ra save + 16-byte outgoing arg area -> incoming $sp is at FrameSize($sp).
; %n ($a0) must be stored at FrameSize+0($sp), contiguous with $a1/$a2/$a3 at +4/+8/+12,
; and (&n + 4) must point to FrameSize+4($sp).
; O2-LABEL: va_reg_param:
; O2:       addiu $sp, $sp, -[[FRAME:[0-9]+]]
; O2-DAG:   sw $4, [[FRAME]]($sp)
; O2-DAG:   sw $5, {{[0-9]+}}($sp)
; O2-DAG:   sw $6, {{[0-9]+}}($sp)
; O2-DAG:   sw $7, {{[0-9]+}}($sp)
; O2-NOT:   addiu $4, $sp, 16
; O2:       jal consume

; O0-LABEL: va_reg_param:
; O0:       addiu $sp, $sp, -[[FRAME0:[0-9]+]]
; O0-DAG:   sw $4, [[FRAME0]]($sp)
; O0-DAG:   sw $5, {{[0-9]+}}($sp)
; O0:       jal consume
define dso_local i32 @va_reg_param(i32 %n, ...) sspstrong {
entry:
  %n.addr = alloca i32, align 4
  store i32 %n, ptr %n.addr, align 4
  %ap = getelementptr inbounds i8, ptr %n.addr, i32 4
  call void @consume(ptr %ap)
  %first = load i32, ptr %ap, align 4
  ret i32 %first
}

; Verify the 5th named parameter (passed on the stack at incoming $sp + 16) is
; also mapped to its incoming stack slot rather than a disconnected local alloca.
; O2-LABEL: va_stack_param:
; O2:       addiu $sp, $sp, -24
; O2:       addiu ${{[0-9]+}}, $sp, 40
; O2:       jal consume
; O2:       ori $4, ${{[0-9]+}}, 4
; O2:       lw $2, 44($sp)
define dso_local i32 @va_stack_param(i32 %a, i32 %b, i32 %c, i32 %d, i32 %e, ...) {
entry:
  %e.addr = alloca i32, align 4
  store i32 %e, ptr %e.addr, align 4
  %ap = getelementptr inbounds i8, ptr %e.addr, i32 4
  call void @consume(ptr %ap)
  %first = load i32, ptr %ap, align 4
  ret i32 %first
}
