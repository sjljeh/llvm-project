; RUN: llc -mtriple=thumbv7-pc-windows-msvc -O2 -enable-machine-outliner=always < %s | FileCheck %s

declare void @ext_call(i32)

; Verify ARMBaseInstrInfo::isFunctionSafeToOutlineFrom refuses Windows unwind
; info functions (matching AArch64InstrInfo) so MachineOutliner never emits
; OUTLINED_FUNCTIONs without .seh_proc/.pdata unwind metadata.

define i32 @outline_bait1(ptr %p, i32 %a, i32 %b) #0 {
entry:
  %v0 = load i32, ptr %p, align 4
  %q1 = getelementptr inbounds i32, ptr %p, i32 1
  %v1 = load i32, ptr %q1, align 4
  %q2 = getelementptr inbounds i32, ptr %p, i32 2
  %v2 = load i32, ptr %q2, align 4
  %s0 = add i32 %v0, %v1
  %s1 = add i32 %s0, %v2
  %s2 = mul i32 %s1, 3
  %s3 = add i32 %s2, 7
  %s4 = add i32 %s3, %a
  %s5 = xor i32 %s4, %b
  call void @ext_call(i32 %s5)
  ret i32 %s5
}

define i32 @outline_bait2(ptr %p, i32 %a, i32 %b) #0 {
entry:
  %v0 = load i32, ptr %p, align 4
  %q1 = getelementptr inbounds i32, ptr %p, i32 1
  %v1 = load i32, ptr %q1, align 4
  %q2 = getelementptr inbounds i32, ptr %p, i32 2
  %v2 = load i32, ptr %q2, align 4
  %s0 = add i32 %v0, %v1
  %s1 = add i32 %s0, %v2
  %s2 = mul i32 %s1, 3
  %s3 = add i32 %s2, 7
  %s4 = add i32 %s3, %a
  %s5 = xor i32 %s4, %b
  call void @ext_call(i32 %s5)
  ret i32 %s5
}

define i32 @outline_bait3(ptr %p, i32 %a, i32 %b) #0 {
entry:
  %v0 = load i32, ptr %p, align 4
  %q1 = getelementptr inbounds i32, ptr %p, i32 1
  %v1 = load i32, ptr %q1, align 4
  %q2 = getelementptr inbounds i32, ptr %p, i32 2
  %v2 = load i32, ptr %q2, align 4
  %s0 = add i32 %v0, %v1
  %s1 = add i32 %s0, %v2
  %s2 = mul i32 %s1, 3
  %s3 = add i32 %s2, 7
  %s4 = add i32 %s3, %a
  %s5 = xor i32 %s4, %b
  call void @ext_call(i32 %s5)
  ret i32 %s5
}

; CHECK-LABEL: outline_bait1:
; CHECK-NOT: OUTLINED_FUNCTION

attributes #0 = { optsize minsize uwtable }
