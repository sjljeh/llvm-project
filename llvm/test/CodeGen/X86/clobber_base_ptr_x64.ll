; RUN: llc -mtriple=x86_64-pc-windows-gnu -verify-machineinstrs < %s | FileCheck %s
; RUN: llc -mtriple=x86_64-pc-windows-gnu -regalloc=fast -regalloc-fast-tied -verify-machineinstrs < %s | FileCheck %s
; RUN: llc -mtriple=x86_64-unknown-linux-gnu -verify-machineinstrs < %s | FileCheck %s --check-prefix=LINUX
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
