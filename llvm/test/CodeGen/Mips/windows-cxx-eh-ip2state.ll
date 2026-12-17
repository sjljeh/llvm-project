; RUN: llc -mtriple=mipsel-pc-windows-msvc -O2 < %s | FileCheck %s

; Verify Windows NT MIPS C++ EH $ip2state table emission:
; 1. Parent $ip2state contains only parent IPs (never catch funclet entries) and
;    terminates with a closing sentinel entry `{RangeEnd, -1}`.
; 2. Every catch funclet $ip2state (both leaf catch funclets with no inner try
;    and catch funclets with an inner try) terminates with a closing sentinel
;    entry `{RangeEnd, -1}` so IPMapEntries >= 2 and legacy GetCurrentState
;    (which returns -1 for ControlPc > last.Ip) resolves all funclet PCs.

@"??_7type_info@@6B@" = external constant ptr
@"??_R0H@8" = linkonce_odr global { ptr, ptr, [3 x i8] } { ptr @"??_7type_info@@6B@", ptr null, [3 x i8] c".H\00" }

declare i32 @__CxxFrameHandler(...)
declare void @may_throw(i32)
declare void @rethrow_helper()

define i32 @simple_catch(i32 %x) personality ptr @__CxxFrameHandler {
entry:
  invoke void @may_throw(i32 %x)
          to label %try.cont unwind label %catch.dispatch

catch.dispatch:
  %cs = catchswitch within none [label %catch] unwind to caller

catch:
  %cp = catchpad within %cs [ptr @"??_R0H@8", i32 0, ptr null]
  call void @rethrow_helper() [ "funclet"(token %cp) ]
  catchret from %cp to label %try.cont

try.cont:
  ret i32 %x
}

; CHECK-LABEL: simple_catch:
; CHECK:       [[PARENT_END:\.Leh_end[0-9]+]]:
; CHECK-NEXT:  .seh_handlerdata
; CHECK-LABEL: $cppxdata$simple_catch:
; CHECK:       .long 4 # IPMapEntries
; CHECK-NEXT:  .long $ip2state$simple_catch
; CHECK-LABEL: $ip2state$simple_catch:
; CHECK-NEXT:  .long .Lfunc_begin0
; CHECK-NEXT:  .long -1
; CHECK-NEXT:  .long .Ltmp{{[0-9]+}}
; CHECK-NEXT:  .long 0
; CHECK-NEXT:  .long .Ltmp{{[0-9]+}}
; CHECK-NEXT:  .long -1
; CHECK-NEXT:  .long [[PARENT_END]]
; CHECK-NEXT:  .long -1
; CHECK-NOT:   ?catch$
; CHECK:       .seh_endproc

; CHECK-LABEL: "?catch$2@?0?simple_catch@4HA":
; CHECK:       [[CATCH_END:\.Leh_end[0-9]+]]:
; CHECK-NEXT:  .seh_handlerdata
; CHECK-LABEL: "$cppxdata$?catch$2@?0?simple_catch@4HA":
; CHECK:       .long 2 # IPMapEntries
; CHECK-NEXT:  .long "$ip2state$?catch$2@?0?simple_catch@4HA"
; CHECK-LABEL: "$ip2state$?catch$2@?0?simple_catch@4HA":
; CHECK-NEXT:  .long "?catch$2@?0?simple_catch@4HA"
; CHECK-NEXT:  .long 1
; CHECK-NEXT:  .long [[CATCH_END]]
; CHECK-NEXT:  .long -1

define i32 @nested_try_in_catch(i32 %x) personality ptr @__CxxFrameHandler {
entry:
  invoke void @may_throw(i32 %x)
          to label %try.cont unwind label %outer.dispatch

outer.dispatch:
  %cs0 = catchswitch within none [label %outer.catch] unwind to caller

outer.catch:
  %cp0 = catchpad within %cs0 [ptr @"??_R0H@8", i32 0, ptr null]
  invoke void @may_throw(i32 1) [ "funclet"(token %cp0) ]
          to label %outer.catch.cont unwind label %inner.dispatch

inner.dispatch:
  %cs1 = catchswitch within %cp0 [label %inner.catch] unwind to caller

inner.catch:
  %cp1 = catchpad within %cs1 [ptr @"??_R0H@8", i32 0, ptr null]
  call void @rethrow_helper() [ "funclet"(token %cp1) ]
  catchret from %cp1 to label %outer.catch.cont

outer.catch.cont:
  call void @rethrow_helper() [ "funclet"(token %cp0) ]
  catchret from %cp0 to label %try.cont

try.cont:
  ret i32 %x
}

; CHECK-LABEL: nested_try_in_catch:
; CHECK:       [[NEST_PARENT_END:\.Leh_end[0-9]+]]:
; CHECK-NEXT:  .seh_handlerdata
; CHECK-LABEL: $ip2state$nested_try_in_catch:
; CHECK-NOT:   ?catch$
; CHECK:       .long [[NEST_PARENT_END]]
; CHECK-NEXT:  .long -1
; CHECK:       .seh_endproc

; Outer catch has base state 1, inner try state 2, return to state 1, and a
; closing sentinel {-1} at funclet end.
; CHECK-LABEL: "?catch$2@?0?nested_try_in_catch@4HA":
; CHECK:       [[OUTER_CATCH_END:\.Leh_end[0-9]+]]:
; CHECK-NEXT:  .seh_handlerdata
; CHECK-LABEL: "$cppxdata$?catch$2@?0?nested_try_in_catch@4HA":
; CHECK:       .long 4 # IPMapEntries
; CHECK-LABEL: "$ip2state$?catch$2@?0?nested_try_in_catch@4HA":
; CHECK-NEXT:  .long "?catch$2@?0?nested_try_in_catch@4HA"
; CHECK-NEXT:  .long 1
; CHECK-NEXT:  .long .Ltmp{{[0-9]+}}
; CHECK-NEXT:  .long 2
; CHECK-NEXT:  .long .Ltmp{{[0-9]+}}
; CHECK-NEXT:  .long 1
; CHECK-NEXT:  .long [[OUTER_CATCH_END]]
; CHECK-NEXT:  .long -1

; Inner catch has base state 3 and a closing sentinel {-1}.
; CHECK-LABEL: "?catch$4@?0?nested_try_in_catch@4HA":
; CHECK:       [[INNER_CATCH_END:\.Leh_end[0-9]+]]:
; CHECK-NEXT:  .seh_handlerdata
; CHECK-LABEL: "$cppxdata$?catch$4@?0?nested_try_in_catch@4HA":
; CHECK:       .long 2 # IPMapEntries
; CHECK-LABEL: "$ip2state$?catch$4@?0?nested_try_in_catch@4HA":
; CHECK-NEXT:  .long "?catch$4@?0?nested_try_in_catch@4HA"
; CHECK-NEXT:  .long 3
; CHECK-NEXT:  .long [[INNER_CATCH_END]]
; CHECK-NEXT:  .long -1
