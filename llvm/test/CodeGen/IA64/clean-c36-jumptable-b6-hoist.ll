; RUN: llc -mtriple=ia64-pc-windows-msvc -mcpu=itanium2 -O2 -verify-machineinstrs < %s \
; RUN:   | FileCheck %s --check-prefixes=CHECK,WIN
; RUN: llc -mtriple=ia64-unknown-linux-gnu -mcpu=itanium2 -O2 -verify-machineinstrs < %s \
; RUN:   | FileCheck %s --check-prefixes=CHECK,ELF
; RUN: llc -mtriple=ia64-pc-windows-msvc -mcpu=poulson -O2 -verify-machineinstrs < %s \
; RUN:   | FileCheck %s --check-prefixes=CHECK,WIN
; RUN: llc -mtriple=ia64-pc-windows-msvc -mcpu=itanium2 -O2 -mattr=-invariant-function-descriptors -verify-machineinstrs < %s \
; RUN:   | FileCheck %s --check-prefixes=NOINV
; RUN: llc -mtriple=ia64-pc-windows-msvc -mcpu=itanium2 -O2 -ia64-fixed-range=r14-r31 -verify-machineinstrs < %s \
; RUN:   | FileCheck %s --check-prefixes=FIXED

; Commit 36 regression suite:
;   1. Switch/jump-table threshold calibration (MinimumJumpTableEntries = 6):
;      - 5-case switch lowers to compare-and-branch cascade (no .LJTI / br b6).
;      - 6-case dense switch lowers to compact @gprel jump table + br b6.
;   2. Indirect-call descriptor hoisting & early `mov b6 = EntryVA` scheduling:
;      - Hoists `ld8 EntryVA` + `mov b6 = EntryVA` ahead of independent stores
;        and outgoing argument setup (>= 1 stop-group lead time before br.call)
;        while keeping `ld8 r1` after GP-relative address materialization.
;   3. Back-to-back indirect calls preserve strict `b6` ordering (no clobber).
;   4. Soundness negative: dynamic stack-allocated function descriptor written
;      before an indirect call is NOT marked invariant (ld8 stays after stores).

@g_val = external global i64
@g_fp = external global ptr
declare i64 @callee_stub(i64)

; 1a. 5-case switch MUST NOT emit an indirect jump table (compare-branch cascade).
define i64 @switch_5_no_jumptable(i32 %k, i64 %a, i64 %b) {
; WIN-LABEL: .proc .switch_5_no_jumptable
; ELF-LABEL: .proc switch_5_no_jumptable
; CHECK-NOT: .LJTI0_
; CHECK-NOT: br.cond.sptk.few b6
; CHECK:     br.ret.sptk.many b0
entry:
  switch i32 %k, label %sw.default [
    i32 0, label %sw.0
    i32 1, label %sw.1
    i32 2, label %sw.2
    i32 3, label %sw.3
    i32 4, label %sw.4
  ]
sw.0:
  %r0 = add i64 %a, 11
  ret i64 %r0
sw.1:
  %r1 = sub i64 %a, %b
  ret i64 %r1
sw.2:
  %r2 = xor i64 %a, %b
  ret i64 %r2
sw.3:
  %r3 = shl i64 %a, 3
  ret i64 %r3
sw.4:
  %r4 = lshr i64 %b, 2
  ret i64 %r4
sw.default:
  ret i64 %b
}

