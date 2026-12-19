; RUN: opt -mtriple=alpha-pc-windows-msvc -passes=lower-trapping-eh -S < %s | llc -mtriple=alpha-pc-windows-msvc -O2 -verify-machineinstrs | FileCheck %s --check-prefixes=CHECK,A32
; RUN: opt -mtriple=alpha64-pc-windows-msvc -passes=lower-trapping-eh -S < %s | llc -mtriple=alpha64-pc-windows-msvc -O2 -verify-machineinstrs | FileCheck %s --check-prefixes=CHECK,A64

; Verify Alpha32 and Alpha64 WinEH backend hooks:
; 1. ISD::BlockAddress + llvm.seh.localunwind -> __jump_unwind(ParentCFA, TargetPc).
; 2. ISD::SPONENTRY + funclet-aware frameaddress(0) via isFuncletEntrySPObjectIndex.
; 3. Alpha64 leaf catch funclet saves $26 for `bsr $26, __CxxEHGoto`.
; 4. Realigned C++ EH + sspstrong keeps pinned EHContext fixed above CSRs & /GS.
; 5. Pre-EV6 EH functions emit TRAPB before .seh_endprologue and before EH_LABEL.
; 6. 2-arg hasReservedCallFrame(MF, MBB) reserves call frames in funclets under parent VLA.

%rtti.TypeDescriptor2 = type { ptr, ptr, [3 x i8] }
@"??_7type_info@@6B@" = external constant ptr
@"??_R0H@8" = linkonce_odr global %rtti.TypeDescriptor2 { ptr @"??_7type_info@@6B@", ptr null, [3 x i8] c".H\00" }

declare i32 @__C_specific_handler(...)
declare i32 @_CxxFrameHandler(...)
declare void @llvm.seh.localunwind()
declare ptr @llvm.frameaddress.p0(i32 immarg)
declare ptr @llvm.sponentry.p0()
declare void @may_fault()
declare void @use_ptrs(ptr, ptr)
declare void @many_args(i32, i32, i32, i32, i32, i32, i32, i32)
declare void @llvm.seh.try.begin()
declare void @llvm.seh.try.end()

define internal i32 @__clang_seh_local_unwind_filter(ptr, ptr, ptr) {
entry:
  ret i32 0
}

; CHECK-LABEL: seh_localunwind_v2:
; CHECK:         lda $30,-[[LU_FS:[0-9]+]]($30)
; CHECK:         trapb
; CHECK-NEXT:    .seh_endprologue
; A32:           ldah [[T32:\$[0-9]+]],.Ltmp{{[0-9]+}}($31)
; A32-DAG:       lda $16,[[LU_FS]]($15)
; A32-DAG:       lda $17,.Ltmp{{[0-9]+}}([[T32]])
; A64:           lda [[T64:\$[0-9]+]],.Ltmp{{[0-9]+}}($31)
; A64-DAG:       lda $16,[[LU_FS]]($15)
; A64-DAG:       sll [[T64]],32,[[T64]]
; A64:           ldah [[T64]],.Ltmp{{[0-9]+}}([[T64]])
; A64:           lda $17,.Ltmp{{[0-9]+}}([[T64]])
; CHECK:         bsr $26,$__jump_unwind..ng
define i32 @seh_localunwind_v2(i32 %cond) personality ptr @__C_specific_handler {
entry:
  invoke void @may_fault()
          to label %check unwind label %ehcleanup

check:
  %c = icmp ne i32 %cond, 0
  br i1 %c, label %bail, label %normal

bail:
  invoke void @llvm.seh.localunwind()
          to label %unreach unwind label %dispatch

unreach:
  unreachable

normal:
  invoke void @may_fault()
          to label %done unwind label %ehcleanup

ehcleanup:
  %cp = cleanuppad within none []
  call void @may_fault() [ "funclet"(token %cp) ]
  cleanupret from %cp unwind label %dispatch

dispatch:
  %cs = catchswitch within none [label %target_pad] unwind to caller

target_pad:
  %cp2 = catchpad within %cs [ptr @__clang_seh_local_unwind_filter]
  catchret from %cp2 to label %target

done:
  ret i32 0

target:
  ret i32 42
}

