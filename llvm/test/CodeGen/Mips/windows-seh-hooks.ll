; RUN: llc -mtriple=mipsel-pc-windows-msvc12.0 -O2 -verify-machineinstrs < %s | FileCheck %s

; Verify MIPS WinEH backend hooks:
; 1. llvm.seh.localunwind lowers to __jump_unwind(ParentEstablisherFrame, TargetPc)
;    (NT 4.0 CRT): $fp + StackSize in parent, $fp + 0 inside a cleanup funclet.
; 2. llvm.frameaddress(0) and llvm.sponentry() resolve to the current
;    function/funclet's EstablisherFrame ($sp + FuncletSize inside funclets,
;    not the parent's $fp).
; 3. 2-arg hasReservedCallFrame(MF, MBB) reserves call frames inside funclets
;    even when the parent has dynamic allocas (VLAs).
; 4. Under asynchronous EH, trapping loads are not moved into delay slots
;    across EH boundaries.

%rtti.TypeDescriptor2 = type { ptr, ptr, [3 x i8] }
@"??_7type_info@@6B@" = external constant ptr
@"??_R0H@8" = linkonce_odr global %rtti.TypeDescriptor2 { ptr @"??_7type_info@@6B@", ptr null, [3 x i8] c".H\00" }

declare i32 @__C_specific_handler(...)
declare i32 @__CxxFrameHandler(...)
declare void @llvm.seh.localunwind()
declare ptr @llvm.frameaddress.p0(i32 immarg)
declare ptr @llvm.sponentry.p0()
declare void @may_fault()
declare void @use_ptrs(ptr, ptr)
declare void @many_args(i32, i32, i32, i32, i32, i32, ptr)

define internal i32 @__clang_seh_local_unwind_filter(ptr, ptr, ptr) {
entry:
  ret i32 0
}

; CHECK-LABEL: seh_localunwind_v2:
; CHECK:         addiu $sp, $sp, -[[LU_FS:[0-9]+]]
; CHECK:         move $fp, $sp
; CHECK:         lui $1, %hi(.Ltmp{{[0-9]+}})
; CHECK-NEXT:    addiu $5, $1, %lo(.Ltmp{{[0-9]+}})
; CHECK-NEXT:    jal __jump_unwind
; CHECK-NEXT:    addiu $4, $fp, [[LU_FS]]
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
; CHECK:         addiu $sp, $sp, -[[PARENT_FS:[0-9]+]]
; CHECK:         addiu $4, $fp, [[PARENT_FS]]
; CHECK-NEXT:    jal use_ptrs
; CHECK-NEXT:    addiu $5, $fp, [[PARENT_FS]]
; CHECK-LABEL: "?catch${{[0-9]+}}@?0?funclet_frameaddr_sponentry@4HA":
; CHECK:         addiu $sp, $sp, -[[FUNC_FS:[0-9]+]]
; CHECK:         move $fp, $2
; CHECK:         .seh_endprologue
; CHECK:         addiu $4, $sp, [[FUNC_FS]]
; CHECK-NEXT:    jal use_ptrs
; CHECK-NEXT:    addiu $5, $sp, [[FUNC_FS]]
define void @funclet_frameaddr_sponentry() personality ptr @__CxxFrameHandler {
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
  %fa1 = call ptr @llvm.frameaddress.p0(i32 0)
  %sp1 = call ptr @llvm.sponentry.p0()
  call void @use_ptrs(ptr %fa1, ptr %sp1) [ "funclet"(token %cp) ]
  catchret from %cp to label %done

done:
  ret void
}

; CHECK-LABEL: vla_parent_funclet_call_many_args:
; CHECK:         .seh_endprologue
; CHECK-LABEL: "?dtor${{[0-9]+}}@?0?vla_parent_funclet_call_many_args@4HA":
; CHECK:         addiu $sp, $sp, -{{[0-9]+}}
; CHECK:         .seh_endprologue
; CHECK-NOT:     addiu $sp, $sp, -
; CHECK:         jal many_args
; CHECK:         jr $ra
define void @vla_parent_funclet_call_many_args(i32 %n) personality ptr @__C_specific_handler {
entry:
  %vla = alloca i8, i32 %n, align 4
  invoke void @use_ptrs(ptr %vla, ptr %vla)
          to label %done unwind label %ehcleanup

ehcleanup:
  %cp = cleanuppad within none []
  call void @many_args(i32 1, i32 2, i32 3, i32 4, i32 5, i32 6, ptr null) [ "funclet"(token %cp) ]
  cleanupret from %cp unwind to caller

done:
  ret void
}

; CHECK-LABEL: async_eh_delay_slot:
; CHECK:         .seh_handler __C_specific_handler
; CHECK:         lw ${{[0-9]+}}, 0($4)
; CHECK:         jal may_fault
; CHECK-NEXT:    nop
define i32 @async_eh_delay_slot(ptr %p) personality ptr @__C_specific_handler {
entry:
  %v = load volatile i32, ptr %p, align 4
  invoke void @may_fault()
          to label %done unwind label %ehcleanup

ehcleanup:
  %cp = cleanuppad within none []
  call void @may_fault() [ "funclet"(token %cp) ]
  cleanupret from %cp unwind to caller

done:
  ret i32 %v
}

!llvm.module.flags = !{!0}
!0 = !{i32 2, !"eh-asynch", i32 1}
