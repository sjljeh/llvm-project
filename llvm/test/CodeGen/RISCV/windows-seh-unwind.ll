; RUN: llc -mtriple=riscv64-pc-windows-msvc -verify-machineinstrs -filetype=obj %s -o %t.direct.obj
; RUN: llvm-readobj --unwind %t.direct.obj | FileCheck %s --check-prefix=UNWIND
; RUN: llc -mtriple=riscv64-pc-windows-msvc -verify-machineinstrs -filetype=asm %s -o %t.s
; RUN: llvm-mc -triple=riscv64-pc-windows-msvc -mattr=+c,+d,+zicfiss,+zcmop -filetype=obj %t.s -o %t.roundtrip.obj
; RUN: llvm-readobj --unwind %t.roundtrip.obj | FileCheck %s --check-prefix=UNWIND

declare i64 @callee(i64)
declare void @use_ptr(ptr)
declare void @tail_target()

; 1. Small canonical function with CSRs + FP -> Packed .pdata (Flag=1, CR=3).
define i64 @small_packed_fn(i64 %a, i64 %b) "frame-pointer"="all" {
  %x = call i64 @callee(i64 %a)
  %y = call i64 @callee(i64 %b)
  %sum = add i64 %x, %y
  ret i64 %sum
}

; 2. Large Split-SP __chkstk function -> Unpacked .xdata with ALLOC_CHKSTK + shared epilog.
define void @large_split_sp_fn() "frame-pointer"="all" {
  %buf = alloca [8192 x i8], align 16
  call void @use_ptr(ptr %buf)
  ret void
}

; 3. Dynamic alloca + 64-byte stack realignment -> ADD_FP + s1 base pointer.
define void @dynamic_alloca_realigned_fn(i64 %n) {
  %aligned = alloca [16 x i32], align 64
  %dyn = alloca i8, i64 %n, align 16
  call void @use_ptr(ptr %aligned)
  call void @use_ptr(ptr %dyn)
  ret void
}

; 4. Multi-epilog function (normal ret + tail call) -> EpilogueScopes >= 2.
define void @multi_epilog_fn(i1 %cond) {
entry:
  %buf = alloca [32 x i8], align 16
  call void @use_ptr(ptr %buf)
  br i1 %cond, label %early, label %late
early:
  tail call void @tail_target()
  ret void
late:
  call void @use_ptr(ptr %buf)
  ret void
}

; 5. Zicfiss chained function -> Packed .pdata with CR=2 (ChainedZicfiss).
define void @zicfiss_packed_fn() #0 {
  call void @use_ptr(ptr null)
  ret void
}

; 6. Stack protector (/GS) -> Unpacked .xdata with __GSHandlerCheck.
define void @gs_stack_protector_fn() sspstrong {
  %buf = alloca [64 x i8], align 16
  call void @use_ptr(ptr %buf)
  ret void
}

attributes #0 = { "frame-pointer"="all" "target-features"="+zicfiss,+zcmop" "hw-shadow-stack" }

; UNWIND: UnwindInformation [
; UNWIND:   ExceptionTable [
; 1. small_packed_fn
; UNWIND:     RuntimeFunction {
; UNWIND:       Flag: 1
; UNWIND:       Fragment: No
; UNWIND:       CR: 3 (Chained)
; UNWIND:     }
; 2. large_split_sp_fn
; UNWIND:     RuntimeFunction {
; UNWIND:       ExceptionData {
; UNWIND:         EpiloguePacked: Yes
; UNWIND:         Prologue [
; UNWIND:           ALLOC_CHKSTK
; UNWIND:           SET_FP_C
; UNWIND:           SAVE_REG_C ra,
; UNWIND:           SAVE_REG_C fp,
; UNWIND:           ALLOC_S_C
; UNWIND:           END_RET_C
; UNWIND:         ]
; UNWIND:       }
; UNWIND:     }
; 3. dynamic_alloca_realigned_fn
; UNWIND:     RuntimeFunction {
; UNWIND:       ExceptionData {
; UNWIND:         Prologue [
; UNWIND:           ADD_FP
; UNWIND:           SAVE_REG_C ra,
; UNWIND:           SAVE_REG_C fp,
; UNWIND:         ]
; UNWIND:       }
; UNWIND:     }
; 4. multi_epilog_fn
; UNWIND:     RuntimeFunction {
; UNWIND:       ExceptionData {
; UNWIND:         EpiloguePacked: No
; UNWIND:         EpilogueScopes: 2
; UNWIND:       }
; UNWIND:     }
; 5. zicfiss_packed_fn
; UNWIND:     RuntimeFunction {
; UNWIND:       Flag: 1
; UNWIND:       Fragment: No
; UNWIND:       CR: 2 (ChainedZicfiss)
; UNWIND:       FrameSize: 16
; UNWIND:     }
; 6. gs_stack_protector_fn
; UNWIND:     RuntimeFunction {
; UNWIND:       ExceptionData {
; UNWIND:         ExceptionData: Yes
; UNWIND:         ExceptionHandler {
; UNWIND:           Routine: __GSHandlerCheck
; UNWIND:         }
; UNWIND:       }
; UNWIND:     }
; UNWIND:   ]
; UNWIND: ]
