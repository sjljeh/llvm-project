; RUN: %if arm-registered-target %{ llc -mtriple=thumbv7-pc-windows-msvc -O2 < %s | FileCheck %s --check-prefix=ARM32 %}
; RUN: %if arm-registered-target %{ llc -mtriple=thumbv7-pc-windows-msvc -mattr=+hwdiv -O2 < %s | FileCheck %s --check-prefix=ARM32-HWDIV %}
; RUN: %if aarch64-registered-target %{ llc -mtriple=aarch64-pc-windows-msvc -O2 < %s | FileCheck %s --check-prefix=ARM64 %}
; RUN: %if mips-registered-target %{ llc -mtriple=mipsel-pc-windows-msvc12.0 -O2 < %s | FileCheck %s --check-prefix=MIPS %}
; RUN: %if powerpc-registered-target %{ llc -mtriple=powerpcle-pc-windows-msvc -O2 < %s | FileCheck %s --check-prefix=PPC %}
; RUN: %if alpha-registered-target %{ llc -mtriple=alpha-pc-windows-msvc -O2 < %s | FileCheck %s --check-prefix=ALPHA %}
; RUN: %if ia64-registered-target %{ llc -mtriple=ia64-pc-windows-msvc -O2 < %s | FileCheck %s --check-prefix=IA64 %}
; RUN: %if riscv-registered-target %{ llc -mtriple=riscv64-unknown-linux-gnu -mattr=+m -O2 < %s | FileCheck %s --check-prefix=RISCV %}

declare i32 @llvm.trapping.sdiv.i32(i32, i32)
declare i32 @llvm.trapping.udiv.i32(i32, i32)
declare i32 @llvm.trapping.srem.i32(i32, i32)
declare i32 @llvm.trapping.urem.i32(i32, i32)
declare i64 @llvm.trapping.sdiv.i64(i64, i64)
declare i64 @llvm.trapping.srem.i64(i64, i64)

define i32 @t_sdiv32(i32 %a, i32 %b) {
; ARM32-LABEL: t_sdiv32:
; ARM32:       cbz r1, [[TRAP:.*]]
; ARM32:       bl __rt_sdiv
; ARM32:       [[TRAP]]:
; ARM32-NEXT:  __brkdiv0
;
; ARM32-HWDIV-LABEL: t_sdiv32:
; ARM32-HWDIV:       cmp r1, #0
; ARM32-HWDIV:       sdiv{{.*}} r0, r0, r1
; ARM32-HWDIV:       __brkdiv0
;
; ARM64-LABEL: t_sdiv32:
; ARM64:       sdiv w0, w0, w1
;
; MIPS-LABEL: t_sdiv32:
; MIPS:       div $zero, $4, $5
; MIPS-NEXT:  teq $5, $zero, 7
; MIPS-NEXT:  mflo $2
;
; PPC-LABEL: ..t_sdiv32:
; PPC:       divw 3, 3, 4
; PPC-NEXT:  twi 6, 4, 0
;
; ALPHA-LABEL: t_sdiv32:
; ALPHA:       bsr $26,$_OtsDivide64..ng
;
; IA64-LABEL: t_sdiv32:
; IA64:       cmp.eq.unc p15, p0 = r0,
; IA64:       (p15) break.m 1
;
; RISCV-LABEL: t_sdiv32:
; RISCV:       div{{w?}} a0, a0, a1
  %r = call i32 @llvm.trapping.sdiv.i32(i32 %a, i32 %b)
  ret i32 %r
}

define i32 @t_srem32(i32 %a, i32 %b) {
; ARM32-LABEL: t_srem32:
; ARM32-NOT:   __modsi3
; ARM32:       cbz r1, [[TRAP:.*]]
; ARM32:       bl __rt_sdiv
; ARM32:       mov r0, r1
; ARM32:       [[TRAP]]:
; ARM32-NEXT:  __brkdiv0
;
; ARM32-HWDIV-LABEL: t_srem32:
; ARM32-HWDIV-NOT:   __modsi3
; ARM32-HWDIV:       cmp r1, #0
; ARM32-HWDIV:       sdiv{{.*}}
; ARM32-HWDIV:       mls{{.*}}
; ARM32-HWDIV:       __brkdiv0
;
; ARM64-LABEL: t_srem32:
; ARM64-NOT:   __modsi3
; ARM64:       sdiv
; ARM64:       msub
;
; MIPS-LABEL: t_srem32:
; MIPS-NOT:   __modsi3
; MIPS:       div $zero, $4, $5
; MIPS-NEXT:  teq $5, $zero, 7
; MIPS-NEXT:  mfhi $2
;
; PPC-LABEL: ..t_srem32:
; PPC-NOT:   __modsi3
; PPC:       divw
; PPC-NEXT:  twi 6, 4, 0
; PPC:       mullw
; PPC:       sub
;
; ALPHA-LABEL: t_srem32:
; ALPHA:       bsr $26,$_OtsRemainder64..ng
;
; IA64-LABEL: t_srem32:
; IA64:       cmp.eq.unc p15, p0 = r0,
; IA64:       (p15) break.m 1
;
; RISCV-LABEL: t_srem32:
; RISCV:       remw a0, a0, a1
  %r = call i32 @llvm.trapping.srem.i32(i32 %a, i32 %b)
  ret i32 %r
}

