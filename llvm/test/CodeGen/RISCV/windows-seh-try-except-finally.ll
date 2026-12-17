; RUN: llc -mtriple=riscv64-pc-windows-msvc -verify-machineinstrs -filetype=asm %s -o %t.s
; RUN: FileCheck %s --check-prefix=ASM < %t.s
; RUN: llc -mtriple=riscv64-pc-windows-msvc -verify-machineinstrs -filetype=obj %s -o %t.direct.obj
; RUN: llvm-readobj --unwind %t.direct.obj | FileCheck %s --check-prefix=UNWIND
; RUN: llvm-mc -triple=riscv64-pc-windows-msvc -filetype=obj %t.s -o %t.roundtrip.obj
; RUN: llvm-readobj --unwind %t.roundtrip.obj | FileCheck %s --check-prefix=UNWIND

declare i32 @__C_specific_handler(...)
declare void @may_throw()
declare void @use_i32(i32)
declare void @use_ptr(ptr)
declare void @llvm.localescape(...)
declare ptr @llvm.localrecover(ptr, ptr, i32)
declare ptr @llvm.eh.recoverfp(ptr, ptr)

; 1. SEH __try / __except filter: a0 = PEXCEPTION_POINTERS, a1 = EstablisherFrame (CFA).
define internal i32 @seh_filter(ptr %exc_ptrs, ptr %est_frame) {
entry:
  %fp = call ptr @llvm.eh.recoverfp(ptr @try_except_fn, ptr %est_frame)
  %x_ptr = call ptr @llvm.localrecover(ptr @try_except_fn, ptr %fp, i32 0)
  %val = load i32, ptr %x_ptr, align 4
  %nz = icmp ne ptr %exc_ptrs, null
  %ext = zext i1 %nz to i32
  %res = add i32 %val, %ext
  ret i32 %res
}

define i32 @try_except_fn(i32 %in) personality ptr @__C_specific_handler {
entry:
  %x = alloca i32, align 4
  store i32 %in, ptr %x, align 4
  call void (...) @llvm.localescape(ptr %x)
  invoke void @may_throw()
      to label %done unwind label %catch.dispatch

catch.dispatch:
  %cs = catchswitch within none [label %except.body] unwind to caller

except.body:
  %cp = catchpad within %cs [ptr @seh_filter]
  catchret from %cp to label %done

done:
  %out = load i32, ptr %x, align 4
  ret i32 %out
}

; 2. SEH __try / __finally cleanup funclet with large parent local buffer (2048 B):
;    funclet must use minimal funclet stack frame and recover parent fp from a1.
define void @try_finally_fn() personality ptr @__C_specific_handler {
entry:
  %big = alloca [2048 x i8], align 16
  %flag = alloca i32, align 4
  store i32 42, ptr %flag, align 4
  invoke void @use_ptr(ptr %big)
      to label %normal unwind label %finally.pad

normal:
  %v0 = load i32, ptr %flag, align 4
  call void @use_i32(i32 %v0)
  ret void

finally.pad:
  %cp = cleanuppad within none []
  %v1 = load i32, ptr %flag, align 4
  call void @use_i32(i32 %v1) [ "funclet"(token %cp) ]
  cleanupret from %cp unwind to caller
}

; 3. SEH + /GS (sspstrong) -> __GSHandlerCheck_SEH.
define void @try_except_gs_fn() sspstrong personality ptr @__C_specific_handler {
entry:
  %buf = alloca [64 x i8], align 16
  invoke void @use_ptr(ptr %buf)
      to label %done unwind label %catch.dispatch

catch.dispatch:
  %cs = catchswitch within none [label %except.body] unwind to caller

except.body:
  %cp = catchpad within %cs [ptr null]
  catchret from %cp to label %done

done:
  ret void
}

; ASM-LABEL: seh_filter:
; ASM:         .Ltry_except_fn$parent_frame_offset
; ASM:         .Ltry_except_fn$parent_frame_align_mask
; ASM:         .Ltry_except_fn$frame_escape_0

; ASM-LABEL: try_except_fn:
; ASM:         .seh_proc try_except_fn
; ASM:         .seh_handler __C_specific_handler, @unwind, @except
; ASM:         .seh_handlerdata
; ASM:         .word (.Llsda_end0-.Llsda_begin0)/16
; ASM:         .word seh_filter@IMGREL

; ASM-LABEL: try_finally_fn:
; ASM:         .seh_proc try_finally_fn
; ASM:         .seh_handler __C_specific_handler, @unwind, @except
; ASM-LABEL: "?dtor$2@?0?try_finally_fn@4HA":
; ASM:         .seh_proc "?dtor$2@?0?try_finally_fn@4HA"
; Verify minimal funclet frame (small stack alloc, NOT 2048+ bytes!)
; ASM-NOT:     __chkstk
; ASM:         .seh_stackalloc_c 16
; ASM:         sd s0, 0(sp)
; ASM:         sd ra, 8(sp)
; ASM:         .seh_endprologue
; Verify parent fp recovered from a1 (EstablisherFrame)
; ASM:         addi s0, a1, -16
; ASM:         call use_i32
; ASM:         .seh_startepilogue
; ASM:         ld ra, 8(sp)
; ASM:         ld s0, 0(sp)
; ASM:         addi sp, sp, 16
; ASM:         ret
; ASM:         .seh_endfunclet

; ASM-LABEL: try_except_gs_fn:
; ASM:         .seh_proc try_except_gs_fn
; ASM:         .seh_handler __GSHandlerCheck_SEH, @unwind, @except

; UNWIND: UnwindInformation [
; UNWIND:   ExceptionTable [
; UNWIND:     Routine: __C_specific_handler
; UNWIND:     ScopeTable {
; UNWIND:       Count: 1
; UNWIND:       HandlerAddress: seh_filter
; UNWIND:     }
; UNWIND:     Routine: __C_specific_handler
; UNWIND:     ScopeTable {
; UNWIND:       Count: 1
; UNWIND:     }
; UNWIND:     Routine: __GSHandlerCheck_SEH
; UNWIND:   ]
; UNWIND: ]
