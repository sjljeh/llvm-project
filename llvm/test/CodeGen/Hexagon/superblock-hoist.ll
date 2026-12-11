; RUN: llc -mtriple=hexagon-unknown-elf -mcpu=hexagonv68 -O2 -verify-machineinstrs < %s | FileCheck %s
; RUN: llc -mtriple=hexagon-unknown-elf -mcpu=hexagonv68 -O2 -hexagon-superblock-hoist=false -verify-machineinstrs < %s | FileCheck %s --check-prefix=NOHOIST

declare i32 @cold_handler(i32)

; Verify DFA-gated SuperblockHoist runs cleanly on Hexagon without breaking
; MachineVerifier or prologue/epilogue co-packetization.
; CHECK-LABEL: hoist_across_cold_guard:
; CHECK: call cold_handler
; CHECK: allocframe
; CHECK: deallocframe
; NOHOIST-LABEL: hoist_across_cold_guard:
; NOHOIST: call cold_handler
; NOHOIST: allocframe
; NOHOIST: deallocframe
define i32 @hoist_across_cold_guard(i32 %flag, ptr dereferenceable(4) %p, i32 %a, i32 %b) {
entry:
  %c0 = icmp eq i32 %flag, 0
  br i1 %c0, label %err, label %mid, !prof !0

mid:
  %v0 = load i32, ptr %p, align 4
  %s0 = add i32 %v0, %a
  %c1 = icmp eq i32 %s0, 0
  br i1 %c1, label %err, label %hot, !prof !0

hot:
  %s1 = add i32 %a, %b
  %s2 = xor i32 %s1, 19
  %res = add i32 %s0, %s2
  ret i32 %res

err:
  %e = call i32 @cold_handler(i32 %a)
  ret i32 %e
}

!0 = !{!"branch_weights", i32 1, i32 99}