; CHECK-LABEL: funclet_frameaddr_sponentry:
; CHECK:         lda $30,-[[PFS:[0-9]+]]($30)
; CHECK:         trapb
; CHECK-NEXT:    .seh_endprologue
; CHECK-DAG:     lda $16,[[PFS]]($15)
; CHECK-DAG:     lda $17,[[PFS]]($15)
; CHECK:         bsr $26,$use_ptrs..ng
; CHECK-LABEL: "?catch${{[0-9]+}}@?0?funclet_frameaddr_sponentry@4HA":
; CHECK:         lda $30,-[[FFS:[0-9]+]]($30)
; CHECK:         trapb
; CHECK-NEXT:    .seh_endprologue
; CHECK-DAG:     lda $16,[[FFS]]($30)
; CHECK-DAG:     lda $17,[[FFS]]($30)
; CHECK:         bsr $26,$use_ptrs..ng
define void @funclet_frameaddr_sponentry() personality ptr @_CxxFrameHandler {
entry:
  %e = alloca i32, align 4
  %fa0 = call ptr @llvm.frameaddress.p0(i32 0)
  %sp0 = call ptr @llvm.sponentry.p0()
  call void @use_ptrs(ptr %fa0, ptr %sp0)
  invoke void @may_fault()
          to label %done unwind label %dispatch

dispatch:
  %cs = catchswitch within none [label %catch] unwind to caller

catch:
  %cp = catchpad within %cs [ptr @"??_R0H@8", i32 0, ptr %e]
  %fa1 = call ptr @llvm.frameaddress.p0(i32 0) [ "funclet"(token %cp) ]
  %sp1 = call ptr @llvm.sponentry.p0() [ "funclet"(token %cp) ]
  call void @use_ptrs(ptr %fa1, ptr %sp1) [ "funclet"(token %cp) ]
  catchret from %cp to label %done

done:
  ret void
}

; CHECK-LABEL: leaf_catch_saves_r26:
; CHECK-LABEL: "?catch${{[0-9]+}}@?0?leaf_catch_saves_r26@4HA":
; CHECK:         stq $26,
; CHECK:         .seh_endprologue
; CHECK:         bsr $26,$__CxxEHGoto..ng
define i32 @leaf_catch_saves_r26() personality ptr @_CxxFrameHandler {
entry:
  invoke void @may_fault()
          to label %done unwind label %dispatch

dispatch:
  %cs = catchswitch within none [label %catch] unwind to caller

catch:
  %cp = catchpad within %cs [ptr null, i32 64, ptr null]
  catchret from %cp to label %caught

done:
  ret i32 0

caught:
  ret i32 1
}

; Realigned C++ EH with sspstrong: pinned EHContext stays at a small negative
; fixed offset above CSRs and /GS protected buffers (never overwritten by PEI).
; CHECK-LABEL: realigned_cxx_eh_gs:
; CHECK:         bic $15,63,$30
; CHECK-NEXT:    bic $15,63,$14
; CHECK-NEXT:    trapb
; CHECK-NEXT:    .seh_endprologue
; A32:           .long -16 # EHContextDelta
; A64:           .long -24 # EHContextDelta
define void @realigned_cxx_eh_gs() sspstrong personality ptr @_CxxFrameHandler {
entry:
  %buf = alloca [32 x i8], align 64
  %e = alloca i32, align 4
  invoke void @use_ptrs(ptr %buf, ptr %buf)
          to label %done unwind label %dispatch

dispatch:
  %cs = catchswitch within none [label %catch] unwind to caller

catch:
  %cp = catchpad within %cs [ptr @"??_R0H@8", i32 0, ptr %e]
  call void @use_ptrs(ptr %buf, ptr %e) [ "funclet"(token %cp) ]
  catchret from %cp to label %done

done:
  ret void
}

; CHECK-LABEL: vla_parent_funclet_many_args:
; CHECK-LABEL: "?dtor${{[0-9]+}}@?0?vla_parent_funclet_many_args@4HA":
; CHECK:         lda $30,-{{[0-9]+}}($30)
; CHECK:         .seh_endprologue
; CHECK-NOT:     lda $30,-
; CHECK:         bsr $26,$many_args..ng
define void @vla_parent_funclet_many_args(i32 %n) personality ptr @__C_specific_handler {
entry:
  %vla = alloca i8, i32 %n, align 8
  invoke void @use_ptrs(ptr %vla, ptr %vla)
          to label %done unwind label %ehcleanup

ehcleanup:
  %cp = cleanuppad within none []
  call void @many_args(i32 1, i32 2, i32 3, i32 4, i32 5, i32 6, i32 7, i32 8) [ "funclet"(token %cp) ]
  cleanupret from %cp unwind to caller

done:
  ret void
}

; Pre-EV6 AlphaTrapShadow must close an open FP trap shadow with TRAPB BEFORE
; the EH_LABEL ending a __try scope so imprecise FP traps never bleed past
; the scope boundary.
; CHECK-LABEL: eh_label_closes_trap_shadow:
; CHECK:         trapb
; CHECK-NEXT:    .seh_endprologue
; CHECK:         .Ltmp{{[0-9]+}}:
; CHECK:         divt
; CHECK-NEXT:    trapb
; CHECK-NEXT:    .Ltmp{{[0-9]+}}:
define double @eh_label_closes_trap_shadow(double %a, double %b) #0 personality ptr @__C_specific_handler {
entry:
  invoke void @llvm.seh.try.begin()
          to label %try.body unwind label %dispatch

try.body:
  %q = fdiv double %a, %b
  invoke void @llvm.seh.try.end()
          to label %done unwind label %dispatch

dispatch:
  %cs = catchswitch within none [label %catch] unwind to caller

catch:
  %cp = catchpad within %cs [ptr null]
  catchret from %cp to label %caught

caught:
  ret double 0.0

done:
  ret double %q
}

attributes #0 = { "async-exceptions" }
