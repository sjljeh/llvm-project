; RUN: llc -mtriple=x86_64-pc-windows-msvc -x86-wineh-unwindv2-force-mode=2 -x86-wineh-unwindv2-instruction-count-threshold=4 -filetype=obj -o - %s | llvm-readobj --unwind - | FileCheck %s --check-prefixes=CHECK,V2
; RUN: llc -mtriple=x86_64-pc-windows-msvc -mattr=+egpr -x86-wineh-unwindv3-instr-avg-size=100000 -filetype=obj -o - %s | llvm-readobj --unwind - | FileCheck %s --check-prefixes=CHECK,V3

; Verify that when an FH4 function is split into chained Unwind V2 or V3
; fragments, WinException emits FuncInfo4 with isSeparated (0x2), a
; SeparatedIPToStateMap matching every chained fragment's StartAddress, and
; RVA-encoded Continuation addresses.

declare dso_local i32 @__CxxFrameHandler4(...)
declare dso_local void @may_throw(i32)
declare dso_local i32 @early_tail(i32)

define dso_local i32 @split_fh4(i32 %x) personality ptr @__CxxFrameHandler4 {
entry:
  %cmp = icmp eq i32 %x, 99
  br i1 %cmp, label %early, label %body

early:
  %t = tail call i32 @early_tail(i32 %x)
  ret i32 %t

body:
  invoke void @may_throw(i32 %x)
          to label %done unwind label %catch.dispatch

catch.dispatch:
  %cs = catchswitch within none [label %catch] unwind to caller

catch:
  %cp = catchpad within %cs [ptr null, i32 64, ptr null]
  catchret from %cp to label %done

done:
  %a = add i32 %x, 1
  %b = xor i32 %a, 2
  %c = add i32 %b, 3
  %d = xor i32 %c, 4
  %e = add i32 %d, 5
  ret i32 %e
}

; CHECK:      RuntimeFunction {
; CHECK-NEXT:   StartAddress: split_fh4 (0x0)
; CHECK-NEXT:   EndAddress: split_fh4 +0x[[SPLIT:[0-9A-F]+]]
; V2:           Version: 2
; V3:           Version: 3
; CHECK:        Handler: __CxxFrameHandler4
; CHECK:        FuncInfo4 {
; CHECK:          Header [
; CHECK:            isSeparated (0x2)
; CHECK:          ]
; CHECK:          Continuations [
; CHECK-NEXT:       Continuation: $ehgcr_
; CHECK:          ]
; CHECK:          SeparatedIPToStateMap [
; CHECK-NEXT:       Segment {
; CHECK-NEXT:         FuncStart: split_fh4 (
; CHECK-NEXT:         IPToStateMap: $ip2state$0$split_fh4 (
; CHECK-NEXT:       }
; CHECK-NEXT:       Segment {
; CHECK-NEXT:         FuncStart: split_fh4 +0x[[SPLIT]] (
; CHECK-NEXT:         IPToStateMap: $ip2state$1$split_fh4 (
; CHECK-NEXT:       }
; CHECK-NEXT:     ]
; CHECK:      RuntimeFunction {
; CHECK-NEXT:   StartAddress: split_fh4 +0x[[SPLIT]]
; CHECK:        ChainInfo (0x4)
