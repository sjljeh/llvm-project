; RUN: split-file %s %t
; RUN: llc -mtriple=ia64-unknown-linux-gnu -verify-machineinstrs < %t/common.ll | FileCheck %t/common.ll
; RUN: llc -mtriple=ia64-unknown-linux-gnu -enable-new-pm -verify-machineinstrs < %t/common.ll | FileCheck %t/common.ll
; RUN: llc -mtriple=ia64-pc-windows-msvc -verify-machineinstrs < %t/common.ll | FileCheck %t/common.ll
; RUN: llc -mtriple=ia64-pc-windows-msvc -enable-new-pm -verify-machineinstrs < %t/common.ll | FileCheck %t/common.ll
; RUN: llc -mtriple=ia64-unknown-linux-gnu -verify-machineinstrs < %t/elf-f80.ll | FileCheck %t/elf-f80.ll
; RUN: llc -mtriple=ia64-unknown-linux-gnu -enable-new-pm -verify-machineinstrs < %t/elf-f80.ll | FileCheck %t/elf-f80.ll

;--- common.ll

declare ptr @llvm.returnaddress(i32)
declare void @callee_void()
declare void @vararg_callee(...)
declare void @byval_callee(ptr byval([160 x i8]) align 8)
declare void @sink_ptr(ptr)
declare void @hfa_straddle_target(double, double, double, double, double, double, double, [2 x float])
declare void @hfa_gr_pack_target([4 x float], [4 x float], [3 x float], i64)

; 1a. Leaf returnaddress(0): read b0 directly into GR r8 without stack frame.
; CHECK-LABEL: {{^\.?}}returnaddr_leaf:
; CHECK-NOT: adds r12
; CHECK: mov r8 = b0
; CHECK: br.ret.sptk.many b0
define ptr @returnaddr_leaf() {
  %ra = call ptr @llvm.returnaddress(i32 0)
  ret ptr %ra
}

; 1b. Non-leaf returnaddress(0) live across a call: copy b0 into a stacked GR
; (never allocate a BR across calls).
; CHECK-LABEL: {{^\.?}}returnaddr_across_call:
; CHECK: mov r{{[0-9]+}} = b0
; CHECK: br.call.sptk.many b0 = {{.*}}callee_void
; CHECK: br.ret.sptk.many b0
define ptr @returnaddr_across_call() {
  %ra = call ptr @llvm.returnaddress(i32 0)
  call void @callee_void()
  ret ptr %ra
}

; 1c. BR -> BR physical register copy via inline asm "b" constraint across a
; call (spills callee-saved BR via PSEUDO_STBR_FI and copies BR -> BR via
; PSEUDO_COPY_BR expanded to mov r = b; mov b = r).
; CHECK-LABEL: {{^\.?}}copy_br_inline_asm:
; CHECK: br.call.sptk.many b0 = {{.*}}callee_void
; CHECK: mov r{{[0-9]+}} = b{{[0-7]}}
; CHECK: mov b{{[67]}} = r{{[0-9]+}}
; CHECK: br.ret.sptk.many b0
define void @copy_br_inline_asm() {
  %b = call i64 asm sideeffect "nop.i 0", "=b"()
  call void @callee_void()
  call void asm sideeffect "nop.i 0", "{b6},{b7}"(i64 %b, i64 %b)
  ret void
}

; 3. Variadic / unprototyped FP calls in slots 0..7 pass FP arguments in BOTH
; integer output slots (getf.d / getf.s) AND FP argument registers (f8..f15)
; per Intel SCRA section 8.5.7. Swapping incoming (%f in f8, %d in f9) to
; outgoing (double %d in out0+f8, float %f in out1+f9) verifies both copies.
; CHECK-LABEL: {{^\.?}}call_vararg_fp:
; CHECK-DAG: getf.d r{{[0-9]+}} = f{{[0-9]+}}
; CHECK-DAG: getf.s r{{[0-9]+}} = f{{[0-9]+}}
; CHECK-DAG: fmerge.s f8 =
; CHECK-DAG: fmerge.s f9 =
; CHECK: br.call.sptk.many b0 = {{.*}}vararg_callee
define void @call_vararg_fp(float %f, double %d) {
  call void (...) @vararg_callee(double %d, float %f)
  ret void
}

