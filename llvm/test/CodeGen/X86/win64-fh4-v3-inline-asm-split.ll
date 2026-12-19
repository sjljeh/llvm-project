; RUN: llc -mtriple=x86_64-pc-windows-msvc -enable-tail-merge=false < %s | FileCheck %s --check-prefix=ASM
; RUN: llc -mtriple=x86_64-pc-windows-msvc -enable-tail-merge=false -filetype=obj < %s | llvm-readobj --unwind - | FileCheck %s --check-prefix=OBJ

declare i32 @__CxxFrameHandler4(...)
declare void @may_throw()
declare void @ext_side()
declare i32 @ext0()
declare i32 @ext1()
declare i32 @ext2()
declare i32 @ext3()

; 1. FH4 + V3 with unbounded inline-asm directive (.rept 70000) between an
;    early return epilog and a catchable invoke. MachineIR must split via
;    .seh_splitchained so WinException emits FH4 SeparatedIPToStateMap.
define i32 @fh4_v3_rept_asm(i32 %n) personality ptr @__CxxFrameHandler4 {
entry:
  %c = icmp eq i32 %n, 0
  br i1 %c, label %early, label %pad, !prof !1

early:
  %r0 = tail call i32 @ext0()
  ret i32 %r0

pad:
  call void asm sideeffect ".rept 70000\0A nop\0A .endr", "~{dirflag},~{fpsr},~{flags}"()
  invoke void @may_throw()
      to label %ok unwind label %catch.dispatch

ok:
  ret i32 1

catch.dispatch:
  %cs = catchswitch within none [label %catch] unwind to caller

catch:
  %cp = catchpad within %cs [ptr null, i32 64, ptr null]
  catchret from %cp to label %caught

caught:
  ret i32 2
}

; 2. Label-prefixed unbounded directive (".Lpad: .space 40000") must also split.
define i32 @fh4_v3_labeled_space_asm(i32 %n) personality ptr @__CxxFrameHandler4 {
entry:
  %c = icmp eq i32 %n, 0
  br i1 %c, label %early, label %pad, !prof !1

early:
  %r0 = tail call i32 @ext0()
  ret i32 %r0

pad:
  call void asm sideeffect ".Lpad: .space 40000, 0x90", "~{dirflag},~{fpsr},~{flags}"()
  invoke void @may_throw()
      to label %ok unwind label %catch.dispatch

ok:
  ret i32 1

catch.dispatch:
  %cs = catchswitch within none [label %catch] unwind to caller

catch:
  %cp = catchpad within %cs [ptr null, i32 64, ptr null]
  catchret from %cp to label %caught

caught:
  ret i32 2
}

; 3. Inline asm with only local labels and comments must NOT spuriously split.
define i32 @v3_label_and_comment_only(i32 %n) {
entry:
  %c = icmp eq i32 %n, 0
  br i1 %c, label %early, label %body

early:
  call void @ext_side()
  ret i32 0

body:
  call void asm sideeffect ".Llocal:\0A # .rept 70000\0A nop", "~{dirflag},~{fpsr},~{flags}"()
  ret i32 1
}

; 4. Heavy callee-saved frame (many XMM + GPR saves) with 4 epilogs exceeds the
;    conservative 510-byte V3 payload budget and must split in MachineIR before
;    MC emission, even with < 7 epilogs and < 32 KiB code size.
define i32 @v3_payload_budget_split(i32 %n) {
entry:
  call void asm sideeffect "", "~{rbx},~{rsi},~{rdi},~{r12},~{r13},~{r14},~{r15},~{xmm6},~{xmm7},~{xmm8},~{xmm9},~{xmm10},~{xmm11},~{xmm12},~{xmm13},~{xmm14},~{xmm15}"()
  switch i32 %n, label %e3 [
    i32 0, label %e0
    i32 1, label %e1
    i32 2, label %e2
  ]

e0:
  %r0 = tail call i32 @ext0()
  ret i32 %r0

e1:
  %r1 = tail call i32 @ext1()
  ret i32 %r1

e2:
  %r2 = tail call i32 @ext2()
  ret i32 %r2

e3:
  %r3 = tail call i32 @ext3()
  ret i32 %r3
}

; ASM:       .seh_unwindversion 3
; ASM-LABEL: fh4_v3_rept_asm:
; ASM:       .seh_splitchained
; ASM:       .seh_endproc

; ASM-LABEL: fh4_v3_labeled_space_asm:
; ASM:       .seh_splitchained
; ASM:       .seh_endproc

; ASM-LABEL: v3_label_and_comment_only:
; ASM-NOT:   .seh_splitchained
; ASM:       .seh_endproc

; ASM-LABEL: v3_payload_budget_split:
; ASM:       .seh_splitchained
; ASM:       .seh_endproc

; OBJ-LABEL: StartAddress: fh4_v3_rept_asm (0x{{[0-9A-F]+}})
; OBJ:         Version: 3
; OBJ:         Handler: __CxxFrameHandler4
; OBJ:         isSeparated (0x2)
; OBJ:         SeparatedIPToStateMap [
; OBJ:       StartAddress: fh4_v3_rept_asm +0x{{[0-9A-F]+}}
; OBJ:         Version: 3
; OBJ:         ChainInfo (0x4)

; OBJ-LABEL: StartAddress: fh4_v3_labeled_space_asm (0x{{[0-9A-F]+}})
; OBJ:         Version: 3
; OBJ:         Handler: __CxxFrameHandler4
; OBJ:         isSeparated (0x2)
; OBJ:         SeparatedIPToStateMap [
; OBJ:       StartAddress: fh4_v3_labeled_space_asm +0x{{[0-9A-F]+}}
; OBJ:         Version: 3
; OBJ:         ChainInfo (0x4)

!llvm.module.flags = !{!0}
!0 = !{i32 1, !"winx64-eh-unwind", i32 3}
!1 = !{!"branch_weights", i32 100, i32 1}
