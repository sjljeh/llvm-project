; RUN: llc -mtriple=riscv64-pc-windows-msvc -verify-machineinstrs -filetype=asm %s -o %t.s
; RUN: FileCheck %s --check-prefix=ASM < %t.s
; RUN: llc -mtriple=riscv64-pc-windows-msvc -verify-machineinstrs -filetype=obj %s -o %t.direct.obj
; RUN: llvm-readobj --unwind %t.direct.obj | FileCheck %s --check-prefix=UNWIND
; RUN: llvm-mc -triple=riscv64-pc-windows-msvc -filetype=obj %t.s -o %t.roundtrip.obj
; RUN: llvm-readobj --unwind %t.roundtrip.obj | FileCheck %s --check-prefix=UNWIND

%rtti.TypeDescriptor2 = type { ptr, ptr, [3 x i8] }

$"??_R0H@8" = comdat any
@"??_R0H@8" = linkonce_odr global %rtti.TypeDescriptor2 { ptr null, ptr null, [3 x i8] c".H\00" }, comdat

declare i32 @__CxxFrameHandler4(...)
declare void @may_throw(ptr)
declare void @dtor(ptr)
declare void @use_i32(i32)

; 1. C++ FH4 try / catch / cleanup with large parent local buffer (2048 B).
;    Both cleanup and catch funclets must use minimal funclet stack frames
;    (never duplicating the 2048 B parent buffer), use pre-restored fp (s0),
;    and catchret must return the continuation PC in a0.
define i32 @cxx_try_catch_cleanup() personality ptr @__CxxFrameHandler4 {
entry:
  %big = alloca [2048 x i8], align 16
  %val = alloca i32, align 4
  %caught = alloca i32, align 4
  store i32 7, ptr %val, align 4
  invoke void @may_throw(ptr %big)
      to label %invoke.cont unwind label %ehcleanup

invoke.cont:
  call void @dtor(ptr %val)
  br label %return

ehcleanup:
  %clean = cleanuppad within none []
  call void @dtor(ptr %val) [ "funclet"(token %clean) ]
  cleanupret from %clean unwind label %catch.dispatch

catch.dispatch:
  %cs = catchswitch within none [label %catch] unwind to caller

catch:
  %cp = catchpad within %cs [ptr @"??_R0H@8", i32 0, ptr %caught]
  %c = load i32, ptr %caught, align 4
  call void @use_i32(i32 %c) [ "funclet"(token %cp) ]
  catchret from %cp to label %return

return:
  %r = load i32, ptr %val, align 4
  ret i32 %r
}

; 2. C++ FH4 with /EHa async EH attribute ("eh-asynch").
define void @cxx_eha_async() #0 personality ptr @__CxxFrameHandler4 {
entry:
  %obj = alloca i32, align 4
  store i32 1, ptr %obj, align 4
  invoke void @may_throw(ptr %obj)
      to label %done unwind label %ehcleanup

done:
  call void @dtor(ptr %obj)
  ret void

ehcleanup:
  %clean = cleanuppad within none []
  call void @dtor(ptr %obj) [ "funclet"(token %clean) ]
  cleanupret from %clean unwind to caller
}

; 3. C++ FH4 + /GS (sspstrong) -> __GSHandlerCheck_EH4.
define void @cxx_fh4_gs() sspstrong personality ptr @__CxxFrameHandler4 {
entry:
  %buf = alloca [64 x i8], align 16
  invoke void @may_throw(ptr %buf)
      to label %done unwind label %catch.dispatch

catch.dispatch:
  %cs = catchswitch within none [label %catch] unwind to caller

catch:
  %cp = catchpad within %cs [ptr null, i32 64, ptr null]
  call void @use_i32(i32 99) [ "funclet"(token %cp) ]
  catchret from %cp to label %done

done:
  ret void
}

attributes #0 = { "async-exceptions" }

; ASM-LABEL: cxx_try_catch_cleanup:
; ASM:         .seh_proc cxx_try_catch_cleanup
; ASM:         .seh_handler __CxxFrameHandler4, @unwind, @except
; ASM:         .seh_handlerdata
; ASM:         .word $cppxdata$cxx_try_catch_cleanup@IMGREL
; Cleanup funclet: minimal stack frame, no __chkstk, preserves parent fp.
; ASM-LABEL: "?dtor${{[0-9]+}}@?0?cxx_try_catch_cleanup@4HA":
; ASM:         .seh_proc "?dtor${{[0-9]+}}@?0?cxx_try_catch_cleanup@4HA"
; ASM-NOT:     __chkstk
; ASM:         .seh_stackalloc_c 16
; ASM:         .seh_endprologue
; ASM:         call dtor
; ASM:         .seh_endfunclet
; Catch funclet: minimal stack frame, returns continuation address in a0.
; ASM-LABEL: "?catch${{[0-9]+}}@?0?cxx_try_catch_cleanup@4HA":
; ASM:         .seh_proc "?catch${{[0-9]+}}@?0?cxx_try_catch_cleanup@4HA"
; ASM-NOT:     __chkstk
; ASM:         .seh_stackalloc_c 16
; ASM:         .seh_endprologue
; ASM:         call use_i32
; ASM:         auipc a0, %pcrel_hi(.LBB0_
; ASM:         addi a0, a0, %pcrel_lo(
; ASM:         .seh_startepilogue
; ASM:         .seh_endfunclet
; ASM: $cppxdata$cxx_try_catch_cleanup:
; ASM: $stateUnwindMap$cxx_try_catch_cleanup:
; ASM: $tryMap$cxx_try_catch_cleanup:
; ASM: $handlerMap$0$cxx_try_catch_cleanup:
; ASM: $ip2state$cxx_try_catch_cleanup:

; ASM-LABEL: cxx_eha_async:
; ASM:         .seh_proc cxx_eha_async
; ASM:         .seh_handler __CxxFrameHandler4, @unwind
; ASM:         .seh_handlerdata
; ASM:         .word $cppxdata$cxx_eha_async@IMGREL
; ASM: $cppxdata$cxx_eha_async:
; ASM: $ip2state$cxx_eha_async:

; ASM-LABEL: cxx_fh4_gs:
; ASM:         .seh_proc cxx_fh4_gs
; ASM:         .seh_handler __GSHandlerCheck_EH4, @unwind, @except
; ASM:         .seh_handlerdata
; ASM:         .word $cppxdata$cxx_fh4_gs@IMGREL
; ASM: $cppxdata$cxx_fh4_gs:

; UNWIND: UnwindInformation [
; UNWIND:   ExceptionTable [
; UNWIND:     Routine: __CxxFrameHandler4
; UNWIND:     FuncInfo: $cppxdata$cxx_try_catch_cleanup
; UNWIND:     Routine: __CxxFrameHandler4
; UNWIND:     FuncInfo: $cppxdata$cxx_eha_async
; UNWIND:     Routine: __GSHandlerCheck_EH4
; UNWIND:   ]
; UNWIND: ]
