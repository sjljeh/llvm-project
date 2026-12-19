; RUN: llc -mtriple=i686-pc-windows-msvc -verify-machineinstrs < %s | FileCheck %s

%rtti.TypeDescriptor2 = type { ptr, ptr, [3 x i8] }
@"??_7type_info@@6B@" = external constant ptr
@"??_R0H@8" = linkonce_odr global %rtti.TypeDescriptor2 { ptr @"??_7type_info@@6B@", ptr null, [3 x i8] c".H\00" }

declare i32 @__CxxFrameHandler(...)
declare void @may_throw()
declare i32 @use_int(i32)

; Legacy pre-MSVC 2005 x86 C++ EH uses __CxxFrameHandler with MagicNumber
; 0x19930520 (429065504) and a 28-byte FuncInfo (no ESTypeList / EHFlags).
; Also exercise a live value produced by a call inside a catch funclet and used
; after CATCHRET under -verify-machineinstrs (RestoreMBB is marked isEHPad).
define i32 @legacy_catch_realign_live() personality ptr @__CxxFrameHandler {
entry:
  %arr = alloca [8 x i32], align 32
  %e = alloca i32, align 4
  store i32 17, ptr %arr, align 32
  invoke void @may_throw()
          to label %cont unwind label %catch.dispatch

catch.dispatch:
  %cs = catchswitch within none [label %catch] unwind to caller

catch:
  %cp = catchpad within %cs [ptr @"??_R0H@8", i32 0, ptr %e]
  %ev = load i32, ptr %e, align 4
  %cv = call i32 @use_int(i32 %ev) [ "funclet"(token %cp) ]
  catchret from %cp to label %merge

cont:
  %av = load i32, ptr %arr, align 32
  br label %merge

merge:
  %res = phi i32 [ %av, %cont ], [ %cv, %catch ]
  %a0 = load i32, ptr %arr, align 32
  %sum = add i32 %res, %a0
  ret i32 %sum
}

; CHECK-LABEL: _legacy_catch_realign_live:
; CHECK:       movl $___ehhandler$legacy_catch_realign_live,
; CHECK-LABEL: L__ehtable$legacy_catch_realign_live:
; CHECK-NEXT:  .long 429065504 # MagicNumber
; CHECK-NEXT:  .long 2 # MaxState
; CHECK-NEXT:  .long $stateUnwindMap$legacy_catch_realign_live # UnwindMap
; CHECK-NEXT:  .long 1 # NumTryBlocks
; CHECK-NEXT:  .long $tryMap$legacy_catch_realign_live # TryBlockMap
; CHECK-NEXT:  .long 0 # IPMapEntries
; CHECK-NEXT:  .long 0 # IPToStateXData
; CHECK-NEXT:  $stateUnwindMap$legacy_catch_realign_live:
; CHECK-NOT:   ESTypeList
; CHECK-NOT:   EHFlags

; Legacy 0x19930520 FuncInfo has no EHFlags field, so a funclet-free function
; carrying msvc-cxx-eh-noexcept with @__CxxFrameHandler must not emit a
; registration node or empty LSDA.
define void @legacy_noexcept_no_funclets() "msvc-cxx-eh-noexcept" personality ptr @__CxxFrameHandler {
entry:
  call void @may_throw()
  ret void
}

; CHECK-LABEL: _legacy_noexcept_no_funclets:
; CHECK-NOT:   %fs:0
; CHECK-NOT:   L__ehtable$legacy_noexcept_no_funclets
; CHECK:       calll _may_throw
; CHECK:       retl
; CHECK-LABEL: ___ehhandler$legacy_catch_realign_live:
; CHECK:       movl $L__ehtable$legacy_catch_realign_live, %eax
; CHECK-NEXT:  jmp ___CxxFrameHandler
