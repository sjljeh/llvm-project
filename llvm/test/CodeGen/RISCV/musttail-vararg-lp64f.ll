; RUN: llc -mtriple=riscv64-unknown-linux-gnu -mattr=+d -target-abi=lp64f -verify-machineinstrs < %s | FileCheck %s --check-prefixes=CHECK,RV64
; RUN: llc -mtriple=riscv32-unknown-linux-gnu -mattr=+d -target-abi=ilp32f -verify-machineinstrs < %s | FileCheck %s --check-prefixes=CHECK,RV32
; RUN: llc -mtriple=riscv64-unknown-linux-gnu -mattr=+q -target-abi=lp64d -verify-machineinstrs < %s | FileCheck %s --check-prefixes=CHECK,RV64

; Ensure variadic musttail forwarding selects FPR register class from the target
; ABI (lp64f/ilp32f/lp64d) rather than ISA extensions (+d/+q), and verify ELF
; addressofreturnaddress lowers to fp - XLEN/8.

declare void @callee(i32, ...)
declare ptr @llvm.addressofreturnaddress()

define void @vararg_musttail_thunk(i32 %a, ...) {
; CHECK-LABEL: vararg_musttail_thunk:
; CHECK:       tail callee
entry:
  musttail call void (i32, ...) @callee(i32 %a, ...)
  ret void
}

define ptr @elf_addr_of_retaddr() {
; CHECK-LABEL: elf_addr_of_retaddr:
; RV64:        addi a0, s0, -8
; RV32:        addi a0, s0, -4
entry:
  %r = call ptr @llvm.addressofreturnaddress()
  ret ptr %r
}
