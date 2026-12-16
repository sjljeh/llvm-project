; RUN: llc -mtriple=x86_64-pc-windows-msvc < %s | FileCheck %s --check-prefix=X64
; RUN: llc -mtriple=aarch64-pc-windows-msvc < %s | FileCheck %s --check-prefix=ARM64
; RUN: llc -mtriple=arm64ec-pc-windows-msvc < %s | FileCheck %s --check-prefix=ARM64EC
; RUN: llc -mtriple=thumbv7a-pc-windows-msvc < %s | FileCheck %s --check-prefix=ARM32

; Verify two async-EH SEH bugs:
; 1. When a block-level async-EH range (outer state 0) encloses an inner
;    synchronous invoke (inner state 1), InvokeStateChangeIterator must split
;    the outer range around the inner invoke into strictly disjoint ranges
;    instead of emitting an overlapping [OuterStart..OuterEnd] entry before
;    [InnerStart..InnerEnd] (which dropped inner cleanups or ran __finally twice).
; 2. calculateSEHStateForAsynchEH must recognize @llvm.seh.scope.begin /
;    @llvm.seh.scope.end (used for __attribute__((cleanup)) under /EHa) so a
;    direct faulting store inside the cleanup scope gets the inner state.

declare i32 @__C_specific_handler(...)
declare void @llvm.seh.try.begin()
declare void @llvm.seh.try.end()
declare void @llvm.seh.scope.begin()
declare void @llvm.seh.scope.end()
declare i32 @do_av(ptr)
declare void @do_clean(ptr)
declare void @do_fin()

define dso_local i32 @nested_cleanup_in_finally(ptr %p) personality ptr @__C_specific_handler {
entry:
  %a = alloca i32, align 4
  store i32 7, ptr %a, align 4
  invoke void @llvm.seh.try.begin()
          to label %try.body unwind label %ehcleanup.fin

try.body:
  ; Faultable store in outer State 0 BEFORE inner State 1 invoke.
  store volatile i32 1, ptr %p, align 4
  %rv = invoke i32 @do_av(ptr null)
          to label %after.call unwind label %ehcleanup.cln

after.call:
  ; Faultable store in outer State 0 AFTER inner State 1 invoke.
  store volatile i32 %rv, ptr %p, align 4
  invoke void @llvm.seh.try.end()
          to label %try.end unwind label %ehcleanup.fin

try.end:
  call void @do_fin()
  ret i32 %rv

ehcleanup.cln:
  %cp.cln = cleanuppad within none []
  call void @do_clean(ptr %a) [ "funclet"(token %cp.cln) ]
  cleanupret from %cp.cln unwind label %ehcleanup.fin

ehcleanup.fin:
  %cp.fin = cleanuppad within none []
  call void @do_fin() [ "funclet"(token %cp.fin) ]
  cleanupret from %cp.fin unwind to caller
}

define dso_local i32 @hwav_in_cleanup_scope(ptr %p) personality ptr @__C_specific_handler {
entry:
  %y = alloca i32, align 4
  store i32 50, ptr %y, align 4
  invoke void @llvm.seh.try.begin()
          to label %in.try unwind label %catch.dispatch

in.try:
  invoke void @llvm.seh.scope.begin()
          to label %in.scope unwind label %ehcleanup.y

in.scope:
  ; Direct HW AV inside seh.scope.begin..seh.scope.end with no calls: must be
  ; covered by ehcleanup.y BEFORE catch.dispatch.
  store volatile i32 1, ptr %p, align 4
  invoke void @llvm.seh.scope.end()
          to label %out.scope unwind label %ehcleanup.y

out.scope:
  call void @do_clean(ptr %y)
  invoke void @llvm.seh.try.end()
          to label %done unwind label %catch.dispatch

ehcleanup.y:
  %cp = cleanuppad within none []
  call void @do_clean(ptr %y) [ "funclet"(token %cp) ]
  cleanupret from %cp unwind label %catch.dispatch

catch.dispatch:
  %cs = catchswitch within none [label %catch] unwind to caller

catch:
  %catchp = catchpad within %cs [ptr null]
  catchret from %catchp to label %caught

caught:
  ret i32 100

done:
  ret i32 0
}

