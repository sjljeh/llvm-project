; RUN: llc -mtriple=ia64-pc-windows-msvc -mcpu=itanium2 -O2 -verify-machineinstrs < %s | FileCheck %s

; 1. Pure variadic indirect musttail vcall thunk stays 100% frameless:
;    no `alloc`, no `adds r12`, loads entry + GP from plabel, and branches via
;    `br.cond.sptk.many b6`, leaving r32..r39, f8..f15, r8, b0, ar.pfs intact.
define void @vcall_thunk_slot0(ptr %this, ...) nounwind {
; CHECK-LABEL: .proc .vcall_thunk_slot0
; CHECK-NOT:   alloc
; CHECK-NOT:   adds r12
; CHECK-NOT:   st8.spill
; CHECK:       ld8 [[VPTR:r[0-9]+]] = [r32]
; CHECK:       ld8 [[PLABEL:r[0-9]+]] = {{\[}}[[VPTR]]{{\]}}
; CHECK-DAG:   ld8 [[ENTRY:r[0-9]+]] = {{\[}}[[PLABEL]]{{\]}}
; CHECK-DAG:   adds [[GPADDR:r[0-9]+]] = 8, [[PLABEL]]
; CHECK-DAG:   ld8 r1 = {{\[}}[[GPADDR]]{{\]}}
; CHECK-DAG:   mov b6 = [[ENTRY]]
; CHECK:       br.cond.sptk.many b6
; CHECK:       .endp .vcall_thunk_slot0
entry:
  %vtable = load ptr, ptr %this, align 8
  %vfn = load ptr, ptr %vtable, align 8
  musttail call void (ptr, ...) %vfn(ptr %this, ...)
  ret void
}

; 2. Multiple-inheritance this-adjusting variadic musttail thunk modifies r32
;    in place while staying frameless and preserving all other argument regs.
define void @vcall_thunk_adjust_this(ptr %this, ...) nounwind {
; CHECK-LABEL: .proc .vcall_thunk_adjust_this
; CHECK-NOT:   alloc
; CHECK-NOT:   adds r12
; CHECK:       adds r32 = -16, r32
; CHECK:       ld8 r1 =
; CHECK:       mov b6 =
; CHECK:       br.cond.sptk.many b6
; CHECK:       .endp .vcall_thunk_adjust_this
entry:
  %adj = getelementptr inbounds i8, ptr %this, i64 -16
  %vtable = load ptr, ptr %adj, align 8
  %slot = getelementptr inbounds ptr, ptr %vtable, i64 2
  %vfn = load ptr, ptr %slot, align 8
  musttail call void (ptr, ...) %vfn(ptr %adj, ...)
  ret void
}

; 3. Direct musttail call forwarding >8 arguments (including stack overflow
;    slots at [entry_sp + 16]) branches directly via br.cond.sptk.many.
declare i64 @direct_target(i64, i64, i64, i64, i64, i64, i64, i64, i64, i64)

define i64 @direct_musttail_many_args(i64 %a0, i64 %a1, i64 %a2, i64 %a3,
                                      i64 %a4, i64 %a5, i64 %a6, i64 %a7,
                                      i64 %s0, i64 %s1) nounwind {
; CHECK-LABEL: .proc .direct_musttail_many_args
; CHECK-NOT:   br.call
; CHECK:       br.cond.sptk.many .direct_target
; CHECK:       .endp .direct_musttail_many_args
entry:
  %r = musttail call i64 @direct_target(i64 %a0, i64 %a1, i64 %a2, i64 %a3,
                                        i64 %a4, i64 %a5, i64 %a6, i64 %a7,
                                        i64 %s0, i64 %s1)
  ret i64 %r
}

; 4. Framed function that performs a normal call before an indirect musttail
;    call restores sp, b0, and ar.pfs before branching via br.cond.sptk.many b6.
declare void @side_effect(i64)

define i64 @framed_indirect_musttail(ptr %fn, i64 %x, double %y) nounwind {
; CHECK-LABEL: .proc .framed_indirect_musttail
; CHECK:       alloc
; CHECK:       br.call.sptk.many b0 = .side_effect
; CHECK-DAG:   mov.ret.sptk b0 =
; CHECK-DAG:   mov.i ar.pfs =
; CHECK-DAG:   ld8 r1 =
; CHECK-DAG:   mov b6 =
; CHECK:       br.cond.sptk.many b6
; CHECK:       .endp .framed_indirect_musttail
entry:
  call void @side_effect(i64 %x)
  %r = musttail call i64 %fn(ptr %fn, i64 %x, double %y)
  ret i64 %r
}