; 4. Large byval aggregate (> 64-byte stack tail) inside a function with a
; dynamic alloca (hasReservedCallFrame == false): tail copy must be inlined
; without nesting a memcpy libcall inside CALLSEQ_START..CALLSEQ_END.
; CHECK-LABEL: {{^\.?}}call_large_byval:
; CHECK-NOT: memcpy
; CHECK: br.call.sptk.many b0 = {{.*}}byval_callee
; CHECK-NOT: memcpy
define void @call_large_byval(ptr %p, i64 %n) {
  %dyn = alloca i8, i64 %n, align 16
  call void @sink_ptr(ptr %dyn)
  call void @byval_callee(ptr byval([160 x i8]) align 8 %p)
  ret void
}

; 5a. Float HFA straddling f15 into slot 7 (r39/out7): element 0 uses f15,
; element 1 packs into bits 63:32 of slot 7 instead of spilling to [sp+16].
; CHECK-LABEL: {{^\.?}}hfa_straddle_caller:
; CHECK: getf.s
; CHECK: dep.z r{{[0-9]+}} = r{{[0-9]+}}, 32, 32
; CHECK: br.call.sptk.many b0 = {{.*}}hfa_straddle_target
define void @hfa_straddle_caller(double %d0, double %d1, double %d2, double %d3,
                                 double %d4, double %d5, double %d6, ptr %hp) {
  %h = load [2 x float], ptr %hp, align 4
  call void @hfa_straddle_target(double %d0, double %d1, double %d2, double %d3,
                                 double %d4, double %d5, double %d6, [2 x float] %h)
  ret void
}

; CHECK-LABEL: {{^\.?}}hfa_straddle_callee:
; CHECK: extr.u r{{[0-9]+}} = r39, 32, 32
; CHECK: setf.s f{{[0-9]+}} = r{{[0-9]+}}
; CHECK: br.ret.sptk.many b0
define float @hfa_straddle_callee(double %d0, double %d1, double %d2, double %d3,
                                  double %d4, double %d5, double %d6, [2 x float] %h) {
  %a = extractvalue [2 x float] %h, 0
  %b = extractvalue [2 x float] %h, 1
  %sum = fadd float %a, %b
  ret float %sum
}

; 5b. Float HFA passed in GR slots after f8..f15 exhaustion: elements 0 and 1
; share slot 4 (low/high 32 bits of out4/r36), odd trailing element 2 uses low
; 32 bits of slot 5 (out5/r37), and following i64 %k stays in slot 6 (out6/r38).
; CHECK-LABEL: {{^\.?}}hfa_gr_pack_caller:
; CHECK: getf.s
; CHECK: dep.z r{{[0-9]+}} = r{{[0-9]+}}, 32, 32
; CHECK: or r{{[0-9]+}} =
; CHECK: br.call.sptk.many b0 = {{.*}}hfa_gr_pack_target
define void @hfa_gr_pack_caller([4 x float] %a, [4 x float] %b,
                                ptr %cp, i64 %k) {
  %c = load [3 x float], ptr %cp, align 4
  call void @hfa_gr_pack_target([4 x float] %a, [4 x float] %b,
                                [3 x float] %c, i64 %k)
  ret void
}

; CHECK-LABEL: {{^\.?}}hfa_gr_pack_callee:
; CHECK-DAG: setf.s f{{[0-9]+}} = r36
; CHECK-DAG: extr.u r{{[0-9]+}} = r36, 32, 32
; CHECK-DAG: setf.s f{{[0-9]+}} = r37
; CHECK-DAG: setf.sig f{{[0-9]+}} = r38
; CHECK: br.ret.sptk.many b0
define float @hfa_gr_pack_callee([4 x float] %a, [4 x float] %b,
                                 [3 x float] %c, i64 %k) {
  %c0 = extractvalue [3 x float] %c, 0
  %c1 = extractvalue [3 x float] %c, 1
  %c2 = extractvalue [3 x float] %c, 2
  %s01 = fadd float %c0, %c1
  %s012 = fadd float %s01, %c2
  %kf = sitofp i64 %k to float
  %res = fadd float %s012, %kf
  ret float %res
}

; 6a. bitcast float -> i32 uses getf.s directly with zero stack spills.
; CHECK-LABEL: {{^\.?}}bitcast_f32_to_i32:
; CHECK-NOT: stfs
; CHECK-NOT: ld4
; CHECK-NOT: r12
; CHECK: getf.s r8 = f8
; CHECK: br.ret.sptk.many b0
define i32 @bitcast_f32_to_i32(float %x) {
  %r = bitcast float %x to i32
  ret i32 %r
}

