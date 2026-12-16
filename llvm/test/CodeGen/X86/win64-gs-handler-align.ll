; RUN: llc -mtriple=x86_64-pc-windows-msvc -verify-machineinstrs < %s | FileCheck %s
; RUN: llc -mtriple=x86_64-pc-windows-msvc -filetype=obj < %s | llvm-readobj --unwind - | FileCheck --check-prefix=OBJ %s

declare i32 @__CxxFrameHandler3(...)
declare i32 @__C_specific_handler(...)
declare void @use(ptr)
declare void @may_throw()
declare void @dtor(ptr)

; 1. Over-aligned plain /GS function (align 64) -> 12-byte GSHandlerData with
;    GS_HAS_ALIGN (0x4), AlignedBaseOffset = 0, Alignment = 64.
; CHECK-LABEL: gs_align64_plain:
; CHECK:       .seh_proc gs_align64_plain
; CHECK-NEXT:  .seh_handler __GSHandlerCheck, @unwind, @except
; CHECK:       andq $-64, %rsp
; CHECK:       xorq %rbp, %[[REG0:[a-z0-9]+]]
; CHECK-NEXT:  movq %[[REG0]], [[#OFF:]](%rsp)
; CHECK:       .seh_handlerdata
; CHECK-NEXT:  .long [[#OFF + 4]] # GS handler data (cookie offset | flags)
; CHECK-NEXT:  .long 0 # GS aligned base offset
; CHECK-NEXT:  .long 64 # GS stack alignment
; CHECK-NEXT:  .text
; CHECK-NEXT:  .seh_endproc

; OBJ:      StartAddress: gs_align64_plain
; OBJ:      Handler: __GSHandlerCheck
; OBJ-NEXT: GSHandlerData {
; OBJ-NEXT:   GSCookieOffset: 0x{{[0-9A-F]+}}
; OBJ-NEXT:   Flags [ (0x4)
; OBJ-NEXT:     HasAlignment (0x4)
; OBJ-NEXT:   ]
; OBJ-NEXT:   BaseRegOffset: 0
; OBJ-NEXT:   Alignment: 0x40
; OBJ-NEXT: }
define void @gs_align64_plain() uwtable sspstrong {
entry:
  %buf = alloca [64 x i8], align 64
  call void @use(ptr %buf)
  ret void
}

; 2. Over-aligned (align 64) + FH3 try/catch -> __GSHandlerCheck_EH with
;    GS_HAS_ALIGN | HasEHA | HasEHU (0x7), AlignedBaseOffset = 0, Alignment = 64.
; CHECK-LABEL: gs_align64_fh3:
; CHECK:       .seh_proc gs_align64_fh3
; CHECK-NEXT:  .seh_handler __GSHandlerCheck_EH, @unwind, @except
; CHECK:       andq $-64, %rsp
; CHECK:       .seh_handlerdata
; CHECK-NEXT:  .long $cppxdata$gs_align64_fh3@IMGREL
; CHECK-NEXT:  .long {{[0-9]+}} # GS handler data (cookie offset | flags)
; CHECK-NEXT:  .long 0 # GS aligned base offset
; CHECK-NEXT:  .long 64 # GS stack alignment
; CHECK-NEXT:  .text
; CHECK-NEXT:  .seh_endproc

; OBJ:      StartAddress: gs_align64_fh3
; OBJ:      Handler: __GSHandlerCheck_EH
; OBJ:      GSHandlerData {
; OBJ-NEXT:   GSCookieOffset: 0x{{[0-9A-F]+}}
; OBJ-NEXT:   Flags [ (0x7)
; OBJ-NEXT:     HasAlignment (0x4)
; OBJ-NEXT:     HasEHA (0x1)
; OBJ-NEXT:     HasEHU (0x2)
; OBJ-NEXT:   ]
; OBJ-NEXT:   BaseRegOffset: 0
; OBJ-NEXT:   Alignment: 0x40
; OBJ-NEXT: }
define void @gs_align64_fh3() uwtable sspstrong personality ptr @__CxxFrameHandler3 {
entry:
  %buf = alloca [64 x i8], align 64
  call void @use(ptr %buf)
  invoke void @may_throw()
          to label %exit unwind label %catch.dispatch

catch.dispatch:
  %cs = catchswitch within none [label %catch.body] unwind to caller

catch.body:
  %cp = catchpad within %cs [ptr null, i32 64, ptr null]
  catchret from %cp to label %exit

exit:
  ret void
}
