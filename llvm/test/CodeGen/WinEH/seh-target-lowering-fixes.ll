; RUN: llc -mtriple=aarch64-pc-windows-msvc -O2 -verify-machineinstrs < %s | FileCheck %s --check-prefix=ARM64
; RUN: llc -mtriple=thumbv7-windows-msvc -O2 -verify-machineinstrs < %s | FileCheck %s --check-prefix=ARM32
; RUN: llc -mtriple=x86_64-pc-windows-msvc -O2 -verify-machineinstrs < %s | FileCheck %s --check-prefix=X64
; RUN: llc -mtriple=i686-pc-windows-msvc -O2 -verify-machineinstrs < %s | FileCheck %s --check-prefix=X86
; RUN: llc -mtriple=riscv64-pc-windows-msvc -O2 -verify-machineinstrs < %s | FileCheck %s --check-prefix=RV64

%struct.Unaligned12 = type { i64, i32 }

declare i32 @__CxxFrameHandler3(...)
declare void @may_throw()
declare void @use_ptr(ptr)
declare void @use_many(i32, i32, i32, i32, i32, i32, i32, i32, i32, i32)

@ti = external global ptr

; 1. Downward fixed CatchObj alignment when Size % Align != 0.
;    A 12-byte catch object with align 8 must be assigned a negative offset
;    whose base address is a multiple of 8 (i.e. aligned AFTER adding Size),
;    NOT -(alignTo(0, 8) + 12) = -12!
define i64 @catch_obj_downward_align() uwtable personality ptr @__CxxFrameHandler3 {
; ARM64-LABEL: $handlerMap$0$catch_obj_downward_align:
; ARM64:         .word 0                                 // Adjectives
; ARM64:         .word ti@IMGREL                         // Type
; ARM64-NOT:     .word -12
; ARM64:         .word {{(-16|-24|-32|-40|-48)}}         // CatchObjOffset
;
; ARM32-LABEL: $handlerMap$0$catch_obj_downward_align:
; ARM32:         .long 0                                 @ Adjectives
; ARM32:         .long ti(imgrel)                        @ Type
; ARM32-NOT:     .long -12
; ARM32-NOT:     .long -20
; ARM32-NOT:     .long -28
; ARM32:         .long -{{(16|24|32|40|48)}}             @ CatchObjOffset
;
; RV64-LABEL:  $handlerMap$0$catch_obj_downward_align:
; RV64:          .word 0                                 # Adjectives
; RV64:          .word ti@IMGREL                         # Type
; RV64-NOT:      .word -12
; RV64:          .word -{{(16|24|32|40|48)}}             # CatchObjOffset
entry:
  %e = alloca %struct.Unaligned12, align 8
  invoke void @may_throw()
          to label %done unwind label %catch.disp

catch.disp:
  %cs = catchswitch within none [label %catch] unwind to caller

catch:
  %cp = catchpad within %cs [ptr @ti, i32 0, ptr %e]
  %v = load i64, ptr %e, align 8
  catchret from %cp to label %ret.catch

ret.catch:
  ret i64 %v

done:
  ret i64 0
}

; 2. PEI SPAdj in a funclet when the parent has a dynamic alloca, and
;    32-bit x86 cdecl push sequences inside a funclet restoring ESP.
define void @funclet_call_with_parent_vla(i32 %n) uwtable personality ptr @__CxxFrameHandler3 {
; X64-LABEL: "?catch$2@?0?funclet_call_with_parent_vla@4HA":
; X64:         .seh_endprologue
; X64-NOT:     subq ${{[0-9]+}}, %rsp
; X64:         callq use_many
; X64-NOT:     addq ${{[0-9]+}}, %rsp
; X64:         .seh_startepilogue
;
; ARM64-LABEL: "?catch$2@?0?funclet_call_with_parent_vla@4HA":
; ARM64:         .seh_endprologue
; ARM64-NOT:     sub sp, sp,
; ARM64:         bl use_many
; ARM64:         .seh_startepilogue
;
; ARM32-LABEL: "?catch$2@?0?funclet_call_with_parent_vla@4HA":
; ARM32:         .seh_endprologue
; ARM32-NOT:     sub sp,
; ARM32:         bl use_many
; ARM32:         .seh_startepilogue
;
; X86-LABEL: "?catch$2@?0?funclet_call_with_parent_vla@4HA":
; X86:         pushl $10
; X86:         calll _use_many
; X86-NEXT:    addl $40, %esp
entry:
  %vla = alloca i8, i32 %n, align 16
  call void @use_ptr(ptr %vla)
  invoke void @may_throw()
          to label %done unwind label %catch.disp

catch.disp:
  %cs = catchswitch within none [label %catch] unwind to caller

catch:
  %cp = catchpad within %cs [ptr null, i32 64, ptr null]
  call void @use_many(i32 1, i32 2, i32 3, i32 4, i32 5, i32 6, i32 7, i32 8, i32 9, i32 10) [ "funclet"(token %cp) ]
  catchret from %cp to label %done

done:
  ret void
}
