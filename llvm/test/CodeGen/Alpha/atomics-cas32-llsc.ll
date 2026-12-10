; RUN: llc -mtriple=alpha-pc-windows-msvc -target-abi=taso -mcpu=ev67 -O2 -verify-machineinstrs < %s | FileCheck %s
; RUN: llc -enable-new-pm -mtriple=alpha-pc-windows-msvc -target-abi=taso -mcpu=ev67 -O2 -verify-machineinstrs < %s | FileCheck %s
; RUN: llc -mtriple=alpha-unknown-linux-gnu -mcpu=ev67 -O2 -verify-machineinstrs < %s | FileCheck %s
; RUN: llc -enable-new-pm -mtriple=alpha-unknown-linux-gnu -mcpu=ev67 -O2 -verify-machineinstrs < %s | FileCheck %s
; RUN: llc -mtriple=alpha-pc-windows-msvc -target-abi=taso -mcpu=ev67 -O2 -filetype=obj < %s -o /dev/null
; RUN: llc -enable-new-pm -mtriple=alpha-pc-windows-msvc -target-abi=taso -mcpu=ev67 -O2 -filetype=obj < %s -o /dev/null

; 32-bit cmpxchg returning success bool: ldl_l sign-extends to 64-bit, so the
; expected value must be sign-extended (addl) rather than zero-extended (zapnot 15).
define i32 @cas32_bool(ptr %p, i32 %exp, i32 %des) {
; CHECK-LABEL: cas32_bool:
; CHECK-NOT:   zapnot {{.*}},15,
; CHECK:       ldl_l
; CHECK:       cmpeq
; CHECK:       stl_c
; Forward branch on stl_c fail to out-of-line retry stub.
; CHECK:       beq $28,[[FAIL:\.LBB[0-9_]+]]
; CHECK:       ret
; CHECK:       [[FAIL]]:
; CHECK:       br $31,
  %pair = cmpxchg ptr %p, i32 %exp, i32 %des seq_cst seq_cst
  %ok = extractvalue { i32, i1 } %pair, 1
  %r = zext i1 %ok to i32
  ret i32 %r
}

; Direct single LL/SC loop for atomicrmw or/sub/and/xor/nand/min/max/umin/umax
; with forward-branch retry stub.
define i64 @atomic_or64(ptr %p, i64 %v) {
; CHECK-LABEL: atomic_or64:
; CHECK:       ldq_l
; CHECK:       bis
; CHECK:       stq_c
; CHECK:       beq $28,[[FAIL:\.LBB[0-9_]+]]
; CHECK-NOT:   ldq_l
; CHECK:       ret
; CHECK:       [[FAIL]]:
; CHECK:       br $31,
  %r = atomicrmw or ptr %p, i64 %v seq_cst
  ret i64 %r
}

define i32 @atomic_sub32(ptr %p, i32 %v) {
; CHECK-LABEL: atomic_sub32:
; CHECK:       ldl_l
; CHECK:       subl
; CHECK:       stl_c
; CHECK:       beq $28,[[FAIL:\.LBB[0-9_]+]]
; CHECK:       ret
; CHECK:       [[FAIL]]:
; CHECK:       br $31,
  %r = atomicrmw sub ptr %p, i32 %v seq_cst
  ret i32 %r
}

define i64 @atomic_xor64(ptr %p, i64 %v) {
; CHECK-LABEL: atomic_xor64:
; CHECK:       ldq_l
; CHECK:       xor
; CHECK:       stq_c
; CHECK:       beq $28,[[FAIL:\.LBB[0-9_]+]]
; CHECK:       ret
; CHECK:       [[FAIL]]:
; CHECK:       br $31,
  %r = atomicrmw xor ptr %p, i64 %v seq_cst
  ret i64 %r
}

define i64 @atomic_min64(ptr %p, i64 %v) {
; CHECK-LABEL: atomic_min64:
; CHECK:       ldq_l
; CHECK:       cmplt
; CHECK:       cmovne
; CHECK:       stq_c
; CHECK:       beq
; CHECK:       ret
  %r = atomicrmw min ptr %p, i64 %v seq_cst
  ret i64 %r
}

define i32 @atomic_umax32(ptr %p, i32 %v) {
; CHECK-LABEL: atomic_umax32:
; CHECK:       ldl_l
; CHECK:       cmpult
; CHECK:       cmovne
; CHECK:       stl_c
; CHECK:       beq
; CHECK:       ret
  %r = atomicrmw umax ptr %p, i32 %v seq_cst
  ret i32 %r
}
