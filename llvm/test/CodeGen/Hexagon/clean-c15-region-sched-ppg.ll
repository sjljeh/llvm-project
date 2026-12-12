; RUN: llc -mtriple=hexagon-unknown-elf -mcpu=hexagonv68 -O2 -hexagon-initial-cfg-cleanup=0 -verify-machineinstrs < %s | FileCheck %s
; RUN: llc -mtriple=hexagon-unknown-elf -mcpu=hexagonv68 -O2 -hexagon-initial-cfg-cleanup=0 -verify-machineinstrs -hexagon-region-sched=false < %s | FileCheck %s --check-prefix=NO-RS
; RUN: llc -mtriple=hexagon-unknown-elf -mcpu=hexagonv68 -O2 -hexagon-initial-cfg-cleanup=0 -verify-machineinstrs -hexagon-ppg=false < %s | FileCheck %s --check-prefix=NO-PPG
; RUN: llc -mtriple=hexagon-unknown-elf -mcpu=hexagonv68 -O2 -hexagon-initial-cfg-cleanup=0 -verify-machineinstrs -filetype=obj < %s -o /dev/null

declare void @cold_sink(i32) nounwind
declare i32 @arm_a(i32) nounwind
declare i32 @arm_b(i32) nounwind

; Test 1: Pre-RA MachineRegionScheduler merges identical pure scalar ALU ops
; from both arms of a branch into open VLIW slots of the dominating header.
define i32 @sibling_merge_diamond(i32 %cond, i32 %a, i32 %b, i32 %c) nounwind {
; CHECK-LABEL: sibling_merge_diamond:
; CHECK:       // %bb.0:
; CHECK-NOT:   // %bb.
; CHECK:       mpyi(r{{[0-9]+}},r{{[0-9]+}})
; CHECK-NOT:   mpyi(
; NO-RS-LABEL: sibling_merge_diamond:
; NO-RS:       // %bb.0:
; NO-RS-NOT:   mpyi(
; NO-RS:       // %bb.1:
; NO-RS:       mpyi(
entry:
  %cmp = icmp eq i32 %cond, 0
  br i1 %cmp, label %left, label %right

left:
  %m1 = mul i32 %a, %b
  %x1 = or i32 %m1, %c
  %r1 = call i32 @arm_a(i32 %x1)
  ret i32 %r1

right:
  %m2 = mul i32 %a, %b
  %x2 = xor i32 %m2, %c
  %r2 = call i32 @arm_b(i32 %x2)
  ret i32 %r2
}

; Test 2: Pre-RA MachineRegionScheduler hoists a fault-free aligned load from
; a globally dereferenceable nofree pointer into open VLIW slots of %bb.0
; across a cold-exit guard branch.
define i32 @hoist_safe_deref_load(i32 %flag, ptr dereferenceable(16) align 4 %p, i32 %x) nounwind nofree {
; CHECK-LABEL: hoist_safe_deref_load:
; CHECK:       // %bb.0:
; CHECK-NOT:   // %bb.
; CHECK:       r{{[0-9]+}} = memw(r1+#8)
; NO-RS-LABEL: hoist_safe_deref_load:
; NO-RS:       // %bb.0:
; NO-RS-NOT:   = memw(r1+#8)
; NO-RS:       // %bb.1:
; NO-RS:       memw(r1+#8)
entry:
  %c = icmp eq i32 %flag, 0
  br i1 %c, label %cold, label %hot

hot:
  %gep = getelementptr inbounds i32, ptr %p, i32 2
  %val = load i32, ptr %gep, align 4
  %sum = add i32 %val, %x
  %mul = mul i32 %sum, 3
  %r = call i32 @arm_a(i32 %mul)
  ret i32 %r

cold:
  call void @cold_sink(i32 %x)
  ret i32 0
}

; Test 3: Predicate Partition Graph (PPG) proves disjointness across
; complementary predicates (pN / !pN) during post-RA scheduling and VLIW
; packetization, shaving a full VLIW packet (8 -> 7 packets) off saturation.
define i64 @ppg_disjoint_pred_pack(double %x) nounwind {
; CHECK-LABEL: ppg_disjoint_pred_pack:
; CHECK:       p1 = or(p2,p1)
; CHECK-NEXT:  }
; CHECK-NEXT:  {
; CHECK-NEXT:    p2 = dfcmp.uo(r1:0,r5:4)
; CHECK-NEXT:    p3 = dfcmp.gt(r1:0,r5:4)
; CHECK-NEXT:    if (p1) r2 = ##-2147483648
; CHECK-NEXT:  }
; CHECK-NEXT:  {
; CHECK-NEXT:    p2 = and(p3,!p2)
; CHECK-NEXT:    r1 = mux(p1,r6,r2)
; CHECK-NEXT:    if (!p1) r2 = add(r3,#0)
; CHECK-NEXT:  }
; CHECK-NEXT:  {
; CHECK-NEXT:    if (p2) r1 = #-1
; CHECK-NEXT:    if (p2) r2 = ##2147483647
; CHECK-NEXT:  }
; CHECK-NEXT:  {
; CHECK-NEXT:    r0 = mux(p0,r6,r1)
; CHECK-NEXT:    jumpr r31
; CHECK-NEXT:    r1 = mux(p0,r6,r2)
; CHECK-NEXT:  }
; NO-PPG-LABEL: ppg_disjoint_pred_pack:
; NO-PPG:      r2 = mux(p1,##-2147483648,r3)
  %r = call i64 @llvm.fptosi.sat.i64.f64(double %x)
  ret i64 %r
}

declare i64 @llvm.fptosi.sat.i64.f64(double) nounwind readnone
