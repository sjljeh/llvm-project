; RUN: llc -mtriple=x86_64-pc-windows-gnu -verify-machineinstrs < %s | FileCheck %s --check-prefixes=CHECK,GREEDY
; RUN: llc -mtriple=x86_64-pc-windows-gnu -regalloc=fast -regalloc-fast-tied -verify-machineinstrs < %s | FileCheck %s
; RUN: llc -mtriple=x86_64-unknown-linux-gnu -verify-machineinstrs < %s | FileCheck %s --check-prefixes=LINUX,LINUX-GREEDY
; RUN: llc -mtriple=x86_64-unknown-linux-gnu -regalloc=fast -regalloc-fast-tied -verify-machineinstrs < %s | FileCheck %s --check-prefix=LINUX

declare ptr @llvm.localaddress()
declare ptr @llvm.frameaddress(i32)
declare void @use(ptr)

; When inline asm clobbers the 64-bit base pointer %rbx before
; llvm.localaddress(), %rbx must be restored before llvm.localaddress() reads it.
define void @clobber_rbx_before_localaddress(i64 %size) {
; CHECK-LABEL: clobber_rbx_before_localaddress:
; CHECK:       movq %rsp, %rbx
; CHECK:       pushq %rbx
; CHECK:       #APP
; CHECK:       #NO_APP
; CHECK:       popq %rbx
; CHECK:       %rbx
; CHECK:       callq use
;
; LINUX-LABEL: clobber_rbx_before_localaddress:
; LINUX:       movq %rsp, %rbx
; LINUX:       pushq %rbx
; LINUX:       #APP
; LINUX:       #NO_APP
; LINUX:       popq %rbx
; LINUX:       %rbx
; LINUX:       callq use
entry:
  %local = alloca i32, align 32
  %vla = alloca i8, i64 %size, align 32
  store volatile i32 0, ptr %local, align 32
  store volatile i8 0, ptr %vla, align 32
  call void asm sideeffect "", "~{rbx}"()
  %addr = call ptr @llvm.localaddress()
  call void @use(ptr %addr)
  ret void
}

; A trailing llvm.frameaddress() must not drag a preceding %rbx spill backward
; across unrelated calls or spuriously spill %rbp.
define void @clobber_rbx_before_frameaddress(i64 %size) {
; CHECK-LABEL: clobber_rbx_before_frameaddress:
; CHECK:       movq %rsp, %rbx
; CHECK:       callq use
; CHECK-NOT:   pushq %rbp
; CHECK:       pushq %rbx
; CHECK:       #APP
; CHECK:       #NO_APP
; CHECK:       popq %rbx
; CHECK-NOT:   popq %rbp
; CHECK:       callq use
;
; LINUX-LABEL: clobber_rbx_before_frameaddress:
; LINUX:       callq use
; LINUX:       #APP
; LINUX:       #NO_APP
; LINUX:       callq use
entry:
  %local = alloca i32, align 32
  %vla = alloca i8, i64 %size, align 32
  store volatile i32 0, ptr %local, align 32
  store volatile i8 0, ptr %vla, align 32
  call void @use(ptr %local)
  call void asm sideeffect "", "~{rbx}"()
  %fp = call ptr @llvm.frameaddress(i32 0)
  call void @use(ptr %fp)
  ret void
}

declare void @side_effect()

; A live inline-asm output in the base pointer (%rbx) must remain live across
; a callee-saved function call before %rbx is restored.
define i64 @bp_output_across_call(i64 %n) {
; GREEDY-LABEL: bp_output_across_call:
; GREEDY:       pushq %rbx
; GREEDY:       #APP
; GREEDY-NEXT:  movq $42, %rbx
; GREEDY-NEXT:  #NO_APP
; GREEDY-NOT:   popq %rbx
; GREEDY:       callq side_effect
; GREEDY-NOT:   popq %rbx
; GREEDY:       %rbx
; GREEDY:       popq %rbx
;
; LINUX-GREEDY-LABEL: bp_output_across_call:
; LINUX-GREEDY:       pushq %rbx
; LINUX-GREEDY:       #APP
; LINUX-GREEDY-NEXT:  movq $42, %rbx
; LINUX-GREEDY-NEXT:  #NO_APP
; LINUX-GREEDY-NOT:   popq %rbx
; LINUX-GREEDY:       callq side_effect
; LINUX-GREEDY-NOT:   popq %rbx
; LINUX-GREEDY:       %rbx
; LINUX-GREEDY:       popq %rbx
entry:
  %a = alloca i8, i64 %n, align 32
  call void @use(ptr %a)
  %v = call i64 asm sideeffect "movq $$42, $0", "={rbx}"()
  call void @side_effect()
  %sum = add i64 %v, %n
  ret i64 %sum
}

