; RUN: opt -S -passes='lower-trapping-eh,dse' < %s | FileCheck %s --check-prefix=DSE
; RUN: opt -S -passes='lower-trapping-eh,function(loop(loop-deletion))' < %s | FileCheck %s --check-prefix=LOOPDEL
; RUN: opt -S -passes='lower-trapping-eh,early-cse' < %s | FileCheck %s --check-prefix=ECSE
; RUN: opt -S -passes='lower-trapping-eh,instcombine' < %s | FileCheck %s --check-prefix=IC
; RUN: opt -S -passes='lower-trapping-eh,memcpyopt' < %s | FileCheck %s --check-prefix=MCPY
; RUN: opt -S -passes='lower-trapping-eh,tailcallelim' < %s | FileCheck %s --check-prefix=TRE

declare void @llvm.memcpy.p0.p0.i64(ptr noalias writeonly captures(none), ptr noalias readonly captures(none), i64, i1 immarg)
declare void @use_ptr(ptr) nounwind

; 1. DSE must not delete memcpy whose source read may fault under async EH.
define i32 @dse_keep_memcpy_eha(ptr %src) #0 {
; DSE-LABEL: define i32 @dse_keep_memcpy_eha(
; DSE:         call void @llvm.trapping.memcpy.p0.p0.i64(
  %tmp = alloca [16 x i8], align 4
  call void @llvm.memcpy.p0.p0.i64(ptr align 4 %tmp, ptr align 4 %src, i64 16, i1 false)
  ret i32 14
}

; 2. LoopDeletion must not delete finite memory-probing loop under async EH.
define i32 @loop_deletion_keep_probe_eha(ptr %p) #0 {
; LOOPDEL-LABEL: define i32 @loop_deletion_keep_probe_eha(
; LOOPDEL:         call i32 @llvm.trapping.load.i32.p0(ptr align 4 %gep)
entry:
  br label %loop

loop:
  %i = phi i64 [ 0, %entry ], [ %next, %loop ]
  %gep = getelementptr inbounds i32, ptr %p, i64 %i
  %v = load i32, ptr %gep, align 4
  %next = add nuw nsw i64 %i, 1
  %cond = icmp eq i64 %next, 4
  br i1 %cond, label %exit, label %loop

exit:
  ret i32 0
}

; 3. EarlyCSE / InstCombine must not delete writeback store (load P; store P)
;    under async EH because P may be PAGE_READONLY.
define void @keep_writeback_store_eha(ptr %p) #0 {
; ECSE-LABEL: define void @keep_writeback_store_eha(
; ECSE:         %v = call i32 @llvm.trapping.load.i32.p0(ptr align 4 %p)
; ECSE-NEXT:    call void @llvm.trapping.store.i32.p0(i32 %v, ptr align 4 %p)
; IC-LABEL:   define void @keep_writeback_store_eha(
; IC:           %v = call i32 @llvm.trapping.load.i32.p0(ptr align 4 %p)
; IC-NEXT:      call void @llvm.trapping.store.i32.p0(i32 %v, ptr align 4 %p)
  %v = load i32, ptr %p, align 4
  store i32 %v, ptr %p, align 4
  ret void
}

; 4. InstCombine must not delete an earlier store separated by a faulting sdiv.
define i32 @ic_keep_store_before_sdiv_eha(ptr %p, i32 %a, i32 %b) #0 {
; IC-LABEL: define i32 @ic_keep_store_before_sdiv_eha(
; IC:         call void @llvm.trapping.store.i32.p0(i32 1, ptr align 4 %p)
; IC:         %d = call i32 @llvm.trapping.sdiv.i32(i32 %a, i32 %b)
; IC:         call void @llvm.trapping.store.i32.p0(i32 2, ptr align 4 %p)
  store i32 1, ptr %p, align 4
  %d = sdiv i32 %a, %b
  store i32 2, ptr %p, align 4
  ret i32 %d
}

; 5. MemCpyOpt must not perform call-slot optimization writing to dest before
;    a faulting sdiv in a nounwind async-EH function.
define i32 @memcpyopt_no_callslot_across_sdiv_eha(ptr noalias %dst, i32 %a, i32 %b) nounwind #0 {
; MCPY-LABEL: define i32 @memcpyopt_no_callslot_across_sdiv_eha(
; MCPY:         call void @use_ptr(ptr %tmp)
; MCPY:         %d = call i32 @llvm.trapping.sdiv.i32(i32 %a, i32 %b)
; MCPY:         call void @llvm.trapping.memcpy.p0.p0.i64(ptr align 4 %dst, ptr align 4 %tmp, i64 16)
  %tmp = alloca [16 x i8], align 4
  call void @use_ptr(ptr %tmp)
  %d = sdiv i32 %a, %b
  call void @llvm.memcpy.p0.p0.i64(ptr align 4 %dst, ptr align 4 %tmp, i64 16, i1 false)
  ret i32 %d
}

; 6. TailRecursionElimination must not hoist faulting sdiv above recursive call.
define i32 @tre_no_hoist_sdiv_eha(i32 %n, i32 %d) #0 {
; TRE-LABEL: define i32 @tre_no_hoist_sdiv_eha(
; TRE:         %rec = {{(tail )?}}call i32 @tre_no_hoist_sdiv_eha(i32 %sub, i32 %d)
; TRE-NEXT:    %q = {{(tail )?}}call i32 @llvm.trapping.sdiv.i32(i32 %n, i32 %d)
entry:
  %cmp = icmp eq i32 %n, 0
  br i1 %cmp, label %done, label %recurse

recurse:
  %sub = sub i32 %n, 1
  %rec = call i32 @tre_no_hoist_sdiv_eha(i32 %sub, i32 %d)
  %q = sdiv i32 %n, %d
  %sum = add i32 %rec, %q
  ret i32 %sum

done:
  ret i32 0
}

attributes #0 = { "async-exceptions" }
