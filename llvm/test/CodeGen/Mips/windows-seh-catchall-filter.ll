; Verify Windows NT MIPS SEH catch-all (catch ptr null) synthesizes a leaf
; filter returning 1 (jr $ra; addiu $v0, $zero, 1) rather than emitting literal
; 1 in SCOPE_TABLE.HandlerAddress, because Windows NT MIPS __C_specific_handler
; calls HandlerAddress unconditionally.
; RUN: llc -mtriple=mipsel-pc-windows-msvc -O2 < %s | FileCheck %s

declare void @may_fault()
declare i32 @__C_specific_handler(...)

define i32 @catch_all_seh() personality ptr @__C_specific_handler {
entry:
  invoke void @may_fault()
          to label %done unwind label %catch.dispatch

catch.dispatch:
  %cs = catchswitch within none [label %__except] unwind to caller

__except:
  %cp = catchpad within %cs [ptr null]
  catchret from %cp to label %handled

handled:
  ret i32 42

done:
  ret i32 0
}

; CHECK-LABEL: catch_all_seh:
; CHECK: .seh_handler __C_specific_handler
; CHECK: .seh_handlerdata
; CHECK: .long .Lseh_catch_all_filter{{[0-9]*}} # FilterFunction
; CHECK-NOT: .long 1 # CatchAll
; CHECK: .text
; CHECK: .Lseh_catch_all_filter{{[0-9]*}}:
; CHECK-NEXT: .long 65011720 # jr $ra
; CHECK-NEXT: .long 604110849 # addiu $v0, $zero, 1
