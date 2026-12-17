; REQUIRES: powerpc-registered-target
; RUN: llc -mtriple=powerpcle-pc-windows-msvc -O2 -ppc-asm-full-reg-names < %s | FileCheck %s
; RUN: llc -mtriple=powerpcle-pc-windows-msvc -O2 -filetype=obj < %s | llvm-readobj -r -u - | FileCheck %s --check-prefix=OBJ

declare i32 @__CxxFrameHandler(...)
declare i32 @__C_specific_handler(...)
declare void @may_throw()
declare void @dtor(ptr)

; Verify:
;  1) EH parent prologue saves r2 (TOC) at 8(r1) before stwu.
;  2) C++ catch funclet prologue saves incoming r2 (parent establisher frame)
;     at 8(r1) before stwu.
;  3) Catch funclet .pdata carries __CxxFrameHandler and the parent's FuncInfo
;     (not 0/0), while cleanup funclet .pdata has 0/0.
;  4) Parent FuncInfo is 28 bytes (7 dwords) and HandlerType is 16 bytes.
;
; CHECK-LABEL: ..test_cxx_catch_and_cleanup:
; CHECK:       .seh_handler __CxxFrameHandler, @unwind, @except
; CHECK:       stw r2, 8(r1)
; CHECK:       stwu r1,
; CHECK:       .seh_handlerdata
; CHECK:       $cppxdata$test_cxx_catch_and_cleanup:
; CHECK-NEXT:  .long 429065504
; CHECK-NEXT:  .long 3
; CHECK-NEXT:  .long $stateUnwindMap$test_cxx_catch_and_cleanup
; CHECK-NEXT:  .long 1
; CHECK-NEXT:  .long $tryMap$test_cxx_catch_and_cleanup
; CHECK-NEXT:  .long
; CHECK-NEXT:  .long $ip2state$test_cxx_catch_and_cleanup
;
; Cleanup funclet has no handler:
; CHECK-LABEL: "?dtor${{[0-9]+}}@?0?test_cxx_catch_and_cleanup@4HA":
; CHECK-NOT:   .seh_handler
; CHECK:       .seh_endproc
;
; Catch funclet saves incoming r2 at 8(r1) and carries __CxxFrameHandler:
; CHECK-LABEL: "?catch${{[0-9]+}}@?0?test_cxx_catch_and_cleanup@4HA":
; CHECK:       .seh_handler __CxxFrameHandler, @unwind, @except
; CHECK:       stw r2, 8(r1)
; CHECK:       stwu r1,
; CHECK:       .seh_endproc
;
; OBJ: UnwindInformation [
; OBJ:   RuntimeFunction {
; OBJ:     BeginAddress: .text
; OBJ:     ExceptionHandler: __CxxFrameHandler
; OBJ:     HandlerData: $cppxdata$test_cxx_catch_and_cleanup
; OBJ:   }
; OBJ:   RuntimeFunction {
; OBJ:     ExceptionHandler: 0x0
; OBJ:     HandlerData: 0x0
; OBJ:   }
; OBJ:   RuntimeFunction {
; OBJ:     ExceptionHandler: __CxxFrameHandler
; OBJ:     HandlerData: $cppxdata$test_cxx_catch_and_cleanup
; OBJ:   }
; OBJ:   RuntimeFunction {
; OBJ:     ExceptionHandler: __C_specific_handler
; OBJ:     HandlerData: .xdata +0x{{[0-9A-Fa-f]+}}
; OBJ:   }
; OBJ: ]

define i32 @test_cxx_catch_and_cleanup() personality ptr @__CxxFrameHandler {
entry:
  %obj = alloca i32, align 4
  store i32 7, ptr %obj, align 4
  invoke void @may_throw()
          to label %normal unwind label %ehcleanup

normal:
  call void @dtor(ptr %obj)
  ret i32 0

ehcleanup:
  %cp = cleanuppad within none []
  call void @dtor(ptr %obj) [ "funclet"(token %cp) ]
  cleanupret from %cp unwind label %catch.dispatch

catch.dispatch:
  %cs = catchswitch within none [label %catch] unwind to caller

catch:
  %pad = catchpad within %cs [ptr null, i32 64, ptr null]
  catchret from %pad to label %caught

caught:
  ret i32 1
}

; Verify SEH catch-all (catch ptr null) synthesizes a PowerPC leaf filter
; (li r3, 1; blr) instead of emitting literal 1 in SCOPE_TABLE.HandlerAddress.
;
; CHECK-LABEL: ..test_seh_catchall:
; CHECK:       .seh_handler __C_specific_handler, @unwind, @except
; CHECK:       stw r2, 8(r1)
; CHECK:       stwu r1,
; CHECK:       .seh_handlerdata
; CHECK:       .long (.Llsda_end0-.Llsda_begin0)/16 # Number of call sites
; CHECK-NEXT:  .Llsda_begin0:
; CHECK-NEXT:  .long .Ltmp
; CHECK-NEXT:  .long .Ltmp
; CHECK-NEXT:  .long .Lseh_catch_all_filter0
; CHECK-NEXT:  .long .LBB
; CHECK:       .Lseh_catch_all_filter0:
; CHECK-NEXT:  .long 945815553
; CHECK-NEXT:  .long 1317011488

define i32 @test_seh_catchall() personality ptr @__C_specific_handler {
entry:
  invoke void @may_throw()
          to label %done unwind label %catch.dispatch

catch.dispatch:
  %cs = catchswitch within none [label %except] unwind to caller

except:
  %pad = catchpad within %cs [ptr null]
  catchret from %pad to label %done

done:
  ret i32 0
}
