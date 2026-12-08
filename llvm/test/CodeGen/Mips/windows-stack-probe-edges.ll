; RUN: llc -mtriple=mipsel-pc-windows-msvc12.0 -O2 < %s | FileCheck %s

declare void @use(ptr)
declare void @many(i32, i32, i32, i32, i32, ptr)
declare void @take_big(ptr byval([32768 x i8]))
declare i32 @__CxxFrameHandler(...)

; Two-step frame where WinSaveArea >= stack-probe-size:
; Step 1 must probe before allocating WinSaveArea, and Step 2 must start
; strictly below the intermediate $sp (negative offset from $sp) so saved CSRs
; are never overwritten with $zero.
; CHECK-LABEL: small_probe_split:
; CHECK:         addiu $24, $sp, -16
; CHECK:         sw $zero, 0($24)
; CHECK:         addiu $sp, $sp, -{{[0-9]+}}
; CHECK:         sw $ra,
; CHECK:         addiu $24, $sp, -{{[0-9]+}}
; CHECK:         lui $1, 0
; CHECK-NEXT:    ori $1, $1,
; CHECK-NEXT:    subu $sp, $sp, $1
; CHECK-NEXT:    .seh_endprologue
define i32 @small_probe_split(i32 %a, i32 %b) "probe-stack"="inline-asm" "stack-probe-size"="16" {
  %buf = alloca [40000 x i8], align 1
  call void @use(ptr %buf)
  %p = getelementptr i8, ptr %buf, i32 %a
  %v = load i8, ptr %p
  %ext = sext i8 %v to i32
  %sum = add i32 %ext, %b
  ret i32 %sum
}

; Stack probe threshold must account for realignment padding (MaxAlign - 8):
; StackSize == 4096 with align 64 can drop $sp by 4152 bytes, requiring a probe.
; CHECK-LABEL: realign_probe_threshold:
; CHECK:         addiu $24, $sp, -4096
; CHECK-NEXT:    sw $zero, 0($24)
; CHECK:         and $sp, $sp,
define void @realign_probe_threshold() "probe-stack"="inline-asm" {
  %buf = alloca [3968 x i8], align 64
  call void @use(ptr %buf)
  ret void
}

; Dynamic alloca used as a call argument must be bracketed with
; CALLSEQ_START/CALLSEQ_END so it completes before the call frame adjustment,
; and must saturate to 0 on 32-bit unsigned underflow.
; CHECK-LABEL: alloca_in_call:
; CHECK:         sltu ${{[0-9]+}}, $sp,
; CHECK:         addiu ${{[0-9]+}}, ${{[0-9]+}}, -1
; CHECK:         and ${{[0-9]+}},
; CHECK:         move $sp,
; CHECK:         addiu $sp, $sp, -24
; CHECK:         jal many
define void @alloca_in_call(i32 %n) "probe-stack"="inline-asm" {
  %p = alloca i8, i32 %n
  call void @many(i32 1, i32 2, i32 3, i32 4, i32 5, ptr %p)
  ret void
}

; Two-step EH frame with zero local variables and a >= 32KB outgoing call frame:
; the funclet's static link must not overlap its outgoing arguments.
; CHECK-LABEL: two_step_byval_eh:
; CHECK:         .seh_endprologue
; CHECK-LABEL: "?dtor${{[0-9]+}}@?0?two_step_byval_eh@4HA":
; CHECK:         subu $sp, $sp, $1
; CHECK:         .seh_endprologue
define void @two_step_byval_eh(ptr %src) personality ptr @__CxxFrameHandler {
entry:
  invoke void @use(ptr %src)
          to label %done unwind label %ehcleanup

ehcleanup:
  %cp = cleanuppad within none []
  call void @take_big(ptr byval([32768 x i8]) %src) [ "funclet"(token %cp) ]
  cleanupret from %cp unwind to caller

done:
  ret void
}
