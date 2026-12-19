; RUN: llc -mtriple=ia64-pc-windows-msvc -mcpu=itanium2 -O2 -verify-machineinstrs < %s -o %t.s
; RUN: FileCheck %s --check-prefix=ASM < %t.s
; RUN: llvm-mc -triple=ia64-pc-windows-msvc -filetype=obj %t.s -o %t.obj
; RUN: llvm-readobj --unwind --relocations %t.obj | FileCheck %s --check-prefix=OBJ

; Verify Windows IA-64 SEH local unwind lowering:
; 1. Outlined SEH __finally funclets reserve [entry_sp - 16, entry_sp) and save
;    {r32 (MemoryStackFp), r33 (BackingStoreFp)} at [entry_sp - 8] / [entry_sp - 16].
; 2. llvm.seh.localunwind lowers to the 3-argument CRT helper:
;      __jump_unwind(MemoryStackFp, BackingStoreFp, TargetIpRVA)
;    with MemoryStackFp = parent psp (r7 + StackSize), BackingStoreFp reloaded
;    from [funclet_entry_sp - 16], and TargetIpRVA loaded via ld4 from an
;    associative .rdata `.rva` slot (never `_local_unwind`).
; 3. Works for normal frames, large (>8 KB) frames, and nested __finally barriers.

declare void @may_throw()
declare void @ext_fin(i32)
declare i32 @__C_specific_handler(...)
declare void @llvm.seh.localunwind()

define internal i32 @local_unwind_filter(ptr %0, ptr %1) nounwind {
entry:
  ret i32 0
}

define void @seh_localunwind_basic(i32 %cond) personality ptr @__C_specific_handler {
; ASM-LABEL: .proc .seh_localunwind_basic
; ASM:       [[LU_TGT:\$Ltmp[0-9]+]]:{{.*}}Block address taken
; ASM:       .endp .seh_localunwind_basic
; ASM-LABEL: .proc "?dtor$
; ASM:       .fframe [[FSZ:[0-9]+]]
; ASM:       .spill 16
; ASM:       .body
; ASM-DAG:   st8 [r{{[0-9]+}}] = r32
; ASM-DAG:   st8 [r{{[0-9]+}}] = r33
; ASM:       ld8 r{{[0-9]+}} = [r{{[0-9]+}}]
; ASM:       .section .rdata,"dr"
; ASM:       [[RVA_SYM:\$Lseh_lu_rva[0-9]+]]:
; ASM-NEXT:  .rva [[LU_TGT]]
; ASM:       addl [[RVA_REG:r[0-9]+]] = @ltoff([[RVA_SYM]]), r1 ;;
; ASM-NEXT:  ld8 [[RVA_REG]] = [[[RVA_REG]]]
; ASM:       ld4 [[RVA_REG]] = [[[RVA_REG]]]
; ASM-NOT:   _local_unwind
; ASM:       br.call.sptk.many b0 = .__jump_unwind ;;
; ASM:       .endp "?dtor$
entry:
  invoke void @may_throw()
          to label %done unwind label %inner.cleanup

inner.cleanup:
  %inner.cp = cleanuppad within none []
  invoke void @ext_fin(i32 1) [ "funclet"(token %inner.cp) ]
          to label %check unwind label %local.dispatch

check:
  %c = icmp ne i32 %cond, 0
  br i1 %c, label %bail, label %normal.fin

bail:
  invoke void @llvm.seh.localunwind()
          to label %unreach unwind label %local.dispatch

normal.fin:
  cleanupret from %inner.cp unwind label %local.dispatch

unreach:
  unreachable

local.dispatch:
  %cs = catchswitch within none [label %local.unwind] unwind label %outer.cleanup

local.unwind:
  %cp = catchpad within %cs [ptr @local_unwind_filter]
  catchret from %cp to label %resume

resume:
  call void @ext_fin(i32 2)
  ret void

outer.cleanup:
  %outer.cp = cleanuppad within none []
  call void @ext_fin(i32 2) [ "funclet"(token %outer.cp) ]
  cleanupret from %outer.cp unwind to caller

done:
  ret void
}

define void @seh_localunwind_large_frame() personality ptr @__C_specific_handler {
; ASM-LABEL: .proc .seh_localunwind_large_frame
; ASM:       .endp .seh_localunwind_large_frame
; ASM-LABEL: .proc "?dtor$
; ASM:       brl.call.sptk.few b7 = .__chkstk ;;
; ASM:       .fframe
; ASM:       .spill 16
; ASM:       .body
; ASM-DAG:   st8 [r{{[0-9]+}}] = r32
; ASM-DAG:   st8 [r{{[0-9]+}}] = r33
; ASM:       ld8 r{{[0-9]+}} = [r{{[0-9]+}}]
; ASM:       .rva
; ASM:       ld4 r{{[0-9]+}} = [r{{[0-9]+}}]
; ASM-NOT:   _local_unwind
; ASM:       br.call.sptk.many b0 = .__jump_unwind ;;
; ASM:       .endp "?dtor$
entry:
  %big = alloca [10000 x i8], align 16
  store volatile i8 1, ptr %big, align 16
  invoke void @may_throw()
          to label %done unwind label %cleanup

cleanup:
  %cp = cleanuppad within none []
  invoke void @llvm.seh.localunwind()
          to label %unreach unwind label %local.dispatch

unreach:
  unreachable

local.dispatch:
  %cs = catchswitch within none [label %local.unwind] unwind to caller

local.unwind:
  %pad = catchpad within %cs [ptr @local_unwind_filter]
  catchret from %pad to label %done

done:
  ret void
}

; OBJ:      Section ({{[0-9]+}}) .rdata {
; OBJ:        IMAGE_REL_IA64_DIR32NB .text
; OBJ:        IMAGE_REL_IA64_DIR32NB .text
; OBJ:      RuntimeFunction {
; OBJ:        Version: 3
; OBJ:        P7: spill_base(pspoff=8)