; 6b. bitcast i32 -> float uses setf.s directly with zero stack spills.
; CHECK-LABEL: {{^\.?}}bitcast_i32_to_f32:
; CHECK-NOT: st4
; CHECK-NOT: ldfs
; CHECK-NOT: r12
; CHECK: setf.s f8 = r32
; CHECK: br.ret.sptk.many b0
define float @bitcast_i32_to_f32(i32 %x) {
  %r = bitcast i32 %x to float
  ret float %r
}

; 7. High GR pressure with BR spill (PSEUDO_STBR_FI with non-zero frame offset)
; and SCRA-safe BR -> BR copy via compacted stacked scratch GR when all
; volatile static GRs are reserved (zero body sp adjustment).
; CHECK-LABEL: {{^\.?}}br_spill_high_pressure:
; CHECK: br.call.sptk.many b0 = {{.*}}callee_void
; CHECK-NOT: adds r12 = -16, r12
; CHECK: mov b{{[67]}} = r{{[0-9]+}}
; CHECK: br.ret.sptk.many b0
define void @br_spill_high_pressure() #0 {
  %buf = alloca [8 x i64], align 16
  call void @sink_ptr(ptr %buf)
  %b = call i64 asm sideeffect "nop.i 0", "=b"()
  call void @callee_void()
  call void asm sideeffect "nop.i 0", "{b6},{b7}"(i64 %b, i64 %b)
  ret void
}

attributes #0 = { "ia64-fixed-range"="r14-r31,r2-r3,r8-r11" }

;--- elf-f80.ll

declare void @vararg_f80_callee(ptr, ...)
declare void @fp_exhausted_f80_target([4 x float], [4 x float], x86_fp80, i64)

; 2a. Variadic f80 in slots 0..7 aligns odd slot 1 -> even slot 2 and passes
; the 16-byte IEEE extended image in out2:out3 via stfe + two ld8 loads (plus
; shadow f8 for unprototyped callers), leaving %after in out4 (not stack).
; CHECK-LABEL: call_vararg_f80:
; CHECK-NOT: st8
; CHECK: stfe [r{{[0-9]+}}] = f8
; CHECK: ld8 r{{[0-9]+}} = [r{{[0-9]+}}]
; CHECK: ld8 r{{[0-9]+}} = [r{{[0-9]+}}]
; CHECK: br.call.sptk.many b0 = vararg_f80_callee
define void @call_vararg_f80(ptr %fmt, x86_fp80 %x, i64 %after) {
  call void (ptr, ...) @vararg_f80_callee(ptr %fmt, x86_fp80 %x, i64 %after)
  ret void
}

; 2b. Fixed f80 after f8..f15 exhaustion within slots 0..6 passes in even GR
; pair out4:out5 via stfe + two ld8 loads, leaving %k in out6.
; CHECK-LABEL: call_fp_exhausted_f80:
; CHECK: stfe [r{{[0-9]+}}] = f{{[0-9]+}}
; CHECK: ld8 r{{[0-9]+}} = [r{{[0-9]+}}]
; CHECK: ld8 r{{[0-9]+}} = [r{{[0-9]+}}]
; CHECK: br.call.sptk.many b0 = fp_exhausted_f80_target
define void @call_fp_exhausted_f80([4 x float] %a, [4 x float] %b,
                                   ptr %ldp, i64 %k) {
  %ld = load x86_fp80, ptr %ldp, align 16
  call void @fp_exhausted_f80_target([4 x float] %a, [4 x float] %b,
                                     x86_fp80 %ld, i64 %k)
  ret void
}

; 2c. Callee receiving FP-exhausted fixed f80 in r36:r37 reconstructs it via
; two st8 stores + ldfe, and receives %k in r38.
; CHECK-LABEL: fp_exhausted_f80_callee:
; CHECK-DAG: st8 [r{{[0-9]+}}] = r36
; CHECK-DAG: st8 [r{{[0-9]+}}] = r37
; CHECK-DAG: ldfe f{{[0-9]+}} = [r{{[0-9]+}}]
; CHECK-DAG: setf.sig f{{[0-9]+}} = r38
; CHECK: br.ret.sptk.many b0
define x86_fp80 @fp_exhausted_f80_callee([4 x float] %a, [4 x float] %b,
                                         x86_fp80 %ld, i64 %k) {
  %kf = sitofp i64 %k to x86_fp80
  %res = fadd x86_fp80 %ld, %kf
  ret x86_fp80 %res
}
