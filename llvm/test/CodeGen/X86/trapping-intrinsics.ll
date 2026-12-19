; RUN: opt -passes='verify,default<O2>' -S %s | FileCheck %s --check-prefix=OPT
; RUN: llc -mtriple=x86_64-pc-windows-msvc -O2 < %s | FileCheck %s --check-prefix=X64
; RUN: llc -mtriple=x86_64-pc-windows-msvc -mattr=+avx2 -O2 < %s | FileCheck %s --check-prefix=X64-AVX2
; RUN: llc -mtriple=x86_64-pc-windows-msvc -O0 < %s | FileCheck %s --check-prefix=X64-O0
; RUN: llc -mtriple=i686-pc-windows-msvc -O2 < %s | FileCheck %s --check-prefix=X86

declare i32 @llvm.trapping.load.i32.p0(ptr)
declare void @llvm.trapping.store.i32.p0(i32, ptr)
declare <4 x i32> @llvm.trapping.masked.load.v4i32.p0(ptr, <4 x i1>, <4 x i32>)
declare void @llvm.trapping.masked.store.v4i32.p0(<4 x i32>, ptr, <4 x i1>)
declare void @llvm.trapping.memcpy.p0.p0.i64(ptr, ptr, i64)
declare void @llvm.trapping.memset.p0.i64(ptr, i8, i64)
declare i8 @llvm.trapping.sdiv.i8(i8, i8)
declare i8 @llvm.trapping.srem.i8(i8, i8)
declare i32 @llvm.trapping.sdiv.i32(i32, i32)
declare i32 @llvm.trapping.udiv.i32(i32, i32)
declare i32 @llvm.trapping.srem.i32(i32, i32)
declare i32 @llvm.trapping.urem.i32(i32, i32)
declare i64 @llvm.trapping.sdiv.i64(i64, i64)
declare i64 @llvm.trapping.urem.i64(i64, i64)
declare void @llvm.trapping.alloca.anchor.p0(ptr)
declare i32 @__C_specific_handler(...)

