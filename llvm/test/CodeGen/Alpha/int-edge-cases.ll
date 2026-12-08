; RUN: llc -mtriple=alpha-pc-windows-msvc -target-abi=taso -O2 < %s | FileCheck %s --check-prefix=WIN
; RUN: llc -mtriple=alpha-pc-windows-msvc -target-abi=taso -O2 -filetype=obj < %s -o /dev/null
; RUN: llc -mtriple=alpha-unknown-linux-gnu -O2 < %s | FileCheck %s --check-prefix=ELF
; RUN: llc -mtriple=alpha-unknown-linux-gnu -O2 -filetype=obj < %s -o /dev/null

declare i64 @llvm.alpha.umulh(i64, i64)

; C03: (uint8_t)a >= (uint8_t)b must not match cmpbge (which sets bits 1..7).
define i64 @u8_uge(i8 %a, i8 %b) {
; WIN-LABEL: u8_uge:
; WIN-NOT:   cmpbge
; WIN:       cmpule
; WIN:       ret
; ELF-LABEL: u8_uge:
; ELF-NOT:   cmpbge
; ELF:       cmpule
; ELF:       ret
  %c = icmp uge i8 %a, %b
  %r = zext i1 %c to i64
  ret i64 %r
}

; C05: i32 return values must be canonically sign-extended on both Windows & ELF.
define i32 @add_i32(i32 %a, i32 %b) {
; WIN-LABEL: add_i32:
; WIN:       addl
; WIN:       ret
; ELF-LABEL: add_i32:
; ELF:       addl
; ELF:       ret
  %r = add i32 %a, %b
  ret i32 %r
}

; C05: mixed {i64, double} return must use $0 and $f0 via RetCC_Alpha.
define { i64, double } @ret_mixed(i64 %a, double %b) {
; WIN-LABEL: ret_mixed:
; WIN-DAG:   bis $16,$16,$0
; WIN-DAG:   cpys $f17,$f17,$f0
; WIN:       ret
; ELF-LABEL: ret_mixed:
; ELF-DAG:   bis $16,$16,$0
; ELF-DAG:   cpys $f17,$f17,$f0
; ELF:       ret
  %r0 = insertvalue { i64, double } poison, i64 %a, 0
  %r1 = insertvalue { i64, double } %r0, double %b, 1
  ret { i64, double } %r1
}

; C09: 0x7FFFFFFF (INT32_MAX) and 0x7FFF8000 must not overflow int16_t LDAH.
define i64 @const_int32_max() {
; WIN-LABEL: const_int32_max:
; WIN:       ldah ${{[0-9]+}},-32768($31)
; WIN:       zapnot {{.*}},15,$0
; WIN:       ret
; ELF-LABEL: const_int32_max:
; ELF:       ldah ${{[0-9]+}},-32768($31)
; ELF:       zapnot {{.*}},15,$0
; ELF:       ret
  ret i64 2147483647
}

define i64 @const_7fff8000() {
; WIN-LABEL: const_7fff8000:
; WIN:       ldah ${{[0-9]+}},-32768($31)
; WIN:       zapnot {{.*}},15,$0
; WIN:       ret
  ret i64 2147450880
}

; C08: dynamic lshr i128 must compile cleanly via generic expansion.
define i128 @lshr_i128(i128 %x, i128 %amt) {
; WIN-LABEL: lshr_i128:
; WIN:       ret
  %r = lshr i128 %x, %amt
  ret i128 %r
}

; H12: llvm.alpha.umulh intrinsic.
define i64 @test_umulh(i64 %a, i64 %b) {
; WIN-LABEL: test_umulh:
; WIN:       umulh $16,$17,$0
; WIN:       ret
; ELF-LABEL: test_umulh:
; ELF:       umulh $16,$17,$0
; ELF:       ret
  %r = call i64 @llvm.alpha.umulh(i64 %a, i64 %b)
  ret i64 %r
}