; A live inline-asm output in %rbx with multiple uses must not be overwritten
; by restoring %rbx after the first use.
define i64 @bp_output_multiple_uses(i64 %n, ptr %p1, ptr %p2) {
; GREEDY-LABEL: bp_output_multiple_uses:
; GREEDY:       pushq %rbx
; GREEDY:       #APP
; GREEDY-NEXT:  movq $42, %rbx
; GREEDY-NEXT:  #NO_APP
; GREEDY-NOT:   popq %rbx
; GREEDY:       movq %rbx, (%
; GREEDY-NOT:   popq %rbx
; GREEDY:       movq %rbx, (%
; GREEDY:       popq %rbx
;
; LINUX-GREEDY-LABEL: bp_output_multiple_uses:
; LINUX-GREEDY:       pushq %rbx
; LINUX-GREEDY:       #APP
; LINUX-GREEDY-NEXT:  movq $42, %rbx
; LINUX-GREEDY-NEXT:  #NO_APP
; LINUX-GREEDY-NOT:   popq %rbx
; LINUX-GREEDY:       movq %rbx, (%
; LINUX-GREEDY-NOT:   popq %rbx
; LINUX-GREEDY:       movq %rbx, (%
; LINUX-GREEDY:       popq %rbx
entry:
  %a = alloca i8, i64 %n, align 32
  call void @use(ptr %a)
  %v = call i64 asm sideeffect "movq $$42, $0", "={rbx}"()
  store volatile i64 %v, ptr %p1
  store volatile i64 %v, ptr %p2
  ret i64 %v
}

declare i64 @bar64(i64)

; Inline asm defining %rbx followed by a call and llvm.localaddress() must
; restore %rbx before the call so llvm.localaddress() reads the real base
; pointer (not the inline-asm value).
define i64 @localaddr_after_asm_and_call(i64 %n) {
; CHECK-LABEL: localaddr_after_asm_and_call:
; CHECK:       pushq %rbx
; CHECK:       #APP
; CHECK-NEXT:  movq $99, %rbx
; CHECK-NEXT:  #NO_APP
; CHECK:       movq %rbx, %rcx
; CHECK:       popq %rbx
; CHECK:       callq bar64
; CHECK:       movq %rbx, %
;
; LINUX-LABEL: localaddr_after_asm_and_call:
; LINUX:       pushq %rbx
; LINUX:       #APP
; LINUX-NEXT:  movq $99, %rbx
; LINUX-NEXT:  #NO_APP
; LINUX:       movq %rbx, %rdi
; LINUX:       popq %rbx
; LINUX:       callq bar64
; LINUX:       movq %rbx, %
entry:
  %a = alloca [8 x i32], align 32
  %vla = alloca i8, i64 %n
  call void @use(ptr %a)
  call void @use(ptr %vla)
  %x = call i64 asm "movq $$99, %rbx", "={rbx}"()
  %r = call i64 @bar64(i64 %x)
  %la = call ptr @llvm.localaddress()
  %lai = ptrtoint ptr %la to i64
  %s = add i64 %r, %lai
  ret i64 %s
}

; Same as above with a FrameIndex stack load between the call and
; llvm.localaddress() must not trigger a spurious interference error.
define i64 @fi_between_asm_and_localaddr(i64 %n) {
; CHECK-LABEL: fi_between_asm_and_localaddr:
; CHECK:       pushq %rbx
; CHECK:       #APP
; CHECK-NEXT:  movq $99, %rbx
; CHECK-NEXT:  #NO_APP
; CHECK:       movq %rbx, %rcx
; CHECK:       popq %rbx
; CHECK:       callq bar64
; CHECK:       movq %rbx, %
;
; LINUX-LABEL: fi_between_asm_and_localaddr:
; LINUX:       pushq %rbx
; LINUX:       #APP
; LINUX-NEXT:  movq $99, %rbx
; LINUX-NEXT:  #NO_APP
; LINUX:       movq %rbx, %rdi
; LINUX:       popq %rbx
; LINUX:       callq bar64
; LINUX:       movq %rbx, %
entry:
  %a = alloca [8 x i32], align 32
  %vla = alloca i8, i64 %n
  call void @use(ptr %a)
  call void @use(ptr %vla)
  %x = call i64 asm "movq $$99, %rbx", "={rbx}"()
  %r = call i64 @bar64(i64 %x)
  %v = load volatile i32, ptr %a
  %v64 = sext i32 %v to i64
  %la = call ptr @llvm.localaddress()
  %lai = ptrtoint ptr %la to i64
  %s1 = add i64 %r, %v64
  %s2 = add i64 %s1, %lai
  ret i64 %s2
}

; Inline asm defining %rbx directly followed by llvm.localaddress() in the same
; block must not CSE/coalesce the two reads together.
define i64 @asm_and_localaddr_same_bb(i64 %n) {
; GREEDY-LABEL: asm_and_localaddr_same_bb:
; GREEDY:       pushq %rbx
; GREEDY:       #APP
; GREEDY-NEXT:  movq $99, %rbx
; GREEDY-NEXT:  #NO_APP
; GREEDY-NEXT:  movq 8(%rsp), %rax
; GREEDY-NEXT:  addq %rbx, %rax
; GREEDY:       popq %rbx
;
; LINUX-GREEDY-LABEL: asm_and_localaddr_same_bb:
; LINUX-GREEDY:       pushq %rbx
; LINUX-GREEDY:       #APP
; LINUX-GREEDY-NEXT:  movq $99, %rbx
; LINUX-GREEDY-NEXT:  #NO_APP
; LINUX-GREEDY-NEXT:  movq 8(%rsp), %rax
; LINUX-GREEDY-NEXT:  addq %rbx, %rax
; LINUX-GREEDY:       popq %rbx
entry:
  %a = alloca [8 x i32], align 32
  %vla = alloca i8, i64 %n
  call void @use(ptr %a)
  call void @use(ptr %vla)
  %x = call i64 asm "movq $$99, %rbx", "={rbx}"()
  %la = call ptr @llvm.localaddress()
  %lai = ptrtoint ptr %la to i64
  %s = add i64 %x, %lai
  ret i64 %s
}

; Inline asm defining %rbp followed by a call and llvm.frameaddress(0) must
; restore %rbp before the call on both Windows and Linux.
define i64 @frameaddr_after_asm_and_call(i64 %n) "frame-pointer"="all" {
; CHECK-LABEL: frameaddr_after_asm_and_call:
; CHECK:       pushq %rbp
; CHECK:       #APP
; CHECK-NEXT:  movq $99, %rbp
; CHECK-NEXT:  #NO_APP
; CHECK:       movq %rbp, %rcx
; CHECK:       popq %rbp
; CHECK:       callq bar64
;
; LINUX-LABEL: frameaddr_after_asm_and_call:
; LINUX:       pushq %rbp
; LINUX:       #APP
; LINUX-NEXT:  movq $99, %rbp
; LINUX-NEXT:  #NO_APP
; LINUX:       movq %rbp, %rdi
; LINUX:       popq %rbp
; LINUX:       callq bar64
; LINUX:       movq %rbp, %
entry:
  %x = call i64 asm "movq $$99, %rbp", "={rbp}"()
  %r = call i64 @bar64(i64 %x)
  %fp = call ptr @llvm.frameaddress(i32 0)
  %fpi = ptrtoint ptr %fp to i64
  %s = add i64 %r, %fpi
  ret i64 %s
}
