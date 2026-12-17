; RUN: llc -mtriple=alpha-pc-windows-msvc -O2 -verify-machineinstrs < %s | FileCheck %s --check-prefix=ASM
; RUN: llc -mtriple=alpha-pc-windows-msvc -O2 -filetype=obj -verify-machineinstrs < %s -o %t.obj
; RUN: llvm-readobj --file-headers --sections --relocations %t.obj | FileCheck %s --check-prefix=OBJ

target datalayout = "e-m:w-p:32:32-p270:32:32-p271:32:32-p272:64:64-i64:64-f64:64-n64-S128"
target triple = "alpha-pc-windows-msvc"

%rtti.TypeDescriptor2 = type { ptr, ptr, [3 x i8] }

$"??_R0H@8" = comdat any
@"??_7type_info@@6B@" = external constant ptr
@"??_R0H@8" = linkonce_odr global %rtti.TypeDescriptor2 { ptr @"??_7type_info@@6B@", ptr null, [3 x i8] c".H\00" }, comdat

declare void @may_throw()
declare i32 @__C_specific_handler(...)
declare i32 @_CxxFrameHandler(...)
declare i32 @llvm.eh.typeid.for.p0(ptr)

; Alpha32 SEH uses 20-byte .pdata entries and a 16-byte SCOPE_TABLE with a
; leaf filter function rather than a sentinel value.
define i32 @test_seh() personality ptr @__C_specific_handler {
entry:
  invoke void @may_throw()
          to label %ok unwind label %catch.dispatch

ok:
  ret i32 0

catch.dispatch:
  %cs = catchswitch within none [label %catch.body] unwind to caller

catch.body:
  %cp = catchpad within %cs [ptr @seh_filter]
  catchret from %cp to label %done

done:
  ret i32 42
}

define internal i32 @seh_filter(ptr %exc, ptr %fp) {
  ret i32 1
}

; Alpha32 C++ EH stores the 32-bit frame pointer at EHContext+4 with stl,
; exits catch funclets via __CxxEHGoto, and emits 32-bit FuncInfo/TryBlockMap
; tables (no CatchHigh field on TryBlockMapEntry).
define i32 @test_cxx_eh() personality ptr @_CxxFrameHandler {
entry:
  %e = alloca i32, align 4
  invoke void @may_throw()
          to label %ok unwind label %catch.dispatch

ok:
  ret i32 0

catch.dispatch:
  %cs = catchswitch within none [label %catch.body] unwind to caller

catch.body:
  %cp = catchpad within %cs [ptr @"??_R0H@8", i32 0, ptr %e]
  %v = load i32, ptr %e, align 4
  %inc = add i32 %v, 1
  catchret from %cp to label %done

done:
  ret i32 %inc
}

; ASM-LABEL: test_seh:
; ASM:       .seh_handler __C_specific_handler, @unwind, @except
; ASM:       .seh_handlerdata
; ASM:       .long (.Llsda_end0-.Llsda_begin0)/16
; ASM-NEXT:  .Llsda_begin0:
; ASM-NEXT:  .long .Ltmp
; ASM-NEXT:  .long .Ltmp
; ASM-NEXT:  .long seh_filter
; ASM-NEXT:  .long .LBB

; ASM-LABEL: test_cxx_eh:
; ASM:       .seh_handler _CxxFrameHandler, @unwind, @except
; ASM:       stl $15,
; ASM:       .seh_handlerdata
; ASM:       $cppxdata$test_cxx_eh:
; ASM-NEXT:  .long 429065504
; ASM-NEXT:  .long 2
; ASM-NEXT:  .long $stateUnwindMap$test_cxx_eh
; ASM-NEXT:  .long 1
; ASM-NEXT:  .long $tryMap$test_cxx_eh
; ASM-NEXT:  .long -16
; ASM-NEXT:  .long 0
; ASM-NEXT:  .long 0
; ASM-LABEL: $tryMap$test_cxx_eh:
; ASM-NEXT:  .long 0
; ASM-NEXT:  .long 0
; ASM-NEXT:  .long 1
; ASM-NEXT:  .long $handlerMap$0$test_cxx_eh
; ASM-LABEL: $handlerMap$0$test_cxx_eh:
; ASM-NEXT:  .long 0
; ASM-NEXT:  .long "??_R0H@8"
; ASM-NEXT:  .long
; ASM-NEXT:  .long "?catch$2@?0?test_cxx_eh@4HA"

; ASM-LABEL: "?catch$2@?0?test_cxx_eh@4HA":
; ASM-DAG:   ldah $16,
; ASM-DAG:   lda $16,
; ASM-DAG:   lda $17,-1($31)
; ASM-DAG:   addl $31,$15,$18
; ASM:       bsr $26,$__CxxEHGoto..ng

; OBJ:      Format: COFF-Alpha
; OBJ:      Machine: IMAGE_FILE_MACHINE_ALPHA (0x184)
; OBJ:      Name: .pdata
; OBJ:      RawDataSize: 0x50
; OBJ:      Section ({{.*}}) .pdata
; OBJ:      IMAGE_REL_ALPHA_REFLONG
; OBJ-NOT:  IMAGE_REL_ALPHA_REFQUAD
