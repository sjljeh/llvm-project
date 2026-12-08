; RUN: llc -mtriple=riscv64-pc-windows-msvc -verify-machineinstrs < %s | FileCheck %s
; RUN: llc -mtriple=riscv64-pc-windows-msvc -mattr=+save-restore -verify-machineinstrs < %s | FileCheck %s
; RUN: llc -mtriple=riscv64-pc-windows-msvc -filetype=obj < %s -o %t.obj
; RUN: llvm-readobj --unwind %t.obj | FileCheck %s --check-prefix=UNWIND
;
; Verify __CxxFrameHandler3 allocates and initializes UnwindHelp (-2) on
; RISC-V64 Windows, handles named catch objects (including realigned frames
; where catch object offset from BP must be nonzero), disables -msave-restore
; for EH funclets, and keeps zero-call-used-regs inside the RVUW epilogue scope.

%rtti.TypeDescriptor2 = type { ptr, ptr, [3 x i8] }
@"??_R0H@8" = linkonce_odr global %rtti.TypeDescriptor2 { ptr null, ptr null, [3 x i8] c".H\00" }

declare i32 @__CxxFrameHandler3(...)
declare void @may_throw()
declare void @dtor()
declare void @use_i32(i32)

; CHECK-LABEL: cxx_eh_unwindhelp:
; CHECK:         .seh_handler __CxxFrameHandler3
; CHECK-NOT:     __riscv_save
; CHECK:         .seh_set_cfa x8, 0
; CHECK:         .seh_endprologue
; CHECK:         li {{[a-z0-9]+}}, -2
; CHECK-NEXT:    sd {{[a-z0-9]+}}, -{{[0-9]+}}(s0)
; CHECK:         call may_throw
; CHECK:       "?dtor${{[0-9]+}}@?0?cxx_eh_unwindhelp@4HA":
; CHECK-NOT:     __riscv_save
; CHECK:         mv s0, a1
; CHECK:         call dtor
; CHECK-NOT:     __riscv_restore
; CHECK:         .seh_endepilogue
; CHECK:         # UnwindHelp
define void @cxx_eh_unwindhelp() uwtable personality ptr @__CxxFrameHandler3 {
entry:
  invoke void @may_throw()
          to label %done unwind label %ehcleanup

ehcleanup:
  %cp = cleanuppad within none []
  call void @dtor() [ "funclet"(token %cp) ]
  cleanupret from %cp unwind to caller

done:
  ret void
}

; Named catch (int e) in a realigned frame: CatchObjOffset must be nonzero and
; UnwindHelp must be emitted in FuncInfo.
; CHECK-LABEL: cxx_eh_named_catch_realigned:
; CHECK:         .seh_establisher x9, 0
; CHECK:         .seh_endprologue
; CHECK:         li {{[a-z0-9]+}}, -2
; CHECK-NEXT:    sd {{[a-z0-9]+}}, {{[0-9]+}}(s1)
; CHECK:         # UnwindHelp
; CHECK:         {{[1-9][0-9]*}} # CatchObjOffset
define i32 @cxx_eh_named_catch_realigned() uwtable personality ptr @__CxxFrameHandler3 {
entry:
  %e = alloca i32, align 64
  %ret = alloca i32, align 4
  store i32 0, ptr %ret, align 4
  invoke void @may_throw()
          to label %try.cont unwind label %catch.dispatch

catch.dispatch:
  %cs = catchswitch within none [label %catch] unwind to caller

catch:
  %cp = catchpad within %cs [ptr @"??_R0H@8", i32 0, ptr %e]
  %v = load i32, ptr %e, align 64
  call void @use_i32(i32 %v) [ "funclet"(token %cp) ]
  store i32 %v, ptr %ret, align 4
  catchret from %cp to label %try.cont

try.cont:
  %r = load i32, ptr %ret, align 4
  ret i32 %r
}

; Register-zeroing instructions from zero-call-used-regs must stay inside the
; RVUW epilogue scope (before ret and before .seh_endepilogue).
; CHECK-LABEL: zero_used_epilogue:
; CHECK:         .seh_startepilogue
; CHECK:         li a1, 0
; CHECK:         ret
; CHECK-NEXT:    .seh_endepilogue
define i64 @zero_used_epilogue(i64 %a, i64 %b) uwtable "zero-call-used-regs"="used" {
entry:
  %s = add i64 %a, %b
  ret i64 %s
}

; UNWIND-NOT: ValidationError