define i64 @t_sdiv64(i64 %a, i64 %b) {
; ARM32-LABEL: t_sdiv64:
; ARM32-NOT:   __divdi3
; ARM32:       orrs.w
; ARM32:       bl __rt_sdiv64
; ARM32:       __brkdiv0
;
; ARM32-HWDIV-LABEL: t_sdiv64:
; ARM32-HWDIV-NOT:   __divdi3
; ARM32-HWDIV:       orrs.w
; ARM32-HWDIV:       bl __rt_sdiv64
; ARM32-HWDIV:       __brkdiv0
;
; ARM64-LABEL: t_sdiv64:
; ARM64:       sdiv x0, x0, x1
;
; MIPS-LABEL: t_sdiv64:
; MIPS:       jal __ll_div
;
; PPC-LABEL: ..t_sdiv64:
; PPC:       bl ..__i64div
;
; ALPHA-LABEL: t_sdiv64:
; ALPHA:       bsr $26,$_OtsDivide64..ng
;
; IA64-LABEL: t_sdiv64:
; IA64:       cmp.eq.unc p15, p0 = r0, r33
; IA64:       (p15) break.m 1
;
; RISCV-LABEL: t_sdiv64:
; RISCV:       div a0, a0, a1
  %r = call i64 @llvm.trapping.sdiv.i64(i64 %a, i64 %b)
  ret i64 %r
}

define i64 @t_srem64(i64 %a, i64 %b) {
; ARM32-LABEL: t_srem64:
; ARM32-NOT:   __moddi3
; ARM32:       orrs.w
; ARM32:       bl __rt_sdiv64
; ARM32:       __brkdiv0
;
; ARM64-LABEL: t_srem64:
; ARM64-NOT:   __moddi3
; ARM64:       sdiv
; ARM64:       msub
;
; MIPS-LABEL: t_srem64:
; MIPS:       jal __ll_rem
;
; PPC-LABEL: ..t_srem64:
; PPC:       bl ..__i64rem
;
; ALPHA-LABEL: t_srem64:
; ALPHA:       bsr $26,$_OtsRemainder64..ng
;
; IA64-LABEL: t_srem64:
; IA64:       cmp.eq.unc p15, p0 = r0, r33
; IA64:       (p15) break.m 1
;
; RISCV-LABEL: t_srem64:
; RISCV:       rem a0, a0, a1
  %r = call i64 @llvm.trapping.srem.i64(i64 %a, i64 %b)
  ret i64 %r
}

define i32 @t_dead_div(i32 %a, i32 %b) {
; ARM32-LABEL: t_dead_div:
; ARM32:       cbz r1,
; ARM32:       __brkdiv0
;
; ARM32-HWDIV-LABEL: t_dead_div:
; ARM32-HWDIV:       cmp r1, #0
; ARM32-HWDIV:       __brkdiv0
;
; MIPS-LABEL: t_dead_div:
; MIPS:       teq $5, $zero, 7
;
; PPC-LABEL: ..t_dead_div:
; PPC:       twi 6, 4, 0
;
; ALPHA-LABEL: t_dead_div:
; ALPHA:       bsr $26,$_OtsDivide64..ng
;
; IA64-LABEL: t_dead_div:
; IA64:       (p15) break.m 1
  %r = call i32 @llvm.trapping.sdiv.i32(i32 %a, i32 %b)
  ret i32 0
}

define i32 @t_div_zero(i32 %a) {
; ARM32-LABEL: t_div_zero:
; ARM32:       cbz r0,
; ARM32:       __brkdiv0
;
; ARM32-HWDIV-LABEL: t_div_zero:
; ARM32-HWDIV:       cmp r0, #0
; ARM32-HWDIV:       __brkdiv0
;
; MIPS-LABEL: t_div_zero:
; MIPS:       teq ${{[0-9]+}}, $zero, 7
;
; PPC-LABEL: ..t_div_zero:
; PPC:       divw
; PPC-NEXT:  twi 6, {{[0-9]+}}, 0
;
; ALPHA-LABEL: t_div_zero:
; ALPHA:       bsr $26,$_OtsDivide64..ng
;
; IA64-LABEL: t_div_zero:
; IA64:       (p15) break.m 1
  %r = call i32 @llvm.trapping.sdiv.i32(i32 %a, i32 0)
  ret i32 %r
}