; 1b. Dense 6-case switch MUST still emit a compact @gprel jump table.
define i64 @switch_6_uses_jumptable(i32 %k, i64 %a, i64 %b) {
; WIN-LABEL: .proc .switch_6_uses_jumptable
; ELF-LABEL: .proc switch_6_uses_jumptable
; CHECK:     mov{{[[:space:]]+}}b6 = r{{[0-9]+}}
; CHECK:     br.cond.sptk.few b6
; WIN:       .LJTI1_0:
; WIN:       .long @gprel($LBB1_
; ELF:       .LJTI1_0:
; ELF:       .long @gprel(.LBB1_
entry:
  switch i32 %k, label %sw.default [
    i32 0, label %sw.0
    i32 1, label %sw.1
    i32 2, label %sw.2
    i32 3, label %sw.3
    i32 4, label %sw.4
    i32 5, label %sw.5
  ]
sw.0:
  %r0 = add i64 %a, 11
  ret i64 %r0
sw.1:
  %r1 = sub i64 %a, %b
  ret i64 %r1
sw.2:
  %r2 = xor i64 %a, %b
  ret i64 %r2
sw.3:
  %r3 = shl i64 %a, 3
  ret i64 %r3
sw.4:
  %r4 = lshr i64 %b, 2
  ret i64 %r4
sw.5:
  %r5 = or i64 %a, 255
  ret i64 %r5
sw.default:
  ret i64 %b
}

; 2. Indirect call hoists `ld8 EntryVA` + `mov b6 = EntryVA` ahead of
;    independent stores and outgoing argument setup (distance >= 1 cycle before
;    `br.call.sptk.many b0 = b6`) while keeping `ld8 r1` after GP-relative
;    `addl ..., r1` loads.
define i64 @hoist_b6_before_stores_and_args(ptr %p, i64 %a, i64 %b, i64 %c) {
; WIN-LABEL: .proc .hoist_b6_before_stores_and_args
; ELF-LABEL: .proc hoist_b6_before_stores_and_args
; CHECK:     addl r{{[0-9]+}} = @ltoff{{x?}}(g_val), r1
; CHECK:     addl r{{[0-9]+}} = @ltoff{{x?}}(g_fp), r1
; CHECK:     ld8 r1 = [{{r[0-9]+}}]
; CHECK:     mov{{[[:space:]]+}}b6 = r{{[0-9]+}}
; CHECK:     ;;
; CHECK:     st8 [{{r[0-9]+}}] = r{{[0-9]+}}
; CHECK:     br.call.sptk.many b0 = b6 ;;
entry:
  %fn = load ptr, ptr @g_fp, align 8
  %v0 = load i64, ptr @g_val, align 8
  %v1 = add i64 %v0, %a
  store i64 %v1, ptr @g_val, align 8
  %v2 = load i64, ptr %p, align 8
  %v3 = xor i64 %v2, %b
  %v4 = mul i64 %v3, %c
  store i64 %v4, ptr %p, align 8
  %res = call i64 %fn(i64 %v4, i64 %v3, i64 %v1)
  ret i64 %res
}

; 3. Back-to-back indirect calls in one basic block must keep their `b6`
;    assignments strictly ordered around the first `br.call` (no clobber).
define i64 @back_to_back_indirect_calls(ptr %f1, ptr %f2, i64 %x) {
; WIN-LABEL: .proc .back_to_back_indirect_calls
; ELF-LABEL: .proc back_to_back_indirect_calls
; CHECK:     mov{{[[:space:]]+}}b6 = r{{[0-9]+}}
; CHECK:     br.call.sptk.many b0 = b6 ;;
; CHECK:     mov{{[[:space:]]+}}r1 = r{{[0-9]+}}
; CHECK:     mov{{[[:space:]]+}}b6 = r{{[0-9]+}}
; CHECK:     br.call.sptk.many b0 = b6 ;;
; CHECK:     br.ret.sptk.many b0 ;;
entry:
  %r1 = call i64 %f1(i64 %x)
  %x2 = add i64 %r1, 7
  %r2 = call i64 %f2(i64 %x2)
  ret i64 %r2
}

; 4. NEGATIVE SOUNDNESS TEST: A dynamically constructed stack function
;    descriptor written immediately before calling through it MUST NOT hoist
;    its descriptor load above the initializing stores.
define i64 @dynamic_stack_descriptor_no_hoist(i64 %entry_ip, i64 %callee_gp, i64 %x) {
; WIN-LABEL: .proc .dynamic_stack_descriptor_no_hoist
; ELF-LABEL: .proc dynamic_stack_descriptor_no_hoist
; CHECK:     st8 [{{r[0-9]+}}] = r32
; CHECK:     ld8 r{{[0-9]+}} = [{{r[0-9]+}}]
; CHECK:     st8 [{{r[0-9]+}}] = r33
; CHECK:     mov{{[[:space:]]+}}b6 = r{{[0-9]+}}
; CHECK:     ld8 r1 = [{{r[0-9]+}}]
; CHECK:     br.call.sptk.many b0 = b6 ;;
entry:
  %desc = alloca [2 x i64], align 16
  store i64 %entry_ip, ptr %desc, align 16
  %gp_slot = getelementptr inbounds [2 x i64], ptr %desc, i64 0, i64 1
  store i64 %callee_gp, ptr %gp_slot, align 8
  %res = call i64 %desc(i64 %x)
  ret i64 %res
}

; 5. NEGATIVE SOUNDNESS TEST: A select-wrapped stack alloca descriptor MUST NOT
;    be marked invariant even under default +invariant-function-descriptors.
define i64 @select_stack_descriptor_no_hoist(i1 %c, i64 %entry_ip, i64 %callee_gp, i64 %x) {
; WIN-LABEL: .proc .select_stack_descriptor_no_hoist
; ELF-LABEL: .proc select_stack_descriptor_no_hoist
; CHECK:     st8 [{{r[0-9]+}}] = r33
; CHECK:     st8 [{{r[0-9]+}}] = r34
; CHECK:     ld8 r{{[0-9]+}} = [{{r[0-9]+}}]
; CHECK:     ld8 r1 = [{{r[0-9]+}}]
; CHECK:     mov{{[[:space:]]+}}b6 = r{{[0-9]+}}
; CHECK:     br.call.sptk.many b0 = b6 ;;
entry:
  %desc = alloca [2 x i64], align 16
  store i64 %entry_ip, ptr %desc, align 16
  %gp_slot = getelementptr inbounds [2 x i64], ptr %desc, i64 0, i64 1
  store i64 %callee_gp, ptr %gp_slot, align 8
  %fn = select i1 %c, ptr %desc, ptr @callee_stub
  %res = call i64 %fn(i64 %x)
  ret i64 %res
}

; 6. NEGATIVE SOUNDNESS TEST (-mattr=-invariant-function-descriptors):
;    Aliased pointer arguments (%w == %fn) MUST NOT hoist descriptor loads
;    above initializing stores when invariant-function-descriptors is disabled.
define i64 @alias_descriptor_noinv(ptr %w, ptr %fn, i64 %entry_ip, i64 %callee_gp) {
; WIN-LABEL:   .proc .alias_descriptor_noinv
; ELF-LABEL:   .proc alias_descriptor_noinv
; NOINV-LABEL: .proc .alias_descriptor_noinv
; NOINV:       st8 [r32] = r34
; NOINV:       st8 [{{r[0-9]+}}] = r35
; NOINV:       ld8 r{{[0-9]+}} = [r33]
; NOINV:       mov{{[[:space:]]+}}b6 = r{{[0-9]+}}
; NOINV:       br.call.sptk.many b0 = b6 ;;
entry:
  store i64 %entry_ip, ptr %w, align 8
  %w8 = getelementptr inbounds i8, ptr %w, i64 8
  store i64 %callee_gp, ptr %w8, align 8
  %res = call i64 %fn()
  ret i64 %res
}

; 7. LIVENESS / FIXED-RANGE REGRESSION: Indirect call where callee pointer
;    aliases an implicit sret argument in r8 (must not prematurely kill r8),
;    and also verified under -ia64-fixed-range=r14-r31 (fallback scratch pool).
define void @sret_self_indirect_call(ptr %fn) {
; WIN-LABEL:   .proc .sret_self_indirect_call
; ELF-LABEL:   .proc sret_self_indirect_call
; FIXED-LABEL: .proc .sret_self_indirect_call
; CHECK:       mov{{[[:space:]]+}}b6 = r{{[0-9]+}}
; CHECK:       br.call.sptk.many b0 = b6 ;;
; FIXED:       mov{{[[:space:]]+}}b6 = r{{[0-9]+}}
; FIXED:       br.call.sptk.many b0 = b6 ;;
entry:
  call void %fn(ptr sret([32 x i8]) %fn)
  ret void
}
