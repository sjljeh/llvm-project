; RUN: llc -mtriple=ia64-pc-windows-msvc -verify-machineinstrs < %s | FileCheck --check-prefix=WIN %s
; RUN: llc -mtriple=ia64-pc-windows-msvc -enable-new-pm -verify-machineinstrs < %s | FileCheck --check-prefix=WIN %s
; RUN: llc -mtriple=ia64-unknown-linux-gnu -mattr=+reserve-f32-f127,+constant-gp -verify-machineinstrs < %s | FileCheck --check-prefix=NOHIGHFP %s
; RUN: llc -mtriple=ia64-pc-windows-msvc -filetype=obj < %s | llvm-readobj --unwind - | FileCheck --check-prefix=UNWIND %s

declare void @llvm.ia64.mf()
declare i64 @llvm.ia64.getreg(i32)
declare i64 @llvm.ia64.fetchadd8.acq(ptr, i64)
declare void @llvm.ia64.break(i32)
declare i32 @__C_specific_handler(...)

; WIN-LABEL: .test_intrins_atomics:
; WIN: mf
; WIN: mov.m {{r[0-9]+}} = ar.bsp
; WIN: fetchadd8.acq
; WIN: mov.m ar.ccv =
; WIN: cmpxchg4.acq
; WIN: st4.rel
define i64 @test_intrins_atomics(ptr %p, ptr %q, i32 %cmp, i32 %swap) {
entry:
  call void @llvm.ia64.mf()
  %bsp = call i64 @llvm.ia64.getreg(i32 3089)
  %old = call i64 @llvm.ia64.fetchadd8.acq(ptr %p, i64 4)
  %cx = cmpxchg ptr %q, i32 %cmp, i32 %swap acq_rel acquire
  %cxv = extractvalue { i32, i1 } %cx, 0
  store atomic i32 %cxv, ptr %q release, align 4
  %z = zext i32 %cxv to i64
  %s1 = add i64 %bsp, %old
  %s2 = add i64 %s1, %z
  ret i64 %s2
}

; NOHIGHFP-LABEL: test_div_nohighfp:
; NOHIGHFP-NOT: f{{(3[2-9]|[4-9][0-9]|1[01][0-9]|12[0-7])}}
; NOHIGHFP: frcpa.s0
define double @test_div_nohighfp(double %a, double %b) {
  %r = fdiv double %a, %b
  ret double %r
}

; WIN-LABEL: .test_inline_asm_pred:
; WIN: cmp.eq
define i1 @test_inline_asm_pred(i64 %a, i64 %b) {
  %r = call i1 asm "cmp.eq $0, p0 = $1, $2", "=c,r,r"(i64 %a, i64 %b)
  ret i1 %r
}

; UNWIND: Flags:
; UNWIND: ExceptionHandler: __C_specific_handler
define i32 @test_seh_table(ptr %p) personality ptr @__C_specific_handler {
entry:
  %v = invoke i32 @may_fault(ptr %p)
          to label %ok unwind label %catch.dispatch
ok:
  ret i32 %v
catch.dispatch:
  %cs = catchswitch within none [label %catch] unwind to caller
catch:
  %cp = catchpad within %cs [ptr null]
  catchret from %cp to label %done
done:
  ret i32 -1
}

; WIN-LABEL: .test_sub64_atomic_loads:
; WIN-NOT: cmpxchg
; WIN: ld1
; WIN: ld4.acq
; WIN: sxt4
define i64 @test_sub64_atomic_loads(ptr %p8, ptr %p32) {
  %v8 = load atomic i8, ptr %p8 monotonic, align 1
  %z8 = zext i8 %v8 to i64
  %v32 = load atomic i32, ptr %p32 acquire, align 4
  %s32 = sext i32 %v32 to i64
  %sum = add i64 %z8, %s32
  ret i64 %sum
}

declare i32 @may_fault(ptr)
