; RUN: llc -mtriple=ia64-pc-windows-msvc -O2 < %s | FileCheck %s

; Verify authentic Windows IA-64 SEH, __CxxFrameHandler3, and inreg sret ABI:
; 1. SEH __except(1) emits tagged sentinel 7 (EXCEPTION_EXECUTE_HANDLER), not 1,
;    with out-of-line ScopeTable RVA indirection in .xdata.
; 2. C++ EH emits a 40-byte FuncInfo containing dispUnwindHelp, initializes the
;    8-byte UnwindHelp slot to -2 at parent entry, omits ParentFrameOffset from
;    the 16-byte HandlerType, and saves parent FRAME_POINTERS (r32/r33) at
;    [entry_sp - 8] and [entry_sp - 16] in outlined funclets.
; 3. inreg sret arrives in r32 (or r33 after this) and is returned in r8, while
;    plain sret arrives in r8 without consuming r32.

%rtti.TypeDescriptor2 = type { ptr, ptr, [3 x i8] }
@"??_7type_info@@6B@" = external constant ptr
@"??_R0H@8" = linkonce_odr global %rtti.TypeDescriptor2 { ptr @"??_7type_info@@6B@", ptr null, [3 x i8] c".H\00" }

declare i32 @__C_specific_handler(...)
declare i32 @__CxxFrameHandler3(...)
declare void @may_throw(i32)
declare void @cleanup_fn(i32)

; CHECK-LABEL: .proc .test_seh_catchall
; CHECK:       .personality __C_specific_handler, @except
; CHECK:       .handlerdata
; CHECK-NEXT:  .long $seh_scope_table$test_seh_catchall@IMGREL
; CHECK:       .endp .test_seh_catchall
; CHECK:       $seh_scope_table$test_seh_catchall:
; CHECK:       .long 7 // CatchAll
; CHECK-NOT:   .long 1 // CatchAll
define i32 @test_seh_catchall(i32 %x) personality ptr @__C_specific_handler {
entry:
  invoke void @may_throw(i32 %x)
          to label %ok unwind label %catch.dispatch
ok:
  ret i32 1
catch.dispatch:
  %cs = catchswitch within none [label %except] unwind to caller
except:
  %cp = catchpad within %cs [ptr null]
  catchret from %cp to label %handled
handled:
  ret i32 -1
}

; CHECK-LABEL: .proc .test_cxx_eh
; CHECK:       .personality __CxxFrameHandler3
; CHECK:       adds r27 = -2, r0
; CHECK:       st8 [r26] = r27
; CHECK:       .handlerdata
; CHECK-NEXT:  .long $cppxdata$test_cxx_eh@IMGREL
; CHECK:       .endp .test_cxx_eh
;
; Catch funclet must save parent FRAME_POINTERS (r32/r33) at [entry_sp - 8] and
; [entry_sp - 16] and return the 32-bit @imagerel continuation RVA in r8.
; CHECK-LABEL: .proc "?catch$
; CHECK:       st8 [r26] = r32
; CHECK:       st8 [r27] = r33
; CHECK:       ld4 r8 = [r8]
; CHECK:       .endp "?catch$
;
; 40-byte FuncInfo with UnwindHelp, and 16-byte HandlerType without ParentFrameOffset.
; CHECK-LABEL: $cppxdata$test_cxx_eh:
; CHECK:       .long 429065506 // MagicNumber
; CHECK:       // UnwindHelp
; CHECK:       .long 0 // ESTypeList
; CHECK:       .long 1 // EHFlags
; CHECK-LABEL: $handlerMap$0$test_cxx_eh:
; CHECK:       // Adjectives
; CHECK:       // Type
; CHECK:       // CatchObjOffset
; CHECK:       // Handler
; CHECK-NOT:   // ParentFrameOffset
; CHECK-LABEL: $ip2state$test_cxx_eh:
define i32 @test_cxx_eh(i32 %x) personality ptr @__CxxFrameHandler3 {
entry:
  %e = alloca i32, align 4
  invoke void @may_throw(i32 %x)
          to label %ok unwind label %catch.dispatch
ok:
  ret i32 1
catch.dispatch:
  %cs = catchswitch within none [label %catch] unwind to caller
catch:
  %cp = catchpad within %cs [ptr @"??_R0H@8", i32 0, ptr %e]
  %v = load i32, ptr %e, align 4
  call void @cleanup_fn(i32 %v) [ "funclet"(token %cp) ]
  catchret from %cp to label %done
done:
  ret i32 2
}

; CHECK-LABEL: .proc .test_inreg_sret
; CHECK-DAG:   mov r8 = r32
; CHECK-DAG:   st8 [r{{[0-9]+}}] = r33
; CHECK:       br.ret.sptk.many b0
; CHECK:       .endp .test_inreg_sret
define void @test_inreg_sret(ptr inreg sret([16 x i8]) align 8 %out, i64 %v) {
entry:
  store i64 %v, ptr %out, align 8
  ret void
}

; CHECK-LABEL: .proc .test_plain_sret
; CHECK:       st8 [r8] = r32
; CHECK:       br.ret.sptk.many b0
; CHECK:       .endp .test_plain_sret
define void @test_plain_sret(ptr sret([40 x i8]) align 8 %out, i64 %v) {
entry:
  store i64 %v, ptr %out, align 8
  ret void
}