; Dead trapping load must survive -O2 and emit a real load instruction.
define i32 @dead_load(ptr %p) {
; OPT-LABEL: define noundef i32 @dead_load(
; OPT: call i32 @llvm.trapping.load.i32.p0(ptr align 4 %p)
; OPT: ret i32 42
; X64-LABEL: dead_load:
; X64: movl (%rcx),
; X64: movl $42, %eax
; X64-O0-LABEL: dead_load:
; X64-O0: movl (%rcx),
; X86-LABEL: _dead_load:
; X86: movl (%eax),
  %v = call i32 @llvm.trapping.load.i32.p0(ptr align 4 %p)
  ret i32 42
}

; Trapping store of undef to null must survive -O2 and emit a store.
define void @undef_null_store() {
; OPT-LABEL: define void @undef_null_store()
; OPT: call void @llvm.trapping.store.i32.p0(i32 undef, ptr align 4 null)
; X64-LABEL: undef_null_store:
; X64: movl %{{[a-z0-9]+}}, 0
  call void @llvm.trapping.store.i32.p0(i32 undef, ptr align 4 null)
  ret void
}

; Dead 0 / b must survive -O2 and emit idiv.
define i32 @dead_zero_sdiv(i32 %b) {
; OPT-LABEL: define noundef i32 @dead_zero_sdiv(
; OPT: call i32 @llvm.trapping.sdiv.i32(i32 0, i32 %b)
; X64-LABEL: dead_zero_sdiv:
; X64: idivl %ecx
; X64-O0-LABEL: dead_zero_sdiv:
; X64-O0: idivl
  %q = call i32 @llvm.trapping.sdiv.i32(i32 0, i32 %b)
  ret i32 1
}

; Self-division b / b must survive -O2 and emit idiv.
define i32 @self_udiv(i32 %b) {
; OPT-LABEL: define i32 @self_udiv(
; OPT: call i32 @llvm.trapping.udiv.i32(i32 %b, i32 %b)
; X64-LABEL: self_udiv:
; X64: divl %eax
  %q = call i32 @llvm.trapping.udiv.i32(i32 %b, i32 %b)
  ret i32 %q
}

; 8-bit signed remainder must use idivb and avoid REX AH hazard.
define i8 @srem_i8(i8 %a, i8 %b) {
; X64-LABEL: srem_i8:
; X64: idivb
  %r = call i8 @llvm.trapping.srem.i8(i8 %a, i8 %b)
  ret i8 %r
}

; 64-bit signed division: native idivq on x64, chained __alldiv on x86-32.
define i64 @sdiv_i64(i64 %a, i64 %b) {
; X64-LABEL: sdiv_i64:
; X64: cqto
; X64: idivq %r8
; X86-LABEL: _sdiv_i64:
; X86: calll __alldiv
  %q = call i64 @llvm.trapping.sdiv.i64(i64 %a, i64 %b)
  ret i64 %q
}

; 64-bit unsigned remainder: divq on x64, chained __aullrem on x86-32.
define i64 @urem_i64(i64 %a, i64 %b) {
; X64-LABEL: urem_i64:
; X64: divq %r8
; X86-LABEL: _urem_i64:
; X86: calll __aullrem
  %r = call i64 @llvm.trapping.urem.i64(i64 %a, i64 %b)
  ret i64 %r
}

; Dynamic alloca anchored by trapping.alloca.anchor must survive -O2.
define void @dead_dynamic_alloca(i64 %n) {
; OPT-LABEL: define void @dead_dynamic_alloca(
; OPT: %p = alloca i8, i64 %n
; OPT: call void @llvm.trapping.alloca.anchor.p0(ptr {{(nonnull )?}}%p)
; X64-LABEL: dead_dynamic_alloca:
; X64: __chkstk
  %p = alloca i8, i64 %n
  call void @llvm.trapping.alloca.anchor.p0(ptr %p)
  ret void
}

; Trapping memcpy / memset survive -O2 and lower without tailcall.
define void @trapping_memops(ptr %dst, ptr %src, i64 %n) {
; OPT-LABEL: define void @trapping_memops(
; OPT: call void @llvm.trapping.memcpy.p0.p0.i64(
; OPT: call void @llvm.trapping.memset.p0.i64(
; X64-LABEL: trapping_memops:
; X64: callq memcpy
; X64: callq memset
  call void @llvm.trapping.memcpy.p0.p0.i64(ptr align 1 %dst, ptr align 1 %src, i64 %n)
  call void @llvm.trapping.memset.p0.i64(ptr align 1 %dst, i8 0, i64 %n)
  ret void
}

; Invoking a trapping intrinsic is valid IR and lowers with SEH handler labels.
define i32 @invoke_trapping_load(ptr %p) personality ptr @__C_specific_handler {
; X64-LABEL: invoke_trapping_load:
; X64: .Ltmp
; X64: movl (%rcx),
; X64: .Ltmp
entry:
  %v = invoke i32 @llvm.trapping.load.i32.p0(ptr align 4 %p)
      to label %cont unwind label %cs
cont:
  ret i32 %v
cs:
  %switch = catchswitch within none [label %catch] unwind to caller
catch:
  %cp = catchpad within %switch [ptr null]
  catchret from %cp to label %ret99
ret99:
  ret i32 99
}

; Trapping masked load/store survive -O2 (including dead load and writeback)
; and lower cleanly on both SSE2 (scalarized) and AVX2 (vpmaskmovd).
define void @trapping_masked_writeback(ptr %p, <4 x i1> %m) {
; OPT-LABEL: define void @trapping_masked_writeback(
; OPT: %v = {{(tail )?}}call <4 x i32> @llvm.trapping.masked.load.v4i32.p0(ptr align 4 %p, <4 x i1> %m, <4 x i32> zeroinitializer)
; OPT: {{(tail )?}}call void @llvm.trapping.masked.store.v4i32.p0(<4 x i32> %v, ptr align 4 %p, <4 x i1> %m)
; X64-LABEL: trapping_masked_writeback:
; X64: movl (%rcx),
; X64: mov{{[ld]}} %{{[a-z0-9]+}}, (%rcx)
; X64-AVX2-LABEL: trapping_masked_writeback:
; X64-AVX2: vpmaskmovd (%rcx),
; X64-AVX2: vpmaskmovd %xmm{{[0-9]+}}, %xmm{{[0-9]+}}, (%rcx)
  %v = call <4 x i32> @llvm.trapping.masked.load.v4i32.p0(ptr align 4 %p, <4 x i1> %m, <4 x i32> zeroinitializer)
  call void @llvm.trapping.masked.store.v4i32.p0(<4 x i32> %v, ptr align 4 %p, <4 x i1> %m)
  ret void
}
