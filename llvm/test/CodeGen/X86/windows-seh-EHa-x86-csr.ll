; RUN: llc -mtriple=i686-pc-windows-msvc -verify-machineinstrs < %s | FileCheck --check-prefix=X86 %s
; RUN: llc -mtriple=x86_64-pc-windows-msvc -verify-machineinstrs < %s | FileCheck --check-prefix=X64 %s

; Under 32-bit x86 /EHa (eh-asynch + __CxxFrameHandler3), hardware faults in a
; try block with no surviving non-intrinsic invoke jump to the catchpad and
; resume in the parent function via _JumpToContinuation, which clobbers EBX,
; ESI, and EDI. The parent function must save and restore all three CSRs.
; On x86-64, RtlUnwindEx restores CSRs, so unneeded CSRs must not be saved.

declare i32 @__CxxFrameHandler3(...)
declare void @llvm.seh.try.begin()
declare void @llvm.seh.try.end()

; X86-LABEL: _eha_store_catch:
; X86:       pushl %ebp
; X86-NEXT:  movl %esp, %ebp
; X86-DAG:   pushl %ebx
; X86-DAG:   pushl %edi
; X86-DAG:   pushl %esi
; X86:       subl ${{[0-9]+}}, %esp
; X86:       movl $42, 0
; X86-DAG:   popl %esi
; X86-DAG:   popl %edi
; X86-DAG:   popl %ebx
; X86:       popl %ebp
; X86-NEXT:  retl

; X64-LABEL: eha_store_catch:
; X64:       pushq %rbp
; X64-NEXT:  .seh_pushreg %rbp
; X64-NOT:   pushq %rbx
; X64-NOT:   pushq %rsi
; X64-NOT:   pushq %rdi
; X64:       .seh_endprologue
define i32 @eha_store_catch() personality ptr @__CxxFrameHandler3 {
entry:
  invoke void @llvm.seh.try.begin()
          to label %try.body unwind label %catch.dispatch

try.body:
  store volatile i32 42, ptr null, align 4
  invoke void @llvm.seh.try.end()
          to label %try.cont unwind label %catch.dispatch

try.cont:
  ret i32 0

catch.dispatch:
  %cs = catchswitch within none [label %catch.body] unwind to caller

catch.body:
  %cp = catchpad within %cs [ptr null, i32 64, ptr null]
  catchret from %cp to label %catch.ret

catch.ret:
  ret i32 42
}

; X86-LABEL: _eha_div_catch:
; X86:       pushl %ebp
; X86-NEXT:  movl %esp, %ebp
; X86-DAG:   pushl %ebx
; X86-DAG:   pushl %edi
; X86-DAG:   pushl %esi
; X86:       subl ${{[0-9]+}}, %esp
; X86:       idivl
; X86-DAG:   popl %esi
; X86-DAG:   popl %edi
; X86-DAG:   popl %ebx
; X86:       popl %ebp
; X86-NEXT:  retl

; X64-LABEL: eha_div_catch:
; X64:       pushq %rbp
; X64-NEXT:  .seh_pushreg %rbp
; X64-NOT:   pushq %rbx
; X64-NOT:   pushq %rsi
; X64-NOT:   pushq %rdi
; X64:       .seh_endprologue
define i32 @eha_div_catch(i32 %a, i32 %b) personality ptr @__CxxFrameHandler3 {
entry:
  invoke void @llvm.seh.try.begin()
          to label %try.body unwind label %catch.dispatch

try.body:
  %q = sdiv i32 %a, %b
  invoke void @llvm.seh.try.end()
          to label %try.cont unwind label %catch.dispatch

try.cont:
  ret i32 %q

catch.dispatch:
  %cs = catchswitch within none [label %catch.body] unwind to caller

catch.body:
  %cp = catchpad within %cs [ptr null, i32 64, ptr null]
  catchret from %cp to label %catch.ret

catch.ret:
  ret i32 -1
}

!llvm.module.flags = !{!0}
!0 = !{i32 2, !"eh-asynch", i32 1}
