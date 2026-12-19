; RUN: llc -mtriple=i686-pc-windows-msvc < %s | FileCheck %s
; RUN: llc -mtriple=i686-pc-windows-msvc -filetype=obj < %s -o %t.obj

; Verify 32-bit x86 _except_handler4 / _except_handler4_noexcept:
; 1. EHGuard is XORed with (&RegNode + 24) == (EstablisherFrame + 0x10), and
;    EHCookieOffset is relative to (&RegNode + 24), working with arbitrary CSRs,
;    without a frame pointer, and under dynamic stack realignment.
; 2. When no EH funclets exist but an LSDA is emitted (e.g., noexcept SEH),
;    $parent_frame_offset is emitted only once.
; 3. When a stack protector slot exists on a non-realigned frame, GSCookieOffset
;    and GSCookieXOROffset account for FramePointer != FrameReg.

declare i32 @_except_handler4(...)
declare i32 @_except_handler4_noexcept(...)
declare ptr @llvm.stackguard()
declare void @llvm.stackprotector(ptr, ptr)
declare void @ext(i32)
declare void @use_ptr(ptr)

define internal i32 @filt() {
  ret i32 1
}

define i32 @eh4_noexcept_no_eh_pad(i32 %x) "msvc-cxx-eh-noexcept" personality ptr @_except_handler4_noexcept {
; CHECK-LABEL: _eh4_noexcept_no_eh_pad:
; CHECK-NOT:   Leh4_noexcept_no_eh_pad$parent_frame_offset
; CHECK:       leal 28(%esp), %eax
; CHECK-NEXT:  xorl %ecx, %eax
; CHECK-NEXT:  movl %eax, (%esp)
; CHECK:       .section .xdata,"dr"
; CHECK-NEXT:  Leh4_noexcept_no_eh_pad$parent_frame_offset = 4
; CHECK-NOT:   Leh4_noexcept_no_eh_pad$parent_frame_offset
; CHECK:       L__ehtable$eh4_noexcept_no_eh_pad:
; CHECK-NEXT:  .long -2 # GSCookieOffset
; CHECK-NEXT:  .long 0 # GSCookieXOROffset
; CHECK-NEXT:  .long -28 # EHCookieOffset
; CHECK-NEXT:  .long 0 # EHCookieXOROffset
  call void @ext(i32 %x)
  ret i32 %x
}

define void @eh4_realign() personality ptr @_except_handler4 {
; CHECK-LABEL: _eh4_realign:
; CHECK:       andl $-32, %esp
; CHECK:       leal 140(%esi), %eax
; CHECK-NEXT:  xorl %ecx, %eax
; CHECK-NEXT:  movl %eax, 28(%esi)
; CHECK:       L__ehtable$eh4_realign:
; CHECK-NEXT:  .long -2 # GSCookieOffset
; CHECK-NEXT:  .long 0 # GSCookieXOROffset
; CHECK-NEXT:  .long -112 # EHCookieOffset
; CHECK-NEXT:  .long 0 # EHCookieXOROffset
entry:
  %aligned = alloca [64 x i8], align 32
  call void @use_ptr(ptr %aligned)
  invoke void @ext(i32 1)
      to label %cont unwind label %lpad
cont:
  ret void
lpad:
  %cs = catchswitch within none [label %catch] unwind to caller
catch:
  %cp = catchpad within %cs [ptr @filt]
  catchret from %cp to label %cont
}

define void @eh4_explicit_gs() personality ptr @_except_handler4 {
; CHECK-LABEL: _eh4_explicit_gs:
; CHECK:       leal -16(%ebp), %eax
; CHECK-NEXT:  xorl %ecx, %eax
; CHECK-NEXT:  movl %eax, -44(%ebp)
; CHECK:       movl ___security_cookie, %eax
; CHECK-NEXT:  xorl %ebp, %eax
; CHECK-NEXT:  movl %eax, -16(%ebp)
; CHECK:       L__ehtable$eh4_explicit_gs:
; CHECK-NEXT:  .long 0 # GSCookieOffset
; CHECK-NEXT:  .long 16 # GSCookieXOROffset
; CHECK-NEXT:  .long -28 # EHCookieOffset
; CHECK-NEXT:  .long 0 # EHCookieXOROffset
entry:
  %slot = alloca ptr
  %g = call ptr @llvm.stackguard()
  call void @llvm.stackprotector(ptr %g, ptr %slot)
  invoke void @ext(i32 2)
      to label %cont unwind label %lpad
cont:
  ret void
lpad:
  %cs = catchswitch within none [label %catch] unwind to caller
catch:
  %cp = catchpad within %cs [ptr @filt]
  catchret from %cp to label %cont
}
