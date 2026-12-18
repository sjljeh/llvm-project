; RUN: llc -mtriple=x86_64-pc-windows-msvc -o - %s | FileCheck %s --check-prefix=V1
; RUN: llc -mtriple=x86_64-pc-windows-msvc -x86-wineh-unwindv2-force-mode=2 -o - %s | FileCheck %s --check-prefix=V1
; RUN: llc -mtriple=x86_64-pc-windows-msvc -mattr=+egpr -o - %s | FileCheck %s --check-prefix=V3
; RUN: llc -mtriple=x86_64-pc-windows-msvc -mattr=+egpr -filetype=obj -o - %s | llvm-readobj --unwind - | FileCheck %s --check-prefix=V3OBJ

; Verify that when EAX/RAX is live-in (e.g. x86_regcallcc) and the prologue
; calls __chkstk, PUSH64r RAX gets its own 8-byte SEH_StackAlloc immediately at
; the push, and SUB64rr RSP, RAX gets the remaining (NumBytes - 8)
; SEH_StackAlloc right at the sub (after call __chkstk, before restoring RAX).

declare void @touch(ptr)

define dso_local x86_regcallcc i64 @regcall_2m(i64 %a0, i64 %a1, i64 %a2, i64 %a3, i64 %a4, i64 %a5) {
; V1-LABEL: regcall_2m:
; V1:       pushq %rax
; V1-NEXT:  .seh_stackalloc 8
; V1-NEXT:  movl $2097184, %eax
; V1-NEXT:  callq __chkstk
; V1-NEXT:  subq %rax, %rsp
; V1-NEXT:  .seh_stackalloc 2097184
; V1-NEXT:  movq 2097184(%rsp), %rax
; V1-NEXT:  .seh_endprologue
;
; V3-LABEL: regcall_2m:
; V3:       .seh_stackalloc 8
; V3-NEXT:  pushq %rax
; V3-NEXT:  movl $2097184, %eax
; V3-NEXT:  callq __chkstk
; V3-NEXT:  .seh_stackalloc 2097184
; V3-NEXT:  subq %rax, %rsp
; V3-NEXT:  movq 2097184(%rsp), %rax
; V3-NEXT:  .seh_endprologue
;
; V3OBJ:      Version: 3
; V3OBJ:      Prolog [
; V3OBJ:        ALLOC_HUGE Size=0x200020
; V3OBJ-NEXT:   ALLOC_SMALL Size=0x8
; V3OBJ:      Epilog [0]
; V3OBJ:        ALLOC_HUGE Size=0x200028
entry:
  %buf = alloca [2097152 x i8], align 16
  call void @touch(ptr %buf)
  %s0 = add i64 %a0, %a1
  %s1 = add i64 %s0, %a2
  %s2 = add i64 %s1, %a3
  %s3 = add i64 %s2, %a4
  %s4 = add i64 %s3, %a5
  ret i64 %s4
}
