; REQUIRES: powerpc-registered-target
; RUN: llc -mtriple=powerpcle-pc-windows-msvc -O2 -verify-machineinstrs -ppc-asm-full-reg-names < %s | FileCheck %s

declare void @var_sink(i32, ...)
declare void @strict_callee()
declare void @use_ptr(ptr)
declare void @llvm.va_copy.p0(ptr, ptr)
declare ptr @llvm.eh.recoverfp(ptr, ptr)
declare ptr @llvm.localrecover(ptr, ptr, i32 immarg)
declare void @llvm.localescape(...)
declare i32 @__C_specific_handler(...)

; C4: va_copy on Win32 copies a 4-byte char*, NOT a 12-byte SVR4 struct.
; CHECK-LABEL: ..test_va_copy:
; CHECK:       lwz [[TMP:r[0-9]+]], 0(r4)
; CHECK-NEXT:  stw [[TMP]], 0(r3)
; CHECK-NEXT:  blr
define void @test_va_copy(ptr %dst, ptr %src) {
  call void @llvm.va_copy.p0(ptr %dst, ptr %src)
  ret void
}

; C4: va_arg i64 aligns the char* pointer to 8 bytes and advances by 8.
; CHECK-LABEL: ..test_va_arg_i64:
; CHECK-NOT:   bl ..memcpy
; CHECK:       lwz [[AP:r[0-9]+]], 0(r3)
; CHECK:       addi [[A1:r[0-9]+]], [[AP]], 7
; CHECK:       rlwinm [[ALIGNED:r[0-9]+]], [[A1]], 0, 0, 28
; CHECK:       addi [[NEXT:r[0-9]+]], [[ALIGNED]], 8
; CHECK-DAG:   lwz [[LO:r[0-9]+]], 0([[ALIGNED]])
; CHECK-DAG:   stw [[NEXT]], 0(r3)
; CHECK:       lwz r4, 4([[ALIGNED]])
; CHECK:       mr r3, [[LO]]
; CHECK:       blr
define i64 @test_va_arg_i64(ptr %ap) {
  %v = va_arg ptr %ap, i64
  ret i64 %v
}

; C5: Split i64 alignment must stay in sync with WinArgOffset so the following
; i32 stays in r7 and the variadic double shadow goes to r9:r10 (not r7:r8).
; CHECK-LABEL: ..test_vararg_split_i64_double:
; CHECK-DAG:   stfd f1,
; CHECK-DAG:   li r3, 1
; CHECK-DAG:   mr r5, r3
; CHECK-DAG:   mr r6, r4
; CHECK-DAG:   li r7, 42
; CHECK-DAG:   lwz r9,
; CHECK-DAG:   lwz r10,
; CHECK:       bl ..var_sink
define void @test_vararg_split_i64_double(i64 %b, double %d) {
  call void (i32, ...) @var_sink(i32 1, i64 %b, i32 42, double %d)
  ret void
}

; C7: Sibling tail call must account for split i64 alignment padding and reject
; calls whose parameter stream exceeds 56 bytes.
define internal i32 @sib_callee(i32 %a, i64 %b, i32 %c, i32 %d, i32 %e, i32 %f, i32 %g) noinline {
  %s = add i32 %a, %g
  ret i32 %s
}

; CHECK-LABEL: ..test_no_sibcall_split_i64:
; CHECK:       bl ..sib_callee
; CHECK-NOT:   b ..sib_callee
define i32 @test_no_sibcall_split_i64(i32 %a, i64 %b, i32 %c, i32 %d, i32 %e, i32 %f, i32 %g) {
  %r = tail call i32 @sib_callee(i32 %a, i64 %b, i32 %c, i32 %d, i32 %e, i32 %f, i32 %g)
  ret i32 %r
}

