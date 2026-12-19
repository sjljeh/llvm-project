; RUN: llc -mtriple=alpha-pc-windows-msvc -O2 -verify-machineinstrs < %s | FileCheck %s --check-prefix=A32
; RUN: llc -mtriple=alpha64-pc-windows-msvc -O2 -verify-machineinstrs < %s | FileCheck %s --check-prefix=A64

%rtti.TypeDescriptor2 = type { ptr, ptr, [3 x i8] }

@"??_7type_info@@6B@" = external constant ptr
@"??_R0H@8" = linkonce_odr global %rtti.TypeDescriptor2 { ptr @"??_7type_info@@6B@", ptr null, [3 x i8] c".H\00" }

declare void @may_throw(i32)
declare void @dtor_guard(ptr)
declare void @log_step(i32)
declare void @use_buf(ptr)
declare i32 @_CxxFrameHandler(...)
declare i32 @__C_specific_handler(...)

; Multi-block catch funclet inside a function with an outer live object
; (state 0, no dynamic alloca): catchret in a non-entry block of the catch
; funclet must pass the enclosing try's TargetState (0), NOT -1, to __CxxEHGoto.
define i32 @multiblock_catch_state(i32 %k) personality ptr @_CxxFrameHandler {
; A32-LABEL: "?catch$
; A32:       lda $17,0($31)
; A32-NOT:   lda $17,-1($31)
; A32:       bsr $26,$__CxxEHGoto..ng
; A64-LABEL: "?catch$
; A64:       lda $17,0($31)
; A64-NOT:   lda $17,-1($31)
; A64:       bsr $26,$__CxxEHGoto..ng
entry:
  %g = alloca i32, align 4
  %e = alloca i32, align 4
  store i32 1, ptr %g, align 4
  invoke void @may_throw(i32 %k)
          to label %try.cont unwind label %catch.dispatch

catch.dispatch:
  %cs = catchswitch within none [label %catch.body] unwind label %ehcleanup

catch.body:
  %cp = catchpad within %cs [ptr @"??_R0H@8", i32 0, ptr %e]
  %x = load i32, ptr %e, align 4
  %cmp = icmp sgt i32 %x, 10
  br i1 %cmp, label %catch.then, label %catch.else

catch.then:
  call void @log_step(i32 %x) [ "funclet"(token %cp) ]
  %r1 = add i32 %x, 1
  br label %catch.exit

catch.else:
  %r2 = sub i32 %x, 1
  br label %catch.exit

catch.exit:
  %res = phi i32 [ %r1, %catch.then ], [ %r2, %catch.else ]
  catchret from %cp to label %try.cont

try.cont:
  %out = phi i32 [ 0, %entry ], [ %res, %catch.exit ]
  call void @dtor_guard(ptr %g)
  ret i32 %out

ehcleanup:
  %cl = cleanuppad within none []
  call void @dtor_guard(ptr %g) [ "funclet"(token %cl) ]
  cleanupret from %cl unwind to caller
}

; Huge parent stack frame (40,000-byte local buffer) with an SEH cleanup
; funclet: the funclet must allocate only its own small frame (<= 64 bytes, no
; ldah $30 or stack probe loop) rather than duplicating the parent's 40 KB frame.
define void @seh_huge_parent_frame() #0 personality ptr @__C_specific_handler {
; A32-LABEL: "?dtor$
; A32:       lda $30,-{{[1-9][0-9]}}($30)
; A32-NOT:   ldah $30,
; A32:       .seh_endprologue
; A32:       lda $30,{{[1-9][0-9]}}($30)
; A32:       ret
; A64-LABEL: "?dtor$
; A64:       lda $30,-{{[1-9][0-9]}}($30)
; A64-NOT:   ldah $30,
; A64:       .seh_endprologue
; A64:       lda $30,{{[1-9][0-9]}}($30)
; A64:       ret
entry:
  %buf = alloca [10000 x i32], align 16
  invoke void @use_buf(ptr %buf)
          to label %done unwind label %cleanup

cleanup:
  %pad = cleanuppad within none []
  call void @log_step(i32 7) [ "funclet"(token %pad) ]
  cleanupret from %pad unwind to caller

done:
  ret void
}

attributes #0 = { "probe-stack"="inline-asm" }
