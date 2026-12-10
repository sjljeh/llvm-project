; REQUIRES: alpha-registered-target, mips-registered-target, powerpc-registered-target
; Verify that __CxxFrameHandler4, __GSHandlerCheck_EH4, and realigned /GS
; frames (GS_HAS_ALIGN) emit cleanly on NTUW targets (Alpha, MIPS, PowerPC)
; with signed establisher-frame-relative offsets.

; RUN: llc -mtriple=alpha-pc-windows-msvc19.33.0 -target-abi=taso < %s \
; RUN:   | FileCheck %s --check-prefixes=CHECK,ALPHA
; RUN: llc -mtriple=mipsel-pc-windows-msvc19.33.0 < %s \
; RUN:   | FileCheck %s --check-prefixes=CHECK,MIPS
; RUN: llc -mtriple=powerpcle-pc-windows-msvc19.33.0 < %s \
; RUN:   | FileCheck %s --check-prefixes=CHECK,PPC

@type_desc = external global i8

declare i32 @__CxxFrameHandler4(...)
declare void @may_throw()
declare void @dtor(ptr) nounwind
declare void @use(ptr)

; 1. FH4 try/catch with a catch object (negative CFA-relative offset on NTUW)
;    and a direct cleanup destructor.
; ALPHA-LABEL: fh4_try_catch:
; MIPS-LABEL:  fh4_try_catch:
; PPC-LABEL:   ..fh4_try_catch:
; CHECK:       .seh_handler __CxxFrameHandler4, @unwind, @except
; CHECK:       .seh_handlerdata
; CHECK:       $cppxdata$fh4_try_catch@IMGREL
; CHECK:       $cppxdata$fh4_try_catch:
; CHECK:       $stateUnwindMap$fh4_try_catch:
; CHECK:       $tryMap$fh4_try_catch:
; CHECK:       $ip2state$fh4_try_catch:
define void @fh4_try_catch() uwtable personality ptr @__CxxFrameHandler4 {
entry:
  %obj = alloca i32, align 4
  %e = alloca i32, align 4
  call void @use(ptr %obj)
  invoke void @may_throw()
          to label %done unwind label %cleanup

cleanup:
  %cl = cleanuppad within none []
  call void @dtor(ptr %obj) [ "funclet"(token %cl) ]
  cleanupret from %cl unwind label %catch.dispatch

catch.dispatch:
  %cs = catchswitch within none [label %catch.body] unwind to caller

catch.body:
  %cp = catchpad within %cs [ptr @type_desc, i32 0, ptr %e]
  call void @use(ptr %e) [ "funclet"(token %cp) ]
  catchret from %cp to label %done

done:
  ret void
}

; 2. FH4 + /GS must wrap the personality with __GSHandlerCheck_EH4 and append
;    NTUW GS handler data (cookie offset + flags).
; ALPHA-LABEL: fh4_gs_try_catch:
; MIPS-LABEL:  fh4_gs_try_catch:
; PPC-LABEL:   ..fh4_gs_try_catch:
; CHECK:       .seh_handler __GSHandlerCheck_EH4, @unwind, @except
; CHECK:       .seh_handlerdata
; CHECK:       $cppxdata$fh4_gs_try_catch@IMGREL
; CHECK-NEXT:  .long -{{[0-9]+}} # GS cookie offset
; CHECK-NEXT:  .long 0 # GS flags
define void @fh4_gs_try_catch() uwtable sspstrong personality ptr @__CxxFrameHandler4 {
entry:
  %buf = alloca [64 x i8], align 1
  call void @use(ptr %buf)
  invoke void @may_throw()
          to label %done unwind label %catch.dispatch

catch.dispatch:
  %cs = catchswitch within none [label %catch.body] unwind to caller

catch.body:
  %cp = catchpad within %cs [ptr null, i32 64, ptr null]
  catchret from %cp to label %done

done:
  ret void
}

; 3. Realigned NTUW /GS frame emits GS_HAS_ALIGN (0x4), aligned base offset,
;    and stack alignment after the cookie offset.
; ALPHA-LABEL: gs_realign32:
; MIPS-LABEL:  gs_realign32:
; PPC-LABEL:   ..gs_realign32:
; CHECK:       .seh_handler __GSHandlerCheck, @unwind, @except
; CHECK:       .seh_handlerdata
; CHECK-NEXT:  .long -{{[0-9]+}} # GS cookie offset
; CHECK-NEXT:  .long 4 # GS flags
; CHECK-NEXT:  .long 0 # GS aligned base offset
; CHECK-NEXT:  .long 32 # GS stack alignment
define void @gs_realign32() uwtable sspstrong {
entry:
  %buf = alloca [64 x i8], align 32
  call void @use(ptr %buf)
  ret void
}