; Test 1: outer State 0 splits at INNER_START so [OUTER_START..INNER_START] ->
; fin is strictly disjoint from [INNER_START..INNER_END] -> cln then fin.
; X64-LABEL: nested_cleanup_in_finally:
; X64:       .seh_handlerdata
; X64:       .long (.Llsda_end0-.Llsda_begin0)/16
; X64-NEXT:  .Llsda_begin0:
; X64-NEXT:  .long [[OUTER_START:\.Ltmp[0-9]+]]@IMGREL # LabelStart
; X64-NEXT:  .long [[INNER_START:\.Ltmp[0-9]+]]@IMGREL # LabelEnd
; X64-NEXT:  .long "[[FIN:\?dtor\$[0-9]+@[^"]+]]"@IMGREL # FinallyFunclet
; X64-NEXT:  .long 0
; X64-NEXT:  .long [[INNER_START]]@IMGREL # LabelStart
; X64-NEXT:  .long [[INNER_END:\.Ltmp[0-9]+]]@IMGREL # LabelEnd
; X64-NEXT:  .long "{{[^"]*}}?dtor${{[^"]*}}"@IMGREL # FinallyFunclet
; X64-NEXT:  .long 0
; X64-NEXT:  .long [[INNER_START]]@IMGREL # LabelStart
; X64-NEXT:  .long [[INNER_END]]@IMGREL # LabelEnd
; X64-NEXT:  .long "[[FIN]]"@IMGREL # FinallyFunclet
; X64-NEXT:  .long 0
; X64-NEXT:  .long {{(\.Ltmp[0-9]+)}}@IMGREL # LabelStart
; X64-NEXT:  .long {{(\.Ltmp[0-9]+)}}@IMGREL # LabelEnd
; X64-NEXT:  .long "[[FIN]]"@IMGREL # FinallyFunclet
; X64-NEXT:  .long 0
; X64-NEXT:  .Llsda_end0:

; Test 2: direct HW AV inside seh.scope.begin..end has cleanup entry BEFORE CatchAll.
; X64-LABEL: hwav_in_cleanup_scope:
; X64:       .seh_handlerdata
; X64:       .Llsda_begin1:
; X64-NEXT:  .long [[S_START:\.Ltmp[0-9]+]]@IMGREL # LabelStart
; X64-NEXT:  .long [[S_END:\.Ltmp[0-9]+]]@IMGREL # LabelEnd
; X64-NEXT:  .long "{{[^"]*}}?dtor${{[^"]*}}"@IMGREL # FinallyFunclet
; X64-NEXT:  .long 0
; X64-NEXT:  .long [[S_START]]@IMGREL # LabelStart
; X64-NEXT:  .long [[S_END]]@IMGREL # LabelEnd
; X64-NEXT:  .long 1 # CatchAll

; ARM64-LABEL: nested_cleanup_in_finally:
; ARM64:       .Llsda_begin0:
; ARM64-NEXT:  .word [[A64_S0:\.Ltmp[0-9]+]]@IMGREL
; ARM64-NEXT:  .word [[A64_S1:\.Ltmp[0-9]+]]@IMGREL
; ARM64-NEXT:  .word "[[A64_FIN:\?dtor\$[0-9]+@[^"]+]]"@IMGREL
; ARM64-NEXT:  .word 0
; ARM64-NEXT:  .word [[A64_S1]]@IMGREL
; ARM64-NEXT:  .word [[A64_S2:\.Ltmp[0-9]+]]@IMGREL
; ARM64-NEXT:  .word "{{[^"]*}}?dtor${{[^"]*}}"@IMGREL
; ARM64-NEXT:  .word 0
; ARM64-NEXT:  .word [[A64_S1]]@IMGREL
; ARM64-NEXT:  .word [[A64_S2]]@IMGREL
; ARM64-NEXT:  .word "[[A64_FIN]]"@IMGREL
; ARM64-LABEL: hwav_in_cleanup_scope:
; ARM64:       .Llsda_begin1:
; ARM64-NEXT:  .word [[A64_H0:\.Ltmp[0-9]+]]@IMGREL
; ARM64-NEXT:  .word [[A64_H1:\.Ltmp[0-9]+]]@IMGREL
; ARM64-NEXT:  .word "{{[^"]*}}?dtor${{[^"]*}}"@IMGREL
; ARM64-NEXT:  .word 0
; ARM64-NEXT:  .word [[A64_H0]]@IMGREL
; ARM64-NEXT:  .word [[A64_H1]]@IMGREL
; ARM64-NEXT:  .word 1

; ARM64EC-LABEL: "#nested_cleanup_in_finally":
; ARM64EC:       .Llsda_begin0:
; ARM64EC-NEXT:  .word [[EC_S0:\.Ltmp[0-9]+]]@IMGREL
; ARM64EC-NEXT:  .word [[EC_S1:\.Ltmp[0-9]+]]@IMGREL
; ARM64EC-NEXT:  .word "[[EC_FIN:\?dtor\$[0-9]+@[^"]+]]"@IMGREL
; ARM64EC-NEXT:  .word 0
; ARM64EC-NEXT:  .word [[EC_S1]]@IMGREL
; ARM64EC-NEXT:  .word [[EC_S2:\.Ltmp[0-9]+]]@IMGREL
; ARM64EC-NEXT:  .word "{{[^"]*}}?dtor${{[^"]*}}"@IMGREL
; ARM64EC-NEXT:  .word 0
; ARM64EC-NEXT:  .word [[EC_S1]]@IMGREL
; ARM64EC-NEXT:  .word [[EC_S2]]@IMGREL
; ARM64EC-NEXT:  .word "[[EC_FIN]]"@IMGREL

; ARM32-LABEL: nested_cleanup_in_finally:
; ARM32:       $Mlsda_begin0:
; ARM32-NEXT:  .long [[A32_S0:\$Mtmp[0-9]+]](imgrel)
; ARM32-NEXT:  .long [[A32_S1:\$Mtmp[0-9]+]](imgrel)
; ARM32-NEXT:  .long "[[A32_FIN:\?dtor\$[0-9]+@[^"]+]]"(imgrel)
; ARM32-NEXT:  .long 0
; ARM32-NEXT:  .long [[A32_S1]](imgrel)
; ARM32-NEXT:  .long [[A32_S2:\$Mtmp[0-9]+]](imgrel)
; ARM32-NEXT:  .long "{{[^"]*}}?dtor${{[^"]*}}"(imgrel)
; ARM32-NEXT:  .long 0
; ARM32-NEXT:  .long [[A32_S1]](imgrel)
; ARM32-NEXT:  .long [[A32_S2]](imgrel)
; ARM32-NEXT:  .long "[[A32_FIN]]"(imgrel)
; ARM32-LABEL: hwav_in_cleanup_scope:
; ARM32:       $Mlsda_begin1:
; ARM32-NEXT:  .long [[A32_H0:\$Mtmp[0-9]+]](imgrel)
; ARM32-NEXT:  .long [[A32_H1:\$Mtmp[0-9]+]](imgrel)
; ARM32-NEXT:  .long "{{[^"]*}}?dtor${{[^"]*}}"(imgrel)
; ARM32-NEXT:  .long 0
; ARM32-NEXT:  .long [[A32_H0]](imgrel)
; ARM32-NEXT:  .long [[A32_H1]](imgrel)
; ARM32-NEXT:  .long 1
