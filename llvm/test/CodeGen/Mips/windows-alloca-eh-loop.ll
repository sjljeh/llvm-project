; RUN: llc -mtriple=mipsel-pc-windows-msvc -O2 < %s | FileCheck %s

; Verify that dynamic alloca + throwing calls inside a try/catch loop do not
; emit ADJCALLSTACKDOWN/ADJCALLSTACKUP around calls (which would leak the call
; frame adjustment whenever a throwing call unwinds to a catchret $ehgcr
; continuation). Instead, the outgoing call frame stays reserved at the bottom
; of the stack and dynamic allocas return $sp + CallFrameSize.

@"??_7type_info@@6B@" = external constant ptr
@"??_R0H@8" = linkonce_odr global { ptr, ptr, [3 x i8] } { ptr @"??_7type_info@@6B@", ptr null, [3 x i8] c".H\00" }

declare i32 @__CxxFrameHandler(...)
declare void @may_throw(ptr, i32)
declare void @use_many(ptr, i32, i32, i32, i32, i32)

define i32 @alloca_eh_loop(i32 %n, i32 %iters) personality ptr @__CxxFrameHandler {
entry:
  %buf = alloca i8, i32 %n, align 8
  br label %loop

loop:
  %i = phi i32 [ 0, %entry ], [ %inc, %try.cont ]
  %caught = phi i32 [ 0, %entry ], [ %caught.next, %try.cont ]
  invoke void @may_throw(ptr %buf, i32 %i)
          to label %try.cont unwind label %catch.dispatch

catch.dispatch:
  %cs = catchswitch within none [label %catch] unwind to caller

catch:
  %cp = catchpad within %cs [ptr @"??_R0H@8", i32 0, ptr null]
  call void @use_many(ptr %buf, i32 1, i32 2, i32 3, i32 4, i32 5) [ "funclet"(token %cp) ]
  %caught.inc = add i32 %caught, 1
  catchret from %cp to label %try.cont

try.cont:
  %caught.next = phi i32 [ %caught, %loop ], [ %caught.inc, %catch ]
  %inc = add i32 %i, 1
  %cmp = icmp slt i32 %inc, %iters
  br i1 %cmp, label %loop, label %done

done:
  ret i32 %caught.next
}

; CHECK-LABEL: alloca_eh_loop:
; CHECK:       move $fp, $sp
; CHECK-NEXT:  .seh_endprologue
; Dynamic alloca skips the 24-byte reserved call frame (6-arg call in catch).
; CHECK:       subu $[[SP:[0-9]+]], $sp,
; CHECK:       addiu $[[OFF:[0-9]+]], $zero, 24
; CHECK:       addu ${{[0-9]+}}, $[[SP]], $[[OFF]]
; CHECK:       move $sp, $[[SP]]
; No call-frame $sp adjustments around throwing calls in the loop.
; CHECK-NOT:   addiu $sp, $sp, -16
; CHECK-NOT:   addiu $sp, $sp, -24
; CHECK:       jal may_throw
; CHECK-NOT:   addiu $sp, $sp, 16
; CHECK-NOT:   addiu $sp, $sp, 24
; CHECK:       $ehgcr_0_
; CHECK:       move $sp, $fp
; CHECK:       jr $ra

; Verify over-aligned dynamic alloca with inline stack probing and EH also
; preserves the reserved call frame below the aligned buffer.
define i32 @alloca_overaligned_probed_eh(i32 %n) "probe-stack"="inline-asm" personality ptr @__CxxFrameHandler {
entry:
  %buf = alloca i8, i32 %n, align 32
  invoke void @may_throw(ptr %buf, i32 %n)
          to label %try.cont unwind label %catch.dispatch

catch.dispatch:
  %cs = catchswitch within none [label %catch] unwind to caller

catch:
  %cp = catchpad within %cs [ptr @"??_R0H@8", i32 0, ptr null]
  catchret from %cp to label %try.cont

try.cont:
  ret i32 0
}

; CHECK-LABEL: alloca_overaligned_probed_eh:
; CHECK:       move $fp, $sp
; CHECK:       .seh_endprologue
; CHECK:       addiu $[[OFF2:[0-9]+]], $zero, 16
; CHECK:       addu ${{[0-9]+}}, $sp, $[[OFF2]]
; CHECK:       addiu ${{[0-9]+}}, $zero, -32
; CHECK:       subu ${{[0-9]+}}, ${{[0-9]+}}, $[[OFF2]]
; CHECK-NOT:   addiu $sp, $sp, -16
; CHECK:       jal may_throw
; CHECK-NOT:   addiu $sp, $sp, 16
; CHECK:       move $sp, $fp
; CHECK:       jr $ra
