; RUN: llc -mtriple=x86_64-pc-windows-msvc < %s | FileCheck %s

; X86FrameLowering::adjustFrameForMsvcCxxEh must align fixed Win64 C++ EH
; catch objects and UnwindHelp using -alignTo(|MinFixedObjOffset|, Align)
; rather than subtracting |MinFixedObjOffset| % Align (which misaligned any
; remainder other than 0 and Align/2).

%rtti.TypeDescriptor = type { ptr, ptr, [8 x i8] }
@"??_R0D@8" = linkonce_odr global %rtti.TypeDescriptor zeroinitializer
@"??_R0H@8" = linkonce_odr global %rtti.TypeDescriptor zeroinitializer
@"??_R0_J@8" = linkonce_odr global %rtti.TypeDescriptor zeroinitializer
@"??_R0?AUSse16@@@8" = linkonce_odr global %rtti.TypeDescriptor zeroinitializer

declare i32 @__CxxFrameHandler3(...)
declare void @may_throw()
declare void @use_i32(i32)
declare void @use_i64(i64)
declare void @use_v4i32(<4 x i32>)

define void @int_then_sse16() personality ptr @__CxxFrameHandler3 {
; With int (4B) followed by <4 x i32> (16B, align 16), the SSE16 catch slot
; must be 16-byte aligned relative to %rbp (e.g. -32(%rbp) or -48(%rbp), never
; -24(%rbp) or -40(%rbp)) so movdqa does not #GP.
; CHECK-LABEL: "?catch${{[0-9]+}}@?0?int_then_sse16@4HA":
; CHECK: mov{{(dqa|aps)}} -{{(16|32|48|64)}}(%rbp), %xmm0
entry:
  %i = alloca i32, align 4
  %v = alloca <4 x i32>, align 16
  invoke void @may_throw()
          to label %exit unwind label %catch.dispatch

catch.dispatch:
  %cs = catchswitch within none [label %catch.i, label %catch.v] unwind to caller

catch.i:
  %cp1 = catchpad within %cs [ptr @"??_R0H@8", i32 0, ptr %i]
  %iv = load i32, ptr %i, align 4
  call void @use_i32(i32 %iv) [ "funclet"(token %cp1) ]
  catchret from %cp1 to label %exit

catch.v:
  %cp2 = catchpad within %cs [ptr @"??_R0?AUSse16@@@8", i32 0, ptr %v]
  %vv = load <4 x i32>, ptr %v, align 16
  call void @use_v4i32(<4 x i32> %vv) [ "funclet"(token %cp2) ]
  catchret from %cp2 to label %exit

exit:
  ret void
}

define void @char_then_i64() personality ptr @__CxxFrameHandler3 {
; With char (1B) followed by i64 (8B, align 8), both the i64 CatchObj and the
; 8-byte UnwindHelp slot must be 8-byte aligned.
; CHECK-LABEL: char_then_i64:
; CHECK: movq $-2, -{{(8|16|24|32)}}(%rbp)
; CHECK-LABEL: $cppxdata$char_then_i64:
; CHECK: .long {{[0-9]*[08]}} # UnwindHelp
; CHECK-LABEL: $handlerMap$0$char_then_i64:
; CHECK: .long {{[0-9]+}} # CatchObjOffset
; CHECK: .long {{([0-9]*[08])}} # CatchObjOffset
entry:
  %c = alloca i8, align 1
  %ll = alloca i64, align 8
  invoke void @may_throw()
          to label %exit unwind label %catch.dispatch

catch.dispatch:
  %cs = catchswitch within none [label %catch.c, label %catch.ll] unwind to caller

catch.c:
  %cp1 = catchpad within %cs [ptr @"??_R0D@8", i32 0, ptr %c]
  %cv = load i8, ptr %c, align 1
  %ce = sext i8 %cv to i32
  call void @use_i32(i32 %ce) [ "funclet"(token %cp1) ]
  catchret from %cp1 to label %exit

catch.ll:
  %cp2 = catchpad within %cs [ptr @"??_R0_J@8", i32 0, ptr %ll]
  %llv = load i64, ptr %ll, align 8
  call void @use_i64(i64 %llv) [ "funclet"(token %cp2) ]
  catchret from %cp2 to label %exit

exit:
  ret void
}
