; RUN: llc -mtriple=powerpcle-pc-windows-msvc -O2 -verify-machineinstrs < %s | FileCheck %s

; Verify Windows PowerPC EH catch/cleanup funclets allocate only their own
; call/callee-save stack frame rather than duplicating a large parent frame,
; while still computing r31 from the parent's full frame size.

declare i32 @__CxxFrameHandler3(...)
declare void @may_throw(ptr)
declare void @dtor_call(ptr)

define i32 @eh_large_parent_frame() personality ptr @__CxxFrameHandler3 {
; CHECK-LABEL: ..eh_large_parent_frame:
; Parent allocates >40000 bytes using a probe loop + stwux.
; CHECK:       stwux 1, 1, 12
; CHECK:       bl ..may_throw
;
; Cleanup funclet must allocate only a small frame via stwu (no stack probe
; loop and no stwux!), while setting r31 = r2 - ParentFrameSize (>32768).
; CHECK-LABEL: "?dtor$
; CHECK-NOT:   stwux
; CHECK-NOT:   bdnz
; CHECK:       stwu 1, -[[FSIZE:[0-9]+]](1)
; CHECK:       lis 12, -1
; CHECK:       ori 12, 12,
; CHECK:       add 31, 2, 12
; CHECK:       bl ..dtor_call
; CHECK:       addi 1, 1, [[FSIZE]]
; CHECK-NEXT:  blr
entry:
  %big = alloca [40000 x i8], align 4
  invoke void @may_throw(ptr %big)
          to label %cont unwind label %ehcleanup

cont:
  ret i32 0

ehcleanup:
  %cp = cleanuppad within none []
  call void @dtor_call(ptr %big) [ "funclet"(token %cp) ]
  cleanupret from %cp unwind to caller
}
