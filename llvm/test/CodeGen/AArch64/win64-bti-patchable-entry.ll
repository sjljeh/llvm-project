; RUN: llc -mtriple=aarch64-pc-windows-msvc -o - %s | FileCheck %s
; RUN: llc -mtriple=aarch64-pc-windows-msvc -filetype=obj -o %t.arm64.obj %s && llvm-readobj --unwind %t.arm64.obj > /dev/null
; RUN: llc -mtriple=arm64ec-pc-windows-msvc -filetype=obj -o %t.ec.obj %s && llvm-readobj --unwind %t.ec.obj > /dev/null

; Verify that AArch64BranchTargets looks past PATCHABLE_FUNCTION_ENTER when
; marking BTI as FrameSetup with .seh_nop (and skips redundant bti c when
; patchable-function-entry="0" leaves pacibsp as the first entry instruction).

declare void @touch(ptr)

; BTI-only with patchable_function_entry(2, 2): 2 pre-entry NOPs, 0 post-entry
; NOPs; BTI must be inside the SEH prologue with .seh_nop.
define dso_local i32 @pfe_22_bti(i32 %x) #0 {
; CHECK-LABEL: pfe_22_bti:
; CHECK:       .seh_proc pfe_22_bti
; CHECK:       hint #34
; CHECK-NEXT:  .seh_nop
; CHECK:       .seh_endprologue
  %buf = alloca [64 x i8], align 1
  call void @touch(ptr %buf)
  ret i32 %x
}

; PAC+BTI with patchable_function_entry(2, 2): 0 post-entry NOPs, so pacibsp is
; the first instruction at entry and no redundant BTI is emitted.
define dso_local i32 @pfe_22_pac_bti(i32 %x) #1 {
; CHECK-LABEL: pfe_22_pac_bti:
; CHECK:       .seh_proc pfe_22_pac_bti
; CHECK-NOT:   hint #34
; CHECK:       hint #27
; CHECK-NEXT:  .seh_pac_sign_lr
; CHECK:       .seh_endprologue
  %buf = alloca [64 x i8], align 1
  call void @touch(ptr %buf)
  ret i32 %x
}

; PAC+BTI with patchable_function_entry(2, 0): 2 post-entry NOPs precede pacibsp,
; so BTI + .seh_nop must be emitted before the 2 NOPs + 2 .seh_nop.
define dso_local i32 @pfe_20_pac_bti(i32 %x) #2 {
; CHECK-LABEL: pfe_20_pac_bti:
; CHECK:       .seh_proc pfe_20_pac_bti
; CHECK:       hint #34
; CHECK:       .seh_nop
; CHECK-NEXT:  nop
; CHECK-NEXT:  nop
; CHECK-NEXT:  .seh_nop
; CHECK-NEXT:  .seh_nop
; CHECK-NEXT:  hint #27
; CHECK-NEXT:  .seh_pac_sign_lr
; CHECK:       .seh_endprologue
  %buf = alloca [64 x i8], align 1
  call void @touch(ptr %buf)
  ret i32 %x
}

attributes #0 = { nounwind uwtable "branch-target-enforcement" "patchable-function-entry"="0" "patchable-function-prefix"="2" }
attributes #1 = { nounwind uwtable "branch-target-enforcement" "sign-return-address"="non-leaf" "sign-return-address-key"="b_key" "patchable-function-entry"="0" "patchable-function-prefix"="2" }
attributes #2 = { nounwind uwtable "branch-target-enforcement" "sign-return-address"="non-leaf" "sign-return-address-key"="b_key" "patchable-function-entry"="2" }
