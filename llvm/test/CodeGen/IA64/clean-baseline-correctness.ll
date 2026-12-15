; RUN: llc -mtriple=ia64-pc-windows-msvc -O2 -verify-machineinstrs < %s \
; RUN:   | FileCheck %s --check-prefixes=WIN,COMMON
; RUN: llc -mtriple=ia64-pc-windows-msvc -mattr=+constant-gp -O2 -verify-machineinstrs < %s \
; RUN:   | FileCheck %s --check-prefix=WINCGP
; RUN: llc -mtriple=ia64-unknown-linux-gnu -O2 -verify-machineinstrs < %s \
; RUN:   | FileCheck %s --check-prefixes=ELF,COMMON
; RUN: llc -mtriple=ia64-pc-windows-msvc -O0 -verify-machineinstrs < %s \
; RUN:   | FileCheck %s --check-prefix=WINO0
; RUN: llc -mtriple=ia64-pc-windows-msvc -mcpu=poulson -O2 -verify-machineinstrs < %s \
; RUN:   | FileCheck %s --check-prefix=POULSON
; RUN: llc -mtriple=ia64-pc-windows-msvc -O2 -enable-new-pm -verify-machineinstrs < %s \
; RUN:   | FileCheck %s --check-prefix=WINNPM
; RUN: llc -mtriple=ia64-pc-windows-msvc -O2 -verify-machineinstrs < %s -o %t.s
; RUN: llvm-ias -N so -F COFF32_PLUS %t.s -o %t.obj

; 1. WinCOFF InternalSymbolPrefix "$L": functions starting with 'L' have `.L*`
;    code symbols that must never collide with internal basic-block labels.
define i64 @LocalLookup(i64 %x, i64 %n) {
; WIN-LABEL: .LocalLookup:
; WIN:       .proc .LocalLookup
; WIN:       $LBB0_
; WIN-NOT:   .LBB0_
; ELF-LABEL: .proc LocalLookup
; ELF:       .LBB0_
entry:
  %cmp0 = icmp sle i64 %n, 0
  br i1 %cmp0, label %exit, label %loop

loop:
  %i = phi i64 [ 0, %entry ], [ %next, %loop ]
  %acc = phi i64 [ %x, %entry ], [ %acc2, %loop ]
  %acc2 = add i64 %acc, %i
  %next = add nuw nsw i64 %i, 1
  %done = icmp eq i64 %next, %n
  br i1 %done, label %exit, label %loop

exit:
  %res = phi i64 [ %x, %entry ], [ %acc2, %loop ]
  ret i64 %res
}

; 2. @gprel32 jump tables must be emitted in .rdata (WinCOFF) / .rodata (ELF),
;    never inline in .text.
define i64 @switch_jumptable(i32 %k, i64 %a, i64 %b) {
; WIN-LABEL: .proc .switch_jumptable
; WIN:       .section .rdata,"dr"
; WIN:       .LJTI1_0:
; WIN:       .long @gprel($LBB1_
; ELF-LABEL: .proc switch_jumptable
; ELF:       .section .rodata,"a",@progbits
; ELF:       .LJTI1_0:
; ELF:       .long @gprel(.LBB1_
entry:
  switch i32 %k, label %sw.default [
    i32 0, label %sw.0
    i32 1, label %sw.1
    i32 2, label %sw.2
    i32 3, label %sw.3
    i32 4, label %sw.4
    i32 5, label %sw.5
  ]

sw.0:
  %r0 = add i64 %a, 11
  ret i64 %r0
sw.1:
  %r1 = sub i64 %a, %b
  ret i64 %r1
sw.2:
  %r2 = xor i64 %a, %b
  ret i64 %r2
sw.3:
  %r3 = shl i64 %a, 3
  ret i64 %r3
sw.4:
  %r4 = lshr i64 %b, 2
  ret i64 %r4
sw.5:
  %r5 = or i64 %a, 255
  ret i64 %r5
sw.default:
  ret i64 %b
}

; 3. Mutually-exclusive predicated diamond with overlapping def/use kills must
;    pass MachineVerifier cleanly under both O2 and O0 (with IMPLICIT_DEF).
define i64 @predicated_diamond(i64 %c, i64 %x, i64 %y) {
; COMMON-LABEL: predicated_diamond:
; WINO0-LABEL:  .LocalLookup:
; POULSON-LABEL: .predicated_diamond:
; POULSON-NOT:  { .mi;i
; WINNPM-LABEL: .predicated_diamond:
entry:
  %cond = icmp eq i64 %c, 0
  br i1 %cond, label %then, label %else

then:
  %t0 = add i64 %x, 7
  %t1 = xor i64 %t0, %y
  br label %merge

else:
  %e0 = sub i64 %y, 13
  %e1 = add i64 %e0, %x
  br label %merge

merge:
  %res = phi i64 [ %t1, %then ], [ %e1, %else ]
  ret i64 %res
}

; 4. Stack protector (/GS): LOAD_STACK_GUARD lowers to @gprel(__security_cookie)
;    on WinCOFF and @ltoffx(__stack_chk_guard) on ELF.
declare void @use_buf(ptr)

define i64 @stack_guard_test(i64 %n) sspstrong {
; WIN-LABEL: .proc .stack_guard_test
; WIN:       @gprel(__security_cookie)
; WIN:       br.call.sptk.many b0 = .__security_check_cookie
; ELF-LABEL: .proc stack_guard_test
; ELF:       @ltoffx(__stack_chk_guard)
; ELF:       br.call.sptk.many b0 = __stack_chk_fail
entry:
  %buf = alloca [64 x i8], align 16
  call void @use_buf(ptr %buf)
  %p = getelementptr inbounds [64 x i8], ptr %buf, i64 0, i64 %n
  %v = load i8, ptr %p, align 1
  %ext = zext i8 %v to i64
  ret i64 %ext
}

; 5. Trailing non-tail call must be followed by a 16-byte sentinel bundle
;    (`break.m 0`) when the call is the final bundle (e.g. +constant-gp) so
;    b0 = bundle_ip + 16 stays strictly inside [Begin, End).
declare void @noreturn_callee() noreturn

define void @trailing_call_sentinel() {
; WINCGP-LABEL: .trailing_call_sentinel:
; WINCGP:       br.call.sptk.many b0 = .noreturn_callee ;;
; WINCGP:       break.m 0
; WINCGP:       .endp .trailing_call_sentinel
entry:
  call void @noreturn_callee()
  unreachable
}

; 6. Normal returning call (followed by epilogue/br.ret) must NOT emit a
;    trailing sentinel bundle.
define internal i64 @local_callee() noinline {
  ret i64 42
}

define i64 @returning_call_no_sentinel() {
; WINCGP-LABEL: .returning_call_no_sentinel:
; WINCGP:       br.call.sptk.many b0 = .$Lia64_func{{[0-9]+}}
; WINCGP:       br.ret.sptk.many b0
; WINCGP-NOT:   break.m 0
; WINCGP:       .endp .returning_call_no_sentinel
entry:
  %r = call i64 @local_callee()
  ret i64 %r
}