; C8: 9th i1 stack arg on little-endian loads byte 0 of its 4-byte stack slot
; (offset 56), not byte +3 (offset 59).
; CHECK-LABEL: ..test_le_i1_stack_arg:
; CHECK:       lbz r3, 56(r1)
; CHECK-NOT:   lbz r3, 59(r1)
define i32 @test_le_i1_stack_arg(i32 %a0, i32 %a1, i32 %a2, i32 %a3,
                                 i32 %a4, i32 %a5, i32 %a6, i32 %a7,
                                 i1 %flag) {
  %ext = zext i1 %flag to i32
  ret i32 %ext
}

; H2: strictfp direct call must use the ".." code entry symbol.
; CHECK-LABEL: ..test_strictfp_call:
; CHECK:       bl ..strict_callee
; CHECK-NEXT:  .znop ..strict_callee
define void @test_strictfp_call() strictfp {
  call void @strict_callee() strictfp
  ret void
}

; H3: NT PPC guarantees only 8-byte stack alignment, so align 16 requires
; dynamic stack realignment.
; CHECK-LABEL: ..test_align16_realign:
; CHECK:       clrlwi r12, r1, 28
; CHECK:       stwux r1, r1, r12
define void @test_align16_realign() {
  %buf = alloca [16 x i8], align 16
  call void @use_ptr(ptr %buf)
  ret void
}

; H4: byval aggregates lower cleanly inline in the parameter stream (r3-r10 + stack).
%struct.Big = type { [10 x i32] }

; CHECK-LABEL: ..test_byval_callee:
; CHECK-DAG:   stw r3, 24(r1)
; CHECK-DAG:   stw r10, 52(r1)
define i32 @test_byval_callee(ptr byval(%struct.Big) align 4 %s) {
  %p0 = getelementptr inbounds %struct.Big, ptr %s, i32 0, i32 0, i32 0
  %p9 = getelementptr inbounds %struct.Big, ptr %s, i32 0, i32 0, i32 9
  %v0 = load i32, ptr %p0, align 4
  %v9 = load i32, ptr %p9, align 4
  %sum = add i32 %v0, %v9
  ret i32 %sum
}

; CHECK-LABEL: ..test_byval_caller:
; CHECK:       bl ..test_byval_callee
define i32 @test_byval_caller(ptr %p) {
  %r = call i32 @test_byval_callee(ptr byval(%struct.Big) align 4 %p)
  ret i32 %r
}

; H5: eh.recoverfp applies the parent's alignment mask (-32) for realigned frames.
; CHECK-LABEL: ..realigned_seh_parent:
; CHECK:       .Lrealigned_seh_parent$parent_frame_offset = -{{[0-9]+}}
; CHECK:       .Lrealigned_seh_parent$parent_frame_align_mask = -32
; CHECK-LABEL: ..realigned_seh_filter:
; CHECK:       lis [[MREG:r[0-9]+]], .Lrealigned_seh_parent$parent_frame_align_mask@ha
; CHECK:       addi [[MREG]], [[MREG]], .Lrealigned_seh_parent$parent_frame_align_mask@l
; CHECK:       and {{r[0-9]+}}, {{r[0-9]+}}, [[MREG]]
define void @realigned_seh_parent() personality ptr @__C_specific_handler {
entry:
  %x = alloca i32, align 4
  %aligned = alloca [32 x i8], align 32
  call void (...) @llvm.localescape(ptr %x)
  store i32 7, ptr %x, align 4
  invoke void @use_ptr(ptr %aligned)
          to label %done unwind label %dispatch

dispatch:
  %cs = catchswitch within none [label %except] unwind to caller

except:
  %cp = catchpad within %cs [ptr @realigned_seh_filter]
  catchret from %cp to label %done

done:
  ret void
}

define internal i32 @realigned_seh_filter(ptr %exc, ptr %fp) {
  %rfp = call ptr @llvm.eh.recoverfp(ptr @realigned_seh_parent, ptr %fp)
  %px = call ptr @llvm.localrecover(ptr @realigned_seh_parent, ptr %rfp, i32 0)
  %v = load i32, ptr %px, align 4
  ret i32 %v
}
